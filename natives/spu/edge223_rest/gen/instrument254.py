#!/usr/bin/env python3
"""instrument254.py <edge223_rest_k_5740.inc> [--write] [--check]

Adds, to the committed generated driver of the lifted function 0x5740 (the text the generator wrote for the
previous release, whose sha256 is BASE_SHA256), two kinds of lines. Every added line ends in the marker /* k254 */,
so the committed text is recovered by dropping them (strip()); --check proves that and that the added lines are
exactly what this script produces.

  1. the span hooks of the split timers (natives/spu/edge223_trace.h): K254_OPEN / K254_CLOSE around each call out to
     a lifted function and around each DMA command and tag wait, K254_INNER_BEGIN / K254_INNER_END around the
     callee and its drain. Each hook tests a flag read once at the top of the driver (the segment is being sampled),
     so an unsampled segment pays one predictable branch per hook.
  2. the lean alternatives (K_LEAN): at the call-out sites listed in LEAN_SITES, an #if K_LEAN block that does the
     callee's work in place of the register round trip through the context, ahead of the original call-out, which
     stays as the #else text (and as the fall-back of an alternative that declines an input).

The driver is compiled twice, K_LEAN 0 (the committed behaviour) and K_LEAN 1 (edge223_rest_k_all.inc)."""
import hashlib, re, sys
sys.path.insert(0, __file__.rsplit("/", 1)[0])

BASE_SHA256 = "85961ee00b6ea5aa1c20c09c93b0bc988c217cde6552c8e9816c6bf455a20dc6"
MARK = "/* k254 */"
FUNCTION_HEAD = "static int k_5740(spu_context* ctx)"
CALLOUT_SLOT = {
    "00005490": "EDGE254_BONES", "000041F8": "EDGE254_BLEND", "000083C8": "EDGE254_FORMAT", "00007570": "EDGE254_INDEX_PUT",
    "000042E8": "EDGE254_ENCODE", "000076C0": "EDGE254_VERTEX_PUT", "00006A40": "EDGE254_COMMAND_BUILD",
    "00004448": "EDGE254_DECODE", "0000D0A8": "EDGE254_SKIN", "0000D030": "EDGE254_INDEX", "0000A798": "EDGE254_A798",
}
FALLBACK_MACROS = [
    "#ifndef K254_OPEN",
    "#define K254_FLAG() 0",
    "#define K254_OPEN(flag) ((void)0)",
    "#define K254_CLOSE(flag, slot) ((void)0)",
    "#define K254_INNER_BEGIN(flag) ((void)0)",
    "#define K254_INNER_END(flag, slot) ((void)0)",
    "#endif",
    "#ifndef K_LEAN",
    "#define K_LEAN 0",
    "#endif",
]
CALLOUT_START = re.compile(r"^    \{   /\* call out to the lifted function 0x([0-9A-F]+) ")
CALLEE_LINE = re.compile(r"^        ctx->host_depth\+\+; jobmod_d0d15ec83992_ea2a0_spu_func_([0-9A-F]{8})\(ctx\); spu_drain_call\(")
CMD_LINE = re.compile(r"^    spu_wrch\(ctx, MFC_Cmd, R\[\d+\]\);$")
TAG_UPDATE_LINE = re.compile(r"^    spu_wrch\(ctx, MFC_WrTagUpdate, R\[\d+\]\);$")
TAG_STATUS_LINE = re.compile(r"^    R\[\d+\] = spu_rdch\(ctx, MFC_RdTagStat\);$")

def marked(line):
    return "%s %s" % (line, MARK)

def strip(text):
    kept, inside_lean = [], False
    for line in text.split("\n"):
        end = line.rstrip()
        if end.startswith("#if K_LEAN") and end.endswith(MARK):
            inside_lean = True
            continue
        if inside_lean:
            if end.startswith("#else") and end.endswith(MARK):
                inside_lean = False
            continue
        if end.endswith(MARK):
            continue
        kept.append(line)
    return "\n".join(kept)

def callout_block(lines, start):
    end = next(i for i in range(start + 1, len(lines)) if lines[i] == "    }")
    callees = [i for i in range(start + 1, end) if CALLEE_LINE.match(lines[i])]
    assert len(callees) == 1, "call out at line %d has %d callee lines" % (start + 1, len(callees))
    return end, callees[0]

def instrument_callout(lines, start, lean_blocks):
    callee = CALLOUT_START.match(lines[start]).group(1).zfill(8)
    slot = CALLOUT_SLOT[callee]
    end, callee_line = callout_block(lines, start)
    assert CALLEE_LINE.match(lines[callee_line]).group(1) == callee
    spans = [marked("    K254_OPEN(k_trace);")] + lines[start:callee_line]
    spans += [marked("        K254_INNER_BEGIN(k_trace);"), lines[callee_line],
              marked("        K254_INNER_END(k_trace, %s);" % slot)] + lines[callee_line + 1:end + 1]
    spans.append(marked("    K254_CLOSE(k_trace, %s);" % slot))
    lean = lean_blocks.get(callee)
    if lean is None:
        return spans, end
    guarded = [marked("#if K_LEAN")] + [marked(l) for l in lean(slot, spans)] + [marked("#else")] + spans + [marked("#endif")]
    return guarded, end

def instrument(text, lean_blocks):
    lines = text.split("\n")
    out, i = [], 0
    in_function = False
    while i < len(lines):
        line = lines[i]
        if line == "#endif" and i >= 3 and lines[i - 1] == "#define edge_probe_segment_end() ((void)0)":
            out.append(line)
            out += [marked(l) for l in FALLBACK_MACROS]
            i += 1
            continue
        if line == FUNCTION_HEAD:
            in_function = True
            out += [line, lines[i + 1], marked("    const int __attribute__((unused)) k_trace = K254_FLAG();")]
            assert lines[i + 1] == "{"
            i += 2
            continue
        if in_function and CALLOUT_START.match(line):
            block, end = instrument_callout(lines, i, lean_blocks)
            out += block
            i = end + 1
            continue
        if in_function and CMD_LINE.match(line):
            out += [marked("    K254_OPEN(k_trace);"), line, marked("    K254_CLOSE(k_trace, EDGE254_DMA_COMMAND);")]
            i += 1
            continue
        if in_function and TAG_UPDATE_LINE.match(line) and TAG_STATUS_LINE.match(lines[i + 1]):
            out += [marked("    K254_OPEN(k_trace);"), line, lines[i + 1], marked("    K254_CLOSE(k_trace, EDGE254_TAG_WAIT);")]
            i += 2
            continue
        out.append(line)
        i += 1
    return "\n".join(out)

LEAN_SITES = {}

def build(text):
    from lean254 import LEAN_BLOCKS
    return instrument(text, LEAN_BLOCKS)

if __name__ == "__main__":
    from cmd268 import strip_cmd268
    path = sys.argv[1]
    current = strip_cmd268(open(path).read())
    base = strip(current)
    digest = hashlib.sha256(base.encode()).hexdigest()
    if digest != BASE_SHA256:
        print("the text without the k254 lines is not the committed driver (sha256 %s)" % digest)
        sys.exit(1)
    rebuilt = build(base)
    if "--check" in sys.argv[2:]:
        same = rebuilt == current
        print("%s: committed driver recovered by strip(); added lines %s" % (path, "are what instrument254.py produces" if same else "DIFFER from instrument254.py"))
        sys.exit(0 if same else 1)
    if "--write" in sys.argv[2:]:
        open(path, "w").write(rebuilt)
        print("wrote %s: %d lines added" % (path, rebuilt.count("\n") - base.count("\n")))
