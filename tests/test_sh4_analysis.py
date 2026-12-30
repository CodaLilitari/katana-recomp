"""Function-discovery tests using synthetic SH-4 manual encodings."""

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4.analysis import Binary, _jump_table, discover  # noqa: E402


class RegisterRelativeCalls(unittest.TestCase):
    def trace(self, ops, offset=0, base=0x1000):
        binary = Binary(struct.pack(f"<{len(ops)}H", *ops), base)
        analysis = discover(binary, [base + offset], scan_pointers=False, scan_gaps=False)
        return analysis.functions[base + offset], set(analysis.functions)

    def test_displacement_before_slot_in_both_directions(self):
        # Forward to +10, then the same shape with -10 wrapping back to the base.
        for ops, start, target in (
            ([0xE104, 0x0103, 0xE100, 0x000B, 9, 0x000B, 9], 0, 10),
            ([0x000B, 9, 0xE1F6, 0x0103, 0xE100, 0x000B, 9], 4, 0),
        ):
            with self.subTest(start=start):
                fn, entries = self.trace(ops, start)
                self.assertEqual(fn.calls, {0x1000 + target})
                self.assertEqual(entries, {0x1000 + start, 0x1000 + target})
                self.assertFalse(fn.unresolved)

    def test_literal_displacement_canonicalizes_the_sum(self):
        # Load +0x2000000A from +12. The P2 target aliases the P1 subroutine at +16.
        ops = [0xD102, 0x0103, 9, 0x000B, 9, 0, 0x000A, 0x2000, 0x000B, 9]
        fn, entries = self.trace(ops, base=0x8C010000)
        self.assertEqual(fn.calls, {0x8C010010})
        self.assertEqual(entries, {0x8C010000, 0x8C010010})
        self.assertFalse(fn.unresolved)

    def test_unknown_or_invalid_displacement_stays_unresolved(self):
        # No definition, odd target, target past the end, or invalid opcode.
        for load in (9, 0xE103, 0xE120, 0xE104):
            with self.subTest(load=hex(load)):
                fn, entries = self.trace([load, 0x0103, 9, 0x000B, 9, 0, 6, 0])
                self.assertEqual(fn.unresolved, [(0x1002, "bsrf")])
                self.assertEqual(entries, {0x1000})
                self.assertFalse(fn.calls)

    def test_literal_pool_is_data_even_if_it_decodes_as_instructions(self):
        # mov #4,r1, mov.l @(2,pc),r2, bsrf r1. The apparent target at +12 is data.
        fn, entries = self.trace([0xE104, 0xD202, 0x0103, 9, 0x000B, 9, 0x000B, 9])
        self.assertEqual(fn.literals, {0x100C: 4})
        self.assertEqual(fn.unresolved, [(0x1004, "bsrf")])
        self.assertEqual(entries, {0x1000})

    def call_of(self, *steps):
        """What `jsr` calls: r1 and r2 are loaded with literals, and then something is made of them. The function is at +0x40."""
        code, literals = [], []
        for step in steps:
            if isinstance(step, tuple):                                 # (register, long literal)
                literals.append(step[1])
                step = 0xD000 | step[0] << 8 | (0x20 + 4 * (len(literals) - 1) - (2 * len(code) & ~3) - 4) // 4
            code.append(step)
        code += [9, 0x000B, 9]                                          # the slot, rts, nop
        self.assertLessEqual(len(code), 16)
        words = struct.unpack(f"<{2 * len(literals)}H", struct.pack(f"<{len(literals)}I", *literals))
        ops = [*code, *[0] * (16 - len(code)), *words, *[0] * (16 - len(words)), 0x000B, 9]
        return self.trace(ops)

    def test_a_called_address_may_be_computed(self):
        jsr_r1, jsr_r2, jsr_r3, jsr_r0 = 0x410B, 0x420B, 0x430B, 0x400B
        for name, steps in {
            "or": [(1, 0x1000), (2, 0x40), 0x212B, jsr_r1],
            "and": [(1, 0x1077), (2, 0xFFFFFFC8), 0x2129, jsr_r1],
            "xor": [(1, 0x1155), (2, 0x115), 0x212A, jsr_r1],
            "add": [(1, 0xFFFFF000), (2, 0x2040), 0x312C, jsr_r1],
            "add #": [(1, 0x1080), 0x71C0, jsr_r1],
            "mov": [(1, 0x1040), 0x6313, jsr_r3],
            "or #": [(0, 0x1000), 0xCB40, jsr_r0],
            "xor #": [(0, 0x10C0), 0xCA80, jsr_r0],
            "and #": [0xE07C, 0xC943, (2, 0x1000), 0x320C, jsr_r2],
            "mova": [0xC70F, jsr_r0],
        }.items():
            with self.subTest(name=name):
                fn, entries = self.call_of(*steps)
                self.assertEqual((fn.calls, entries), ({0x1040}, {0x1000, 0x1040}))
        # mov.w, with its literal at +0x20
        fn, entries = self.trace([0x910E, jsr_r1, 9, 0x000B, 9, *[0] * 11, 0x1040, *[0] * 15, 0x000B, 9])
        self.assertEqual((fn.calls, entries), ({0x1040}, {0x1000, 0x1040}))

    def test_what_something_else_has_written_is_not_known(self):
        # shll r1; mov.l @r4,r1; sts.l pr,@-r1; a sum with an unknown register; and dt r1
        for ops in ([0x4100], [0x6142], [0x4122], [0x314C], [0x2149], [0x4110]):
            with self.subTest(ops=ops):
                fn, entries = self.call_of((1, 0x1040), *ops, 0x410B)
                self.assertEqual((fn.calls, entries), (set(), {0x1000}))

    def test_call_just_before_constant_window_invalidates_slot_write(self):
        # The preceding JSR falls just outside the 48-instruction window.
        ops = [0x420B, 0xE104] + [9] * 47 + [0x0103, 9, 0x000B, 9, 0x000B, 9]
        fn, entries = self.trace(ops)
        self.assertIn((0x1062, "bsrf"), fn.unresolved)
        self.assertEqual(entries, {0x1000})

    def test_prior_call_and_its_slot_cannot_supply_displacement(self):
        for prefix in ([0xE104, 0x420B, 9], [9, 0x420B, 0xE104],
                       [0xE104, 0xC300, 9], [0xE104, 0x420E, 9]):
            with self.subTest(prefix=prefix):
                fn, entries = self.trace([*prefix, 0x0103, 9, 0x000B, 9, 0x000B, 9])
                self.assertIn((0x1006, "bsrf"), fn.unresolved)
                self.assertEqual(entries, {0x1000})
                self.assertFalse(fn.calls)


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

    def test_biased_byte_table_with_delay_slot_shift(self):
        # Mortal Kombat Gold's menu dispatch: the index is biased (add #-60)
        # before the bound check, and the guard's delay slot shifts an
        # unrelated register (shll2 r0) rather than scaling the index.
        for slot, resolved in ((0x4008, True), (0x4208, False)):  # shll2 r0 / r2
            with self.subTest(slot=slot):
                words = [
                    0xE10E,  # mov #14,r1
                    0x6243,  # mov r4,r2
                    0x72C4,  # add #-60,r2
                    0x3216,  # cmp/hi r1,r2
                    0x8D16,  # bt/s default (0x1038)
                    slot,    # delay slot
                    0xC701,  # mova table,r0 (0x1014)
                    0x012C,  # mov.b @(r0,r2),r1
                    0x0123,  # braf r1
                    0x0009,  # nop
                ]
                data = struct.pack("<" + "H" * len(words), *words)
                data += bytes([0x20] * 15 + [0])          # table at 0x1014
                data += struct.pack("<" + "H" * 8, *([0x0009] * 8))
                data += struct.pack("<HHHH", 0x000B, 0x0009, 0x000B, 0x0009)
                binary = Binary(data, 0x1000)
                fn = discover(binary, [0x1000], scan_pointers=False,
                              scan_gaps=False).functions[0x1000]
                if resolved:
                    self.assertEqual(fn.braf_targets, {0x1010: [0x1034] * 15})
                    self.assertEqual(fn.tables, [(0x1014, 15, 1)])
                else:
                    self.assertFalse(fn.braf_targets)
                    self.assertIn((0x1010, "braf"), fn.unresolved)

    def test_braf_uses_only_extension_after_the_load(self):
        # cmp/hs rejects index >= 1. The offset is either -128 or +128.
        for before in (False, True):
            with self.subTest(extension_precedes_load=before):
                # mova points to the byte at 0x1020. Separate extu from the branch
                # in one case and overwrite the extended register in the other.
                seq = ([0x600C, 0xC705, 0x001C] if before else
                       [0xC705, 0x001C, 0x600C] + [0x0009] * 4)
                ops = [0xE101, 0x3012, 0x8909, 0x6103, *seq, 0x0023, 0x0009]
                data = struct.pack("<" + "H" * len(ops), *ops).ljust(26, b"\0")
                data += struct.pack("<HHHB", 0x000B, 0x0009, 0, 0x80)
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
                ops = [0xE101, 0x3212, 0x8906, 0xC704, 0x322C, 0x032D, 0x6433,
                       last, 0x0423, 0x0009, 0x000B, 0x0009, 0xFFEC]
                b = Binary(struct.pack("<" + "H" * len(ops), *ops), 0x1000)
                path = [b.instr(0x1000 + 2 * i) for i in range(8)]
                table = _jump_table(b, path, b.instr(0x1010))
                if last == 0x0009:
                    self.assertEqual(table, (0x1018, 1, 2, [0x1000]))
                else:
                    self.assertIsNone(table)

    def test_unsigned_bound_comparisons(self):
        base = 0x1000
        for compare, expected_count in ((0x3012, 2), (0x3016, 3)):  # cmp/hs, cmp/hi
            with self.subTest(compare=f"{compare:04x}"):
                words = [
                    0xE102,  # mov #2,r1: comparison bound
                    compare,
                    0x8905,  # bt default
                    0x4000,  # shll r0
                    0x6103,  # mov r0,r1
                    0xC703,  # mova 0x1018,r0
                    0x001D,  # mov.w @(r0,r1),r0
                    0x0023,  # braf r0
                    0x0009,  # nop
                    0x000B, 0x0009, 0x0000,  # default and alignment
                    12, 16, 20,  # table
                    0x000B, 0x0009, 0x000B, 0x0009, 0x000B, 0x0009,
                ]
                binary = Binary(struct.pack("<" + "H" * len(words), *words), base)
                braf = binary.instr(base + 14)
                path = [binary.instr(base + offset) for offset in range(0, 14, 2)]

                table = _jump_table(binary, path, braf)

                self.assertIsNotNone(table)
                address, count, size, targets = table
                self.assertEqual((address, count, size), (base + 24, expected_count, 2))
                self.assertEqual(targets, [base + 30, base + 34, base + 38][:expected_count])


