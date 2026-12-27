#!/usr/bin/env python3
"""Rewrite the lifted PPU units into a staging folder (runtime/ppu/ppu_codegen.h holds the helpers).

usage: ppu_codegen_post.py SRC_DIR OUT_DIR [--mode 0|1|2] [--parts stores,vmx] [--only NAME ...] [--report FILE]
  SRC_DIR  the recompiled folder of a port (ppu_recomp_NNN.cpp and their headers)
  OUT_DIR  must not exist or be empty; receives every file of SRC_DIR, the units rewritten
  --mode   default from PPU_CG, else 0 (today's text). 0 copies every file unchanged, 2 builds the compare forms
  --parts  default from PPU_CG_PARTS, else stores,vmx
  --only   rewrite only the units with these file names (the others are copied unchanged)

The text is rewritten, not lifted again, so hand edits stay: the pass only inserts marked lines and renames calls, and it
checks that undoing both gives the input back. It never changes a line inside a preprocessor block of a function or a line
naming a hz_ symbol. It refuses input it already rewrote and stops on any statement that could write VSCR.
"""
import argparse
import collections
import json
import os
import re
import shutil
import sys
from pathlib import Path

MARK = "/*cg*/"
GROUP_MIN_STORES = 3
SKIP_FILE = "ppu_codegen_skip.txt"   # beside this script: "<part> <function>" per line, parts not to rewrite in that function
GROUP_MAX_SPAN = 4088
PARTS = ("stores", "vmx")
FL, CN, QN, LM = 1, 2, 4, 8
ALL_FACTS = FL | CN | QN | LM

RE_UNIT = re.compile(r"ppu_recomp_\d+\.cpp")
RE_HEAD = re.compile(r'^[\w"\s\*]*\bvoid (\w+)\(ppu_context\* ctx\)\s*\{$')
RE_VMX_INCLUDE = re.compile(r'^#include "ppu_vmx\.h"')
RE_NUMBER = r"-?(?:0x[0-9A-Fa-f]+|\d+)"
RE_PREAMBLE_WORDS = re.compile(r"^(?:PPU_MM_SNAP|(?:PPU_RUN_VARS\(\d+\)\s*)+)$")
RE_CONTROL = re.compile(r"\b(?:goto|return|switch|while|do|if|case|default|else|for|break|continue)\b")
RE_LABEL = re.compile(r"^\w+\s*:(?!:)")
RE_CTX_ARG = re.compile(r"\bctx\b(?!\s*->)")
RE_CALLED = re.compile(r"\b([A-Za-z_]\w*)\s*\(")
RE_LEAF = re.compile(r"(?:vm_read(?:8|16|32|64)|vm_write(?:8|16|32|64)|vm_raw_(?:ld|st)16|VM_RAW_LD|vmx_\w+|ppc_\w+"
                     r"|ppu_(?:f\w+|lfs_val|stfs_bits|vstu4|vldu4)|hz_anim_permute(?:_pair)?|memcpy|memset|fabsf?|sqrtf?"
                     r"|__builtin_\w+|PPU_TOC_LD(?:32|64)|PPU_RR(?:8|16|32|64)|PPU_RUN|PPU_RUN_VARS|sizeof"
                     r"|for|if|switch|while|return)\Z")

RE_STORE = re.compile(r"\bvm_write(8|16|32|64)\(")
RE_SP_ADDRESS = re.compile(r"r1(?: \+ (" + RE_NUMBER + r"))?\Z")
RE_SP_ADJUST = re.compile(r"(?<![\w>.])(?:r1 = r1 \+ \(int64_t\)\((" + RE_NUMBER + r")\)|r1 \+= (" + RE_NUMBER + r"));")
RE_SP_WRITE = re.compile(r"(?<![\w>.])r1\s*(?:=(?!=)|[+\-*/%&|^]=|<<=|>>=|\+\+|--)|(?:\+\+|--|&)r1\b")

