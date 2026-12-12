"""Output-path checks for the standalone analysis commands. No retail inputs."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parents[1] / "tools"
REPORTS = (("sh4scan", "--json"), ("hwscan", "--tsv"), ("strxref", "--names"))
PROGRAM = b"\x0b\x00\x09\x00"  # rts, nop


class OutputPaths(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.work = Path(scratch.name)
        self.binary = self.work / "small program.bin"
        self.binary.write_bytes(PROGRAM)

    def invoke(self, tool, *args, error=None):
        before = self.binary.read_bytes()
        result = subprocess.run([sys.executable, "-I", "-B", TOOLS / f"{tool}.py", self.binary, *args],
                                cwd=self.work, capture_output=True, text=True, timeout=15)
        self.assertEqual(self.binary.read_bytes(), before)
        self.assertEqual(result.returncode, 2 if error else 0, result.stderr)
        if error:
            self.assertIn(error, result.stderr)
            self.assertNotIn("Traceback", result.stderr)

    def link(self, path, source):
        try:
            path.hardlink_to(source)
        except OSError as exc:
            self.skipTest(f"hard links unavailable in temporary directory: {exc}")

    def test_reports_cannot_replace_input(self):
        for tool, option in REPORTS:
            with self.subTest(tool=tool):
                self.invoke(tool, option, self.binary.name, error="output points to an input")

    def test_hard_linked_reports_and_names(self):
        alias = self.work / "same-file"
        self.link(alias, self.binary)
        for tool, option in REPORTS:
            with self.subTest(tool=tool):
                self.invoke(tool, option, alias, error="output points to an input")
        names = self.work / "symbols.csv"
        text = "entry,name\n0x8c010000,example\n"
        names.write_text(text, encoding="ascii")
        self.invoke("hwscan", "--names", names, "--tsv", names, error="output points to an input")
        self.assertEqual(names.read_text(encoding="ascii"), text)

    def test_check_every_generated_path_before_writing(self):
        for name in ("funcs.h", "func_000.c", "dispatch.c"):
            with self.subTest(name=name):
                folder = self.work / (name + "-build")
                folder.mkdir()
                self.link(folder / name, self.binary)
                self.invoke("recompile", "--out", folder, error="output points to an input")
                self.assertEqual(list(folder.iterdir()), [folder / name])

    def test_protect_override_csv_and_distinct_generated_files(self):
        overrides = self.work / "dispatch.c"
        text = "address,function\n8c010000,native_example\n"
        overrides.write_text(text, encoding="ascii")
        self.invoke("recompile", "--out", self.work, "--overrides", overrides, error="output points to an input")
        self.assertFalse((self.work / "funcs.h").exists())
        self.link(self.work / "func_000.c", overrides)
        self.invoke("recompile", "--out", self.work, error="two outputs point to the same file")
        self.assertEqual(overrides.read_text(encoding="ascii"), text)

    def test_existing_directory_cannot_leave_partial_sources(self):
        (self.work / "dispatch.c").mkdir()
        self.invoke("recompile", "--out", self.work, error="output is a directory")
        self.assertFalse((self.work / "funcs.h").exists())

    def test_linked_input_and_dangling_link(self):
        alias = self.work / "report.json"
        try:
            alias.symlink_to(self.binary)
        except OSError as exc:
            self.skipTest(f"symbolic links unavailable in temporary directory: {exc}")
        self.invoke("sh4scan", "--json", alias, error="output points to an input")
        destination = self.work / "absent"
        dangling = self.work / "dangling"
        dangling.symlink_to(destination)
        self.invoke("sh4scan", "--json", dangling, error="output is a dangling link")
        self.assertFalse(destination.exists())

    def test_unusable_image_leaves_reports_untouched(self):
        self.binary.write_bytes(b"")
        report = self.work / "existing"
        report.write_bytes(b"keep")
        for tool, option in REPORTS:
            with self.subTest(tool=tool):
                self.invoke(tool, option, report, error="16-bit instruction")
                self.assertEqual(report.read_bytes(), b"keep")
        self.binary.write_bytes(b"\x0b")
        self.invoke("recompile", "--out", self.work / "build", error="16-bit instruction")
        self.assertFalse((self.work / "build").exists())

    def test_unaligned_or_wrapping_load_address(self):
        folder = self.work / "build"
        for value in ("-2", "1", "0x100000000", "0xfffffffe"):
            with self.subTest(value=value):
                self.invoke("recompile", "--base", value, "--out", folder, error="32-bit")
                self.assertFalse(folder.exists())
        self.invoke("sh4scan", "--base", "0xfffffffc")

    def test_invalid_chunk_sizes_create_no_output(self):
        folder = self.work / "build"
        for size in ("0", "-3"):
            self.invoke("recompile", "--per-file", size, "--out", folder, error="must be positive")
            self.assertFalse(folder.exists())

    def test_reports_and_sources_can_be_regenerated(self):
        for tool, option in REPORTS:
            path = self.work / tool
            path.write_bytes(b"previous report")
            self.invoke(tool, option, path)
            self.assertNotEqual(path.read_bytes(), b"previous report")
        folder = self.work / "build"
        self.invoke("recompile", "--out", folder)
        output = folder / "func_000.c"
        expected = output.read_bytes()
        self.assertIn(b"f_8c010000", expected)
        output.write_bytes(b"previous output")
        self.invoke("recompile", "--out", folder)
        self.assertEqual(output.read_bytes(), expected)
