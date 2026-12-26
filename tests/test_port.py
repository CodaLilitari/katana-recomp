"""The port tools (tools/port) on a made-up game: a few SH-4 routines assembled here. Run: python -m unittest discover tests"""

import argparse
from contextlib import redirect_stderr, redirect_stdout
import dataclasses
import gzip
import hashlib
import io
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import port  # noqa: E402
from port import check, flow, program, read, table  # noqa: E402

BASE = 0x8C010000
STACK, TABLE, RESULT, QUEUE_TARGET = 0x8CFF0000, 0x8C200000, 0x8C200100, 0x8C300000


# ---- SH-4 instructions, as many as the made-up routines need ------------------------------------------

def literal(n, value): return "literal", n, value                        # mov.l @(disp,PC),Rn
def label(name): return "label", name
def branch(kind, name): return "branch", {"bf": 0x8B00, "bt": 0x8900, "bra": 0xA000}[kind], name
def imm(n, value): return 0xE000 | n << 8 | value & 0xFF                 # mov #imm,Rn
def move(n, m): return 0x6003 | n << 8 | m << 4                          # mov Rm,Rn
def fetch(n, m): return 0x6002 | n << 8 | m << 4                         # mov.l @Rm,Rn
def fetch_next(n, m): return 0x6006 | n << 8 | m << 4                    # mov.l @Rm+,Rn
def store(n, m, at=0): return 0x1000 | n << 8 | m << 4 | at // 4         # mov.l Rm,@(at,Rn)
def push(m): return 0x2006 | 15 << 8 | m << 4                            # mov.l Rm,@-R15
def pop(n): return 0x6006 | n << 8 | 15 << 4                             # mov.l @R15+,Rn
def add(n, value): return 0x7000 | n << 8 | value & 0xFF                 # add #imm,Rn
def plus(n, m): return 0x300C | n << 8 | m << 4                          # add Rm,Rn
def dt(n): return 0x4010 | n << 8
def jsr(n): return 0x400B | n << 8
def pref(n): return 0x0083 | n << 8
def low_bits(mask): return 0xC900 | mask                                 # and #imm,R0
def any_of(mask): return 0xC800 | mask                                   # tst #imm,R0
def times(n, m): return 0x0007 | n << 8 | m << 4                         # mul.l Rm,Rn
def one(n): return 0xF09D | n << 8                                       # fldi1 FRn
def store_float(n, m): return 0xF00A | n << 8 | m << 4                   # fmov.s FRm,@Rn
RTS, NOP, PUSH_PR, POP_PR = 0x000B, 0x0009, 0x4F22, 0x4F26
PUSH_MACL, POP_MACL, PRODUCT_TO_R0 = 0x4F12, 0x4F16, 0x001A


def assemble(at, code):
    """the bytes of one routine that begins at `at`, with its literals behind it"""
    places, size = {}, 0
    for item in code:
        if isinstance(item, tuple) and item[0] == "label":
            places[item[1]] = at + size
        else:
            size += 2
    words, literals, behind = [], [], (at + size + 3) & ~3
    for item in code:
        here = at + 2 * len(words)
        if isinstance(item, int):
            words.append(item)
        elif item[0] == "literal":
            if item[2] not in literals:
                literals.append(item[2])
            words.append(0xD000 | item[1] << 8 | (behind + 4 * literals.index(item[2]) - ((here + 4) & ~3)) // 4)
        elif item[0] == "branch":
            away = (places[item[2]] - here - 4) // 2
            words.append(item[1] | away & (0xFFF if item[1] == 0xA000 else 0xFF))
    if (at + size) & 3:
        words.append(NOP)
    return struct.pack(f"<{len(words)}H", *words) + struct.pack(f"<{len(literals)}I", *literals)


def link(*routines):
    """(the program, where each routine begins): each is a function of those addresses that gives its code"""
    starts = [BASE] * len(routines)
    for _ in range(3):                              # once the sizes are known the addresses are right
        parts, at = [], BASE
        for i, routine in enumerate(routines):
            starts[i] = at
            parts.append(assemble(at, routine(starts)))
            at += len(parts[-1])
    return b"".join(parts), starts


def main_loop(at):
    """calls the other three for ever: the first with a number that counts up, the last every 256 times"""
    return [literal(15, STACK), imm(1, 0x0C), literal(2, 0xFF000038), store(2, 1), imm(8, 0), label("again"),
            move(4, 8), literal(5, TABLE), literal(1, at[1]), jsr(1), NOP, literal(2, RESULT), store(2, 0),
            literal(1, at[2]), jsr(1), move(4, 8), move(0, 8), any_of(255), branch("bf", "on"), literal(1, at[3]), jsr(1), NOP,
            label("on"), branch("bra", "again"), add(8, 1)]


def add_up(at):
    """r4: a number; r5: a table. Adds up as many words as the number's last digit says, the number each time, and keeps
    the sum behind them."""
    return [push(8), move(0, 4), low_bits(7), move(1, 0), add(1, 1), imm(0, 0), label("next"), fetch_next(2, 5), plus(0, 2),
            plus(0, 4), dt(1), branch("bf", "next"), store(5, 0), RTS, pop(8)]


def send(at):
    """r4: a number. Reads a hardware register and sends both through a store queue to main memory."""
    return [literal(1, 0xA05F8000), fetch(2, 1), literal(3, 0xE0000000 | QUEUE_TARGET & 0x03FFFFFF), store(3, 4),
            store(3, 2, 4), pref(3), RTS, NOP]


def nothing(at):
    return [RTS, NOP]


def never(at):
    return [RTS, imm(0, 1)]


PORT = """#include "kr/kr_port.h"
#include "revision.h"
PORT_REVISION(MADE_UP_REVISION)
static uint32_t add_up(kr_ctx *c, uint32_t n, uint32_t table) {{
    ENTER(0x{0:08x}u);
    uint32_t sum = 0;
    for (uint32_t left = (n & 7u) + 1u; ; table += 4u) {{
        sum += *VIEW(uint32_t, table) + n;
        if (!--left) break;
        SPEND(5);
    }}
    *EDIT(uint32_t, table + 4u) = sum;
    return sum;
}}
PORT({0:08x}) {{ c->r[0] = add_up(c, c->r[4], c->r[5]); }}
PORT({1:08x}) {{
    ENTER(0x{1:08x}u);
    typedef struct {{ uint32_t number, id, rest[6]; }} block;
    block *b = QUEUE(block, 0xE0300000u);
    b->number = c->r[4];
    b->id = kr_read32(c, 0xA05F8000u);
    SEND(0xE0300000u);
}}
"""


DRIVE = 0x8C0000BC                                                       # where the boot ROM has the address of its drive calls
ASKS = """#include "kr/kr_port.h"
#include "revision.h"
PORT_REVISION(MADE_UP_REVISION)
static uint32_t ask(kr_ctx *c, uint32_t what, uint32_t result, uint32_t function) {{
    c->r[4] = what;
    c->r[5] = result;
    c->r[6] = 0;
    c->r[7] = function;
    CALL(*VIEW(uint32_t, 0x8C0000BCu));
    return c->r[0];
}}
PORT({0:08x}) {{
    ENTER(0x{0:08x}u);
    FRAME(16);
    uint32_t number = ask(c, 24, 0, 0);
    ask(c, number, IN_FRAME(0), 1);
    c->r[0] = number + *VIEW(uint32_t, IN_FRAME(0));
}}
"""


class MadeUpGame(unittest.TestCase):
    routines = main_loop, add_up, send, nothing, never

    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix="kr port ")
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name).resolve()
        self.root, self.cache = self.folder / "game", self.folder / "cache"
        (self.root / "port").mkdir(parents=True)
        image, self.at = link(*self.routines)
        self.boot = self.folder / "boot.bin"
        self.boot.write_bytes(image)
        self.game = port.Game(
            name="MadeUp", root=self.root, script="tools/made_up.py", boot_sha256=hashlib.sha256(image).hexdigest(),
            code=(BASE, BASE + len(image)), table="port.csv", revision=("port/revision.h", "MADE_UP_REVISION"),
            routines="routines.csv", names=("names.csv",), replaced=("others.csv",),
            cases=lambda: {"short": (2_000_000, {})}, frame=self.at[3] if len(self.at) > 3 else 0)
        (self.root / "others.csv").write_text("address,function\n")
        (self.root / "names.csv").write_text(f"# ours\naddress,name\n{self.at[1]:08X},add_up\n{TABLE:08X},the_table\n")

    def run_tool(self, *args):
        """(what it returns, what it prints)"""
        out = io.StringIO()
        with redirect_stdout(out):
            status = port.main(self.game, [str(a) for a in args])
        return status, out.getvalue()

    def program(self):
        return program.Program(self.game, self.boot, self.cache)

    def text(self, routine):
        p = self.program()
        return read.Reader(p, flow.Flow(p, self.cache)).lift(routine)


