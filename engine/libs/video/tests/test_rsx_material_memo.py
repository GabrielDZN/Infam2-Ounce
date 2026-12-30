"""PS3_RSX_MATERIAL_MEMO's host test: test_rsx_material_memo.c passes against rsx_material_memo.h and fails against
each planted bug. Exit 0 when both hold."""
import pathlib
import subprocess
import sys
import tempfile

TESTS = pathlib.Path(__file__).resolve().parent
VIDEO = TESTS.parent
ENGINE = VIDEO.parent.parent
HEADER = "rsx_material_memo.h"
FLAGS = ["-O1", "-g", "-std=gnu17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
PLANTED = [
    ("the programs are left out of the key", "mm_key_add(key, &in->programs, MM_PROGRAM_WORDS);",
     "{ mm_programs none = { 0 }; mm_key_add(key, &none, MM_PROGRAM_WORDS); }"),
    ("the vertex program's content is left out of the key", "mm_key_add(key, &in->programs, MM_PROGRAM_WORDS);",
     "{ mm_programs some = in->programs; some.vp_hash = 0; mm_key_add(key, &some, MM_PROGRAM_WORDS); }"),
    ("the fragment program's structure is left out of the key", "mm_key_add(key, &in->programs, MM_PROGRAM_WORDS);",
     "{ mm_programs some = in->programs; some.fp_structural = 0; mm_key_add(key, &some, MM_PROGRAM_WORDS); }"),
    ("only the hash of the key is compared", "left->hash == right->hash && left->n_words == right->n_words &&\n"
     "           !memcmp(left->words, right->words, (size_t)left->n_words * sizeof(uint32_t));",
     "left->hash == right->hash;"),
    ("a new program is not told from a new material",
     "return table->materials[key->material % MM_SEEN] == key->material ? MM_MISS_NEW_PROGRAM : MM_MISS_NEW;",
     "return MM_MISS_NEW;"),
    ("one unit's filter register is left out of the key",
     "mm_key_add(key, &in->units[u].offset, 15u);",
     "{ rsx_dsp_texture unit = in->units[u]; unit.filter = 0; mm_key_add(key, &unit.offset, 15u); }"),
    ("the render state is left out of the key",
     "mm_key_add(key, in->rs, (uint32_t)(sizeof *in->rs / sizeof(uint32_t)));", "(void)0;"),
    ("the target set is left out of the key", "mm_key_add(key, in->targets, in->n_targets);", "(void)0;"),
    ("the texture generation is not checked",
     "if (stored->texture_generation != now->texture_generation) return MM_MISS_TEXTURE_GENERATION;", "(void)0;"),
    ("the surface generation is not checked",
     "stored->surface_generation != now->surface_generation || ", ""),
    ("the frame number is not checked", "if (stored->frame != now->frame) return MM_MISS_FRAME;", "(void)0;"),
    ("a unit that samples a depth buffer is stored",
     "if (facts->unit_shares_target) return MM_REFUSED_SHARES_TARGET;", "(void)0;"),
    ("the cube and volume units are left out of the key",
     "mm_key_word(key, in->cube_volume_units);", "(void)0;"),
    ("an unraised use serial is not reported",
     "if (after - before != memo->n_units) return 0;", "if (after == before) return 1;"),
]
INCLUDES = ["include", "libs/video"]


def run(header_text, folder):
    (folder / HEADER).write_text(header_text)
    binary = folder / "test_rsx_material_memo"
    build = subprocess.run(["gcc"] + FLAGS + [f"-I{folder}"] + [f"-I{ENGINE / d}" for d in INCLUDES] +
                           [str(TESTS / "test_rsx_material_memo.c"), "-o", str(binary)], capture_output=True, text=True)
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
