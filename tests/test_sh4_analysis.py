"""Function-discovery tests using synthetic SH-4 manual encodings."""

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4.analysis import Binary, _jump_table, discover  # noqa: E402


class JumpTables(unittest.TestCase):
    def test_taken_delayed_branch_carries_slot_write_to_switch_bound(self):
        for branch in (0x8D02, 0x8F02):  # bt/s and bf/s to offset 0x0a
            for slot in (0xE101, 0x6143):  # mov #1,r1 or mov r4,r1
                with self.subTest(branch=branch, slot=slot):
                    ops = [
                        0xE105, branch, slot, 0x000B, 0x0009,  # stale bound, branch, slot, rts, nop
                        0x3216, 0x890A,  # cmp/hi r1,r2 and bt default
                        0xC703, 0x322C, 0x032D,  # mova table,r0; add r2,r2; mov.w @(r0,r2),r3
                        0x0323, 0x0009,  # braf r3; nop
                        0x000B, 0x0009, 8, 0,  # case 1 and table at 0x1c
                        0x000B, 0x0009, 0x000B, 0x0009,  # case 0 and default
                    ]
                    binary = Binary(struct.pack("<" + "H" * len(ops), *ops), 0x1000)
                    fn = discover(binary, [0x1000], scan_pointers=False, scan_gaps=False).functions[0x1000]
                    if slot == 0xE101:
                        self.assertEqual(fn.braf_targets, {0x1014: [0x1020, 0x1018]})
                        self.assertEqual(fn.tables, [(0x101C, 2, 2)])
                    else:
                        self.assertFalse(fn.braf_targets)
                        self.assertIn((0x1014, "braf"), fn.unresolved)

    def test_braf_uses_only_extension_after_the_load(self):
        # mov #1,r1; cmp/hs r1,r0; mov r0,r1. The offset is either -128 or +128.
        for before in (False, True):
            with self.subTest(extension_precedes_load=before):
                # mova points to the byte at 0x101c. Separate extu from the branch
                # in one case and overwrite the extended register in the other.
                seq = ([0x600C, 0xC704, 0x001C] if before else
                       [0xC705, 0x001C, 0x600C] + [0x0009] * 4)
                ops = [0xE101, 0x3012, 0x6103, *seq, 0x0023, 0x0009]
                data = struct.pack("<" + "H" * len(ops), *ops).ljust(28, b"\0") + b"\x80"
                b = Binary(data, 0x1000)
                path = [b.instr(0x1000 + 2 * i) for i in range(len(ops) - 2)]
                branch = b.instr(0x1000 + 2 * len(path))
                table = _jump_table(b, path, branch)
                self.assertIsNotNone(table)
                self.assertEqual(table[3], [branch.addr + 4 + (-128 if before else 128)])

    def test_copy_between_indexed_load_and_relative_branch(self):
        # The signed offset goes through a register move. A later write of
        # an unrelated value to that register must kill the inference.
        for last in (0x0009, 0xE400):
            with self.subTest(last=last):
                ops = [0xE101, 0x3212, 0xC703, 0x322C, 0x032D, 0x6433,
                       last, 0x0423, 0x0009, 0x0009, 0xFFEE]
                b = Binary(struct.pack("<" + "H" * len(ops), *ops), 0x1000)
                path = [b.instr(0x1000 + 2 * i) for i in range(7)]
                table = _jump_table(b, path, b.instr(0x100E))
                if last == 0x0009:
                    self.assertEqual(table, (0x1014, 1, 2, [0x1000]))
                else:
                    self.assertIsNone(table)

    def test_unsigned_bound_comparisons(self):
        base = 0x1000
        for compare, expected_count in ((0x3012, 2), (0x3016, 3)):  # cmp/hs, cmp/hi
            with self.subTest(compare=f"{compare:04x}"):
                words = [
                    0xE102,  # mov #2,r1: comparison bound
                    compare,
                    0x4000,  # shll r0
                    0x6103,  # mov r0,r1
                    0xC702,  # mova 0x1014,r0
                    0x001D,  # mov.w @(r0,r1),r0
                    0x0023,  # braf r0
                    0x0009,  # nop
                    0x0000, 0x0000,  # alignment padding
                    0x0000, 0x0002, 0x0004,
                ]
                binary = Binary(struct.pack("<" + "H" * len(words), *words), base)
                braf = binary.instr(base + 12)
                path = [binary.instr(base + offset) for offset in range(0, 12, 2)]

                table = _jump_table(binary, path, braf)

                self.assertIsNotNone(table)
                address, count, size, targets = table
                self.assertEqual((address, count, size), (base + 20, expected_count, 2))
                self.assertEqual(targets, [base + 16, base + 18, base + 20][:expected_count])