RE_VECTOR_NAME = re.compile(r"\bv\d+\b|\bvr\[")
RE_VMX = re.compile(r"(?:\(void\))?vmx_(\w+)\((.*)\);\Z")
RE_VMX_RECORD = re.compile(r"\{ uint32_t _c6 = vmx_(\w+)\((.*)\); cr\d = _c6; \}\Z")
RE_REGISTER = re.compile(r"&v(\d+)\Z")
RE_SPLAT = re.compile(r"\{ uint32_t\* d = \(uint32_t\*\)&v(\d+); uint32_t val = \(\(uint32_t\*\)&v(\d+)\)\[\d\]; "
                      r"d\[0\] = d\[1\] = d\[2\] = d\[3\] = val; \}\Z")
RE_SLDOI = re.compile(r"\{ uint8_t tmp\[32\]; memcpy\(tmp, &v(\d+), 16\); memcpy\(tmp\+16, &v(\d+), 16\); "
                      r"memcpy\(&v(\d+), tmp \+ (\d+), 16\); \}\Z")
RE_MERGE = re.compile(r"\{ uint32_t\* d=\(uint32_t\*\)&v(\d+); uint32_t\* a=\(uint32_t\*\)&v(\d+); "
                      r"uint32_t\* b=\(uint32_t\*\)&v(\d+); uint32_t t\[4\]; (?:t\[\d\]=[ab]\[\d\]; )+memcpy\(d, t, 16\); \}\Z")
RE_LOGIC = re.compile(r"\{ uint64_t\* d ?= ?\(uint64_t\*\)&v(\d+); uint64_t\* a ?= ?\(uint64_t\*\)&v(\d+); "
                      r"uint64_t\* b ?= ?\(uint64_t\*\)&v(\d+); (.*) \}\Z")
RE_SELECT = re.compile(r"uint64_t\* c ?= ?\(uint64_t\*\)&v(\d+); d\[0\]=\(a\[0\]&~c\[0\]\)\|\(b\[0\]&c\[0\]\); "
                       r"d\[1\]=\(a\[1\]&~c\[1\]\)\|\(b\[1\]&c\[1\]\);\Z")
LOGIC_BODIES = {
    "d[0] = a[0] ^ b[0]; d[1] = a[1] ^ b[1];": "xor",
    "for(int i=0;i<2;i++) d[i]=a[i]&b[i];": "and",
    "d[0]=a[0]&~b[0]; d[1]=a[1]&~b[1];": "andc",
}
RE_SPLAT_IMMEDIATE_W = re.compile(r"\{ uint32_t v\[4\]; for\(int i=0;i<4;i\+\+\) v\[i\]=\(uint32_t\)\(int32_t\)(-?\d+); "
                                  r"ppu_vstu4\(&v(\d+),v\); \}\Z")
RE_SPLAT_IMMEDIATE_H = re.compile(r"\{ uint8_t\* p=\(uint8_t\*\)&v(\d+); uint16_t hv=\(uint16_t\)\(\(int16_t\)(-?\d+)\); "
                                  r"for\(int i=0;i<8;i\+\+\)\{ p\[i\*2\]=\(uint8_t\)\(hv>>8\); p\[i\*2\+1\]=\(uint8_t\)hv; \} \}\Z")
RE_FILL = re.compile(r"\{ memset\(&v(\d+), \(uint8_t\)(\d+), 16\); \}\Z")
RE_KILLS = (
    re.compile(r"\{ uint64_t ea = [^;]*; vm_raw_ld16\(&v(\d+), ea\); \}\Z"),
    re.compile(r"hz_anim_permute(?:_pair)?\(&v(\d+), [^;]*\);\Z"),
    re.compile(r"\{ uint8_t b = \(uint8_t\)\([^;]*\); for \(int i = 0; i < 16; i\+\+\) \(\(uint8_t\*\)&v(\d+)\)\[i\] = b \+ i; \}\Z"),
    re.compile(r"\{ uint8_t\* a = \(uint8_t\*\)&v\d+; uint8_t\* b = \(uint8_t\*\)&v\d+; uint8_t\* c = \(uint8_t\*\)&v\d+; "
               r"uint8_t\* d = \(uint8_t\*\)&v(\d+); uint8_t tmp\[16\]; for [^{}]*\{[^{}]*\} memcpy\(d, tmp, 16\); \}\Z"),
    re.compile(r"\{ uint64_t ea = [^;]*; ea &= ~\dULL; memset\(&v(\d+), 0, 16\); \{ [^{}]* \} \}\Z"),
)
RE_KEEPS = (
    re.compile(r"\{ uint64_t ea = [^;]*; vm_raw_st16\(ea, &v\d+\); \}\Z"),
    re.compile(r"ctx->vr\[\d+\] = v\d+;\Z"),
)

