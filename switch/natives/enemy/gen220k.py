#!/usr/bin/env python3
"""gen220k.py -- generate the native of one lifted SPU function of the collision-query library (modules 220 = jobmod_cbb4b5c85d75_e59f8 and its twin
213 = jobmod_8fd02a060da4_ef430) from the lifted C text. Derived from gen217k.py (job 217's enemy kernels); the new parts are the CALL-OUTS
(callees that stay lifted: the DMA wrapper, the leaf test, the game-callback path), the exact twin copy of the function the fast copy leaves to
when an assumption fails, and the module configuration.

    python -I gen220k.py <lifted spu_recomp.c> <220|213> <out.inc> [--check] [--entry hex] [--no-fold] [--promote] [--pool]

    --loop-locals  form 1 of the node loop (module 220): the scratch registers live in host vector locals inside the loop
    --check     generate to a temporary file and compare with <out.inc> (exit 1 when the committed text is stale: the lifted functions it was made from changed)

What a generated function is. The body of a lifted function is a list of statements on ctx->gpr[n] (the 128 registers, in memory). The generated
native is the same statements in the same order (every SPU operation is the lifted code's own helper, or a folded form proved equal to it) on LOCAL
copies of the registers: the registers the function reads before it writes them are loaded from the context once at the entry, the ones the ABI lets a
caller see (r0, r1, r3, r80..r127) are stored back once at the exit. Local-store accesses, their order and their addresses are the lifted code's.
Calls: a callee in INLINE is pasted in at its call site (its statements on the same registers; its SPU_RET is a jump to the statement after the
call; the call's link, drain and image restore are dropped: nothing in these functions touches a channel or the interrupt state). A callee in CALLOUT
stays the lifted function: the registers it reads (its closure's reads, or every register when it can reach a game callback) and the registers that are
live after the call are stored into the context first, the call, drain and image restore are exactly the lifted code's, and the registers the callee
may rewrite that are live after the call are loaded back.
Passes: 1 parse and inline; 2 liveness (what the entry loads, what the exit stores, what each call-out syncs); 3 constants (fold220.py): il/ila/ilhu/iohl/
fsmbi and the insert masks cwd/cbd/chd are known values, a register's word 0 modulo 16 is known where an ENTRY ASSUMPTION says so (r1, r3 ... are
quadword aligned: the native checks that at its entry and declines otherwise), the constant pool's quads are known values, so shufb with such a
control, rotqby by such an amount and cwd of such an address become constant permutes; the stores are classified (base + offset checked once at the
entry against the constant pool, or checked at run time after the store); 4 the deferred flush of float results (dflow220.py); 5 emission: the fast
copy and the exact copy. In the fast copy every fact is used without a guard; the events that could break one (a store that may have reached the
pool; a call-out that returned with a register other than its fact says; the pool changed by a call-out) are tested where they happen and the run
goes on in the exact copy (the same statements, no folds, every float result flushed at once) from the next statement, with the raw float lanes
flushed first. The output is deterministic (--check).
"""
import os
import re
import sys
import collections
import hashlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import liveness as LV
import fold220 as F
import dflow220 as DF

RETREAD = {0, 1, 3} | set(range(80, 128))
ALLREG = set(range(128))
EXIT_READS = set(RETREAD)       # the registers the entry function's return makes visible: RETREAD and the module's exit-also list

# the constant pool: LS quads that hold the same words in every recording of the module's jobs (shuffle controls and bit-field masks the code
# reads as constants); the addresses of module 213 are the twin's (0x13880 + the same layout).
POOL220 = {0x9E50: (0x00000000, 0x00000000, 0x00000000, 0xFFC00000), 0x9E60: (0x00000000, 0x00000000, 0x00000000, 0x003FF000),
           0x9E70: (0x04050607, 0x08090A0B, 0x0C0D0E0F, 0x10111213), 0x9E80: (0x08090A0B, 0x0C0D0E0F, 0x10111213, 0x14151617),
           0x9E90: (0x00010203, 0x10111213, 0x04050607, 0x14151617), 0x9EA0: (0x08090A0B, 0x18191A1B, 0x0C0D0E0F, 0x1C1D1E1F),
           0x9EC0: (0x00000000, 0x00000000, 0x00000000, 0x000007FF),
           0xA130: (0x04050607, 0x08090A0B, 0x00010203, 0x00010203), 0xA140: (0x08090A0B, 0x00010203, 0x04050607, 0x00010203)}
POOL213 = {0x13880: POOL220[0x9E50], 0x13890: POOL220[0x9E60], 0x138C0: POOL220[0x9E70], 0x138D0: POOL220[0x9E80], 0x138A0: POOL220[0x9E90],
           0x138B0: POOL220[0x9EA0], 0x13940: POOL220[0x9EC0], 0x13BA0: POOL220[0xA130], 0x13BB0: POOL220[0xA140]}
CFG = {
    "220": dict(mod="jobmod_cbb4b5c85d75_e59f8", image=220, entry="7470", tag="220", pool=POOL220, exit_also=[2, 8, 9, 10], plane=dict(link="0x84F8", ret="c10_ret"), loop="loc_000082FC",    # (callsites220.py: live after the call in 0x8B48)
                inline=["6140", "9238", "6A98", "95B0", "6088", "5210", "93D8", "9488"], callout=["91B8", "5EE0", "55C0"]),
    "213": dict(mod="jobmod_8fd02a060da4_ef430", image=213, entry="10C88", tag="213", pool=POOL213, exit_also=[],             # (its callers are 0x5A88 and 0x5B28: no volatile register live)
                inline=["F958", "124A8", "102B0", "12E88", "F8A0", "EAD0", "127C8", "12BF0"], callout=["123F8", "F7A0", "EE80"]),
}
MOD = None
INLINE = set()
CALLOUT = set()
USED = set()
INLINED_PCS = []          # the return pcs of the call sites that were inlined: the drains the lifted function makes there and the native does not


def split_args(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip()); cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def read_functions(path):
    pat = re.compile(r"^void %s_spu_func_([0-9A-F]{8})\(spu_context\* ctx\) \{$" % MOD)
    lines = open(path, errors="replace").read().split("\n")
    out, cur = {}, None
    for l in lines:
        m = pat.match(l)
        if m:
            cur = m.group(1).lstrip("0").upper() or "0"
            out[cur] = []
            continue
        if cur is None:
            continue
        if l == "}":
            cur = None
        else:
            out[cur].append(l)
    return out, lines


NAME = re.compile(r"ctx->gpr\[(\d+)\]|\b(L\d+_\d+)\b|\b(_n\d+)\b")


def norm_names(s, pref):
    """ctx->gpr[n] -> r<n>; L.._.. -> <pref>L.._..; _nK stays"""
    def f(m):
        if m.group(1) is not None:
            return "r" + m.group(1)
        if m.group(2) is not None:
            return pref + m.group(2)
        return m.group(3)
    return NAME.sub(f, s)


class Node:
    def __init__(self, kind, **kw):
        self.kind = kind
        self.dst = None
        self.op = None
        self.args = []
        self.addr = None      # for ld/st: the address expression text (normalized names)
        self.text = ""
        self.label = None
        self.target = None
        self.cond = None
        self.n = None         # spec block number
        self.commits = []
        self.callee = None
        self.link = None
        self.pc = None
        self.reads_names = set()
        self.mayw_names = set()
        self.mustw_names = set()
        self.keep_names = set()
        self.sync = []
        self.reload = []
        self.__dict__.update(kw)


NAMEREF = re.compile(r"\b(r\d+|[A-Za-z0-9_]*L\d+_\d+|_n\d+)\b")


def names_in(s):
    return set(NAMEREF.findall(s))


CALL_RE = None


