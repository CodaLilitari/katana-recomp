"""A game's executable as these tools see it: where its routines begin and lead, and what is known about its registers.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

import bisect
import functools
import hashlib
import operator
import os
from pathlib import Path
import pickle
import struct
import sys
import tempfile

KATANA = Path(__file__).resolve().parents[2]
MASK = 0xFFFFFFFF
RAM, RAM_END = 0x8C000000, 0x8D000000

# How these tools number the registers: r0 to r15, fr0 to fr15, the other bank xf0 to xf15 (the matrix of ftrv), and
# the rest. SZ is the FPU's mode in which a move takes two registers.
FP, XF, T, MACL, MACH, FPUL, PR, GBR, SZ, COUNT = 16, 32, 48, 49, 50, 51, 52, 53, 54, 55
REGISTER = ([f"r{i}" for i in range(16)] + [f"f{i}" for i in range(16)] + [f"x{i}" for i in range(16)] +
            ["T", "macl", "mach", "fpul", "pr", "gbr", "sz"])
LOST = frozenset([*range(8), *range(FP, FP + 12), T, FPUL])                 # a call leaves something else in these
SP = 15
STACK = 0x70000000                                  # where a routine's stack pointer is taken to be when it begins
STACK_LOW = STACK - 0x10000


def signed(value, bits):
    return value - (1 << bits) if value >> (bits - 1) & 1 else value


def on_stack(address):
    return STACK_LOW <= address < STACK + 0x1000


def cache_folder(game, chosen=None):
    """where the tools keep what they work out once"""
    return Path(chosen) if chosen else Path(tempfile.gettempdir()) / f"{game.name.lower()}-port"


def pair(n):
    """the two registers a 64-bit move takes: DRn for an even n, the other bank's for an odd one"""
    first = (XF if n & 1 else FP) + (n & ~1)
    return [first, first + 1]


