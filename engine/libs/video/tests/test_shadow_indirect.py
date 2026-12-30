"""Exercise the structured shadow paths in a complete video tree."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    tests = Path(__file__).resolve().parent
    cc = [os.getenv("CC", "cc"), "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
          "-Wno-unused-function", "-Wno-unused-variable"]
    if args.sanitize:
        cc += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
    for folder in ("engine/libs/video", "engine/libs/video/tests", "engine/include"):
        cc.append("-I" + str(tests.parents[3] / folder))
    with tempfile.TemporaryDirectory() as work:
        def run(*cmd):
            subprocess.run(cmd, check=True, cwd=work)

        run(*cc, tests / "test_shadow_indirect.c", "-o", "records")
        run("./records")
        compiler = os.getenv("GLSLANG_VALIDATOR") or shutil.which("glslangValidator") or "glslang"
        for stage in ("vert", "frag"):
            run(compiler, "-V", "--target-env", "vulkan1.0", tests / ("shadow_indirect." + stage), "-o", stage)
        run(*cc, tests / "test_shadow_indirect_vk.c", tests / "test_shadow_shared_variant.c", "-lvulkan", "-o", "replay")
        run("./replay", "vert", "frag", "instanced.spv")
        run("spirv-val", "--target-env", "vulkan1.0", "instanced.spv")


if __name__ == "__main__":
    main()
