#!/usr/bin/env python3
"""Host tests of switch/scripts/ppu_codegen_post.py and runtime/ppu/ppu_codegen.h, one compile or run at a time.

usage: run_tests.py --lift RECOMPILED_DIR --out SCRATCH_DIR [--cxx CLANGXX] [--only STEP ...] [--calls N] [--rounds N]
steps: selftest pass samples lifted threads mutants
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PPU = HERE.parent.parent
ENGINE = PPU.parent.parent
SCRIPTS = ENGINE.parent / "switch" / "scripts"
PASS = SCRIPTS / "ppu_codegen_post.py"
STEPS = ("selftest", "pass", "samples", "lifted", "threads", "mutants")
FLAGS = ["-O2", "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off", "-fno-fast-math", "-w", "-D_GNU_SOURCE", "-pthread"]
FUNCTION = re.compile(r"^void func_([0-9A-F]{8})\(ppu_context\* ctx\) \{")
NAMED_FUNCTIONS = ["004A7088", "004ABB84", "0029C23C", "004EB51C", "00367810"]
VSCR_FLIP_STUB = "00F0000C"

args = None


def run(command, check=True, **keywords):
    result = subprocess.run(["nice", "-n", "19"] + [str(c) for c in command], capture_output=True, text=True, **keywords)
    if check and result.returncode:
        raise RuntimeError("%s\n%s" % (" ".join(map(str, command)), (result.stdout + result.stderr)[-4000:]))
    return result


def includes(ppu_dir, extra):
    return ["-DPPU_VMX_NEON_FORCE", "-I", HERE / "shim", "-I", ppu_dir, "-I", PPU] + extra


def mutated(source, replacements, target):
    """A copy of source with each (old, new) pair applied once; old must occur exactly once."""
    text = Path(source).read_text()
    for old, new in replacements:
        if text.count(old) != 1:
            raise RuntimeError("mutant: %r occurs %d times in %s" % (old[:60], text.count(old), source))
        text = text.replace(old, new)
    Path(target).parent.mkdir(parents=True, exist_ok=True)
    Path(target).write_text(text)
    return Path(target)


def header_dir(work, header, replacements):
    """A folder with the runtime headers, one of them mutated (quoted includes resolve beside the includer)."""
    folder = work / "headers"
    folder.mkdir(parents=True, exist_ok=True)
    for path in PPU.glob("*.h"):
        shutil.copyfile(path, folder / path.name)
    mutated(PPU / header, replacements, folder / header)
    return folder


# ---- self-test ------------------------------------------------------------------------------------------------------

def selftest(work, ppu_dir=PPU, languages=("c++", "c")):
    work.mkdir(parents=True, exist_ok=True)
    lines = []
    for language in languages:
        exe = work / ("selftest_" + language.replace("+", "x"))
        standard = "-std=gnu++20" if language == "c++" else "-std=gnu17"
        run([args.cxx, "-x", language, standard] + FLAGS + includes(ppu_dir, []) + [HERE / "selftest_host.cpp", "-lm", "-o", exe])
        result = run([exe, args.rounds], check=False)
        lines.append("%s: %s" % (language, result.stdout.strip().split("\n")[-1]))
        if result.returncode:
            return False, "\n".join(lines + result.stdout.split("\n")[:12])
    return True, "\n".join(lines)


# ---- differential test of lifted functions ---------------------------------------------------------------------------

def unit_index(folder):
    found = {}
    for path in sorted(Path(folder).glob("ppu_recomp_*.cpp")):
        with open(path, errors="surrogateescape") as handle:
            for line in handle:
                match = FUNCTION.match(line)
                if match:
                    found.setdefault(match.group(1), path.name)
    return found


def link_sources(lift, names, folder):
    """The units that hold the wanted functions, and the headers, as links: the pass reads only those."""
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    for path in Path(lift).iterdir():
        if path.suffix == ".h" or path.name in names:
            (folder / path.name).symlink_to(path.resolve())


def extract(folder, unit, addresses):
    lines = (folder / unit).read_text(errors="surrogateescape").split("\n")
    first = next(i for i, l in enumerate(lines) if FUNCTION.match(l))
    body = ["\n".join(lines[:first])]
    for address in addresses:
        start = next(i for i, l in enumerate(lines) if l.startswith("void func_%s(ppu_context* ctx) {" % address))
        end = next(i for i in range(start, len(lines)) if lines[i] == "}")
        body.append("\n".join(lines[start:end + 1]))
    return "\n".join(body) + "\n"


def build_side(work, folder, wanted, ppu_dir, mode):
    work.mkdir(parents=True, exist_ok=True)
    flags = ["-std=gnu++20"] + FLAGS + includes(ppu_dir, ["-I", folder, "-I", ENGINE / "include"])
    objects = []
    for unit, addresses in sorted(wanted.items()):
        source = work / ("hot_" + unit)
        source.write_text(extract(folder, unit, addresses), errors="surrogateescape")
        objects.append(source.with_suffix(".o"))
        run([args.cxx] + flags + ["-c", source, "-o", objects[-1]])
    symbols = run(["nm"] + objects).stdout.split("\n")
    pattern = re.compile(r"_Z\d+func_([0-9A-F]{8})P11ppu_context")
    defined, undefined = set(), set()
    for line in symbols:
        match = pattern.search(line)
        if match:
            (undefined if " U " in line else defined).add(match.group(1))
    stubs = ['#include "ppu_recomp.h"', 'extern "C" void vd_stub_effect(ppu_context*, uint32_t);']
    for address in sorted(undefined - defined):
        body = "ctx->vscr ^= 0x10000u;" if address == VSCR_FLIP_STUB else "vd_stub_effect(ctx, 0x%su);" % address
        stubs.append("void func_%s(ppu_context* ctx) { %s }" % (address, body))
    (work / "stubs.cpp").write_text("\n".join(stubs) + "\n")
    table = ["void func_%s(ppu_context*);" % a for addresses in wanted.values() for a in addresses]
    (work / "declarations.inc").write_text("\n".join(table) + "\n")
    (work / "table.inc").write_text("".join("{0x%s, func_%s},\n" % (a, a)
                                          for addresses in wanted.values() for a in addresses))
    for name, source in (("stubs", work / "stubs.cpp"), ("harness", HERE / "lifted_diff.cpp")):
        objects.append(work / (name + ".o"))
        run([args.cxx] + flags + ["-I", work, "-c", source, "-o", objects[-1]])
    exe = work / "lifted_diff"
    run([args.cxx] + FLAGS + objects + ["-lm", "-o", exe])
    return exe


def differential(work, lift, addresses, calls, mode=1, ppu_dir=PPU, pass_script=PASS):
    index = unit_index(lift)
    missing = [a for a in addresses if a not in index]
    if missing:
        raise RuntimeError("not found in the lift: " + " ".join(missing))
    wanted = {}
    for address in addresses:
        wanted.setdefault(index[address], []).append(address)
    source, rewritten = work / "src", work / "rewritten"
    link_sources(lift, set(wanted), source)
    shutil.rmtree(rewritten, ignore_errors=True)
    run([sys.executable, pass_script, source, rewritten, "--mode", mode])
    left_out = work / "left_out.txt"
    old = run([build_side(work / "old", source, wanted, PPU, 0), calls, 1, left_out]).stdout.split("\n")
    result = run([build_side(work / "new", rewritten, wanted, ppu_dir, mode), calls, 1, left_out, "replay"], check=False)
    new = result.stdout.split("\n")
    differ = [(a, b) for a, b in zip(old, new) if a != b]
    ok = not result.returncode and len(old) == len(new) and not differ
    text = "mode %d: %d functions, %d calls each: %d digests differ%s" % (
        mode, len(addresses), calls, len(differ), "".join(" %s" % a.split()[0] for a, _ in differ[:8]))
    returned = {line.split()[0]: int(line.split()[2]) for line in old if len(line.split()) == 3}
    named = ["%s=%d" % (a, returned[a]) for a in NAMED_FUNCTIONS if a in returned]
    text += ("; calls that returned: " + " ".join(named)) if named else ""
    silent = [a for a, n in returned.items() if not n]
    if silent:
        ok = False
        text += "; never returned: " + " ".join(silent)
    if result.returncode:
        text += "; exit %d %s" % (result.returncode, result.stderr[-800:])
    if mode == 2:
        counted = [l for l in result.stderr.split("\n") if l.startswith("[ppu-cg] vmx checked")]
        faults = [l for l in result.stderr.split("\n") if "fault" in l or "differs in" in l]
        final = counted[-1] if counted else "no report line"
        text += "\n  %s" % final + "".join("\n  " + f for f in faults[:4])
        ok = ok and bool(counted) and "differ 0;" in final and final.endswith("bad 0") and not faults
    return ok, text


def sample_addresses():
    return [m.group(1) for m in map(FUNCTION.match, (HERE / "samples" / "ppu_recomp_900.cpp").read_text().split("\n")) if m]


def samples(work, mode=1, ppu_dir=PPU, pass_script=PASS):
    lift = work / "lift"
    shutil.rmtree(lift, ignore_errors=True)
    lift.mkdir(parents=True)
    shutil.copyfile(HERE / "samples" / "ppu_recomp_900.cpp", lift / "ppu_recomp_900.cpp")
    for header in Path(args.lift).glob("*.h"):
        shutil.copyfile(header, lift / header.name)
    return differential(work, lift, sample_addresses(), args.sample_calls, mode, ppu_dir, pass_script)


def lifted_addresses():
    listed = [l.split()[0] for l in (HERE / "lifted_functions.txt").read_text().split("\n") if l.strip()]
    return NAMED_FUNCTIONS + [a for a in listed if a not in NAMED_FUNCTIONS]


# ---- two threads ----------------------------------------------------------------------------------------------------

def loader_stores():
    text = (ENGINE / "runtime" / "ppu" / "ppu_loader.cpp").read_text(errors="replace")
    pieces = []
    for name in ("ppu_store_coh_notify", "ppu_store_pm_recheck"):
        start = text.index('extern "C" void %s(' % name)
        pieces.append(text[start:text.index("\n}\n", start) + 3])
    return 'extern "C" unsigned char* const g_spu_coh_bitmap;\n' + "\n".join(pieces)


def threads(work, lift, ppu_dir=PPU):
    work.mkdir(parents=True, exist_ok=True)
    (work / "loader_stores.inc").write_text(loader_stores())
    spu = ENGINE / "runtime" / "spu"
    clang = str(args.cxx).replace("clang++", "clang")
    run([clang, "-std=gnu17"] + FLAGS + ["-I", ENGINE / "include", "-I", spu, "-I", PPU, "-c", spu / "spu_coherency.c",
                                          "-o", work / "coherency.o"])
    run([args.cxx, "-std=gnu++20"] + FLAGS + includes(ppu_dir, ["-I", lift, "-I", ENGINE / "include", "-I", spu, "-I", work])
        + ["-c", HERE / "two_thread.cpp", "-o", work / "two_thread.o"])
    run([args.cxx] + FLAGS + [work / "two_thread.o", work / "coherency.o", "-ldl", "-o", work / "two_thread"])
    result = run([work / "two_thread", args.thread_rounds], check=False)
    return result.returncode == 0, (result.stdout + result.stderr).strip()[-600:]


# ---- planted faults -------------------------------------------------------------------------------------------------

def pass_mutant(work, replacements):
    return mutated(PASS, replacements, work / "ppu_codegen_post.py")


def neon_mutant(work, after, old, new):
    """Mutate the first occurrence of old that follows the text `after` in ppu_vmx_neon.h."""
    text = (PPU / "ppu_vmx_neon.h").read_text()
    start = text.index(after)
    at = text.index(old, start)
    block = text[start:at + len(old)]
    return header_dir(work, "ppu_vmx_neon.h", [(block, block[:-len(old)] + new)])


def mutants(work):
    def vrefp_canonical(w):
        return samples(w, pass_script=pass_mutant(w, [(
            "(CN if both_canonical else 0)", '(CN if both_canonical or op == "vrefp" else 0)')]))

    def quiet_swapped(w):
        folder = neon_mutant(w, "VMX_INL void vmx_vaddfp_cg", "vmxn_u(vaddq_f32(vmxn_f(x), vmxn_f(y)));\n    if (!(fa & fb & VMXN_CN))",
                             "vmxn_u((fa & fb & VMXN_QN) ? vaddq_f32(vmxn_f(y), vmxn_f(x)) : vaddq_f32(vmxn_f(x), vmxn_f(y)));\n"
                             "    if (!(fa & fb & VMXN_QN))")
        return selftest(w, folder, ("c++",))

    def facts_over_call(w):
        return samples(w, pass_script=pass_mutant(w, [
            ("        if line.call:\n            vectors.forget()\n", ""),
            ("RE_VECTOR_NAME.search(code) or line.call or", "RE_VECTOR_NAME.search(code) or")]))

    def no_fix(w):
        folder = neon_mutant(w, "VMX_INL void vmx_vnmsubfp_cg", "vmxn_flush(vmxn_fix(r), keep)", "vmxn_flush(r, keep)")
        return selftest(w, folder, ("c++",))

    def halfword_shift(w):
        return samples(w, pass_script=pass_mutant(w, [("int(shift) % 4 == 0", "int(shift) % 2 == 0")]))

    def facts_over_label(w):
        return samples(w, pass_script=pass_mutant(w, [("line.preprocessor or line.label or", "line.preprocessor or")]))

    def no_recheck(w):
        folder = header_dir(w, "ppu_codegen.h", [(
            "0)) ppu_sr_recheck(lo, offsets, count);", "0) && !count) ppu_sr_recheck(lo, offsets, count);")])
        return threads(w, args.lift, folder)

    def first_page(w):
        folder = header_dir(w, "ppu_codegen.h", [
            ("return vm_pm_fast(lo) && vm_pm_fast(lo + len - 1u);", "return vm_pm_fast(lo);"),
            ("!vm_pm_fast(lo) | !vm_pm_fast(lo + len - 1u)", "!vm_pm_fast(lo)")])
        return threads(w, args.lift, folder)

    def store_after_load(w):
        swap = ('    for k in range(len(out) - 1):\n'
                '        if "ppu_sr_st64(&_mm, _cg_s, r1 + -0x20" in out[k] and "vm_read64(r1 + -0x20)" in out[k + 1]:\n'
                '            out[k], out[k + 1] = out[k + 1], out[k]\n'
                '    result = "\\n".join(out)\n')
        return samples(w, pass_script=pass_mutant(w, [('    result = "\\n".join(out)\n', swap),
                                                      ("    if undo(result) != text:", "    if False:")]))

    planted = [("vrefp result marked CN when the input is not", vrefp_canonical),
               ("vmxn_nan2 skipped for QN inputs with the operands swapped", quiet_swapped),
               ("facts kept across a call that changes VSCR[NJ]", facts_over_call),
               ("vnmsubfp without vmxn_fix", no_fix),
               ("vsldoi by 2 keeps FL", halfword_shift),
               ("facts kept across a label", facts_over_label),
               ("ppu_sr_end without the re-check", no_recheck),
               ("only the first page tested", first_page),
               ("a store moved past a load of the same address", store_after_load)]
    lines, all_caught = [], True
    for number, (name, test) in enumerate(planted, 1):
        passed, detail = test(work / ("m%d" % number))
        all_caught &= not passed
        lines.append("%d %s: %s\n    %s" % (number, name, "NOT CAUGHT" if passed else "caught",
                                            detail.replace("\n", "\n    ")[:420]))
    return all_caught, "\n".join(lines)


def main():
    global args
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--lift", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--only", nargs="*", choices=STEPS, default=list(STEPS))
    parser.add_argument("--calls", type=int, default=600)
    parser.add_argument("--sample-calls", type=int, default=4000)
    parser.add_argument("--rounds", type=int, default=20000)
    parser.add_argument("--thread-rounds", type=int, default=20000)
    args = parser.parse_args()
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)

    def both_modes(function):
        first, second = function(1), function(2)
        return first[0] and second[0], first[1] + "\n" + second[1]

    steps = {
        "selftest": lambda: selftest(out / "selftest"),
        "pass": lambda: (lambda r: (r.returncode == 0, (r.stdout + r.stderr).strip()[-900:]))(
            run([sys.executable, HERE / "test_pass.py"], check=False)),
        "samples": lambda: both_modes(lambda mode: samples(out / ("samples%d" % mode), mode)),
        "lifted": lambda: both_modes(lambda mode: differential(out / ("lifted%d" % mode), args.lift, lifted_addresses(),
                                                               args.calls, mode)),
        "threads": lambda: threads(out / "threads", args.lift),
        "mutants": lambda: mutants(out / "mutants"),
    }
    failed = []
    for name in args.only:
        try:
            ok, detail = steps[name]()
        except RuntimeError as error:
            ok, detail = False, str(error)[-3000:]
        print("== %s: %s\n%s" % (name, "PASS" if ok else "FAIL", detail), flush=True)
        if not ok:
            failed.append(name)
    print("failed: %s" % (", ".join(failed) or "none"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