def uses_and_sets(word, sz=0):
    """(registers read, registers written) by one instruction"""
    op, n, m, d, low = word >> 12, word >> 8 & 15, word >> 4 & 15, word & 15, word & 255
    if op == 0:
        if d in (4, 5, 6):
            return [m, 0, n], []
        if d in (12, 13, 14):
            return [0, m], [n]
        if d == 7:
            return [m, n], [MACL]
        if d == 15:
            return [m, n, MACL, MACH], [m, n, MACL, MACH]
        if low in (0x0A, 0x1A, 0x2A, 0x5A, 0x29, 0x12):
            return [{0x0A: MACH, 0x1A: MACL, 0x2A: PR, 0x5A: FPUL, 0x29: T, 0x12: GBR}[low]], [n]
        if d in (2, 10):
            return [], [n]
        if d == 3:
            return ([0, n] if low == 0xC3 else [n]), []
        if word == 0x28:
            return [], [MACL, MACH]
        return [], [T] if word in (0x08, 0x18, 0x19) else []
    if op == 1:
        return [m, n], []
    if op == 2:
        return [m, n], ([n] if d in (4, 5, 6, 9, 10, 11, 13) else [T] if d in (7, 8, 12) else [MACL] if d > 13 else [])
    if op == 3:
        if d in (5, 13):
            return [m, n], [MACL, MACH]
        if d in (4, 10, 14):
            return [m, n, T], [n, T]
        return [m, n], ([n] if d in (8, 12) else [n, T] if d in (11, 15) else [T])
    if op == 4:
        if d in (12, 13):
            return [m, n], [n]
        if d == 15:
            return [m, n, MACL, MACH], [m, n, MACL, MACH]
        if low in (0x02, 0x12, 0x22, 0x52, 0x13):
            return [n, {0x02: MACH, 0x12: MACL, 0x22: PR, 0x52: FPUL, 0x13: GBR}[low]], [n]
        if low in (0x06, 0x16, 0x26, 0x56, 0x17):
            return [n], [n, {0x06: MACH, 0x16: MACL, 0x26: PR, 0x56: FPUL, 0x17: GBR}[low]]
        if low in (0x0A, 0x1A, 0x2A, 0x5A, 0x1E):
            return [n], [{0x0A: MACH, 0x1A: MACL, 0x2A: PR, 0x5A: FPUL, 0x1E: GBR}[low]]
        if low in (0x11, 0x15, 0x1B):
            return [n], [T]
        if low in (0x0B, 0x2B) or d in (10, 14):
            return [n], []
        if low in (0x24, 0x25):
            return [n, T], [n, T]
        return [n], ([n, T] if low in (0x00, 0x01, 0x04, 0x05, 0x10, 0x20, 0x21) else [n])
    if op == 5:
        return [m], [n]
    if op == 6:
        if d == 10:
            return [m, T], [n, T]
        return [m], ([m, n] if d in (4, 5, 6) else [n])
    if op == 7:
        return [n], [n]
    if op == 8:
        if n in (9, 11, 13, 15):
            return [T], []
        return ([0, m], []) if n < 2 else ([m], [0]) if n in (4, 5) else ([0], [T]) if n == 8 else ([], [])
    if op in (9, 13, 14):
        return [], [n]
    if op == 12:
        if n < 3:
            return [0, GBR], []
        if n in (4, 5, 6):
            return [GBR], [0]
        return ([], [0]) if n == 7 else ([0], [0]) if n in (9, 10, 11) else ([0], [T]) if n == 8 else ([0, GBR], [T]) \
            if n == 12 else ([0, GBR], []) if n > 12 else ([], [])
    if op == 15:
        fn, fm = FP + n, FP + m
        one, other = (pair(n), pair(m)) if sz else ([fn], [fm])
        if d < 4:
            return [fm, fn], [fn]
        if d in (4, 5):
            return [fm, fn], [T]
        if d == 6:
            return [0, m], one
        if d == 7:
            return [0, n, *other], []
        if d == 8:
            return [m], one
        if d == 9:
            return [m], [m, *one]
        if d == 10:
            return [n, *other], []
        if d == 11:
            return [n, *other], [n]
        if d == 12:
            return other, one
        if d == 14:
            return [FP, fm, fn], [fn]
        if d == 13:
            if low in (0x0D, 0x2D, 0xAD):
                return [FPUL], [fn]
            if low in (0x8D, 0x9D):
                return [], [fn]
            if low in (0x1D, 0x3D, 0xBD):
                return [fn], [FPUL]
            if low in (0x4D, 0x5D, 0x6D, 0x7D):
                return [fn], [fn]
            if low == 0xED:                                         # dot product of two vectors
                a, b = FP + (n & 3) * 4, FP + (n >> 2) * 4
                return [a + i for i in range(4)] + [b + i for i in range(4)], [b + 3]
            if word == 0xF3FD:
                return [SZ], [SZ]
            if word == 0xFBFD:                                      # the two banks change places
                return list(range(FP, XF + 16)), list(range(FP, XF + 16))
            if n & 3 == 1:                                          # vector times matrix
                b = FP + (n >> 2) * 4
                return [b + i for i in range(4)] + [XF + i for i in range(16)], [b + i for i in range(4)]
            if not n & 1:                                           # sine and cosine
                return [FPUL], [fn, fn + 1]
    return [], []


def reads_nothing(word):
    """a register combined with itself to clear it"""
    return word >> 12 in (2, 3) and word & 15 == (10 if word >> 12 == 2 else 8) and word >> 8 & 15 == word >> 4 & 15