def parse_body(lines, pref, fns, depth, counter, out_nodes, locals_, label_pref, notes, in_spec=False):
    """append the nodes of one function body (pref/label_pref: the inline copy's prefixes)"""
    i, n = 0, len(lines)
    ret_label = label_pref + "ret"
    dead = False          # after a return or a goto, up to the next label: text no path reaches (the lifted function runs on into the next function's text)
    while i < n:
        s = lines[i].strip()
        i += 1
        if not s or s.startswith("/* nop */") or s.startswith("/* branch hint"):
            continue
        if dead:
            if re.match(r"^(loc_[0-9A-F]+):$", s):
                dead = False
            else:
                notes.append("dead text skipped in %s: %s" % (label_pref or "entry", s[:60]))
                continue
        if s.startswith("if (spu_native_entry(") or s.startswith("{ const int _ff = spu_native_entry("):
            continue                                       # the hook of the function itself: not part of its meaning
        m = re.match(r"^u128 (.*);$", s)
        if m:
            for nm in m.group(1).split(","):
                nm = nm.strip()
                locals_.add(nm if nm.startswith("_n") else pref + nm)
            continue
        m = re.match(r"^\{ spu_spec_acc _sa = SPU_SPEC_INIT\(\);\s*/\* speculative float run (\d+): (\d+) ops \*/$", s)
        if m:
            N = int(m.group(1))
            assert not in_spec
            out_nodes.append(Node("spec_begin", n=N, label=label_pref))
            m2 = re.match(r"^if \(__builtin_expect\(spu_spec_fail\[(\d+)\] < g_spu_spec_cap, 1\)\) \{$", lines[i].strip())
            assert m2 and int(m2.group(1)) == N, "spec head %s" % lines[i]
            i += 1
            fast = []
            while True:
                t = lines[i].strip(); i += 1
                mc = re.match(r"^if \(__builtin_expect\(SPU_SPEC_OK\(_sa\), 1\)\) (?:\{ ((?:ctx->gpr\[\d+\] = _n\d+; )*)goto spu_spec_done_(\d+); \}|goto spu_spec_done_(\d+);)$", t)
                if mc:
                    commits = re.findall(r"ctx->gpr\[(\d+)\] = (_n\d+);", mc.group(1) or "")
                    assert int(mc.group(2) or mc.group(3)) == N
                    break
                fast.append(t)
            t = lines[i].strip(); i += 1
            assert t == "if (spu_spec_fail[%d] < 255) spu_spec_fail[%d]++;" % (N, N), t
            t = lines[i].strip(); i += 1
            assert t == "}", t
            sub = []
            parse_body(fast, pref, fns, depth, counter, sub, locals_, label_pref, notes, True)
            for nd in sub:
                assert nd.kind == "asg", "a %s inside a speculative fast path" % nd.kind
            out_nodes.extend(sub)
            out_nodes.append(Node("spec_commit", n=N, commits=[("r%s" % a, b) for a, b in commits], label=label_pref))
            lean = []
            while True:
                t = lines[i].strip(); i += 1
                if t == "spu_spec_done_%d:; }" % N:
                    break
                lean.append(t)
            sub = []
            parse_body(lean, pref, fns, depth, counter, sub, locals_, label_pref, notes, True)
            for nd in sub:
                assert nd.kind == "asg", "a %s inside a speculative lean path" % nd.kind
            out_nodes.append(Node("spec_fail", n=N, label=label_pref))
            out_nodes.extend(sub)
            out_nodes.append(Node("spec_end", n=N, label=label_pref))
            continue
        m = re.match(r"^(loc_[0-9A-F]+):$", s)
        if m:
            out_nodes.append(Node("label", label=label_pref + m.group(1)))
            continue
        m = re.match(r"^goto (loc_[0-9A-F]+);$", s)
        if m:
            out_nodes.append(Node("goto", target=label_pref + m.group(1)))
            dead = True
            continue
        m = re.match(r"^if \(ctx->gpr\[(\d+)\]\._u(16|32)\[0\] (==|!=) 0\) goto (loc_[0-9A-F]+);$", s)
        if m:
            out_nodes.append(Node("cgoto", cond="r%s._u%s[0] %s 0" % (m.group(1), m.group(2), m.group(3)), target=label_pref + m.group(4)))
            continue
        if s == "SPU_RET(ctx);":
            out_nodes.append(Node("ret", target=ret_label if depth else None))
            dead = True
            continue
        m = re.match(r"^if \(ctx->gpr\[(\d+)\]\._u(16|32)\[0\] (==|!=) 0\) \{ SPU_RET\(ctx\); \}$", s)
        if m:                                           # a conditional return of an inlined callee: a branch to the end of its copy
            if not depth:
                raise SystemExit("a conditional return in the entry function")
            out_nodes.append(Node("cgoto", cond="r%s._u%s[0] %s 0" % (m.group(1), m.group(2), m.group(3)), target=ret_label))
            continue
        m = CALL_RE.match(s)
        if m:
            callee = m.group(2).lstrip("0").upper()
            USED.add(callee)
            out_nodes.append(Node("asg", dst="r0", op="spu_link", args=[m.group(1)], text=""))
            if callee in CALLOUT:
                assert depth == 0 and not in_spec
                out_nodes.append(Node("callout", callee=callee, pc=m.group(3), link=m.group(1)))
                continue
            if callee not in INLINE:
                raise SystemExit("call to 0x%s: neither inlined nor a call-out" % callee)
            if callee not in fns:
                raise SystemExit("call to 0x%s: no such function in the module" % callee)
            counter[0] += 1
            k = counter[0]
            INLINED_PCS.append(int(m.group(3), 16))
            body = fns[callee]
            nstart = len(out_nodes)
            parse_body(body, "c%d_" % k, fns, depth + 1, counter, out_nodes, locals_, "c%d_" % k, notes)
            out_nodes.append(Node("label", label="c%d_ret" % k))
            notes.append("call 0x%s inlined as copy c%d (%d nodes)" % (callee, k, len(out_nodes) - nstart))
            continue
        m = re.match(r"^spu_ls_write128\(ctx, (.*), (ctx->gpr\[\d+\]|L\d+_\d+|_n\d+)\);$", s)
        if m:
            out_nodes.append(Node("st", addr=norm_names(m.group(1), pref), args=[norm_names(m.group(2), pref)]))
            continue
        m = re.match(r"^(ctx->gpr\[\d+\]|L\d+_\d+|_n\d+) = (spu_[a-z0-9_]+)\((.*)\);$", s)
        if m:
            dst = norm_names(m.group(1), pref)
            op = m.group(2)
            if op == "spu_ls_read128":
                a = split_args(m.group(3))
                assert a[0] == "ctx"
                out_nodes.append(Node("asg", dst=dst, op=op, addr=norm_names(a[1], pref), args=[]))
            else:
                a = [norm_names(x, pref) for x in split_args(m.group(3))]
                out_nodes.append(Node("asg", dst=dst, op=op, args=a))
            continue
        m = re.match(r"^(ctx->gpr\[\d+\]) = (_n\d+);$", s)
        if m:
            out_nodes.append(Node("asg", dst=norm_names(m.group(1), pref), op="copy", args=[m.group(2)]))
            continue
        raise SystemExit("unhandled statement in %s: %s" % (label_pref or "entry", s))
    return out_nodes


# ------------------------------------------------------------------ call-out closures (liveness.py's statement analysis of the lifted text)
class Fn2(LV.Fn):
    TC = None

    def stmt(self, s):
        if s.startswith("if (spu_native_entry("):
            return
        mh = re.match(r"^if \((.*?)\) \{ extern void spu_halt\(spu_context\*\);", s)
        if mh:
            r, _ = LV.reads_writes(mh.group(1))
            self.add(text=s, kind="cond", reads=r, fall=True)
            return
        mr = re.match(r"^if \((.*)\) \{ SPU_RET\(ctx\); \}$", s)
        if mr:
            r, _ = LV.reads_writes(mr.group(1))
            self.add(text=s, kind="cond", reads=r | set(LV.RETREAD), fall=True, cret=True)
            return
        m = Fn2.TC.match(s)
        if m:
            reads = set()
            if m.group(1):
                reads, _ = LV.reads_writes(m.group(1))
            self.add(text=s, kind="call", callee=m.group(2), reads=reads, fall=bool(m.group(1)))
            return
        super().stmt(s)


