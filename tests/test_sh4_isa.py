"""Decoder tests: encodings from the SH-4 software manual's instruction tables.
Run: python -m unittest discover tests"""

import collections
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4 import isa  # noqa: E402
from recomp.sh4.isa import decode  # noqa: E402


def text(raw, addr=0, pr=0, sz=0):
    i = decode(raw, addr)
    return None if i is None else i.text(pr=pr, sz=sz)


class Table(unittest.TestCase):
    def test_no_overlapping_patterns(self):
        clashes = collections.Counter()
        for op in range(65536):
            hits = [e for e in isa.ENTRIES if (op & e.mask) == e.value]
            if len(hits) > 1:
                clashes[op] += 1
        self.assertEqual(len(clashes), 0)

    def test_reserved(self):
        self.assertIsNone(decode(0x0000))
        self.assertIsNone(decode(0xFFFF))
        self.assertIsNone(decode(0xF0CD))


class Integer(unittest.TestCase):
    def test_basics(self):
        cases = {
            0x0009: "nop", 0x000B: "rts", 0x002B: "rte", 0x0019: "div0u",
            0x4F22: "sts.l pr,@-r15", 0x4F26: "lds.l @r15+,pr",
            0x2F86: "mov.l r8,@-r15", 0x6EF3: "mov r15,r14", 0x68F6: "mov.l @r15+,r8",
            0xE07F: "mov #127,r0", 0xE0FF: "mov #-1,r0", 0x7FFC: "add #-4,r15",
            0x1F12: "mov.l r1,@(8,r15)", 0x5123: "mov.l @(12,r2),r1",
            0x8113: "mov.w r0,@(6,r1)", 0x8524: "mov.w @(8,r2),r0",
            0x0456: "mov.l r5,@(r0,r4)", 0x065E: "mov.l @(r0,r5),r6",
            0xC204: "mov.l r0,@(16,gbr)", 0xC601: "mov.l @(4,gbr),r0",
            0x8801: "cmp/eq #1,r0", 0xC9FF: "and #0xff,r0", 0xCD01: "and.b #0x1,@(r0,gbr)",
            0x4110: "dt r1", 0x4115: "cmp/pl r1", 0x412B: "jmp @r1", 0x410B: "jsr @r1",
            0x0123: "braf r1", 0x0103: "bsrf r1", 0x4128: "shll16 r1", 0x412D: "shld r2,r1",
            0x0129: "movt r1", 0x01C3: "movca.l r0,@r1", 0x0183: "pref @r1",
            0x0F12: "stc gbr,r15", 0x401E: "ldc r0,gbr", 0x4F8E: "ldc r15,r0_bank",
            0x0F82: "stc r0_bank,r15", 0xC310: "trapa #0x10", 0x0F2A: "sts pr,r15",
        }
        for raw, want in cases.items():
            with self.subTest(raw=hex(raw)):
                self.assertEqual(text(raw), want)

    def test_pc_relative_literals(self):
        # Katana start-up code in a boot executable at 0x8C010000
        self.assertEqual(decode(0xD005, 0x8C01000C).literal, 0x8C010024)
        self.assertEqual(decode(0x9204, 0x8C010014).literal, 0x8C010020)
        self.assertEqual(decode(0xD004, 0x8C01001A).literal, 0x8C01002C)   # PC & ~3
        self.assertEqual(decode(0xC701, 0x8C010002).literal, 0x8C010008)   # mova
        self.assertEqual(decode(0x9204, 0x8C010014).literal_size, 2)

    def test_branches(self):
        b = decode(0xAFFE, 0x1000)
        self.assertEqual(b.target, 0x1000)
        self.assertTrue(b.has("delay") and not b.has("cond"))
        self.assertEqual(decode(0xA001, 0x1000).target, 0x1006)
        self.assertEqual(decode(0x8BFE, 0x1000).target, 0x1000)
        self.assertTrue(decode(0x8DFE, 0x1000).has("delay"))     # bt/s
        self.assertFalse(decode(0x89FE, 0x1000).has("delay"))    # bt
        self.assertEqual(decode(0xB7FF, 0x1000).target, 0x1000 + 4 + 0x7FF * 2)   # bsr, max forward
        self.assertEqual(decode(0xB800, 0x2000).target, 0x2000 + 4 - 0x1000)      # bsr, max back
        self.assertTrue(decode(0x410B).has("call"))
        self.assertTrue(decode(0x000B).has("ret"))


class Float(unittest.TestCase):
    def test_precision_dependent(self):
        self.assertEqual(text(0xF02D), "float fpul,fr0")
        self.assertEqual(text(0xF02D, pr=1), "float fpul,dr0")
        self.assertEqual(text(0xF023), "fdiv fr2,fr0")
        self.assertEqual(text(0xF023, pr=1), "fdiv dr2,dr0")
        self.assertTrue(decode(0xF023).has("pr"))

    def test_size_dependent(self):
        self.assertEqual(text(0xF12C), "fmov fr2,fr1")
        self.assertEqual(text(0xF12C, sz=1), "fmov dr2,xd0")
        self.assertEqual(text(0xF318), "fmov.s @r1,fr3")
        self.assertEqual(text(0xF218, sz=1), "fmov @r1,dr2")
        self.assertTrue(decode(0xF12C).has("sz"))

    def test_vector_and_special(self):
        self.assertEqual(text(0xF3FD), "fschg")
        self.assertEqual(text(0xFBFD), "frchg")
        self.assertEqual(text(0xF1FD), "ftrv xmtrx,fv0")
        self.assertEqual(text(0xF5FD), "ftrv xmtrx,fv4")
        self.assertEqual(text(0xF0FD), "fsca fpul,dr0")
        self.assertEqual(text(0xF2FD), "fsca fpul,dr2")
        self.assertEqual(text(0xF4ED), "fipr fv0,fv4")
        self.assertEqual(text(0xF2AD), "fcnvsd fpul,dr2")
        self.assertEqual(text(0xF2BD), "fcnvds dr2,fpul")
        self.assertEqual(text(0xF37D), "fsrra fr3")
        self.assertEqual(text(0x445A), "lds r4,fpul")
        self.assertEqual(text(0x0F6A), "sts fpscr,r15")
        self.assertEqual(text(0xF10E), "fmac fr0,fr0,fr1")


if __name__ == "__main__":
    unittest.main()
