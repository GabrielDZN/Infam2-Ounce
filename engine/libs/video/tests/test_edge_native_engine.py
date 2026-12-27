#!/usr/bin/env python3
"""Build and run test_edge_native_engine.c on Linux: the real draw engine and Edge item table, a fake mesh store, the stub backend
(--real-store: the store of spu_edge_mesh.inc instead).

    python3 -I test_edge_native_engine.py [--sanitize] [--mutations] [--out <dir>]

--mutations builds each planted bug and fails if the test passes with one (EDGE_NATIVE_ENGINE_MUTATION=n builds one alone). The
acquire loads of the command walker cannot be tested on x86. Exit 0 = every check passed (with --mutations: every bug was caught)."""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

INCLUDES = ["include", "libs/system", "libs/filesystem", "libs/input", "libs/audio", "libs/video", "libs/network", "libs/spurs", "libs/sync",
            "libs/codec", "libs/font", "libs/misc", "runtime/spu", "runtime/platform", "runtime", "runtime/memory", "runtime/diag",
            "runtime/ppu", "libs/video/tests"]
OTHER_SOURCES = ["rsx_dispatch.c", "rsx_vertex_compact.c", "rsx_vertex_fetch.c", "rsx_texture_layout.c", "rsx_fp_decompiler.c",
                 "rsx_vp_decompiler.c", "rsx_button_icons.c", "rsx_wtrack.c", "rsx_split.c", "rsx_hash_epoch.c", "hz_occl.c",
                 "rsx_shadow_list.c", "rsx_job204_handoff.c"]
ENGINE, NATIVE, NATIVE_IDX = "rsx_draw_engine.c", "rsx_edge_native.inc", "rsx_edge_native_idx.inc"
ENGINE_FILES = [ENGINE, NATIVE, NATIVE_IDX, "rsx_edge_idx.inc"]
SANITIZER_FLAGS = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

MUTATIONS = {
    1: ("a failed view goes on to the item table",
        [(NATIVE, "{ eng_en_lost(); return 1; }", "{ return 0; }")]),
    2: ("attributes match an item only at ea0",
        [(NATIVE, "if (eng_en_item_holds(eaF)) {", "if (eng_en_item_holds(eaF) && s_en.item.ea0 == eaF) {")]),
    3: ("an old item inside the native range is made real",
        [(ENGINE, "        if (!native) {\n            if (eaF >= s_eg.hi",
          "        if (native) { spu_egpu_item old; if (spu_egpu_find((u32)(eaF + bytes - 1u), &old)) eng_egpu_mat(&old); }\n"
          "        if (!native) {\n            if (eaF >= s_eg.hi")]),
    4: ("the index hold is released before the list is read",
        [(NATIVE_IDX, "s_en.list_open = 1;", "s_en.list_open = 1; spu_emesh_index_release(hold);")]),
    5: ("the age test is left out",
        [(ENGINE, "if (take && !spu_egpu_gpu_ok(&it)) {", "if (take && !native && !spu_egpu_gpu_ok(&it)) {")]),
    6: ("a count above the list's is claimed",
        [(NATIVE_IDX, "dc.idx[0].count <= listed &&", ""), (NATIVE_IDX, "if (count > view.count) {", "if (0) {")]),
    7: ("a first index other than 0 is claimed",
        [(NATIVE_IDX, "!dc.idx[0].first && ", "")]),
    8: ("the draw is not touched when no lifted item is live",
        [(ENGINE, "if (__builtin_expect(eng_en_begin(layout), 0)) s_eg.touch = 1;",
          "if (__builtin_expect(eng_en_begin(layout), 0) && s_eg.hi > s_eg.lo) s_eg.touch = 1;")]),
    9: ("the fallback sends a native item to the lifted materializer",
        [(ENGINE, "for (u32 j = 0; j < n; j++) eng_egpu_mat(&s_eg.it[j]);",
          "for (u32 j = 0; j < n; j++) spu_egpu_materialize(&s_eg.it[j], vm_base + s_eg.it[j].ea0);")]),
    10: ("stamps are looked for at mode 0",
         [(NATIVE, "__ATOMIC_RELAXED) != SPU_EMESH_ON, 1)", "__ATOMIC_RELAXED) == -1, 1)")]),
    11: ("register 0 is looked at only if the program reads it",
         [(NATIVE, "else if (!eng_en_unread_register0(layout, &d)) return 0;", "else return 0;")]),
    12: ("register 0 is looked at without the condition",
         [(NATIVE, "if (!first->type || !first->size) return 0;", "if (!first->type || !first->size) return 0; return 1;")]),
    13: ("every attribute the program reads is scanned",
         [(NATIVE, "    return eng_en_look(&d, base);\n",
           "    int found = 0;\n    for (u32 slot = 0; slot < layout->count; slot++) {\n"
           "        rsx_dsp_get_vertex_attr(&g.rsx, layout->attrs[slot], &d);\n        found |= eng_en_look(&d, base);\n    }\n"
           "    return found;\n")]),
    14: ("an array without a guest span leaves the item as it is",
         [(ENGINE, "if (__builtin_expect(s_en.has, 0)) eng_en_mat_all();", "")]),
    15: ("a span past the item's end leaves it as it is",
         [(ENGINE, "if (off + bytes > it.need) s_eg.span_unfit++;",
           "if (off + bytes > it.need) { s_eg.span_unfit++; if (native) continue; }")]),
    16: ("a lost draw still writes its list",
         [(NATIVE_IDX, "if (s_en.lost) return 1;", "")]),
    17: ("stamps are looked for in check mode",
         [(NATIVE, "__ATOMIC_RELAXED) != SPU_EMESH_ON, 1)", "__ATOMIC_RELAXED) == SPU_EMESH_OFF, 1)")]),
    18: ("the item under a span's end is tested as an index",
         [(ENGINE, "!eng_en_item_holds((u32)(eaF + bytes - 1u)) &&", "eng_en_item_holds((u32)(eaF + bytes - 1u)) < 0 &&")]),
    19: ("a materializer that wrote nothing is believed",
         [(NATIVE, "if (!spu_emesh_materialize_vertices(it, vm_base + it->ea0)) { eng_en_lost(); return; }",
           "spu_emesh_materialize_vertices(it, vm_base + it->ea0);")]),
}


