#!/usr/bin/env python3
"""Run the production vk_eng_cwin, vk_cg_serve_window and vk_cg_abort (PS3_VK_CONST_GPU) against the copy path, with no Vulkan device:
the draws' windows in the window buffer or the uniform arena, the tail, an abandoned recording, and the active-flag gates."""
import argparse
import pathlib
import subprocess
import sys

TESTS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(TESTS))
from test_vk_sparse_constants import function_source  # noqa: E402

SERVE_BEGIN = "/* CG-SERVE-BEGIN"
SERVE_END = "/* CG-SERVE-END */"
WINDOW_FUNCTIONS = ("vk_eng_vs_constants_gen", "vk_eng_bind_vs_constants", "vk_bind_vs_range_body",
                    "vk_eng_bind_vs_constants_range", "vk_eng_bind_vs_constants_sparse",
                    "vk_eng_bind_ps_constants", "vk_eng_cwin")
MODES = ("1", "2")
SEEDS = ("1", "2", "3")


def extract_window_fixture(source):
    start = source.index("static int s_creuse_on = -1;")
    end = source.index("static void vk_eng_vs_constants_gen", start)
    fixture = source[start:end]
    for name in WINDOW_FUNCTIONS:
        function = "\n" + function_source(source, name) + "\n"
        fixture += "\n#ifdef __SWITCH__\n" + function + "#endif\n" if name.endswith("_sparse") else function
    return fixture


def extract_serve_fixture(source):
    start = source.index(SERVE_BEGIN)
    end = source.index(SERVE_END, start) + len(SERVE_END)
    return source[start:end] + "\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    video = TESTS.parent
    args.output_dir.mkdir(parents=True, exist_ok=True)
    (args.output_dir / "vk_sparse_fixture.inc").write_text(extract_window_fixture((video / "rsx_vulkan_backend.c").read_text()))
    (args.output_dir / "vk_cg_serve_fixture.inc").write_text(extract_serve_fixture((video / "vk_const_gpu.inc").read_text()))
    for platform in ("switch", "desktop"):
        binary = args.output_dir / ("test_vk_const_gpu_window_" + platform)
        command = ["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                   "-I", str(video), "-I", str(video.parent.parent / "include"), "-I", str(args.output_dir)]
        if platform == "switch":
            command += ["-D__SWITCH__"]
        if args.sanitize:
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        command += [str(TESTS / "test_vk_const_gpu_window.c"), "-o", str(binary)]
        subprocess.run(command, check=True)
        for mode in MODES:
            for seed in SEEDS:
                print("window test: " + platform + ", PS3_VK_CONST_GPU=" + mode + ", seed " + seed, flush=True)
                subprocess.run([str(binary), mode, seed], check=True)


if __name__ == "__main__":
    main()
