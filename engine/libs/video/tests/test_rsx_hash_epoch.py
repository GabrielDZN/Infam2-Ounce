"""usage: test_rsx_hash_epoch.py BASE_ENGINE_ROOT : sources are taken from the tree this file is in, then from the base.

PS3RECOMP_ENG_HASH_EPOCH through the engine: after a change of guest memory followed by what a sync does, the
backend log with the setting on equals the log with it off; without a sync it differs (the hash really is skipped)
and the checking mode counts it. Planted bugs in the engine must each be caught.  Exit 0 when all hold."""
import os
import pathlib
import re
import subprocess
import sys
import tempfile

TESTS = pathlib.Path(__file__).resolve().parent
if len(sys.argv) != 2:
    raise SystemExit(__doc__)
ROOTS = [TESTS.parents[2], pathlib.Path(sys.argv[1]).resolve()]
sys.path.append(str(ROOTS[1] / "libs/video/tests"))
import test_tex_incr_model as model  # noqa: E402
ENGINE_SOURCE = "libs/video/rsx_draw_engine.c"
DELTA_INCLUDE = "libs/video/rsx_draw_delta.inc"
STREAM_SOURCE = "test_rsx_draw_delta"
LABEL_HEADER = "libs/video/gcm_publish_label.h"
# The cache keys hold host pointers: with a small table, which entries are dropped depends on where guest memory is.
FIXED_ADDRESSES = ["setarch", "-R"]
SMALL_CACHE = {"PS3RECOMP_ENG_CACHE_TEST_CAP": "64", "PS3RECOMP_ENG_VCACHE_PRUNE": "0"}
RUN_TIMEOUT_SECONDS = 300
STALE_CASES = ["vertex-unsynced", "index-unsynced"]
EQUAL_CASES = ["vertex-sync", "index-sync", "vertex-frame", "index-frame", "frame-only", "index-remap", "wrap",
               "write-back", "resident-later", "label-after-write", "write-after-label", "reused-entry"]
DELTA_SETTINGS = ["0", "1"]
EXCLUDING_ENVIRONMENTS = [
    ("replay check", {"PS3RECOMP_RSX_REPLAY": "2"}),
    ("write tracker", {"PS3RECOMP_WTRACK": "2"}),
    ("no resident buffers", {"DELTA_VBUF_FAIL": "1"}),
]


def pick(relative):
    for root in ROOTS:
        if (root / relative).exists():
            return root / relative
    raise SystemExit(f"{relative} not found")


def source_list():
    optional = [s for s in model.OPTIONAL_SOURCES if any((r / s).exists() for r in ROOTS)]
    return [s for s in model.SOURCES + optional if STREAM_SOURCE not in s]


def run_case(binary, folder, case, environment):
    if case == "reused-entry":
        environment = dict(environment, **SMALL_CACHE)
    log = folder / "backend.log"
    log.unlink(missing_ok=True)
    done = subprocess.run(FIXED_ADDRESSES + [str(binary), str(log), case], env=dict(os.environ, **environment), capture_output=True,
                          text=True, timeout=RUN_TIMEOUT_SECONDS)
    counts = re.search(r"\[test\] checks (\d+) skips (\d+) mismatches (\d+)", done.stderr)
    checks, skips, mismatches = (int(n) for n in counts.groups()) if counts else (0, 0, 0)
    return done.returncode, log.read_bytes() if log.exists() else b"", skips, mismatches


def settings(delta, epoch, extra=None):
    return dict({"PS3RECOMP_ENG_DELTA": delta, "PS3RECOMP_ENG_HASH_EPOCH": epoch}, **(extra or {}))


def outcome(binary, folder, case, delta):
    """(log equal off/on, log equal off/checking, skips when on, mismatches when checking), None if a run failed."""
    off_code, off, _, _ = run_case(binary, folder, case, settings(delta, "0"))
    on_code, on, skips, _ = run_case(binary, folder, case, settings(delta, "1"))
    check_code, checked, _, mismatches = run_case(binary, folder, case, settings(delta, "2"))
    if off_code or on_code or check_code or not off:
        return None
    return off == on, off == checked, skips, mismatches


def holds(binary, folder, case, delta):
    result = outcome(binary, folder, case, delta)
    if result is None:
        return False
    equal_on, equal_check, skips, mismatches = result
    if case in STALE_CASES:
        return not equal_on and equal_check and skips > 0 and mismatches > 0
    return equal_on and equal_check and mismatches == 0


def compile_one(source, output, first=()):
    directories = list(first) + [root / d for root in ROOTS for d in model.INCLUDE_DIRECTORIES]
    subprocess.run(["gcc"] + model.COMPILE_FLAGS + [f"-I{d}" for d in directories] + ["-c", str(source), "-o", str(output)],
                   check=True)


def link(objects, harness_object, binary, engine_object=None):
    paths = [str(engine_object if engine_object and s == ENGINE_SOURCE else objects / model.object_name(s))
             for s in source_list()]
    subprocess.run(["gcc", "-o", str(binary), str(harness_object)] + paths + ["-lpthread", "-lm"], check=True)


