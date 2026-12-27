#!/usr/bin/env python3
"""mutate_gen220.py <generated .inc> <mutant number>: put ONE deliberate bug into (a copy of) the generated ray-query native; the differential test must fail.
Exit 3 when the mutant is not applicable (text not found). Mutant 0 lists them. (The shape follows mutate_gen.py of job 217's kernels; the text is the
memory-resident form of gen220k.py: ctx->gpr[n] statements, call-outs that run the lifted callee, the exact copy after the marker comment.)
In form 1 (--loop-locals) the statements on the locals are read as their ctx->gpr[n] spelling, mutated, and written back as locals."""
import difflib, os, re, sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from gen220k import to_locals

MUT = {}


def mutant(n, what):
    def deco(f):
        MUT[n] = (what, f)
        return f
    return deco


def all_sub(pat, repl, s, flags=0):
    t, n = re.subn(pat, repl, s, flags=flags)
    if not n:
        sys.exit(3)
    return t


def first_sub(pat, repl, s, flags=0):
    m = re.search(pat, s, flags)
    if not m:
        sys.exit(3)
    return s[:m.start()] + (repl(m) if callable(repl) else repl) + s[m.end():]


def parts(s):
    """(the fast copy, the exact copy): the exact copy starts at its marker comment"""
    i = s.index("/* ---- the exact copy")
    return s[:i], s[i:]


G = r"ctx->gpr\[(\d+)\]"


def force_g(s):
    """every call-out leaves for the exact copy after its call (the equivalent mutant 24): the exact copy then runs nearly the whole function, so a bug in it is seen"""
    return all_sub(r"if \(__builtin_expect\(\(\(uint32_t\)[^\n]*\) != 0, 0\)\) \{", "if (1) {", s)


@mutant(1, "a lane shuffle takes another lane (first K_SHW use)")
def m1(s):
    return first_sub(r"K_SHW\((ctx->gpr\[\d+\]), (\S+), (\d), (\d), (\d), (\d)\)", lambda m: "K_SHW(%s, %s, %d, %s, %s, %s)" % (m.group(1), m.group(2), (int(m.group(3)) + 1) % 8, m.group(4), m.group(5), m.group(6)), s)


@mutant(2, "a word rotate by one word too many (first K_ROTW use)")
def m2(s):
    return first_sub(r"K_ROTW\((ctx->gpr\[\d+\]), (\d)\)", lambda m: "K_ROTW(%s, %d)" % (m.group(1), (int(m.group(2)) + 1) % 4), s)


@mutant(3, "a byte rotate by one byte too many (every spu_rotqbyi with a literal amount, both copies)")
def m3(s):
    return all_sub(r"spu_rotqbyi\((ctx->gpr\[\d+\]), (\d+)\)", lambda m: "spu_rotqbyi(%s, %d)" % (m.group(1), (int(m.group(2)) + 1) % 16), s)


@mutant(4, "a constant shufb pattern of the byte form has a wrong word (every spu_shufb(a, b, K128(...)))")
def m4(s):
    return all_sub(r"spu_shufb\((ctx->gpr\[\d+\]), ([^,]+), K128\(0x([0-9A-F]{8})U", lambda m: "spu_shufb(%s, %s, K128(0x%08XU" % (m.group(1), m.group(2), int(m.group(3), 16) ^ 0x04040404), s)


@mutant(5, "a multiply-add of the fast copy is a multiply-subtract (every spu_fma_spec before the exact copy)")
def m5(s):
    f, g = parts(s)
    return all_sub(r"spu_fma_spec\(", lambda m: "spu_fms_spec(", f) + g


@mutant(6, "the lean twin of a float run is wrong (first spu_fm_lean use)")
def m6(s):
    return first_sub(r"spu_fm_lean\(", "spu_fa_lean(", s)


@mutant(7, "the result register is taken from another register (the epilogue's r3 = r12)")
def m7(s):
    return first_sub(r"ctx->gpr\[3\] = spu_ori\(ctx->gpr\[12\], 0\);", "ctx->gpr[3] = spu_ori(ctx->gpr[13], 0);", s)


@mutant(8, "a callee-saved register (r90) is not restored by the epilogue (its reload is removed)")
def m8(s):
    return first_sub(r"    ctx->gpr\[90\] = spu_ls_read128\(ctx, ctx->gpr\[1\]\._u32\[0\] \+ -0xB0\);\n", "", s)


