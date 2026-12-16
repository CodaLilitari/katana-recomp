"""Function discovery for SH-4 executables (Dreamcast boot files and modules).

Recursive traversal from known entry points: follows branches and delay slots,
treats PC-relative literals as data, resolves `jsr`/`jmp` targets loaded from
literal pools, constant `bsrf` displacements and bounds-checked `braf` tables.
Further entries come from exception vectors (`ldc Rm,vbr`), from code addresses
stored in data, and from a prologue scan of the gaps; each function records how
it was found (`origin`) so later stages can weigh it.

The result is a code/data map, not a proof: anything unresolved is listed.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field

from .isa import Instr, decode

__all__ = ["Binary", "Function", "Analysis", "discover"]


class Binary:
    def __init__(self, data: bytes, base: int):
        self.data = data
        self.base = base
        self.end = base + len(data)
        self._cache: dict[int, Instr | None] = {}

    def contains(self, addr: int, size: int = 1) -> bool:
        return self.base <= addr and addr + size <= self.end

    def canon(self, addr: int) -> int:
        """Main RAM is reachable through several mirrors (P0-P3; uncached P2 aliases are common
        for cache-control code). Map a RAM alias onto the segment the binary is loaded in."""
        if addr < 0xE0000000 and (addr & 0x1C000000) == 0x0C000000 and \
                (self.base & 0x1C000000) == 0x0C000000:
            return (self.base & 0xE0000000) | (addr & 0x1FFFFFFF)
        return addr

    def u8(self, addr: int) -> int:
        return self.data[addr - self.base]

    def u16(self, addr: int) -> int:
        o = addr - self.base
        return self.data[o] | (self.data[o + 1] << 8)

    def u32(self, addr: int) -> int:
        o = addr - self.base
        return struct.unpack_from("<I", self.data, o)[0]

    def instr(self, addr: int) -> Instr | None:
        if addr in self._cache:
            return self._cache[addr]
        ins = decode(self.u16(addr), addr) if (self.contains(addr, 2) and not addr & 1) else None
        self._cache[addr] = ins
        return ins


@dataclass
class Function:
    entry: int
    origin: str                                       # call, tail, vector, pointer, scan, entry
    instrs: set[int] = field(default_factory=set)     # addresses of decoded instructions
    calls: set[int] = field(default_factory=set)      # direct or resolved call targets
    tails: set[int] = field(default_factory=set)      # resolved tail-call targets
    literals: dict[int, int] = field(default_factory=dict)   # literal address -> size
    unresolved: list[tuple[int, str]] = field(default_factory=list)  # (address, what)
    tables: list[tuple[int, int, int]] = field(default_factory=list)  # (table, entries, size)
    # Keep the exact targets per braf. Signed and unsigned offsets can both point at code.
    braf_targets: dict[int, list[int]] = field(default_factory=dict)
    # Indirect jmp address -> (absolute table address, entries, targets); entries are u32.
    absolute_tables: dict[int, tuple[int, int, list[int]]] = field(default_factory=dict)
    bad: list[int] = field(default_factory=list)      # undecodable addresses reached

    @property
    def end(self) -> int:
        return max(self.instrs) + 2 if self.instrs else self.entry

    @property
    def size(self) -> int:
        return self.end - self.entry


@dataclass
class Analysis:
    binary: Binary
    functions: dict[int, Function]
    code: set[int]
    data: dict[int, int]          # literal and table address -> size
    vbr: list[int]

    def function_at(self, addr: int) -> Function | None:
        f = self.functions.get(addr)
        if f:
            return f
        best = None
        for fn in self.functions.values():
            if addr in fn.instrs and (best is None or fn.entry > best.entry):
                best = fn
        return best

    def coverage(self) -> tuple[int, int, int]:
        code = len(self.code) * 2
        data = sum(self.data.values())
        return code, data, len(self.binary.data)


# --------------------------------------------------------------------------- helpers

_NO_GPR_WRITE = {
    "cmp/eq", "cmp/hs", "cmp/ge", "cmp/hi", "cmp/gt", "cmp/pz", "cmp/pl", "cmp/str", "tst",
    "tst.b", "dmuls.l", "dmulu.l", "mul.l", "muls.w", "mulu.w", "div0s", "div0u", "trapa",
    "and.b", "or.b", "xor.b", "tas.b", "clrt", "sett", "clrs", "sets", "clrmac", "nop", "pref",
    "ocbi", "ocbp", "ocbwb", "movca.l", "sleep", "ldtlb",
}


def _writes(ins: Instr, reg: int) -> bool:
    """Does `ins` write general register `reg` (including post-increment/pre-decrement)?"""
    t = ins.entry.template
    if "@r{m}+" in t and ins.m == reg:
        return True
    if "@r{n}+" in t and ins.n == reg:
        return True
    if "@-r{n}" in t and ins.n == reg:
        return True
    if ins.has("branch") or ins.mnem in _NO_GPR_WRITE:
        return False
    ops = t.split(" ", 1)[1] if " " in t else ""
    dst = ops.rsplit(",", 1)[-1]
    if dst == "r{n}":
        return ins.n == reg
    if dst == "r0":
        return reg == 0
    return False      # memory, system and floating-point destinations


def _const_regs(b: Binary, path: list[Instr]) -> dict[int, int]:
    """Forward constant propagation over a straight-line path: literal loads, mova, mov #imm,
    register moves and simple ALU operations. Anything else makes its destination unknown."""
    val: dict[int, int] = {}
    M = 0xFFFFFFFF
    for ins in path:
        t = ins.entry.template
        n, m = ins.n, ins.m
        new = None
        lit = ins.literal
        if ins.mnem == "mova":
            new = (0, lit)
        elif lit is not None and ins.mnem in ("mov.l", "mov.w") and b.contains(lit, ins.literal_size):
            v = b.u32(lit) if ins.mnem == "mov.l" else b.u16(lit)
            if ins.mnem == "mov.w" and v & 0x8000:
                v |= 0xFFFF0000
            new = (n, v)
        elif t == "mov #{i8s},r{n}":
            v = ins.imm & 0xFF
            new = (n, (v | 0xFFFFFF00) if v & 0x80 else v)
        elif t == "mov r{m},r{n}":
            new = (n, val.get(m))
        elif t in ("or r{m},r{n}", "and r{m},r{n}", "xor r{m},r{n}", "add r{m},r{n}"):
            a_, b_ = val.get(n), val.get(m)
            if a_ is None or b_ is None:
                new = (n, None)
            else:
                op = t.split()[0]
                new = (n, {"or": a_ | b_, "and": a_ & b_, "xor": a_ ^ b_, "add": (a_ + b_) & M}[op])
        elif t == "add #{i8s},r{n}":
            v = ins.imm & 0xFF
            v = v - 256 if v & 0x80 else v
            new = (n, None if val.get(n) is None else (val[n] + v) & M)
        elif t in ("or #{i8u:#x},r0", "and #{i8u:#x},r0", "xor #{i8u:#x},r0"):
            op = t.split()[0]
            a_ = val.get(0)
            new = (0, None if a_ is None else {"or": a_ | ins.imm, "and": a_ & ins.imm, "xor": a_ ^ ins.imm}[op])
        if new is not None:
            reg, v = new
            if v is None:
                val.pop(reg, None)
            else:
                val[reg] = v & M
            continue
        for r in list(val):
            if _writes(ins, r):
                del val[r]
    return val


def _resolve_reg(b: Binary, path: list[Instr], reg: int) -> int | None:
    """Value of `reg` at the end of `path`, if constant propagation over the path knows it."""
    return _const_regs(b, path[-48:]).get(reg)


def _store_target(b: Binary, path: list[Instr], ins: Instr) -> tuple[int, int] | None:
    """Address and size of the memory written by store `ins`, if the path before it makes
    the address constant; None for anything else."""
    t = ins.entry.template
    mn = ins.mnem
    size = {"mov.b": 1, "mov.w": 2, "mov.l": 4, "movca.l": 4}.get(mn)
    if mn == "fmov" and ("@r{n}" in t or "@-r{n}" in t or "@(r0,r{n})" in t):
        size = 4          # a double store also writes the next word; the literal check covers both
    if size is None or "@" not in t.split(",", 1)[-1]:
        return None
    regs = _const_regs(b, path[-48:])
    M = 0xFFFFFFFF
    if t.endswith("@r{n}"):
        base = regs.get(ins.n)
        return None if base is None else (base & M, size)
    if t.endswith("@-r{n}"):
        base = regs.get(ins.n)
        return None if base is None else ((base - size) & M, size)
    if t.endswith("@(r0,r{n})"):
        base, r0 = regs.get(ins.n), regs.get(0)
        return None if base is None or r0 is None else ((base + r0) & M, size)
    if "@({d4x" in t and t.endswith(",r{n})"):
        base = regs.get(ins.n)
        return None if base is None else ((base + ins.disp * size) & M, size)
    return None


def written_literals(an: "Analysis") -> set[int]:
    """Literal-pool slots that code stores to at a constant address.

    Most literal pools are read-only, and the emitter inlines their values. Some library
    code patches its own pools at run time (Katana's exception stubs store a handler
    address into a pool before copying the stub to VBR, and park a register in a pool
    slot found with mova). Loads from these slots must read memory at run time."""
    owner: dict[int, int] = {}
    for fn in an.functions.values():
        for lit, size in fn.literals.items():
            for k in range(size):
                owner[lit + k] = lit
    b = an.binary
    out: set[int] = set()
    for fn in an.functions.values():
        order = sorted(fn.instrs)
        for i, a in enumerate(order):
            ins = b.instr(a)
            if ins is None or not ins.mnem.startswith(("mov", "fmov")):
                continue
            path: list[Instr] = []
            k = i - 1
            while k >= 0 and len(path) < 48 and order[k] + 2 == order[k + 1]:
                prev = b.instr(order[k])
                if prev is None:
                    break
                path.insert(0, prev)
                k -= 1
            hit = _store_target(b, path, ins)
            if hit is None:
                continue
            addr, size = hit
            addr = b.canon(addr)
            for k in range(size + (4 if ins.mnem == "fmov" else 0)):
                if addr + k in owner:
                    out.add(owner[addr + k])
    return out


def _literal_braf(b: Binary, path: list[Instr], branch: Instr) -> int | None:
    """A PC-relative load immediately before braf can hold one displacement."""
    if not path or (len(path) > 1 and path[-2].has("delay")):
        return None
    prev = path[-1]
    if prev.addr != branch.addr - 2 or prev.n != branch.n or prev.literal is None or \
            prev.mnem not in ("mov.w", "mov.l"):
        return None
    offset = _resolve_reg(b, [prev], branch.n)
    if offset is None:
        return None
    return (branch.addr + 4 + offset) & 0xFFFFFFFF


def _guarded_count(path: list[Instr], load: Instr, size: int) -> int | None:
    """Check that an unsigned comparison guards this indexed load."""
    index = load.m
    scale = size
    guard = reload = None
    for pos in range(len(path) - 1, -1, -1):
        ins = path[pos]
        if ins.has("cond"):
            # The valid edge is the false side of index > limit (or >=).
            after = ins.addr + (4 if ins.has("delay") else 2)
            successor = pos + (after - ins.addr) // 2
            if guard is not None or successor > len(path):
                return None
            valid, invalid = (ins.target, after) if ins.mnem.startswith("bf") else (after, ins.target)
            dest = path[successor].addr if successor < len(path) else load.addr
            if dest != valid or invalid == load.addr or any(i.addr == invalid for i in path[successor:]):
                return None
            guard = ins
            continue
        if ins.mnem in ("cmp/hi", "cmp/hs"):
            if guard is None or scale != 1:
                return None
            if reload is not None:
                # A register reused for other work can be reloaded from the same
                # unchanged stack word. Reject other stores that might alias it.
                first = path[pos - 1] if pos else None
                if first is None or first.entry != reload.entry or first.n != ins.n or first.n == 15 or \
                        first.m != 15 or first.disp != reload.disp:
                    return None
            elif index != ins.n:
                return None
            bound = _resolve_small(path[:pos], ins.m)
            if bound is None:
                return None
            return bound + (ins.mnem == "cmp/hi")
        # SHLL overwrites T. It can scale the index only after the guard reads T.
        if ins.mnem == "shll" and guard is None and reload is None and ins.n == index and scale == 2:
            scale = 1
            continue
        # A shift of an unrelated register in the guard branch's delay slot is
        # also after the guard read T (Gold's menu dispatch shifts the value
        # copy there). One that writes the index would change its scaling.
        if ins.mnem == "shll2" and guard is None and reload is None and \
                not _writes(ins, index):
            continue
        if ins.mnem not in ("mov", "mov.l", "mov.w", "mov.b", "mova", "add", "xor", "nop",
                            "fmov", "sts.l", "extu.b", "extu.w"):
            return None
        t = ins.entry.template
        if reload is not None:
            disjoint = t == "mov.l r{m},@({d4x4},r{n})" and ins.n == 15 and ins.disp != reload.disp
            if _writes(ins, 15) or (",@" in t and not disjoint):
                return None
        elif _writes(ins, index):
            if t == "mov r{m},r{n}":
                index = ins.m
            elif t == "add r{m},r{n}" and ins.m == index and scale == 2:
                scale = 1
            elif t == "mov.l @({d4x4},r{m}),r{n}" and ins.m == 15 and index != 15:
                reload = ins
            else:
                return None
    return None


def _jump_table(b: Binary, path: list[Instr], braf: Instr,
                earlier: tuple = ()) -> tuple[int, int, int, list[int]] | None:
    """GCC's casesi: bound check, mova table, scaled index, mov.b/w @(r0,Rx), braf. Returns
    (table address, entry count, entry size, targets)."""
    reg = braf.n
    extension = None
    load = None
    for ins in reversed(path[-12:]):
        if ins.has("branch") or ins.has("trap"):
            return None
        if _writes(ins, reg):
            if ins.mnem in ("mov.b", "mov.w") and ins.entry.template.startswith(("mov.b @(r0", "mov.w @(r0")):
                load = ins
            elif ins.entry.template == "mov r{m},r{n}":
                reg = ins.m
                continue
            elif ins.mnem in ("extu.b", "extu.w") and extension is None:
                # Follow the source of this extension back to its actual table load.
                extension = ins.mnem
                reg = ins.m
                continue
            break
    if load is None:
        return None
    size = 1 if load.mnem == "mov.b" else 2
    if extension and extension[-1] != load.mnem[-1]:
        return None
    unsigned = extension is not None
    before = path[:path.index(load)]
    table = _resolve_reg(b, before, 0)
    if table is None or not b.contains(table):
        return None
    history = (list(earlier) + before)[-48:]
    count = _guarded_count(history, load, size)
    if count is None or not 0 < count <= 1024:
        return None
    targets = []
    for k in range(count):
        a = table + k * size
        if not b.contains(a, size):
            return None
        raw = b.u8(a) if size == 1 else b.u16(a)
        if not unsigned:
            raw -= (1 << (8 * size)) if raw >> (8 * size - 1) else 0
        targets.append(braf.addr + 4 + raw)
    return table, count, size, targets


def _absolute_jump_table(b: Binary, fn: Function, path: list[Instr], jmp: Instr,
                         is_data) -> tuple[int, int, list[int]] | None:
    """Resolve mov.l @(r0,base),target; jmp @target with a local absolute-pointer table.

    There is no reliable bound check for this pattern, so accept only the longest prefix of
    plausible local code pointers followed by a word that terminates the table. Keeping the
    targets inside the current function and before the table avoids consuming arbitrary data.
    """
    reg = jmp.n
    load = None
    for ins in reversed(path):
        if _writes(ins, reg):
            if ins.mnem == "mov.l" and ins.entry.template == "mov.l @(r0,r{m}),r{n}" and ins.n == reg:
                load = ins
            break
    if load is None:
        return None
    table = _resolve_reg(b, path[:path.index(load)], load.m)
    if table is None:
        return None
    table = b.canon(table & 0xFFFFFFFF)
    if table & 3 or not b.contains(table, 4):
        return None

    targets: list[int] = []
    for k in range(1025):
        a = table + 4 * k
        if not b.contains(a, 4):
            return None                 # no invalid-word terminator (also enforces the cap)
        target = b.canon(b.u32(a))
        valid = fn.entry <= target < table and not target & 1 and b.contains(target, 2) and \
            b.instr(target) is not None and not is_data(target)
        if not valid:
            break
        targets.append(target)
        if len(targets) > 1024:
            return None                 # a 1025th valid pointer exceeds the cap
    if not targets:
        return None
    return table, len(targets), targets


def _bsrf_target(b: Binary, path: list[Instr], call: Instr, is_data) -> int | None:
    """Resolve a displacement from the current straight-line block before BSRF."""
    # A slot belongs to the preceding transfer. In particular, a call can
    # clobber a constant even if its slot just assigned it. Look back one
    # instruction beyond the propagation window to catch that boundary.
    window = path[-49:]
    for i in range(len(window) - 1, -1, -1):
        ins = window[i]
        if ins.has("branch") or ins.has("trap") or ins.entry.template.endswith(",sr"):
            window = window[i + (2 if ins.has("delay") else 1):]
            break
    displacement = _resolve_reg(b, window, call.n)
    if displacement is None:
        return None
    target = b.canon((call.addr + 4 + displacement) & 0xFFFFFFFF)
    if is_data(target) or b.instr(target) is None:
        return None
    return target


def _resolve_small(path: list[Instr], reg: int) -> int | None:
    # Only callee-saved registers can carry the bound across a call.
    saved = 8 <= reg <= 14
    for i in range(len(path) - 1, -1, -1):
        ins = path[i]
        if ins.has("trap") or (not saved and (ins.has("call") or ins.entry.template.endswith(",sr"))):
            return None
        if _writes(ins, reg):
            if not saved and i and path[i - 1].has("call"):  # call delay slot
                return None
            if ins.mnem == "mov" and ins.entry.template.startswith("mov #"):
                v = ins.imm & 0xFF
                return v - 256 if v & 0x80 else v
            return None
    return None


# --------------------------------------------------------------------------- traversal

def _is_data(data: dict[int, int], addr: int) -> bool:
    return addr in data or data.get(addr - 2) == 4

def _trace(b: Binary, fn: Function, data: dict[int, int],
           new_entries: list[tuple[int, str]], vbr: list[int]) -> None:
    """Trace one function. Reads the global data marks; writes only to `fn`
    (instructions, literals, tables), so a tentative function can be thrown away."""
    local: dict[int, int] = {}

    def is_data(a: int) -> bool:
        return _is_data(data, a) or _is_data(local, a)

    # Keep extra history for scheduled bounds checks separate from the
    # ordinary register propagation context used by indirect calls.
    work: list[tuple[int, tuple, tuple]] = [(fn.entry, (), ())]
    seen_starts: set[int] = set()
    while work:
        start, ctx, earlier = work.pop()
        if start in seen_starts:
            continue
        seen_starts.add(start)
        path: list[Instr] = list(ctx)
        addr = start
        while True:
            if addr in fn.instrs and addr != start:
                break
            ins = b.instr(addr)
            if ins is None or is_data(addr):
                fn.bad.append(addr)
                break
            fn.instrs.add(addr)
            path.append(ins)
            if ins.literal is not None and ins.mnem != "mova" and b.contains(ins.literal):
                fn.literals[ins.literal] = ins.literal_size
                local[ins.literal] = ins.literal_size
            if ins.mnem == "ldc" and ins.entry.template.endswith(",vbr"):
                v = _resolve_reg(b, path[:-1], ins.m)
                if v is not None:
                    vbr.append(v)
            if not ins.has("branch"):
                if ins.mnem in ("sleep",):
                    pass
                if ins.has("trap"):
                    pass
                addr += 2
                continue

            slot = None
            if ins.has("delay"):
                slot = b.instr(addr + 2)
                if slot is None or is_data(addr + 2):
                    fn.bad.append(addr + 2)
                    break
                fn.instrs.add(addr + 2)
                if slot.literal is not None and slot.mnem != "mova" and b.contains(slot.literal):
                    fn.literals[slot.literal] = slot.literal_size
                    local[slot.literal] = slot.literal_size
            after = addr + (4 if ins.has("delay") else 2)
            m = ins.mnem

            if m in ("bt", "bf", "bt/s", "bf/s"):
                # The delay slot runs on both edges. A bound loaded or
                # overwritten there must also reach the taken successor.
                work.append((ins.target, tuple(path[-8:] + ([slot] if slot else [])), tuple(path[-48:-8])))
                addr = after
                if slot is not None:
                    path.append(slot)
                continue
            if m == "bra":
                work.append((ins.target, tuple(path[-8:] + ([slot] if slot else [])), ()))
                break
            if m in ("bsr", "jsr", "bsrf"):
                if m == "bsrf":
                    tgt = _bsrf_target(b, path[:-1], ins, is_data)
                else:
                    tgt = ins.target if m == "bsr" else _resolve_reg(b, path[:-1], ins.n)
                    if tgt is not None:
                        tgt = b.canon(tgt & 0xFFFFFFFF)
                if tgt is not None and b.contains(tgt) and not tgt & 1:
                    fn.calls.add(tgt)
                    new_entries.append((tgt, "call"))
                elif tgt is None:
                    fn.unresolved.append((addr, m))
                if slot is not None:
                    path.append(slot)
                addr = after
                if b.instr(addr) is None:
                    break
                continue
            if m in ("rts", "rte"):
                break
            if m == "jmp":
                jt = _absolute_jump_table(b, fn, path[:-1], ins, is_data)
                if jt is not None:
                    table, count, targets = jt
                    fn.absolute_tables[addr] = jt
                    for k in range(count):
                        local[table + 4 * k] = 4
                    for target in targets:
                        work.append((target, (), ()))
                    break
                tgt = _resolve_reg(b, path[:-1], ins.n)
                if tgt is not None:
                    tgt = b.canon(tgt & 0xFFFFFFFF)
                if tgt is not None and b.contains(tgt) and not tgt & 1:
                    fn.tails.add(tgt)
                    new_entries.append((tgt, "tail"))
                else:
                    fn.unresolved.append((addr, "jmp"))
                break
            if m == "braf":
                dest = _literal_braf(b, path[:-1], ins)
                if dest is not None and dest != addr + 2 and not dest & 1 and \
                        b.instr(dest) is not None and not is_data(dest):
                    fn.braf_targets[addr] = [dest]
                    work.append((dest, (), ()))
                    break
                jt = _jump_table(b, path[:-1], ins, earlier)
                if jt is None:
                    fn.unresolved.append((addr, "braf"))
                    break
                table, count, size, targets = jt
                if any(t & 1 or b.instr(t) is None or is_data(t) or table <= t < table + size * count
                       for t in targets):
                    fn.unresolved.append((addr, "braf"))
                    break
                fn.tables.append((table, count, size))
                fn.braf_targets[addr] = targets
                for k in range(count):
                    local[table + k * size] = size
                for t in targets:
                    work.append((t, (), ()))
                break
            break


def _looks_like_entry(b: Binary, addr: int, code: set[int], data: dict[int, int], strict: bool = True) -> bool:
    """Plausible function start. Strict: a stack prologue (or a short leaf ending in rts)
    within the first instructions. Loose: decodes cleanly up to its first branch."""
    if addr & 1 or not b.contains(addr, 8) or addr in code or _is_data(data, addr):
        return False
    prologue = 0
    a = addr
    limit = 12 if strict else 48
    for _ in range(limit):
        ins = b.instr(a)
        if ins is None or _is_data(data, a) or (a != addr and a in code and strict):
            return False
        t = ins.entry.template
        if t in ("sts.l pr,@-r{n}", "mov.l r{m},@-r{n}") and ins.n == 15:
            prologue += 1
        if t == "add #{i8s},r{n}" and ins.n == 15 and ins.imm & 0x80:
            prologue += 1
        if ins.has("branch"):
            if strict:
                return prologue > 0 or ins.mnem == "rts"
            return True
        a += 2
    return prologue > 0


def _at_boundary(b: Binary, addr: int, code: set[int], data: dict[int, int]) -> bool:
    """Does `addr` sit where a function could start: after padding, after a literal pool,
    or right after the delay slot of an unconditional branch or return?"""
    if not b.contains(addr - 4, 4):
        return False
    if b.u16(addr - 2) in (0x0009, 0x0000):
        return True
    if _is_data(data, addr - 2) or _is_data(data, addr - 4):
        return True
    prev = b.instr(addr - 4)
    return prev is not None and prev.mnem in ("rts", "rte", "bra", "jmp", "braf")


def _skip_padding(b: Binary, a: int, code: set[int], data: dict[int, int]) -> tuple[int, bool]:
    """Skip nop (0x0009) and zero padding; returns (first other address, padded?)."""
    start = a
    while b.contains(a, 2) and a not in code and not _is_data(data, a) and b.u16(a) in (0x0009, 0x0000):
        a += 2
    return a, a != start


TENTATIVE = ("pointer", "scan")


def discover(binary: Binary, entries: list[int], scan_pointers: bool = True, scan_gaps: bool = True) -> Analysis:
    functions: dict[int, Function] = {}
    code: set[int] = set()
    data: dict[int, int] = {}
    vbr: list[int] = []
    rejected: set[int] = set()
    pending: list[tuple[int, str]] = [(e, "entry") for e in entries]

    def accept(fn: Function) -> None:
        functions[fn.entry] = fn
        code.update(fn.instrs)
        data.update(fn.literals)
        for table, count, size in fn.tables:
            for k in range(count):
                data[table + k * size] = size
        for table, count, _ in fn.absolute_tables.values():
            for k in range(count):
                data[table + 4 * k] = 4

    def run() -> None:
        while pending:
            addr, origin = pending.pop()
            if addr in functions or addr in rejected or not binary.contains(addr, 2) or addr & 1:
                continue
            fn = Function(addr, origin)
            new: list[tuple[int, str]] = []
            _trace(binary, fn, data, new, vbr)
            if origin in TENTATIVE:
                clash = any(_is_data(data, a) for a in fn.instrs) or \
                    any(a in code for a in fn.literals) or fn.bad
                if clash:
                    rejected.add(addr)
                    continue
            accept(fn)
            pending.extend(new)
            for v in list(vbr):
                for off in (0x100, 0x400, 0x600):
                    if binary.contains(v + off) and v + off not in functions:
                        pending.append((v + off, "vector"))

    run()
    if scan_pointers:
        for _ in range(2):
            for o in range(0, len(binary.data) - 3, 4):
                a = binary.base + o
                if a in code:
                    continue
                v = binary.canon(binary.u32(a))
                if not binary.contains(v, 2) or v in functions or v in rejected:
                    continue
                if _looks_like_entry(binary, v, code, data, strict=True) or \
                        (_at_boundary(binary, v, code, data) and _looks_like_entry(binary, v, code, data, strict=False)):
                    pending.append((v, "pointer"))
            run()
    if scan_gaps:
        text_end = max(code) + 2 if code else binary.end
        for _ in range(3):
            a = binary.base
            while a < text_end:
                if a in code or _is_data(data, a):
                    a += 2
                    continue
                prev = binary.instr(a - 4) if binary.contains(a - 4, 2) else None
                after_return = a - 4 in code and prev is not None and prev.mnem in ("rts", "bra", "jmp")
                after_data = _is_data(data, a - 2) or _is_data(data, a - 4)
                cand, padded = _skip_padding(binary, a, code, data)
                if (after_return or after_data or padded) and cand not in rejected and \
                        _looks_like_entry(binary, cand, code, data, strict=True):
                    pending.append((cand, "scan"))
                    run()
                a = max(a + 2, cand if padded else a + 2)
    return Analysis(binary, functions, code, data, vbr)