BUGS = [
    ("a proof never expires", ENGINE_SOURCE, "const u32 now = __atomic_load_n(&g_rsx_he_epoch, __ATOMIC_ACQUIRE);",
     "const u32 now = 1u;"),
    ("the index proof ignores the IO mapping", ENGINE_SOURCE, "e->proof == epoch && e->proof_xgen == xgen && e->ibuf",
     "e->proof == epoch && e->ibuf"),
    ("no wrap handling", ENGINE_SOURCE, "if (__builtin_expect(now < s_he_last_epoch, 0)) eng_he_forget_all_proofs();",
     ""),
    ("a write-back keeps the epoch", ENGINE_SOURCE, "if (wrote) rsx_hash_epoch_bump(RSX_HE_GUEST_WRITE);", ""),
    ("vertex proof without a resident buffer", ENGINE_SOURCE, "e->proof == epoch && e->vbuf && !e->unhashed",
     "e->proof == epoch"),
    ("the replay check and write tracker are not excluded", ENGINE_SOURCE,
     "if (s_guest_reader || s_rr_on > 0 || rsx_wt_mode()) return 0u;", ""),
    ("the checking mode skips", ENGINE_SOURCE, "return proven && g_rsx_he_mode == 1;", "return proven;"),
    ("the delta path trusts any earlier proof", DELTA_INCLUDE, "e->proof == epoch && e->proof_xgen == xgen",
     "e->proof && e->proof_xgen == xgen"),
    ("the pair memo trusts any earlier proof", ENGINE_SOURCE, "epoch && ve->proof == epoch", "epoch && ve->proof"),
    ("no epoch advance at a label", LABEL_HEADER, "    rsx_hash_epoch_bump(RSX_HE_PUBLISH);\n", ""),
    ("an entry gets the epoch without a matching proof", ENGINE_SOURCE, "ve->proof = c == ve->content ? epoch : 0;",
     "ve->proof = epoch;"),
    ("the pair way trusts the index entry after its vertex entry changed", ENGINE_SOURCE,
     "epoch && ve->proof == epoch", "epoch && (ve->proof == epoch || e->proof == epoch)"),
]


def main():
    failed = 0

    def check(condition, what):
        nonlocal failed
        print(("ok   " if condition else "FAIL ") + what)
        failed += not condition

    with tempfile.TemporaryDirectory() as name:
        folder = pathlib.Path(name)
        (folder / "objects").mkdir()
        for source in source_list():
            compile_one(pick(source), folder / "objects" / model.object_name(source))
        harness = folder / "harness.o"
        compile_one(TESTS / "test_rsx_hash_epoch.c", harness)
        binary = folder / "epoch"
        link(folder / "objects", harness, binary)

        for delta in DELTA_SETTINGS:
            for case in STALE_CASES + EQUAL_CASES:
                check(holds(binary, folder, case, delta),
                      f"delta {delta}, {case}: {outcome(binary, folder, case, delta)}")
            for title, extra in EXCLUDING_ENVIRONMENTS:
                for case in STALE_CASES:
                    off = run_case(binary, folder, case, settings(delta, "0", extra))
                    on = run_case(binary, folder, case, settings(delta, "1", extra))
                    kept = on[0] == 0 and off[0] == 0 and off[1] == on[1]
                    check(kept, f"delta {delta}, {case}, {title}: nothing skipped, logs equal (skips {on[2]})")
        code, _, _, _ = run_case(binary, folder, "forced-off", settings("0", "1", {"PS3RECOMP_RSX_SPLIT": "1"}))
        check(code == 0, "split mode forces the setting off")

        texts = {source: pick(source).read_text() for source in (ENGINE_SOURCE, DELTA_INCLUDE, LABEL_HEADER)}
        for title, relative, old, new in BUGS:
            applies = texts[relative].count(old) == 1
            check(applies, f"planted bug applies: {title}")
            if not applies:
                continue
            mutants = folder / "mutants"
            mutants.mkdir(exist_ok=True)
            for source, text in texts.items():
                (mutants / pathlib.Path(source).name).write_text(text.replace(old, new) if source == relative else text)
            compile_one(mutants / pathlib.Path(ENGINE_SOURCE).name, folder / "mutated.o", [mutants])
            compile_one(TESTS / "test_rsx_hash_epoch.c", folder / "mutated-harness.o", [mutants])
            link(folder / "objects", folder / "mutated-harness.o", folder / "bugged", folder / "mutated.o")
            caught = []
            for delta in DELTA_SETTINGS:
                caught += [f"{case}/{delta}" for case in STALE_CASES + EQUAL_CASES
                           if not holds(folder / "bugged", folder, case, delta)]
                for _, extra in EXCLUDING_ENVIRONMENTS:
                    for case in STALE_CASES:
                        off = run_case(folder / "bugged", folder, case, settings(delta, "0", extra))
                        on = run_case(folder / "bugged", folder, case, settings(delta, "1", extra))
                        if off[:2] != on[:2]:
                            caught.append(f"{case}/{delta}/excluded")
            check(bool(caught), f"planted bug caught: {title} ({', '.join(caught[:4])})")
    print("failed:", failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
