"""Disc-free tests of build isolation, compiler arguments and child status."""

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


class HeadlessTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="kr test ")
        self.addCleanup(tmp.cleanup)
        self.parent = Path(tmp.name).resolve()
        self.binary = self.parent / "boot file.bin"
        self.binary.write_bytes(b"\x0b\x00\x09\x00")  # synthetic rts, nop
        self.args = [str(self.binary), "--scratch", str(self.parent)]
        self.calls = []
        self.errors = io.StringIO()

    def simulate(self, command, *, cwd, env, timeout, check=False):
        self.assertGreater(timeout, 0)
        self.calls.append((command, cwd, env, timeout))
        if "--out" in command:
            gen = command[command.index("--out") + 1]
            gen.mkdir()
            (gen / "dispatch.c").touch()
        return subprocess.CompletedProcess(command, 0 if check else 3)

    def invoke(self, *options, run=None, **env):
        with patch.dict(os.environ, env, clear=True), \
                patch("headless.shutil.which", side_effect=lambda name: name), \
                patch("headless.subprocess.run", side_effect=run or self.simulate), \
                redirect_stdout(io.StringIO()), redirect_stderr(self.errors):
            return headless.main([*self.args, *options])

    def test_no_binary_output_mixed_into_build_log(self):
        with self.assertRaises(SystemExit):
            self.invoke(KR_PREVIEW_REQUEST="1", KR_PREVIEW_RGB="01")
        self.assertIn("preview.py capture", self.errors.getvalue())
        self.assertEqual(self.calls, [])

    def test_fresh_builds_no_cleanup_or_execution(self):
        compiler = self.parent / "compiler path" / "clang"
        self.assertEqual(self.invoke("--build-only", "-j", "1", "--cc", str(compiler), CC="other"), 0)
        first = self.calls[0][1]
        self.assertEqual(first.parent, self.parent)
        self.assertIn("-B", self.calls[0][0])
        self.assertEqual(self.calls[-1][0][0], compiler)
        self.assertIn("@objects.rsp", self.calls[-1][0])
        generated = self.calls[1][0]
        runtime = self.calls[2][0]
        self.assertIn("-w", generated)
        self.assertIn("-Werror", runtime)
        for flag in ("-DKR_TRACE", "-ffp-contract=off", "-fno-strict-aliasing"):
            self.assertIn(flag, generated)
            self.assertIn(flag, runtime)
        stale = first / "generated" / "stale.c"
        stale.touch()
        self.calls.clear()
        self.assertEqual(self.invoke("--build-only", CC=str(compiler)), 0)
        self.assertNotEqual(first, self.calls[0][1])
        self.assertNotIn("stale.o", (self.calls[0][1] / "objects.rsp").read_text())
        self.assertTrue(stale.exists())
        self.assertEqual(self.binary.read_bytes(), b"\x0b\x00\x09\x00")

    def test_discard_intermediates_is_limited_to_this_build(self):
        untouched = self.parent / "kr-headless-prior"
        untouched.mkdir()
        keep = untouched / "objects.rsp"
        keep.write_bytes(b"previous")
        for options in (("--build-only",), ()):
            def simulate(command, **kwargs):
                result = self.simulate(command, **kwargs)
                if "@objects.rsp" in command:
                    output = Path(command[command.index("-o") + 1])
                    output.write_bytes(b"runner")
                return result

            self.calls.clear()
            self.assertEqual(self.invoke("--discard-intermediates", *options, run=simulate),
                             0 if options else 3)
            build_dir = self.calls[0][1]
            run_dir = build_dir.parent
            self.assertFalse(build_dir.exists())
            self.assertEqual(run_dir.parent, self.parent)
            exe, = run_dir.iterdir()
            self.assertEqual(exe.read_bytes(), b"runner")
            if not options:
                self.assertEqual(self.calls[-1][0][0], exe)
                self.assertEqual(self.calls[-1][1], run_dir)
            self.assertEqual(keep.read_bytes(), b"previous")
            self.assertTrue(self.binary.exists())

    def test_discard_after_compiler_error(self):
        def fail(command, **kwargs):
            if "@objects.rsp" in command:
                raise subprocess.CalledProcessError(7, command)
            return self.simulate(command, **kwargs)

        self.assertEqual(self.invoke("--discard-intermediates", run=fail), 7)
        self.assertFalse(self.calls[0][1].exists())
        self.assertTrue(self.binary.exists())

    def test_run_uses_load_address_disc_environment_and_deadline(self):
        tracks = self.parent / "data tracks"
        tracks.mkdir()
        (tracks / "disc.toc").touch()
        code = self.invoke("--disc", str(tracks), "--base", "0x8c200000",
                           "--run-timeout", "17", KR_TIMEOUT="12", KR_MAPLE_START="1")
        self.assertEqual(code, 3)
        self.assertIn("0x8c200000", self.calls[0][0])
        command, cwd, env, timeout = self.calls[-1]
        self.assertEqual(command[0].parent, cwd)
        self.assertEqual(command[1:], [self.binary, "0x8c200000"])
        self.assertEqual(env["KR_DISC"], str(tracks))
        self.assertEqual(env["KR_MAPLE_START"], "1")
        self.assertEqual(env["KR_TIMEOUT"], "12")
        self.assertEqual(timeout, 17)

    def test_external_deadline_still_applies_when_guest_timeout_disabled(self):
        for seconds, deadline in (("0", 30), ("60", 70)):
            with self.subTest(seconds=seconds):
                self.assertEqual(self.invoke(KR_TIMEOUT=seconds), 3)
                self.assertEqual(self.calls[-1][-1], deadline)

    def test_refuses_git_directory_and_worktree_marker_before_creating_output(self):
        for name in ("checkout", "worktree"):
            base = self.parent / name
            base.mkdir()
            marker = base / ".git"
            if name == "checkout":
                marker.mkdir()
            else:
                marker.touch()
            scratch = base / "sub" / "build"
            with self.assertRaisesRegex(ValueError, "outside"):
                headless.new_build(scratch)
            self.assertFalse(scratch.parent.exists())
            with patch.object(Path, "resolve", return_value=scratch), self.assertRaises(ValueError):
                headless.new_build(self.parent / "redirected")

    def test_rejects_invalid_limits_and_output_override(self):
        for option in (["--jobs", "5"], ["--jobs", "0"], ["--run-timeout", "0"],
                       ["--per-file", "-1"], ["--out", "."]):
            with self.subTest(option=option), self.assertRaises(SystemExit) as error:
                self.invoke(*option)
            self.assertEqual(error.exception.code, 2)
        self.assertFalse(self.calls)

    def test_child_errors_and_external_timeout(self):
        error = subprocess.CalledProcessError(7, ["compiler", "example.c"])
        self.assertEqual(self.invoke(run=error), 7)
        self.assertIn("example.c", self.errors.getvalue())
        self.assertEqual(self.invoke(run=subprocess.TimeoutExpired(["runner"], 42)), 124)
        self.assertIn("42", self.errors.getvalue())


if __name__ == "__main__":
    unittest.main()
