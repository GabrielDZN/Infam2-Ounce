"""blockmix.py -- a lifted float block that also moves quadwords, as a native: float operations on word 0, everything else on whole quadwords.

    python -I blockmix.py gen   <spu_recomp.c> <function> <label|-> <done label> <out.inc> <name> <exact regs>
    python -I blockmix.py check <spu_recomp.c> <function> <label|-> <done label> <inc>
    python -I blockmix.py float <spu_recomp.c> <function> <label|-> <done label>     the registers whose words 1..3 the native may change
                                                                                    (the list lanes.py B must be given)

blocktool.py's scalar generator cannot express loads, stores and byte shuffles. Here every statement stays itself; only the float operations
(and integer operations whose operands are all float results or constants) run on one 32-bit word, and a word that meets a whole-quadword
operation is splatted. Exactness: lanes.py A (word 0 of every result depends on word 0 of the inputs alone) and lanes.py B on the registers
`float` prints (nothing after the block observes their words 1..3); a store of a float-derived quadword stops the generator."""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from blocktool import OPS, digest, lean_block, split_args

FLOAT_OPS = set("fa fs fm fma fms fnms fi frest csflt cflts cfltu fcgt fceq fesd dfm frds".split())
DP = {"fesd": "aud_fesd1({0})", "dfm": "aud_dfm1({0}, {1})", "frds": "aud_frds1({0})"}
OPERAND = re.compile(r"ctx->gpr\[(\d+)\]|\b(L\d+_\d+)\b")
DONE_LINE = re.compile(r"spu_spec_done_\d+:;")


def statements(lines, fn, label, done):
    stmts, _, _ = lean_block(lines, fn, label if label != "-" else "", done)
    return [t for t in stmts if not DONE_LINE.match(t)]


def base_op(op):
    for suffix in ("_lean", "_spec"):
        if op.endswith(suffix):
            return op[:-len(suffix)]
    return op


def operand_name(match):
    return ("r" + match.group(1)) if match.group(1) else match.group(2)


class Emitter:
    def __init__(self, exact):
        self.env = {}
        self.live_in = []
        self.written = []
        self.body = []
        self.stores = 0
        self.serial = 0
        self.exact = exact

    def lookup(self, reg):
        if reg not in self.env:
            if not reg.startswith("r"):
                sys.exit("FAIL: local %s read before it is written" % reg)
            self.live_in.append(reg)
            self.env[reg] = (reg, "q", False)
        return self.env[reg]

    def as_word(self, reg):
        name, kind, _ = self.lookup(reg)
        return name if kind == "w" else "%s._u32[0]" % name

    def as_quad(self, reg):
        name, kind, _ = self.lookup(reg)
        return "aud_splat(%s)" % name if kind == "w" else name

    def address(self, expr):
        def rep(match):
            name, kind, floating = self.lookup(operand_name(match))
            if floating:
                sys.exit("FAIL: address reads a float result: " + expr)
            return name if kind == "w" else "%s._u32[0]" % name
        return re.sub(r"(?:ctx->gpr\[(\d+)\]|\b(L\d+_\d+))(?:\._u32\[0\])?", rep, expr)

    def bind(self, dst, kind, floating, value):
        self.serial += 1
        name = "%s_%d" % (dst, self.serial)
        ctype = {"w": "uint32_t", "q": "u128", "d": "aud_dw"}[kind]
        self.body.append("    const %s %s = %s;" % (ctype, name, value))
        self.env[dst] = (name, kind, floating)
        if dst.startswith("r") and dst not in self.written:
            self.written.append(dst)

    def statement(self, text):
        store = re.match(r"spu_ls_write128\(ctx, (.*), ((?:ctx->gpr\[\d+\])|L\d+_\d+)\);$", text)
        if store:
            value = operand_name(OPERAND.match(store.group(2)))
            if self.lookup(value)[2]:
                sys.exit("FAIL: store of a float-derived quadword (words 1..3 would differ): " + text)
            self.body.append("    aud_block_store(ctx, %s, %s, log);" % (self.address(store.group(1)), self.as_quad(value)))
            self.stores += 1
            return
        call = re.match(r"(?:ctx->gpr\[(\d+)\]|(L\d+_\d+)) = (spu_\w+)\((.*)\);$", text)
        if not call:
            sys.exit("FAIL: cannot emit: " + text)
        dst = operand_name(call)
        full_op = call.group(3)
        op = base_op(full_op[4:])
        args = [a.strip() for a in split_args(call.group(4))]
        if op == "ls_read128":
            self.bind(dst, "q", False, "spu_ls_read128(ctx, %s)" % self.address(args[1]))
            return
        matches = [OPERAND.fullmatch(a) for a in args]
        regs = [operand_name(m) for m in matches if m]
        immediates = [a for a, m in zip(args, matches) if not m]
        floating = op in FLOAT_OPS or any(self.lookup(r)[2] for r in regs)
        if op in FLOAT_OPS:
            self.float_statement(dst, op, regs, immediates)
            return
        scalar = op in OPS and all(self.lookup(r)[1] == "w" for r in regs)
        if op == "fsmbi" and int(immediates[0], 0) == 0:
            self.bind(dst, "w", False, "0u")
            return
        if scalar:
            values = [self.as_word(r) for r in regs] + ["", "", ""]
            self.bind(dst, "w", floating, OPS[op][1].format(a=values[0], b=values[1], c=values[2], i=immediates[0] if immediates else None))
            return
        operands = [self.as_quad(operand_name(m)) if m else a for a, m in zip(args, matches)]
        self.bind(dst, "q", floating, "%s(%s)" % (full_op, ", ".join(operands)))

    def float_statement(self, dst, op, regs, immediates):
        if op == "dfm":
            if regs[1] not in self.exact:
                sys.exit("FAIL: dfm by a register that is not listed as an exact quadword: " + regs[1])
            self.bind(dst, "d", True, DP[op].format(self.lookup(regs[0])[0], self.as_quad(regs[1])))
        elif op == "fesd":
            self.bind(dst, "d", True, DP[op].format(self.as_word(regs[0])))
        elif op == "frds":
            self.bind(dst, "w", True, DP[op].format(self.lookup(regs[0])[0]))
        else:
            values = [self.as_word(r) for r in regs] + ["", "", ""]
            self.bind(dst, "w", True, OPS[op][1].format(a=values[0], b=values[1], c=values[2], i=immediates[0] if immediates else None))


