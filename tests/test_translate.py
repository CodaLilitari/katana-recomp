"""The build of a program that has the recompiler in it (tools/translate.py). What it translates is tested by tools/test_runtime.py."""

from argparse import Namespace
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / "tools")]
import headless  # noqa: E402
import play  # noqa: E402
import translate  # noqa: E402

DIGEST = "5a" * 32


class Build(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name).resolve()

    def table(self, name, *rows):
        path = self.folder / name
        path.write_text("address,function\n" + "".join(row + "\n" for row in rows), encoding="ascii")
        return path

    def test_what_is_in_c_is_in_the_order_of_addresses(self):
        tables = [self.table("a.csv", "8c012000,later", "8c010100,first"), self.table("b.csv", "8c012000,later")]
        self.assertEqual(list(translate.replaced(tables).items()), [(0x8C010100, "first"), (0x8C012000, "later")])
        for row in ("8c012000,other", "8c012001,odd", "8c012002,no name"):
            with self.subTest(row=row), self.assertRaises(ValueError):
                translate.replaced([*tables, self.table("c.csv", row)])

    def test_nothing_of_the_game_is_given_to_the_compiler(self):
        args = Namespace(waits=[], overrides=[self.table("a.csv", "8c010100,first")], base=0x8C010000, boot_sha256=DIGEST, boot_bytes=1234)
        flags, program, runtime = translate.prepare(args, self.folder)
        self.assertIn("-DKR_TRANSLATES", flags)
        ours = {path.name for path in program if path.parent == self.folder}
        self.assertEqual(ours, {"kr_replaced.c", "kr_boot.c"})
        self.assertEqual({path for path in program if path.parent != self.folder}, set((ROOT / "runtime/translate").glob("*.c")))
        self.assertEqual(set(runtime), set((ROOT / "runtime/src").glob("*.c")))
        boot = (self.folder / "kr_boot.c").read_text(encoding="ascii")
        self.assertIn(", ".join(["0x5a"] * 32), boot)
        self.assertIn("kr_boot_bytes = 1234u, kr_boot_base = 0x8c010000u", boot)
        self.assertIn("{0x8c010100u, first}", (self.folder / "kr_replaced.c").read_text(encoding="ascii"))
        with self.assertRaisesRegex(ValueError, "waits"):
            translate.prepare(Namespace(**{**vars(args), "waits": ["x"]}), self.folder)

    def test_a_runner_needs_an_executable_only_to_run(self):
        done = []
        with patch.object(headless, "build", side_effect=lambda args, *rest, **more: done.append(args) or self.folder / "kr_headless"), \
                redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            self.assertEqual(headless.main(["--translate", "--build-only", "--scratch", str(self.folder), "--cc", sys.executable]), 0)
            self.assertTrue(done[0].translate and not done[0].binary)
            for wrong in (["--translate"], ["--build-only"], ["--translate", "--standalone", "--build-only"]):
                with self.subTest(wrong=wrong), self.assertRaises(SystemExit):
                    headless.main([*wrong, "--scratch", str(self.folder), "--cc", sys.executable])
        self.assertEqual(len(done), 1)

    def test_a_player_has_to_know_its_disc(self):
        done = []
        with patch.object(play, "build", side_effect=lambda args, *rest, **more: done.append(args) or self.folder / "kr_play"), \
                redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            command = ["--translate", "--scratch", str(self.folder), "--cc", sys.executable]
            self.assertEqual(play.main([*command, "--boot-sha256", DIGEST, "--boot-bytes", "1234"]), 0)
            self.assertEqual((done[0].boot_sha256, done[0].boot_bytes), (DIGEST, 1234))
            for wrong in ([], ["--boot-sha256", DIGEST], ["--boot-bytes", "1234"], ["--boot-sha256", DIGEST[:-1], "--boot-bytes", "1234"],
                          ["--boot-sha256", DIGEST, "--boot-bytes", "0"], ["--boot-sha256", DIGEST, "--boot-bytes", "1234", "--standalone"]):
                with self.subTest(wrong=wrong), self.assertRaises(SystemExit):
                    play.main([*command, *wrong])
        self.assertEqual(len(done), 1)


if __name__ == "__main__":
    unittest.main()