def compile_object(engine, flags, source, target):
    include_flags = [flag for sub in INCLUDES for flag in ("-I", str(engine / sub))]
    subprocess.run(["gcc"] + flags + include_flags + ["-c", str(source), "-o", str(target)], check=True)


def engine_object(engine, flags, out, mutation):
    video = engine / "libs/video"
    if not mutation:
        compile_object(engine, flags, video / ENGINE, out / "engine.o")
        return out / "engine.o"
    copy = out / ("mutation%d" % mutation)
    copy.mkdir(exist_ok=True)
    text = {name: (video / name).read_text() for name in ENGINE_FILES}
    for name, old, new in MUTATIONS[mutation][1]:
        if text[name].count(old) != 1:
            sys.exit("mutation %d: %r is not exactly once in %s" % (mutation, old, name))
        text[name] = text[name].replace(old, new)
    for name, content in text.items():
        (copy / name).write_text(content)
    compile_object(engine, flags, copy / ENGINE, copy / "engine.o")
    return copy / "engine.o"


def run(executable):
    result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=600)
    lines = (result.stdout + result.stderr).splitlines()
    return result, sum(line.startswith("[PASS]") for line in lines), [line for line in lines if line.startswith("[FAIL]")]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--mutations", action="store_true")
    parser.add_argument("--out", default=None)
    parser.add_argument("--real-store", action="store_true")
    arguments = parser.parse_args()
    engine = Path(__file__).resolve().parents[3]
    flags = ["-std=gnu17", "-O1", "-g", "-fno-strict-aliasing", "-ffp-contract=off", "-msse4.1", "-D_GNU_SOURCE", "-w",
             "-DPS3RECOMP_RSX_VULKAN", "-DSPU_USE_DISPATCH_MT", "-DEDGE_NATIVE_REAL_STORE" if arguments.real_store else "-DSPU_EMESH_EXTERNAL_STORE"] + (SANITIZER_FLAGS if arguments.sanitize else [])
    with tempfile.TemporaryDirectory() as scratch:
        out = Path(arguments.out or scratch)
        out.mkdir(parents=True, exist_ok=True)
        extra = out / "extra.c"
        extra.write_text("volatile unsigned g_gcm_xlate_gen = 1;\n")
        sources = [engine / "libs/video/tests/test_edge_native_engine.c", engine / "libs/video/tests/delta_test_stubs.c",
                   engine / "runtime/spu/spu_edge_gpu.c", extra] + [engine / "libs/video" / name for name in OTHER_SOURCES]
        objects = []
        for source in sources:
            objects.append(out / (source.stem + ".o"))
            compile_object(engine, flags, source, objects[-1])

        def build(mutation):
            executable = out / ("test_edge_native_engine%s" % (mutation or ""))
            link_objects = [str(path) for path in objects + [engine_object(engine, flags, out, mutation)]]
            subprocess.run(["gcc"] + flags + link_objects + ["-o", str(executable), "-lm", "-lpthread", "-ldl"], check=True)
            return executable

        if arguments.mutations:
            survived = []
            for number, (name, _) in MUTATIONS.items():
                result, passed, failed = run(build(number))
                caught = result.returncode != 0 or bool(failed)
                print("mutation %2d (%s): %s, exit %d, %d passed, %d failed" %
                      (number, name, "caught" if caught else "NOT CAUGHT", result.returncode, passed, len(failed)))
                if failed:
                    print("    " + failed[0])
                if not caught:
                    survived.append(number)
            print("test_edge_native_engine mutations: %d of %d caught" % (len(MUTATIONS) - len(survived), len(MUTATIONS)))
            sys.exit(1 if survived else 0)
        result, passed, failed = run(build(int(os.environ.get("EDGE_NATIVE_ENGINE_MUTATION", "0"))))
    print("test_edge_native_engine: exit %d, %d passed, %d failed" % (result.returncode, passed, len(failed)))
    for line in failed:
        print("  " + line)
    if result.returncode and not failed:
        print(result.stderr[-4000:])
    sys.exit(1 if result.returncode or failed else 0)


if __name__ == "__main__":
    main()
