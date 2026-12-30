#!/usr/bin/env python3
"""Compare the renderer's resident Edge index lists with the direct decoder's references and map."""
from pathlib import Path
import subprocess
import tempfile


def main():
    video = Path(__file__).resolve().parents[1]
    engine = video.parents[1]
    with tempfile.TemporaryDirectory() as work:
        result = Path(work) / "edge_idx_list"
        subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-strict-aliasing",
                        "-ffunction-sections", "-Wl,--gc-sections", "-Wall", "-Wextra",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-I" + str(video), "-I" + str(engine / "include"),
                        "-I" + str(engine / "runtime/platform"),
                        str(video / "tests/test_edge_idx_list.c"),
                        str(video / "rsx_vertex_compact.c"), "-o", str(result)], check=True)
        subprocess.run([result], check=True)


if __name__ == "__main__":
    main()