class TestUnits(MadeUpGame):
    def compare(self, original, ours):
        options = argparse.Namespace(only="8c010000")
        out = io.StringIO()
        with mock.patch.object(check, "play", side_effect=[original, ours]) as run, redirect_stdout(out):
            fine = check.check_units(self.game, "runner", options, ["save"])
        self.assertEqual(run.call_args_list, [
            mock.call(self.game, "runner", options, "save", {"PORT_CHECK": how, "PORT_CHECK_ONLY": options.only}, units=True)
            for how in ("original", "play")])
        return fine, out.getvalue()

    def test_saved_and_declined(self):
        self.assertEqual(self.compare({"a": b"one", "b": b"two"}, {"b": b"two", "a": b"one"}),
                         (True, "save: 2 files, 6 bytes, all the same\n"))
        self.assertEqual(self.compare({"a": b"x"}, {"a": b"x"}), (True, "save: 1 file, 1 byte, all the same\n"))
        self.assertEqual(self.compare({}, {}), (True, "save: neither left a file\n"))

    def test_missing_extra_short_or_changed(self):
        fine, text = self.compare({"a": b"", "b": b"abc", "c": b"abc"}, {"b": b"ab", "c": b"axc", "d": b""})
        self.assertFalse(fine)
        for detail in ("a missing in C", "b differs at offset 0x2", "c differs at offset 0x1", "d only in C"):
            self.assertIn(detail, text)

    def test_rejects_runs_without_units(self):
        for more in ([], ["--cases", "short"]):
            with self.assertRaises(SystemExit) as error, redirect_stderr(io.StringIO()):
                self.run_tool("units", self.boot, self.folder, "--work", self.cache, *more)
            self.assertEqual(error.exception.code, 2)


class TestPlayerClock(unittest.TestCase):
    def test_only_wait_addresses_matter(self):
        import play
        with tempfile.TemporaryDirectory() as tmp:
            one, two = Path(tmp) / "one", Path(tmp) / "two"
            one.write_text("1234 5678  # a comment\n1234\n", encoding="utf-8")
            two.write_bytes(b"# a different comment\r\n00005678\r\n00001234\r\n")
            self.assertEqual(play.wait_revision([one]), play.wait_revision([two, one]))
            self.assertEqual(play.wait_revision([one]), play.wait_revision([two]))
            two.write_text("1234\n", encoding="utf-8")
            self.assertNotEqual(play.wait_revision([one]), play.wait_revision([two]))


class TestProgram(MadeUpGame):
    def test_routines_and_calls(self):
        p = self.program()
        self.assertEqual(p.own, self.at[:4])                             # nothing leads to the fifth
        self.assertEqual(set(p.calls(self.at[0])), set(self.at[1:4]))
        self.assertEqual(p.calls(self.at[1]), [])
        self.assertEqual(program.Program(self.game, self.boot, self.cache).entries, p.entries)     # as kept

    def test_another_executable_is_refused(self):
        self.boot.write_bytes(self.boot.read_bytes() + b"\0")
        with self.assertRaisesRegex(ValueError, "not the executable"):
            self.program()

    def test_what_is_given_and_returned(self):
        f = flow.Flow(self.program(), self.cache)
        self.assertEqual({program.REGISTER[q] for q in f.given(self.at[1])}, {"r4", "r5"})
        self.assertEqual({program.REGISTER[q] for q in f.given(self.at[2])}, {"r4"})
        self.assertEqual(f.results(self.at[1]), {0})                     # the loop stores r0 after this call
        self.assertEqual(f.results(self.at[2]), set())                   # and does not look at it after this one

    def test_pseudo_code(self):
        text = self.text(self.at[1])
        self.assertRegex(text, rf"^add_up\(r4, r5\) returns r0  // {self.at[1]:08X}, \d+ bytes\n")
        self.assertRegex(text, r"unless .* goto L[0-9A-F]{4}   \(\+5\)")   # from the jump back to the load: 5 instructions
        self.assertNotIn("s_", text)                                     # r8 is only put away and taken back
        text = self.text(self.at[0])
        self.assertIn("add_up(r8, &the_table)", text)
        self.assertRegex(text, r"g_200100 = c\d+")
        text = self.text(self.at[2])
        self.assertIn("[E0300000] = r4", text)
        self.assertIn("pref(0xe0300000)", text)

    def test_list_and_map(self):
        self.assertEqual(self.run_tool("map", self.boot, "--cache", self.cache)[0], 0)
        self.assertEqual([(size > 0, reached, name) for size, reached, name in table.routines(self.game).values()],
                         [(True, True, ""), (True, True, "add_up"), (True, True, ""), (True, True, "")])
        text = self.run_tool("list", self.boot, hex(self.at[1]), hex(self.at[3]), "--cache", self.cache)[1]
        self.assertRegex(text, r"callers    1  calls nothing +add_up\n")
        self.assertEqual(text.count("\n"), 2)


