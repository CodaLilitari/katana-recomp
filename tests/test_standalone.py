"""Native-only build invariants. No game or toolchain required."""

from argparse import Namespace
from contextlib import redirect_stderr, redirect_stdout
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import headless  # noqa: E402
import play  # noqa: E402
import standalone  # noqa: E402


class NativeBuild(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="native build ")
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name).resolve()
        self.table = self.folder / "callbacks.csv"
        self.table.write_text("address,function\n8c100002,tick\n0X8C100000,entry\n", encoding="ascii")
        self.game = self.folder / "game.c"
        self.game.write_bytes(b"void entry(void) {}\n")
        self.args = Namespace(standalone=True, native=[self.game], overrides=[self.table], binary=None, waits=[])

    def test_sorted_identifiers_only(self):
        flags, code, parts = headless.inputs(self.args, self.folder, self.fail)
        self.assertEqual([], code)
        self.assertIn("-DKR_STANDALONE", flags)
        self.assertIn("-DKR_FRAME_CLOCK", flags)
        self.assertTrue(any(str(f).startswith("-DKR_NATIVE_REVISION=") for f in flags))
        names = {p.name for p in parts}
        self.assertLessEqual({"kr_core.c", "kr_bindings.c", "kr_frame.c"}, names)
        self.assertTrue(names.isdisjoint({"kr_aica.c", "kr_bios.c", "kr_dev.c"}))
        self.assertFalse((self.folder / "generated").exists())
        self.assertEqual((self.folder / "kr_bindings.inc").read_text(encoding="ascii"),
                         "KR_BIND(0x8c100000u, entry)\nKR_BIND(0x8c100002u, tick)\n")

    def test_binding_errors_stop_before_writing_anything(self):
        for rows in ("", "0,no", "00000000,zero", "8c000001,odd", "8c100002,other",
                     "8c100004,9", "8c100004,name()", "8c100004,fn,extra", "8c100004"):
            bad = self.folder / "bad.csv"
            bad.write_text("address,function\n" + rows, encoding="ascii")
            self.args.overrides = [bad] if not rows else [self.table, bad]
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                standalone.prepare(self.args, self.folder)
        for key, value in (("binary", self.game), ("waits", [self.table]), ("overrides", []), ("native", [])):
            with self.subTest(key=key), self.assertRaises(ValueError):
                standalone.prepare(Namespace(**(vars(self.args) | {"overrides": [self.table], key: value})), self.folder)
        self.assertFalse((self.folder / "kr_bindings.inc").exists())

    def test_peer_revision_does_not_depend_on_checkout(self):
        entries = standalone.bindings([self.table])
        other = self.folder / "other.c"
        other.write_bytes(b"some code\n")
        rev = standalone.revision(entries, [other, self.game])
        other.write_bytes(b"some code\r\n")
        self.assertEqual(rev, standalone.revision(entries, [self.game, other]))
        self.assertNotEqual(rev, standalone.revision([(0x8c100000, "other")], [other, self.game]))
        other.write_bytes(b"different code\n")
        self.assertNotEqual(rev, standalone.revision(entries, [other, self.game]))

    def test_front_ends_have_mutually_exclusive_inputs(self):
        with redirect_stderr(io.StringIO()), patch.dict(os.environ, {}, clear=True):
            for front in (headless, play):
                for args in ([], [str(self.game), "--standalone"]):
                    with self.subTest(front=front, args=args), self.assertRaises(SystemExit):
                        front.main(args)
            with self.assertRaises(SystemExit):
                headless.main(["--standalone"])

    def test_windows_subsystem_depends_on_the_compiler_target(self):
        for target, linker_option in (("x86_64-pc-windows-msvc", "/entry:mainCRTStartup"),
                                      ("x86_64-w64-mingw32", "-mwindows")):
            with patch("subprocess.run") as run:
                run.return_value.stdout = target + "\n"
                self.assertIn(linker_option, play.gui_flags("cc", self.folder, {}))
                self.assertEqual(run.call_args.args[0], ["cc", "-dumpmachine"])

    def test_real_command_lines_never_start_a_translator(self):
        options = ["--standalone", "-j", "1", "--scratch", str(self.folder), "--overrides", str(self.table),
                   "--native", str(self.game), "--cc", "cc"]
        disc = self.folder / "test.CHD"
        disc.touch()
        for front, extra in ((headless, ["--disc", str(disc)]), (play, [])):
            calls = []

            def record(cmd, **kwargs):
                calls.append((list(map(str, cmd)), kwargs["env"]))
                return subprocess.CompletedProcess(cmd, 0)

            with self.subTest(front=front), patch.dict(os.environ, {}, clear=True), \
                    patch("shutil.which", side_effect=lambda name: name), patch("subprocess.run", side_effect=record), \
                    patch.object(play, "sdl_flags", return_value=([], [], None)), redirect_stdout(io.StringIO()):
                self.assertEqual(front.main(options + extra), 0)
                self.assertTrue(calls)
                self.assertFalse(any("recompile.py" in arg for cmd, _ in calls for arg in cmd))
                units = [cmd for cmd, _ in calls if "-c" in cmd]
                self.assertTrue(any(str(self.game) in cmd for cmd in units))
                self.assertTrue(all("-DKR_STANDALONE" in cmd for cmd in units))
                if front is headless:
                    cmd, env = calls[-1]
                    self.assertEqual(len(cmd), 1)
                    self.assertEqual(env["KR_DISC"], str(disc))


if __name__ == "__main__":
    unittest.main()
