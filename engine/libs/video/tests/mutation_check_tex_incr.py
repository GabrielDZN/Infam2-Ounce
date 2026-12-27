"""Mutation check for PS3RECOMP_ENG_TEX_INCR: each mutation is applied to a scratch copy of rsx_tex_incr.h or rsx_draw_engine.c, the model
test's binary is rebuilt against the copy (every other object is reused), and the model matrix of test_tex_incr_model.py must fail. A
mutation that survives is an error unless it is listed as equivalent with the reason. The report says which detector killed each mutation:
the backend log of mode 1 against mode 0 ("log"), the verify run's own comparison ("verify"), or the reuse counts ("counts": those of the mutant
against those of the unmutated engine on the same seeded streams, which catches a mutation that serves too often or too seldom without a wrong result).
Usage: mutation_check_tex_incr.py [--seeds N] [--frames SCALE] [--only SUBSTRING]. Exit 0 when every outcome is as expected."""
import argparse
import importlib.util
import pathlib
import re
import shutil
import sys
import tempfile

TESTS = pathlib.Path(__file__).resolve().parent
specification = importlib.util.spec_from_file_location("tex_incr_model", TESTS / "test_tex_incr_model.py")
model = importlib.util.module_from_spec(specification)
sys.modules["tex_incr_model"] = model
specification.loader.exec_module(model)

HEADER = "libs/video/rsx_tex_incr.h"
ENGINE_SOURCE = model.ENGINE_SOURCE
ENVIRONMENT_FIELDS = [
    ("frame", "environment->frame = g.frames;", "environment->frame = 0;"),
    ("texture_generation", "environment->texture_generation = s_tex_tgen;", "environment->texture_generation = 0;"),
    ("surface_generation", "environment->surface_generation = s_surf_gen;", "environment->surface_generation = 0;"),
    ("zdepth_generation", "environment->zdepth_generation = s_dl_zgen;", "environment->zdepth_generation = 0;"),
    ("cube_guest", "environment->cube_guest = __atomic_load_n(&s_cube_guest, __ATOMIC_RELAXED) > 0;", "environment->cube_guest = 0;"),
    ("ssao_half_width", "environment->ssao_half_width = __atomic_load_n(&s_gs.hw, __ATOMIC_RELAXED);", "environment->ssao_half_width = 0;"),
    ("ssao_half_height", "environment->ssao_half_height = __atomic_load_n(&s_gs.hh, __ATOMIC_RELAXED);", "environment->ssao_half_height = 0;"),
]
KEY_WORDS = ["offset", "location", "format", "dimension", "cubemap", "mipmaps", "width", "height", "pitch", "depth", "wrap", "remap", "filter",
             "control0", "border_color"]
MAKE_KEY_COPY = "    memcpy(key->qword, &registers->offset, TEXINCR_KEY_WORDS * sizeof(u32));\n"
KEY_COMPARE = "    return ((left[0] ^ right[0]) |"
LOOKUP_TEXTURE_GENERATION = " || s_tex_tgen != state->environment.texture_generation) {\n        state->counters.ineligible++;"
LOOKUP_HANDLE = "entry->handle == found->result.handle && "
LOOKUP_FRESHNESS = " && eng_texture_is_fresh(entry) ? &found->result : NULL;"
MARK_BUMP = "    s_tex_tgen++;   /* the present that reloads may return before g.frames moves"
RELOAD_BUMP = "    const int was_on = s_mods.on, was_dump = s_mods.dump_dir[0] != 0;\n    s_tex_tgen++;\n"
SERVED_WITHOUT_ENTRY_CHECK = ("the serve reads the texture generation again for every unit and every replacement of an entry bumps it; a handle changed "
                              "in place happens only at a texture's first touch in a frame, which the environment's frame already separates")
NO_BOUNDS_CHECK = "every change of the entry count goes through the texture index, which bumps the texture generation the serve reads again"
RETIRED_ANOTHER_WAY = ("the entries of a reloaded texture are retired three ways (the lookup's freshness test, the generation bump in "
                       "eng_tex_mark_changed and the one in eng_mods_reload): each of them alone is enough, so one left out changes nothing")
MEMO_IS_ONLY_A_CACHE = ("the texture memo's levels is compared with both the bind's and the entry's before a hit, so a memo left at the old levels only "
                        "misses and the probe path writes it again: no output and no cache state differs")
HASH_ALONE_DECIDES = ("two different keys would have to share a 32-bit hash for the compare to be the only thing between them, which these streams' few "
                      "thousand keys never do; the group 'every key hashes alike and compares equal' is the mutation that proves the compare is live")