def emit(stmts, exact):
    emitter = Emitter({"r%d" % r for r in exact})
    for text in stmts:
        emitter.statement(text)
    return emitter


def float_registers(emitter):
    return sorted(int(r[1:]) for r in emitter.written if emitter.env[r][2])


def number(reg):
    return int(reg[1:])


def write_inc(path, emitter, name, digest_text, fn, label):
    live_in = sorted(emitter.live_in, key=number)
    written = sorted(emitter.written, key=number)
    with open(path, "w") as out:
        out.write("/* %s -- GENERATED by switch/natives/audio/blockmix.py from the lifted %s, the block after %s; do not edit: patch_lifted.py compares the\n"
                  " * lifter's output with SHA below and stops if it differs. Float-derived registers (word 0 exact, words 1..3 = word 0): %s. */\n"
                  % (path.split("/")[-1], fn, label, ", ".join(map(str, float_registers(emitter)))))
        out.write("#define %s_BLOCK_SHA \"%s\"\n" % (name.upper(), digest_text))
        out.write("#define %s_STORES %d\n" % (name.upper(), emitter.stores))
        out.write("#define %s_NWRITTEN %d\n" % (name.upper(), len(written)))
        out.write("static const unsigned char %s_written[] = { %s };\n" % (name, ", ".join(str(number(r)) for r in written)))
        out.write("static const unsigned char %s_is_float[] = { %s };\n" % (name, ", ".join("1" if emitter.env[r][2] else "0" for r in written)))
        out.write("static inline __attribute__((always_inline)) void %s_block(spu_context* ctx, u128 out[%d], AudStoreLog* log)\n{\n" % (name, len(written)))
        out.write("".join("    const u128 %s = ctx->gpr[%d];\n" % (r, number(r)) for r in live_in))
        out.write("\n".join(emitter.body) + "\n")
        for i, r in enumerate(written):
            out.write("    out[%d] = %s;\n" % (i, emitter.as_quad(r)))
        out.write("}\n")


def main():
    mode, src, fn, label, done = sys.argv[1:6]
    lines = open(src, errors="replace").read().split("\n")
    stmts = statements(lines, fn, label, done)
    text_digest = digest(stmts)
    if mode == "gen":
        out, name, exact = sys.argv[6], sys.argv[7], [int(x) for x in sys.argv[8].split(",") if x]
        emitter = emit(stmts, exact)
        write_inc(out, emitter, name, text_digest, fn, label)
        print("%s: %d statements, %d stores, sha %s -> %s" % (name, len(stmts), emitter.stores, text_digest, out))
    elif mode == "check":
        found = re.search(r'_BLOCK_SHA "([0-9a-f]+)"', open(sys.argv[6]).read())
        if not found or found.group(1) != text_digest:
            sys.exit("FAIL: the lifted block %s of %s hashes to %s, %s has %s" % (label, fn, text_digest, sys.argv[6], found and found.group(1)))
        print("block %s of %s matches %s (sha %s)" % (label, fn, sys.argv[6], text_digest))
    elif mode == "float":
        print(",".join(map(str, float_registers(emit(stmts, [74])))))
    else:
        sys.exit("usage: blockmix.py gen|check|float ...")


if __name__ == "__main__":
    main()