@mutant(9, "the alignment assumption on r3 is not checked")
def m9(s):
    return first_sub(r"if \(ctx->gpr\[3\]\._u32\[0\] & 15u\) \{ K_PRE_FAIL\(K_ID_\w+\); return 0; \}", "if (0) { return 0; }", s)


@mutant(10, "the alignment assumption on r1 is not checked")
def m10(s):
    return first_sub(r"if \(ctx->gpr\[1\]\._u32\[0\] & 15u\) \{ K_PRE_FAIL\(K_ID_\w+\); return 0; \}", "if (0) { return 0; }", s)


@mutant(11, "a call-out does not call its callee (the first call of the lifted 0x5EE0 / its twin)")
def m11(s):
    return first_sub(r"jobmod_\w+_spu_func_(?:00005EE0|0000F7A0)\(ctx\); ", "", s)


@mutant(12, "a spill store of the prologue is dropped (the first r80 spill)")
def m12(s):
    return first_sub(r"    spu_ls_write128\(ctx, ctx->gpr\[1\]\._u32\[0\] \+ -0x10, ctx->gpr\[80\]\);\n", "", s)


@mutant(13, "a conditional branch is inverted (the first == 0 test on a halfword)")
def m13(s):
    return first_sub(r"if \(ctx->gpr\[(\d+)\]\._u16\[0\] == 0\) goto", lambda m: "if (ctx->gpr[%s]._u16[0] != 0) goto" % m.group(1), s)


@mutant(14, "a call-out makes no drain (the first spu_drain_call of a call-out of the DMA wrapper)")
def m14(s):
    return first_sub(r"(jobmod_\w+_spu_func_(?:000091B8|000123F8)\(ctx\); )spu_drain_call\(ctx, 0x[0-9A-F]+\); ", lambda m: m.group(1), s)


@mutant(15, "no fact is checked after a call-out (the register comparisons are removed)")
def m15(s):
    s = all_sub(r"\(uint32_t\)\(\(ctx->gpr\[\d+\]\._u32\[0\] != \(uint32_t\)\(E_r\d+ \+ 0x[0-9A-F]{8}U\)\)\)", "0", s)
    return all_sub(r"\(uint32_t\)\(K_NE4\(ctx->gpr\[\d+\], [^)]*\)\)", "0", s)


@mutant(16, "a call-out does not count the host call depth (the first host_depth++ of a call-out)")
def m16(s):
    return first_sub(r"(const int32_t _si = \(int32_t\)ctx->image_id; )ctx->host_depth\+\+; ", lambda m: m.group(1), s)


@mutant(17, "a float lane of the exact copy is wrong (the first spu_fa_spec of the exact copy becomes a subtract; every call-out leaves for the exact copy at once)")
def m17(s):
    f, g = parts(force_g(s))
    return f + first_sub(r"spu_fa_spec\(", "spu_fs_spec(", g)


@mutant(18, "the exact copy is wrong: an add of the exact copy changes (the first spu_ai with a positive immediate after the marker; every call-out leaves for the exact copy at once)")
def m18(s):
    f, g = parts(force_g(s))
    return f + first_sub(r"(spu_ai\(ctx->gpr\[\d+\], )(\d+)\)", lambda m: "%s%d)" % (m.group(1), int(m.group(2)) + 1), g)


@mutant(19, "a call-out of the exact copy does not call its callee (the first call of the DMA wrapper after the marker; every call-out leaves for the exact copy at once)")
def m19(s):
    f, g = parts(force_g(s))
    return f + first_sub(r"jobmod_\w+_spu_func_(?:000091B8|000123F8)\(ctx\); ", "", g)


@mutant(20, "a store of constant address uses another address (the first store at 0xA1F0 / 0x13CB0)")
def m20(s):
    return first_sub(r"spu_ls_write128\(ctx, 0xA1F0, ", "spu_ls_write128(ctx, 0xA200, ", s) if "spu_ls_write128(ctx, 0xA1F0, " in s else first_sub(r"spu_ls_write128\(ctx, 0x13CB0, ", "spu_ls_write128(ctx, 0x13CC0, ", s)


@mutant(21, "a speculative float run never falls back (the first SPU_SPEC_OK test of the fast copy always succeeds)")
def m21(s):
    f, g = parts(s)
    return first_sub(r"if \(__builtin_expect\(SPU_SPEC_OK\(sa\), 1\)\)", "if (1)", f) + g