SKIPS_ONLY_CALLS_THAT_RETURN_ZERO = "the three lookups it skips each start by testing the address this test has just made, and return 0 off it"
NEEDS_THE_CUBE_REPORT = "s_cube_rep is set only for the F9 cube report (PS3RECOMP_ENG_CUBELOG with a key press), which the model cannot press"
MISS_BUMPS_TEXTURE_GENERATION = ("a miss inserts the texture, which bumps the texture generation, so the entry made in that same draw is "
                                 "never found by the next one")
ONLY_FIRES_AFTER_ANOTHER_FAILURE = ("it reports a unit that the memo wrongly served and the full resolve then left; the two mutations of the "
                                    "unit's address are required to be killed by verify saying diverted, which only this check can say")
VERIFY_SERVES_LIKE_MODE_ONE = ("mode 2 then serves like mode 1: the two differ only in the full resolve's pure queries and diagnostic lines, "
                               "which the recorded backend log leaves out; every comparison the verify run makes is checked by the other mutations")
NO_UNIT_DEPENDENT_RESULT = ("a guest texture's resolve reads the unit's fifteen register words, the cache and the environment and nothing of the "
                            "unit's number (what does read it, the sampler diagnostics and the cube report, writes only log lines), so the unit "
                            "stays out of the key; this mutation puts it in and so must change the reuse counts of the streams where units share")

# label, file, old text (once in the file), new text, reason when no check can tell the difference
VERIFY_REASON_EXPECTED = {
    "verify is told a wrong handle": "handle",
    "verify is told a wrong cache entry": "cache_entry",
    "verify is told a wrong sampler": "sampler",
    "a target at the unit's address does not make it ineligible": "diverted",
    "a depth buffer at the unit's address does not make it ineligible": "diverted",
}