class TestPointers(MadeUpGame):
    """a routine that is only called through a pointer kept in a table"""
    routines = (lambda at: [literal(15, STACK), literal(8, TABLE), literal(2, at[1]), store(8, 2), fetch(3, 8), jsr(3), NOP,
                            store(8, 0, 4), RTS, NOP],
                lambda at: [push(8), imm(0, 5), RTS, pop(8)])

    def test_its_result_is_what_such_a_call_reads(self):
        f = flow.Flow(self.program(), self.cache)
        self.assertEqual(self.program().calls(self.at[0]), [None])
        self.assertIn(self.at[1], f.pointed_at)
        self.assertEqual((f.by_pointer, f.results(self.at[1])), ({0}, {0}))
        self.assertIn(self.at[1], f.reached)


class TestEither(MadeUpGame):
    """one call that may go to either of two routines, depending on which way leads there"""
    routines = (lambda at: [literal(15, STACK), literal(8, TABLE), move(0, 4), any_of(1), branch("bf", "odd"), literal(3, at[1]),
                            branch("bra", "go"), NOP, label("odd"), literal(3, at[2]), label("go"), jsr(3), NOP, store(8, 0),
                            RTS, NOP], add_up, send)

    def test_both_are_called(self):
        p = self.program()
        self.assertEqual(p.calls(self.at[0]), self.at[1:])
        f = flow.Flow(p, self.cache)
        self.assertEqual((f.results(self.at[1]), f.results(self.at[2])), ({0}, {0}))
        self.assertEqual({program.REGISTER[q] for q in f.given(self.at[0])}, {"r4", "r5"})
        self.assertIn(f"c1 = (*one of(add_up, f_{self.at[2]:08X}))(r4, r5)", read.Reader(p, f).lift(self.at[0]))


class TestFloats(MadeUpGame):
    """fschg: a move takes two registers; frchg: the banks change places; ftrv: the other bank is a matrix"""
    # fschg; fmov @r4,dr4; fschg; ftrv xmtrx,fv4; fmov.s fr5,@r4
    # frchg; fmov.s @r4,fr0; frchg; ftrv xmtrx,fv4; fmov.s fr5,@r4
    routines = (lambda at: [literal(1, at[1]), jsr(1), NOP, 0xF3FD, 0xF448, 0xF3FD, 0xF5FD, 0xF45A, RTS, NOP],
                lambda at: [0xFBFD, 0xF048, 0xFBFD, 0xF5FD, 0xF45A, RTS, NOP])

    def test_a_pair_then_the_matrix(self):
        text = self.text(self.at[0])
        self.assertRegex(text, r"v\d = XMTRX \* \(\?r4\[0\], \?r4\[4\], \?f6, \?f7\)")

    def test_a_matrix_loaded_in_the_other_bank(self):
        text = self.text(self.at[1])
        self.assertRegex(text, r"v1 = matrix\(r4\[0\], x1, .*, x15\) \* \(f4, f5, f6, f7\)")
        self.assertIn("r4[0] = v1.y", text)
        self.assertRegex(text, r"^add_up\(r4, f4, f5, f6, f7, XMTRX\) returns XMTRX")

    def test_a_matrix_counts_as_a_result_where_it_is_read(self):
        f = flow.Flow(self.program(), self.cache)
        self.assertEqual((f.results(self.at[1]) & flow.MATRIX, f.results(self.at[0])), (flow.MATRIX, set()))
        self.game = dataclasses.replace(self.game, idle=((self.at[0], " ".join(f"x{i}" for i in range(16))),))
        self.assertEqual(flow.Flow(self.program(), self.cache).results(self.at[1]) & flow.MATRIX, set())


class TestStack(MadeUpGame):
    """a routine whose address waits on the stack while another call loses the register it was in"""
    routines = (lambda at: [literal(15, STACK), literal(3, at[1]), jsr(3), NOP, RTS, NOP],
                lambda at: [PUSH_PR, literal(3, at[2]), push(3), jsr(3), NOP, fetch(3, 15), jsr(3), NOP, add(15, 4), POP_PR,
                            RTS, NOP], nothing)

    def test_the_second_call_is_known_too(self):
        self.assertEqual(self.program().calls(self.at[1]), [self.at[2]] * 2)

    def test_how_much_stack_it_takes(self):
        self.assertEqual([self.program().frame(a) for a in self.at], [0, 8, 0])
        self.assertIn(" bytes, 8 of stack", self.text(self.at[1]))


class TestHelper(MadeUpGame):
    """one of the compiler's own helpers in the library: the code that calls it knows that it leaves r7 alone"""
    routines = (lambda at: [literal(15, STACK), literal(7, at[1]), jsr(7), NOP, jsr(7), NOP, RTS, NOP],
                lambda at: [fetch(0, 5), RTS, store(4, 0)])

    def test_what_a_call_loses(self):
        self.game = dataclasses.replace(self.game, code=(BASE, self.at[1]))
        p = self.program()
        self.assertEqual((p.lost((self.at[1],)), p.lost((self.at[0],)), p.lost(())), ({0}, program.LOST, program.LOST))
        self.assertEqual(p.calls(self.at[0]), [self.at[1]] * 2)
        self.assertEqual({program.REGISTER[q] for q in flow.Flow(p, self.cache).given(self.at[0])}, {"r4", "r5"})