# op -> (macro, source count, the facts its form reads)
FORMS = {
    "vmaddfp": ("PPU_CG_VMADDFP", 3, FL | CN),
    "vnmsubfp": ("PPU_CG_VNMSUBFP", 3, FL),
    "vaddfp": ("PPU_CG_VADDFP", 2, FL | CN),
    "vsubfp": ("PPU_CG_VSUBFP", 2, FL | CN),
    "vrefp": ("PPU_CG_VREFP", 1, FL | QN),
    "vrsqrtefp": ("PPU_CG_VRSQRTEFP", 1, FL | QN),
    "vcmpeqfp": ("PPU_CG_VCMPEQFP", 2, FL),
    "vcmpgefp": ("PPU_CG_VCMPGEFP", 2, FL),
    "vcmpgtfp": ("PPU_CG_VCMPGTFP", 2, FL),
}
COMPARES = ("vcmpeqfp", "vcmpgefp", "vcmpgtfp", "vcmpequw", "vcmpgtsw", "vcmpgtuw")
RE_UNDO_STORE = re.compile(r"ppu_sr_st(8|16|32|64)\(&_mm, _cg_s, ")
RE_UNDO_VMX = re.compile(r"PPU_CG_([A-Z]+)\(((?:&v\d+, )+)ctx->vscr(?:, \d+u)+\)")
RE_VSCR_OK = re.compile(r"vmx_vct[su]xs\(&v\d+, &v\d+, \d+, &ctx->vscr\)|, ctx->vscr\)")
RE_VSCR_WRITE = re.compile(r"\bvscr\s*(?:=(?!=)|[+\-*/%&|^]=|\+\+|--)|mtvscr\s*\(")


class Refused(Exception):
    pass