class RelativeBranches(unittest.TestCase):
    @staticmethod
    def _trace(ops):
        binary = Binary(struct.pack("<" + "H" * len(ops), *ops), 0x1000)
        return discover(binary, [binary.base], scan_pointers=False, scan_gaps=False).functions[binary.base]

    def test_single_displacement_is_not_a_table(self):
        # Load into r5, braf r5, overwrite r5 in the slot. Include a backwards edge.
        for ops, site, target in (
            ([0x9501, 0x0523, 0xE500, 2, 0x000B, 0x0009], 0x1002, 0x1008),
            ([0xD501, 0x0523, 0xE500, 0x0009, 6, 0, 0x000B, 0x0009], 0x1002, 0x100C),
            ([0x0009, 0x9501, 0x0523, 0xE500, 0xFFF8], 0x1004, 0x1000),
        ):
            with self.subTest(target=target):
                fn = self._trace(ops)
                self.assertEqual(fn.braf_targets, {site: [target]})
                self.assertIn(target, fn.instrs)
                self.assertFalse(fn.tables)

    def test_reject_bad_single_displacements(self):
        for offset in (0, 1, 2, 16, 0xFFFE):  # literal, odd, reserved, out of range, delay slot
            with self.subTest(offset=offset):
                fn = self._trace([0x9501, 0x0523, 0xE500, offset, 0, 0x0009])
                self.assertIn((0x1002, "braf"), fn.unresolved)
                self.assertFalse(fn.braf_targets)

    def _switch(self, *, prefix=(0xE201, 0x3326), between=(), reload=(), taken=False,
                branch=None, slot=0x0009, second=4, padding=20, scale=0x333C):
        # A scheduled comparison and a bf/s taken or bt/s fallthrough.
        # Default is mov #1,r2 and cmp/hi r2,r3. Each case is an rts and nop.
        ops = [*prefix, *between, *([0x0009] * padding)]
        guard = len(ops)
        ops.extend([0, slot])
        if taken:
            ops.extend([0x000B, 0x0009])
        ops.extend(reload)
        mova = len(ops)
        ops.extend([0, scale, 0x063D])  # mova, double index, mov.w @(r0,r3),r6
        site = 0x1000 + len(ops) * 2
        ops.extend([0x0623, 0x0009, 0x000B, 0x0009, 0x000B, 0x0009])
        default = len(ops)
        ops.extend([0x000B, 0x0009])
        if len(ops) % 2:
            ops.append(0x0009)
        ops[guard] = branch or (0x8F02 if taken else 0x8D00 | (default - guard - 2))
        ops[mova] = 0xC700 | (len(ops) // 2 - mova // 2 - 1)
        ops.extend([0, second])
        return self._trace(ops), site

    def test_scheduled_guards_on_both_edges(self):
        for taken in (False, True):
            with self.subTest(taken=taken):
                fn, site = self._switch(taken=taken, padding=34)
                self.assertEqual(fn.braf_targets, {site: [site + 4, site + 8]})

    def test_shift_after_guard_and_unrelated_slot_writes(self):
        for slot in (0xFF4C, 0x4F22):  # fmov fr4,fr15 or sts.l pr,@-r15
            with self.subTest(slot=slot):
                fn, site = self._switch(slot=slot, padding=0, scale=0x4300)  # shll r3
                self.assertEqual(fn.braf_targets, {site: [site + 4, site + 8]})

    def test_reject_unrelated_bounds(self):
        for name, changes in (
            ("no guard", dict(branch=0x0009)),
            ("both edges reach table", dict(branch=0x8D00)),
            ("other edge skips base setup", dict(branch=0x8D01)),
            ("T overwritten", dict(between=(0x0018,))),  # sett
            ("shll before guard", dict(between=(0x4300,), scale=0x0009)),
            ("wrong edge", dict(taken=True, branch=0x8D02)),
            ("wrong index", dict(prefix=(0xE201, 0x3426))),
            ("index clobbered in slot", dict(slot=0xE300)),
            ("fmov postincrement", dict(slot=0xF039)),
            ("sts.l predecrement", dict(slot=0x4322)),
            ("unrelated call", dict(between=(0x440B, 0x0009))),
            ("wrong scale", dict(reload=(0x333C,))),
            ("odd target", dict(second=3)),
            ("target inside table", dict(second=16)),
        ):
            for padding in (0, 20):
                with self.subTest(name=name, padding=padding):
                    fn, site = self._switch(padding=padding, **changes)
                    self.assertIn((site, "braf"), fn.unresolved)
                    self.assertFalse(fn.tables)

    def test_reloaded_stack_index_requires_same_unmodified_word(self):
        # Only the store at sp+16 is safe. Include implicit writes to the
        # stack pointer from fmov @r15+,fr0 and sts.l pr,@-r15.
        for change in (0x1F44, 0x1F43, 0x7F04, 0x2542, 0xF0F9, 0x4F22):
            for padding in (0, 20):
                with self.subTest(change=change, padding=padding):
                    fn, site = self._switch(prefix=(0xE201, 0x50F3, 0x3026), padding=padding,
                                            between=(0xE000, change), reload=(0x53F3,))
                    self.assertEqual(site in fn.braf_targets, change == 0x1F44)

    def test_only_saved_bounds_survive_a_call(self):
        for reg, overwrite in ((8, False), (8, True), (2, False)):
            with self.subTest(reg=reg, overwrite=overwrite):
                prefix = [0xE001 | reg << 8, *([0x0009] * 18), 0x440B, 0x0009]
                if overwrite:
                    prefix.append(0x6863)  # mov r6,r8
                prefix.append(0x3306 | reg << 4)
                fn, site = self._switch(prefix=prefix, padding=0)
                self.assertEqual(site in fn.braf_targets, reg == 8 and not overwrite)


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