class TestProduct(MadeUpGame):
    """the register of a product is a result where a caller reads it. Who puts it away and takes it back reads nothing."""
    routines = (lambda at: [literal(15, STACK), literal(3, at[1]), jsr(3), NOP, PRODUCT_TO_R0, literal(3, at[2]), jsr(3), NOP,
                            RTS, NOP],
                lambda at: [times(5, 4), RTS, NOP],
                lambda at: [PUSH_MACL, times(5, 4), POP_MACL, RTS, NOP])

    def test_where_it_is_read(self):
        f = flow.Flow(self.program(), self.cache)
        self.assertEqual((f.results(self.at[1]), f.results(self.at[2])), ({program.MACL}, set()))
        self.assertEqual({program.REGISTER[q] for q in f.given(self.at[2])}, {"r4", "r5"})


class TestTable(MadeUpGame):
    def write(self, name, text):
        (self.root / "port" / name).write_text(text)

    def test_table_and_revision(self):
        self.run_tool("map", self.boot, "--cache", self.cache)
        self.write("a.c", PORT.format(self.at[1], self.at[2]))
        self.assertEqual(self.run_tool("table", "--check"), (1, "out of date: port.csv, revision.h; run python3 -B "
                                                                "tools/made_up.py table\n"))
        self.assertEqual(self.run_tool("table"), (0, "port.csv: 2 routines\n"))
        self.assertEqual(self.run_tool("table", "--check"), (0, "up to date\n"))
        self.assertEqual((self.root / "port.csv").read_text(),
                         "address,function\n" + "".join(f"{a:08x},port_{a:08x}\n" for a in self.at[1:3]))
        before = (self.root / "port/revision.h").read_text()
        self.assertRegex(before, r"#define MADE_UP_REVISION 0x[0-9a-f]{8}u\n")
        self.write("a.c", PORT.format(self.at[1], self.at[2]) + "/* changed */\n")
        self.run_tool("table")
        self.assertNotEqual((self.root / "port/revision.h").read_text(), before)
        counts, files = table.coverage(self.game)
        self.assertEqual((counts["done"][0], counts["needed"][0], files["a.c"][0]), (2, 4, 2))
        self.assertRegex(self.run_tool("coverage")[1], r"In C: +2 of 4 routines")
        # What native code replaces is not ours, and a routine that nobody calls does not count.
        (self.root / "others.csv").write_text(f"address,function\n{self.at[3]:08x},someone_else\n")
        self.game = dataclasses.replace(self.game, not_reached=(self.at[2],))
        self.run_tool("map", self.boot, "--cache", self.cache)
        self.assertRegex(self.run_tool("coverage")[1], r"In C: +1 of 3 routines.*\nNative code: +1 more, .*: replaced by others.csv\n"
                                                       r"Never used: +1 others, .* 1 of those are in C as well\.\n")

    def test_what_a_port_line_may_not_say(self):
        for text, wrong in ((f"PORT({self.at[1]:08X}) {{}}\n", "eight lower-case digits"),
                            (f"PORT(0x{self.at[1]:08x}) {{}}\n", "eight lower-case digits"),
                            (f"PORT({BASE - 16:08x}) {{}}\n", "outside the game's code"),
                            (f"PORT({self.at[1]:08x}) {{}}\n" * 2, "is in a.c and in a.c")):
            with self.subTest(text):
                self.write("a.c", text)
                with self.assertRaisesRegex(ValueError, wrong):
                    table.table_text(self.game)
        self.write("a.c", f"PORT({self.at[1]:08x}) {{}}\n")
        (self.root / "others.csv").write_text(f"address,function\n{self.at[1]:08x},someone_else\n")
        with self.assertRaisesRegex(ValueError, "already replaced by others.csv"):
            table.table_text(self.game)

    def test_a_routine_behind_a_native_one(self):
        """The one that stands in front of it calls ours itself. So the port's table does not have it."""
        self.write("a.c", f"PORT({self.at[1]:08x}) {{}}\nPORT({self.at[2]:08x}) {{}}\n")
        behind = dataclasses.replace(self.game, behind=(self.at[1],))
        with self.assertRaisesRegex(ValueError, f"{self.at[1]:08x} is to be behind a native replacement, and there is none"):
            table.table_text(behind)
        (self.root / "others.csv").write_text(f"address,function\n{self.at[1]:08x},someone_else\n")
        self.assertEqual([line for line in table.table_text(behind).splitlines() if "port_" in line],
                         [f"{self.at[2]:08x},port_{self.at[2]:08x}"])

    def test_the_number_is_in_one_file(self):
        self.write("a.c", f"PORT({self.at[1]:08x}) {{}}\n")
        with self.assertRaisesRegex(ValueError, r"PORT_REVISION\(MADE_UP_REVISION\) .* it is in none"):
            table.written(self.game)
        for name in ("a.c", "b.c"):
            self.write(name, "PORT_REVISION(MADE_UP_REVISION)\n")
        with self.assertRaisesRegex(ValueError, "it is in a.c, b.c"):
            table.written(self.game)


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("cc"), "needs Linux and a C compiler")
class Building(MadeUpGame):
    def setUp(self):
        super().setUp()
        self.disc = self.folder / "disc"
        self.disc.mkdir()
        (self.disc / "track03.iso").write_bytes(bytes(16 * 2048))
        (self.disc / "disc.toc").write_text("3 data 45000 16 track03.iso\n")
        self.run_tool("map", self.boot, "--cache", self.cache)

    def outcome(self, command, text, *more):
        (self.root / "port/a.c").write_text(text)
        self.run_tool("table")
        return self.run_tool(command, self.boot, self.disc, "--work", self.folder / "work", *more)


