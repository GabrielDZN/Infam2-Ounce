"""Model test of PS3RECOMP_ENG_TEX_INCR (rsx_tex_incr.h): random draw streams (test_rsx_draw_delta.c, DELTA_TEXINCR_STREAM) through the
real engine against a recording backend, once per mode. The backend call logs of =0 (every unit resolved in full), =1 (a unit whose registers
were resolved in full earlier in the frame, by it or by another unit, in an unchanged environment is given that result) and =2 (both, the
full one used) must be byte-identical, and =2 must report no mismatched unit, and the memo's hit, miss, insert, collision and evict counts of
=1 and =2 must be the same. The logs carry the texture cache's entries, bytes and a digest of every entry's recency and accounting at each frame's end
(the engine is built with -DPS3RECOMP_TEXINCR_MODEL for that), and each run prints the same at its end: those must agree between the modes too.
Usage: test_tex_incr_model.py [--seeds N] [--frames N] [--out DIR]  (exit 0 when every check passed)."""
import argparse
import concurrent.futures
import os
import pathlib
import re
import subprocess
import sys
import tempfile

VIDEO = pathlib.Path(__file__).resolve().parent.parent
ENGINE = VIDEO.parent.parent
MEMORY_CAPPED = ["systemd-run", "--user", "--scope", "-q", "-p", "MemoryMax=4G"]
RUN_TIMEOUT_SECONDS = 300
INCLUDE_DIRECTORIES = ["include", "libs/system", "libs/filesystem", "libs/input", "libs/audio", "libs/video", "libs/network", "libs/spurs",
                       "libs/sync", "libs/codec", "libs/font", "libs/misc", "runtime/spu", "libs/video/tests"]
SOURCES = ["libs/video/tests/test_rsx_draw_delta.c", "libs/video/tests/delta_test_stubs.c", "libs/video/rsx_draw_engine.c",
           "libs/video/rsx_dispatch.c", "libs/video/rsx_vertex_compact.c", "libs/video/rsx_vertex_fetch.c", "libs/video/rsx_texture_layout.c",
           "libs/video/rsx_fp_decompiler.c", "libs/video/rsx_vp_decompiler.c", "libs/video/rsx_button_icons.c", "libs/video/rsx_wtrack.c",
           "libs/video/rsx_split.c"]
OPTIONAL_SOURCES = ["libs/video/rsx_replay.c", "libs/video/rsx_hash_epoch.c", "libs/video/hz_occl.c", "runtime/spu/spu_edge_gpu.c",
                    "libs/video/rsx_shadow_list.c", "libs/video/rsx_job204_handoff.c"]
ENGINE_SOURCE = "libs/video/rsx_draw_engine.c"
COMPILE_FLAGS = ["-O1", "-w", "-std=gnu17", "-fno-strict-aliasing", "-ffp-contract=off", "-msse4.1", "-DPS3RECOMP_RSX_VULKAN",
                 "-DPS3RECOMP_TEXINCR_MODEL"]
LIGHT_ENVIRONMENT = {"PS3RECOMP_ENG_GPU_LIGHT": "700000:740000", "PS3RECOMP_ENG_GPU_SSAO": "180000", "DELTA_TEXINCR_FX": "1"}
FIELD_NAMES = ["offset", "location", "format", "size", "height", "pitch", "wrap", "filter", "control0", "remap", "border", "mipmaps",
               "dimension", "depth", "cubemap", "enabled", "width"]
NARROW_FIELD_NAMES = ["offset", "wrap", "mipmaps", "enabled"]
MINIMUM_FIELD_CHANGES = 20
REPORT_PATTERN = re.compile(r"\[texincr\] frame=(\d+) draws=(\d+) units=(\d+) reused=(\d+) redone=(\d+) hit=(\d+) miss=(\d+) insert=(\d+) "
                            r"collision=(\d+) evict=(\d+) mismatched_units=(\S+) first_mismatch=(\S+)")