def must_writes(fns, a, memo, stack=()):
    """the registers function a writes on EVERY path from its entry to a return (a callee's own must-writes count at its calls; a recursion counts as nothing)"""
    if a in memo:
        return memo[a]
    if a in stack:
        return set()
    fn = fns[a]
    n = len(fn.stmts)
    din = [None] * n
    din[0] = set()
    work = [0]
    rets = None

    def meet(x, y):
        return set(y) if x is None else (x & y)
    while work:
        i = work.pop()
        st = fn.stmts[i]
        d = din[i]
        out = set(d) | {w for w in st["writes"] if isinstance(w, int)}
        if st["kind"] == "call":
            out |= must_writes(fns, st["callee"], memo, stack + (a,))
        if st["kind"] == "ret" or st.get("cret") or st["kind"] == "ibranch" or (st["kind"] == "call" and not st["fall"]):
            rets = meet(rets, out)
        succ = [fn.label[x] for x in st["targets"]]
        if st["fall"] and i + 1 < n:
            succ.append(i + 1)
        for j in succ:
            nw = meet(din[j], out)
            if din[j] is None or nw != din[j]:
                din[j] = nw
                work.append(j)
    memo[a] = rets if rets is not None else set()
    return memo[a]


def closure_info(lines, spans, callee):
    """(registers the closure reads before writing, registers it may write, may it reach code we cannot see (a game callback, an unknown branch))"""
    a = callee.upper().zfill(8)
    fns, todo = {}, [a]
    while todo:
        x = todo.pop()
        if x in fns:
            continue
        i, e = spans[x]
        fns[x] = Fn2(lines, x, i, e)
        for st in fns[x].stmts:
            if st["kind"] == "call" and st["callee"] not in fns:
                todo.append(st["callee"])
    reads = {r for r in LV.entry_reads(fns, a, {}) if isinstance(r, int)}
    mw = must_writes(fns, a, {})
    W, anyc = set(), False
    for f in fns.values():
        for st in f.stmts:
            W |= {w for w in st["writes"] if isinstance(w, int)}
            if st["kind"] == "icall" or (st["kind"] == "ibranch" and not st["targets"]):
                anyc = True
    for x in fns:
        USED.add(x.lstrip("0") or "0")
    if anyc:
        return ALLREG, ALLREG, True, set()
    return reads, W, False, mw


def reads_writes(nd):
    """(reads, writes) of a node as sets of names"""
    r, w = set(), set()
    if nd.kind == "asg":
        for a in nd.args:
            r |= names_in(a)
        if nd.addr:
            r |= names_in(nd.addr)
        w.add(nd.dst)
    elif nd.kind == "st":
        r |= names_in(nd.addr)
        for a in nd.args:
            r |= names_in(a)
    elif nd.kind == "cgoto":
        r |= names_in(nd.cond)
    elif nd.kind == "ret":
        if not nd.target:                                     # the entry function's own return reads what the ABI makes visible
            r |= {"r%d" % x for x in EXIT_READS}
    elif nd.kind == "spec_commit":
        for d, s in nd.commits:
            r.add(s); w.add(d)
    elif nd.kind == "callout":
        r |= nd.reads_names                                    # (what the callee reads; it may leave any register as it was: it kills nothing)
    return r, w


def build_cfg(nodes):
    lab = {}
    for i, nd in enumerate(nodes):
        if nd.kind == "label":
            lab[nd.label] = i
        if nd.kind == "spec_end":
            lab["%sspu_spec_done_%d" % (nd.label, nd.n)] = i
    succ = []
    for i, nd in enumerate(nodes):
        s = []
        if nd.kind == "goto":
            s.append(lab[nd.target])
        elif nd.kind == "cgoto":
            s.append(lab[nd.target]); s.append(i + 1)
        elif nd.kind == "ret":
            if nd.target:
                s.append(lab[nd.target])
        elif nd.kind == "spec_commit":
            s.append(lab["%sspu_spec_done_%d" % (nd.label, nd.n)]); s.append(i + 1)
        elif i + 1 < len(nodes):
            s.append(i + 1)
        succ.append(s)
    return lab, succ


def liveness(nodes, succ):
    n = len(nodes)
    live_in = [set() for _ in range(n)]
    rw = [reads_writes(nd) for nd in nodes]
    ch = True
    while ch:
        ch = False
        for i in range(n - 1, -1, -1):
            out = set()
            for j in succ[i]:
                out |= live_in[j]
            r, w = rw[i]
            new = (out - w) | r
            if new != live_in[i]:
                live_in[i] = new
                ch = True
    return live_in, rw


def is_reg(x):
    return re.match(r"^r\d+$", x) is not None


def analyse_callouts(nodes, succ, live_in):
    """for every call-out node: the registers to store into the context before the call (those written since they were last in step with it that
    the callee reads or that are live after the call), the registers to load back (live after, and the callee may write them), the facts to check"""
    n = len(nodes)
    cidx = [i for i, nd in enumerate(nodes) if nd.kind == "callout"]
    if not cidx:
        return
    live_after = {i: set().union(*[live_in[j] for j in succ[i]]) if succ[i] else set() for i in cidx}
    for i in cidx:
        bad = [x for x in live_after[i] if not is_reg(x)]
        if bad:
            raise SystemExit("a local is live across the call-out at node %d: %s" % (i, bad))
    din = [None] * n
    din[0] = set()
    work = [0]
    inq = {0}

    def out_of(i, d):
        nd = nodes[i]
        o = set(d)
        if nd.kind == "asg" and is_reg(nd.dst):
            o.add(nd.dst)
        elif nd.kind == "spec_commit":
            o |= {dd for dd, _ in nd.commits if is_reg(dd)}
        elif nd.kind == "callout":
            la = live_after[i]
            sync = {x for x in d if is_reg(x)} & (la | nd.reads_names)
            reload = la & nd.mayw_names
            o = o - sync - reload
        return o
    while work:
        i = work.pop(0)
        inq.discard(i)
        o = out_of(i, din[i])
        for j in succ[i]:
            if din[j] is None:
                din[j] = set(o)
            elif o <= din[j]:
                continue
            else:
                din[j] |= o
            if j not in inq:
                work.append(j); inq.add(j)
    for i in cidx:
        nd = nodes[i]
        d = din[i] if din[i] is not None else set()
        la = live_after[i]
        nd.sync = sorted((x for x in d if is_reg(x) and x in (la | nd.reads_names)), key=lambda x: int(x[1:]))
        nd.reload = sorted((x for x in (la & nd.mayw_names) if is_reg(x)), key=lambda x: int(x[1:]))
        # (a volatile register the callee always rewrites has no fact left; the callee-saved ones it rewrites and restores, and the volatile ones it
        #  may leave alone, keep theirs and are checked after the call)
        nd.keep_names = set(nd.reload) - {x for x in nd.mustw_names if int(x[1:]) < 80 and int(x[1:]) != 1}


# ------------------------------------------------------------------ form 1: the node loop's scratch registers in host vector locals
SCRATCH = set(range(10, 80))          # r0..r9 (arguments, results, link, stack) and r80..r127 (callee-saved) stay in the context
PLANE_REGS = set(range(10, 51))       # the scratch registers the plane cache reads and writes (r2..r50)
WRITE_RE = re.compile(r"ctx->gpr\[(\d+)\] = ([^;]*);")
READ_RE = re.compile(r"ctx->gpr\[(\d+)\](\._(u8|u16|u32|u64)\[(\d+)\])?")


def to_locals(line):
    """the same statement on the locals s<n> (a kv4, lane i = SPU word i) for the scratch registers; the other registers stay ctx->gpr[n]"""
    def write(m):
        n = int(m.group(1))
        return "s%d = K_V(%s);" % (n, m.group(2)) if n in SCRATCH else m.group(0)

    def read(m):
        n = int(m.group(1))
        if n not in SCRATCH:
            return m.group(0)
        if not m.group(2):
            return "K_U(s%d)" % n
        if m.group(3) == "u32":
            return "s%d[%s]" % (n, m.group(4))
        return "K_U(s%d)%s" % (n, m.group(2))
    return READ_RE.sub(read, WRITE_RE.sub(write, line))


def loop_region(nodes, succ, lab, head):
    """the strongly connected component of the label head"""
    def reach(start, edges):
        seen, todo = {start}, [start]
        while todo:
            for j in edges[todo.pop()]:
                if j not in seen:
                    seen.add(j); todo.append(j)
        return seen
    pred = [[] for _ in nodes]
    for i, s in enumerate(succ):
        for j in s:
            pred[j].append(i)
    h = lab[head]
    return reach(h, succ) & reach(h, pred)


