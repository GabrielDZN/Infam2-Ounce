#!/usr/bin/env python3
"""mutate_bones254.py <workdir> [jobs] [format]: the mutation check of the native bone palette transform (natives/spu/edge223_bones.h);
with "format" the mutation check of the in-place vertex format stride switch (edge_format_83C8 in natives/spu/edge223_lean.h, test_format254).

The bone palette family:

Every statement of the header that computes a float result (the spu_f*_spec and spu_f*_lean forms) gets one mutant: the result lanes plus one
unit in the last place (the integer add of 1 to each word). Every mutant is built into test_bones254 (build_bones254.sh with BONES_HEADER) and run
against the captured states and random states; the check passes only if every mutant is caught (the test exits non-zero). A second family
changes a rotate or shuffle control and a table constant, to show the test also sees non-float errors. The unmutated header must pass.

The format family: every constant, mask and comparison of edge_format_83C8 changed by one, the declines removed or inverted; CAPTURE (the file of a
recorded 0x5740 entry state, whose local store holds the module's code and jump table) replaces CAPTURES."""
import concurrent.futures, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.abspath(os.path.join(HERE, "..", "..", "..", ".."))
HEADER = os.path.join(TREE, "natives", "spu", "edge223_bones.h")
CAPTURES = os.environ.get("CAPTURES", "")
CAPTURE = os.environ.get("CAPTURE", "")
LEAN_HEADER = os.path.join(TREE, "natives", "spu", "edge223_lean.h")
FORMAT_CASES = 100000
FLOAT_STATEMENT = re.compile(r"^(\s*g\[\d+\] = )(spu_f[a-z]+_(?:spec|lean)\(.*\));(\s*)$")
OTHER_STATEMENTS = [
    (re.compile(r"^(\s*g\[\d+\] = )(spu_shufb\(g\[\d+\], g\[\d+\], g\[(?:7|8)\]\));(\s*)$"), "shuffle"),
    (re.compile(r"^(\s*g\[\d+\] = )(spu_rotqbyi\(g\[\d+\], 12\));(\s*)$"), "rotate"),
]
MAX_OTHER_MUTANTS_PER_KIND = 4
FORMAT_MUTATIONS = [
    ("zero_constant", "case FORMAT_CASE_PC_ZERO: *result3 = spu_il(0); return 1;", "case FORMAT_CASE_PC_ZERO: *result3 = spu_il(1); return 1;"),
    ("constant_24", "case FORMAT_CASE_PC_24: *result3 = spu_il(24); return 1;", "case FORMAT_CASE_PC_24: *result3 = spu_il(25); return 1;"),
    ("constant_20", "case FORMAT_CASE_PC_20: *result3 = spu_il(20); return 1;", "case FORMAT_CASE_PC_20: *result3 = spu_il(21); return 1;"),
    ("constant_12", "case FORMAT_CASE_PC_12: *result3 = spu_il(12); return 1;", "case FORMAT_CASE_PC_12: *result3 = spu_il(13); return 1;"),
    ("swapped_cases", "case FORMAT_CASE_PC_24: *result3 = spu_il(24); return 1;\n        case FORMAT_CASE_PC_20: *result3 = spu_il(20); return 1;", "case FORMAT_CASE_PC_24: *result3 = spu_il(20); return 1;\n        case FORMAT_CASE_PC_20: *result3 = spu_il(24); return 1;"),
    ("table_bound", "spu_clgti(argument4, FORMAT_TABLE_ENTRIES - 1)", "spu_clgti(argument4, FORMAT_TABLE_ENTRIES)"),
    ("table_bound_low", "spu_clgti(argument4, FORMAT_TABLE_ENTRIES - 1)", "spu_clgti(argument4, FORMAT_TABLE_ENTRIES - 2)"),
    ("unknown_target_accepted", "default: return 0;", "default: *result3 = spu_il(0); return 1;"),
    ("callback_ignored", "if (callback._u32[0] != 0) return 0;", "if (0) return 0;"),
    ("callback_other_lane", "if (callback._u32[0] != 0) return 0;", "if (callback._u32[1] != 0) return 0;"),
    ("callback_offset", "FORMAT_CALLBACK_OFFSET = 0xA0", "FORMAT_CALLBACK_OFFSET = 0x90"),
    ("record_offset", "FORMAT_RECORD_OFFSET = 0x80", "FORMAT_RECORD_OFFSET = 0x90"),
    ("null_pointer_result", "if (pointer._u32[0] == 0) { *result3 = spu_il(0); return 1; }", "if (pointer._u32[0] == 0) { *result3 = spu_il(1); return 1; }"),
    ("null_pointer_ignored", "if (pointer._u32[0] == 0) { *result3 = spu_il(0); return 1; }", "if (0) { *result3 = spu_il(0); return 1; }"),
    ("rotate_amount", "spu_ai(pointer, 14)", "spu_ai(pointer, 13)"),
    ("byte_mask", "spu_andi(spu_rotqby(quad, rotation), 255)", "spu_andi(spu_rotqby(quad, rotation), 127)"),
    ("quad_offset", "pointer._u32[0] + one._u32[0]", "pointer._u32[0] + 17"),
    ("pointer_rotate", "spu_rotqbyi(record, 12)", "spu_rotqbyi(record, 8)"),
    ("table_scale", "spu_shli(argument4, 2)", "spu_shli(argument4, 3)"),
    ("table_base", "FORMAT_TABLE_BASE = 0x83EC", "FORMAT_TABLE_BASE = 0x83E8"),
]