def mask_comments(lines):
    """Every line with comments and literals blanked, the columns unchanged."""
    out, in_comment = [], False
    token = re.compile(r'/\*|//|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'')
    for line in lines:
        chars, i = list(line), 0
        while i < len(line):
            if in_comment:
                end = line.find("*/", i)
                stop = len(line) if end < 0 else end + 2
                chars[i:stop] = " " * (stop - i)
                in_comment, i = end < 0, stop
                continue
            found = token.search(line, i)
            if not found:
                break
            if found.group() == "/*":
                chars[found.start():found.end()] = "  "
                in_comment, i = True, found.end()
            elif found.group() == "//":
                chars[found.start():] = " " * (len(line) - found.start())
                break
            else:
                chars[found.start() + 1:found.end() - 1] = " " * (found.end() - found.start() - 2)
                i = found.end()
        out.append("".join(chars))
    return out


def terminated(code):
    return code[-1] in ";{}:" or code.startswith("#") or bool(RE_PREAMBLE_WORDS.match(code))


class Line:
    def __init__(self, masked, previous_terminated, preprocessor_depth):
        self.masked = masked
        self.code = masked.strip()
        self.preprocessor = self.code.startswith("#")
        self.hand = preprocessor_depth > 0 or self.preprocessor or "hz_menu" in self.code
        self.continuation = not previous_terminated
        self.terminated = not self.code or terminated(self.code)
        self.label = bool(RE_LABEL.match(self.code))
        self.unbalanced = self.code.count("{") != self.code.count("}")
        self.call = bool(RE_CTX_ARG.search(self.code)) or any(
            not RE_LEAF.match(name) for name in RE_CALLED.findall(self.code))
        self.control = bool(RE_CONTROL.search(self.code))


def body_lines(masked, start, end):
    result, previous, depth = [], True, 0
    for i in range(start, end):
        code = masked[i].strip()
        if code.startswith("#endif"):
            depth -= 1
        line = Line(masked[i], previous, depth)
        if code.startswith("#if"):
            depth += 1
        result.append(line)
        if code:
            previous = line.terminated
    return result


def first_argument(text, start):
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
        elif text[i] == "," and depth == 0:
            return text[start:i].strip()
    return ""


# ---- part A --------------------------------------------------------------------------------------------------------

def straight(line):
    if (line.continuation or not line.terminated or line.hand or line.label or line.unbalanced or line.call
            or line.control):
        return False
    return len(RE_SP_WRITE.findall(line.masked)) == len(RE_SP_ADJUST.findall(line.masked))


class Stretch:
    def __init__(self):
        self.stores = []          # (line index, column, width, offset from r1 at the stretch's start)
        self.delta = 0
        self.line_delta = {}      # line index -> r1 delta at the start of the line

    def add(self, index, line):
        self.line_delta[index] = self.delta
        events = []
        for match in RE_SP_ADJUST.finditer(line.masked):
            events.append((match.end(), "adjust", int(match.group(1) or match.group(2), 0)))
        for match in RE_STORE.finditer(line.masked):
            address = RE_SP_ADDRESS.match(first_argument(line.masked, match.end()))
            if address:
                events.append((match.start(), "store", (match.start(), int(match.group(1)) // 8,
                                                        int(address.group(1) or "0", 0))))
        for _, kind, value in sorted(events, key=lambda event: event[0]):
            if kind == "adjust":
                self.delta += value
            else:
                column, width, constant = value
                self.stores.append((index, column, width, self.delta + constant))


def group_stores(lines, edits, stats, refusals):
    stretches, current = [], Stretch()
    for index, line in enumerate(lines):
        if not line.code:
            continue
        if straight(line):
            current.add(index, line)
        else:
            stretches.append(current)
            current = Stretch()
    stretches.append(current)
    grouped = False
    for stretch in stretches:
        stores = stretch.stores
        if not stores:
            continue
        stats["stack_stores"] += len(stores)
        if len(stores) < GROUP_MIN_STORES:
            refusals["stores: fewer than three in the stretch"] += len(stores)
            continue
        low = min(offset for _, _, _, offset in stores)
        length = max(offset + width for _, _, width, offset in stores) - low
        if length > GROUP_MAX_SPAN:
            refusals["stores: group wider than 4088 bytes"] += len(stores)
            continue
        first, last = stores[0][0], stores[-1][0]
        constant = low - stretch.line_delta[first]
        table = ", ".join(str(((offset - low) << 4) | width) for _, _, width, offset in stores)
        edits.before[first].append("    _cg_lo = (uint32_t)(r1 + (%d)); _cg_s = ppu_sr_begin(_cg_lo, %du); %s"
                                   % (constant, length, MARK))
        edits.after[last].append("    { static const uint16_t _cg_o[] = {%s}; ppu_sr_end(_cg_s, _cg_lo, %du, _cg_o, %d); } %s"
                                 % (table, length, len(stores), MARK))
        for index, column, width, _ in stores:
            name = "vm_write%d(" % (width * 8)
            edits.replace[index].append((column, column + len(name), "ppu_sr_st%d(&_mm, _cg_s, " % (width * 8)))
        stats["groups"] += 1
        stats["grouped_stores"] += len(stores)
        grouped = True
    return grouped


# ---- part B --------------------------------------------------------------------------------------------------------

def result_facts(op, inputs):
    if op in ("vmaddfp", "vnmsubfp", "vcfsx", "vcfux"):
        return FL | CN | QN
    if op in ("vaddfp", "vsubfp", "vmaxfp", "vminfp", "vrefp", "vrsqrtefp"):
        both_canonical = bool(inputs) and all(facts & CN for facts in inputs)
        return FL | QN | (CN if both_canonical else 0)
    if op in COMPARES:
        return LM
    return 0


def skips_something(op, inputs):
    if op == "vmaddfp":
        return any(f & FL for f in inputs) or all(f & CN for f in inputs)
    if op in ("vaddfp", "vsubfp"):
        return any(f & FL for f in inputs) or all(f & CN for f in inputs)
    if op in ("vrefp", "vrsqrtefp"):
        return bool(inputs[0] & (FL | QN))
    return any(f & FL for f in inputs)


def logic_facts(kind, a, b, a_name, b_name):
    if kind == "xor":
        return ALL_FACTS if a_name == b_name else 0
    if kind == "and":
        return (b if a & LM else 0) | (a if b & LM else 0)
    return a if b & LM else 0


class Vectors:
    def __init__(self):
        self.facts = {}

    def get(self, register):
        return self.facts.get(register, 0)

    def forget(self):
        self.facts.clear()

    def vmx(self, match, line, index, edits, stats):
        op, arguments = match.group(1), match.group(2).split(", ")
        destination = RE_REGISTER.match(arguments[0])
        if not destination:
            self.forget()
            return False
        inputs = [self.get(r.group(1)) for r in map(RE_REGISTER.match, arguments[1:]) if r]
        rewritten = False
        form = FORMS.get(op)
        if form:
            macro, sources, reads = form
            stats["vmx_candidates"] += 1
            shape_ok = (len(inputs) == sources and len(arguments) == sources + 2 and arguments[-1] == "ctx->vscr")
            if shape_ok:
                if op in ("vaddfp", "vsubfp") and all(f & QN for f in inputs) and not all(f & CN for f in inputs):
                    stats["add_sub_quiet_but_not_canonical"] += 1
                if skips_something(op, inputs):
                    start = line.masked.index("vmx_%s(" % op)
                    end = line.masked.index("ctx->vscr)", start) + len("ctx->vscr)")
                    text = "%s(%s, ctx->vscr, %s)" % (
                        macro, ", ".join(arguments[:-1]), ", ".join("%du" % (f & reads) for f in inputs))
                    edits.replace[index].append((start, end, text))
                    stats["vmx_rewritten_" + op] += 1
                    rewritten = True
        self.facts[destination.group(1)] = result_facts(op, inputs)
        return rewritten

    def statement(self, line, index, edits, stats):
        """Track one straight-line statement; True when it was rewritten."""
        code = line.code
        match = RE_VMX.match(code) or RE_VMX_RECORD.match(code)
        if match:
            return self.vmx(match, line, index, edits, stats)
        match = RE_SPLAT.match(code)
        if match:
            self.facts[match.group(1)] = self.get(match.group(2))
            return False
        match = RE_SLDOI.match(code)
        if match:
            a, b, d, shift = match.groups()
            whole_words = int(shift) % 4 == 0
            self.facts[d] = (self.get(a) & self.get(b)) if whole_words else 0
            return False
        match = RE_MERGE.match(code)
        if match:
            self.facts[match.group(1)] = self.get(match.group(2)) & self.get(match.group(3))
            return False
        match = RE_LOGIC.match(code)
        if match:
            d, a, b, body = match.groups()
            select = RE_SELECT.match(body)
            if select:
                c = select.group(1)
                self.facts[d] = (self.get(a) & self.get(b)) if self.get(c) & LM else 0
            elif body in LOGIC_BODIES:
                self.facts[d] = logic_facts(LOGIC_BODIES[body], self.get(a), self.get(b), a, b)
            else:
                self.facts[d] = 0
            return False
        match = RE_SPLAT_IMMEDIATE_W.match(code) or RE_SPLAT_IMMEDIATE_H.match(code)
        if match:
            word = match.re is RE_SPLAT_IMMEDIATE_W
            value, d = (match.group(1), match.group(2)) if word else (match.group(2), match.group(1))
            self.facts[d] = {0: ALL_FACTS, -1: LM}.get(int(value), 0)
            return False
        match = RE_FILL.match(code)
        if match:
            self.facts[match.group(1)] = {0: ALL_FACTS, 255: LM}.get(int(match.group(2)), 0)
            return False
        for pattern in RE_KILLS:
            match = pattern.match(code)
            if match:
                self.facts.pop(match.group(1), None)
                return False
        if any(pattern.match(code) for pattern in RE_KEEPS):
            return False
        if RE_VECTOR_NAME.search(code) or line.call or line.unbalanced or code in ("{", "}"):
            self.forget()
        return False


def prove_vectors(lines, edits, stats):
    vectors, rewritten = Vectors(), False
    for index, line in enumerate(lines):
        if not line.code:
            continue
        if line.continuation or line.preprocessor or line.label or line.hand or not line.terminated:
            vectors.forget()
        else:
            rewritten |= vectors.statement(line, index, edits, stats)
        if line.call:
            vectors.forget()
    return rewritten


# ---- units ---------------------------------------------------------------------------------------------------------

class Edits:
    def __init__(self):
        self.before = collections.defaultdict(list)
        self.after = collections.defaultdict(list)
        self.replace = collections.defaultdict(list)


def check_vscr(name, function, lines):
    for line in lines:
        if "vscr" in line.masked and "vscr" in RE_VSCR_OK.sub("", line.masked):
            raise Refused("%s %s: VSCR used in an unknown way: %s" % (name, function, line.code[:160]))


def skip_list():
    path = Path(__file__).with_name(SKIP_FILE)
    text = path.read_text() if path.exists() else ""
    return {tuple(words) for words in (line.split("#")[0].split() for line in text.split("\n")) if words}


def rewrite_function(name, function, lines, parts, stats, refusals, skipped=frozenset()):
    check_vscr(name, function, lines)
    for part in parts:
        if (part, function) in skipped:
            refusals["%s: function on the skip list" % part] += 1
    parts = [part for part in parts if (part, function) not in skipped]
    edits = Edits()
    snapshot = next((i for i, l in enumerate(lines) if l.code == "PPU_MM_SNAP"), None)
    declarations = []
    if "stores" in parts:
        if snapshot is None:
            refusals["stores: function without PPU_MM_SNAP"] += sum(
                len(RE_STORE.findall(l.masked)) for l in lines)
        elif group_stores(lines, edits, stats, refusals):
            declarations.append("    int _cg_s; uint32_t _cg_lo; %s" % MARK)
    rewritten_vectors = "vmx" in parts and prove_vectors(lines, edits, stats)
    if declarations or rewritten_vectors:
        declarations.append("    ppu_cg_hello(); %s" % MARK)
        stats["functions_rewritten"] += 1
    return edits, declarations, snapshot


def undo(text):
    """The input again from a rewritten unit: drop the marked lines, restore the renamed calls."""
    kept = [line for line in text.split("\n") if not line.endswith(MARK)]
    result = []
    for line in kept:
        line = RE_UNDO_STORE.sub(r"vm_write\1(", line)
        line = RE_UNDO_VMX.sub(lambda m: "vmx_%s(%sctx->vscr)" % (m.group(1).lower(), m.group(2)), line)
        result.append(line)
    return "\n".join(result)


def rewrite_unit(name, text, mode, parts, stats, refusals, skipped=frozenset()):
    if "ppu_codegen.h" in text or MARK in text:
        raise Refused("%s: already rewritten" % name)
    raw = text.split("\n")
    masked = mask_comments(raw)
    for line in masked:
        if RE_VSCR_WRITE.search(line):
            raise Refused("%s: VSCR writer: %s" % (name, line.strip()[:160]))
    include = next((i for i, l in enumerate(raw) if RE_VMX_INCLUDE.match(l)), None)
    if include is None:
        raise Refused('%s: no #include "ppu_vmx.h"' % name)

    output_before = collections.defaultdict(list)
    output_after = collections.defaultdict(list)
    replaced = {}
    changed = False
    i = 0
    while i < len(raw):
        head = RE_HEAD.match(masked[i].rstrip())
        if not head:
            i += 1
            continue
        end = next((j for j in range(i + 1, len(raw)) if raw[j] == "}"), None)
        if end is None:
            raise Refused("%s: %s has no closing line" % (name, head.group(1)))
        lines = body_lines(masked, i + 1, end)
        edits, declarations, snapshot = rewrite_function(name, head.group(1), lines, parts, stats, refusals, skipped)
        base = i + 1
        if declarations:
            changed = True
            output_after[i if snapshot is None else base + snapshot].extend(declarations)
        for index, items in edits.before.items():
            output_before[base + index].extend(items)
        for index, items in edits.after.items():
            output_after[base + index].extend(items)
        for index, items in edits.replace.items():
            line = raw[base + index]
            for start, stop, new in sorted(items, reverse=True):
                line = line[:start] + new + line[stop:]
            replaced[base + index] = line
        i = end + 1
    if not changed:
        return text
    output_after[include].extend(["#define PPU_CG %d %s" % (mode, MARK),
                                  '#define PPU_CG_PARTS_STR "%s" %s' % (",".join(parts), MARK),
                                  '#include "ppu_codegen.h" %s' % MARK])
    out = []
    for i, line in enumerate(raw):
        out.extend(output_before.get(i, ()))
        out.append(replaced.get(i, line))
        out.extend(output_after.get(i, ()))
    result = "\n".join(out)
    if undo(result) != text:
        raise Refused("%s: undoing the rewrite does not give the input back" % name)
    stats["units_touched"] += 1
    stats["lines_renamed"] += len(replaced)
    if any("hz_" in raw[k] for k in replaced):
        raise Refused("%s: a line naming a hz_ symbol would change" % name)
    return result


def run(source, output, mode, parts, only=None):
    source, output = Path(source), Path(output)
    if mode not in (0, 1, 2) or not parts or any(p not in PARTS for p in parts):
        raise Refused("mode must be 0, 1 or 2 and parts a list of %s" % ",".join(PARTS))
    if source.resolve() == output.resolve():
        raise Refused("the output folder is the source folder")
    if output.exists() and any(output.iterdir()):
        raise Refused("%s is not empty" % output)
    output.mkdir(parents=True, exist_ok=True)
    stats, refusals, skipped = collections.Counter(), collections.Counter(), skip_list()
    for path in sorted(source.iterdir()):
        if not path.is_file():
            continue
        target = output / path.name
        if mode == 0 or not RE_UNIT.fullmatch(path.name) or (only and path.name not in only):
            shutil.copyfile(path, target)
            continue
        text = path.read_bytes().decode("utf-8", "surrogateescape")
        result = rewrite_unit(path.name, text, mode, parts, stats, refusals, skipped)
        target.write_bytes(result.encode("utf-8", "surrogateescape"))
        stats["units_read"] += 1
    return stats, refusals


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source")
    parser.add_argument("output")
    parser.add_argument("--mode", type=int, default=int(os.environ.get("PPU_CG", "0")))
    parser.add_argument("--parts", default=os.environ.get("PPU_CG_PARTS", ",".join(PARTS)))
    parser.add_argument("--only", nargs="*")
    parser.add_argument("--report")
    args = parser.parse_args(argv)
    parts = [p for p in args.parts.split(",") if p]
    try:
        stats, refusals = run(args.source, args.output, args.mode, parts, args.only)
    except Refused as error:
        print("ppu_codegen_post: %s" % error, file=sys.stderr)
        return 1
    report = {"mode": args.mode, "parts": parts, "counts": dict(sorted(stats.items())),
              "refused": dict(sorted(refusals.items()))}
    print(json.dumps(report, indent=1))
    if args.report:
        Path(args.report).write_text(json.dumps(report, indent=1) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