MUTATIONS = (
    [(f"environment: {name} left out", ENGINE_SOURCE, old, new, None) for name, old, new in ENVIRONMENT_FIELDS] +
    [(f"key: {name} dropped", HEADER, MAKE_KEY_COPY, MAKE_KEY_COPY + f"    ((u32*)key->qword)[{index}] = 0;\n", None)
     for index, name in enumerate(KEY_WORDS)] +
    [
        ("a changed environment does not retire the entries", HEADER, "memcmp(&state->environment, environment, sizeof *environment) != 0", "0", None),
        ("an entry is served in another environment", HEADER, "        if (entry->epoch != state->environment_serial) return NULL;\n", "", None),
        ("an entry is made without its epoch", HEADER, "    target->epoch = state->environment_serial;\n", "", None),
        ("an entry is made without its hash", HEADER, "    target->hash = key->hash;\n", "", None),
        ("an entry is made without its key", HEADER, "    memcpy(target->qword, key->qword, sizeof target->qword);\n", "", None),
        ("an entry is made without its result", HEADER, "    target->result = *result;\n", "", None),
        ("a full probe window stores nothing", HEADER, "        counters->evictions++;\n", "        counters->evictions++;\n        return;\n", None),
        ("every key hashes alike", HEADER, "    key->hash = (u32)(mixed ^ (mixed >> 32));\n", "    key->hash = 0;\n", None),
        ("the hash alone makes two keys equal", HEADER, KEY_COMPARE, "    return 1 || ((left[0] ^ right[0]) |", HASH_ALONE_DECIDES),
        ("every key hashes alike and compares equal", HEADER,
         ["    key->hash = (u32)(mixed ^ (mixed >> 32));\n", KEY_COMPARE], ["    key->hash = 0;\n", "    return 1 || ((left[0] ^ right[0]) |"], None),
        ("the table is not cleared when the epoch wraps", HEADER, "            memset(state->table, 0, sizeof state->table);\n", "", None),
        ("a result is made without its handle", ENGINE_SOURCE, "    const texincr_result result = { .handle = handle, .cache_entry = s_slot_entry, .sampler = *sampler };",
         "    const texincr_result result = { .cache_entry = s_slot_entry, .sampler = *sampler };", None),
        ("a result is made without its cache entry", ENGINE_SOURCE, "    const texincr_result result = { .handle = handle, .cache_entry = s_slot_entry, .sampler = *sampler };",
         "    const texincr_result result = { .handle = handle, .sampler = *sampler };", None),
        ("a result is made without its sampler", ENGINE_SOURCE, "    const texincr_result result = { .handle = handle, .cache_entry = s_slot_entry, .sampler = *sampler };",
         "    const texincr_result result = { .handle = handle, .cache_entry = s_slot_entry };", None),
        ("a served unit gets no handle", ENGINE_SOURCE, "    textures[unit] = result->handle;\n", "", None),
        ("a served unit gets no sampler", ENGINE_SOURCE, "    samplers[unit] = result->sampler;\n", "", None),
        ("a served unit does not touch its entry's LRU serial", ENGINE_SOURCE,
         "    entry->last_use_serial = ++g.texture_use_serial;\n    if (__builtin_expect(entry->levels != registers->mipmaps, 0)) {",
         "    if (__builtin_expect(entry->levels != registers->mipmaps, 0)) {", None),
        ("a served unit does not follow its mip count", ENGINE_SOURCE,
         "        eng_texture_set_levels(entry, registers->mipmaps);\n        if (s_tmemo_on > 0)", "        if (s_tmemo_on > 0)", None),
        ("a served unit does not refresh the texture memo", ENGINE_SOURCE,
         "        if (s_tmemo_on > 0) eng_tmemo_note(&s_tmemo[eng_tmemo_slot(entry->location, entry->offset, entry->format, entry->width)], entry,\n"
         "                                           result->cache_entry);\n", "", MEMO_IS_ONLY_A_CACHE),
        ("the entry's handle is not checked", ENGINE_SOURCE, LOOKUP_HANDLE, "", SERVED_WITHOUT_ENTRY_CHECK),
        ("the entry index is not bounds-checked", ENGINE_SOURCE, " || found->result.cache_entry >= g.n_textures) return NULL;", ") return NULL;", NO_BOUNDS_CHECK),
        ("the texture generation is not read again for each unit", ENGINE_SOURCE, LOOKUP_TEXTURE_GENERATION, ") {\n        state->counters.ineligible++;", None),
        ("neither the texture generation nor the entry's handle is checked per unit", ENGINE_SOURCE,
         [LOOKUP_TEXTURE_GENERATION, LOOKUP_HANDLE], [") {\n        state->counters.ineligible++;", ""], None),
        ("the entry is not checked for this frame", ENGINE_SOURCE, LOOKUP_FRESHNESS, " ? &found->result : NULL;", RETIRED_ANOTHER_WAY),
        ("a texture-pack mark does not bump the texture generation", ENGINE_SOURCE, MARK_BUMP, "    /* the present that reloads may return before g.frames moves",
         RETIRED_ANOTHER_WAY),
        ("a texture-pack reload does not bump the texture generation", ENGINE_SOURCE, RELOAD_BUMP,
         "    const int was_on = s_mods.on, was_dump = s_mods.dump_dir[0] != 0;\n", RETIRED_ANOTHER_WAY),
        ("a texture-pack reload does not retire the entries", ENGINE_SOURCE,
         [LOOKUP_FRESHNESS, MARK_BUMP, RELOAD_BUMP],
         [" ? &found->result : NULL;", "    /* the present that reloads may return before g.frames moves",
          "    const int was_on = s_mods.on, was_dump = s_mods.dump_dir[0] != 0;\n"], None),
        ("the memo is keyed by the unit's number too", ENGINE_SOURCE, "    texincr_make_key(&state->key, registers);\n",
         "    texincr_make_key(&state->key, registers);\n    state->key.qword[7] |= (u64)(unit + 1u) << 32;\n    state->key.hash ^= (unit + 1u) * 0x9E3779B1u;\n",
         None),
        ("the key is kept from the unit before when the draw is ineligible", ENGINE_SOURCE, "    state->key_ready = 0;\n    if (!draw_may_reuse", "    if (!draw_may_reuse", None),
        ("a unit with no key stores under the last one", ENGINE_SOURCE, "    if (!s_texincr.key_ready) return;\n    s_texincr.key_ready = 0;\n", "    s_texincr.key_ready = 0;\n", None),
        ("verify stores what the memo already held", ENGINE_SOURCE,
         "        else {\n            s_texincr.key_ready = 0;   /* the memo entry is what the full resolve made: mode 2 stores what mode 1 would */\n            return;\n        }\n",
         "", None),
        ("the memo hit leaves the cache entry stale", ENGINE_SOURCE, "            s_slot_entry = tm->index;\n", "", None),
        ("the probe hit leaves the cache entry stale", ENGINE_SOURCE, "        s_slot_entry = s_tidx[p] - 1u;\n", "", None),
        ("the miss leaves the cache entry stale", ENGINE_SOURCE, "    s_slot_entry = index;\n", "", MISS_BUMPS_TEXTURE_GENERATION),
        ("a target at the unit's address does not make it ineligible", ENGINE_SOURCE,
         "    if (eng_surface_maybe(t->location, t->offset)) return 1;\n", "", None),
        ("a depth buffer at the unit's address does not make it ineligible", ENGINE_SOURCE,
         "        if (g.zdepths[i].location == t->location && g.zdepths[i].offset == t->offset) return 1;\n", "", None),
        ("the light outputs are not an effect address", ENGINE_SOURCE,
         "    return (t->location == RSX_LOCATION_MAIN && eng_gpu_light_on() && (t->offset == s_gl.diff_off || t->offset == s_gl.spec_off)) ||\n",
         "    return 0 ||\n", None),
        ("the SSAO output is not an effect address", ENGINE_SOURCE,
         "           (eng_gpu_ssao_on() > 0 && t->location == RSX_LOCATION_LOCAL && t->offset == s_gs.off) ||\n", "           0 ||\n", None),
        ("the half depth is not an effect address", ENGINE_SOURCE, "           eng_gpu_ssao_hd_match(t);\n", "           0;\n", None),
        ("a failed bind is recorded", ENGINE_SOURCE, "        if (!textures[u] || eng_gpu_fx_address(&t)) {", "        if (eng_gpu_fx_address(&t)) {", None),
        ("an effect address is recorded", ENGINE_SOURCE, "        if (!textures[u] || eng_gpu_fx_address(&t)) {", "        if (!textures[u]) {", None),
        ("the effect lookups are skipped everywhere", ENGINE_SOURCE,
         "const int fx_absent = incr_mode != TEXINCR_OFF && !eng_gpu_fx_address(&t);", "const int fx_absent = incr_mode != TEXINCR_OFF;", None),
        ("the effect lookups are made in mode 1 too", ENGINE_SOURCE, "        if (incr_mode != TEXINCR_ON || !fx_absent) {", "        if (1) {",
         SKIPS_ONLY_CALLS_THAT_RETURN_ZERO),
        ("a mods dump does not stop the reuse", ENGINE_SOURCE, "    return !s_mods.dump_dir[0] && !s_cube_rep;", "    return !s_cube_rep;", None),
        ("the cube report does not stop the reuse", ENGINE_SOURCE, "    return !s_mods.dump_dir[0] && !s_cube_rep;", "    return !s_mods.dump_dir[0];",
         NEEDS_THE_CUBE_REPORT),
        ("verify serves from the memo", ENGINE_SOURCE, "    if (__builtin_expect(state->mode == TEXINCR_VERIFY, 0)) {\n        state->predicted[unit]",
         "    if (0) {\n        state->predicted[unit]", VERIFY_SERVES_LIKE_MODE_ONE),
        ("verify is told a wrong handle", ENGINE_SOURCE, "        state->predicted[unit] = *result;\n",
         "        state->predicted[unit] = *result;\n        state->predicted[unit].handle++;\n", None),
        ("verify is told a wrong cache entry", ENGINE_SOURCE, "        state->predicted[unit] = *result;\n",
         "        state->predicted[unit] = *result;\n        state->predicted[unit].cache_entry++;\n", None),
        ("verify is told a wrong sampler", ENGINE_SOURCE, "        state->predicted[unit] = *result;\n",
         "        state->predicted[unit] = *result;\n        ((unsigned char*)&state->predicted[unit].sampler)[0] ^= 1u;\n", None),
        ("verify does not see a predicted unit that the full resolve left", ENGINE_SOURCE,
         "    if (incr_mode == TEXINCR_VERIFY) eng_texincr_end_draw();\n", "", ONLY_FIRES_AFTER_ANOTHER_FAILURE),
    ])


