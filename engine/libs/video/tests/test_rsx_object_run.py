"""PS3_RSX_OBJECT_RUN's host test: test_rsx_object_run.c passes against rsx_object_run.h and fails against each
planted bug. Exit 0 when both hold."""
import pathlib
import subprocess
import sys
import tempfile

TESTS = pathlib.Path(__file__).resolve().parent
VIDEO = TESTS.parent
HEADER = "rsx_object_run.h"
FLAGS = ["-O1", "-g", "-std=gnu17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all"]
PLANTED = [
    ("a stream register is left out of the mesh key",
     "method <= 0x16BCu; method += 4u", "method <= 0x16B8u; method += 4u"),
    ("the batch words are left out of the key",
     "batch_hash = objrun_mix(batch_hash, objrun_word(be_words, at + i));", "(void)i;"),
    ("the stencil header is accepted as simple",
     "header == OBJRUN_HEADER_ATTR0_FMT || objrun_is_stream(header)) {",
     "header == OBJRUN_HEADER_ATTR0_FMT || header == 0x00040330u || objrun_is_stream(header)) {"),
    ("a run reads past put",
     "if (count >= n_words - at) return OBJRUN_LIMIT;\n        for", "for"),
    ("a run crosses the page or block end",
     "if (n_words - at < 2u) return OBJRUN_LIMIT;\n    if (objrun_word(be_words, at + 1u) != 0u)",
     "if (objrun_word(be_words, at + 1u) != 0u)"),
    ("the entry check is skipped", "if (!state_ok) return OBJRUN_STATE;", "(void)state_ok;"),
    ("the table has a quarter of the sets", "#define OBJRUN_TABLE_SETS       4096u",
     "#define OBJRUN_TABLE_SETS       1024u"),
    ("an evicted mesh is named never seen", "objrun_filter_add(table->stored, OBJRUN_STORED_BITS, key);\n}", "}"),
    ("the vertex entry is not compared", "left->vertex_entry == right->vertex_entry &&", ""),
    ("the vertex signature is not compared", "&& left->signature == right->signature", ""),
    ("a gap does not end the run", "tally->counts.gaps++;\n        objrun_close(tally, OBJRUN_METHOD);",
     "tally->counts.gaps++;"),
]


def run(header_text, folder):
    (folder / HEADER).write_text(header_text)
    binary = folder / "test_rsx_object_run"
    build = subprocess.run(["gcc"] + FLAGS + [f"-I{folder}", f"-I{VIDEO}", str(TESTS / "test_rsx_object_run.c"),
                                              "-o", str(binary)], capture_output=True, text=True)
    if build.returncode:
        return None, build.stderr
    result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=300)
    return result.returncode, result.stdout + result.stderr


def main():
    text = (VIDEO / HEADER).read_text()
    failed = 0
    with tempfile.TemporaryDirectory() as name:
        folder = pathlib.Path(name)
        code, output = run(text, folder)
        print(output.strip() if code == 0 else output[:3000])
        failed += code != 0
        for title, old, new in PLANTED:
            if text.count(old) != 1:
                print(f"planted bug not applicable: {title}")
                failed += 1
                continue
            code, output = run(text.replace(old, new), folder)
            caught = code not in (0, None)
            print(f"planted bug {'caught' if caught else 'NOT CAUGHT'}: {title}")
            if code is None:
                print(output[:2000])
            failed += not caught
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
