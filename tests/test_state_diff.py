"""tools/state_diff.py: two save states compared part by part (docs/state.md)."""

from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import state_diff  # noqa: E402

CONTEXT_BYTES = 89 * 4


def snapshot(parts):
    """A snapshot in kr_state.c's format: the context, then the parts as given."""
    out = bytearray(b"KRSTATE1" + struct.pack("<II", 1, len(parts)))
    for name, flags, data in parts:
        encoded = name.encode("ascii")
        out += bytes([len(encoded)]) + encoded + bytes([flags]) + struct.pack("<Q", len(data)) + data
    return bytes(out)


def parts(r5=0, ram=None, host=b"\0" * 8):
    context = bytearray(CONTEXT_BYTES)
    context[5 * 4:6 * 4] = struct.pack("<I", r5)
    return [("cpu", 1, bytes(context)), ("host-block", 2, host), ("ram", 1, ram or bytes(8192))]


def run(first, second, *options):
    with tempfile.TemporaryDirectory(prefix="kr-state-diff-") as tmp:
        a, b = Path(tmp, "a.state"), Path(tmp, "b.state")
        a.write_bytes(first)
        b.write_bytes(second)
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            status = state_diff.main([str(a), str(b), *options])
        return status, out.getvalue(), err.getvalue()


class StateDiff(unittest.TestCase):
    def test_the_same(self):
        status, out, _ = run(snapshot(parts()), snapshot(parts()))
        self.assertEqual((status, out), (0, "the same\n"))

    def test_registers_and_addresses(self):
        ram = bytearray(8192)
        ram[0x100] = 1
        ram[0x110] = 2                          # within the gap: one run
        ram[0x1F00] = 3                         # another run
        status, out, _ = run(snapshot(parts()), snapshot(parts(r5=7, ram=bytes(ram), host=b"\1" + b"\0" * 7)))
        self.assertEqual(status, 1)
        self.assertIn("cpu (GAME): r5: 00000000 00000007", out)
        self.assertIn("host-block (HOST): 1 of 8 bytes differ, in 1 runs", out)
        self.assertIn("ram (GAME): 3 of 8192 bytes differ, in 2 runs", out)
        self.assertIn("8c000100-8c000110 (17 bytes, 2 differ)", out)
        self.assertIn("8c001f00-8c001f00 (1 bytes, 1 differ)", out)

    def test_runs_listed_are_limited(self):
        ram = bytearray(8192)
        for i in range(10):
            ram[i * 512] = 1
        status, out, _ = run(snapshot(parts()), snapshot(parts(ram=bytes(ram))), "--runs", "3")
        self.assertEqual(status, 1)
        self.assertIn("... 7 more runs", out)

    def test_not_comparable(self):
        first = snapshot(parts())
        other = snapshot(parts()[:2])
        self.assertEqual(run(first, other)[0], 2)               # other parts
        self.assertEqual(run(first, first[:-1])[0], 2)          # cut short
        self.assertEqual(run(first, first + b"\0")[0], 2)       # something after the last part
        self.assertEqual(run(first, b"KRSTATE2" + first[8:])[0], 2)
        sizes = snapshot([("cpu", 1, bytes(CONTEXT_BYTES)), ("host-block", 2, b"\0" * 4), ("ram", 1, bytes(8192))])
        status, out, _ = run(first, sizes)
        self.assertEqual(status, 1)
        self.assertIn("host-block (HOST): 8 bytes and 4 bytes", out)


if __name__ == "__main__":
    unittest.main()