def regs_of(names):
    return {int(x[1:]) for x in names if re.match(r"^r\d+$", x)}


class Locals:
    """which scratch registers may differ from the context at each node of the region, and the text that brings the two in step"""

    def __init__(self, nodes, succ, lab, head, verify):
        self.nodes, self.region = nodes, loop_region(nodes, succ, lab, head)
        self.used = set()
        for i in self.region:
            r, w = reads_writes(nodes[i])
            names = set()
            for x in r | w:
                names |= names_in(x)
            self.used |= regs_of(names) | regs_of(x for x, _ in verify.get(i, []))
        self.used &= SCRATCH
        din = {i: set() for i in self.region}
        changed = True
        while changed:
            changed = False
            for i in sorted(self.region):
                self.din = din
                out = self.out(i)
                for j in succ[i]:
                    if j in self.region and not out <= din[j]:
                        din[j] |= out
                        changed = True
        self.din = din

    def at_call(self, i):
        """(to store before the call-out, to load after it)"""
        nd = self.nodes[i]
        must_store = regs_of(nd.reads_names) | (regs_of(nd.mayw_names) - regs_of(nd.mustw_names))
        return self.din[i] & must_store, self.used & regs_of(nd.mayw_names)

    def out(self, i):
        nd = self.nodes[i]
        d = set(self.din[i])
        if nd.kind == "callout":
            return d - self.at_call(i)[0] - regs_of(nd.mayw_names)
        if nd.kind == "asg":
            d |= regs_of([nd.dst]) & SCRATCH
        elif nd.kind == "spec_commit":
            d |= regs_of(x for x, _ in nd.commits) & SCRATCH
        return d

    @staticmethod
    def store(regs, why, indent="    "):
        return ["%sctx->gpr[%d] = K_U(s%d);   /* write-back: %s */" % (indent, n, n, why) for n in sorted(regs)]

    @staticmethod
    def load(regs, indent="    "):
        return ["%ss%d = K_V(ctx->gpr[%d]);" % (indent, n, n) for n in sorted(regs)]

    def edge(self, i, j, indent="    "):
        """j None: the function's end"""
        inside_i, inside_j = i in self.region, j is not None and j in self.region
        if inside_i and not inside_j:
            return self.store(self.out(i), "loop exit", indent)
        if inside_j and not inside_i:
            return self.load(self.used, indent)
        return []


def main():
    global MOD, INLINE, CALLOUT, CALL_RE, MEM
    MEM = "--promote" not in sys.argv          # the shipped form keeps the registers in the context (see the module comment); --promote: local copies, deferred flushes (measured slower)
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    path, modsel, out_path = args[0], args[1], args[2]
    cfg = CFG[modsel]
    MOD, INLINE, CALLOUT = cfg["mod"], set(cfg["inline"]), set(cfg["callout"])
    entry = cfg["entry"]
    EXIT_READS.update(cfg["exit_also"])
    DF.EXIT_READS.update(cfg["exit_also"])
    if "--entry" in sys.argv:
        entry = sys.argv[sys.argv.index("--entry") + 1].upper()
    check = "--check" in sys.argv
    final_path = out_path
    if check:
        out_path = out_path + ".check.tmp"
    CALL_RE = re.compile(r"^ctx->gpr\[0\] = spu_link\((0x[0-9A-F]+)\); \{ int32_t _si = \(int32_t\)ctx->image_id; ctx->host_depth\+\+; "
                         r"%s_spu_func_([0-9A-F]{8})\(ctx\); spu_drain_call\(ctx, (0x[0-9A-F]+)\); ctx->host_depth--; spu_img_restore\(ctx, _si\); \}$" % MOD)
    Fn2.TC = re.compile(r"^(?:if \((.*)\) )?\{ SPU_DIRECT\(ctx, 0x[0-9A-F]+, %s_spu_func_([0-9A-F]{8})\); \}$" % MOD)
    F.configure(cfg["pool"] if "--pool" in sys.argv else {})      # --pool: the module's data quadwords are treated as constants (checked at the entry and after stores and call-outs; measured not worth it)
    fns, srclines = read_functions(path)
    spans = LV.functions(srclines, MOD)
    notes = []
    nodes = []
    locals_ = set()
    parse_body(fns[entry], "", fns, 0, [0], nodes, locals_, "", notes)
    # the call-out closures
    cinfo = {}
    for nd in nodes:
        if nd.kind == "callout":
            if nd.callee not in cinfo:
                cinfo[nd.callee] = closure_info(srclines, spans, nd.callee)
                rd, wr, anyc, mw = cinfo[nd.callee]
                notes.append("call-out 0x%s: the closure reads %d registers, may write %d (always writes %s)%s" % (nd.callee, len(rd), len(wr), " ".join("r%d" % x for x in sorted(mw)) or "none",
                                                                                                                  ", reaches a game callback: every register" if anyc else ""))
            rd, wr, anyc, mw = cinfo[nd.callee]
            nd.reads_names = {"r%d" % x for x in rd}
            nd.mayw_names = {"r%d" % x for x in wr}
            nd.mustw_names = {"r%d" % x for x in mw}
    lab, succ = build_cfg(nodes)
    live_in, rw = liveness(nodes, succ)
    analyse_callouts(nodes, succ, live_in)
    entry_live = live_in[0]
    written = set()
    for r, w in rw:
        written |= w
    ins = F.absint(nodes, succ, lab) if "--no-fold" not in sys.argv else None
    dflow = None
    if ins is not None and "--no-defer" not in sys.argv and not MEM:
        dflow = DF.run(nodes, succ, ins, live_in)
    USED.add(entry)
    src_hash = hashlib.sha256("\n".join("\n".join(l for l in fns[a] if "spu_native_entry" not in l) for a in sorted(USED) if a in fns)
                              .encode()).hexdigest()
    notes.append("source: sha256 of the text of lifted functions %s = %s" % (" ".join("0x" + a for a in sorted(USED) if a in fns), src_hash))
    emit(cfg, entry, nodes, succ, lab, entry_live, written, locals_, out_path, notes, ins, dflow, live_in, "--loop-locals" in sys.argv)
    if check:
        new_t = open(out_path).read()
        os.remove(out_path)
        old_t = open(final_path).read() if os.path.exists(final_path) else ""
        print("%s: generated text %s the file %s" % (entry, "equals" if new_t == old_t else "DIFFERS from", final_path))
        sys.exit(0 if new_t == old_t else 1)
    for nline in notes:
        print(nline)
    print("%s: %d nodes, %d registers read at the entry, %d written, %d call-outs" % (entry, len(nodes), len([x for x in entry_live if x.startswith("r")]),
          len([x for x in written if x.startswith("r")]), sum(1 for nd in nodes if nd.kind == "callout")))


RAWMAP = {"spu_fa_spec": "K_RAW_FA", "spu_fs_spec": "K_RAW_FS", "spu_fm_spec": "K_RAW_FM", "spu_fma_spec": "K_RAW_FMA", "spu_fms_spec": "K_RAW_FMS",
          "spu_fnms_spec": "K_RAW_FNMS"}


def keep4(d):
    """the lane-keep words of K_FL for a mask of raw lanes d: all ones where the lane is not flushed"""
    return ", ".join("0x%08XU" % (0 if (d >> j) & 1 else 0xFFFFFFFF) for j in range(4))


MEM = False          # --mem: the registers stay in the context (ctx->gpr[n], as the lifted code has them): no local copies, no sync around call-outs, nothing to load or store at the ends


def RN(n):
    return "ctx->gpr[%s]" % n if MEM else "R[%s]" % n


def cexpr(s):
    """normalized name text -> C: r<n> -> R[n] (with ._u32[..] suffixes left alone), or ctx->gpr[n] in the memory variant"""
    return re.sub(r"\br(\d+)\b", (r"ctx->gpr[\1]" if MEM else r"R[\1]"), s)


