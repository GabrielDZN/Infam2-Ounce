"""The two counting modes through the engine: the memo's hit rate and differences in the program cases, the mesh table
with 3,000 meshes a frame, the backend log with counting off and on, the hand-over offer, and the memo keyed by program
slot as a planted bug. Exit 0 when all hold."""
import os
import pathlib
import re
import subprocess
import sys
import tempfile

TESTS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(TESTS))
import test_tex_incr_model as model  # noqa: E402

ENGINE = model.ENGINE
ENGINE_SOURCE = "libs/video/rsx_draw_engine.c"
STREAM_SOURCE = "test_rsx_draw_delta"
RUN_TIMEOUT_SECONDS = 900
MATERIAL_CASES = ["same-programs", "vertex-uploaded", "own-program-copies", "programs-in-turn"]
LEAST_HIT_RATE = 90.0
MEMO_ENVIRONMENT = {"PS3_RSX_MATERIAL_MEMO": "2", "PS3RECOMP_ENG_TEX_INCR": "1"}
BY_SLOT = (".vp_hash = vp->hash, .fp_structural = fp->structural,",
           ".vp_hash = (uintptr_t)vp ^ ((u64)g.rsx.vp_gen << 48), .fp_structural = (uintptr_t)fp,")


INPUT_CASES = [
    "nothing", "vertex-program", "fragment-program", "fragment-constant", "shader-control", "depth-export",
    "shader-packer", "user-clip", "texture-offset", "texture-format", "texture-wrap", "texture-control0",
    "texture-remap", "texture-filter", "texture-size", "texture-pitch", "texture-border", "texture-gamma",
    "texture-expand", "shadow-compare", "unread-unit-enable", "unread-unit-cube", "unread-unit-volume",
    "sampled-not-bound-unit", "vertex-unit", "vertex-unit-offset", "blend", "depth-func", "alpha-test", "alpha-ref",
    "colour-mask", "cull", "target", "target-count", "colour-format", "zeta", "attribute-stride", "attribute-format",
    "topology", "depth-bounds"]
# These change nothing a draw derives, so the two variants share one key: the constants of a program are taken from
# the current program, a unit that is not read and is neither cube nor volume is not used, and the vertex layout comes
# from the vertex program's inputs, not from the attribute registers. Every other case must make a second key.
SHARED_KEY_INPUTS = {"nothing", "fragment-constant", "unread-unit-enable", "attribute-stride", "attribute-format"}
CUBE_VOLUME = ".cube_volume_units = eng_cube_mask(units) | eng_volume_mask(units) << 16 };"
KEY_BUGS = [
    ("no cube and volume units in the key", CUBE_VOLUME, ".cube_volume_units = 0 };", "unread-unit-cube"),
    ("no cube units in the key", CUBE_VOLUME, ".cube_volume_units = eng_volume_mask(units) << 16 };",
     "unread-unit-cube"),
    ("no volume units in the key", CUBE_VOLUME, ".cube_volume_units = eng_cube_mask(units) };", "unread-unit-volume"),
    ("no registers of a sampled unit that is not bound", ".unit_mask = keyed_units, .units = units,",
     ".unit_mask = unit_mask, .units = units,", "sampled-not-bound-unit"),
]


def run_case(binary, folder, case, environment):
    log = folder / "backend.log"
    log.unlink(missing_ok=True)
    done = subprocess.run([str(binary), str(log), case], env=dict(os.environ, **environment), capture_output=True,
                          text=True, timeout=RUN_TIMEOUT_SECONDS)
    return done.returncode, done.stderr + done.stdout, log.read_bytes() if log.exists() else b""


def memo_numbers(text):
    head = re.search(r"\[matmemo\] mode 2: frames \d+, lookups (\d+) .*? hit rate ([\d.]+)%", text)
    slot = re.search(r"at the material's last use: (\d+) \(([\d.]+)% of lookups\)", text)
    differences = re.search(r"differences by field: (.*)", text)
    if not (head and slot and differences):
        return None
    total = sum(int(n) for n in re.findall(r" (\d+)(?= |$)", differences.group(1)))
    return int(head.group(1)), float(head.group(2)), float(slot.group(2)), total


def link(objects, harness_object, binary, engine_object=None):
    sources = [s for s in model.source_list(ENGINE) if STREAM_SOURCE not in s]
    paths = [str(engine_object if engine_object and s == ENGINE_SOURCE else objects / model.object_name(s))
             for s in sources]
    subprocess.run(["gcc", "-o", str(binary), str(harness_object)] + paths + ["-lpthread", "-lm"], check=True)


def compile_one(source, output):
    includes = [f"-I{ENGINE / d}" for d in model.INCLUDE_DIRECTORIES] + [f"-I{TESTS}"]
    subprocess.run(["gcc"] + model.COMPILE_FLAGS + includes + ["-c", str(source), "-o", str(output)], check=True)


