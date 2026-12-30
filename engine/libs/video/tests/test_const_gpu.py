#!/usr/bin/env python3
"""PS3_VK_CONST_GPU on the host: the record format and the replay (test_const_gpu.c), the host layer (test_const_gpu_host.c) and,
when the machine has a Vulkan device, the real SPIR-V of const_replay.comp against the same scenarios (test_const_gpu_vk.c).

    test_const_gpu.py --output-dir <dir> [--sanitize]

The window-level test (vk_eng_cwin against the copy path) is test_vk_const_gpu_window.py. Run everything under a memory cap, e.g.
systemd-run --user --scope -p MemoryMax=4G."""
import argparse
import pathlib
import subprocess
import sys

NO_VULKAN_DEVICE = 77
HOST_TESTS = ("test_const_gpu", "test_const_gpu_host")
VULKAN_TEST = "test_const_gpu_vk"


def compile_test(video, tests, output_dir, name, sanitize, extra_flags=()):
    binary = output_dir / name
    command = ["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
               "-I", str(video), "-I", str(video.parent.parent / "include")]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    command += [str(tests / (name + ".c")), "-o", str(binary)] + list(extra_flags)
    subprocess.run(command, check=True)
    return binary


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    tests = pathlib.Path(__file__).resolve().parent
    video = tests.parent
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for name in HOST_TESTS:
        print("== " + name, flush=True)
        subprocess.run([str(compile_test(video, tests, args.output_dir, name, args.sanitize))], check=True)
    print("== " + VULKAN_TEST, flush=True)
    try:
        binary = compile_test(video, tests, args.output_dir, VULKAN_TEST, False, ["-lvulkan"])   # the drivers leak; the test is not the subject
    except subprocess.CalledProcessError:
        print("SKIPPED " + VULKAN_TEST + ": it did not compile here (no Vulkan headers or loader); the shader was NOT run")
        return
    result = subprocess.run([str(binary)])
    if result.returncode == NO_VULKAN_DEVICE:
        print("SKIPPED " + VULKAN_TEST + ": no Vulkan device; the shader was NOT run")
    elif result.returncode:
        sys.exit(result.returncode)


if __name__ == "__main__":
    main()