HEADER = r"""
#ifndef J220_K_HEADER_DONE            /* the helpers are shared by every generated kernel of the library (one .inc each) */
#define J220_K_HEADER_DONE
/* ---- helpers of the generated code (gen220k.py) ---- */
#define K_AI static inline __attribute__((always_inline))      /* (a helper left out of line passes a u128 in two general registers) */
typedef uint32_t kv4 __attribute__((vector_size(16)));
/* u128 <-> vector, as macros of statement expressions: every use stays attributed to its own line (the cost listing of the machine code) */
#define K_V(X) ({ const u128 _kx = (X); kv4 _kv; __builtin_memcpy(&_kv, &_kx, 16); _kv; })
#define K_U(V) ({ const kv4 _kv = (V); u128 _kx; __builtin_memcpy(&_kx, &_kv, 16); _kx; })
#define K128(a, b, c, d) K_U(((kv4){ (a), (b), (c), (d) }))
/* a shufb / rotqbyi whose control is a known constant of whole words: a lane shuffle (SPU word i = lane i of the host quad) */
#define K_SHW(A, B, i0, i1, i2, i3) K_U(__builtin_shufflevector(K_V(A), K_V(B), i0, i1, i2, i3))
#define K_SHWC(A, B, i0, i1, i2, i3, c0, c1, c2, c3, m0, m1, m2, m3) \
    K_U(__builtin_shufflevector(__builtin_shufflevector(K_V(A), K_V(B), i0, i1, i2, i3), (kv4){ (c0), (c1), (c2), (c3) }, \
                                (m0) ? 4 : 0, (m1) ? 5 : 1, (m2) ? 6 : 2, (m3) ? 7 : 3))
#define K_ROTW(A, q) K_U(__builtin_shufflevector(K_V(A), K_V(A), ((q) + 0) & 3, ((q) + 1) & 3, ((q) + 2) & 3, ((q) + 3) & 3))
/* is the quadword other than these four words? (the check of a fact about a register after a call-out) */
#define K_NE4(X, a, b, c, d) ({ const u128 _nx = (X); (_nx._u32[0] ^ (a)) | (_nx._u32[1] ^ (b)) | (_nx._u32[2] ^ (c)) | (_nx._u32[3] ^ (d)); })
/* the lanes of a quadword that hold a raw float result (see dflow220.py): a zero that carries a minus sign becomes +0, as the lifted code's
 * flush after every operation makes it; the lanes whose keep word is all ones are left as they are (data) */
#define K_FL(X, k0, k1, k2, k3) ({ const kv4 _fv = K_V(X); const kv4 _fe = _fv & (kv4){ 0x7F800000u, 0x7F800000u, 0x7F800000u, 0x7F800000u }; \
    const kv4 _fnz = (kv4)(_fe != (kv4){ 0, 0, 0, 0 }); K_U(_fv & (_fnz | (kv4){ (k0), (k1), (k2), (k3) })); })
/* the speculative float operations without the flush: the host operation (round toward zero, flush to zero) and the accumulator update of
 * the lifted code's spu_*_spec, nothing else. A -0 may come out of a zero result: dflow220.py flushes it where something can see it. */
#if SPU_A64_FPCR && defined(__ARM_NEON) && !defined(SPU_SCALAR_HELPERS)
#ifdef K_POISON     /* a test build: every zero result comes out as -0 (the worst case the dirty-lane analysis has to cover) */
#define K_RAW_RES(S) vorrq_u32((S), vandq_u32(vceqzq_u32(S), vdupq_n_u32(0x80000000u)))
#else
#define K_RAW_RES(S) (S)
#endif
#define K_RAW_OUT(S, acc) ({ const uint32x4_t _s = (S); *(acc) = vmaxq_u32(*(acc), vandq_u32(_s, vdupq_n_u32(0x7FFFFFFFu))); u128 _r; vst1q_u32(_r._u32, K_RAW_RES(_s)); _r; })
#define K_RAW_ADD(a, b, negb) ({ float32x4_t _x = vreinterpretq_f32_u32(vld1q_u32((a)._u32)); \
    const float32x4_t _y = vreinterpretq_f32_u32(veorq_u32(vld1q_u32((b)._u32), vdupq_n_u32(negb))); __asm__("" : "+w"(_x)); \
    vreinterpretq_u32_f32(vaddq_f32(_x, _y)); })
#define K_RAW_MUL(a, b) ({ float32x4_t _x = vreinterpretq_f32_u32(vld1q_u32((a)._u32)); __asm__("" : "+w"(_x)); \
    vreinterpretq_u32_f32(vmulq_f32(_x, vreinterpretq_f32_u32(vld1q_u32((b)._u32)))); })
#define K_RAW_FMA_(a, b, c, negp, negc) ({ float32x4_t _x = vreinterpretq_f32_u32(veorq_u32(vld1q_u32((a)._u32), vdupq_n_u32(negp))); \
    const float32x4_t _z = vreinterpretq_f32_u32(veorq_u32(vld1q_u32((c)._u32), vdupq_n_u32(negc))); __asm__("" : "+w"(_x)); \
    vreinterpretq_u32_f32(vfmaq_f32(_z, _x, vreinterpretq_f32_u32(vld1q_u32((b)._u32)))); })
#elif SPU_X86_SIMD && SPU_X64_MXCSR && !defined(SPU_FLOAT_RZ_CHECK)
#ifdef K_POISON
#define K_RAW_RES(S) _mm_or_si128((S), _mm_and_si128(_mm_cmpeq_epi32((S), _mm_setzero_si128()), _mm_set1_epi32((int)0x80000000u)))
#else
#define K_RAW_RES(S) (S)
#endif
#define K_RAW_OUT(S, acc) ({ const __m128i _s = (S); *(acc) = _mm_max_epu32(*(acc), _mm_and_si128(_s, _mm_set1_epi32(0x7FFFFFFF))); spu__xs(K_RAW_RES(_s)); })
#define K_RAW_ADD(a, b, negb) ({ __m128 _x = _mm_castsi128_ps(spu__xl(a)); \
    const __m128 _y = _mm_castsi128_ps(_mm_xor_si128(spu__xl(b), _mm_set1_epi32((int)(negb)))); __asm__("" : "+x"(_x)); _mm_castps_si128(_mm_add_ps(_x, _y)); })
#define K_RAW_MUL(a, b) ({ __m128 _x = _mm_castsi128_ps(spu__xl(a)); const __m128 _y = _mm_castsi128_ps(spu__xl(b)); __asm__("" : "+x"(_x)); \
    _mm_castps_si128(_mm_mul_ps(_x, _y)); })
#define K_RAW_FMA_(a, b, c, negp, negc) ({ __m128 _x = _mm_castsi128_ps(_mm_xor_si128(spu__xl(a), _mm_set1_epi32((int)(negp)))); \
    const __m128 _y = _mm_castsi128_ps(spu__xl(b)); \
    const __m128 _z = _mm_castsi128_ps(_mm_xor_si128(spu__xl(c), _mm_set1_epi32((int)(negc)))); __asm__("" : "+x"(_x)); \
    _mm_castps_si128(_mm_fmadd_ps(_x, _y, _z)); })
#else      /* a configuration without speculation (the per-op forms, which are exact): the same names over the lifted helpers */
#define K_RAW_FA(a, b, acc)        spu_fa_spec((a), (b), (acc))
#define K_RAW_FS(a, b, acc)        spu_fs_spec((a), (b), (acc))
#define K_RAW_FM(a, b, acc)        spu_fm_spec((a), (b), (acc))
#define K_RAW_FMA(a, b, c, acc)    spu_fma_spec((a), (b), (c), (acc))
#define K_RAW_FMS(a, b, c, acc)    spu_fms_spec((a), (b), (c), (acc))
#define K_RAW_FNMS(a, b, c, acc)   spu_fnms_spec((a), (b), (c), (acc))
#define K_RAW_NONE 1
#endif
#ifndef K_RAW_NONE
#define K_RAW_FA(a, b, acc)        K_RAW_OUT(K_RAW_ADD((a), (b), 0u), (acc))
#define K_RAW_FS(a, b, acc)        K_RAW_OUT(K_RAW_ADD((a), (b), 0x80000000u), (acc))
#define K_RAW_FM(a, b, acc)        K_RAW_OUT(K_RAW_MUL((a), (b)), (acc))
#define K_RAW_FMA(a, b, c, acc)    K_RAW_OUT(K_RAW_FMA_((a), (b), (c), 0u, 0u), (acc))
#define K_RAW_FMS(a, b, c, acc)    K_RAW_OUT(K_RAW_FMA_((a), (b), (c), 0u, 0x80000000u), (acc))
#define K_RAW_FNMS(a, b, c, acc)   K_RAW_OUT(K_RAW_FMA_((a), (b), (c), 0x80000000u, 0u), (acc))
#endif
#ifdef K_VERIFY
#include <stdlib.h>
#define K_VER_C(X, a, b, c, d, id) do { const u128 _x = (X); if (_x._u32[0] != (a) || _x._u32[1] != (b) || _x._u32[2] != (c) || _x._u32[3] != (d)) { \
    fprintf(stderr, "K_VERIFY: constant claim %s wrong: %08X %08X %08X %08X\n", id, _x._u32[0], _x._u32[1], _x._u32[2], _x._u32[3]); abort(); } } while (0)
#define K_VER_S(X, E, off, id) do { const u128 _x = (X); if (_x._u32[0] != (uint32_t)((E) + (uint32_t)(off))) { \
    fprintf(stderr, "K_VERIFY: base+offset claim %s wrong: %08X\n", id, _x._u32[0]); abort(); } } while (0)
#endif
#endif      /* J220_K_HEADER_DONE */
"""