def main():
    failed = 0

    def check(condition, what):
        nonlocal failed
        print(("ok   " if condition else "FAIL ") + what)
        failed += not condition

    with tempfile.TemporaryDirectory() as name:
        folder = pathlib.Path(name)
        model.build(ENGINE, folder / "objects")
        harness = folder / "harness.o"
        compile_one(TESTS / "test_rsx_round278_engine.c", harness)
        binary = folder / "engine"
        link(folder / "objects", harness, binary)

        for case in MATERIAL_CASES:
            _, _, plain = run_case(binary, folder, case, {"PS3RECOMP_ENG_TEX_INCR": "1"})
            code, text, counted = run_case(binary, folder, case, MEMO_ENVIRONMENT)
            numbers = memo_numbers(text)
            check(code == 0 and numbers is not None, f"{case}: runs and reports")
            if numbers:
                lookups, rate, slot_rate, differences = numbers
                print(f"     {case}: lookups {lookups}, hit rate {rate}%, same slot {slot_rate}%, differences {differences}")
                check(rate >= LEAST_HIT_RATE, f"{case}: hit rate at least {LEAST_HIT_RATE}%")
                check(differences == 0, f"{case}: no differences")
                if case == "vertex-uploaded":
                    check(slot_rate < 5.0, f"{case}: a key by slot and generation would have missed")
            check(plain == counted and plain, f"{case}: backend log equal with the memo off and comparing")

        source = (ENGINE / ENGINE_SOURCE).read_text()
        check(source.count(BY_SLOT[0]) == 1, "planted bug applies: the memo keyed by program slot")
        mutated = folder / "mutated.c"
        mutated.write_text(source.replace(*BY_SLOT))
        compile_one(mutated, folder / "mutated.o")
        link(folder / "objects", harness, folder / "by-slot", folder / "mutated.o")
        numbers = memo_numbers(run_case(folder / "by-slot", folder, "vertex-uploaded", MEMO_ENVIRONMENT)[1])
        check(numbers is not None and numbers[1] < LEAST_HIT_RATE,
              f"planted bug caught: the memo keyed by program slot ({numbers and numbers[1]}% hits)")

        baseline = None
        for case in INPUT_CASES:
            code, text, _ = run_case(binary, folder, case, MEMO_ENVIRONMENT)
            numbers = memo_numbers(text)
            check(code == 0 and numbers is not None and numbers[0] > 0 and numbers[3] == 0,
                  f"input {case}: a miss or an equal result (lookups, hit %, same slot %, differences: {numbers})")
            if numbers:
                baseline = baseline or numbers[1]
                if case in SHARED_KEY_INPUTS:
                    check(numbers[1] == baseline, f"input {case}: the two variants share a key")
                else:
                    check(numbers[1] < baseline, f"input {case}: the variant has a key of its own")
            refused = re.search(r"refused stores by reason: (.*)", text)
            if numbers and numbers[1] < 90.0 and refused:
                print("     " + " ".join(re.findall(r"[a-z ]+ [1-9]\d*", refused.group(1))))

        for title, old, new, case in KEY_BUGS:
            check(source.count(old) == 1, f"planted bug applies: {title}")
            mutated.write_text(source.replace(old, new))
            compile_one(mutated, folder / "mutated.o")
            link(folder / "objects", harness, folder / "bugged", folder / "mutated.o")
            numbers = memo_numbers(run_case(folder / "bugged", folder, case, MEMO_ENVIRONMENT)[1])
            check(numbers is not None and numbers[3] > 0, f"planted bug caught: {title} ({numbers})")

        logs = []
        for setting in ("0", "2", "1"):
            code, text, log = run_case(binary, folder, "object-walk", {"PS3_RSX_OBJECT_RUN": setting})
            logs.append(log)
            check(code == 0, f"object walk, PS3_RSX_OBJECT_RUN={setting}: runs")
            print("".join(f"     {line}\n" for line in text.split("\n") if line.startswith("[objrun]")), end="")
        check(logs[0] == logs[1] == logs[2] and logs[0], "object walk: backend log equal for 0, 2 and 1")

        code, text, counted = run_case(binary, folder, "many-meshes", {"PS3_RSX_OBJECT_RUN": "2"})
        _, _, plain = run_case(binary, folder, "many-meshes", {})
        print("".join(f"     {line}\n" for line in text.split("\n") if line.startswith("[objrun]")), end="")
        objects = re.search(r" objects (\d+) .*? takeable (\d+) ", text)
        evicted = re.findall(r"(?<!plus )table miss evicted (\d+) ", text)
        meshes = re.search(r"different meshes ([\d.]+)/frame", text)
        check(code == 0 and bool(objects and meshes and evicted), "3,000 meshes: runs and reports")
        if objects and meshes and evicted:
            check(float(meshes.group(1)) >= 2900, "3,000 meshes: that many different meshes a frame are counted")
            check(int(objects.group(1)) == 3000 * 24, "3,000 meshes: every object is matched")
            check(int(objects.group(2)) >= 3000 * 15, "3,000 meshes: takeable once the engine's proofs are warm")
            check(sum(int(n) for n in evicted) <= int(objects.group(1)) // 50, "3,000 meshes: under 2% lost by the table")
        check(plain == counted and plain, "3,000 meshes: backend log equal with counting off and on")

        offer = folder / "offer"
        subprocess.run(["gcc", "-O1", "-g", "-std=gnu17", "-fsanitize=address,undefined", f"-I{ENGINE / 'include'}",
                        str(TESTS / "test_rsx_job204_offer.c"), str(ENGINE / "libs/video/rsx_job204_handoff.c"),
                        "-o", str(offer)], check=True)
        done = subprocess.run([str(offer)], capture_output=True, text=True, timeout=RUN_TIMEOUT_SECONDS)
        print("     " + done.stdout.strip())
        check(done.returncode == 0, "hand-over replay offers headers with the block's remaining words")
        done = subprocess.run([str(offer), "u"], capture_output=True, text=True, timeout=RUN_TIMEOUT_SECONDS)
        check(done.returncode == 0, "a list nobody bound is used while its words match, and refused once rewritten")
    print("failed:", failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