class Program:
    """The boot executable with the starts of its routines and its jump tables, which the recompiler finds once and
    this keeps."""

    def __init__(self, game, boot, cache=None):
        self.game, self.base = game, game.base
        self.data = Path(boot).read_bytes()
        digest = hashlib.sha256(self.data).hexdigest()
        if digest != game.boot_sha256:
            raise ValueError(f"{boot} is not the executable the port of {game.name} is for (SHA-256 {digest})")
        self.end = self.base + len(self.data)
        self.entries, self.jumps = self._layout(boot, cache_folder(game, cache))
        self.known = set(self.entries)
        self.own = [a for a in self.entries if game.code[0] <= a < game.code[1]]

    def _layout(self, boot, cache):
        """(where every routine begins, {a jump through a table: where it may lead})"""
        sys.path.insert(0, str(KATANA))
        from recomp.sh4 import analysis
        from recomp.sh4.files import read_image
        version = hashlib.sha256(Path(analysis.__file__).read_bytes()).hexdigest()[:12]
        kept = cache / f"layout-{self.game.boot_sha256[:16]}-{version}.pickle"
        if kept.is_file():
            return pickle.loads(kept.read_bytes())
        routines = analysis.discover(read_image(str(boot), self.base), [self.base]).functions
        jumps = {}
        for routine in routines.values():
            jumps.update({a: sorted(set(to)) for a, to in routine.braf_targets.items()})
            jumps.update({a: sorted(set(to)) for a, (_, _, to) in routine.absolute_tables.items()})
        layout = sorted(routines), jumps
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=cache, delete=False) as f:
            f.write(pickle.dumps(layout))
        os.replace(f.name, kept)
        return layout

    def after(self, a):
        """where the next routine begins"""
        i = bisect.bisect_right(self.entries, a)
        return self.entries[i] if i < len(self.entries) else self.end

    def size(self, routine):
        return self.after(routine) - routine

    def u16(self, a):
        return struct.unpack_from("<H", self.data, a - self.base)[0]

    def u32(self, a):
        return struct.unpack_from("<I", self.data, a - self.base)[0] if self.base <= a <= self.end - 4 else None

    @functools.lru_cache(None)
    def text(self, a):
        """the string at an address, if there is one"""
        if not self.base <= a < self.end:
            return ""
        stop = self.data.find(b"\0", a - self.base, a - self.base + 80)
        raw = self.data[a - self.base:stop] if stop > 0 else b""
        return raw.decode("latin1") if len(raw) >= 4 and all(32 <= c < 127 for c in raw) else ""

    # ---- one instruction --------------------------------------------------------------------------

    # What is known about registers is {register: value}. If different ways lead to a place with different values in a
    # register, it is {~register: all of them}. Routines whose address the code puts down on its stack are kept the same
    # way, by the place on the stack: a loop that calls one often has no register left for it.

    @staticmethod
    def values(register, regs):
        """every value a register may have, or () if that is not known"""
        return (regs[register],) if register in regs else regs.get(~register, ())

    @classmethod
    def either(cls, one, other):
        """what is known where two ways meet"""
        met = {}
        for r in {r if r >= 0 else ~r for r in one}:
            both = {*cls.values(r, one), *cls.values(r, other)} if cls.values(r, other) else ()
            if len(both) == 1:
                met[r], = both
            elif 1 < len(both) <= 64 and r != SP:
                met[~r] = tuple(sorted(both))
        return met

    def _stack_move(self, word, regs):
        """(place on the stack, does the instruction write there) of a word move between it and a register, or None"""
        op, n, m, d = word >> 12, word >> 8 & 15, word >> 4 & 15, word & 15
        if op == 1 or op == 2 and d in (2, 6):
            at, writes = regs.get(n), True
        elif op == 5 or op == 6 and d in (2, 6):
            at, writes = regs.get(m), False
        else:
            return None
        if at is None:
            return None
        at += d * 4 if op in (1, 5) else -4 if op == 2 and d == 6 else 0
        return (at, writes) if on_stack(at) else None

    def step(self, a, word, regs):
        """Run one instruction on what is known in regs."""
        op, n, m, d, low = word >> 12, word >> 8 & 15, word >> 4 & 15, word & 15, word & 255
        sz = regs.get(SZ, 0)
        x, y = regs.get(n), regs.get(m)
        new = {}
        if op == 0xD:
            new[n] = self.u32(((a + 4) & ~3) + low * 4)
        elif op == 9:
            new[n] = signed(self.u16(a + 4 + low * 2), 16) & MASK
        elif op == 0xE:
            new[n] = signed(low, 8) & MASK
        elif op == 7 and x is not None:
            new[n] = (x + signed(low, 8)) & MASK
        elif op == 2 and d in (4, 5, 6) and x is not None:
            new[n] = (x - (1 << d - 4)) & MASK
        elif op == 2 and d in (9, 10, 11) and None not in (x, y):
            new[n] = {9: operator.and_, 10: operator.xor, 11: operator.or_}[d](x, y)
        elif op == 3 and d in (8, 12) and None not in (x, y):
            new[n] = (x - y if d == 8 else x + y) & MASK
        elif op == 6:
            if d == 3 and y is not None:
                new[n] = y
            elif d in (4, 5, 6) and n != m and y is not None:
                new[m] = (y + (1 << d - 4)) & MASK
        elif op == 4:
            left = {0x00: 1, 0x08: 2, 0x18: 8, 0x28: 16, 0x20: 1}.get(low)
            right = {0x01: 1, 0x09: 2, 0x19: 8, 0x29: 16}.get(low)
            if x is not None and left:
                new[n] = x << left & MASK
            elif x is not None and right:
                new[n] = x >> right
            elif d == 13 and None not in (x, y):
                new[n] = x >> (-y & 31) if y >> 31 else x << (y & 31) & MASK
            elif low in (0x02, 0x12, 0x22, 0x52, 0x13) and x is not None:
                new[n] = (x - 4) & MASK
            elif low in (0x06, 0x16, 0x26, 0x56, 0x17) and x is not None:
                new[n] = (x + 4) & MASK
        elif op == 0xC and n == 7:
            new[0] = ((a + 4) & ~3) + low * 4
        elif op == 0xF:
            if d == 9 and y is not None:
                new[m] = (y + (8 if sz else 4)) & MASK
            elif d == 11 and x is not None:
                new[n] = (x - (8 if sz else 4)) & MASK
            elif word == 0xF3FD:
                new[SZ] = sz ^ 1
        several = regs.get(~m) if op == 6 and d == 3 else None
        place = self._stack_move(word, regs)
        if place:
            at, writes = place
            routines = self.values(m, regs) if writes else self.values(at, regs)
            if not writes:
                new[n], several = (routines[0], None) if len(routines) == 1 else (None, routines)
        for r in uses_and_sets(word, sz)[1]:
            regs.pop(r, None)
            regs.pop(~r, None)
        if place and writes:
            regs.pop(at, None)
            regs.pop(~at, None)
            if routines and set(routines) <= self.known:
                regs.update({at: routines[0]} if len(routines) == 1 else {~at: routines})
        regs.update({r: v for r, v in new.items() if v is not None})
        if several:
            regs[~n] = several

    # ---- one routine ------------------------------------------------------------------------------

    @staticmethod
    def leaves(word):
        """does a word end a stretch of code or call something? (it jumps for good, it is a call)"""
        op, tail = word >> 12, word & 0xF0FF
        call = op == 0xB or tail in (0x400B, 0x0003)
        jump = op == 0xA or tail in (0x402B, 0x0023) or word in (0x000B, 0x002B)
        return jump, call

    @staticmethod
    def branches(word):
        """for a conditional branch: (taken when T is, it has a delay slot), else None"""
        kind = word >> 8
        return {0x89: (1, 0), 0x8B: (0, 0), 0x8D: (1, 1), 0x8F: (0, 1)}.get(kind)

    @classmethod
    def targets(cls, a, word, regs):
        """where a jump or call may go, or () if that is not known"""
        op, n = word >> 12, word >> 8 & 15
        if op in (0xA, 0xB):
            return (a + 4 + signed(word & 0xFFF, 12) * 2,)
        return cls.values(n, regs) if word & 0xF0FF in (0x400B, 0x402B) else ()

    @functools.lru_cache(None)
    def lost(self, targets):
        """The registers a call may change. The compiler's own helpers in the library keep most of those that a call
        loses otherwise, and the code that calls them knows it."""
        if len(targets) != 1 or targets[0] not in self.known or self.game.code[0] <= targets[0] < self.game.code[1]:
            return LOST
        written, seen, todo = set(), set(), [targets[0]]
        while todo:
            a = todo.pop()
            while a not in seen:
                seen.add(a)
                word = self.u16(a)
                jump, call = self.leaves(word)
                branch, near = self.branches(word), word >> 12 == 0xA
                if call or jump and not near and word != 0x000B or len(seen) > 500:
                    return LOST                                             # it calls something, or is no small helper
                for one in (word, self.u16(a + 2)) if jump or branch and branch[1] else (word,):
                    written.update(*(uses_and_sets(one, sz)[1] for sz in (0, 1)))
                if branch or near:
                    todo.append(a + 4 + signed(word & (0xFFF if near else 255), 12 if near else 8) * 2)
                if jump:
                    break
                a += 4 if branch and branch[1] else 2
        return LOST & written

    def walk(self, routine, visit, starts=()):
        """Explore a routine block by block, carrying the constants known on every way in. visit(address, word, regs)
        is called for each instruction before it runs, in the order they run, and visit(None, targets, regs) for each
        call. Returns {start: (what visit returned, successors)} and {start: constants}; a successor outside the
        routine is ("x", address)."""
        limit = self.after(routine)
        known, blocks, todo = {routine: {SP: STACK, SZ: 0}}, {}, [routine]

        def run(a, regs):
            word = self.u16(a)
            items = visit(a, word, regs) or []
            self.step(a, word, regs)
            return items

        while todo:
            start = todo.pop()
            regs, a, items, nexts = dict(known[start]), start, [], []
            while routine <= a < limit or a == routine:
                if a != start and (a in starts or a in known and a in blocks):
                    nexts.append((a, dict(regs)))
                    break
                word = self.u16(a)
                op = word >> 12
                jump, call = self.leaves(word)
                if jump or call:
                    to = self.targets(a, word, regs)
                    items += visit(a, word, regs) or []
                    if a + 2 < self.end:
                        items += run(a + 2, regs)
                    if call:
                        items += visit(None, to, regs) or []
                        for r in self.lost(to) | {MACL, MACH}:
                            regs.pop(r, None)
                            regs.pop(~r, None)
                        a += 4
                        continue
                    if a in self.jumps:
                        nexts += [(to, dict(regs)) for to in self.jumps[a]]
                    elif op == 0xA and routine <= to[0] < limit:
                        nexts.append((to[0], dict(regs)))
                    elif to or word & 0xF0FF == 0x402B:
                        items += visit(None, to, regs) or []
                    break
                branch = self.branches(word)
                if branch:
                    items += run(a, regs)
                    to = a + 4 + signed(word & 255, 8) * 2
                    if branch[1]:
                        items += run(a + 2, regs)
                        a += 2
                    a += 2
                    nexts += [(to, dict(regs)), (a, dict(regs))]
                    break
                items += run(a, regs)
                a += 2
            blocks[start] = (items, [to if routine <= to < limit else ("x", to) for to, _ in nexts])
            for to, there in nexts:
                if not routine <= to < limit:
                    continue
                both = there if to not in known else self.either(known[to], there)
                if to not in known or both != known[to]:
                    known[to] = both
                    todo.append(to)
        return blocks, known

    def explore(self, routine, visit):
        """walk, again until no block runs into the start of another"""
        starts = set()
        while True:
            blocks, known = self.walk(routine, visit, starts)
            if set(blocks) <= starts:
                return blocks, known
            starts |= set(blocks)

    @functools.lru_cache(None)
    def frame(self, routine):
        """how many bytes of stack it has taken where it calls something, 0 if it calls nothing"""
        taken = [0]

        def visit(a, to, regs):
            if a is None and SP in regs:
                taken.append(STACK - regs[SP])

        self.explore(routine, visit)
        return max(taken)

    @functools.lru_cache(None)
    def sites(self, routine):
        """{a call or a jump out of the routine, by its delay slot: where it may go, () if that is only known while the
        game runs}"""
        found, last = {}, [routine]

        def visit(a, to, regs):
            if a is None:
                found[last[0]] = to
            else:
                last[0] = a

        self.explore(routine, visit)
        return found

    def calls(self, routine):
        """[where each call may go, None for a call to somewhere unknown]"""
        return [to for targets in self.sites(routine).values() for to in targets or (None,)]