def mutants(lines):
    found = []
    for number, line in enumerate(lines):
        match = FLOAT_STATEMENT.match(line)
        if match:
            found.append(("ulp", number, match.group(1) + "spu_a(" + match.group(2) + ", spu_il(1));" + match.group(3)))
    for pattern, kind in OTHER_STATEMENTS:
        taken = 0
        for number, line in enumerate(lines):
            match = pattern.match(line)
            if match and taken < MAX_OTHER_MUTANTS_PER_KIND:
                found.append((kind, number, match.group(1) + "spu_xori(" + match.group(2) + ", 1);" + match.group(3)))
                taken += 1
    return found

def run_case(workdir, name, text):
    directory = os.path.join(workdir, name)
    os.makedirs(directory, exist_ok=True)
    header = os.path.join(directory, "edge223_bones.h")
    open(header, "w").write(text)
    environment = dict(os.environ, BONES_HEADER=header)
    build = subprocess.run(["bash", os.path.join(HERE, "build_bones254.sh"), os.path.join(directory, "t")], capture_output=True, text=True, env=environment)
    if build.returncode != 0:
        return name, "build-failed", build.stderr[-300:]
    binary = os.path.join(directory, "t", "test_bones254")
    caught = []
    for arguments in (["caps", CAPTURES, "0", "1", "60"], ["random", "1500", "5"]):
        result = subprocess.run([binary] + arguments, capture_output=True, text=True)
        caught.append(result.returncode != 0)
    return name, "caught" if any(caught) else "SURVIVED", ""

def run_format_case(workdir, name, text):
    directory = os.path.join(workdir, name)
    os.makedirs(directory, exist_ok=True)
    header = os.path.join(directory, "edge223_lean.h")
    open(header, "w").write(text)
    environment = dict(os.environ, LEAN_HEADER=header)
    build = subprocess.run(["bash", os.path.join(HERE, "build_bones254.sh"), os.path.join(directory, "t")], capture_output=True, text=True, env=environment)
    if build.returncode != 0:
        return name, "build-failed", build.stderr[-300:]
    result = subprocess.run([os.path.join(directory, "t", "test_format254"), CAPTURE, str(FORMAT_CASES), "3"], capture_output=True, text=True)
    return name, "caught" if result.returncode != 0 else "SURVIVED", ""

def main_format(workdir, jobs):
    if not CAPTURE:
        print("set CAPTURE to a recorded 0x5740 entry state (5740_*.cap)", file=sys.stderr)
        return 2
    os.makedirs(workdir, exist_ok=True)
    original = open(LEAN_HEADER).read()
    cases = [("unmutated", original)]
    for name, old, new in FORMAT_MUTATIONS:
        if original.count(old) != 1:
            print("pattern of mutant %s not found exactly once" % name, file=sys.stderr)
            return 2
        cases.append((name, original.replace(old, new)))
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for outcome in pool.map(lambda case: run_format_case(workdir, case[0], case[1]), cases):
            results.append(outcome)
            print("%-24s %s %s" % (outcome[0], outcome[1], outcome[2]), flush=True)
    unmutated_ok = [r for r in results if r[0] == "unmutated"][0][1] == "SURVIVED"
    survivors = [r[0] for r in results if r[0] != "unmutated" and r[1] != "caught"]
    print("mutants %d, caught %d, survivors %s; unmutated header passes: %s" % (len(results) - 1, len(results) - 1 - len(survivors), survivors or "none", unmutated_ok))
    return 0 if unmutated_ok and not survivors else 1

def main():
    workdir = os.path.abspath(sys.argv[1])
    jobs = int(sys.argv[2]) if len(sys.argv) > 2 and sys.argv[2].isdigit() else 3
    if "format" in sys.argv[1:]:
        return main_format(workdir, jobs)
    if not CAPTURES:
        print("set CAPTURES to the directory of the 5490_*.cap states", file=sys.stderr)
        return 2
    os.makedirs(workdir, exist_ok=True)
    lines = open(HEADER).read().split("\n")
    cases = [("unmutated", "\n".join(lines))]
    for kind, number, replacement in mutants(lines):
        mutated = list(lines)
        mutated[number] = replacement
        cases.append(("%s_line%d" % (kind, number + 1), "\n".join(mutated)))
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for outcome in pool.map(lambda case: run_case(workdir, case[0], case[1]), cases):
            results.append(outcome)
            print("%-20s %s %s" % (outcome[0], outcome[1], outcome[2]), flush=True)
    unmutated_ok = [r for r in results if r[0] == "unmutated"][0][1] == "SURVIVED"
    mutant_results = [r for r in results if r[0] != "unmutated"]
    survivors = [r[0] for r in mutant_results if r[1] != "caught"]
    print("mutants %d, caught %d, survivors %s; unmutated header passes: %s" % (len(mutant_results), len(mutant_results) - len(survivors), survivors or "none", unmutated_ok))
    return 0 if unmutated_ok and not survivors else 1

sys.exit(main())
