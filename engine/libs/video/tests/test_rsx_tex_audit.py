#!/usr/bin/env python3
"""Builds and runs the texture audit period test, then checks that each planted bug fails it.

usage: test_rsx_tex_audit.py BUILD_DIR
"""
import subprocess
import sys
from pathlib import Path

VIDEO = Path(__file__).resolve().parents[1]
HEADER = "rsx_tex_audit.h"
TEST = "test_rsx_tex_audit.c"

PLANTED = {
    "16 KB counts as large": ("span > RSX_TEX_AUDIT_SMALL_SPAN", "span >= RSX_TEX_AUDIT_SMALL_SPAN"),
    "large period used when unset": ("periods->large_frames && span", "span"),
    "main memory takes the large period": ("if (is_main) return", "if (is_main && periods->main_frames) return"),
    "no spreading": ("return now - (now - slot) % period;", "(void)slot; (void)period; return now;"),
    "phase follows the creation frame": ("return now - (now - slot) % period;", "return now - slot % period;"),
    "junk accepted": ("&& end && !*end", "&& end"),
}


def passes(build_dir, name, header_text):
    tests = build_dir / name / "tests"
    tests.mkdir(parents=True, exist_ok=True)
    (build_dir / name / HEADER).write_text(header_text)
    (tests / TEST).write_text((VIDEO / "tests" / TEST).read_text())
    binary = build_dir / name / "run"
    subprocess.run(["gcc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", str(tests / TEST), "-o", str(binary)], check=True)
    return subprocess.run([str(binary)], capture_output=True, timeout=60).returncode == 0


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    build_dir = Path(sys.argv[1]).resolve()
    source = (VIDEO / HEADER).read_text()
    failed = not passes(build_dir, "good", source)
    print(f"unchanged: {'FAIL' if failed else 'pass'}")
    for number, (bug, (old, new)) in enumerate(PLANTED.items()):
        if source.count(old) != 1:
            raise SystemExit(f"planted bug '{bug}': text found {source.count(old)} times")
        caught = not passes(build_dir, f"bug{number}", source.replace(old, new))
        print(f"planted '{bug}': {'caught' if caught else 'MISSED'}")
        failed += not caught
    print("ALL PASS" if not failed else f"{failed} FAILED")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
