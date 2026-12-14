"""The merge of run-time boundary profiles (tools/boundary_profile.py)."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import boundary_profile as bp  # noqa: E402

P = "katana-recomp: boundary "
FIRST = [
    "loaded 2 bytes at 8c010000",
    P + "range=8c020000:8c030000 entries=3 dropped=0 overflow=0 interrupts=5 unfinished=0",
    P + "call 8c012000 calls=2 irq=0 callers=1 tail=8c012800 via=00000000 devices=-",
    P + "  sample 8c012000 pr=8c020010 r4=8c001000 r5=00000000 r6=00000000 r7=00000000",
    P + "call 8c012800 calls=2 irq=0 callers=1 tail=00000000 via=8c012000 devices=gdrom-call:2,timer:1",
    P + "callback 8c021000 calls=4 irq=4 callers=1 tail=00000000 via=00000000 devices=-",
    P + "interrupt devices=maple:9",
    P + "unowned devices=-",
]
SECOND = [
    P + "range=8c020000:8c030000 entries=3 dropped=0 overflow=1 interrupts=7 unfinished=0",
    P + "call 8c012000 calls=3 irq=0 callers=8+ tail=8c012800 via=00000000 devices=-",
    P + '  sample 8c012000 pr=8c020044 r4=8c001000"FILE.BIN" r5=00000001 r6=00000000 r7=00000000',
    P + "call 8c012800 calls=3 irq=0 callers=2 tail=00000000 via=8c012000 devices=gdrom-call:3,gdrom-sectors:40",
    P + "direct 8c020000 calls=6 irq=0 callers=0 tail=00000000 via=00000000 devices=ta-poly:6",
    P + "interrupt devices=maple:1,pvr:2",
    P + "unowned devices=holly:3",
]


class BoundaryProfile(unittest.TestCase):
    def test_parse(self):
        run = bp.parse(FIRST)
        self.assertEqual(run["range"], (0x8C020000, 0x8C030000))
        self.assertEqual(run["interrupts"], 5)
        stub = run["rows"][("call", 0x8C012000)]
        self.assertEqual((stub["calls"], stub["tail"], stub["more"]), (2, 0x8C012800, False))
        self.assertEqual(len(stub["samples"]), 1)
        self.assertEqual(run["rows"][("call", 0x8C012800)]["devices"], {"gdrom-call": 2, "timer": 1})
        self.assertEqual(run["rows"][("callback", 0x8C021000)]["irq"], 4)
        self.assertEqual(run["interrupt"], {"maple": 9})

    def test_merge(self):
        merged = bp.merge([bp.parse(FIRST), bp.parse(SECOND)])
        self.assertEqual((merged["runs"], merged["interrupts"], merged["overflow"]), (2, 12, 1))
        stub = merged["rows"][("call", 0x8C012000)]
        self.assertEqual((stub["runs"], stub["calls"], stub["callers"], stub["more"]), (2, 5, 8, True))
        self.assertIn('"FILE.BIN"', stub["sample"])       # a sample with a string wins
        target = merged["rows"][("call", 0x8C012800)]
        self.assertEqual(target["devices"], {"gdrom-call": 5, "gdrom-sectors": 40, "timer": 1})
        self.assertEqual(target["via"], 0x8C012000)
        self.assertEqual(merged["rows"][("direct", 0x8C020000)]["runs"], 1)
        self.assertEqual(merged["interrupt"], {"maple": 10, "pvr": 2})
        self.assertEqual(merged["unowned"], {"holly": 3})

    def test_table(self):
        rows = bp.table(bp.merge([bp.parse(FIRST), bp.parse(SECOND)]), {0x8C012800: "open_file"})
        self.assertEqual(rows[0][:3], ["kind", "address", "name"])
        self.assertEqual([r[0] for r in rows[1:]], ["call", "call", "callback", "direct"])
        self.assertEqual(rows[1][6:9], ["8+", "0x8c012800", ""])
        self.assertEqual(rows[2][2], "open_file")
        self.assertEqual(rows[2][9], "gdrom-call:5,gdrom-sectors:40,timer:1")

    def test_rejects(self):
        with self.assertRaises(ValueError):
            bp.parse(["nothing here"])                    # no profile in the log
        other = [line.replace("8c020000:8c030000", "8c020000:8c040000") for line in SECOND]
        with self.assertRaises(ValueError):
            bp.merge([bp.parse(FIRST), bp.parse(other)])  # different ranges do not add up
        with self.assertRaises(ValueError):
            bp.devices("maple")


if __name__ == "__main__":
    unittest.main()
