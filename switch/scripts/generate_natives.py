"""Recreate private native includes from the local SPU lift, including on post-only rebuilds."""

import errno
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def commands(root, spu):
    """Output path, expected SHA-256 and generator arguments with an output placeholder."""
    natives = root / "switch/natives"

    def source(module):
        return spu / module / "spu_recomp.c"

    yield (root / "natives/spu/job204_skip_iter.inc",
           "378808a2432de1b27f037e74d53aa39e1a2d40d5ca512650c7e4a18d83b75c25",
           [root / "switch/scripts/generate_job204_skip.py", source("jobmod_3af9ed8fe0d4_e14ff0"),
            root / "natives/spu/job204_skip_iter.in", None])
    yield (root / "natives/spu/edge223_bones.h",
           "df62efa1cc3b7cb87a6c034178fef5d2bc92e765025ea9dbde80fe26ceef71e6",
           [root / "natives/spu/edge223_rest/gen/gen_bones254.py",
            source("jobmod_d0d15ec83992_ea2a0"), None])
    yield (natives / "job220_k_7470_f1.inc",
           "1393b35b56d044241ce94b3384a86f527216c6b3527bc46e622a6b7bc73c3fbe",
           [natives / "enemy/gen220k.py", source("jobmod_cbb4b5c85d75_e59f8"),
            "220", None, "--entry", "7470", "--loop-locals"])
    yield (natives / "audio/gen/aud_gain2_block.inc",
           "53b2d13e2fba9692e0346f3c2fcb94da35b5d8051a19314d3ee3eb1774219695",
           [natives / "audio/blockmix.py", "gen", source("relocmod_00905b00"),
            "relocmod_00905b00_spu_func_00000030", "loc_00000D68", "spu_spec_done_7",
            None, "aud_gain2", "74"])
    for entry, digest in (
        ("46D0", "d461acc9cd1c8e468fd3ef909d1afe2943b6b435d27d3478f98037017f774d87"),
        ("5E58", "5b0075816f679ce777ab77af3dbe74cc456aae5b22834a1cceee6bf25d590dc3"),
        ("6740", "53bc191fd2a56a4cc27652324846c3331fa718f870efcc0ac7b5bc2465fcad0c"),
    ):
        yield (natives / f"job217_f_{entry}.inc", digest,
               [natives / "job217_gen_fast.py", source("jobmod_a8878f357356_e58a0"), entry, None])


def generate(output, expected, args):
    # Keep the basename used in generated comments. A hard link publishes a complete
    # file without replacing a user's edits or another build's output.
    if output.resolve() != output:
        raise SystemExit(f"Unexpected symlink in generated path {output}")
    for arg in args:
        if isinstance(arg, Path) and not arg.is_file():
            raise SystemExit(f"Missing input {arg}. Run a fresh Switch lift.")
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".switch-native-") as work:
        candidate = Path(work) / output.name
        command = [candidate if arg is None else arg for arg in args]
        if subprocess.run([sys.executable, "-IB", *command]).returncode:
            raise SystemExit(f"Failed to generate {output.name}. Check the lift and generator version.")
        data = candidate.read_bytes()
        if hashlib.sha256(data).hexdigest() != expected:
            raise SystemExit(f"Unexpected output for {output.name}. Check the lift and generator version.")
        try:
            try:
                os.link(candidate, output)
            except OSError as error:
                if error.errno not in (errno.EOPNOTSUPP, errno.EPERM, errno.ENOSYS):
                    raise
                # No hard links (a Windows folder shared with Docker): "x" refuses an existing file just the same.
                with open(output, "xb") as target:
                    target.write(data)
        except FileExistsError:
            if output.is_symlink() or not output.is_file() or output.read_bytes() != data:
                raise SystemExit(f"Refusing to overwrite {output}. Move it aside and rerun the lift.")
        except OSError as error:
            if error.errno in (errno.EOPNOTSUPP, errno.EPERM, errno.ENOSYS):
                raise SystemExit(f"Cannot install {output.name}. Check permissions and filesystem support for hard links.")
            raise SystemExit(f"Cannot install {output.name}: {error.strerror}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: generate_natives.py <lifted spu directory>")
    for step in commands(Path(__file__).resolve().parents[2], Path(sys.argv[1]).resolve()):
        generate(*step)
