"""Profile sections for the renderer must precede the catch-all runtime archive."""
from fnmatch import fnmatchcase
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pgo"))
import pgo2_build as pgo


def group(object_name):
    return next(group for group in pgo.ALL_GROUPS
                for pattern in pgo.PATTERNS[group] if fnmatchcase(object_name, pattern))


assert group("ps3recomp_sdk/libps3recomp_runtime.a:renderer-route.o") == "rend"
assert group("ps3recomp_sdk/libps3recomp_runtime.a:spu_channels.c.obj") == "rt"
assert group("CMakeFiles/Infamous2Recomp.dir/repo-switch/engine/runtime/spu/spu_dispatch_mt.c.obj") == "rt"
assert group("build/work/port-switch/spu/zz_native_job204_native/spu_recomp.c.obj") == "nat"
assert group("build/work/port-switch/spu/jobmod_test/spu_recomp.c.obj") == "spu"
assert group("build/work/port-switch/recompiled/ppu_recomp_000.cpp.obj") == "ppu"
assert group("unrelated/data/a.obj") == "rest"
records = pgo.ld_records()
assert records.index("__pgo2_rend_data_b") < records.index("__pgo2_rt_data_b")
print("PASS renderer, runtime, native, SPU and PPU profile groups")