@mutant(22, "the generated function loses a statement (the first r11 = r112 << 2)")
def m22(s):
    return first_sub(r"    ctx->gpr\[11\] = spu_shli\(ctx->gpr\[112\], 2\);\n", "", s)


@mutant(23, "a fold of an insert mask is wrong (every K128 constant assigned to a register: word 0 changed)")
def m23(s):
    return all_sub(r"ctx->gpr\[(\d+)\] = K128\(0x([0-9A-F]{8})U", lambda m: "ctx->gpr[%s] = K128(0x%08XU" % (m.group(1), int(m.group(2), 16) ^ 0x00000004), s)


@mutant(24, "NOT A BUG (must still pass): every call-out leaves for the exact copy after its call")
def m24(s):
    return force_g(s)


def drop_write_backs(s, why):
    return all_sub(r"^[ \t]*ctx->gpr\[\d+\] = K_U\(s\d+\);   /\* write-back: %s \*/\n" % why, "", s, flags=re.M)


@mutant(25, "form 1: nothing is written back before the call-outs of 0x5EE0")
def m25(s):
    return drop_write_backs(s, "call-out 0x5EE0")


def force_late(s):
    """every fifth call of the DMA wrapper leaves for the exact copy, so the run leaves from the middle of the loop, with locals that differ from the context"""
    s = first_sub(r"static int k220_7470_f1\(spu_context\* ctx\)\n\{\n", lambda m: m.group(0) + "    static unsigned k_late;\n", "\n" + s)[1:]
    return all_sub(r"if \(__builtin_expect\(\(0\) != 0, 0\)\) \{", "if (++k_late % 5u == 0) {", s)


@mutant(26, "form 1: nothing is written back before the run goes on in the exact copy (every fifth DMA wrapper call leaves)")
def m26(s):
    return drop_write_backs(force_late(s), "exact copy")


@mutant(27, "form 1: nothing is written back at the loop's exits")
def m27(s):
    return drop_write_backs(s, "loop exit")


@mutant(28, "form 1: nothing is written back before the plane cache stores its entry (needs PS3_NATIVE_J220_PLANES=1)")
def m28(s):
    return drop_write_backs(s, "plane store")


SYNC = re.compile(r"^\s*(s\d+ = K_V\(ctx->gpr\[\d+\]\);|ctx->gpr\[\d+\] = K_U\(s\d+\);.*|kv4 .*)$")


def plain(line):
    if SYNC.match(line):
        return line
    line = re.sub(r"\bs(\d+) = K_V\(([^;]*)\);", r"ctx->gpr[\1] = \2;", line)
    line = re.sub(r"K_U\(s(\d+)\)", r"ctx->gpr[\1]", line)
    return re.sub(r"\bs(\d+)\[(\d)\]", r"ctx->gpr[\1]._u32[\2]", line)


def mutate(body, fn):
    """fn on the ctx->gpr[n] spelling; a line it changes goes back to the locals when it had them"""
    old = body.split("\n")
    seen = [plain(x) for x in old]
    new = fn("\n".join(seen)).split("\n")
    out = []
    for op, i1, i2, j1, j2 in difflib.SequenceMatcher(None, seen, new, autojunk=False).get_opcodes():
        if op == "equal":
            out.extend(old[i1:i2])
        else:
            local = any(old[i] != seen[i] for i in range(i1, i2))
            out.extend(to_locals(x) if local else x for x in new[j1:j2])
    return "\n".join(out)


@mutant(29, "NOT A BUG (must still pass): every fifth DMA wrapper call leaves for the exact copy")
def m29(s):
    return force_late(s)


EQUIVALENT = {24, 29}

if __name__ == "__main__":
    path, n = sys.argv[1], int(sys.argv[2])
    if n == 0:
        for k, (w, _) in sorted(MUT.items()):
            print(k, w)
        sys.exit(0)
    s = open(path).read()
    cut = s.index("\nstatic int k2")            # the mutants change the function, not the shared helper macros above it
    head, body = s[:cut], s[cut:]
    t = mutate(body, MUT[n][1])
    if t == body:
        sys.exit(3)
    open(path, "w").write(head + t)
    print("MUTANT %d: %s" % (n, MUT[n][0]))