class TestCheck(Building):
    """builds the made-up game with its port: about a minute"""

    def test_a_right_port_and_wrong_ones(self):
        right, outcome = PORT.format(self.at[1], self.at[2]), self.outcome
        status, said = outcome("check", right)
        self.assertEqual(status, 0, said)
        self.assertRegex(said, r"2 routines in C: 2 compared in [\d,]{5,} calls, \d+ of them with an interrupt or timer event")
        self.assertIn("Never compared: none", said)
        self.assertIn("enter 4 of the 4 routines the game can reach, 100% of their bytes", said)

        # What a run came to is kept, so a check that was stopped goes on where it was: here with something else in what is kept.
        kept = list((self.folder / "work/compared").glob("*/*"))
        self.assertTrue(kept)
        for file in kept:
            file.write_bytes(gzip.compress(re.sub(rb"(port check total: \w{8} \S+ \d+ \d+ \d+) 0 ", rb"\1 3 ", gzip.decompress(file.read_bytes()))))
        status, said = outcome("check", right)
        self.assertEqual(status, 1, said)
        self.assertIn("a.c: 3 differences", said)
        for file in kept:
            file.unlink()
        status, said = outcome("check", right)
        self.assertEqual(status, 0, said)

        status, said = outcome("runs", right)
        self.assertEqual(status, 0, said)
        self.assertRegex(said, r"short: \d+ frames, all the same\n")

        if shutil.which("gcov"):
            rare = right.replace("        SPEND(5);\n", "        SPEND(5);\n        if (n == 99999999u)\n            sum = 1;\n")
            for text, left in ((rare, r" Not these:\n  a\.c: 12\n$"), (right, "$")):
                status, said = outcome("check", text, "--lines")
                self.assertEqual(status, 0, said)
                self.assertRegex(said, r"Lines of the port that were played: \d+ of \d+\.?" + left)

        for old, new, seen in (
                ("sum += *VIEW(uint32_t, table) + n;", "sum += *VIEW(uint32_t, table) + (n == 99 ? 0 : n);", "result r"),
                ("*EDIT(uint32_t, table + 4u) = sum;", "if (n != 7) *EDIT(uint32_t, table + 4u) = sum;", "word 8c2000"),
                ("SPEND(5);", "SPEND(4);", "takes"),
                ("kr_read32(c, 0xA05F8000u);", f"kr_read32(c, 0xA05F8000u); CALL(0x{self.at[3]:08x}u);",
                 f"Ours entered         {self.at[2]:08x} {self.at[3]:08x}"),
                ("kr_read32(c, 0xA05F8000u)", "0x17FD11DBu", "accesses to the hardware"),
                ("b->number = c->r[4];", "b->number = 0;", "store queues")):
            with self.subTest(new):
                self.assertIn(old, right)
                status, said = outcome("check", right.replace(old, new))
                self.assertEqual(status, 1, said)
                self.assertIn(seen, said)
        status, said = outcome("runs", right.replace("(n & 7u) + 1u", "(n & 7u) + (n == 300 ? 2u : 1u)"))
        self.assertEqual(status, 1, said)
        self.assertRegex(said, r"different from frame 3, in clock")     # 300 is called before the third time 256 divides it

    def test_where_two_runs_differ(self):
        def state(name, registers=(), words=(), sound=0):
            cpu = [0] * 100
            cpu[15] = 0x8D000000 - 64                                   # the stack pointer
            for register, value in registers:
                cpu[check.state_diff.CONTEXT.index(register)] = value
            ram = bytearray(16 << 20)
            for address, value in words:
                struct.pack_into("<I", ram, address & 0xFFFFFF, value)
            parts = (("cpu", struct.pack("<100I", *cpu)), ("ram", bytes(ram)), ("sound", bytes([sound])))
            data = b"KRSTATE1" + struct.pack("<II", 1, len(parts))
            for part, content in parts:
                data += bytes([len(part)]) + part.encode() + b"\x01" + struct.pack("<Q", len(content)) + content
            (self.folder / name).write_bytes(data)
            return self.folder / name

        one = state("one")
        dead = 0x8D000000 - 128                                         # below the stack pointer
        two = state("two", (("r3", 1), ("xf2", 1), ("fr13", 1)), ((dead, 1), (0x8C100000, 1), (0x8C200010, 1)), sound=1)
        self.assertEqual(check.different((one, one), []), [])
        self.assertEqual(check.different((one, two), ["matrix"]), ["fr13", "8c100000-8c100001", "8c200010-8c200011", "sound"])
        self.assertEqual(check.different((one, two), ["8c100000-8c100004"]), ["fr13", "xf2", "8c200010-8c200011", "sound"])
        three = state("three", words=((0x8D000000 - 32, 1),))           # on the stack that is in use
        self.assertEqual(check.different((one, three), []), ["8cffffe0-8cffffe1"])
        self.assertEqual(check.different((one, two), ["matrix"], 0x8C200020), ["8c100000-8c100001", "8cffff80-8cffff81", "sound"])

    def test_adding_up_reports(self):
        log = ("port check total: 8c06b300 lists.c 10 7 1 0 0 0 1 24\n"
               "port check: 8c06b4e0 lists.c, call 3: word 8c001000 is 00000001, ours 00000002\n"
               "port check total: 8c06b4e0 lists.c 5 5 0 1 0 3 0 24\nport check unmarked: 2\n"
               "port check entered: 8c06b300 8c06b4e0\n")
        totals, notes, unmarked, entered, where = check.add_up({"a": log, "b": log})
        self.assertEqual(totals[0x8C06B300], check.Total("lists.c", 20, 14, 2, 0, 0, 0, 2, 24))
        self.assertEqual((totals[0x8C06B4E0].wrong, totals[0x8C06B4E0].other_stack, len(notes), unmarked, len(entered)), (2, 6, 2, 4, 2))
        self.assertEqual(where[0x8C06B300], {"a": 10, "b": 10})


