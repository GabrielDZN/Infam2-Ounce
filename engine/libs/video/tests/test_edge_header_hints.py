"""Run the native draw-engine regression with a prefetch observer on an isolated copy."""
from pathlib import Path
import argparse
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_edge_native_engine as native


def inject_once(source, marker, insert):
    if source.count(marker) != 1:
        raise ValueError(f"expected exactly one {marker}")
    return source.replace(marker, insert + "\n" + marker)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    video = HERE.parent
    engine = video.parents[1]
    flags = ["-std=gnu17", "-O0", "-fno-strict-aliasing", "-ffp-contract=off", "-msse4.1", "-D_GNU_SOURCE",
             "-DPS3RECOMP_RSX_VULKAN", "-DSPU_USE_DISPATCH_MT", "-DSPU_EMESH_EXTERNAL_STORE", "-w"]
    if args.sanitize:
        flags.extend([*native.SANITIZER_FLAGS, "-fno-sanitize-recover=all"])
    with tempfile.TemporaryDirectory() as work:
        out = Path(work)
        engine_src = out / native.ENGINE
        engine_src.write_text((video / native.ENGINE).read_text())
        edge = (video / native.NATIVE).read_text()
        probe = ('extern void test_header_hint(const void*, int);' + "\n"
                 '#define __builtin_prefetch(ptr, write, ...) test_header_hint((ptr), (write))')
        (out / native.NATIVE).write_text(probe + "\n" + edge + "\n#undef __builtin_prefetch\n")
        harness = (HERE / "test_edge_native_engine.c").read_text()
        harness = inject_once(harness, "int main(void)", '#include "edge_hint_cases.inc"')
        harness = inject_once(harness, "    test_a_native_draw_is_taken(0);", "    hint_cases();")
        test_src = out / "probe.c"
        test_src.write_text(harness)
        extra = out / "extra.c"
        extra.write_text("volatile unsigned g_gcm_xlate_gen = 1;\n")
        objects = []
        for source in [engine_src, test_src, HERE / "delta_test_stubs.c", engine / "runtime/spu/spu_edge_gpu.c",
                       extra, *(video / name for name in native.OTHER_SOURCES)]:
            obj = out / (source.stem + ".o")
            native.compile_object(engine, flags, source, obj)
            objects.append(str(obj))
        binary = out / "check"
        subprocess.run(["gcc", *flags, *objects, "-o", binary, "-lm", "-lpthread", "-ldl"], check=True)
        result, passed, errors = native.run(binary)
        print(f"Header hints and full draw regression: {passed} passed, {len(errors)} failed")
        for error in errors:
            print(error)
        if result.returncode or errors:
            if not errors:
                print(result.stderr[-2000:])
            sys.exit(1)


if __name__ == "__main__":
    main()
