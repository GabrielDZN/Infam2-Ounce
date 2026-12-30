import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


VIDEO = Path(__file__).resolve().parent.parent


class Tex249(unittest.TestCase):
    def test_counters_header_and_backend_accounting(self):
        with tempfile.TemporaryDirectory(prefix="tex249-") as directory:
            binary = Path(directory) / "test_tex249"
            command = [os.environ.get("CC", "cc"), "-std=gnu17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                       "-Wno-unused-function", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                       "-I", str(VIDEO), str(VIDEO / "tests" / "test_tex249.c"), "-o", str(binary)]
            subprocess.run(command, check=True)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertIn("tex249 tests passed", result.stdout)

    def test_every_hook_macro_starts_with_a_branch_on_the_switch(self):
        engine = (VIDEO / "rsx_draw_engine.c").read_text()
        backend_state = (VIDEO / "vk_tex249.inc").read_text()
        header = (VIDEO / "rsx_tex249.h").read_text()
        engine_macros = re.findall(r"#define (T249E_(?:COUNT|OUTCOME|STAGE3_BEGIN|STAGE3_END|TIMED))\b(?:[^\n]*\\\n)*[^\n]*", engine)
        self.assertEqual(sorted(engine_macros), ["T249E_COUNT", "T249E_OUTCOME", "T249E_STAGE3_BEGIN", "T249E_STAGE3_END", "T249E_TIMED"])
        for name in ("T249E_OUTCOME", "T249E_STAGE3_BEGIN", "T249E_STAGE3_END"):
            body = re.search(r"#define %s\b(?:[^\n]*\\\n)*[^\n]*" % name, engine).group(0)
            self.assertIn("__builtin_expect(s_t249.on > 0, 0)", body, name)
        for name in ("T249D_COUNT", "T249D_COUNT_ADD", "T249D_NOTE_DRAW", "T249D_NOTE_SET_WRITTEN", "T249D_LAP", "T249D_EXIT"):
            body = re.search(r"#define %s\b(?:[^\n]*\\\n)*[^\n]*" % name, backend_state).group(0)
            self.assertIn("T249D_ON()", body, name)
        self.assertIn("__builtin_expect(s_t249d.st.on > 0, 0)", backend_state)
        for name in ("TEX249_TIMED", "TEX249_TIMED_BYTES", "TEX249_OPEN", "TEX249_COUNT", "TEX249_COUNT_ADD"):
            body = re.search(r"#define %s\b(?:[^\n]*\\\n)*[^\n]*" % name, header).group(0)
            self.assertIn("__builtin_expect((S).on", body, name)

    def test_the_engine_reads_the_switch_once_with_the_other_fast_path_switches(self):
        fast = (VIDEO / "rsx_draw_fast.inc").read_text()
        backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
        self.assertEqual(fast.count("tex249_init(&s_t249"), 1)
        self.assertEqual(backend.count("vk_t249d_init();"), 1)
        for path in ("rsx_draw_engine.c", "rsx_vulkan_backend.c", "rsx_draw_fast.inc", "vk_tex249.inc", "vk_tex249_draw.inc"):
            self.assertEqual((VIDEO / path).read_text().count("getenv(\"PS3RECOMP_VK_TEXSTATS"), 0, path)


if __name__ == "__main__":
    unittest.main()
