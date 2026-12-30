"""An SH-4 executable of made-up functions, for comparing two ways of translating one (check_translator in tools/test_runtime.py).

Each function is a random sequence of all the instructions there are but rte, sleep, trapa and the two that load SR, which need
a system around them. Between them are branches, loops, calls and tables as compilers write them. It always ends, and what it
loads and stores is in memory that the test has set up.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

import random
import struct

from recomp.sh4.isa import ENTRIES

BASE = 0x8C010000
WORK = 0x00800000                                       # in main memory: 16 KB that the test fills
CLOCK = 0x8C000000 + WORK + 0x3FF0                      # a word there that changes with every vertical blank
ENTRY = {e.template: e for e in ENTRIES}
LOOP, CALL = 14, 13                                     # registers with a use of their own, besides r15

# Not chosen like the others: branches, what needs a system around it, and what has a literal.
LEFT_OUT = {"trapa #{i8u:#x}", "sleep", "ldc r{m},sr", "ldc.l @r{m}+,sr", "mov.w @({lit:#x}),r{n}", "mov.l @({lit:#x}),r{n}",
            "mova @({lit:#x}),r0"}
TO_PR = {"lds r{m},pr", "lds.l @r{m}+,pr"}
TO_MODE = {"lds r{m},fpscr", "lds.l @r{m}+,fpscr"}
PLAIN = [e for e in ENTRIES if not e.flags & {"branch"} and e.template not in LEFT_OUT]


def encode(entry, n=0, m=0, b=0, imm=0, disp=0):
    word = entry.value
    for letter, shift, width in entry.fields:
        value = {"n": n, "m": m, "b": b, "i": imm, "d": disp}[letter]
        if letter in "nm" and width == 3:
            value >>= 1
        word |= (value & ((1 << width) - 1)) << shift
    return word


def words(template, **fields):
    return encode(ENTRY[template], **fields)


class Function:
    """Words, some of which wait for a label or a literal"""

    def __init__(self, rnd, at, earlier):
        self.rnd, self.at, self.earlier = rnd, at, earlier
        self.code, self.labels, self.literals, self.tables = [], {}, [], []
        self.has_frame = rnd.randrange(2) == 0          # keeps PR, so it can call others
        self.is_single = rnd.randrange(3) > 0           # floats stay single, so odd registers make sense
        self.in_loop = False

    # ---- pieces
    def put(self, word):
        self.code.append(word)

    def label(self):
        return object()

    def place(self, label):
        self.labels[label] = len(self.code)

    def load(self, reg, value, small=False):
        """A literal; `value` may be a function of the address that the literal ends up at"""
        self.literals.append((len(self.code), value, small))
        self.put(words("mov.w @({lit:#x}),r{n}" if small else "mov.l @({lit:#x}),r{n}", n=reg))

    def address(self):
        rnd = self.rnd
        at = rnd.randrange(0x300, 0x3000) & ~7
        where = rnd.randrange(20)
        return (0xAC000000 + WORK + at if where == 0 else 0x0C000000 + WORK + at if where == 1 else
                0x7C000000 + (at & 0x1FF8) if where < 5 else 0xE0000000 + (at & 0x38) if where == 5 else 0x8C000000 + WORK + at)

    def reg(self):
        return self.rnd.randrange(13)

    def plain(self):
        """One instruction: ([what has to come first], word)"""
        rnd = self.rnd
        while True:
            e = rnd.choice(PLAIN)
            t = e.template
            if t in TO_PR and not self.has_frame or t in TO_MODE and self.is_single:
                continue
            break
        n, m, b = self.reg(), self.reg(), rnd.randrange(8)
        imm, disp = rnd.randrange(256), rnd.randrange(256)
        if "fpu" in e.flags and "r{n}" not in t and "r{m}" not in t:            # float registers
            n, m = rnd.randrange(16), rnd.randrange(16)
            if "pr" in e.flags and not self.is_single:
                n, m = n & 14, m & 14
        elif "fpu" in e.flags and "{X" in t:
            if "{Xn}" in t:
                n = rnd.randrange(16)
            if "{Xm}" in t:
                m = rnd.randrange(16)
        first = []
        if "gbr)" in t and "(r0" in t:
            first.append((0, lambda: words("mov #{i8s},r{n}", n=0, imm=rnd.randrange(16) * 8)))
        for name in "nm":
            if f"@r{{{name}}}" not in t and f"@-r{{{name}}}" not in t and f"r{{{name}}})" not in t:
                continue
            reg = rnd.randrange(1, 13)
            if name == "m" and "@r{n}" in t:            # mac: two places
                while reg == n:
                    reg = rnd.randrange(1, 13)
            if name == "n":
                n = reg
            else:
                m = reg
            at = self.address() if t != "pref @r{n}" else 0xE0000000 + WORK + (rnd.randrange(0x300, 0x3000) & ~31)
            first.append((reg, at))
            if "(r0" in t:
                first.append((0, lambda: words("mov #{i8s},r{n}", n=0, imm=rnd.randrange(16) * 8)))
        if t == "ldc r{m},gbr":
            first.append((m, 0x8C000000 + WORK + 0x1000))
        elif t == "lds r{m},fpscr":
            first.append((m, 0x00040000 | rnd.choice((0, 0x80000, 0x100000, 0x180000, 0x200000)) | rnd.randrange(2)))
        return first, encode(e, n=n, m=m, b=b, imm=imm, disp=disp), t

    def ready(self, first):
        for reg, what in first:
            if callable(what):
                self.put(what())
            else:
                self.load(reg, what)

    def after(self, t):
        """What some instructions leave behind has to be put right before others can go on."""
        if t == "ldc.l @r{m}+,gbr":
            reg = self.reg()
            self.load(reg, 0x8C000000 + WORK + 0x1000)
            self.put(words("ldc r{m},gbr", m=reg))

    def one(self):
        if self.rnd.randrange(40) == 0:
            self.load(self.reg(), self.rnd.randrange(0x10000), small=True)
            return
        first, word, t = self.plain()
        self.ready(first)
        self.put(word)
        self.after(t)

    def branch(self, template, label=None, reg=0):
        """With something in its slot if it has one"""
        has_slot = "delay" in ENTRY[template].flags
        first, word, t = self.plain() if has_slot else ([], None, None)
        while t in ("ldc.l @r{m}+,gbr", *TO_PR, *TO_MODE) or t and reg and any(r == reg for r, _ in first):
            first, word, t = self.plain()
        self.ready(first)
        self.literals.append((len(self.code), label, None)) if label is not None else None
        self.put(words(template, n=reg))
        if has_slot:
            self.put(word)

    # ---- shapes
    def compare(self):
        while True:
            first, word, t = self.plain()
            if t.startswith(("cmp/", "tst", "fcmp", "dt", "shl", "rot", "addc", "subv", "div0s")):
                self.ready(first)
                self.put(word)
                return

    def choice(self, depth):
        end, other = self.label(), self.label()
        self.compare()
        self.branch(self.rnd.choice(("bt {target:#x}", "bf {target:#x}", "bt/s {target:#x}", "bf/s {target:#x}")), other)
        self.some(depth - 1)
        if self.rnd.randrange(2):
            self.branch("bra {target:#x}", end)
        self.place(other)
        if self.rnd.randrange(2):
            self.some(depth - 1)
        self.place(end)

    def shared_slot(self):
        """Something goes to the slot of a branch, as code written by hand may do to save an instruction."""
        rnd = self.rnd
        slot, end = self.label(), self.label()
        self.compare()
        self.branch(rnd.choice(("bt {target:#x}", "bf {target:#x}")), slot)
        self.one()
        self.compare()
        self.literals.append((len(self.code), end, None))
        self.put(words(rnd.choice(("bt/s {target:#x}", "bf/s {target:#x}", "bra {target:#x}"))))
        self.place(slot)
        self.put(words("add #{i8s},r{n}", n=self.reg(), imm=rnd.randrange(1, 100)))
        self.one()
        self.place(end)

    def loop(self, depth):
        if self.in_loop:
            return
        self.in_loop = True
        begin = self.label()
        self.put(words("mov #{i8s},r{n}", n=LOOP, imm=self.rnd.randrange(1, 6)))
        self.place(begin)
        self.some(depth - 1)
        self.put(words("dt r{n}", n=LOOP))
        self.branch(self.rnd.choice(("bf {target:#x}", "bf/s {target:#x}")), begin)
        self.in_loop = False

    def call(self):
        rnd = self.rnd
        if not self.has_frame or not self.earlier or self.in_loop:
            return
        target, how = rnd.choice(self.earlier), rnd.randrange(4)
        if how and rnd.randrange(8) == 0:
            target |= 0x20000000                        # the same place past the cache
        if how == 0:
            self.branch("bsr {target:#x}", target)
        elif how == 1:
            self.load(CALL, target)
            self.branch("jsr @r{n}", reg=CALL)
        elif how == 2:                                  # nobody can tell where it goes
            self.load(CALL, target)
            self.put(words("swap.w r{m},r{n}", n=CALL, m=CALL))
            self.put(words("swap.w r{m},r{n}", n=CALL, m=CALL))
            self.branch("jsr @r{n}", reg=CALL)
        else:
            place = len(self.code)
            self.load(CALL, 0)
            self.put(words("bsrf r{n}", n=CALL))
            self.literals[-1] = (place, target - (self.at + 2 * (place + 1) + 4), False)
            self.put(words("nop"))

    def wait(self):
        """Until the next vertical blank, which has to pass at once"""
        rnd = self.rnd
        begin, offset = self.label(), rnd.choice((0, 0, 4, 16))
        base, before, now = rnd.sample(range(1, 13), 3)
        look = words("mov.l @r{m},r{n}", n=now, m=base) if not offset else \
            words("mov.l @({d4x4},r{m}),r{n}", n=now, m=base, disp=offset // 4)
        self.load(base, CLOCK - offset)
        self.put(look - (now << 8) + (before << 8))
        is_far = rnd.randrange(3)                       # The address is known, comes from elsewhere, or is loaded each time.
        if is_far == 1:
            self.put(words("swap.w r{m},r{n}", n=base, m=base))
            self.put(words("swap.w r{m},r{n}", n=base, m=base))
        self.place(begin)
        if is_far == 2:
            self.load(base, CLOCK - offset)
        self.put(look)
        if rnd.randrange(2):
            self.put(words("nop"))
        self.put(words("cmp/eq r{m},r{n}", n=now, m=before))
        if rnd.randrange(2):
            self.literals.append((len(self.code), begin, None))
            self.put(words("bt/s {target:#x}"))
            self.put(words("nop"))
        else:
            self.literals.append((len(self.code), begin, None))
            self.put(words("bt {target:#x}"))

    def table(self, depth):
        """GCC's switch: a comparison, and offsets from behind the braf"""
        rnd = self.rnd
        cases, end = [self.label() for _ in range(rnd.randrange(2, 7))], self.label()
        index, base = 2, 1
        self.put(words("mov r{m},r{n}", n=0, m=self.reg()))
        self.put(words("and #{i8u:#x},r0", imm=7))
        self.put(words("mov r{m},r{n}", n=index, m=0))
        self.put(words("mov #{i8s},r{n}", n=base, imm=len(cases) - 1))
        self.put(words("cmp/hi r{m},r{n}", n=index, m=base))
        self.branch("bt {target:#x}", end)
        table = self.label()
        self.literals.append((len(self.code), table, None))
        self.put(words("mova @({lit:#x}),r0"))
        self.put(words("shll r{n}", n=index))
        self.put(words("mov.w @(r0,r{m}),r{n}", n=base, m=index))
        self.put(words("braf r{n}", n=base))
        self.put(words("nop"))
        behind = len(self.code)
        if len(self.code) + self.at // 2 & 1:
            self.put(words("nop"))
        self.place(table)
        for case in cases:
            self.literals.append((len(self.code), case, behind))
            self.put(0)
        for case in cases:
            self.place(case)
            self.some(depth - 1)
            self.branch("bra {target:#x}", end)
        self.place(end)

    def addresses(self, depth):
        """A jump by a table of whole addresses, which stands behind the function's code"""
        rnd = self.rnd
        cases, end = [self.label() for _ in range(rnd.choice((2, 4)))], self.label()
        self.put(words("mov r{m},r{n}", n=0, m=self.reg()))
        self.put(words("and #{i8u:#x},r0", imm=len(cases) - 1))
        self.put(words("shll2 r{n}", n=0))
        self.tables.append((len(self.code), cases, rnd.choice((0, 0x20000000))))
        self.put(words("mov.l @({lit:#x}),r{n}", n=1))
        self.put(words("mov.l @(r0,r{m}),r{n}", n=2, m=1))
        self.put(words("jmp @r{n}", n=2))
        self.put(words("nop"))
        for case in cases:
            self.place(case)
            self.some(depth - 1)
            self.branch("bra {target:#x}", end)
        self.place(end)

    def some(self, depth, most=6):
        for _ in range(self.rnd.randrange(1, most)):
            shape = self.rnd.randrange(14) if depth > 0 and len(self.code) < 90 else 99
            if shape < 2:
                self.choice(depth)
            elif shape == 2:
                self.loop(depth)
            elif shape in (3, 4):
                self.call()
            elif shape == 5:
                self.table(depth)
            elif shape == 6 and not self.tables:
                self.addresses(depth)
            elif shape == 7 and self.rnd.randrange(3) == 0:
                self.wait()
            elif shape == 8 and self.rnd.randrange(3) == 0:
                self.shared_slot()
            else:
                self.one()

    # ---- the whole of it
    def make(self):
        rnd = self.rnd
        if self.is_single:
            self.load(0, 0x00040000 | rnd.choice((0, 0x100000)) | rnd.randrange(2))
            self.put(words("lds r{m},fpscr", m=0))
        if self.has_frame:
            self.put(words("sts.l pr,@-r{n}", n=15))
        self.some(3, 9)
        if self.has_frame:
            self.put(words("lds.l @r{m}+,pr", m=15))
        if self.earlier and rnd.randrange(5) == 0:
            self.load(CALL, rnd.choice(self.earlier))
            self.branch("jmp @r{n}", reg=CALL)
        else:
            self.branch("rts")
        return self.settled()

    def settled(self):
        """The function's bytes with its literals behind it"""
        pool, places = [], {}
        while (len(self.code) + self.at // 2) & 1:
            self.put(words("nop"))
        end = len(self.code)
        for place, what, how in self.literals:
            word, pc = self.code[place], self.at + 2 * place
            if what in self.labels:
                to = self.at + 2 * self.labels[what]
                if how is not None:                     # an entry of a table
                    self.code[place] = (to - (self.at + 2 * how)) & 0xFFFF
                elif word >> 8 == 0xC7:                 # mova
                    self.code[place] = word | (to - ((pc & ~3) + 4)) // 4
                else:
                    self.code[place] = word | ((to - pc - 4) // 2 & (0xFFF if word >> 12 in (0xA, 0xB) else 0xFF))
                    assert -128 <= (to - pc - 4) // 2 < 128 or word >> 12 in (0xA, 0xB)
                continue
            if word >> 12 == 0xB:                       # bsr
                assert -2048 <= (what - pc - 4) // 2 < 2048, "too far"
                self.code[place] = word | ((what - pc - 4) // 2 & 0xFFF)
                continue
            value = what & 0xFFFFFFFF
            if value not in places:
                places[value] = end + 2 * len(pool)
                pool.append(value)
            if how:                                     # half of one
                far = (self.at + 2 * places[value] - (pc + 4)) // 2
            else:
                far = (self.at + 2 * places[value] - ((pc & ~3) + 4)) // 4
            assert 0 <= far < 256, "too long"
            self.code[place] = word | far
        for place, cases, mirror in self.tables:
            at, pc = end + 2 * len(pool), self.at + 2 * place
            pool += [self.at + 2 * self.labels[case] | mirror for case in cases]
            pool.append(self.at + 2 * at)
            far = (self.at + 2 * (at + 2 * len(cases)) - ((pc & ~3) + 4)) // 4
            assert 0 <= far < 256, "too long"
            self.code[place] |= far
        return struct.pack(f"<{len(self.code)}H", *self.code) + struct.pack(f"<{len(pool)}I", *pool)


def executable(seed, count):
    """(bytes, the addresses of the functions)"""
    rnd = random.Random(seed)
    groups, room = (count + 39) // 40, 512              # at the beginning, functions that call all others, so that they are found
    at = BASE + groups * room
    body, entries = b"", []
    while len(entries) < count:
        try:
            code = Function(rnd, at, [e for e in entries if at - e < 3500]).make()
        except AssertionError:                          # A branch or a literal would be too far away.
            continue
        code += b"\t\0" * (-len(code) % 32 // 2)        # nop
        entries.append(at)
        body += code
        at += len(code)
    head = b""
    for i in range(groups):
        f = Function(random.Random(0), BASE + i * room, [])
        f.put(words("sts.l pr,@-r{n}", n=15))
        for target in entries[40 * i:40 * (i + 1)] + ([BASE + (i + 1) * room] if i + 1 < groups else []):
            f.load(1, target)
            f.put(words("jsr @r{n}", n=1))
            f.put(words("nop"))
        f.put(words("lds.l @r{m}+,pr", m=15))
        f.put(words("rts"))
        f.put(words("nop"))
        code = f.settled()
        head += code + b"\t\0" * ((room - len(code)) // 2)
    return head + body, entries
