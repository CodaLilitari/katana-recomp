"""C emitter control-flow tests. Run: python -m unittest discover tests"""

import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4.analysis import Analysis, Binary, Function, discover  # noqa: E402
from recomp.sh4.emit import FunctionEmitter  # noqa: E402


class EntryBlocks(unittest.TestCase):
    def test_indirect_call_captures_register_before_overwriting_slot(self):
        for opcode, target in ((0x410B, "c->r[1]"), (0x0103, "0x00001004u + c->r[1]")):
            with self.subTest(opcode=hex(opcode)):
                # jsr @r1 or bsrf r1, mov #9,r1, rts, nop
                binary = Binary(struct.pack("<4H", opcode, 0xE109, 0x000B, 0x0009), 0x1000)
                analysis = discover(binary, [binary.base], scan_pointers=False, scan_gaps=False)
                source = FunctionEmitter(analysis, analysis.functions[binary.base], {binary.base}, {}).emit()
                capture = source.index(f"uint32_t tgt = {target};")
                link = source.index("c->pr = 0x00001004u;")
                write = source.index("c->r[1] = 0x00000009u;")
                call = source.index("kr_call(c, tgt);")
                self.assertLess(capture, link)
                self.assertLess(link, write)
                self.assertLess(write, call)

    def test_call_return_is_marked_for_trace_builds(self):
        # jsr @r1, nop, rts, nop: the place the call comes back to names the function it is in.
        binary = Binary(struct.pack("<4H", 0x410B, 0x0009, 0x000B, 0x0009), 0x1000)
        analysis = discover(binary, [binary.base], scan_pointers=False, scan_gaps=False)
        source = FunctionEmitter(analysis, analysis.functions[binary.base], {binary.base}, {}).emit()
        self.assertEqual(source.count("KR_BACK("), 1)
        label = source.index("L_00001004:;")
        self.assertEqual(source.index("KR_BACK(0x00001000u);"), label + len("L_00001004:;\n    "))
        self.assertLess(source.index("kr_call(c, tgt);"), label)

    def test_pref_records_instruction_pc_in_a_delay_slot(self):
        binary = Binary(struct.pack("<HH", 0x000B, 0x0483), 0x1000)  # rts, pref @r4
        analysis = discover(binary, [binary.base], scan_pointers=False, scan_gaps=False)
        source = FunctionEmitter(analysis, analysis.functions[binary.base], {binary.base}, {}).emit()
        self.assertIn("kr_pref_at(c, c->r[4], 0x00001002u);", source)

    def _source(self, *words):
        binary = Binary(struct.pack(f"<{len(words)}H", *words), 0x1000)
        analysis = discover(binary, [binary.base], scan_pointers=False, scan_gaps=False)
        return FunctionEmitter(analysis, analysis.functions[binary.base], {binary.base}, {}).emit()

    def test_functions_that_work_in_the_cache_or_the_store_queues_look_there_first(self):
        # mov.l r4,@r5; mov.l @r4,r1; mov.b r1,@r5; fmov.s fr4,@r5; mov.l r8,@-r15; then what tells, and rts
        moves = (0x2542, 0x6142, 0x2510, 0xF54A, 0x2F86)
        plain = self._source(*moves, 0x0009, 0x000B, 0x0009)
        self.assertNotIn("_near(", plain)
        self.assertIn("kr_write32(c, c->r[5], c->r[4]);", plain)
        sends = self._source(*moves, 0x0483, 0x000B, 0x0009)                    # pref @r4
        # mov.l @(4,pc),r2 at 0x100a: its literal is at 0x1010, after rts and nop, and is in the cache's RAM
        names = self._source(*moves, 0xD201, 0x000B, 0x0009, 0x1800, 0x7C00)
        beside = self._source(*moves, 0xD201, 0x000B, 0x0009, 0x1800, 0x8C00)   # main RAM: nothing special
        self.assertIn("c->r[2] = 0x7c001800u;", names)
        self.assertIn("c->r[2] = 0x8c001800u;", beside)
        self.assertNotIn("_near(", beside)
        for source in (sends, names):
            self.assertIn("kr_write32_near(c, c->r[5], c->r[4]);", source)
            self.assertIn("c->r[1] = kr_read32_near(c, c->r[4]);", source)
            self.assertIn("kr_store_pair_near(c, 4, c->r[5]); else kr_write32_near(c, c->r[5], c->fr[4]);", source)
            self.assertIn("kr_write8(c, c->r[5], (uint8_t)c->r[1]);", source)   # words only
            self.assertIn("kr_write32(c, c->r[15] - 4u, c->r[8]);", source)      # the stack is in main RAM

    def test_a_loop_that_only_waits_passes_its_time_at_once(self):
        load, load_r1, test, equal = 0x6122, 0x6112, 0x2118, 0x3130     # mov.l @r2,r1; mov.l @r1,r1; tst r1,r1; cmp/eq r3,r1
        rts, nop, bra = 0x000B, 0x0009, 0xA000

        def back(kind, turns):                                          # bt, bf or bra so many instructions back
            return (kind | -turns - 2 & (0xFFF if kind == bra else 0xFF))
        bt, bf = 0x8900, 0x8B00

        def literal(at, *words):                                        # mov.l @(..,pc),r1 at 0x1000, and what it loads
            code = [0xD100 | (len(words) + 1 - 2) // 2, *words]
            self.assertEqual(len(code) % 2, 0)
            return self._source(*code, at & 0xFFFF, at >> 16)
        for source, looks, cost in (
                (self._source(load, test, back(bt, 2), rts, nop), "kr_is_ram(c->r[2])", 3),
                (self._source(0x5123, test, back(bt, 2), rts, nop), "kr_is_ram(c->r[2] + 12u)", 3),
                (self._source(load, equal, 0x8B01, back(bra, 3), nop, rts, nop), "kr_is_ram(c->r[2])", 5),      # bf: a way out
                (literal(0x8C001800, load_r1, test, back(bt, 3), rts, nop), "1", 4),
                (self._source(back(bra, 0), nop), "1", 2)):                                                     # for ever
            with self.subTest(source=source):
                self.assertIn(f"KR_IDLE_AT({looks}, {cost}u, 0x00001000u); goto L_00001000;", source)
                self.assertNotIn("KR_POLL_AT", source)
        for source in (self._source(0x4110, back(bf, 1), rts, nop),                                             # dt r1
                       self._source(load, 0x7301, test, back(bt, 3), rts, nop),                                 # add #1,r3
                       self._source(load, 0x2412, test, back(bt, 3), rts, nop),                                 # mov.l r1,@r4
                       self._source(0x6126, test, back(bt, 2), rts, nop),                                       # mov.l @r2+,r1
                       self._source(load, load_r1, test, back(bt, 3), rts, nop),                                # it points elsewhere
                       self._source(test, 0x8D00 | -3 & 0xFF, load, rts, nop),                                  # bt/s: the load is for the next turn
                       self._source(0x8900, load, test, back(bt, 2), rts, nop),                                 # bt into the middle
                       literal(0xA05F6900, load_r1, test, back(bt, 3), rts, nop)):                              # hardware
            with self.subTest(source=source):
                self.assertIn("KR_POLL_AT", source)
                self.assertNotIn("KR_IDLE_AT", source)

    def test_a_slot_that_something_goes_to_is_done_once_either_way(self):
        # tst r4,r4; bt 1008; tst r5,r5; bf.s 100e; add #1,r6 (1008: the slot); add #2,r6; nop; rts; nop
        source = self._source(0x2448, 0x8901, 0x2558, 0x8F02, 0x7601, 0x7602, 0x0009, 0x000B, 0x0009)
        first, by_itself = source.split("L_00001008:;")
        self.assertEqual((first.count("c->r[6] += 0x00000001u;"), by_itself.count("c->r[6] += 0x00000001u;")), (1, 1))
        # Whoever does not take the branch has done the slot already, and goes on behind it.
        self.assertIn("goto L_0000100a;", first[first.index("c->r[6] += 0x00000001u;"):])
        self.assertLess(by_itself.index("c->r[6] += 0x00000001u;"), by_itself.index("L_0000100a:;"))

    def test_reserved_entry_emits_a_trap_instead_of_an_undefined_label(self):
        binary = Binary(b"\x00\x00", 0x1000)
        analysis = discover(binary, [binary.base], scan_pointers=False, scan_gaps=False)
        source = FunctionEmitter(analysis, analysis.functions[binary.base], {binary.base}, {}).emit()
        self.assertIn("kr_fell_off(c, 0x00001000u); return;", source)
        self.assertNotIn("goto L_00001000;", source)

    def test_entry_after_shared_tail_starts_at_entry(self):
        base = 0x8C010000
        entry = base + 4
        # Earlier shared tail: rts; nop. Entry: mov #1,r0; rts; nop.
        binary = Binary(struct.pack("<HHHHH", 0x000B, 0x0009, 0xE001, 0x000B, 0x0009), base)
        fn = Function(entry=entry, origin="call", instrs={base, base + 2, entry, entry + 2, entry + 4})
        analysis = Analysis(binary=binary, functions={entry: fn}, code=set(fn.instrs), data={}, vbr=[])

        source = FunctionEmitter(analysis, fn, {entry}, {}).emit()

        prologue = f"void f_{entry:08x}(kr_ctx *c) {{\n    KR_ENTER(0x{entry:08x}u);\n    goto L_{entry:08x};"
        self.assertTrue(source.startswith(prologue), source[:300])
        self.assertIn("/* 8c010000: rts */", source)
        self.assertIn(f"L_{entry:08x}:;", source)


class AbsoluteSwitchEmit(unittest.TestCase):
    def test_uncached_alias_and_backward_case_resume_at_local_label(self):
        base = 0x8C010000
        # mov.l @(12,pc),r4; mov.l @(r0,r4),r2; jmp @r2; nop
        data = struct.pack("<6HIII", 0xD402, 0x024E, 0x422B, 0x0009, 0, 0,
                           base + 16, 0xAC010002, 0)
        binary = Binary(data, base)
        analysis = discover(binary, [base], scan_pointers=False, scan_gaps=False)
        emitter = FunctionEmitter(analysis, analysis.functions[base], {base}, {})
        source = emitter.emit()
        self.assertIn("case 0xac010002u: KR_POLL_AT(3u, 0x8c010002u); goto L_8c010002;", source)
        self.assertEqual(emitter.continuations, [base + 2])
        self.assertIn("L_8c010002:;", source)

    def test_untraced_target_does_not_generate_an_undefined_label(self):
        base = 0x2000
        data = struct.pack("<2HI", 0x422B, 0x0009, base + 8)
        binary = Binary(data, base)
        fn = Function(entry=base, origin="entry", instrs={base, base + 2})
        fn.absolute_tables = {base: (base + 4, 1, [base + 8])}
        analysis = Analysis(binary, {base: fn}, fn.instrs, {}, [])
        source = FunctionEmitter(analysis, fn, {base}, {}).emit()
        self.assertNotIn("goto L_00002008;", source)
        self.assertIn("default: kr_bad_jump", source)

    @staticmethod
    def _emit():
        base = 0x2000
        jmp = base + 2
        table = base + 0x10
        targets = (base + 6, base + 0x0A)
        words = [
            0x024E,  # mov.l @(r0,r4),r2
            0x422B,  # jmp @r2
            0xE207,  # mov #7,r2: delay slot overwrites the jump register
            0x000B, 0x0009,  # first target: rts; nop
            0x000B, 0x0009,  # second target: rts; nop
            0x0000,  # alignment padding
        ]
        data = struct.pack("<8HII", *words, *targets)
        binary = Binary(data, base)
        instrs = {base, jmp, base + 4, base + 6, base + 8, base + 0x0A, base + 0x0C}
        fn = Function(entry=base, origin="entry", instrs=instrs)
        fn.absolute_tables = {jmp: (table, 2, list(targets))}
        analysis = Analysis(
            binary=binary,
            functions={base: fn},
            code=set(instrs),
            data={table: 4, table + 4: 4},
            vbr=[],
        )
        return FunctionEmitter(analysis, fn, {base}, {}).emit(), jmp, targets

    def test_absolute_switch_cases_labels_and_default(self):
        source, jmp, targets = self._emit()

        self.assertIn("switch (tgt) {", source)
        for target in targets:
            self.assertIn(f"case 0x{target:08x}u: goto L_{target:08x};", source)
            self.assertIn(f"L_{target:08x}:;", source)
        self.assertIn(f"default: kr_bad_jump(c, 0x{jmp:08x}u, tgt); return;", source)
        self.assertNotIn("kr_call(c, tgt); return;", source)

    def test_absolute_switch_captures_target_before_delay_slot(self):
        source, _, _ = self._emit()

        capture = source.index("uint32_t tgt = c->r[2];")
        slot = source.index("/* slot ", capture)
        switch = source.index("switch (tgt) {", capture)
        self.assertLess(capture, slot)
        self.assertLess(slot, switch)
        self.assertIn("c->r[2] = 0x00000007u;", source)


class BrafEmit(unittest.TestCase):
    def test_signed_backward_case_polls_and_registers_its_target(self):
        base = 0x4000
        entry = base + 4
        # rts; nop; mov #1,r1; cmp/hs r1,r0; bt default; mov r0,r1; mova 0x4018,r0;
        # mov.b @(r0,r1),r0; braf r0; nop; default: rts; nop; signed offset -20
        data = struct.pack("<12HB", 0x000B, 0x0009, 0xE101, 0x3012, 0x8904, 0x6103, 0xC702,
                           0x001C, 0x0023, 0x0009, 0x000B, 0x0009, 0xEC)
        analysis = discover(Binary(data, base), [entry], scan_pointers=False, scan_gaps=False)
        fn = analysis.functions[entry]
        self.assertEqual(fn.braf_targets, {base + 16: [base]})
        emitter = FunctionEmitter(analysis, fn, {entry}, {})
        self.assertIn("case 0x00004000u: KR_POLL_AT(10u, 0x00004000u); goto L_00004000;", emitter.emit())
        self.assertEqual(emitter.continuations, [base])

    def test_discovered_unsigned_case_wins_even_if_signed_address_is_also_code(self):
        base = 0x1000
        entry = base + 0x80
        data = bytearray(0x118)
        # mov #1,r1; cmp/hs r1,r0; bt 0x1010; mov r0,r1; mova 0x1094,r0;
        # mov.b @(r0,r1),r0; extu.b r0,r0; braf r0; nop
        struct.pack_into("<9H", data, 0x80, 0xE101, 0x3012, 0x89C4, 0x6103, 0xC702,
                         0x001C, 0x600C, 0x0023, 0x0009)
        data[0x94] = 0x80
        struct.pack_into("<3H", data, 0x10, 0x0009, 0x000B, 0x0009)
        struct.pack_into("<2H", data, 0x112, 0x000B, 0x0009)
        analysis = discover(Binary(bytes(data), base), [entry], scan_pointers=False, scan_gaps=False)
        fn = analysis.functions[entry]
        self.assertIn(0x1012, fn.instrs)
        source = FunctionEmitter(analysis, fn, {entry}, {}).emit()
        self.assertIn("case 0x00001112u: goto L_00001112;", source)
        self.assertNotIn("case 0x00001012u:", source)

    def test_unsigned_byte_offsets_use_local_targets(self):
        base = 0x2800
        data = bytearray(0x88)
        struct.pack_into("<HHBB", data, 0, 0x0123, 0x0009, 2, 0x80)  # braf r1; nop; table
        struct.pack_into("<HH", data, 6, 0x000B, 0x0009)
        struct.pack_into("<HH", data, 0x84, 0x000B, 0x0009)
        binary = Binary(bytes(data), base)
        instrs = {base, base + 2, base + 6, base + 8, base + 0x84, base + 0x86}
        fn = Function(entry=base, origin="entry", instrs=instrs, tables=[(base + 4, 2, 1)])
        fn.braf_targets = {base: [base + 6, base + 0x84]}
        analysis = Analysis(binary=binary, functions={base: fn}, code=set(instrs),
                            data={base + 4: 1, base + 5: 1}, vbr=[])

        source = FunctionEmitter(analysis, fn, {base}, {}).emit()

        self.assertIn("case 0x00002806u: goto L_00002806;", source)
        self.assertIn("case 0x00002884u: goto L_00002884;", source)
        self.assertIn("L_00002884:;", source)


class NonLocalReturnEmit(unittest.TestCase):
    def test_post_call_continuation_and_dispatch_entry(self):
        import tempfile
        from recomp.sh4.emit import emit_all

        base = 0x3000
        # Caller: bsr 0x3008; nop; rts; nop. Callee: rts; nop.
        binary = Binary(struct.pack("<6H", 0xB002, 0x0009, 0x000B, 0x0009, 0x000B, 0x0009), base)
        caller = Function(entry=base, origin="entry", instrs={base, base + 2, base + 4, base + 6})
        callee = Function(entry=base + 8, origin="call", instrs={base + 8, base + 10})
        analysis = Analysis(binary=binary, functions={base: caller, base + 8: callee},
                            code=set(caller.instrs | callee.instrs), data={}, vbr=[])

        source = FunctionEmitter(analysis, caller, {base, base + 8}, {}).emit()

        self.assertIn("uint32_t resume = c->resume; c->resume = 0;", source)
        self.assertLess(source.index("c->resume = 0;"), source.index("KR_ENTER"))
        self.assertIn("case 0x00003004u: goto L_00003004;", source)
        self.assertIn("L_00003004:;", source)
        self.assertIn("if (c->pr != 0x00003004u) { c->resume = c->pr; return; }", source)
        self.assertLess(source.index("f_00003008(c);"), source.index("if (c->pr != 0x00003004u)"))
        self.assertIn("if (c->resume) return;", source)
        self.assertLess(source.index("f_00003008(c);"), source.index("if (c->resume) return;"))
        self.assertLess(source.index("if (c->resume) return;"), source.index("if (c->pr != 0x00003004u)"))
        with tempfile.TemporaryDirectory() as outdir:
            emit_all(analysis, outdir)
            with open(os.path.join(outdir, "dispatch.c"), encoding="utf-8") as generated:
                dispatch = generated.read()
        self.assertIn("{ 0x00003004u, f_00003000 }", dispatch)
        self.assertIn("const uint32_t kr_continuation_count = 1u;", dispatch)


class BackwardLoopEmit(unittest.TestCase):
    def test_sleep_resumes_after_the_instruction(self):
        base = 0x3400
        binary = Binary(struct.pack("<3H", 0x001B, 0x000B, 0x0009), base)
        analysis = discover(binary, [base], scan_pointers=False, scan_gaps=False)
        emitter = FunctionEmitter(analysis, analysis.functions[base], {base}, {})
        source = emitter.emit()
        self.assertEqual(emitter.continuations, [base + 2])
        self.assertIn("kr_sleep(c, 0x00003402u); if (c->resume) return;", source)
        self.assertIn("case 0x00003402u: goto L_00003402;", source)
        self.assertIn("L_00003402:;", source)

    def test_local_static_jump_polls_and_defines_its_target(self):
        base = 0x3600
        # mov.l @(8,pc),r2; nop; jmp @r2; nop
        binary = Binary(struct.pack("<4HI", 0xD201, 0x0009, 0x422B, 0x0009, base + 2), base)
        fn = Function(entry=base, origin="entry", instrs={base, base + 2, base + 4, base + 6})
        emitter = FunctionEmitter(Analysis(binary, {base: fn}, fn.instrs, {}, []), fn, {base}, {})
        source = emitter.emit()
        self.assertIn("KR_POLL_AT(3u, 0x00003602u); goto L_00003602;", source)
        self.assertIn("L_00003602:;", source)
        self.assertEqual(emitter.continuations, [base + 2])

    @staticmethod
    def _analysis(opcode):
        base = 0x3200
        # add #1,r3; branch back to base; nop; rts; nop. The first nop after the
        # branch is its delay slot where the architecture requires one.
        binary = Binary(struct.pack("<5H", 0x7301, opcode, 0x0009, 0x000B, 0x0009), base)
        instrs = {base + 2 * i for i in range(5)}
        fn = Function(entry=base, origin="entry", instrs=instrs)
        analysis = Analysis(binary=binary, functions={base: fn}, code=set(instrs), data={}, vbr=[])
        return analysis, fn

    def test_backward_branches_register_exact_loop_continuation(self):
        base = 0x3200
        cases = (
            ("bt", 0x89FD, False),
            ("bf", 0x8BFD, False),
            ("bt/s", 0x8DFD, True),
            ("bf/s", 0x8FFD, True),
            ("bra", 0xAFFD, True),
        )
        for name, opcode, delayed in cases:
            with self.subTest(branch=name):
                analysis, fn = self._analysis(opcode)
                source = FunctionEmitter(analysis, fn, {base}, {}).emit()
                cost = 3 if delayed else 2
                self.assertIn(f"KR_POLL_AT({cost}u, 0x{base:08x}u); goto L_{base:08x};", source)
                loop_case = f"case 0x{base:08x}u: goto L_{base:08x};"
                self.assertIn(loop_case, source)
                enter = source.index("KR_ENTER")
                self.assertLess(source.index("switch (resume) {"), enter)
                self.assertLess(source.index(loop_case), enter)

    def test_emit_all_writes_backward_loop_continuation(self):
        import tempfile
        from recomp.sh4.emit import emit_all

        base = 0x3200
        analysis, fn = self._analysis(0xAFFD)  # bra base
        self.assertEqual(FunctionEmitter(analysis, fn, {base}, {}).continuations, [base])
        with tempfile.TemporaryDirectory() as outdir:
            emit_all(analysis, outdir)
            with open(os.path.join(outdir, "dispatch.c"), encoding="utf-8") as generated:
                dispatch = generated.read()
        self.assertIn("{ 0x00003200u, f_00003200 }", dispatch)
        self.assertIn("const uint32_t kr_continuation_count = 1u;", dispatch)


if __name__ == "__main__":
    unittest.main()
