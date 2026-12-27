"""Profile grouping for the renderer, runtime, native jobs and lifted SPU and PPU code.

Groups (one raw profile file each, see hz_pgo2.c):
  rend the renderer cluster, LTO-combined into the archive member renderer-route.o (built by the caller, not via select_units)
  rt   engine units under engine/runtime/spu, engine/libs/spurs, engine/runtime/syscalls and engine/runtime/*.c (spu_channels.c, wws_*.c, ...)
       - members of libps3recomp_runtime.a
  nat  work/port-switch/spu/zz_native_*/spu_recomp.c (the SPU natives; each includes its native source)
  spu  the other lifted SPU modules (work/port-switch/spu/*, lle_spu/*)
  ppu  lifted PPU (work/port-switch/recompiled, lle) and engine/runtime/ppu/ppu_loader.cpp
  rest anything else that carries counters (must stay empty)

Instrumentation (training build):   GEN_FLAGS
Use build:                          use_flags(profdata)
Both builds must keep every other flag of the unit identical (the IR hash covers the CFG after the front end), and both set
-disable-vp (the hash includes the indirect-call site count) and the same static-function name prefix.
"""
import json
import shlex
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RENDERER_GROUP = "rend"
RENDERER_OBJECT = "renderer-route.o"
GROUPS = (RENDERER_GROUP, "rt", "nat", "spu", "ppu")            # selectable groups, in link order; "rest" is always last
ALL_GROUPS = GROUPS + ("rest",)
# Keep the checkout name when forming profile names for static functions.
STRIP_PREFIX = len(ROOT.parts) - 1
SKIP_LIST = ROOT / "switch/pgo/pgo2_skip.list"   # functions that crash the compiler when instrumented (see the file)
NAME_FLAGS = ["-mllvm", "-disable-vp", "-mllvm", f"-static-func-strip-dirname-prefix={STRIP_PREFIX}", f"-fprofile-list={SKIP_LIST}"]
# Plain loads and stores: the A57 has no LSE, an LL/SC counter hit by four SPU threads would distort the run.
# Lost counts are harmless for a profile.
GEN_FLAGS = ["-fprofile-generate", "-fprofile-update=single"] + NAME_FLAGS

# Units where the compiler crashes (AArch64 ISel, SelectionDAG::DeleteNode, signal 11) on instrumented functions with counter
# promotion on: job210 op10_visible, job204 run, job209 work_entry. Promotion off compiles them; the counters of those units then
# live in memory in the loops (slower and more contended in the training run, the same profile). Training build only: the flag
# does not touch the IR hash, the use build does not need it.
GEN_UNIT_EXTRA = {
    "zz_native_job204_native": ["-mllvm", "-do-counter-promotion=false"],
    "zz_native_job209_native": ["-mllvm", "-do-counter-promotion=false"],
    "zz_native_job210_native": ["-mllvm", "-do-counter-promotion=false"],
}


def gen_flags(entry):
    """Instrumentation flags of one unit (GEN_FLAGS plus the unit's compiler-crash workaround, if any)."""
    extra = []
    for key, fl in GEN_UNIT_EXTRA.items():
        if f"/{key}/" in entry["file"]:
            extra += fl
    return GEN_FLAGS + extra


# Link-time placement of the profile sections of each group (GNU ld input-section patterns, first match wins).
# Object names are as ninja/ar give them to ld: objects as CMakeFiles/Infamous2Recomp.dir/<dir>/<file>.obj, the runtime
# library as ps3recomp_sdk/libps3recomp_runtime.a:<member>.
PATTERNS = {
    RENDERER_GROUP: [f"*libps3recomp_runtime.a:{RENDERER_OBJECT}"],   # must precede rt, whose archive pattern also matches
    "rt": ["*libps3recomp_runtime.a:*", "*/engine/*.obj"],   # engine units that ninja links directly (spu_dispatch_mt.c)
    "nat": ["*/spu/zz_native_*/spu_recomp.c.obj"],
    "spu": ["*/spu/*.obj", "*/lle_spu/*.obj"],      # spu/*/spu_recomp.c.obj and the *_register.c.obj / spu_workloads.c.obj next to them
    "ppu": ["*/recompiled/ppu_recomp_*.cpp.obj", "*/lle/*/*_recomp_*.cpp.obj", "*ppu_loader.cpp.obj"],
    "rest": ["*"],
}
# profile sections of compiler-rt (-fprofile-generate); the first three are written per group, the rest only as empty ranges
SECTIONS = ("__llvm_prf_data", "__llvm_prf_cnts", "__llvm_prf_names", "__llvm_prf_bits", "__llvm_prf_vtab", "__llvm_prf_vns", "__llvm_prf_vnds")
PER_GROUP = {"__llvm_prf_data": "data", "__llvm_prf_cnts": "cnts", "__llvm_prf_names": "names"}