class TestWaiting(Building):
    """a routine that goes on while frames go by: what it works with is on the game's stack and in its registers, and the C
    has it elsewhere. A run is the same all the same, and can go back into the middle of it."""
    routines = (lambda at: [literal(15, STACK), imm(8, 0), label("again"), move(4, 8), literal(1, at[1]), jsr(1), NOP,
                            branch("bra", "again"), add(8, 1)],
                lambda at: [push(8), PUSH_PR, move(8, 4), literal(1, at[2]), jsr(1), NOP, literal(2, RESULT), store(2, 8, 4),
                            literal(1, at[2]), jsr(1), NOP, imm(1, 100), label("turn"), dt(1), branch("bf", "turn"),
                            literal(2, RESULT), store(2, 8), POP_PR, RTS, pop(8)], nothing)
    text = """PORT({0:08x}) {{
    ENTER(0x{0:08x}u);
    uint32_t n = c->r[4], *result = EDIT(uint32_t, 0x8C200100u);
    CALL(0x{1:08x}u);
    result[1] = n;
    CALL(0x{1:08x}u);
    for (unsigned left = 100; --left;) SPEND(2);
    result[0] = n;
}}
"""

    def setUp(self):
        super().setUp()
        self.game = dataclasses.replace(self.game, frame=self.at[2],
                                        cases=lambda: {"short": (100_000, {}), "long": (100_000_000, {})})
        self.right = HEAD + self.text.format(*self.at[1:3])

    def test_every_frame_is_compared(self):
        status, said = self.outcome("runs", self.right, "--cases", "short")
        self.assertEqual(status, 0, said)
        self.assertRegex(said, rf"\nshort: (\d+) frames, all the same; C waits at \1 of them \({self.at[1]:08x}\)\n")
        # What is only wrong while it waits, no check of a call can see.
        wrong = self.right.replace("result[1] = n;", "result[1] = n + (n == 20);").replace("result[0] = n;", "result[0] = result[1] = n;")
        self.assertEqual(self.outcome("check", wrong, "--cases", "short")[0], 0)
        status, said = self.outcome("runs", wrong, "--cases", "short")
        self.assertEqual(status, 1, said)
        self.assertRegex(said, r"different from frame 42, in 8c200104-8c200105; C waits at")

    def test_going_back(self):
        status, said = self.outcome("rewind", self.right, "--cases", "long")
        self.assertEqual(status, 0, said)
        self.assertRegex(said, r"long: the same, \d+ safe points; \d+ rewinds of 8 safe points; \d+ safe points gone through again, "
                               r"each the same; a routine in C waited at \d+; 0 pages written and not marked\n")
        forgets = self.right.replace("PORT(", "static uint32_t calls;\nPORT(", 1).replace("result[0] = n;", "result[0] = n;\n    result[2] = ++calls;")
        behind = self.right.replace("result[0] = n;", "result[0] = n;\n    ((uint32_t *)(uintptr_t)VIEW(uint32_t, 0x8C400000u))[0] = n;")
        for wrong, seen in ((forgets, r"differs when gone through again \(what the game observes\)"),
                            (behind, r"[1-9]\d* pages written and not marked")):
            status, said = self.outcome("rewind", wrong, "--cases", "long")
            self.assertEqual(status, 1, said)
            self.assertRegex(said, "long: NOT THE SAME, .*" + seen)

    def test_one_that_never_returns(self):
        """is left to `runs`: `check` plays the original, and compares what that calls"""
        self.game = dataclasses.replace(self.game, waits=(self.at[1],))
        inner = f"PORT({self.at[2]:08x}) {{\n    ENTER(0x{self.at[2]:08x}u);\n}}\n"
        status, said = self.outcome("check", self.right + inner, "--cases", "short")
        self.assertEqual(status, 0, said)
        self.assertRegex(said, rf"2 routines in C: 1 compared in .* Never compared: {self.at[1]:08x}\.")


class TestTasks(Building):
    """routines that wait, so that the CPU goes to another task: each has a stack of its own, and the first word of the table is
    where the other one's is. A task's return address and r8 are on top of it."""
    routines = (lambda at: [literal(15, STACK), imm(8, 0), literal(1, STACK - 0x10000), store(1, 8), literal(2, at[2]),
                            store(1, 2, 4), literal(2, TABLE), store(2, 1), label("again"), move(4, 8), literal(1, at[1]), jsr(1),
                            NOP, literal(1, at[5]), jsr(1), NOP, literal(1, at[4]), jsr(1), NOP, branch("bra", "again"), add(8, 1)],
                # waits every other time
                lambda at: [push(8), PUSH_PR, move(8, 4), literal(2, RESULT), store(2, 8), move(0, 4), any_of(1),
                            branch("bf", "on"), literal(1, at[3]), jsr(1), NOP, label("on"), literal(2, RESULT), store(2, 8, 4),
                            POP_PR, RTS, pop(8)],
                lambda at: [literal(8, RESULT + 8), label("again"), fetch(2, 8), add(2, 1), store(8, 2), literal(1, at[3]), jsr(1),
                            NOP, branch("bra", "again"), NOP],
                # the CPU for the other one
                lambda at: [PUSH_PR, push(8), literal(1, TABLE), fetch(2, 1), store(1, 15), move(15, 2), pop(8), POP_PR, RTS, NOP],
                nothing,
                # always waits
                lambda at: [PUSH_PR, literal(1, at[3]), jsr(1), NOP, POP_PR, RTS, NOP])
    text = """PORT({2:08x}) {{
    ENTER(0x{2:08x}u);
    FRAME(4);
    CALL(0x{1:08x}u);
}}
PORT({0:08x}) {{
    ENTER(0x{0:08x}u);
    FRAME(8);
    uint32_t n = c->r[4], *result = EDIT(uint32_t, 0x8C200100u);
    result[0] = n;
    if (!(n & 1u)) CALL(0x{1:08x}u);
    result[1] = n;
}}
"""

    def test_calls_that_wait_are_for_runs(self):
        self.game = dataclasses.replace(self.game, frame=self.at[4], cases=lambda: {"short": (100_000, {})})
        right = HEAD + self.text.format(self.at[1], self.at[3], self.at[5])
        # What goes wrong while it waits, no check of a call can see.
        for text, status in ((right, 0), (right.replace("result[1] = n;", "result[1] = n + (n == 40);"), 1)):
            found, said = self.outcome("check", text)
            self.assertEqual(found, 0, said)
            self.assertRegex(said, r"2 routines in C: 1 compared in [\d,]{3,} calls")
            self.assertIn(f"Never compared: none. For runs alone, since other tasks run meanwhile: {self.at[5]:08x}. (", said)
            found, said = self.outcome("runs", text)
            self.assertEqual(found, status, said)
        self.assertIn("different from frame 41, in 8c200104-8c200105", said)


class TestBootRom(Building):
    """a routine that has the boot ROM ask the drive something: it is given another number every time"""
    routines = (lambda at: [literal(15, STACK), imm(8, 0), label("again"), literal(1, at[1]), jsr(1), NOP, literal(2, RESULT),
                            store(2, 0), literal(1, at[2]), jsr(1), NOP, branch("bra", "again"), add(8, 1)],
                lambda at: [PUSH_PR, push(8), literal(8, DRIVE), fetch(8, 8), add(15, -16), imm(4, 24), imm(5, 0), imm(6, 0),
                            jsr(8), imm(7, 0), move(4, 0), push(0), move(5, 15), add(5, 4), imm(6, 0), jsr(8), imm(7, 1), pop(0),
                            fetch(1, 15), plus(0, 1), add(15, 16), pop(8), POP_PR, RTS, NOP], nothing)

    def test_a_right_port_and_wrong_ones(self):
        self.game = dataclasses.replace(self.game, frame=self.at[2])
        right = ASKS.format(self.at[1])
        status, said = self.outcome("check", right)
        self.assertEqual(status, 0, said)
        self.assertRegex(said, r"1 routines? in C: 1 compared in [\d,]{3,} calls")
        for old, new, seen in (("ask(c, number, IN_FRAME(0), 1);", "ask(c, number, 0, 1);", "calls of the boot ROM, at"),
                               ("ask(c, number, IN_FRAME(0), 1);", "", "number of calls of the boot ROM")):
            with self.subTest(new):
                status, said = self.outcome("check", right.replace(old, new))
                self.assertEqual(status, 1, said)
                self.assertIn(seen, said)


