"""Host benchmark of the texture bind stage per draw, PS3RECOMP_ENG_TEX_INCR=0 against =1, on two streams shaped like the Eglantine run's
counts (~3.4 units a bind; see DELTA_TEXINCR_BENCH in test_rsx_draw_delta.c): "unit" (one unit changes a draw, the others keep what they had)
and "shared" (every unit is pointed at one of --keys textures at every draw: a unit hardly ever repeats itself, the frame's binds repeat each
other, about 80 percent at 600 keys). The engine is built into bench_tex_incr_engine.c, which times only the bind stage with two TSC reads.
-O2, one core, the modes interleaved, the median of the rounds. The share of units the memo served is read from the mode 1 run's [texincr] line.
Usage: bench_tex_incr.py [--rounds N] [--frames N] [--keys N] [--stream unit|shared|both] [--core N] [--out DIR]."""
import argparse
import importlib.util
import os
import pathlib
import re
import statistics
import subprocess
import sys
import tempfile

TESTS = pathlib.Path(__file__).resolve().parent
specification = importlib.util.spec_from_file_location("tex_incr_model", TESTS / "test_tex_incr_model.py")
model = importlib.util.module_from_spec(specification)
sys.modules["tex_incr_model"] = model
specification.loader.exec_module(model)

WRAPPER = "libs/video/tests/bench_tex_incr_engine.c"
BENCH_PATTERN = re.compile(r"bench texincr: mode=(\d) draws=(\d+) wall_ns_per_draw=([\d.]+) bind_ns_per_draw=([\d.]+)")
REPORT_PATTERN = re.compile(r"\[texincr\] frame=\d+ draws=\d+ units=(\d+) reused=(\d+)")
DEFAULT_KEYS = 600
OPTIMIZATION_FLAGS = ["-O2"]


def build_benchmark(out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    sources = [WRAPPER if source == model.ENGINE_SOURCE else source for source in model.source_list(model.ENGINE)]
    objects = []
    for source in sources:
        output = out_dir / model.object_name(source)
        compiled = subprocess.run(["gcc", "-w", "-std=gnu17", "-fno-strict-aliasing", "-ffp-contract=off", "-msse4.1", "-DPS3RECOMP_RSX_VULKAN"]
                                  + OPTIMIZATION_FLAGS + [f"-I{model.ENGINE / directory}" for directory in model.INCLUDE_DIRECTORIES]
                                  + ["-c", str(model.ENGINE / source), "-o", str(output)], capture_output=True, text=True)
        if compiled.returncode:
            raise RuntimeError(f"compile of {source} failed:\n{compiled.stderr[-2000:]}")
        objects.append(str(output))
    binary = out_dir / "bench_bin"
    linked = subprocess.run(["gcc", "-o", str(binary)] + objects + ["-lpthread", "-lm"], capture_output=True, text=True)
    if linked.returncode:
        raise RuntimeError("link failed:\n" + linked.stderr[-2000:])
    return binary


def run_once(binary, mode, frames, core, scratch, keys):
    environment = dict(os.environ, DELTA_TEXINCR_BENCH=str(frames), PS3RECOMP_ENG_DELTA="0", PS3RECOMP_ENG_TEX_INCR=str(mode))
    if keys:
        environment["DELTA_TEXINCR_BENCH_KEYS"] = str(keys)
    ran = subprocess.run(model.MEMORY_CAPPED + ["taskset", "-c", str(core), str(binary), str(scratch / "unused.txt"), "1"], env=environment,
                         capture_output=True, text=True, timeout=model.RUN_TIMEOUT_SECONDS)
    found = BENCH_PATTERN.search(ran.stdout)
    if ran.returncode or not found:
        raise RuntimeError(f"mode {mode}: exit {ran.returncode}: {ran.stderr[-400:]}")
    report = REPORT_PATTERN.findall(ran.stderr)
    share = int(report[-1][1]) / int(report[-1][0]) if report and int(report[-1][0]) else None
    return float(found.group(3)), float(found.group(4)), share


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=9)
    parser.add_argument("--frames", type=int, default=60)
    parser.add_argument("--keys", type=int, default=DEFAULT_KEYS)
    parser.add_argument("--stream", choices=("unit", "shared", "both"), default="both")
    parser.add_argument("--core", type=int, default=3)
    parser.add_argument("--out", type=pathlib.Path)
    arguments = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="texincr-bench-") as temp:
        scratch = arguments.out or pathlib.Path(temp)
        binary = build_benchmark(scratch / "build")
        for stream, keys in (("unit", 0), ("shared", arguments.keys)):
            if arguments.stream not in (stream, "both"):
                continue
            samples = {0: [], 1: []}
            for round_number in range(arguments.rounds):
                for mode in ((0, 1) if round_number % 2 == 0 else (1, 0)):
                    samples[mode].append(run_once(binary, mode, arguments.frames, arguments.core, scratch, keys))
            shares = [sample[2] for sample in samples[1] if sample[2] is not None]
            share = statistics.median(shares) if shares else float("nan")
            print(f"stream {stream}" + (f" ({keys} textures)" if keys else "") + f": the memo served {share * 100:.1f} percent of the units")
            for mode in (0, 1):
                wall = statistics.median(sample[0] for sample in samples[mode])
                bind = statistics.median(sample[1] for sample in samples[mode])
                print(f"  mode {mode}: bind {bind:8.1f} ns/draw  whole draw {wall:8.1f} ns/draw  ({arguments.rounds} rounds, {arguments.frames} frames of 900 draws)")
            saved = statistics.median(sample[1] for sample in samples[0]) - statistics.median(sample[1] for sample in samples[1])
            base = statistics.median(sample[1] for sample in samples[0])
            print(f"  bind stage saved per draw: {saved:.1f} ns ({saved / base * 100:.0f} percent of mode 0's bind stage)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