class AbsoluteJumpTables(unittest.TestCase):
    @staticmethod
    def _binary(first_target=None):
        base = 0x1000
        table = base + 0x18
        targets = (base + 0x0C if first_target is None else first_target, base + 0x10)
        words = [
            0xE101,  # mov #1,r1: two table entries with cmp/hi
            0x3016,  # cmp/hi r1,r0
            0xD403,  # mov.l @(0x14,pc),r4: table base
            0x024E,  # mov.l @(r0,r4),r2: absolute target
            0x422B,  # jmp @r2
            0x0009,  # nop
            0x000B, 0x0009,  # first target: rts; nop
            0x000B, 0x0009,  # second target: rts; nop
        ]
        data = struct.pack("<" + "H" * len(words), *words)
        data += struct.pack("<IIII", table, *targets, 0)  # zero terminates the valid prefix
        return Binary(data, base), base + 0x08, table, targets

    def test_discovers_absolute_table_and_owns_all_targets(self):
        binary, jmp, table, targets = self._binary()

        analysis = discover(binary, [binary.base], scan_pointers=False, scan_gaps=False)

        self.assertEqual(set(analysis.functions), {binary.base})
        fn = analysis.functions[binary.base]
        self.assertEqual(fn.absolute_tables, {jmp: (table, 2, list(targets))})
        self.assertTrue(set(targets).issubset(fn.instrs))
        self.assertFalse(fn.tails)
        self.assertEqual(analysis.data[table], 4)
        self.assertEqual(analysis.data[table + 4], 4)

    def test_rejects_invalid_absolute_targets(self):
        binary, _, _, _ = self._binary()
        cases = {
            "odd": binary.base + 0x0D,
            "out_of_range": binary.end + 2,
            "known_data": binary.base + 0x14,  # PC-relative table-base literal
        }
        for name, target in cases.items():
            with self.subTest(target=name):
                binary, jmp, _, _ = self._binary(target)

                analysis = discover(binary, [binary.base], scan_pointers=False, scan_gaps=False)

                fn = analysis.functions[binary.base]
                self.assertNotIn(jmp, fn.absolute_tables)
                self.assertEqual(set(analysis.functions), {binary.base})

    def test_shared_table_keeps_both_dispatch_sites(self):
        base = 0x1000
        table = base + 0x24
        targets = (base + 0x16, base + 0x1A)
        words = [
            0xE101,  # mov #1,r1: shared bound for both sites
            0x3016,  # cmp/hi r1,r0
            0x8903,  # bt 0x100e: reach the second dispatch site
            0xD406,  # first mov.l @(0x20,pc),r4
            0x024E,  # mov.l @(r0,r4),r2
            0x422B,  # first jmp @r2
            0x0009,  # nop
            0xD404,  # second mov.l @(0x20,pc),r4
            0x024E,  # mov.l @(r0,r4),r2
            0x422B,  # second jmp @r2
            0x0009,  # nop
            0x000B, 0x0009,  # first target: rts; nop
            0x000B, 0x0009,  # second target: rts; nop
            0x0000,  # alignment padding
        ]
        data = struct.pack("<" + "H" * len(words), *words)
        data += struct.pack("<IIII", table, *targets, 0)  # zero terminates the valid prefix
        binary = Binary(data, base)

        analysis = discover(binary, [base], scan_pointers=False, scan_gaps=False)

        self.assertEqual(set(analysis.functions), {base})
        fn = analysis.functions[base]
        expected = (table, 2, list(targets))
        self.assertEqual(fn.absolute_tables, {base + 0x0A: expected, base + 0x12: expected})
        self.assertTrue(set(targets).issubset(fn.instrs))
        self.assertFalse(fn.tails)


if __name__ == "__main__":
    unittest.main()