def emit(cfg, entry, nodes, succ, lab, entry_live, written, locals_, out_path, notes, ins, dflow, live_in, form1=False):
    tag = cfg["tag"]
    fold = ins is not None
    flush_at, eflush, dsin = dflow if dflow else ([[] for _ in nodes], {}, None)
    L = []
    w = L.append
    nn = len(nodes)
    callouts = [i for i, nd in enumerate(nodes) if nd.kind == "callout"]
    regs_entry = set(int(x[1:]) for x in entry_live if x.startswith("r") and x[1:].isdigit())
    for i in callouts:
        regs_entry |= {int(x[1:]) for x in nodes[i].sync}
    regs_entry = sorted(regs_entry)
    stores = sorted(r for r in (int(x[1:]) for x in written if x.startswith("r") and x[1:].isdigit()) if r in EXIT_READS)
    # ---- pass 1: the folds (fast copy)
    text = {}                       # node index -> replacement statement text
    deps_used = set()
    pool_used = False
    cnt = collections.Counter()
    for i, nd in enumerate(nodes):
        if nd.kind != "asg" or not fold:
            continue
        st = ins[i]
        op = nd.op

        def g(a):
            return st.get(a) if isinstance(a, str) and not re.match(r"^-?(0x[0-9A-Fa-f]+|\d+)$", a) else None
        d = cexpr(nd.dst)
        if op == "spu_shufb":
            c = g(nd.args[2])
            if c and c[0] == "C":
                A, B = cexpr(nd.args[0]), cexpr(nd.args[1])
                f = F.shuf_fold(A, B, c[1])
                if f is None:
                    f = "spu_shufb(%s, %s, %s)" % (A, B, F.k128(c[1]))
                    cnt["shufb pattern constant, byte form"] += 1
                else:
                    cnt["shufb -> lane shuffle"] += 1
                deps_used |= c[2]
                text[i] = "    %s = %s;" % (d, f)
        elif op == "spu_rotqbyi" and int(nd.args[1], 0) % 4 == 0:
            amt = int(nd.args[1], 0) & 15
            A = cexpr(nd.args[0])
            text[i] = "    %s = %s;" % (d, A if amt == 0 else "K_ROTW(%s, %d)" % (A, amt // 4))
            cnt["rotqbyi by whole words -> lane rotate"] += 1
        elif op == "spu_rotqby":
            m = F.w0mod16(g(nd.args[1]))
            if m:
                amt = m[0]
                A = cexpr(nd.args[0])
                deps_used |= m[1]
                text[i] = "    %s = %s;" % (d, A if amt == 0 else ("K_ROTW(%s, %d)" % (A, amt // 4) if amt % 4 == 0 else "spu_rotqbyi(%s, %d)" % (A, amt)))
                cnt["rotqby by a known amount"] += 1
        elif op in ("spu_cwd", "spu_cbd", "spu_chd", "spu_cdd", "spu_cwx", "spu_cbx", "spu_chx", "spu_cdx"):
            v = F.eval_asg(nd, st)
            if v and v[0] == "C":
                deps_used |= v[2]
                text[i] = "    %s = %s;" % (d, F.k128(v[1]))
                cnt["insert mask %s -> constant" % op] += 1
    # ---- stores: classified by the address expression
    sbase = {}                      # base -> [lo, hi] of the offsets stored at
    guard_store = set()
    nstore = collections.Counter()
    for i, nd in enumerate(nodes):
        if nd.kind != "st":
            continue
        if not fold:
            continue
        st = ins[i]
        total_const, base, off, ok = 0, None, 0, True
        for t in [x.strip() for x in nd.addr.split(" + ")]:
            mm = re.match(r"^(\S+?)\._u32\[0\]$", t)
            if mm:
                v = st.get(mm.group(1))
                if v is None:
                    ok = False; break
                if v[0] == "C":
                    total_const += v[1][0]
                else:
                    if base is not None:
                        ok = False; break
                    base, off = v[1], v[2]
            else:
                total_const += int(t, 0)
        if ok and base is None:
            a = total_const & 0x3FFF0
            if F.in_pool(a) or F.in_pool((a + 15) & 0x3FFFF):
                raise SystemExit("a store into the constant pool at node %d" % i)
            nstore["constant address"] += 1
        elif ok:
            o = (off + total_const) & 0xFFFFFFFF
            if o >= 0x80000000:
                o -= 1 << 32
            sbase.setdefault(base, set()).add(o)
            nstore["base %s + offset (checked once at the entry)" % base] += 1
        else:
            if F.POOL:
                guard_store.add(i)
            nstore["unknown address (checked after the store)" if F.POOL else "unknown address"] += 1
    notes.append("folds: %s" % dict(cnt))
    notes.append("stores: %s" % dict(nstore))
    # ---- the pool is used when a fact came from it (a constant read, tracked by absint) or whenever a fold exists: keep the checks whenever a store or a call-out can hit it
    pool_used = fold and bool(F.POOL)
    # ---- the facts to check after a call-out
    verify = {}
    for i in callouts:
        nd = nodes[i]
        v = []
        if fold:
            st_after = F.transfer(nd, ins[i])
            for x in sorted(nd.keep_names, key=lambda x: int(x[1:])):
                f = st_after.get(x)
                if f is None:
                    continue
                v.append((x, f))             # (the check compares the register with the fact's value itself: no alignment assumption is needed for it)
        verify[i] = v
    # ---- the bail points: the node after a checked store / a call-out, and the labels of the exact copy there
    bail_after = {i for i in guard_store} | (set(callouts) if fold else set())
    if fold:
        for i in bail_after:
            if i + 1 >= nn:
                raise SystemExit("a bail point at the end of the function")
    notes.append("call-outs: %s" % ", ".join(("0x%s@%d (%d facts checked after the call)" % (nodes[i].callee, i, len(verify[i]))) if MEM else
                                             ("0x%s@%d (sync %d, reload %d, check %d)" % (nodes[i].callee, i, len(nodes[i].sync), len(nodes[i].reload), len(verify[i]))) for i in callouts))
    notes.append("form: %s; constant pool: %s" % ("registers stay in the context (every register is left as the lifted function leaves it)" if MEM else "registers in local copies, synced around call-outs",
                                                   "%d quadwords" % len(F.POOL) if F.POOL else "none"))
    # ---- header and function
    w("/* GENERATED by switch/natives/enemy/gen220k.py from the lifted %s function 0x%s: do not edit; rerun the generator. */" % (cfg["mod"], entry))
    for nline in notes:
        if nline.startswith(("source:", "folds:", "stores:", "deferred", "call 0x", "call-out", "form:")):
            w("/* %s */" % nline)
    shared_start = len(L)
    L.extend(HEADER.split("\n"))
    ranges = F.POOL_RANGES
    # the pool helpers of this module
    w("/* the constant pool of the module %s: %d quadwords the generated code treats as constants; the entry checks them, and a store or a call-out that may change one makes the run leave the fast copy */" % (tag, len(F.POOL)))
    w("static const struct { uint32_t a; uint32_t w[4]; } k_pool_%s[%d] = {" % (tag, len(F.POOL)))
    for a in sorted(F.POOL):
        w("    { 0x%05XU, { 0x%08XU, 0x%08XU, 0x%08XU, 0x%08XU } }," % (a, *F.POOL[a]))
    w("};")
    w("/* the return pcs of the calls this native inlines: the drains the lifted function makes there (a call-bracket step: depth ring, pending transfer) and the native does not */")
    w("static const uint32_t k_inlined_pcs_%s[%d] __attribute__((unused)) = { %s };" % (tag, len(INLINED_PCS), ", ".join("0x%X" % p for p in sorted(INLINED_PCS))))
    if F.POOL:
        w("static inline int K_POOL_OK_%s(const spu_context* ctx)" % tag)
        w("{")
        w("    uint32_t bad = 0;")
        w("    for (int q = 0; q < %d; q++) { const u128 v = spu_ls_read128(ctx, k_pool_%s[q].a); bad |= (v._u32[0] ^ k_pool_%s[q].w[0]) | (v._u32[1] ^ k_pool_%s[q].w[1]) | (v._u32[2] ^ k_pool_%s[q].w[2]) | (v._u32[3] ^ k_pool_%s[q].w[3]); }" % (len(F.POOL), tag, tag, tag, tag, tag))
        w("    return bad == 0;")
        w("}")
        w("/* a store of one quadword at LS address a (low four bits ignored, as the store does) reached the pool */")
        w("static inline int K_HIT_%s(uint32_t a)" % tag)
        w("{")
        w("    a &= 0x3FFF0u;")
        w("    return " + " | ".join("((uint32_t)(a - 0x%05XU) < 0x%XU)" % (lo, hi - lo) for lo, hi in ranges) + ";")
        w("}")
        w("/* stores at (entry word 0 of a register) + lo..hi (quadwords, so hi + 16 is the end) stay inside the store and clear of the pool */")
        w("static inline int K_RANGE_OK_%s(uint32_t b, int lo, int hi)" % tag)
        w("{")
        w("    if (b >= 0x40000u) return 0;")
        w("    const int64_t a0 = (int64_t)b + lo - 15, a1 = (int64_t)b + hi + 16;      /* (a store of offset o writes the quadword at (b + o) & ~15) */")
        w("    return a0 >= -15 && a1 <= 0x40000 && " + " && ".join("(a1 <= 0x%05X || a0 >= 0x%05X)" % (lo, hi) for lo, hi in ranges) + ";")
        w("}")
    for c in sorted(CALLOUT):
        w("extern void %s_spu_func_%08X(spu_context* ctx);" % (cfg["mod"], int(c, 16)))
    if form1:                                   # the helpers, tables and declarations come from the form 0 file, included first
        del L[shared_start:]
    w("static int k%s_%s%s(spu_context* ctx)\n{" % (tag, entry, "_f1" if form1 else ""))
    if not MEM:
        w("    u128 R[128];")
    nm = sorted(x for x in locals_ if not x.startswith("_n"))
    nnn = sorted(x for x in locals_ if x.startswith("_n"))
    for chunk in (nm[i:i + 12] for i in range(0, len(nm), 12)):
        w("    u128 __attribute__((unused)) %s;" % ", ".join(chunk))
    for chunk in (nnn[i:i + 12] for i in range(0, len(nnn), 12)):
        w("    u128 __attribute__((unused)) %s;" % ", ".join(chunk))
    for r in ([] if MEM else regs_entry):
        w("    R[%d] = ctx->gpr[%d];" % (r, r))
    w("    K_PRECONDITIONS(R);")
    w("    /* the entry assumptions of the folds (a call that does not meet them is declined before anything is written) */")
    for b in sorted(deps_used, key=lambda x: int(x[1:])):
        w("    if (%s._u32[0] & 15u) { K_PRE_FAIL(K_ID_%s_%s); return 0; }     /* %s is quadword aligned */" % (RN(b[1:]), tag, entry, b))
    for b in sorted(sbase if F.POOL else (), key=lambda x: int(x[1:])):
        offs = sorted(sbase[b])
        clusters = [[offs[0], offs[0]]]
        for o in offs[1:]:                       # offsets less than 64 bytes apart share one range check
            if o - clusters[-1][1] <= 64:
                clusters[-1][1] = o
            else:
                clusters.append([o, o])
        for lo, hi in clusters:
            w("    if (!K_RANGE_OK_%s(%s._u32[0], %d, %d)) { K_PRE_FAIL(K_ID_%s_%s); return 0; }   /* the stores at %s%+d..%+d stay clear of the constant pool */" % (tag, RN(b[1:]), lo, hi, tag, entry, b, lo, hi))
    if pool_used:
        w("    if (!K_POOL_OK_%s(ctx)) { K_PRE_FAIL(K_ID_%s_%s); return 0; }          /* the constant pool holds what the folds assume */" % (tag, tag, entry))
    for b in F.ENTRY_BASES:
        w("    const uint32_t E_%s __attribute__((unused)) = %s._u32[0];" % (b, RN(b[1:])))
    plane = cfg.get("plane")
    loc = None
    if form1:
        loc = Locals(nodes, succ, lab, cfg["loop"], verify)
        notes.append("loop locals: %d nodes in the loop, %d scratch registers" % (len(loc.region), len(loc.used)))
        w("/* %s */" % notes[-1])
        w("    kv4 __attribute__((unused)) %s;" % ", ".join("s%d" % r for r in sorted(loc.used)))
    nfl = [0, 0]

    def fl_lines(lst, indent="    "):
        out = []
        for name, dm in lst:
            out.append("%s%s = K_FL(%s, %s);" % (indent, cexpr(name), cexpr(name), keep4(dm)))
        return out

    def bail_flush(i):
        """the flushes that make every raw lane live after node i canonical (what the exact copy expects), as (name, lane mask)"""
        if dsin is None:
            return []
        o, _ = DF.step(nodes[i], dsin[i], ins[i])
        e0 = {nm_: dm for nm_, dm in eflush.get((i, 0), [])}
        out = []
        for k, (t, mk) in sorted(o.items()):
            if k not in live_in[i + 1]:
                continue
            m = DF.lanemask(t) & ~e0.get(k, 0)
            if m:
                out.append((k, m))
        return out

    def emit_body(prefix, fast):
        """the statements of every node; fast: the folds, the deferred flushes, the checks that leave for the exact copy"""
        def lbl(x):
            return prefix + x
        for i, nd in enumerate(nodes):
            k = nd.kind
            if fast:
                for ln in fl_lines(flush_at[i]):
                    w(ln); nfl[0] += 1
                e0, e1 = eflush.get((i, 0), []), eflush.get((i, 1), [])
            else:
                e0, e1 = [], []
            if not fast and (i in bail_after):
                pass
            if not fast and (i - 1) in bail_after and (i - 1) >= 0:
                w("G_n%d:;" % i)
            start = len(L)
            L_ = loc if (fast and loc) else None
            inr = L_ is not None and i in L_.region

            def edge(j, indent="    "):
                return L_.edge(i, j, indent) if L_ else []

            def rewrite():
                if inr:
                    L[start:] = [to_locals(x) for x in L[start:]]
            if k == "label":
                w("%s:;" % lbl(nd.label))
            elif k == "goto":
                for ln in fl_lines(e0):
                    w(ln); nfl[1] += 1
                for ln in edge(lab[nd.target]):
                    w(ln)
                w("    goto %s;" % lbl(nd.target))
            elif k == "cgoto":
                if e0:
                    w("    if (%s) {" % cexpr(nd.cond))
                    for ln in fl_lines(e0, "        "):
                        w(ln); nfl[1] += 1
                    w("        goto %s; }" % lbl(nd.target))
                else:
                    taken = edge(lab[nd.target], "        ")
                    cond = cexpr(nd.cond)
                    if inr:
                        cond = to_locals(cond)
                    if taken:
                        w("    if (%s) {" % cond)
                        for ln in taken:
                            w(ln)
                        w("        goto %s; }" % lbl(nd.target))
                    else:
                        w("    if (%s) goto %s;" % (cond, lbl(nd.target)))
                for ln in edge(i + 1):
                    w(ln)
            elif k == "ret":
                for ln in fl_lines(e0):
                    w(ln); nfl[1] += 1
                if fast and plane and nd.target == plane["ret"]:
                    if inr:
                        w("    if (plane_miss) {")
                        for ln in L_.store(L_.din[i] & PLANE_REGS, "plane store", "        "):
                            w(ln)
                        w("        j220_plane_store(plane_miss,ctx->gpr);")
                        w("    }")
                    else:
                        w("    if (plane_miss) j220_plane_store(plane_miss,ctx->gpr);")
                for ln in edge(lab[nd.target] if nd.target else None):
                    w(ln)
                w("    goto %s;" % (lbl(nd.target) if nd.target else "nat_exit"))
            elif k == "spec_begin":
                w("    { spu_spec_acc sa = SPU_SPEC_INIT();")
                w("      if (__builtin_expect(k_spec_fail[%d] < g_spu_spec_cap, 1)) {" % nd.n)
            elif k == "spec_commit":
                nfl[1] += len(e0)
                commits = "".join("%s = %s; " % (cexpr(d), s) for d, s in nd.commits)
                if inr:
                    commits = to_locals(commits)
                done = lab["%sspu_spec_done_%d" % (nd.label, nd.n)]
                assert not edge(i + 1)
                commits += "".join(l.strip() + " " for l in edge(done))
                w("        if (__builtin_expect(SPU_SPEC_OK(sa), 1)) { %s%sgoto %sspu_spec_done_%d; }" %
                  (commits, "".join(l.strip() + " " for l in fl_lines(e0)), lbl(nd.label), nd.n))
                w("        if (k_spec_fail[%d] < 255) k_spec_fail[%d]++;" % (nd.n, nd.n))
                w("      }")
                for ln in fl_lines(e1):
                    w(ln); nfl[1] += 1
            elif k == "spec_fail":
                pass
            elif k == "spec_end":
                w("    %sspu_spec_done_%d:; }" % (lbl(nd.label), nd.n))
            elif k == "st":
                if fast and i in guard_store:
                    w("    { const uint32_t ka = %s; spu_ls_write128(ctx, ka, %s);" % (cexpr(nd.addr), cexpr(nd.args[0])))
                    fl = bail_flush(i)
                    w("      if (__builtin_expect(K_HIT_%s(ka), 0)) {" % tag)
                    for ln in fl_lines(fl, "          "):
                        w(ln)
                    w("          K_BAIL(%d); goto G_n%d; } }" % (i, i + 1))
                else:
                    w("    spu_ls_write128(ctx, %s, %s);" % (cexpr(nd.addr), cexpr(nd.args[0])))
            elif k == "callout":
                w("    { /* call-out: the lifted function 0x%s, called as the lifted code calls it%s */" % (nd.callee, "" if MEM else "; the registers it reads / that are live after the call go to the context, those it may rewrite come back"))
                for x in ([] if MEM else nd.sync):
                    w("      ctx->gpr[%s] = R[%s];" % (x[1:], x[1:]))
                if inr:
                    store, load = L_.at_call(i)
                    for ln in L_.store(store, "call-out 0x%s" % nd.callee, "      "):
                        w(ln)
                    stale = sorted(L_.din[i] - store)
                    if stale:               # a test build: what was not written back is scribbled, so a read set that is too small shows
                        w("#ifdef K_VERIFY")
                        for n in stale:
                            w("      memset(&ctx->gpr[%d], 0xA5, 16);" % n)
                        w("#endif")
                w("      const int32_t _si = (int32_t)ctx->image_id; ctx->host_depth++; %s_spu_func_%08X(ctx); spu_drain_call(ctx, %s); ctx->host_depth--; spu_img_restore(ctx, _si);" % (cfg["mod"], int(nd.callee, 16), nd.pc))
                for x in ([] if MEM else nd.reload):
                    w("      R[%s] = ctx->gpr[%s];" % (x[1:], x[1:]))
                if inr:
                    for ln in L_.load(load, "      "):
                        w(ln)
                if fast and fold:
                    conds = []
                    for x, f in verify[i]:
                        if f[0] == "C":
                            conds.append("K_NE4(%s, 0x%08XU, 0x%08XU, 0x%08XU, 0x%08XU)" % ((cexpr(x),) + tuple(f[1])))
                        else:
                            conds.append("(%s._u32[0] != (uint32_t)(E_%s + 0x%08XU))" % (cexpr(x), f[1], f[2]))
                    if pool_used:
                        conds.append("(uint32_t)!K_POOL_OK_%s(ctx)" % tag)
                    fl = bail_flush(i)
                    test = " | ".join("(uint32_t)(%s)" % c for c in conds) if conds else "0"
                    if inr:
                        test = to_locals(test)
                    w("      if (__builtin_expect((%s) != 0, 0)) {" % test)
                    for ln in fl_lines(fl, "          "):
                        w(ln)
                    if inr:
                        for ln in L_.store(L_.out(i), "exact copy", "          "):
                            w(ln)
                    w("          K_BAIL(%d); goto G_n%d; } }" % (i, i + 1))
                else:
                    w("    }")
            elif k == "asg":
                if fast and i in text:
                    w(text[i])
                elif nd.op == "spu_ls_read128":
                    w("    %s = spu_ls_read128(ctx, %s);" % (cexpr(nd.dst), cexpr(nd.addr)))
                elif nd.op == "copy":
                    w("    %s = %s;" % (cexpr(nd.dst), cexpr(nd.args[0])))
                else:
                    a_ = ", ".join(cexpr(a).replace("&_sa", "&sa") for a in nd.args)
                    opn = RAWMAP.get(nd.op, nd.op) if (fast and dsin is not None) else nd.op
                    w("    %s = %s(%s);" % (cexpr(nd.dst), opn, a_))
                if fast and fold:      # the claims of the analysis, checked at run time in a K_VERIFY build
                    post = F.transfer(nd, ins[i])
                    v = post.get(nd.dst)
                    if v and v[0] == "C":
                        w("#ifdef K_VERIFY\n    K_VER_C(%s, 0x%08XU, 0x%08XU, 0x%08XU, 0x%08XU, \"n%d\");\n#endif" % (cexpr(nd.dst), *v[1], i))
                    elif v and v[0] == "S":
                        w("#ifdef K_VERIFY\n    K_VER_S(%s, E_%s, 0x%08XU, \"n%d\");\n#endif" % (cexpr(nd.dst), v[1], v[2], i))
                rewrite()
                if fast and plane and nd.op == "spu_link" and nd.args == [plane["link"]]:
                    w("    /* Local hook around the generated c10 arithmetic, tested against 230g. */")
                    w("    J220PlaneEntry *plane_miss=NULL;")
                    if inr:
                        w("    if (t_planes && j220_plane_probe(ctx,&plane_miss)) {")
                        for ln in L_.load(L_.used & PLANE_REGS, "        "):
                            w(ln)
                        w("        goto c10_ret;")
                        w("    }")
                    else:
                        w("    if (t_planes && j220_plane_probe(ctx,&plane_miss)) goto c10_ret;")
            else:
                raise SystemExit("emit: %s" % k)
            if k == "st":
                rewrite()
            if k in ("asg", "st", "spec_begin", "spec_fail", "spec_end", "label"):
                for ln in fl_lines(e0):
                    w(ln); nfl[1] += 1
                if k in ("spec_begin", "spec_fail", "spec_end"):
                    assert not edge(i + 1)
                elif i + 1 < nn:
                    for ln in edge(i + 1):
                        w(ln)
    emit_body("", True)
    w("nat_exit:")
    for r in ([] if MEM else stores):
        w("    ctx->gpr[%d] = R[%d];" % (r, r))
    w("    return 1;")
    if fold:
        w("    /* ---- the exact copy: the same statements, no folds, every float result flushed at once (entered from the checks above) ---- */")
        emit_body("G_", False)
        w("    goto nat_exit;")
    w("}")
    notes.append("deferred flush of float results: %d flush statements before consumers, %d on edges (lane-precise), spec float ops emitted raw: %s; exact copy: %s" %
                 (nfl[0], nfl[1], dsin is not None, fold))
    for nline in notes:
        if nline.startswith("deferred"):
            L.insert(1, "/* %s */" % nline)
    open(out_path, "w").write("\n".join(L) + "\n")


if __name__ == "__main__":
    main()