def prepare_tree(base, work):
    """work/engine: the engine tree with links to everything, and a real libs/video of links, so that one file can be replaced by a copy."""
    root = work / "engine"
    for entry in base.iterdir():
        if entry.name != "libs":
            (root / entry.name).parent.mkdir(parents=True, exist_ok=True)
            (root / entry.name).symlink_to(entry)
    (root / "libs").mkdir()
    for entry in (base / "libs").iterdir():
        if entry.name != "video":
            (root / "libs" / entry.name).symlink_to(entry)
    (root / "libs" / "video").mkdir()
    for entry in (base / "libs" / "video").iterdir():
        (root / "libs" / "video" / entry.name).symlink_to(entry)
    return root


def apply_mutation(root, target, old, new):
    """old and new are one text each, or lists of the same length: a group mutation changes several places of the file together."""
    olds, news = (old, new) if isinstance(old, list) else ([old], [new])
    link = root / target
    text = link.read_text()
    for each in olds:
        if text.count(each) != 1:
            return f"BAD MUTATION (the text matches {text.count(each)} times: {each[:60]!r})"
    link.unlink()
    for each_old, each_new in zip(olds, news):
        text = text.replace(each_old, each_new)
    link.write_text(text)
    return None


def judge(failures):
    if not failures:
        return "SURVIVED", ""
    detectors = []
    if any("backend log" in failure for failure in failures): detectors.append("log")
    if any("texture cache" in failure for failure in failures): detectors.append("cache")
    if any("verify found" in failure for failure in failures): detectors.append("verify")
    if any("exercise both" in failure or "no unit may be reused" in failure or "counted differently" in failure or "under the" in failure or
           "built to cause" in failure or "do not add up" in failure for failure in failures): detectors.append("counts")
    if any("exit" in failure and "mode" in failure for failure in failures): detectors.append("crash")
    return "KILLED", "+".join(detectors) or "other"