def ld_records():
    """Linker-script text for the profile sections: one contiguous span per section kind (the __start_/__stop_ symbols
    compiler-rt expects), inside it one contiguous range per group with __pgo2_<group>_<kind>_{b,e} symbols."""
    out = []
    for s in SECTIONS:
        out.append(f". = ALIGN(8); HIDDEN(__start_{s} = .);")
        if s in PER_GROUP:
            for g in ALL_GROUPS:
                out.append(f"HIDDEN(__pgo2_{g}_{PER_GROUP[s]}_b = .);")
                out += [f"KEEP({p}({s}))" for p in PATTERNS[g]]
                out.append(f"HIDDEN(__pgo2_{g}_{PER_GROUP[s]}_e = .);")
        else:
            out.append(f"KEEP(*({s}))")
        out.append(f"HIDDEN(__stop_{s} = .);")
    return "\n".join(out)


def patch_libnx_ld(libnx, out_dir, ld_name="switch-pgo.ld", specs_name="switch-pgo.specs"):
    """Write <out_dir>/switch-pgo.ld (libnx switch.ld plus the records after the .data input line) and the matching specs."""
    libnx, out_dir = Path(libnx), Path(out_dir)
    ld = (libnx / "switch.ld").read_text()
    marker = "*(.data .data.* .gnu.linkonce.d.*)"
    if ld.count(marker) != 1:
        raise SystemExit("Unknown libnx linker layout")
    (out_dir / ld_name).write_text(ld.replace(marker, marker + "\n" + ld_records()))
    specs = (libnx / "switch.specs").read_text()
    ld_ref = "%:getenv(DEVKITPRO /libnx/switch.ld)"
    if specs.count(ld_ref) != 1:
        raise SystemExit("Unknown libnx link specs")
    (out_dir / specs_name).write_text(specs.replace(ld_ref, str(out_dir / ld_name)))


def unit_group(rel):
    """Group of a source file given relative to the project root, or None when the unit is not part of the pgo2 set."""
    if rel.endswith("_weak.c"):          # weak fallbacks (spu_tsp_weak.c ...): no work done, keep them out
        return None
    if rel.startswith("work/port-switch/spu/zz_native_"):
        return "nat"
    if rel.startswith("work/port-switch/spu/") or rel.startswith("work/port-switch/lle_spu/"):
        return "spu"
    if rel.startswith(("work/port-switch/recompiled/", "work/port-switch/lle/")) or rel == "engine/runtime/ppu/ppu_loader.cpp":
        return "ppu"
    if rel.startswith(("engine/runtime/spu/", "engine/libs/spurs/", "engine/runtime/syscalls/")):
        return "rt"
    if rel.startswith("engine/runtime/") and rel.count("/") == 2:      # engine/runtime/*.c
        return "rt"
    return None


def select_units(commands, groups):
    """Compile-database entries of the chosen groups: [(group, entry)]. Keep compile-database order."""
    chosen = []
    for e in commands:
        f = Path(e["file"])
        try:
            rel = str(f.relative_to(ROOT))
        except ValueError:
            continue
        g = unit_group(rel)
        if g in groups:
            chosen.append((g, e))
    return chosen


def use_flags(profile, pgso_off=True):
    """Flags that consume the merged profile. Everything missing or stale is only a warning (never -Werror): a function without
    a matching profile record compiles with LLVM's static heuristics, as before. -pgso=false keeps functions and blocks that the
    training run never reached from being optimised for size (the profile says 'cold', the route simply did not go there)."""
    flags = [f"-fprofile-use={profile}"] + NAME_FLAGS + [
        "-Wno-profile-instr-missing", "-Wno-profile-instr-unprofiled", "-Wno-profile-instr-out-of-date"]
    if pgso_off:
        flags += ["-mllvm", "-pgso=false"]
    return flags


def unit_command(entry, obj, extra):
    """The unit's compile command with the output moved to obj and extra flags appended."""
    cmd = shlex.split(entry["command"])
    cmd[cmd.index("-o") + 1] = str(obj)
    return cmd + list(extra)


if __name__ == "__main__":
    import sys
    if sys.argv[1:2] == ["ld"]:
        print(ld_records())
    elif sys.argv[1:2] == ["units"]:
        cc = json.loads(Path(sys.argv[2]).read_text())
        gs = sys.argv[3].split(",") if len(sys.argv) > 3 else GROUPS
        for g, e in select_units(cc, gs):
            print(g, Path(e["file"]).relative_to(ROOT))
