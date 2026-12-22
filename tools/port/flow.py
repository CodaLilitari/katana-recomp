"""What a routine is given and what is read of what it returns, worked out from the whole program.

A compiler for the Dreamcast passes the first arguments in r4 to r7 and fr4 to fr11 and returns a value in r0 or fr0.
A routine that returns nothing still leaves something there. So what counts as a result is what some caller reads.
The same goes for the matrix in the second bank of floats: most routines that load one use it themselves. And it goes for
the registers a product is left in: a routine gives those back as it found them, but hardly any caller counts on that.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

import functools
import hashlib
import os
from pathlib import Path
import pickle
import tempfile

from .program import (FP, GBR, LOST, MACH, MACL, PR, REGISTER, SZ, T, XF, cache_folder, reads_nothing,
                      uses_and_sets)

PRODUCT = frozenset([MACL, MACH])
KEPT = frozenset([*range(8, 16), *range(FP + 12, FP + 16)]) | PRODUCT       # and gives these back
MATRIX = frozenset(range(XF, XF + 16))
RESULTS = frozenset([0, 1, FP, FP + 1]) | MATRIX | PRODUCT
NEVER_GIVEN = KEPT | {PR, SZ, GBR}
SWAP = 0xFBFD                                                               # frchg: the float banks change places
PUTS_AWAY = {0x4F02: MACH, 0x4F12: MACL}                                    # sts.l mach/macl,@-r15: to give it back


def other_bank(registers):
    return frozenset(q + 16 if FP <= q < XF else q - 16 if XF <= q < XF + 16 else q for q in registers)


class Flow:
    def __init__(self, program, cache=None):
        self.program = program
        self.idle = {a: frozenset(REGISTER.index(name) for name in names.split()) for a, names in program.game.idle}
        self.read, self.by_pointer, self.pointed_at = self._solve(cache_folder(program.game, cache))

    @functools.lru_cache(None)
    def blocks(self, routine):
        """{start: ([(registers read, registers written) or ("call", where it may go) or ("swap", 0)], the blocks that
        may follow, does it end the routine)}"""
        sites, last = self.program.sites(routine), [routine]

        def visit(a, word, regs):
            if a is None:
                return [("call", sites[last[0]])]
            last[0] = a
            if word == SWAP:
                return [("swap", 0)]
            uses, sets = uses_and_sets(word, regs.get(SZ, 0))
            uses = frozenset(() if reads_nothing(word) else uses) - {PUTS_AWAY.get(word)}
            return [(uses, frozenset(sets))]

        found, _ = self.program.explore(routine, visit)
        blocks = {}
        for start, (items, after) in found.items():
            inside = [to for to in after if not isinstance(to, tuple)]
            items = items + [("call", (to[1],)) for to in after if isinstance(to, tuple)]
            blocks[start] = items, inside, len(inside) < len(after) or not after
        return blocks

    @functools.lru_cache(None)
    def given(self, routine):
        """the registers a routine reads before it writes them, without the ones it only puts back. What a call or a
        jump leads to may also be a place inside another routine."""
        if routine is None or not self.program.base <= routine < self.program.end or routine in self._asking:
            return frozenset()
        self._asking.add(routine)
        try:
            return self.wanted(routine, frozenset())[0][routine] - NEVER_GIVEN
        finally:
            self._asking.discard(routine)

    _asking = set()

    def wanted(self, routine, at_the_end):
        """({block: what is read from its start on before it is written}, [(where a call goes, what is read of what
        it leaves)]), if the caller reads the registers at_the_end afterwards"""
        blocks, idle = self.blocks(routine), self.idle.get(routine, frozenset())
        need, again = {b: frozenset() for b in blocks}, True

        def through(start, calls=None):
            items, after, ends = blocks[start]
            live = frozenset(at_the_end if ends else ()).union(*(need[b] for b in after))
            for first, second in reversed(items):
                if first == "call":
                    if calls is not None:
                        calls += [(to, live & RESULTS) for to in second or (None,)]
                    live = (live - self.program.lost(second)).union(*(self.given(to) for to in second))
                elif first == "swap":
                    live = other_bank(live)
                else:
                    live = live - second | (first - idle)
            return live

        while again:
            again = False
            for b in sorted(blocks, reverse=True):
                now = through(b)
                if now != need[b]:
                    need[b], again = now, True
        calls = []
        for b in blocks:
            through(b, calls)
        return need, calls

    def _solve(self, cache):
        """({routine: which of its results something reads}, what is read after calls through a pointer, the routines
        that such a call may lead to)"""
        parts = b"".join(Path(__file__).with_name(n).read_bytes() for n in ("flow.py", "program.py"))
        game = self.program.game
        key = hashlib.sha256(parts + repr((game.boot_sha256, game.code, game.idle)).encode()).hexdigest()[:16]
        kept = cache / f"flow-{key}.pickle"
        if kept.is_file():
            return pickle.loads(kept.read_bytes())
        read, own = {a: frozenset() for a in self.program.entries}, set(self.program.own)
        by_pointer, todo = frozenset(), set(self.program.entries)
        while todo:
            changed = set()
            for routine in sorted(todo):
                for to, what in self.wanted(routine, read[routine])[1]:
                    if to is None:                      # A library's pointers lead to its own routines, or to one the game
                        by_pointer |= what if routine in own else what & {0}        # has given it, which answers in r0.
                    elif to in read and not what <= read[to]:
                        read[to] |= what
                        changed.add(to)
            todo = changed
        cache.mkdir(parents=True, exist_ok=True)
        solved = read, by_pointer, self._addresses_taken()
        with tempfile.NamedTemporaryFile(dir=cache, delete=False) as f:
            f.write(pickle.dumps(solved))
        os.replace(f.name, kept)
        return solved

    @functools.cached_property
    def called(self):
        """every routine that some call names directly"""
        return {to for a in self.program.entries for to in self.program.calls(a) if to is not None and to != a}

    def results(self, routine):
        """what counts as a routine's result: what its direct callers read. If all calls come through a pointer, nobody
        knows which of them reach it, and it is what any such call reads."""
        only_pointers = routine in self.pointed_at and routine not in self.called
        return self.by_pointer if only_pointers else self.read.get(routine, frozenset())

    @functools.cached_property
    def reached(self):
        """every routine that something leads to: the start of the program, or a pointer, and all they call"""
        program = self.program
        found = {program.base} | self.pointed_at
        todo = list(found)
        while todo:
            new = {to for to in program.calls(todo.pop()) if to in program.known} - found
            found |= new
            todo += new
        return found

    def _addresses_taken(self):
        """the routines whose address is kept somewhere, so that a call through a pointer may lead there: it is in a
        table, or the code does something else with it than call it"""
        program, found, literals = self.program, set(), set()

        def visit(a, word, regs):
            if a is None:                                                   # given to another routine
                found.update(v for q in range(4, 8) for v in program.values(q, regs))
            elif word >> 12 == 0xD:
                literals.add(((a + 4) & ~3) + (word & 255) * 4)
            elif not any(program.leaves(word)):
                uses = uses_and_sets(word, regs.get(SZ, 0))[0]
                if word & 0xF00F != 0x6003:                                 # a move only passes it on
                    found.update(v for q in uses for v in program.values(q, regs))

        for routine in program.entries:
            program.walk(routine, visit, set(self.blocks(routine)))
        found.update(program.u32(a) for a in range(program.base, program.end - 3, 4) if a not in literals)
        return frozenset(found & program.known)