def reuse_differences(expected_reports, mutant_reports):
    """A mutation that only lowers or raises the reuse (an entry that is made but never served, or served when it should not be, or lost to
    the table) changes the memo's counts on these deterministic streams: they are compared with the unmutated engine's."""
    counted = slice(model.REUSED, model.EVICT + 1)
    return [f"{name} seed {seed}: reuse counted differently from the unmutated engine: {mutant_reports[(name, seed)][counted]} against {expected[counted]}"
            for (name, seed), expected in expected_reports.items()
            if (name, seed) in mutant_reports and mutant_reports[(name, seed)][counted] != expected[counted]]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seeds", type=int, default=1)
    parser.add_argument("--frames", type=float, default=1.0)
    parser.add_argument("--only", default="")
    parser.add_argument("--check-texts", action="store_true", help="only check that every mutation's text matches the sources once")
    arguments = parser.parse_args()
    unexpected = 0
    if arguments.check_texts:
        with tempfile.TemporaryDirectory(prefix="texincr-mutation-texts-") as temp:
            for number, (label, target, old, new, reason) in enumerate(MUTATIONS):
                root = prepare_tree(model.ENGINE, pathlib.Path(temp) / f"m{number}")
                problem = apply_mutation(root, target, old, new)
                if problem:
                    print(f"{number:2d} {label}: {problem}")
                    unexpected += 1
        print("mutations that do not apply:", unexpected)
        return 1 if unexpected else 0
    with tempfile.TemporaryDirectory(prefix="texincr-mutation-") as temp:
        scratch = pathlib.Path(temp)
        baseline = model.build(model.ENGINE, scratch / "baseline")
        expected_reports = {}
        clean = model.run_matrix(baseline, scratch / "baseline-runs", arguments.seeds, arguments.frames, mode_one_reports=expected_reports)
        clean += model.run_mods_dump(baseline, scratch / "baseline-runs", 1)
        print("unmutated build:", "passes" if not clean else f"FAILS {clean[:2]}")
        if clean:
            return 2
        for number, (label, target, old, new, reason) in enumerate(MUTATIONS):
            if arguments.only not in label:
                continue
            work = scratch / f"m{number}"
            root = prepare_tree(model.ENGINE, work)
            problem = apply_mutation(root, target, old, new)
            if problem:
                print(f"{number:2d} {label}: {problem}")
                unexpected += 1
                continue
            try:
                binary = model.build(root, work / "build", reuse=scratch / "baseline", only_compile=ENGINE_SOURCE)
                mutant_reports = {}
                failures = model.run_matrix(binary, work / "runs", arguments.seeds, arguments.frames, mode_one_reports=mutant_reports)
                failures += reuse_differences(expected_reports, mutant_reports)
                failures += model.run_mods_dump(binary, work / "runs", 1)
            except RuntimeError as error:
                failures = [f"compile error: {str(error)[:200]}"]
            outcome, detectors = judge(failures)
            wanted_reason = VERIFY_REASON_EXPECTED.get(label)
            if outcome == "KILLED" and wanted_reason and not any("," + wanted_reason in failure for failure in failures):
                outcome, detectors = "SURVIVED", f"(killed, but verify never said {wanted_reason})"
            said = next((re.search(r"first_mismatch=(\S+)", failure).group(1) for failure in failures if "verify found" in failure), "")
            detectors += f" [verify said {said}]" if said else ""
            expected = outcome == "SURVIVED" if reason else outcome == "KILLED"
            note = f" (equivalent mutant: {reason})" if reason and outcome == "SURVIVED" else ""
            print(f"{number:2d} {label}: {outcome} {detectors}{note}{'' if expected else '   <-- UNEXPECTED'}", flush=True)
            unexpected += not expected
            shutil.rmtree(work)
    print("unexpected outcomes:", unexpected)
    return 1 if unexpected else 0


sys.exit(main())
