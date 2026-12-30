#!/usr/bin/env python3
"""mkref220.py <lifted spu_recomp.c> <module name> <out.c> <prefix> <entry hex>... : the call closure of the given functions of the lifted module, renamed
<prefix>_<addr>, without any native hook: the reference the generated native is compared with (copied from mkref.py, the module and the prefix are arguments)."""
import re, sys
args = list(sys.argv[1:])
hostile = set()
if "--hostile" in args:               # --hostile 91B8,5EE0: after every call of these callees in a ROOT function, a call of k_hostile(ctx) (the test's hook that may rewrite a callee-saved register)
    i = args.index("--hostile"); hostile = {x.upper().zfill(8) for x in args[i + 1].split(",")}; del args[i:i + 2]
src, MOD, out, PFX = args[:4]
roots = [a.upper().zfill(8) for a in args[4:]]
lines = open(src, errors="replace").read().split("\n")
pat = re.compile(r"^void %s_spu_func_([0-9A-F]{8})\(spu_context\* ctx\) \{$" % MOD)
spans = {}
cur = None
for i, l in enumerate(lines):
    m = pat.match(l)
    if m:
        cur = m.group(1); st = i
    elif l == "}" and cur:
        spans[cur] = (st, i); cur = None
ref = re.compile(MOD + r"_spu_func_([0-9A-F]{8})")
need, todo = set(), list(roots)
while todo:
    a = todo.pop()
    if a in need:
        continue
    need.add(a)
    s, e = spans[a]
    for l in lines[s:e + 1]:
        for m in ref.finditer(l):
            if m.group(1) != a:
                todo.append(m.group(1))
o = ['#include "spu_recomp.h"', '#include "spu_helpers.h"', "static unsigned char spu_spec_fail[256];",
     "#ifndef REF_NOLOG", '#include "refhook.h"', "#endif"]
o += ["void k_hostile(spu_context* ctx, int id);", "#ifndef K_HOSTILE", "#define K_HOSTILE(c, id) k_hostile((c), (id))", "#endif"]
o += ["void %s_%s(spu_context* ctx);" % (PFX, a) for a in sorted(need)]
for a in sorted(need):
    s, e = spans[a]
    for l in lines[s:e + 1]:
        if "spu_native_entry" in l:
            continue
        nl = ref.sub(lambda m: PFX + "_" + m.group(1), l)
        if a in roots and hostile:
            for h in hostile:
                if re.search(r"%s_%s\(ctx\); spu_drain_call" % (PFX, h), nl):
                    nl += " K_HOSTILE(ctx, %d);" % int(h, 16)
        o.append(nl)
    o.append("")
open(out, "w").write("\n".join(o) + "\n")
print("reference of %s: %d functions: %s" % (",".join(roots), len(need), " ".join(sorted(need))))
