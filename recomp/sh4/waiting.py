"""Loops that wait for an interrupt: they look at main memory, and look again until it has changed.

Nothing but an interrupt or a device can change it, and those come only when something is due (KR_POLL_AT in
runtime/include/kr/kr.h). Until then every turn finds what the turn before found. So all of those turns can go by at
once, with the same virtual time (KR_IDLE_AT), instead of a million times a frame.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

from __future__ import annotations

# What such a loop may consist of, by the instruction's template: which registers it reads and which it writes. n and m
# are the instruction's own, 0 is R0 and t is the T bit.
WORKS = {
    "nop": ("", ""),
    "mov #{i8s},r{n}": ("", "n"),
    "mov r{m},r{n}": ("m", "n"),
    "movt r{n}": ("t", "n"),
    "add #{i8s},r{n}": ("n", "n"),
    "tst #{i8u:#x},r0": ("0", "t"),
    "cmp/eq #{i8s},r0": ("0", "t"),
    "cmp/pz r{n}": ("n", "t"),
    "cmp/pl r{n}": ("n", "t"),
    **{f"{op} r{{m}},r{{n}}": ("m", "n") for op in ("swap.b", "swap.w", "exts.b", "exts.w", "extu.b", "extu.w", "neg", "not")},
    **{f"{op} r{{m}},r{{n}}": ("mn", "n") for op in ("add", "sub", "and", "or", "xor", "xtrct")},
    **{f"{op} r{{m}},r{{n}}": ("mn", "t") for op in ("tst", "cmp/eq", "cmp/hs", "cmp/ge", "cmp/hi", "cmp/gt", "cmp/str")},
    **{f"{op} #{{i8u:#x}},r0": ("0", "0") for op in ("and", "or", "xor")},
    **{f"{op} r{{n}}": ("n", "n") for op in ("shll2", "shlr2", "shll8", "shlr8", "shll16", "shlr16")},
    **{f"{op} r{{n}}": ("n", "nt") for op in ("shll", "shlr", "shal", "shar")},
}
# And the loads: the size of what they load, where the result goes, and how many bytes one step of the displacement is
LOADS = {
    **{f"mov.{s} @r{{m}},r{{n}}": (b, "n", 0) for s, b in (("b", 1), ("w", 2), ("l", 4))},
    "mov.b @({d4x1},r{m}),r0": (1, "0", 1),
    "mov.w @({d4x2},r{m}),r0": (2, "0", 2),
    "mov.l @({d4x4},r{m}),r{n}": (4, "n", 4),
}
LITERALS = {"mov.l @({lit:#x}),r{n}": 4, "mov.w @({lit:#x}),r{n}": 2}
LONGEST = 24                                        # instructions


def _in_main_memory(address: int) -> bool:
    return address & 0x1C000000 == 0x0C000000 and address < 0xE0000000


def only_looks(binary, instrs, labels, mutable, first: int, last: int) -> list[str] | None:
    """The loop from `first` back from the branch at `last`: None if it does more than look. Otherwise what has to be in main
    memory for that to be so, as C expressions of addresses. None of those registers changes in the loop."""
    ins = binary.instr(last)
    if ins is None or ins.mnem not in ("bt", "bf", "bt/s", "bf/s", "bra") or ins.target != first:
        return None
    end = last + (2 if ins.has("delay") else 0)
    if (end - first) // 2 >= LONGEST:
        return None
    body = [binary.instr(a) for a in range(first, end + 2, 2)]
    if any(i is None or i.addr not in instrs for i in body) or any(first < label <= end for label in labels):
        return None
    before, written = set(), set()                  # what a turn takes over from the one before it, and what it writes
    known: dict[str, int] = {}                      # registers that hold a literal at this point
    bases: list[tuple[str, int]] = []
    for i in body:
        template, names = i.entry.template, {"n": f"r{i.n}", "m": f"r{i.m}", "0": "r0", "t": "t"}
        if i.has("branch"):
            if i.addr != last:                      # a way out of the loop
                if i.mnem not in ("bt", "bf") or first <= i.target <= end:
                    return None
            reads, writes = ["t"] if i.mnem != "bra" else [], []
        elif template in LITERALS:
            reads, writes = [], [names["n"]]
        elif template in LOADS:
            size, to, step = LOADS[template]
            base, offset = names["m"], i.disp * step
            reads, writes = [base], [names[to]]
            if base in known:
                if not _in_main_memory(known[base] + offset):
                    return None
            else:
                bases.append((base, offset))
        elif template in WORKS:
            reads, writes = ([names[x] for x in part] for part in WORKS[template])
        else:
            return None
        before.update(r for r in reads if r not in written)
        written.update(writes)
        for r in writes:
            known.pop(r, None)
        if template in LITERALS and binary.contains(i.literal, LITERALS[template]) and i.literal not in mutable:
            value = binary.u32(i.literal) if LITERALS[template] == 4 else binary.u16(i.literal)
            known[names["n"]] = value if LITERALS[template] == 4 else (value ^ 0x8000) - 0x8000 & 0xFFFFFFFF
    if before & written or any(base in written for base, _ in bases):
        return None
    return [f"c->r[{base[1:]}]" + (f" + {offset}u" if offset else "") for base, offset in dict.fromkeys(bases)]