HEAD = '#include "kr/kr_port.h"\n#include "revision.h"\nPORT_REVISION(MADE_UP_REVISION)\n'


class TestWhereTheStackIs(Building):
    """a library that takes longer for some places on the stack than for others. The checker says who leads there with another
    stack pointer, also where that makes no difference in this run."""
    routines = (lambda at: [literal(15, STACK), literal(1, at[1]), jsr(1), NOP, literal(1, at[3]), jsr(1), NOP, imm(0, 0),
                            branch("bf", "never"), label("never"), literal(1, at[1]), jsr(1), NOP, branch("bra", "never"), NOP],
                lambda at: [PUSH_PR, add(15, -8), literal(1, at[2]), jsr(1), NOP, add(15, 8), POP_PR, RTS, NOP],
                lambda at: [PUSH_PR, push(8), literal(1, at[4]), jsr(1), NOP, pop(8), POP_PR, RTS, NOP], nothing, nothing)

    def port(self, first, second):
        outer, inner, _, library = self.at[1:5]
        return (f"{HEAD}static void inner(kr_ctx *c) {{\n    ENTER(0x{inner:08x}u);\n    {second}\n    CALL(0x{library:08X}u);\n}}\n"
                f"PORT({inner:08x}) {{ inner(c); }}\n"
                f"PORT({outer:08x}) {{\n    ENTER(0x{outer:08x}u);\n    {first}\n    inner(c);\n}}\n")

    def test_who_leads_there_with_another_one(self):
        outer, inner, frame, library = self.at[1:5]
        self.game = dataclasses.replace(self.game, frame=frame, code=(BASE, library), stack_matters=(library,))
        status, said = self.outcome("check", self.port("FRAME(12);", "FRAME(8);"))
        self.assertEqual(status, 0, said)
        self.assertIn("Another stack pointer: 0.", said)
        for first, second, ours in (("FRAME(12);", "", (12, 0)), ("", "FRAME(8);", (0, 8)), ("", "", (0, 0))):
            with self.subTest(first + second):
                status, said = self.outcome("check", self.port(first, second))
                self.assertEqual(status, 1, said)
                self.assertRegex(said, rf"{outer:08x} a\.c leads to {library:08x} with another stack pointer\n.*"
                                       rf"The original {outer:08x} \(12\) {inner:08x} \(8\) {library:08x}\n.*"
                                       rf"Ours +{outer:08x} \({ours[0]}\) {inner:08x} \({ours[1]}\) {library:08x}\n")
        self.game = dataclasses.replace(self.game, stack_matters=())    # Nobody has said that it matters.
        status, said = self.outcome("check", self.port("", ""))
        self.assertEqual(status, 0, said)


class TestTwoWaysToTheSame(Building):
    """One routine leads to such a library twice, and between that another one does as well. Its C does without the library, as it
    may: then the second of the two is still compared with the original's second."""
    routines = (lambda at: [literal(15, STACK), label("again"), literal(1, at[1]), jsr(1), NOP, literal(1, at[4]), jsr(1), NOP,
                            branch("bra", "again"), NOP],
                lambda at: [PUSH_PR, literal(1, at[2]), jsr(1), NOP, literal(1, at[3]), jsr(1), NOP, literal(1, at[2]), jsr(1), NOP,
                            POP_PR, RTS, NOP],
                lambda at: [PUSH_PR, literal(1, at[5]), jsr(1), NOP, POP_PR, RTS, NOP],
                lambda at: [PUSH_PR, add(15, -8), literal(1, at[5]), jsr(1), NOP, add(15, 8), POP_PR, RTS, NOP], nothing, nothing)

    def test_one_that_is_left_out(self):
        outer, twice, between, frame, library = self.at[1:6]
        self.game = dataclasses.replace(self.game, frame=frame, code=(BASE, library), stack_matters=(library,))
        for takes, leaves_out, status in ((4, False, 0), (4, True, 0), (8, True, 1), (0, True, 1)):
            with self.subTest(takes=takes, leaves_out=leaves_out):
                gone, said = self.outcome("check", (
                    f"{HEAD}static void twice(kr_ctx *c) {{\n    ENTER(0x{twice:08x}u);\n    FRAME({takes});\n    CALL(0x{library:08X}u);\n}}\n"
                    f"static void between(kr_ctx *c) {{\n    ENTER(0x{between:08x}u);\n    FRAME(12);\n    "
                    f"{'ENTER' if leaves_out else 'CALL'}(0x{library:08X}u);\n}}\n"
                    f"PORT({outer:08x}) {{\n    ENTER(0x{outer:08x}u);\n    FRAME(4);\n    twice(c);\n    between(c);\n    twice(c);\n}}\n"))
                self.assertEqual(gone, status, said)
                self.assertEqual(status, int("another stack pointer\n" in said), said)