COUNT_FIELDS = 10
MISMATCHED, FIRST_MISMATCH = 10, 11
UNITS, REUSED, REDONE, HIT, MISS, INSERT, COLLISION, EVICT = 2, 3, 4, 5, 6, 7, 8, 9
EVENTS_PATTERN = re.compile(r"^texincr events: (.*)$", re.M)
CACHE_PATTERN = re.compile(r"^texincr cache: (.*)$", re.M)
PACK_DIRECTORY = "@a directory of this run, for the texture-pack reloads"

# name, environment, frames: each runs for every seed with the three modes
CONFIGURATIONS = [
    ("plain", {"PS3RECOMP_ENG_DELTA": "0"}, 300),
    ("delta", {"PS3RECOMP_ENG_DELTA": "1"}, 300),
    ("unread", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1"}, 300),
    ("unread_delta", {"PS3RECOMP_ENG_DELTA": "1", "PS3RECOMP_ENG_BIND_UNREAD": "1"}, 300),
    ("evict", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64", "DELTA_TEXINCR_RECYCLE": "1"}, 500),
    ("evict_delta", {"PS3RECOMP_ENG_DELTA": "1", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64", "DELTA_TEXINCR_RECYCLE": "1"}, 500),
    ("effects", dict(LIGHT_ENVIRONMENT, PS3RECOMP_ENG_DELTA="0", PS3RECOMP_ENG_BIND_UNREAD="1", DELTA_TEXINCR_RECYCLE="1"), 300),
    ("hostile_handles", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64", "DELTA_TEXINCR_RECYCLE": "2"}, 400),
    ("upload_failure", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_UPLOAD_FAIL": "1"}, 300),
    ("upload_failure_delta", {"PS3RECOMP_ENG_DELTA": "1", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_UPLOAD_FAIL": "1"}, 300),
    ("effects_decline", dict(LIGHT_ENVIRONMENT, PS3RECOMP_ENG_DELTA="0", PS3RECOMP_ENG_BIND_UNREAD="1", DELTA_TEXINCR_FX_FAIL="1"), 300),
    ("effects_delta", dict(LIGHT_ENVIRONMENT, PS3RECOMP_ENG_DELTA="1", PS3RECOMP_ENG_BIND_UNREAD="1"), 300),
    ("surface_filter_off", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_SURF_FILTER": "0"}, 200),
    ("cube_guest_off", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_CUBE_GUEST": "0"}, 200),
    ("memo_off", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEX_MEMO": "0"}, 200),
    # texture-pack reloads in presents that return before the frame ends: the textures are marked changed, the frame stays
    ("mods_reload", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_MODS_DIR": PACK_DIRECTORY}, 300),
    ("mods_reload_delta", {"PS3RECOMP_ENG_DELTA": "1", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_MODS_DIR": PACK_DIRECTORY}, 300),
    # a draw whose first unit's miss evicts the texture a later unit has a record for; the backend never hands out a handle twice, hands out
    # the released one at once, or hands out four handles in turn (then the evicted texture's handle comes back for the new one)
    ("same_draw_eviction", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64",
                            "DELTA_TEXINCR_SAME_DRAW": "1"}, 100),
    ("same_draw_eviction_recycled", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64",
                                     "DELTA_TEXINCR_SAME_DRAW": "1", "DELTA_TEXINCR_RECYCLE": "1"}, 100),
    ("same_draw_eviction_hostile", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64",
                                    "DELTA_TEXINCR_SAME_DRAW": "1", "DELTA_TEXINCR_RECYCLE": "2"}, 100),
    # the six units meet on a handful of textures, and a unit is often given another's registers: the memo serves across units
    ("shared", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_POOL": "8", "DELTA_TEXINCR_NARROW": "1"}, 300),
    ("shared_delta", {"PS3RECOMP_ENG_DELTA": "1", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_POOL": "8", "DELTA_TEXINCR_NARROW": "1"}, 300),
    ("shared_effects", dict(LIGHT_ENVIRONMENT, PS3RECOMP_ENG_DELTA="0", PS3RECOMP_ENG_BIND_UNREAD="1", DELTA_TEXINCR_POOL="8",
                            DELTA_TEXINCR_NARROW="1", DELTA_TEXINCR_RECYCLE="1"), 300),
    ("shared_mods_reload", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_POOL": "8", "DELTA_TEXINCR_NARROW": "1",
                            "DELTA_TEXINCR_MODS_DIR": PACK_DIRECTORY}, 300),
    ("shared_hostile", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64", "DELTA_TEXINCR_POOL": "30",
                        "DELTA_TEXINCR_NARROW": "1", "DELTA_TEXINCR_RECYCLE": "2"}, 400),
    # the smallest table: keys that meet in a probe window, and a window that is full
    ("table_pressure", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_POOL": "12", "DELTA_TEXINCR_NARROW": "1",
                       "PS3RECOMP_ENG_TEX_INCR_TABLE": "8"}, 300),
    # the memo's epoch wraps early in the run (two short of it, with the texture cache small), and in every frame (the table is cleared and the epoch counts
    # from 1 again each time: what a missed clear would serve is an entry of an earlier frame)
    ("epoch_wrap", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "PS3RECOMP_ENG_TEXCACHE": "64", "DELTA_TEXINCR_RECYCLE": "1",
                    "DELTA_TEXINCR_POOL": "12", "DELTA_TEXINCR_NARROW": "1", "DELTA_TEXINCR_WRAP_AT": "3"}, 300),
    ("epoch_wrap_often", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1", "DELTA_TEXINCR_POOL": "8", "DELTA_TEXINCR_NARROW": "1",
                          "DELTA_TEXINCR_WRAP_AT": "3", "DELTA_TEXINCR_WRAP_EVERY": "1"}, 300),
]
# what a configuration's mode 1 report must show beyond the shared checks: the minimum of a count, or the least share of units reused
EXPECTATIONS = {
    "shared": {"reuse_share": 0.50},
    "shared_delta": {"reuse_share": 0.45},
    "shared_effects": {"reuse_share": 0.35},
    "shared_mods_reload": {"reuse_share": 0.50},
    "shared_hostile": {"reuse_share": 0.40},
    "table_pressure": {"reuse_share": 0.40, "collision": 1, "evict": 1},
    "epoch_wrap": {"reuse_share": 0.40},
    "epoch_wrap_often": {"reuse_share": 0.40},
}
MODS_DUMP_CONFIGURATION = ("mods_dump", {"PS3RECOMP_ENG_DELTA": "0", "PS3RECOMP_ENG_BIND_UNREAD": "1"}, 100)


def compile_source(engine_dir, source, output, flags):
    includes = [f"-I{engine_dir / directory}" for directory in INCLUDE_DIRECTORIES]
    return subprocess.run(["gcc"] + COMPILE_FLAGS + flags + includes + ["-c", str(engine_dir / source), "-o", str(output)],
                          capture_output=True, text=True)


def source_list(engine_dir):
    return SOURCES + [source for source in OPTIONAL_SOURCES if (engine_dir / source).exists()]


def object_name(source):
    return pathlib.Path(source).stem + ".o"


def build(engine_dir, out_dir, flags=(), reuse=None, only_compile=None):
    """Objects of every source (a source in `reuse`, a directory of objects, is taken from there unless it is `only_compile`), linked into
    out_dir/test_bin. Returns the binary's path, raising on a compile or link error."""
    out_dir.mkdir(parents=True, exist_ok=True)
    sources = source_list(engine_dir)
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        jobs = {}
        for source in sources:
            output = out_dir / object_name(source)
            if reuse is not None and source != only_compile:
                output.unlink(missing_ok=True)
                output.symlink_to((reuse / object_name(source)).resolve())
                continue
            jobs[pool.submit(compile_source, engine_dir, source, output, list(flags))] = source
        for job, source in jobs.items():
            result = job.result()
            if result.returncode:
                raise RuntimeError(f"compile of {source} failed:\n{result.stderr[-2000:]}")
    binary = out_dir / "test_bin"
    link = subprocess.run(["gcc", "-o", str(binary)] + [str(out_dir / object_name(source)) for source in sources] + ["-lpthread", "-lm"],
                          capture_output=True, text=True)
    if link.returncode:
        raise RuntimeError("link failed:\n" + link.stderr[-2000:])
    return binary


def run_mode(binary, directory, mode, frames, seed, environment):
    log = directory / f"log_{mode}.txt"
    own = {name: str(directory / f"packs_{mode}") if value == PACK_DIRECTORY else value for name, value in environment.items()}
    merged = dict(os.environ, DELTA_TEXINCR_STREAM=str(frames), PS3RECOMP_ENG_TEX_INCR=str(mode), **own)
    ran = subprocess.run(MEMORY_CAPPED + [str(binary), str(log), str(seed)], env=merged, capture_output=True, text=True, timeout=RUN_TIMEOUT_SECONDS)
    reports = REPORT_PATTERN.findall(ran.stderr)
    return ran, log, reports[-1] if reports else None


def events_of(stdout):
    found = EVENTS_PATTERN.search(stdout)
    return dict(item.split("=", 1) for item in found.group(1).split() if "=" in item) if found else {}


def check_configuration(binary, scratch, name, environment, frames, seed, expect_reuse=True):
    """The failures of one configuration and seed (an empty list when it passed), the three modes' reports, and the stdout of mode 0."""
    directory = scratch / f"{name}-{seed}"
    directory.mkdir(parents=True, exist_ok=True)
    failures, reports = [], {}
    runs = {mode: run_mode(binary, directory, mode, frames, seed, environment) for mode in (0, 1, 2)}
    for mode, (ran, log, report) in runs.items():
        if ran.returncode:
            failures.append(f"{name} seed {seed} mode {mode}: exit {ran.returncode}: {ran.stderr[-300:]}")
        reports[mode] = report
    if failures:
        return failures, reports, ""
    baseline = runs[0][1].read_bytes()
    for mode in (1, 2):
        if runs[mode][1].read_bytes() != baseline:
            failures.append(f"{name} seed {seed}: the backend log of mode {mode} differs from mode 0")
    final_cache = {mode: CACHE_PATTERN.findall(runs[mode][0].stdout) for mode in (0, 1, 2)}
    if len(final_cache[0]) != 1:
        failures.append(f"{name} seed {seed}: mode 0 printed {len(final_cache[0])} texture cache lines (the engine needs -DPS3RECOMP_TEXINCR_MODEL)")
    for mode in (1, 2):
        if final_cache[mode] != final_cache[0]:
            failures.append(f"{name} seed {seed}: the texture cache (entries, bytes, use order) of mode {mode} ends as {final_cache[mode]} against {final_cache[0]} of mode 0")
    structural = []
    if reports[0] is not None:
        structural.append(f"{name} seed {seed}: mode 0 printed a [texincr] report")
    for mode in (1, 2):
        if reports[mode] is None:
            structural.append(f"{name} seed {seed}: mode {mode} printed no [texincr] report")
    if structural:
        return failures + structural, reports, runs[0][0].stdout
    verify = reports[2]
    if verify[MISMATCHED] != "0" or verify[FIRST_MISMATCH] != "none":
        failures.append(f"{name} seed {seed}: verify found mismatched_units={verify[MISMATCHED]} first_mismatch={verify[FIRST_MISMATCH]}")
    if reports[1][:COUNT_FIELDS] != verify[:COUNT_FIELDS]:
        failures.append(f"{name} seed {seed}: mode 1 and mode 2 counted differently: {reports[1][:COUNT_FIELDS]} against {verify[:COUNT_FIELDS]}")
    counts = [int(count) for count in verify[:COUNT_FIELDS]]
    reused, redone = counts[REUSED], counts[REDONE]
    if expect_reuse and (reused == 0 or redone == 0):
        failures.append(f"{name} seed {seed}: reused={reused} redone={redone}: the stream does not exercise both")
    if not expect_reuse and reused != 0:
        failures.append(f"{name} seed {seed}: reused={reused} where no unit may be reused")
    if counts[HIT] != reused or counts[MISS] > redone or counts[UNITS] != reused + redone:
        failures.append(f"{name} seed {seed}: the counts do not add up: {counts}")
    expected = EXPECTATIONS.get(name, {})
    if "reuse_share" in expected and counts[UNITS] and reused / counts[UNITS] < expected["reuse_share"]:
        failures.append(f"{name} seed {seed}: {reused} of {counts[UNITS]} units reused, under the {expected['reuse_share']} the stream is built for")
    for count_name, index in (("collision", COLLISION), ("evict", EVICT)):
        if counts[index] < expected.get(count_name, 0):
            failures.append(f"{name} seed {seed}: {count_name}={counts[index]}, the configuration is built to cause some")
    return failures, reports, runs[0][0].stdout


def check_coverage(name, stdout, environment):
    events = events_of(stdout)
    failures = []
    fields = [int(count) for count in events.get("fields", "").split(",") if count]
    if len(fields) != len(FIELD_NAMES):
        return [f"{name}: the stream printed no field counts"]
    narrow = "DELTA_TEXINCR_NARROW" in environment
    for field_name, count in zip(FIELD_NAMES, fields):
        if narrow and field_name not in NARROW_FIELD_NAMES:
            continue
        if count < MINIMUM_FIELD_CHANGES:
            failures.append(f"{name}: only {count} changes of the {field_name} field")
    required = ["surface", "target", "effect", "scribble", "program", "switch", "present", "visits", "shared", "aliased"]
    required += ["ssao", "light", "flips"] if "DELTA_TEXINCR_FX" in environment else []
    required += ["mods"] if "DELTA_TEXINCR_MODS_DIR" in environment else []
    required += ["same_draw"] if "DELTA_TEXINCR_SAME_DRAW" in environment else []
    required += ["wraps"] if "DELTA_TEXINCR_WRAP_AT" in environment else []
    for event in required:
        if int(events.get(event, "0")) == 0:
            failures.append(f"{name}: no {event} event happened")
    return failures


def run_matrix(binary, scratch, seeds, frame_scale=1.0, configurations=None, jobs=4, mode_one_reports=None):
    """mode_one_reports, a dict, receives each run's mode 1 report under (configuration, seed)."""
    chosen = CONFIGURATIONS if configurations is None else configurations
    failures = []
    tasks = [(name, environment, max(20, int(frames * frame_scale)), seed) for name, environment, frames in chosen for seed in range(1, seeds + 1)]
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        futures = [(task, pool.submit(check_configuration, binary, scratch, *task)) for task in tasks]
        for (name, environment, frames, seed), future in futures:
            problems, reports, stdout = future.result()
            failures += problems
            if mode_one_reports is not None and reports.get(1):
                mode_one_reports[(name, seed)] = reports[1]
            if seed == 1 and not problems:
                failures += check_coverage(name, stdout, environment)
    return failures


def run_mods_dump(binary, scratch, seeds):
    name, environment, frames = MODS_DUMP_CONFIGURATION
    failures = []
    for seed in range(1, seeds + 1):
        dump = scratch / f"dump-{seed}"
        problems, _, _ = check_configuration(binary, scratch, name, dict(environment, PS3_MODS_DUMP=str(dump)), frames, seed, expect_reuse=False)
        failures += problems
    return failures


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seeds", type=int, default=3)
    parser.add_argument("--frames", type=float, default=1.0, help="scale of every stream's length")
    parser.add_argument("--out", type=pathlib.Path)
    arguments = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="texincr-model-") as temp:
        scratch = arguments.out or pathlib.Path(temp)
        scratch.mkdir(parents=True, exist_ok=True)
        binary = build(ENGINE, scratch / "build")
        failures = run_matrix(binary, scratch / "runs", arguments.seeds, arguments.frames)
        failures += run_mods_dump(binary, scratch / "runs", 1)
    for failure in failures:
        print("FAIL", failure)
    total = len(CONFIGURATIONS) * arguments.seeds + 1
    print(f"tex incr model: {total} configuration runs, {len(failures)} failures")
    print("TEX_INCR_MODEL_OK" if not failures else "TEX_INCR_MODEL_FAIL")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
