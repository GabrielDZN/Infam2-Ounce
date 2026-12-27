"""Builds and runs test_rsx_shadow_list_draw.c, then plants bugs in the drawing code and requires each to fail.

--root may repeat; earlier roots shadow later ones. --recordings is a directory of job 204 recordings (*.jrec)."""
import argparse
import pathlib
import subprocess
import sys
import tempfile

import test_rsx_shadow_list as recordings

PLANTED = {
    "first instance off by one": (".first_instance = held,", ".first_instance = held + 1,"),
    "polygon offset does not split a group": ("shadow_same_state(&draw, &today)", "(shadow_same_state(&draw, &today) || draw.vertex_format == today.vertex_format)"),
    "rescan state on every split": ("if (object >= end) end =", "end ="),
    "duplicate boundary proof": ("return (shadow_match){.split = true};", "{ hooks->proven(hooks->context, draw, &entry->mesh); return (shadow_match){.split = true}; }"),
    "proof skipped after a mesh changed": ("if (!hooks->proven(hooks->context, draw, &entry->mesh)) return (shadow_match){0};", ""),
    "alternate without proof": ("if (!hooks->proven(", "if (!from_alternate && !hooks->proven("),
    "alternate without key check": ("if (!shadow_mesh_matches(entry, &key))", "if (!entry->used)"),
    "mode guard removed": ("if (!hooks->two_way) return (shadow_match){0};", ""),
    "alternate counted on group refusal": ("++counters->bailed;\n                return;", "++counters->bailed; counters->alternate += alternate_objects;\n                return;"),
    "alternate lost behind a hole": ("hooks->two_way && !shadow_mesh_matches(entry, &key)", "hooks->two_way && entry->used && !shadow_mesh_matches(entry, &key)"),
    "stale mesh entry after a buffer release": ("return (shadow_match){.mesh =", "++((shadow_mesh_entry*)entry)->mesh.vertex_offset; return (shadow_match){.mesh ="),
    "mesh key without the index address": ("key.words[RSX_SHADOW_MAX_STREAMS + 0] = draw->index_address;", ""),
    "registers not sent before a word path draw": ("rsx_shadow_list_registers(list, object, hooks->burst);", ""),
    "buffer change on unsupported backend": ("!hooks->can_rebind || first->stride", "first->stride"),
    "stride change inside one window": ("!hooks->can_rebind || first->stride != entry->mesh.stride", "!hooks->can_rebind"),
    "instancing across chunks": ("return shadow_same_binding(a, b) && a->first_index", "return a->first_index"),
    "last object lost when the group is full": ("while (object < end && held < limit) {", "while (object < end && (held < limit || (limit && (++object, 0)))) {"),
    "events not restored": ("if (rsx_shadow_list_events(list, count, &events)) hooks->events(hooks->context, &events);", "(void)events;"),
    "final registers not sent": ("rsx_shadow_list_registers(list, count, hooks->burst);", ""),
}

EXPECTED = {
    "first instance off by one": "ordered draw mismatch",
    "polygon offset does not split a group": "polygon offset on and off: draw",
    "rescan state on every split": "same state scanned",
    "duplicate boundary proof": "warm objects proven",
    "proof skipped after a mesh changed": "released or changed mesh drawn",
    "alternate without proof": "released or changed mesh drawn",
    "alternate without key check": "three keys for two slots: draw",
    "mode guard removed": "direct lookup crossed into a neighbour",
    "alternate counted on group refusal": "declined paired group counted or not replayed",
    "alternate lost behind a hole": "used a record after failed learn",
    "stale mesh entry after a buffer release": "cold: draw",
    "mesh key without the index address": "same vertices with another index buffer: draw",
    "registers not sent before a word path draw": "cold: draw",
    "buffer change on unsupported backend": "backend cannot change buffers here",
    "stride change inside one window": "wrong command projection",
    "instancing across chunks": "vertex chunks merged as instances",
    "last object lost when the group is full": "small groups:",
    "events not restored": "final events differ",
    "final registers not sent": "final registers differ",
    "lost change": "bound chunks differ",
    "late switch": "bound chunks differ",
    "reset base instance": "ordered draw mismatch",
    "wrong index chunk": "bound chunks differ",
}


