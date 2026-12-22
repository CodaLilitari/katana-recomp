"""Show routines of a game as short pseudo-code, to understand them before writing them in C.

What this prints is made from the game's code: read it, never commit it. r8[1C] is the word 0x1C bytes into what r8
points to; .h and .b are the 16-bit and 8-bit ones, signed unless u16() or u8() is around them. g_1F1A60 is the word
at 0x8C1F1A60, &g_1F1A60 its address. s_14 is a place on the stack, a_0 one where the caller left an argument. A plus
or times with a dot after it is on floats. (+8) after a jump back is what the jump costs in cycles.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

import argparse
import collections
import csv
import functools
import re
import struct

from . import table
from .flow import Flow, KEPT, MATRIX, SWAP
from .program import (COUNT, FP, FPUL, GBR, MACH, MACL, MASK, PR, RAM, RAM_END, REGISTER, SP, STACK, SZ, T, XF, Program,
                      on_stack, pair, reads_nothing, signed, uses_and_sets)

WIDTH = {8: ".d", 4: "", 2: ".h", 1: ".b"}


def const(value):
    return "c", value & MASK


def as_float(value):
    return struct.unpack("<f", struct.pack("<I", value & MASK))[0]


def looks_float(value):
    size = abs(as_float(value))
    return value not in (0, 0x80000000) and (1e-6 < size < 1e9 and not value & 0xFF or
                                             1e-5 < size < 1e6 and value > 0x30000000 and not RAM <= value < RAM_END)


def is_op(e, *ops):
    return e[0] == "b" and e[1] in ops


def join(op, a, b):
    """an expression, folded where that makes address arithmetic readable"""
    if a[0] == b[0] == "c":
        x, y = a[1], b[1]
        folded = {"+": x + y, "-": x - y, "&": x & y, "|": x | y, "^": x ^ y, "*": x * y,
                  "<<": x << (y & 31), ">>u": x >> (y & 31)}.get(op)
        if folded is not None:
            return const(folded)
    if op == "-" and a == const(0):
        return "u", "-", b
    if b[0] == "c":
        if op == "-":
            return join("+", a, const(-b[1]))
        if op in ("<<>>u", "<<>>"):                                 # shift by a register: left, or right if negative
            return join("<<", a, b) if not b[1] >> 31 else join(">>u" if op[-1] == "u" else ">>", a, const(-b[1] & 31))
        if op == ">>u" and is_op(a, ">>u") and a[3][0] == "c" and a[3][1] + b[1] < 32:
            a, b = a[2], const(a[3][1] + b[1])
    if op in ("+", "&", "|", "^", "*") and a[0] == "c":
        a, b = b, a
    if op == "+" and b == const(0):
        return a
    if a == b and op in ("^", "-"):
        return const(0)
    if a == b and op in ("&", "|"):
        return a
    if b[0] == "c" and op in ("+", "<<") and is_op(a, op) and a[3][0] == "c":
        return join(op, a[2], const(a[3][1] + b[1]))
    if op == "+" and is_op(b, "+") and b[3][0] == "c":
        return join("+", join("+", a, b[2]), b[3])
    if op == "+" and is_op(a, "+") and a[3][0] == "c" and b[0] != "c":
        return join("+", join("+", a[2], b), a[3])
    if op == "<<" and is_op(a, "+") and a[3][0] == "c" and b[0] == "c":
        return join("+", join("<<", a[2], b), const(a[3][1] << (b[1] & 31)))
    return "b", op, a, b


def mentions_memory(e):
    return e[0] == "m" or any(isinstance(x, tuple) and mentions_memory(x) for x in e[1:])


def names(game, own_map=True):
    """{address: name} from the game's symbol tables and the port's list of routines"""
    found = {}
    for name in (*game.names, *((game.routines,) if own_map else ())):
        path = game.path(name)
        if path.is_file():
            with path.open(encoding="utf-8") as f:
                for row in csv.DictReader(line for line in f if not line.startswith("#")):
                    if row["name"]:
                        found.setdefault(int(row["address"], 16), row["name"])
    return found


class Reader:
    def __init__(self, program, flow):
        self.program, self.flow, self.name = program, flow, names(program.game)

    # ---- expressions as text ----------------------------------------------------------------------

    def constant(self, value, is_float=False, bits=False):
        value &= MASK
        known = self.name.get(value)
        if value in self.program.known:
            return known or f"f_{value:08X}"
        if known:
            return "&" + known
        if on_stack(value):
            return "&" + self.stack(value)
        if RAM <= value < RAM_END:
            text = self.program.text(value)
            return repr(text) if text else f"&g_{value & 0xFFFFFF:06X}"
        if is_float:
            return f"{as_float(value):.7g}f" if value else "0.0f"
        if abs(signed(value, 32)) < 4096:
            return str(signed(value, 32))
        return f"{as_float(value):.7g}f" if looks_float(value) and not bits else hex(value)

    @staticmethod
    def stack(address):
        return f"a_{address - STACK:X}" if address >= STACK else f"s_{STACK - address:X}"

    def show(self, e, is_float=False, outer=True):
        kind = e[0]
        if kind == "c":
            return self.constant(e[1], is_float)
        if kind == "v":
            return e[1]
        if kind == "m":
            return self.memory(e[1], e[2])
        if kind == "u":
            return f"{e[1]}{self.show(e[2], is_float, False)}"
        if kind == "f":
            whole = e[1] in ("float", "s8", "s16", "u8", "u16", "bits")
            return f"{e[1]}({', '.join(self.show(x, is_float and not whole) for x in e[2:])})"
        op = e[1]
        is_float, bits = op[-1] == ".", op in ("&", "|", "^", "<<", ">>u")
        a, b = (self.constant(x[1], bits=True) if bits and x[0] == "c" else self.show(x, is_float, False) for x in e[2:])
        if op == "+" and e[3][0] == "c" and signed(e[3][1], 32) < 0 and not RAM <= e[3][1] < RAM_END:
            op, b = "-", str((1 << 32) - e[3][1])
        return f"{a} {op} {b}" if outer else f"({a} {op} {b})"

    def memory(self, size, at):
        width = WIDTH[size]
        if at[0] == "c":
            address = at[1]
            if on_stack(address):
                return self.stack(address) + width
            if RAM <= address < RAM_END:
                return self.name.get(address, f"g_{address & 0xFFFFFF:06X}") + width
            return f"[{address:08X}]{width}"
        base, offset = (at[2], at[3][1]) if is_op(at, "+") and at[3][0] == "c" else (at, 0)
        near = signed(offset, 32)
        if abs(near) >= 0x1000000:
            return f"{self.constant(offset).removeprefix('&')}[{self.show(base)}]{width}"
        return f"{self.show(base, False, False)}[{'-' if near < 0 else ''}{abs(near):X}]{width}"

    # ---- one instruction ----------------------------------------------------------------------------

    def run(self, a, r, load, store, emit):
        """one instruction on the expressions the registers hold"""
        word, p = self.program.u16(a), self.program
        op, n, m, d, low = word >> 12, word >> 8 & 15, word >> 4 & 15, word & 15, word & 255
        strange = f"?? {word:04x} at {a:08X}"

        def extended(size, value):
            return value if size == 4 else ("f", f"s{8 * size}", value)

        if op == 0xE:
            r[n] = const(signed(low, 8))
        elif op == 0xD:
            value = p.u32(((a + 4) & ~3) + low * 4)
            r[n] = const(value) if value is not None else ("v", strange)
        elif op == 9:
            r[n] = const(signed(p.u16(a + 4 + low * 2), 16))
        elif op == 7:
            r[n] = join("+", r[n], const(signed(low, 8)))
        elif op == 1:
            store(4, join("+", r[n], const(d * 4)), r[m])
        elif op == 5:
            r[n] = load(4, join("+", r[m], const(d * 4)))
        elif op == 2:
            if d < 3:
                store(1 << d, r[n], r[m])
            elif d in (4, 5, 6):
                size, value = 1 << (d - 4), r[m]
                r[n] = join("+", r[n], const(-size))
                store(size, r[n], value)
            elif d == 8:
                r[T] = join("==", r[n] if n == m else join("&", r[n], r[m]), const(0))
            elif d in (9, 10, 11):
                r[n] = join({9: "&", 10: "^", 11: "|"}[d], r[n], r[m])
            elif d in (14, 15):
                part = "u16" if d == 14 else "s16"
                r[MACL] = join("*", ("f", part, r[n]), ("f", part, r[m]))
            elif d in (7, 12):
                r[T] = ("f", "div0s" if d == 7 else "cmpstr", r[n], r[m])
            else:
                r[n] = ("f", "xtrct", r[m], r[n])
        elif op == 3:
            if d in (0, 2, 3, 6, 7):
                r[T] = ("b", {0: "==", 2: ">=u", 3: ">=", 6: ">u", 7: ">"}[d], r[n], r[m])
            elif d in (8, 12):
                r[n] = join("-" if d == 8 else "+", r[n], r[m])
            elif d in (5, 13):
                kind = "high64u" if d == 5 else "high64"
                r[MACH], r[MACL] = ("f", kind, r[n], r[m]), join("*", r[n], r[m])
            elif d == 10:
                r[n], r[T] = ("u", "-", r[T]) if n == m else ("b", "-", ("b", "-", r[n], r[m]), r[T]), ("f", "borrow")
            elif d == 14:
                r[n], r[T] = ("b", "+", ("b", "+", r[n], r[m]), r[T]), ("f", "carry")
            elif d == 4:
                r[n], r[T] = ("f", "div1", r[n], r[m], r[T]), ("f", "divT")
            else:
                emit(strange)
        elif op == 6:
            size = {0: 1, 1: 2, 2: 4, 4: 1, 5: 2, 6: 4}.get(d)
            if d < 3:
                r[n] = extended(size, load(size, r[m]))
            elif d == 3:
                r[n] = r[m]
            elif size:
                value, r[m] = extended(size, load(size, r[m])), join("+", r[m], const(size))
                r[n] = value
            elif d in (7, 11):
                r[n] = ("u", "~" if d == 7 else "-", r[m])
            elif d == 10:
                r[n] = ("f", "negc", r[m], r[T])
            else:
                r[n] = ("f", {8: "swapb", 9: "swapw", 12: "u8", 13: "u16", 14: "s8", 15: "s16"}[d], r[m])
        elif op == 4:
            self.run_shift(word, r, load, store, emit, strange)
        elif op == 0:
            if d in (4, 5, 6):
                store(1 << (d - 4), join("+", r[n], r[0]), r[m])
            elif d in (12, 13, 14):
                size = 1 << (d - 12)
                r[n] = extended(size, load(size, join("+", r[m], r[0])))
            elif d == 7:
                r[MACL] = join("*", r[n], r[m])
            elif low == 0x29:
                r[n] = r[T]
            elif low in (0x1A, 0x0A, 0x5A, 0x2A, 0x12):
                r[n] = r[{0x1A: MACL, 0x0A: MACH, 0x5A: FPUL, 0x2A: PR, 0x12: GBR}[low]]
            elif low in (0x6A, 0x02):
                r[n] = ("v", "fpscr" if low == 0x6A else "sr")
            elif word in (0x18, 0x08, 0x19):
                r[T] = const(word == 0x18)
            elif low in (0x83, 0x93, 0xA3, 0xB3):
                emit(f"{'pref' if low == 0x83 else 'cache'}({self.show(r[n])})")
            elif low == 0xC3:
                store(4, r[n], r[0])
            elif word != 9:
                emit(strange)
        elif op == 8:
            if n in (0, 1):
                store(1 << n, join("+", r[m], const(d << n)), r[0])
            elif n in (4, 5):
                r[0] = extended(1 << (n - 4), load(1 << (n - 4), join("+", r[m], const(d << (n - 4)))))
            elif n == 8:
                r[T] = ("b", "==", r[0], const(signed(low, 8)))
        elif op == 0xC:
            if n == 7:
                r[0] = const(((a + 4) & ~3) + low * 4)
            elif n == 8:
                r[T] = ("b", "==", join("&", r[0], const(low)), const(0))
            elif n in (9, 10, 11):
                r[0] = join({9: "&", 10: "^", 11: "|"}[n], r[0], const(low))
            elif n < 3:
                store(1 << n, join("+", r[GBR], const(low << n)), r[0])
            elif n in (4, 5, 6):
                r[0] = extended(1 << (n - 4), load(1 << (n - 4), join("+", r[GBR], const(low << (n - 4)))))
            elif n == 3:
                emit(f"trapa({low})")
            else:
                emit(strange)
        elif op == 0xF:
            self.run_float(word, r, load, store, emit, strange)

    def run_shift(self, word, r, load, store, emit, strange):
        n, m, d, low = word >> 8 & 15, word >> 4 & 15, word & 15, word & 255
        left = {0x00: 1, 0x08: 2, 0x18: 8, 0x28: 16, 0x20: 1}.get(low)
        right = {0x01: 1, 0x09: 2, 0x19: 8, 0x29: 16, 0x21: 1}.get(low)
        special = {0x02: MACH, 0x12: MACL, 0x22: PR, 0x52: FPUL, 0x13: GBR, 0x06: MACH, 0x16: MACL, 0x26: PR, 0x56: FPUL,
                   0x17: GBR, 0x0A: MACH, 0x1A: MACL, 0x2A: PR, 0x5A: FPUL, 0x1E: GBR}.get(low)
        if left:
            if low in (0, 0x20):
                r[T] = ("b", "<", r[n], const(0))
            r[n] = join("<<", r[n], const(left))
        elif right:
            if low in (1, 0x21):
                r[T] = join("&", r[n], const(1))
            r[n] = join(">>" if low == 0x21 else ">>u", r[n], const(right))
        elif low == 0x10:
            r[n] = join("-", r[n], const(1))
            r[T] = ("b", "==", r[n], const(0))
        elif low in (0x11, 0x15):
            r[T] = ("b", ">=" if low == 0x11 else ">", r[n], const(0))
        elif low in (4, 5):
            r[n] = ("f", "rotl" if low == 4 else "rotr", r[n])
        elif low in (0x24, 0x25):
            r[n], r[T] = ("f", "rotcl" if low == 0x24 else "rotcr", r[n], r[T]), ("f", "bitout", r[n])
        elif d in (12, 13):
            r[n] = join("<<>>" if d == 12 else "<<>>u", r[n], r[m])
        elif low in (0x02, 0x12, 0x22, 0x52, 0x13, 0x62, 0x03):
            r[n] = join("+", r[n], const(-4))
            store(4, r[n], ("v", "fpscr" if low == 0x62 else "sr") if special is None else r[special])
        elif low in (0x06, 0x16, 0x26, 0x56, 0x17, 0x66, 0x07):
            value = load(4, r[n])
            if special is None:
                emit(f"{'fpscr' if low == 0x66 else 'sr'} = {self.show(value)}")
            else:
                r[special] = value
            r[n] = join("+", r[n], const(4))
        elif special is not None:
            r[special] = r[n]
        elif low in (0x6A, 0x0E):
            emit(f"{'fpscr' if low == 0x6A else 'sr'} = {self.show(r[n])}")
        else:
            emit(strange)

    def run_float(self, word, r, load, store, emit, strange):
        n, m, d, low = word >> 8 & 15, word >> 4 & 15, word & 15, word & 255
        fn, fm = FP + n, FP + m
        two = r[SZ] == const(1)
        into, out_of = (pair(n), pair(m)) if two else ([fn], [fm])

        def load_from(at):
            for i, q in enumerate(into):
                r[q] = load(4, join("+", at, const(4 * i)))

        def store_to(at):
            for i, value in enumerate([r[q] for q in out_of]):
                store(4, join("+", at, const(4 * i)), value, True)

        size = const(4 * len(into))
        if d < 4:
            r[fn] = ("b", "+-*/"[d] + ".", r[fn], r[fm])
        elif d in (4, 5):
            r[T] = ("b", "==." if d == 4 else ">.", r[fn], r[fm])
        elif d == 6:
            load_from(join("+", r[m], r[0]))
        elif d == 7:
            store_to(join("+", r[n], r[0]))
        elif d == 8:
            load_from(r[m])
        elif d == 9:
            load_from(r[m])
            r[m] = join("+", r[m], size)
        elif d == 10:
            store_to(r[n])
        elif d == 11:
            r[n] = join("-", r[n], size)
            store_to(r[n])
        elif d == 12:
            for q, value in zip(into, [r[q] for q in out_of]):
                r[q] = value
        elif d == 14:
            r[fn] = ("b", "+.", ("b", "*.", r[FP], r[fm]), r[fn])
        elif low == 0x0D:
            r[fn] = r[FPUL][2] if r[FPUL][:2] == ("f", "raw") else r[FPUL] if r[FPUL][0] == "c" else ("f", "bits", r[FPUL])
        elif low in (0x1D, 0x3D):
            r[FPUL] = ("f", "raw" if low == 0x1D else "trunc", r[fn])
        elif low == 0x2D:
            r[fn] = ("f", "float", r[FPUL])
        elif low == 0x4D:
            r[fn] = ("u", "-", r[fn])
        elif low in (0x5D, 0x6D, 0x7D):
            r[fn] = ("f", {0x5D: "fabs", 0x6D: "sqrtf", 0x7D: "rsqrt"}[low], r[fn])
        elif low in (0x8D, 0x9D):
            r[fn] = const(0 if low == 0x8D else 0x3F800000)
        elif low == 0xED:
            x, y = FP + (n & 3) * 4, FP + (n >> 2) * 4
            r[y + 3] = ("f", "dot4", *(r[y + i] for i in range(4)), *(r[x + i] for i in range(4)))
        elif word == 0xF3FD:
            r[SZ] = const(r[SZ][1] ^ 1) if r[SZ][0] == "c" else r[SZ]
        elif word == SWAP:
            for i in range(16):
                r[FP + i], r[XF + i] = r[XF + i], r[FP + i]
        elif low == 0xFD and n & 3 == 1:
            y = FP + (n >> 2) * 4
            matrix = [r[XF + i] for i in range(16)]
            by = "XMTRX" if all(e == ("v", REGISTER[XF + i]) for i, e in enumerate(matrix)) else \
                f"matrix({', '.join(self.show(e, True) for e in matrix)})"
            r[COUNT] += 1
            emit(f"v{r[COUNT]} = {by} * ({', '.join(self.show(r[y + i], True) for i in range(4))})")
            for i in range(4):
                r[y + i] = ("v", f"v{r[COUNT]}.{'xyzw'[i]}")
        elif low == 0xFD and not n & 1:
            r[fn], r[fn + 1] = ("f", "sin65536", r[FPUL]), ("f", "cos65536", r[FPUL])
        else:
            emit(strange)

    # ---- one routine --------------------------------------------------------------------------------

    @functools.lru_cache(None)
    def shape(self, routine):
        """({block: those that may follow}, {block: constants at its start}, {block: what is read from there on})"""
        blocks = self.flow.blocks(routine)
        _, constants = self.program.walk(routine, lambda a, word, regs: None, set(blocks))
        wanted, _ = self.flow.wanted(routine, self.flow.results(routine))
        return {b: after for b, (_, after, _) in blocks.items()}, constants, wanted

    def heading(self, routine):
        given, read = self.flow.given(routine), self.flow.results(routine)
        takes, gives = ([REGISTER[q] for q in sorted(some - MATRIX)] + ["XMTRX"] * bool(some & MATRIX) for some in (given, read))
        text = f"{self.constant(routine)}({', '.join(takes)})"
        if read:
            text += " returns " + ", ".join(gives)
        pointed = ", also called through a pointer" if routine in self.flow.pointed_at else ""
        stack = f", {self.program.frame(routine)} of stack" if self.program.frame(routine) else ""
        return f"{text}  // {routine:08X}, {self.program.size(routine)} bytes{stack}{pointed}"

    def lift(self, routine):
        nexts, _, _ = self.shape(routine)
        order, out = sorted(nexts), [self.heading(routine)]
        targets = {s for b in order for s in nexts[b]}
        counter = [0]                                               # temporaries and vectors, over the whole routine
        for index, start in enumerate(order):
            if start in targets:
                out.append(f" L{start & 0xFFFF:04X}:")
            following = order[index + 1] if index + 1 < len(order) else None
            out += ["   " + line for line in self.block(routine, start, following, counter)]
        return tidy(out)

    def block(self, routine, start, following, counter):
        p, limit = self.program, self.program.after(routine)
        nexts, constants, wanted = self.shape(routine)
        regs = {i: ("v", REGISTER[i]) for i in range(COUNT)}
        regs[COUNT] = counter[0]
        regs.update({q: const(v) for q, v in constants[start].items() if q >= 0})
        regs.update({~q: ("f", "one of", *map(const, v)) for q, v in constants[start].items() if q < 0})
        lines = []
        emit = lines.append

        def fresh(kind):
            regs[COUNT] += 1
            return f"{kind}{regs[COUNT]}"

        def steady(e, at):
            """does a value read from memory survive a store to `at` (None: a call)?"""
            if e[0] == "m":
                here = e[2][0] == "c" and on_stack(e[2][1])
                if at is None:
                    return here
                there = at[0] == "c" and on_stack(at[1])
                if here != there or e[2][0] == at[0] == "c":        # nothing is known to point into the stack
                    return e[2] != at
                return False
            return all(steady(x, at) for x in e[1:] if isinstance(x, tuple))

        def settle(at):
            """values held in registers that a store or a call would change get a name first"""
            for q in range(COUNT):
                e = regs[q]
                if mentions_memory(e) and not steady(e, at):
                    name = fresh("t")
                    for z in range(COUNT):
                        if regs[z] == e:
                            regs[z] = ("v", name)
                    emit(f"{name} = {self.show(e, FP <= q < T)}")

        def store(size, at, value, is_float=False):
            if start == routine and at[0] == "c" and on_stack(at[1]) and value[0] == "v" and value[1] in saved:
                return                                              # only put away, to be taken back at the end
            settle(at)
            emit(f"{self.memory(size, at)} = {self.show(value, is_float)}")

        def load(size, at):
            return "m", size, at

        def run(a):
            self.run(a, regs, load, store, emit)

        def call(where):
            targets = (where[1],) if where[0] == "c" else tuple(e[1] for e in where[2:]) if where[:2] == ("f", "one of") else ()
            if targets and p.known.issuperset(targets):
                takes = sorted(q for q in frozenset().union(*map(self.flow.given, targets)) if q < XF)
                gives = any(map(self.flow.results, targets))
            else:                                                   # whatever has been put where arguments go
                takes = [q for q in (*range(4, 8), *range(FP + 4, FP + 12))
                         if regs[q] not in (("v", REGISTER[q]), ("v", "?" + REGISTER[q]))]
                gives = True
            given = [self.show(regs[q], q >= FP) for q in takes]
            if targets and any(self.flow.given(to) & MATRIX for to in targets if to in p.known):
                matrix = [regs[XF + i] for i in range(16)]
                given.append("XMTRX" if all(e == ("v", REGISTER[XF + i]) for i, e in enumerate(matrix)) else
                             "matrix(" + ", ".join(self.show(e, True) for e in matrix) + ")")
            settle(None)
            result = fresh("c")
            name = self.constant(targets[0]) if len(targets) == 1 else f"(*{self.show(where)})"
            emit((f"{result} = " if gives else "") + f"{name}({', '.join(given)})")
            lost = p.lost(targets)
            for q in lost:
                regs[q] = ("v", "?" + REGISTER[q])
            regs[0], regs[FP] = ("v", result), ("v", result + "f") if FP in lost else regs[FP]

        saved = {REGISTER[q] for q in KEPT | {PR, GBR}}
        a, last, tail = start, start, None
        while tail is None:
            if a != start and a in nexts:
                tail = ("goto", a)
            elif a >= limit:
                tail = ("go on in", const(a))
            else:
                word = p.u16(a)
                op, n = word >> 12, word >> 8 & 15
                jump, is_call = p.leaves(word)
                branch = p.branches(word)
                if jump or is_call:
                    to = const(a + 4 + signed(word & 0xFFF, 12) * 2) if op in (0xA, 0xB) else \
                        join("+", regs[n], const(a + 4)) if word & 0xF0FF in (0x0003, 0x0023) else regs[n]
                    last = a + 2
                    if a in p.jumps:
                        run(a + 2)
                        tail = ("table", to, a)
                    elif word in (0x000B, 0x002B):
                        run(a + 2)
                        tail = ("return",)
                    else:
                        run(a + 2)
                        if is_call:
                            call(to)
                            a += 4
                        elif to[0] == "c" and routine <= to[1] < limit:
                            tail = ("goto", to[1])
                        else:
                            tail = ("go on in", to)
                elif branch:
                    condition, to = regs[T], a + 4 + signed(word & 255, 8) * 2
                    if branch[1]:
                        held = condition                             # the slot must not change what was compared
                        if mentions_memory(held):
                            name = fresh("t")
                            emit(f"{name} = {self.show(held)}")
                            held = ("v", name)
                        condition = held
                        run(a + 2)
                        a += 2
                    last = a
                    tail = ("if", condition, not branch[0], to, a + 2)
                else:
                    run(a)
                    a += 2

        def cost(to):
            return f"   (+{(last - to) // 2 + 1})" if to <= last else ""

        def place(to):
            return f"L{to & 0xFFFF:04X}" if routine <= to < limit else self.constant(to)

        if tail[0] in ("goto", "if", "table"):
            leaving = frozenset().union(*(wanted[s] for s in nexts[start]))
            changed = [(q, regs[q]) for q in sorted(leaving) if q not in (SP, SZ) and regs[q] != ("v", REGISTER[q]) and
                       not all(q in constants[s] for s in nexts[start])]
            texts = {q: self.show(e, FP <= q < T) for q, e in changed}
            clash = any(re.search(rf"\b{REGISTER[q]}\b", text) for q in texts for z, text in texts.items() if z != q)
            condition = self.show(tail[1]) if tail[0] == "if" else ""
            if any(re.search(rf"\b{REGISTER[q]}\b", condition) for q in texts):
                emit(f"cond = {condition}")
                condition = "cond"
            if texts:
                together = "; ".join(f"{REGISTER[q]} = {text}" for q, text in texts.items())
                emit("{ " + together + " } // together" if clash else together)
            if tail[0] == "if":
                other = "" if tail[4] == following else f" else goto {place(tail[4])}"
                emit(f"{'unless' if tail[2] else 'if'} {condition} goto {place(tail[3])}{other}{cost(tail[3])}")
            elif tail[0] == "goto" and tail[1] != following:
                emit(f"goto {place(tail[1])}{cost(tail[1])}")
            elif tail[0] == "table":
                emit(f"goto one of {' '.join(place(to) for to in p.jumps[tail[2]]) or '?'}, by {self.show(tail[1])}")
        else:
            if tail[0] == "go on in":
                call(tail[1])
            read = self.flow.results(routine)
            values = [self.show(regs[q], q >= FP) for q in (0, FP) if q in read]
            emit(" ".join(["return", ", ".join(values)]).rstrip())
        counter[0] = regs[COUNT]
        return lines


def tidy(lines):
    """drop the temporaries nobody reads and the labels nobody jumps to, and put equal stores in a row together"""
    out, last = [], None
    for line in lines:
        m = re.match(r"   (\w+)\[([0-9A-F]+)\](\.\w)? = (0|0\.0f|-1|\w+)$", line)
        same = m and (m.group(1), m.group(3), m.group(4))
        if m and last and last[0] == same and int(m.group(2), 16) == last[2] + 4 and not m.group(3):
            last[2] += 4
            out[-1] = f"   {m.group(1)}[{last[1]:X}..{last[2]:X}] = {m.group(4)}"
            continue
        out.append(line)
        last = [same, int(m.group(2), 16), int(m.group(2), 16)] if m else None
    while True:
        uses = collections.Counter(re.findall(r"\bt\d+\b", "\n".join(out)))
        keep = [line for line in out if not ((m := re.match(r"^   (t\d+) = ", line)) and uses[m.group(1)] == 1)]
        if len(keep) == len(out):
            break
        out = keep
    text = "\n".join(out)
    read = set(re.findall(r"\bc\d+f?\b(?! = )", text))
    text = re.sub(r"\b(c\d+) = ", lambda m: m.group(0) if {m.group(1), m.group(1) + "f"} & read else "", text)
    used = {label for line in text.split("\n") if "goto" in line for label in re.findall(r"\bL[0-9A-F]{4}\b", line)}
    return "\n".join(line for line in text.split("\n") if not re.match(r"^ L[0-9A-F]+:$", line) or line[1:-1] in used)


def listing(game, program, flow, low, high):
    """one line for every routine of a stretch"""
    done, name = dict(table.ported(game)), names(game)
    callers = collections.Counter(to for a in program.own for to in program.calls(a))
    own = set(program.own)
    for routine in program.own:
        if low <= routine < high:
            calls = set(program.calls(routine))
            left = calls & own - set(done)
            kind = "calls nothing" if not calls else "calls by pointer" if None in calls else \
                f"needs {len(left)}" if left else "calls a library" if calls - own else "ready"
            called = f"{callers[routine]:4}{'+' if routine in flow.pointed_at else ' '}"
            where = f"{game.port}/{done[routine]}" if routine in done else ""
            print(f"{routine:08X} {program.size(routine):6} bytes  callers {called} {kind:16} {where:20} "
                  f"{name.get(routine, '')}".rstrip())


def main(game, command, argv):
    parser = argparse.ArgumentParser(prog=f"{game.script} {command}", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("boot", help="the game's boot executable")
    if command == "read":
        parser.add_argument("addresses", nargs="+", help="routines, or LOW-HIGH for all in a stretch")
    else:
        parser.add_argument("low", help="where the stretch begins")
        parser.add_argument("high", help="and where it ends")
    parser.add_argument("--cache", help="folder for what is worked out once (default: in the system's temporary folder)")
    args = parser.parse_args(argv)
    program = Program(game, args.boot, args.cache)
    flow = Flow(program, args.cache)
    if command == "list":
        listing(game, program, flow, int(args.low, 16), int(args.high, 16))
        return 0
    reader = Reader(program, flow)
    for given in args.addresses:
        low, _, high = given.partition("-")
        chosen = [r for r in program.entries if int(low, 16) <= r < int(high, 16)] if high else [int(low, 16)]
        for routine in chosen:
            if routine not in program.known:
                raise SystemExit(f"{routine:08X} is not the start of a routine")
            print(reader.lift(routine) + "\n")
    return 0