class TestLeftToChance(Building):
    """what the original leaves to chance: a word that it copies too much, a result that nobody reads, an argument that the
    game forgets, and a word on its stack that nobody has written"""
    routines = (lambda at: [literal(15, STACK), one(4), imm(8, 0), label("again"), literal(4, TABLE), literal(1, at[1]), jsr(1),
                            NOP, move(4, 8), move(0, 8), low_bits(1), move(5, 0), literal(1, at[2]), jsr(1), NOP, literal(2, RESULT),
                            store(2, 0), literal(4, RESULT + 16), literal(1, at[3]), jsr(1), NOP, literal(4, RESULT + 20),
                            literal(1, at[5]), jsr(1), NOP, literal(1, at[4]), jsr(1), NOP, branch("bra", "again"), add(8, 1)],
                # three words, and one from the stack
                lambda at: [push(8), pop(1), imm(1, 5), store(4, 1), store(4, 1, 4), store(4, 1, 8), add(15, -4), fetch(2, 15),
                            add(15, 4), RTS, store(4, 2, 12)],
                # 7, or if its second argument is even whatever its first one is
                lambda at: [move(0, 5), any_of(1), branch("bf", "told"), RTS, move(0, 4), label("told"), RTS, imm(0, 7)],
                lambda at: [RTS, store_float(4, 4)], nothing,
                lambda at: [add(15, -4), fetch(2, 15), add(15, 4), RTS, store(4, 2)])

    def port(self):
        words, tell, shade, _, find = self.at[1:6]
        return (f"{HEAD}PORT({words:08x}) {{\n    ENTER(0x{words:08x}u);\n    uint32_t *to = kr_port_edit(c->r[4], 12);\n"
                "    to[0] = to[1] = to[2] = 5;\n}\n"
                f"PORT({tell:08x}) {{\n    ENTER(0x{tell:08x}u);\n    c->r[0] = c->r[5] & 1 ? 7 : 0;\n}}\n"
                f"PORT({shade:08x}) {{\n    ENTER(0x{shade:08x}u);\n    float f = UNSET(4, 0.0f);\n"
                "    *EDIT(float, c->r[4]) = f;\n}\n"
                f"PORT({find:08x}) {{\n    ENTER(0x{find:08x}u);\n    FRAME(4);\n    UNSET_ROOM(IN_FRAME(0), 4);\n"
                "    *EDIT(uint32_t, c->r[4]) = *VIEW(uint32_t, IN_FRAME(0));\n}\n")

    def test_each_has_to_be_said(self):
        words, tell, shade, frame, find = self.at[1:6]
        said_all = dataclasses.replace(self.game, frame=frame, spare={words: (4, 12)}, unread={tell: (0,)}, unset=(shade, find))
        self.game = said_all
        status, said = self.outcome("check", self.port())
        self.assertEqual(status, 0, said)
        for field, routine, seen in (("spare", words, f"word {TABLE + 12:08x}"), ("unread", tell, "result r 00000000"),
                                     ("unset", shade, f"word {RESULT + 16:08x}"), ("unset", find, f"word {RESULT + 20:08x}")):
            with self.subTest(field):
                self.game = dataclasses.replace(said_all, **{field: type(getattr(said_all, field))()})
                status, said = self.outcome("check", self.port())
                self.assertEqual(status, 1, said)
                self.assertRegex(said, rf"{routine:08x} a\.c, call \d+: {seen}")

    def test_a_result_that_nobody_ever_reads(self):
        words, tell, shade, frame, find = self.at[1:6]
        always_0 = self.port().replace("c->r[5] & 1 ? 7 : 0", "0")
        for values, status in (((0,), 1), ((), 0)):
            with self.subTest(values):
                self.game = dataclasses.replace(self.game, frame=frame, spare={words: (4, 12)}, unread={tell: values}, unset=(shade, find))
                found, said = self.outcome("check", always_0)
                self.assertEqual(found, status, said)

    def test_calls_the_game_does_not_make(self):
        words, tell, _, frame = self.at[1:5]
        self.game = dataclasses.replace(self.game, frame=frame, spare={words: (4, 12)}, unread={tell: (0,)})
        self.outcome("check", self.port())
        _, log = check.play(self.game, self.folder / "work/port_check", argparse.Namespace(boot=self.boot, disc=self.disc), "short", {
            "PORT_CHECK": "check", "PORT_CHECK_SHOW": f"{tell:08x}", "PORT_CHECK_CALL":
            f"5 {words:x}(8c200200); 6 8c200300 = {tell:x}(1234,1) + 3; 7 8c200304 = [8c200300]; 7 [8c200200] + [8c200304]; "
            f"8 8c200308 = {tell:x}; 8 [8c200308](0,1); 8 0(0,1); 8 0 ? 8c200308 = 9; 8 1 ? [8c200308]"})
        said = re.findall(r"port check: frame (\d+): .*: ([0-9a-f]{8})\n", log)
        self.assertEqual([(frame, value) for frame, value in said][1:], [
            ("6", "0000000a"), ("7", "0000000a"), ("7", "0000000f"), ("8", f"{tell:08x}"), ("8", "00000007"),
            ("8", "00000000"), ("8", "00000000"), ("8", f"{tell:08x}")])
        self.assertRegex(log, rf"port check show: {tell:08x} in frame 6 from \w+ r4-7 00001234 00000001")


class TestLeftBehind(Building):
    """the multiplier's result, which the original leaves behind and nobody reads"""
    routines = (lambda at: [literal(15, STACK), imm(8, 0), label("again"), move(4, 8), literal(1, at[1]), jsr(1), NOP,
                            literal(2, RESULT), store(2, 0), literal(1, at[2]), jsr(1), NOP, branch("bra", "again"), add(8, 1)],
                lambda at: [imm(1, 3), times(4, 1), RTS, PRODUCT_TO_R0], nothing)

    def test_two_runs_are_the_same(self):
        self.game = dataclasses.replace(self.game, frame=self.at[2], cases=lambda: {"short": (100_000, {})})
        status, said = self.outcome("runs", f"{HEAD}PORT({self.at[1]:08x}) {{\n    ENTER(0x{self.at[1]:08x}u);\n"
                                    "    c->r[0] = c->r[4] * 3u;\n}\n")
        self.assertEqual(status, 0, said)
        self.assertRegex(said, r"short: [\d,]+ frames, all the same\n")

        # A run can have memory units: new ones, or those that another run has left.
        def cases():
            return {"first": (100_000, {"KR_MAPLE_MEMORY": ""}), "second": (100_000, {"KR_MAPLE_MEMORY": "first"})}
        self.game = dataclasses.replace(self.game, cases=cases)
        args = argparse.Namespace(boot=self.boot, disc=self.disc)
        logs = [check.play(self.game, self.folder / "work/port_check", args, case, {})[1] for case in cases()]
        self.assertEqual([re.search(r"memory unit in port A, socket 1: .*/A1.bin( \(new\))?\n", log).group(1) for log in logs],
                         [" (new)", None])
        self.assertEqual(*(re.findall("port check: unit A1.bin [0-9a-f]{64}", log) for log in logs))

        # What another run has left can also be changed first: here there are two of them then, and one has something else on it.
        def with_another(units):
            self.assertEqual(list(units), ["A1.bin"])
            return units | {"A2.bin": b"\1" + units["A1.bin"][1:]}
        self.game = dataclasses.replace(self.game, cases=lambda: cases() | {"third": (100_000, {"KR_MAPLE_MEMORY": ("first", with_another)})})
        log = check.play(self.game, self.folder / "work/port_check", args, "third", {})[1]
        self.assertEqual(re.findall(r"memory unit in port A, socket (\d): .*/A\d.bin\n", log), ["1", "2"])
        self.assertEqual(len(set(re.findall("port check: unit A[12].bin ([0-9a-f]{64})", log))), 2)


if __name__ == "__main__":
    unittest.main()
