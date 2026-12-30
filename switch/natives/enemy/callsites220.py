#!/usr/bin/env python3
"""callsites220.py <lifted spu_recomp.c> <220|213> <callee hex> <caller hex>... (a copy of callsites.py with the module as an argument): the registers live after every call of <callee> in the given callers
(machine-checked liveness over the lifted statements, the module's own callee closure, switch/natives/enemy/liveness.py's analysis; a
tail jump SPU_DIRECT is a call that does not fall through). The native leaves r2 and r4..r79 as they were at its entry where the lifted
function would have changed them: that is exact only if none of them is live after any call site. r0, r1, r3 and r80..r127 are set as
the lifted function leaves them (the native's exit stores them).
Prints per call site the live-after registers and the verdict; exit 1 when a volatile register is live."""
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import liveness as LV

MOD = None
TC = None


class Fn2(LV.Fn):
    def stmt(self, s):
        if s.startswith("if (spu_native_entry("):
            return                                    # a native hook: the proof is about the lifted statements
        mh = re.match(r"^if \((.*?)\) \{ extern void spu_halt\(spu_context\*\);", s)
        if mh:                                        # a halt assertion (heqi): reads the condition; the halting path never returns here
            r, _ = LV.reads_writes(mh.group(1))
            self.add(text=s, kind="cond", reads=r, fall=True)
            return
        mr = re.match(r"^if \((.*)\) \{ SPU_RET\(ctx\); \}$", s)
        if mr:                                        # a conditional return: reads the condition, and what a return reads, and may fall through
            r, _ = LV.reads_writes(mr.group(1))
            self.add(text=s, kind="cond", reads=r | set(LV.RETREAD), fall=True)
            return
        m = TC.match(s)
        if m:
            reads = set()
            if m.group(1):
                reads, _ = LV.reads_writes(m.group(1))
            self.add(text=s, kind="call", callee=m.group(2), reads=reads, fall=bool(m.group(1)))
            return
        super().stmt(s)


def closure(lines, spans, roots):
    fns, todo = {}, list(roots)
    while todo:
        a = todo.pop()
        if a in fns:
            continue
        i, e = spans[a]
        fns[a] = Fn2(lines, a, i, e)
        for st in fns[a].stmts:
            if st["kind"] == "call" and st["callee"] not in fns:
                todo.append(st["callee"])
    return fns


def main():
    global MOD, TC
    path, mod, callee = sys.argv[1], sys.argv[2], sys.argv[3].upper().zfill(8)
    MOD = {"220": "jobmod_cbb4b5c85d75_e59f8", "213": "jobmod_8fd02a060da4_ef430"}[mod]
    TC = re.compile(r"^(?:if \((.*)\) )?\{ SPU_DIRECT\(ctx, 0x[0-9A-F]+, %s_spu_func_([0-9A-F]{8})\); \}$" % MOD)
    allow = set()
    rest = sys.argv[4:]
    if "--allow" in rest:                  # volatile registers the native stores at its exit (the generator's exit-also list): they may be live
        i = rest.index("--allow"); allow = {int(x) for x in rest[i + 1].split(",") if x}; del rest[i:i + 2]
    callers = [c.upper().zfill(8) for c in rest]
    lines = open(path, errors="replace").read().split("\n")
    spans = LV.functions(lines, MOD)
    fns = closure(lines, spans, callers + [callee])
    memo = {}
    bad = False
    allowed_vol = set(range(4, 80)) | {2}
    for c in callers:
        fn = fns[c]
        live = LV.analyse(fns, fn, memo)
        for i, st in enumerate(fn.stmts):
            if st["kind"] == "call" and st["callee"] == callee:
                out = set()
                for j in ([i + 1] if st["fall"] and i + 1 < len(fn.stmts) else []):
                    out |= live[j]
                # statements that are targets of nothing else: live-out of a call is live_in of the next statement (a call has no other successor)
                regs = sorted(x for x in out if isinstance(x, int))
                loc = sorted(x for x in out if not isinstance(x, int))
                vol = sorted(x for x in regs if x in allowed_vol and x not in allow)
                print("%s statement %d: live after the call: %s%s -> volatile registers live: %s" % (
                    c, i, " ".join("r%d" % x for x in regs), (" + locals " + " ".join(loc)) if loc else "", vol if vol else "none"))
                if vol or loc:
                    bad = True
    print("VERDICT: %s" % ("a volatile register that the native does not store is live after a call site" if bad else
          "no volatile register (r2, r4..r79) is live after any call site%s" % ((" except %s, which the native stores at its exit" % ", ".join("r%d" % x for x in sorted(allow))) if allow else "")))
    sys.exit(1 if bad else 0)


main()
