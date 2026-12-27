#!/usr/bin/env python3
"""Build and run test_edge_idx_engine.c on Linux: the real draw engine, Edge item table and index store against the stub backend.

    python3 -I test_edge_idx_engine.py [--sanitize] [--out <dir>]

Exit 0 = every check passed."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

INCLUDES = ["include", "libs/system", "libs/filesystem", "libs/input", "libs/audio", "libs/video", "libs/network", "libs/spurs", "libs/sync",
            "libs/codec", "libs/font", "libs/misc", "runtime/spu", "runtime/platform", "runtime", "runtime/memory", "runtime/diag",
            "runtime/ppu", "libs/video/tests"]
ENGINE_SOURCES = ["rsx_draw_engine.c", "rsx_dispatch.c", "rsx_vertex_compact.c", "rsx_vertex_fetch.c", "rsx_texture_layout.c",
                  "rsx_fp_decompiler.c", "rsx_vp_decompiler.c", "rsx_button_icons.c", "rsx_wtrack.c", "rsx_split.c", "rsx_hash_epoch.c",
                  "hz_occl.c", "rsx_shadow_list.c", "rsx_job204_handoff.c"]
SANITIZER_FLAGS = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--out", default=None)
    arguments = parser.parse_args()
    engine = Path(__file__).resolve().parents[3]
    flags = ["-std=gnu17", "-O1", "-g", "-fno-strict-aliasing", "-ffp-contract=off", "-msse4.1", "-D_GNU_SOURCE", "-w",
             "-DPS3RECOMP_RSX_VULKAN", "-DSPU_USE_DISPATCH_MT", "-DRSX_EDGE_IDX_TEST_ACCESS"] + (SANITIZER_FLAGS if arguments.sanitize else [])
    include_flags = [flag for sub in INCLUDES for flag in ("-I", str(engine / sub))]
    sources = [engine / "libs/video/tests/test_edge_idx_engine.c", engine / "libs/video/tests/delta_test_stubs.c",
               engine / "runtime/spu/spu_edge_gpu.c"] + [engine / "libs/video" / name for name in ENGINE_SOURCES]
    with tempfile.TemporaryDirectory() as scratch:
        scratch_path = Path(arguments.out or scratch)
        scratch_path.mkdir(parents=True, exist_ok=True)
        extra = scratch_path / "extra.c"
        extra.write_text("volatile unsigned g_gcm_xlate_gen = 1;\n")
        executable = scratch_path / "test_edge_idx_engine"
        subprocess.run(["gcc"] + flags + include_flags + [str(path) for path in sources] + [str(extra), "-o", str(executable), "-lm",
                                                                                           "-lpthread", "-ldl"], check=True)
        result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=600)
    lines = (result.stdout + result.stderr).splitlines()
    failed = [line for line in lines if line.startswith("[FAIL]")]
    print("test_edge_idx_engine: exit %d, %d passed, %d failed" % (result.returncode, sum(l.startswith("[PASS]") for l in lines), len(failed)))
    for line in failed:
        print("  " + line)
    sys.exit(1 if result.returncode or failed else 0)


if __name__ == "__main__":
    main()