def detected(name, result):
    caught = result.returncode == 1 and any(
        line.startswith("FAIL line ") and EXPECTED[name] in line for line in result.stderr.splitlines())
    print(f"planted: {name}: {'caught' if caught else 'NOT CAUGHT'} ({EXPECTED[name]})")
    if not caught:
        print(result.stderr[:250])
    return caught


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", action="append", type=pathlib.Path)
    parser.add_argument("--recordings", type=pathlib.Path)
    parser.add_argument("--sanitize", action="store_true")
    arguments = parser.parse_args()
    roots = arguments.root or [pathlib.Path(__file__).resolve().parents[4]]
    video = pathlib.Path("engine/libs/video")
    includes = [f"-I{root / part}" for root in roots for part in ("engine/include", video)]
    drawing = recordings.find(roots, video / "rsx_shadow_list_plan.inc").read_text()
    with tempfile.TemporaryDirectory() as work:
        work = pathlib.Path(work)
        corpus = []
        if arguments.recordings:
            lists = [recordings.shadow_list(p) for p in sorted(arguments.recordings.glob("*.jrec"))]
            (work / "lists.bin").write_bytes(b"".join(x for x in lists if x))
            corpus = [str(work / "lists.bin")]

        def run(name, source, extra, *, packet=None, rebind=False):
            directory = work / name.replace(" ", "_")
            directory.mkdir()
            (directory / "rsx_shadow_list_plan.inc").write_text(source)
            if packet is not None:
                (directory / "rsx_shadow_packet.inc").write_text(packet)
            binary = directory / "test"
            command = ["gcc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror=unused-function", *extra,
                       f"-I{directory}", *includes,
                       str(recordings.find(roots, video / "tests/test_rsx_shadow_list_draw.c")),
                       str(recordings.find(roots, video / "rsx_shadow_list.c")), "-o", str(binary)]
            subprocess.run(command, check=True)
            return subprocess.run([str(binary), *corpus, *(["spans"] if rebind and corpus else [])],
                                  timeout=600, capture_output=True, text=True)

        sanitize = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if arguments.sanitize else []
        clean = run("clean", drawing, sanitize)
        print(clean.stdout + clean.stderr, end="")
        failed = clean.returncode != 0
        if corpus:
            multi = run("recorded spans", drawing, sanitize, rebind=True)
            print(multi.stdout + multi.stderr, end="")
            failed |= multi.returncode != 0 or "spanning groups 0 " in multi.stdout
        for name, (old, new) in PLANTED.items():
            assert drawing.count(old) == 1, f"planted bug does not apply: {name}"
            broken = drawing.replace(old, new)
            if name.startswith("polygon offset"):
                assert broken.count("end = rsx_shadow_list_group_end(list, object);") == 1
                broken = broken.replace("end = rsx_shadow_list_group_end(list, object);",
                                        "{ (void)rsx_shadow_list_group_end(list, object); end = count; }")
            failed |= not detected(name, run(name, broken, []))
        packet = recordings.find(roots, video / "rsx_shadow_packet.inc").read_text()
        for name, old, new in [
                ("lost change", "if (c && !shadow_same_binding", "if (c && 0 && !shadow_same_binding"),
                ("late switch", ".first_draw = c,", ".first_draw = c+1,"),
                ("reset base instance", ".first_instance = commands[c].first_instance,", ".first_instance = 0,"),
                ("wrong index chunk", ".index_buffer = mesh->index_buffer - 1u,", ".index_buffer = 8,")]:
            assert packet.count(old) == 1, name
            failed |= not detected(name, run(name, drawing, [], packet=packet.replace(old, new)))
        sys.exit(int(failed))


if __name__ == "__main__":
    main()
