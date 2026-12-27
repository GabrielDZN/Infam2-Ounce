"""Shared PC natives must still compile before a Switch lift has generated local includes."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as work:
    # Copy the shared sources so the test also exercises a clean checkout after a local lift.
    native = Path(work) / "natives/spu"
    shutil.copytree(root / "natives/spu", native,
                    ignore=shutil.ignore_patterns("edge223_bones.h", "job204_skip_iter.inc",
                                                  ".switch-native-*", "test", "tools"))
    include = [native, *(root / "engine" / d for d in (
        "runtime/spu", "include", "runtime/ppu", "runtime/memory",
        "runtime/syscalls", "runtime/platform", "libs/video"))]
    flags = [os.environ.get("CC", "cc"), "-std=gnu11", "-mavx2", "-mfma", "-msse4.1",
             "-DSPU_LS_FASTPATH=1", "-DSPU_FLOAT_RZ_ONLY=1", "-Wno-attributes", "-fsyntax-only",
             *["-I" + str(d) for d in include]]
    for source in ("edge223_native.c", "job204_native.c"):
        subprocess.run([*flags, "-D_aligned_malloc(n,a)=aligned_alloc(a,n)", native / source], check=True)
    subprocess.run([*flags, root / "switch/tests/test_edge_mat.c"], check=True)
print("PASS shared Edge, job 204 and materialization test compile without a Switch lift")
