"""Exercise generation in an isolated folder without using any title data."""
import errno
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "switch/scripts"))
from generate_natives import commands, generate


class NativeGeneration(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.directory = Path(work.name).resolve()
        self.output = self.directory / "result.inc"
        self.tool = self.directory / "fixture.py"
        self.tool.write_text("import sys, pathlib\npathlib.Path(sys.argv[1]).write_bytes(b'checked')\n")
        self.expected = hashlib.sha256(b"checked").hexdigest()

    def run_generator(self):
        generate(self.output, self.expected, [self.tool, None])

    def test_repeat_does_not_replace_header(self):
        self.run_generator()
        self.assertEqual(self.output.read_bytes(), b"checked")
        before = self.output.stat()
        self.run_generator()
        self.assertEqual(before.st_ino, self.output.stat().st_ino)
        self.assertEqual(before.st_mtime_ns, self.output.stat().st_mtime_ns)

    def test_mismatch_and_edits(self):
        with self.assertRaisesRegex(SystemExit, "Unexpected output"):
            generate(self.output, "0" * 64, [self.tool, None])
        self.assertFalse(self.output.exists())
        self.output.write_bytes(b"edited")
        with self.assertRaisesRegex(SystemExit, "Refusing to overwrite"):
            self.run_generator()
        self.assertEqual(self.output.read_bytes(), b"edited")
        self.assertFalse(list(self.directory.glob(".switch-native-*")))

    def test_symlink(self):
        self.output.symlink_to(self.tool)
        with self.assertRaisesRegex(SystemExit, "symlink"):
            self.run_generator()

    def test_missing_lift(self):
        source = self.directory / "missing/spu_recomp.c"
        with self.assertRaisesRegex(SystemExit, "Missing input"):
            generate(self.output, self.expected, [self.tool, None, source])
        self.assertFalse(self.output.exists())

    def test_filesystem_without_links(self):
        with patch("os.link", side_effect=OSError(errno.EOPNOTSUPP, "no hard links")):
            self.run_generator()     # a Windows folder shared with Docker: written without a link
            written = self.output.read_bytes()
            self.run_generator()     # there already and the same: left alone
            self.assertEqual(self.output.read_bytes(), written)
            self.output.write_bytes(b"edited")
            with self.assertRaisesRegex(SystemExit, "Refusing to overwrite"):
                self.run_generator()
        self.assertEqual(self.output.read_bytes(), b"edited")

    @unittest.skipUnless((root / ".git").exists(), "Git checkout required")
    def test_outputs_are_private(self):
        paths = [str(p.relative_to(root)) for p, _, _ in commands(root, self.directory)]
        self.assertIn("natives/spu/job204_skip_iter.inc", paths)
        self.assertEqual(len(paths), len(set(paths)))
        self.assertFalse(subprocess.check_output(["git", "ls-files", "--", *paths], cwd=root))
        ignored = subprocess.check_output(["git", "check-ignore", "--", *paths], cwd=root, text=True)
        self.assertCountEqual(ignored.splitlines(), paths)


if __name__ == "__main__":
    unittest.main()
