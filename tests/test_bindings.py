"""tools/bindings.py: bindings files checked without a play program (docs/input.md)."""

from contextlib import redirect_stderr, redirect_stdout
import io
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import bindings  # noqa: E402

CC = shutil.which(os.environ.get("CC", "clang" if os.name == "nt" else "cc"))


def quiet_main(*argv):
    with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
        return bindings.main([str(a) for a in argv])


@unittest.skipUnless(CC, "no C compiler")
class Bindings(unittest.TestCase):
    def test_caret_aliases_print_one_grave_binding(self):
        with tempfile.TemporaryDirectory(prefix="kr-bindings-test-") as tmp:
            path = Path(tmp, "controls.txt")
            path.write_text("a = key:J key:^ key:Caret key:Grave pad:south\n", encoding="ascii")
            status, out, error = bindings.check([path], CC)
            self.assertEqual((status, error), (0, ""))
            self.assertEqual(out.splitlines()[0], "a = key:J key:Grave pad:south")

    def test_files_in_order_over_the_built_in_table(self):
        with tempfile.TemporaryDirectory(prefix="kr-bindings-test-") as tmp:
            first, second = Path(tmp, "first.txt"), Path(tmp, "second.txt")
            first.write_text("a = key:LShift\nb =\nmouse-steer = wheel\n", encoding="ascii")
            second.write_text("# later files win\nb = mouse:wheel-up\nmouse-turn = 30\n", encoding="ascii")
            status, out, err = bindings.check([first, second], CC)
            self.assertEqual((status, err), (0, ""))
            lines = out.splitlines()
            self.assertEqual(lines[:3], ["a = key:LShift", "b = mouse:wheel-up", "x = key:U pad:west"])
            self.assertIn("mouse-steer = wheel", lines)
            self.assertIn("mouse-turn = 30", lines)
            self.assertIn("start = key:Enter pad:start", lines)         # untouched lines are the built-in ones
            # What is printed is itself a bindings file, and reads back to the same table.
            printed = Path(tmp, "printed.txt")
            printed.write_text(out, encoding="ascii")
            self.assertEqual(bindings.check([printed], CC), (0, out, ""))
            self.assertEqual(quiet_main(first, "--cc", CC), 0)

    def test_a_wrong_file_is_named_with_its_line(self):
        with tempfile.TemporaryDirectory(prefix="kr-bindings-test-") as tmp:
            good, wrong = Path(tmp, "good.txt"), Path(tmp, "wrong.txt")
            good.write_text("a = key:LShift\n", encoding="ascii")
            wrong.write_text("b = key:K\n\ny = key:F11\n", encoding="ascii")
            status, out, err = bindings.check([good, wrong], CC)
            self.assertEqual((status, out), (1, ""))
            self.assertRegex(err, r"wrong\.txt:3: the window keeps this key for itself: \"key:F11\"")
            self.assertEqual(quiet_main(good, wrong, "--cc", CC), 1)

    def test_no_files_prints_the_built_in_table(self):
        status, out, err = bindings.check([], CC)
        self.assertEqual((status, err), (0, ""))
        self.assertTrue(out.startswith("a = key:J key:Space pad:south\n"))
        self.assertIn("\nmouse-steer = off\n", out)


if __name__ == "__main__":
    unittest.main()
