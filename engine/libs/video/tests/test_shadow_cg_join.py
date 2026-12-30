#!/usr/bin/env python3
"""Run the production shadow-instancing group (vk_shadow_draw, vk_shadow_join) in PS3_VK_CONST_GPU mode against a fake command
recorder, with no Vulkan device: the viewport rows of a ranged window come from the engine's tail, never from past the 512-row file.

--mutate-reads-past-file: the same test against a copy of vk_shadow_instances.inc whose row fetch reads the file for every row
(the defect the test guards against); the run must fail."""
import argparse
import pathlib
import subprocess
import sys

TESTS = pathlib.Path(__file__).resolve().parent
ROW_FETCH_FIXED = "    if (!s_e2.vs_ranged) return s_batch.shadow+byte;\n"
ROW_FETCH_MUTATED = "    (void)unwritten_row;\n    return (s_e2.vs_ranged ? s_e2.vs_rows : s_batch.shadow)+byte;\n"
ROW_FETCH_RANGE_START = ROW_FETCH_FIXED
ROW_FETCH_RANGE_END = "static void vk_shadow_engine_rows_copy"


def mutated_instances_source(video):
    source = (video / "vk_shadow_instances.inc").read_text()
    start = source.index(ROW_FETCH_RANGE_START)
    end = source.index(ROW_FETCH_RANGE_END)
    return source[:start] + ROW_FETCH_MUTATED + "}\n" + source[end:]


def build_and_run(video, output_dir, sanitize, instances_path):
    binary = output_dir / "test_shadow_cg_join"
    command = ["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(video)]
    if instances_path is not None:
        command += ["-DSHADOW_INSTANCES_INC=\"" + str(instances_path) + "\""]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    command += [str(TESTS / "test_shadow_cg_join.c"), "-o", str(binary)]
    subprocess.run(command, check=True)
    return subprocess.run([str(binary)]).returncode


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--mutate-reads-past-file", action="store_true")
    args = parser.parse_args()
    video = TESTS.parent
    args.output_dir.mkdir(parents=True, exist_ok=True)
    if not args.mutate_reads_past_file:
        sys.exit(build_and_run(video, args.output_dir, args.sanitize, None))
    mutated = args.output_dir / "vk_shadow_instances_mutated.inc"
    mutated.write_text(mutated_instances_source(video))
    code = build_and_run(video, args.output_dir, args.sanitize, mutated)
    if code == 0:
        print("MUTATION SURVIVED: the test did not notice a row fetch that reads past the file", file=sys.stderr)
        sys.exit(1)
    print("mutation killed (exit code " + str(code) + ")")


if __name__ == "__main__":
    main()
