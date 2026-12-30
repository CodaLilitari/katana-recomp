"""SH-4 to C: one C function per discovered function, for the runtime in runtime/include/kr/kr.h.

Each instruction becomes a few lines of C following the operation descriptions in
the SH-4 software manual. PC-relative literals are inlined as constants (the boot
executable is loaded at a fixed address), except the pool slots that code is seen
storing to, which are read from memory at run time. Instructions whose meaning depends
on FPSCR.PR or FPSCR.SZ are emitted with a run-time check of the mode bit; static mode
tracking can remove the checks later. A function that names an address in the operand
cache's RAM, or sends a store queue, has its loads and stores of words look in those two
places without a call (kr.h, "near"): it is likely to work there, and no other function
has to grow for it.

Control flow:
  * branches inside a function become `goto` to labels; a branch backwards is a loop
    back edge and passes virtual time (KR_POLL_AT), which is also where interrupts land.
    A loop that only waits for one passes all of the time at once (KR_IDLE_AT, waiting.py);
  * delayed branches evaluate their condition or target first, then the delay slot;
  * calls (bsr, jsr, bsrf) set PR and call the target's C function directly when it is
    known, otherwise through `kr_call` and the dispatch table;
  * rts returns to the C caller; jmp to another function is a tail call;
  * braf through a resolved jump table becomes a switch over the table's targets.

The output is derived from a game's code: it goes in generated/ and is never committed.
"""

from __future__ import annotations

import hashlib
import os
import re
from typing import Iterable

from .analysis import Analysis, _resolve_reg, written_literals
from .files import check_outputs
from .isa import Instr
from .waiting import only_looks

R = "c->r[{}]".format
SZ = "(c->fpscr & KR_FPSCR_SZ)"
PR = "(c->fpscr & KR_FPSCR_PR)"


def fname(addr: int) -> str:
    return f"f_{addr:08x}"


def _sext(v: int, bits: int) -> int:
    s = 1 << (bits - 1)
    return (v ^ s) - s


def _u32(v: int) -> str:
    return f"0x{v & 0xFFFFFFFF:08x}u"


class FunctionEmitter:
    def __init__(self, an: Analysis, fn, known: set[int], overrides: dict[int, str],
                 mutable: set[int] | None = None, waits: frozenset[int] = frozenset()):
        self.an = an
        self.b = an.binary
        self.fn = fn
        self.known = known
        self.overrides = overrides
        self.mutable = mutable or set()   # literal slots written at run time
        self.waits = waits                # where loops begin that wait for a device by asking a routine
        self.instrs = sorted(fn.instrs)
        self.labels: set[int] = {fn.entry}
        self.slots: set[int] = set()
        self.returns: set[int] = set()   # where calls come back: a trace build marks them
        self.static_jumps: dict[int, int] = {}
        self._scan()
        self.near = any(self._works_near(a) for a in self.instrs)

    # ------------------------------------------------------------------ preparation
    def _scan(self) -> None:
        continuations: set[int] = set()

        def edge(src: int, target: int) -> None:
            if target in self.fn.instrs:
                self.labels.add(target)
                if target <= src:
                    continuations.add(target)

        for idx, a in enumerate(self.instrs):
            ins = self.b.instr(a)
            if ins is None:
                continue
            if ins.has("delay"):
                self.slots.add(a + 2)
            if ins.has("call") or ins.mnem == "sleep":
                ret = a + (4 if ins.has("call") else 2)
                if ret in self.fn.instrs:
                    continuations.add(ret)
                    if ins.has("call"):
                        self.returns.add(ret)
            elif ins.target is not None:
                edge(a, ins.target)
            elif ins.mnem == "braf":
                for target in self.fn.braf_targets.get(a, ()):
                    edge(a, target)
            elif a in self.fn.absolute_tables:
                for target in self.fn.absolute_tables[a][2]:
                    edge(a, target)
            elif ins.mnem == "jmp":
                static = self._const_target(idx, ins.n)
                if static is not None:
                    self.static_jumps[a] = static
                    edge(a, self.b.canon(static))
        self.continuations = sorted(continuations)
        self.labels.update(continuations)
        # A slot that something goes to is emitted a second time, by itself. What follows it has to be reached without that.
        self.labels.update(s + 2 for s in self.slots & self.labels if s + 2 in self.fn.instrs)

    def _works_near(self, a: int) -> bool:
        """Whether the instruction at a sends a store queue or loads an address in the cache's RAM."""
        ins = self.b.instr(a)
        if ins is None:
            return False
        if ins.mnem == "pref":
            return True
        return (ins.entry.template == "mov.l @({lit:#x}),r{n}" and self.b.contains(ins.literal, 4)
                and self.b.u32(ins.literal) >> 26 == 0x7C000000 >> 26)

    def _const_target(self, idx: int, reg: int) -> int | None:
        """Statically known value of a register used by a call at self.instrs[idx]."""
        path = []
        k = idx - 1
        while k >= 0 and len(path) < 48:
            a = self.instrs[k]
            if a + 2 != (self.instrs[k + 1] if k + 1 < len(self.instrs) else None):
                break
            ins = self.b.instr(a)
            if ins is None:
                break
            path.insert(0, ins)
            k -= 1
        return _resolve_reg(self.b, path, reg)

    # ------------------------------------------------------------------ emission
    def emit(self) -> str:
        out = [f"void {fname(self.fn.entry)}(kr_ctx *c) {{"]
        if self.continuations:
            out.append("    uint32_t resume = c->resume; c->resume = 0;")
            out += ["    if (resume) {", "        switch (resume) {"]
            for ret in self.continuations:
                out.append(f"        case {_u32(ret)}: goto L_{ret:08x};")
            out += [f"        default: kr_bad_jump(c, {_u32(self.fn.entry)}, resume); return;",
                    "        }", "    }"]
        out.append(f"    KR_ENTER({_u32(self.fn.entry)});")
        if self.fn.entry not in self.fn.instrs:
            out.append(f"    kr_fell_off(c, {_u32(self.fn.entry)}); return;")
            out.append("}")
            return "\n".join(out) + "\n"
        out.append(f"    goto L_{self.fn.entry:08x};")
        # Blocks are address-sorted so shared tails keep their labels. A discovered function
        # can own blocks below its entry, so never rely on the first block being the entry.
        i = 0
        n = len(self.instrs)
        while i < n:
            a = self.instrs[i]
            ins = self.b.instr(a)
            if a in self.slots and a not in self.labels and (a - 2) in self.fn.instrs:
                i += 1
                continue          # emitted with its branch
            if a in self.labels:
                out.append(f"L_{a:08x}:;")
            if a in self.returns:
                out.append(f"    KR_BACK({_u32(self.fn.entry)});")
            if ins is None:
                out.append(f"    kr_fell_off(c, {_u32(a)}); return;")
                i += 1
                continue
            out.append(f"    /* {a:08x}: {ins.text()} */")
            if ins.has("branch"):
                out.extend("    " + line for line in self._branch(ins, i))
            else:
                out.append("    " + self._op(ins))
            nxt = a + (4 if ins.has("delay") else 2)
            ends = ins.mnem in ("bra", "rts", "rte", "jmp", "braf")
            if not ends and nxt not in self.fn.instrs:
                out.append("    " + self._fallthrough(nxt))
            elif not ends and ins.has("delay") and a + 2 in self.labels:
                out.append(f"    goto L_{nxt:08x};   /* past the slot, which is a label as well */")
            i += 1
        out.append("}")
        return "\n".join(out) + "\n"

    def _fallthrough(self, nxt: int) -> str:
        if nxt in self.known:
            return f"{self._callee(nxt)}(c); return;   /* falls into the next function */"
        return f"kr_fell_off(c, {_u32(nxt)}); return;"

    def _callee(self, addr: int) -> str:
        return self.overrides.get(addr, fname(addr))

    def _slot(self, ins: Instr) -> str:
        slot = self.b.instr(ins.addr + 2)
        if slot is None:
            return f"kr_fell_off(c, {_u32(ins.addr + 2)});"
        if slot.has("branch") or slot.has("nodelay"):
            return f"kr_bad_jump(c, {_u32(slot.addr)}, 0); /* illegal slot: {slot.text()} */"
        return f"/* slot {slot.addr:08x}: {slot.text()} */ " + self._op(slot)

    def _goto(self, target: int, src: int | None = None, slot: bool = True) -> str:
        """Jump to target. A jump back inside the function is a loop back edge: it passes
        virtual time for the loop's length and is a safe point for interrupts. If the loop does
        nothing but wait for one, the time until something is due passes at once."""
        if target in self.fn.instrs:
            if src is not None and target <= src:
                cost = self._loop_cost(target, src, slot)
                places = only_looks(self.b, self.fn.instrs, self.labels, self.mutable, target, src)
                if places is not None:
                    looks = " && ".join(f"kr_is_ram({place})" for place in places) or "1"
                    return f"KR_IDLE_AT({looks}, {cost}u, {_u32(target)}); goto L_{target:08x};"
                how = "KR_WAIT_AT" if target in self.waits else "KR_POLL_AT"
                return f"{how}({cost}u, {_u32(target)}); goto L_{target:08x};"
            return f"goto L_{target:08x};"
        if target in self.known:
            return f"{self._callee(target)}(c); return;"
        return f"kr_call(c, {_u32(target)}); return;"

    def _loop_cost(self, target: int, src: int, slot: bool) -> int:
        """Cycles for one pass of a loop from target to the branch at src (one per instruction)."""
        return (src - target) // 2 + (2 if slot else 1)

    def _call(self, target_expr: str, static: int | None) -> str:
        if static is not None:
            fn = self.b.canon(static & 0xFFFFFFFF)
            if fn in self.known or fn in self.overrides:
                return (f"if ({target_expr} == {_u32(static)}) {self._callee(fn)}(c); "
                        f"else kr_call(c, {target_expr});")
        return f"kr_call(c, {target_expr});"

    def _branch(self, ins: Instr, idx: int) -> list[str]:
        m = ins.mnem
        a = ins.addr
        if m in ("bt", "bf"):
            cond = "c->t" if m == "bt" else "!c->t"
            if ins.target not in self.fn.instrs or ins.target <= a:
                return [f"if ({cond}) {{ {self._goto(ins.target, a, slot=False)} }}"]
            return [f"if ({cond}) goto L_{ins.target:08x};"]
        if m in ("bt/s", "bf/s"):
            cond = "c->t" if m == "bt/s" else "!c->t"
            return ["{", f"    uint32_t cond = {cond};", "    " + self._slot(ins),
                    f"    if (cond) {{ {self._goto(ins.target, a)} }}", "}"]
        if m == "bra":
            return ["{", "    " + self._slot(ins), "    " + self._goto(ins.target, a), "}"]
        if m in ("bsr", "jsr", "bsrf"):
            # SH-4 Software Manual 9.9, 9.10, 9.49. Capture the target
            # and set PR before the slot. STS PR in the slot sees PC + 4.
            ret = _u32(a + 4)
            lines = ["{"]
            if m == "bsr":
                t = ins.target
                call = (f"{self._callee(t)}(c);" if t in self.known or t in self.overrides
                        else f"kr_call(c, {_u32(t)});")
            else:
                target = R(ins.n) if m == "jsr" else f"{ret} + {R(ins.n)}"
                lines.append(f"    uint32_t tgt = {target};")
                static = self._const_target(idx, ins.n) if m == "jsr" else None
                call = self._call("tgt", static)
            return lines + [f"    c->pr = {ret};", "    " + self._slot(ins), "    " + call,
                            "    if (c->resume) return;",
                            f"    if (c->pr != {ret}) {{ c->resume = c->pr; return; }}", "}"]
        if m == "rts":
            return ["{", "    " + self._slot(ins), "    return;", "}"]
        if m == "rte":
            return ["{", "    " + self._slot(ins), "    kr_rte(c); return;", "}"]
        if m == "jmp":
            static = self.static_jumps.get(a)
            fn = self.b.canon(static & 0xFFFFFFFF) if static is not None else None
            lines = ["{", f"    uint32_t tgt = {R(ins.n)};", "    " + self._slot(ins)]
            if a in self.fn.absolute_tables:
                lines.append("    switch (tgt) {")
                table, _, targets = self.fn.absolute_tables[a]
                # The guest loads the raw pointer, which can alias the canonical code label.
                cases = {self.b.u32(table + 4 * k): t for k, t in enumerate(targets)}
                for raw, target in sorted(cases.items()):
                    if target in self.fn.instrs:
                        lines.append(f"    case {_u32(raw)}: {self._goto(target, a)}")
                lines += [f"    default: kr_bad_jump(c, {_u32(a)}, tgt); return;", "    }", "}"]
                return lines
            if fn is not None and fn in self.fn.instrs:
                lines.append(f"    if (tgt == {_u32(static)}) {{ {self._goto(fn, a)} }}")
            elif fn is not None and (fn in self.known or fn in self.overrides):
                lines.append(f"    if (tgt == {_u32(static)}) {{ {self._callee(fn)}(c); return; }}")
            lines += ["    kr_call(c, tgt); return;", "}"]
            return lines
        if m == "braf":
            lines = ["{", f"    uint32_t tgt = {_u32(a + 4)} + {R(ins.n)};", "    " + self._slot(ins),
                     "    switch (tgt) {"]
            for t in sorted(set(self.fn.braf_targets.get(a, ()))):
                if t in self.fn.instrs:
                    lines.append(f"    case {_u32(t)}: {self._goto(t, a)}")
            lines += [f"    default: kr_bad_jump(c, {_u32(a)}, tgt); return;", "    }", "}"]
            return lines
        return [f"kr_bad_jump(c, {_u32(a)}, 0); /* unhandled branch {ins.text()} */"]

    # ------------------------------------------------------------------ non-branch instructions
    def _lit(self, ins: Instr) -> int:
        lit = ins.literal
        if ins.literal_size == 2:
            return _sext(self.b.u16(lit), 16) & 0xFFFFFFFF
        return self.b.u32(lit)

    def _op(self, ins: Instr) -> str:
        code = self._plain_op(ins)
        if self.near and "c->r[15]" not in code:             # the stack is in main RAM
            code = re.sub(r"\b(kr_(?:read32|write32|load_pair|store_pair))\(", r"\1_near(", code)
        return code

    def _plain_op(self, ins: Instr) -> str:
        t = ins.entry.template
        n, m = ins.n, ins.m
        Rn, Rm, R0 = R(n), R(m), R(0)
        imm_s = _sext(ins.imm & 0xFF, 8)
        imm_u = ins.imm & 0xFF
        d = ins.disp
        key = t
        mn = ins.mnem

        # ---- data transfer
        if key == "mov #{i8s},r{n}":
            return f"{Rn} = {_u32(imm_s)};"
        if key in ("mov.w @({lit:#x}),r{n}", "mov.l @({lit:#x}),r{n}"):
            if not self.b.contains(ins.literal, ins.literal_size) or ins.literal in self.mutable:
                if ins.literal_size == 2:
                    return f"{Rn} = (uint32_t)(int32_t)(int16_t)kr_read16(c, {_u32(ins.literal)});"
                return f"{Rn} = kr_read32(c, {_u32(ins.literal)});   /* written at run time */"
            return f"{Rn} = {_u32(self._lit(ins))};"
        if key == "mova @({lit:#x}),r0":
            return f"{R0} = {_u32(ins.literal)};"
        if key == "mov r{m},r{n}":
            return f"{Rn} = {Rm};"
        size = {"mov.b": 8, "mov.w": 16, "mov.l": 32, "movca.l": 32}.get(mn)
        if size:
            rd = {8: "(uint32_t)(int32_t)(int8_t)kr_read8(c, {})",
                  16: "(uint32_t)(int32_t)(int16_t)kr_read16(c, {})",
                  32: "kr_read32(c, {})"}[size]
            wr = {8: "kr_write8(c, {}, (uint8_t){});", 16: "kr_write16(c, {}, (uint16_t){});",
                  32: "kr_write32(c, {}, {});"}[size]
            step = size // 8
            if key.endswith("r{m},@r{n}"):
                return wr.format(Rn, Rm)
            if key.endswith("@r{m},r{n}"):
                return f"{Rn} = {rd.format(Rm)};"
            if key.endswith("r{m},@-r{n}"):
                # MOV.B/W/L Rm,@-Rn stores the original value, even for Rm == Rn.
                return wr.format(f"{Rn} - {step}u", Rm) + f" {Rn} -= {step}u;"
            if key.endswith("@r{m}+,r{n}"):
                if m == n:
                    return f"{Rn} = {rd.format(Rm)};"
                return f"{{ uint32_t v = {rd.format(Rm)}; {Rm} += {step}; {Rn} = v; }}"
            if key.startswith(("mov.b r0,@({d4x1}", "mov.w r0,@({d4x2}")):
                return wr.format(f"{Rn} + {d * step}u", R0)
            if key == "mov.l r{m},@({d4x4},r{n})":
                return wr.format(f"{Rn} + {d * 4}u", Rm)
            if key.startswith(("mov.b @({d4x1}", "mov.w @({d4x2}")):
                return f"{R0} = {rd.format(f'{Rm} + {d * step}u')};"
            if key == "mov.l @({d4x4},r{m}),r{n}":
                return f"{Rn} = {rd.format(f'{Rm} + {d * 4}u')};"
            if key.endswith("r{m},@(r0,r{n})"):
                return wr.format(f"{Rn} + {R0}", Rm)
            if key.endswith("@(r0,r{m}),r{n}"):
                return f"{Rn} = {rd.format(f'{R0} + {Rm}')};"
            if "gbr" in key:
                disp = d * step
                if key.startswith(mn + " r0,"):
                    return wr.format(f"c->gbr + {disp}u", R0)
                return f"{R0} = {rd.format(f'c->gbr + {disp}u')};"
            if key == "movca.l r0,@r{n}":
                return wr.format(Rn, R0)
        if mn == "movt":
            return f"{Rn} = c->t;"
        if mn == "swap.b":
            return f"{Rn} = ({Rm} & 0xFFFF0000u) | (({Rm} & 0xFFu) << 8) | (({Rm} >> 8) & 0xFFu);"
        if mn == "swap.w":
            return f"{Rn} = ({Rm} >> 16) | ({Rm} << 16);"
        if mn == "xtrct":
            return f"{Rn} = ({Rn} >> 16) | ({Rm} << 16);"

        # ---- arithmetic
        if key == "add r{m},r{n}":
            return f"{Rn} += {Rm};"
        if key == "add #{i8s},r{n}":
            return f"{Rn} += {_u32(imm_s)};"
        if mn == "addc":
            return (f"{{ uint32_t t1 = {Rn} + {Rm}, t0 = {Rn}; {Rn} = t1 + c->t; "
                    f"c->t = (t0 > t1) || (t1 > {Rn}); }}")
        if mn == "addv":
            return (f"{{ uint32_t x = {Rn}, y = {Rm}, r = x + y; c->t = ((~(x ^ y) & (x ^ r)) >> 31); "
                    f"{Rn} = r; }}")
        if key == "cmp/eq #{i8s},r0":
            return f"c->t = ({R0} == {_u32(imm_s)});"
        cmps = {"cmp/eq": "{n} == {m}", "cmp/hs": "{n} >= {m}", "cmp/hi": "{n} > {m}",
                "cmp/ge": "(int32_t){n} >= (int32_t){m}", "cmp/gt": "(int32_t){n} > (int32_t){m}"}
        if mn in cmps and "r{m}" in key:
            return "c->t = (" + cmps[mn].format(n=Rn, m=Rm) + ");"
        if mn == "cmp/pz":
            return f"c->t = ((int32_t){Rn} >= 0);"
        if mn == "cmp/pl":
            return f"c->t = ((int32_t){Rn} > 0);"
        if mn == "cmp/str":
            return (f"{{ uint32_t x = {Rn} ^ {Rm}; c->t = !((x & 0xFF000000u) && (x & 0x00FF0000u) && "
                    f"(x & 0x0000FF00u) && (x & 0x000000FFu)); }}")
        if mn == "div1":
            return f"kr_div1(c, {m}, {n});"
        if mn == "div0s":
            return f"c->q = {Rn} >> 31; c->m = {Rm} >> 31; c->t = (c->q != c->m);"
        if mn == "div0u":
            return "c->m = c->q = c->t = 0;"
        if mn == "dmuls.l":
            return (f"{{ int64_t p = (int64_t)(int32_t){Rn} * (int32_t){Rm}; "
                    f"c->mach = (uint32_t)((uint64_t)p >> 32); c->macl = (uint32_t)p; }}")
        if mn == "dmulu.l":
            return (f"{{ uint64_t p = (uint64_t){Rn} * {Rm}; c->mach = (uint32_t)(p >> 32); "
                    f"c->macl = (uint32_t)p; }}")
        if mn == "dt":
            return f"{Rn} -= 1; c->t = ({Rn} == 0);"
        if mn == "exts.b":
            return f"{Rn} = (uint32_t)(int32_t)(int8_t){Rm};"
        if mn == "exts.w":
            return f"{Rn} = (uint32_t)(int32_t)(int16_t){Rm};"
        if mn == "extu.b":
            return f"{Rn} = {Rm} & 0xFFu;"
        if mn == "extu.w":
            return f"{Rn} = {Rm} & 0xFFFFu;"
        if mn == "mac.l":
            return f"kr_mac_l(c, {m}, {n});"
        if mn == "mac.w":
            return f"kr_mac_w(c, {m}, {n});"
        if mn == "mul.l":
            return f"c->macl = {Rn} * {Rm};"
        if mn == "muls.w":
            return f"c->macl = (uint32_t)((int32_t)(int16_t){Rn} * (int32_t)(int16_t){Rm});"
        if mn == "mulu.w":
            return f"c->macl = (uint32_t)(uint16_t){Rn} * (uint32_t)(uint16_t){Rm};"
        if mn == "neg":
            return f"{Rn} = 0u - {Rm};"
        if mn == "negc":
            return f"{{ uint32_t tmp = 0u - {Rm}; {Rn} = tmp - c->t; c->t = (0u < tmp) || (tmp < {Rn}); }}"
        if mn == "sub":
            return f"{Rn} -= {Rm};"
        if mn == "subc":
            return (f"{{ uint32_t t1 = {Rn} - {Rm}, t0 = {Rn}; {Rn} = t1 - c->t; "
                    f"c->t = (t0 < t1) || (t1 < {Rn}); }}")
        if mn == "subv":
            return (f"{{ uint32_t x = {Rn}, y = {Rm}, r = x - y; c->t = (((x ^ y) & (x ^ r)) >> 31); "
                    f"{Rn} = r; }}")

        # ---- logic
        logic = {"and": "&", "or": "|", "xor": "^"}
        if mn in logic and key.endswith("r{m},r{n}"):
            return f"{Rn} {logic[mn]}= {Rm};"
        if mn in logic and key.endswith(",r0"):
            return f"{R0} {logic[mn]}= {imm_u:#x}u;"
        if mn in ("and.b", "or.b", "xor.b"):
            op = logic[mn[:-2]]
            return (f"{{ uint32_t ea = c->gbr + {R0}; kr_write8(c, ea, (uint8_t)(kr_read8(c, ea) {op} "
                    f"{imm_u:#x}u)); }}")
        if mn == "not":
            return f"{Rn} = ~{Rm};"
        if mn == "tst" and key == "tst r{m},r{n}":
            return f"c->t = (({Rn} & {Rm}) == 0);"
        if mn == "tst":
            return f"c->t = (({R0} & {imm_u:#x}u) == 0);"
        if mn == "tst.b":
            return f"c->t = ((kr_read8(c, c->gbr + {R0}) & {imm_u:#x}u) == 0);"
        if mn == "tas.b":
            return (f"{{ uint32_t ea = {Rn}; uint8_t v = kr_read8(c, ea); c->t = (v == 0); "
                    f"kr_write8(c, ea, (uint8_t)(v | 0x80u)); }}")

        # ---- shifts
        if mn == "rotl":
            return f"c->t = {Rn} >> 31; {Rn} = ({Rn} << 1) | c->t;"
        if mn == "rotr":
            return f"c->t = {Rn} & 1u; {Rn} = ({Rn} >> 1) | (c->t << 31);"
        if mn == "rotcl":
            return f"{{ uint32_t t = c->t; c->t = {Rn} >> 31; {Rn} = ({Rn} << 1) | t; }}"
        if mn == "rotcr":
            return f"{{ uint32_t t = c->t; c->t = {Rn} & 1u; {Rn} = ({Rn} >> 1) | (t << 31); }}"
        if mn in ("shal", "shll"):
            return f"c->t = {Rn} >> 31; {Rn} <<= 1;"
        if mn == "shar":
            return f"c->t = {Rn} & 1u; {Rn} = (uint32_t)((int32_t){Rn} >> 1);"
        if mn == "shlr":
            return f"c->t = {Rn} & 1u; {Rn} >>= 1;"
        shifts = {"shll2": "<<= 2", "shlr2": ">>= 2", "shll8": "<<= 8", "shlr8": ">>= 8",
                  "shll16": "<<= 16", "shlr16": ">>= 16"}
        if mn in shifts:
            return f"{Rn} {shifts[mn]};"
        if mn == "shad":
            return f"{Rn} = kr_shad({Rn}, {Rm});"
        if mn == "shld":
            return f"{Rn} = kr_shld({Rn}, {Rm});"

        # ---- system
        simple = {"clrmac": "c->mach = c->macl = 0;", "clrs": "c->s = 0;", "clrt": "c->t = 0;",
                  "sets": "c->s = 1;", "sett": "c->t = 1;", "nop": ";", "ldtlb": "; /* ldtlb: no MMU */",
                  "ocbi": "; /* cache */", "ocbp": "; /* cache */", "ocbwb": "; /* cache */"}
        if mn in simple:
            return simple[mn]
        if mn == "sleep":
            return f"kr_sleep(c, {_u32(ins.addr + 2)}); if (c->resume) return;"
        if mn == "trapa":
            return f"kr_trapa(c, {imm_u}u, {_u32(ins.addr)});"
        if mn == "pref":
            return f"kr_pref_at(c, {Rn}, {_u32(ins.addr)});"
        sysreg = {"sr": None, "gbr": "c->gbr", "vbr": "c->vbr", "ssr": "c->ssr", "spc": "c->spc",
                  "dbr": "c->dbr", "sgr": "c->sgr", "mach": "c->mach", "macl": "c->macl", "pr": "c->pr",
                  "fpul": "c->fpul", "fpscr": None}
        if mn in ("ldc", "lds", "ldc.l", "lds.l"):
            reg = key.rsplit(",", 1)[1]
            src = Rm if mn in ("ldc", "lds") else f"kr_read32(c, {Rm})"
            post = f" {Rm} += 4;" if mn.endswith(".l") else ""
            if reg == "sr":
                return f"{{ uint32_t v = {src};{post} kr_set_sr(c, v); }}"
            if reg == "fpscr":
                return f"{{ uint32_t v = {src};{post} kr_set_fpscr(c, v); }}"
            if reg == "r{b}_bank":
                return f"{{ uint32_t v = {src};{post} c->rbank[{ins.b}] = v; }}"
            return f"{{ uint32_t v = {src};{post} {sysreg[reg]} = v; }}"
        if mn in ("stc", "sts", "stc.l", "sts.l"):
            reg = key.split(" ", 1)[1].split(",", 1)[0]
            if reg == "sr":
                val = "kr_get_sr(c)"
            elif reg == "fpscr":
                val = "c->fpscr"
            elif reg == "r{b}_bank":
                val = f"c->rbank[{ins.b}]"
            else:
                val = sysreg[reg]
            if mn.endswith(".l"):
                return f"{{ uint32_t v = {val}; {Rn} -= 4; kr_write32(c, {Rn}, v); }}"
            return f"{Rn} = {val};"

        # ---- floating point
        if mn == "fmov":
            return self._fmov(ins)
        if mn == "fldi0":
            return f"c->fr[{n}] = 0x00000000u;"
        if mn == "fldi1":
            return f"c->fr[{n}] = 0x3F800000u;"
        if mn == "flds":
            return f"c->fpul = c->fr[{m}];"
        if mn == "fsts":
            return f"c->fr[{n}] = c->fpul;"
        if mn == "fabs":
            return f"c->fr[{n}] &= 0x7FFFFFFFu;"
        if mn == "fneg":
            return f"c->fr[{n}] ^= 0x80000000u;"
        arith = {"fadd": "+", "fsub": "-", "fmul": "*", "fdiv": "/"}
        if mn in arith:
            o = arith[mn]
            return (f"if {PR} kr_setd(c, {n}, kr_d(c, {n}) {o} kr_d(c, {m})); "
                    f"else kr_setf(c, {n}, kr_f(c, {n}) {o} kr_f(c, {m}));")
        if mn in ("fcmp/eq", "fcmp/gt"):
            o = "==" if mn == "fcmp/eq" else ">"
            return (f"if {PR} c->t = (kr_d(c, {n}) {o} kr_d(c, {m})); "
                    f"else c->t = (kr_f(c, {n}) {o} kr_f(c, {m}));")
        if mn == "fmac":
            return f"kr_setf(c, {n}, kr_f(c, 0) * kr_f(c, {m}) + kr_f(c, {n}));"
        if mn == "fsqrt":
            return f"if {PR} kr_setd(c, {n}, sqrt(kr_d(c, {n}))); else kr_setf(c, {n}, sqrtf(kr_f(c, {n})));"
        if mn == "float":
            return (f"if {PR} kr_setd(c, {n}, (double)(int32_t)c->fpul); "
                    f"else kr_setf(c, {n}, (float)(int32_t)c->fpul);")
        if mn == "ftrc":
            return f"if {PR} c->fpul = kr_ftrc_d(kr_d(c, {m})); else c->fpul = kr_ftrc_f(kr_f(c, {m}));"
        if mn == "fcnvsd":
            return f"kr_setd(c, {n}, (double)kr_bits_f(c->fpul));"
        if mn == "fcnvds":
            return f"c->fpul = kr_f_bits((float)kr_d(c, {m}));"
        if mn == "fipr":
            return f"kr_fipr(c, {m * 4}, {n * 4});"
        if mn == "ftrv":
            return f"kr_ftrv(c, {n * 4});"
        if mn == "fsca":
            return f"kr_fsca(c, {n});"
        if mn == "fsrra":
            return f"kr_setf(c, {n}, 1.0f / sqrtf(kr_f(c, {n})));"
        if mn == "frchg":
            return "kr_frchg(c);"
        if mn == "fschg":
            return "c->fpscr ^= KR_FPSCR_SZ;"
        return f"kr_bad_jump(c, {_u32(ins.addr)}, 0); /* not emitted: {ins.text()} */"

    def _fmov(self, ins: Instr) -> str:
        t = ins.entry.template
        n, m = ins.n, ins.m
        Rn, Rm, R0 = R(n), R(m), R(0)
        if t == "fmov {Xm},{Xn}":
            return f"if {SZ} kr_fmov_pair(c, {m}, {n}); else c->fr[{n}] = c->fr[{m}];"
        if t == "fmov{dot} @r{m},{Xn}":
            return f"if {SZ} kr_load_pair(c, {n}, {Rm}); else c->fr[{n}] = kr_read32(c, {Rm});"
        if t == "fmov{dot} {Xm},@r{n}":
            return f"if {SZ} kr_store_pair(c, {m}, {Rn}); else kr_write32(c, {Rn}, c->fr[{m}]);"
        if t == "fmov{dot} @r{m}+,{Xn}":
            return (f"if {SZ} {{ kr_load_pair(c, {n}, {Rm}); {Rm} += 8; }} "
                    f"else {{ c->fr[{n}] = kr_read32(c, {Rm}); {Rm} += 4; }}")
        if t == "fmov{dot} {Xm},@-r{n}":
            return (f"if {SZ} {{ {Rn} -= 8; kr_store_pair(c, {m}, {Rn}); }} "
                    f"else {{ {Rn} -= 4; kr_write32(c, {Rn}, c->fr[{m}]); }}")
        if t == "fmov{dot} @(r0,r{m}),{Xn}":
            return (f"if {SZ} kr_load_pair(c, {n}, {R0} + {Rm}); "
                    f"else c->fr[{n}] = kr_read32(c, {R0} + {Rm});")
        if t == "fmov{dot} {Xm},@(r0,r{n})":
            return (f"if {SZ} kr_store_pair(c, {m}, {R0} + {Rn}); "
                    f"else kr_write32(c, {R0} + {Rn}, c->fr[{m}]);")
        return f"kr_bad_jump(c, {_u32(ins.addr)}, 0); /* fmov form */"


def emit_all(an: Analysis, outdir: str, overrides: dict[int, str] | None = None,
             per_file: int = 300, include: str = "kr/kr.h", *, protected_inputs=(), waits=()) -> list[str]:
    """Write funcs.h, func_NNN.c files and dispatch.c into outdir. Returns the .c paths."""
    overrides = overrides or {}
    if per_file <= 0:
        raise ValueError("--per-file must be positive")
    entries = sorted(an.functions)
    header_path = os.path.join(outdir, "funcs.h")
    paths = [os.path.join(outdir, f"func_{i // per_file:03d}.c") for i in range(0, len(entries), per_file)]
    dispatch = os.path.join(outdir, "dispatch.c")
    check_outputs(protected_inputs, [header_path, *paths, dispatch])
    os.makedirs(outdir, exist_ok=True)
    known = set(entries)
    mutable = written_literals(an)
    header = ["#define KR_GENERATED_CODE 1            /* kr.h: the quickest way to main RAM */", f'#include "{include}"', ""]
    header += [f"void {fname(e)}(kr_ctx *c);" for e in entries]
    header += [f"void {name}(kr_ctx *c);" for name in sorted(set(overrides.values()))]
    with open(header_path, "w") as f:
        f.write("/* generated by katana-recomp: derived from a game's code, do not commit */\n")
        f.write("#pragma once\n" + "\n".join(header) + "\n")
    continuations: dict[int, str] = {}
    for i, path in enumerate(paths):
        chunk = entries[i * per_file:(i + 1) * per_file]
        with open(path, "w") as f:
            f.write("/* generated by katana-recomp: derived from a game's code, do not commit */\n")
            f.write('#include "funcs.h"\n\n')
            for e in chunk:
                emitter = FunctionEmitter(an, an.functions[e], known, overrides, mutable, frozenset(waits))
                f.write(emitter.emit())
                f.write("\n")
                for ret in emitter.continuations:
                    continuations.setdefault(ret, fname(e))
    with open(dispatch, "w") as f:
        f.write("/* generated by katana-recomp: derived from a game's code, do not commit */\n")
        f.write('#include "funcs.h"\n\nconst kr_fn_entry kr_fn_table[] = {\n')
        for e in entries:
            f.write(f"    {{ 0x{e:08x}u, {overrides.get(e, fname(e))} }},\n")
        f.write(f"}};\nconst uint32_t kr_fn_count = {len(entries)}u;\n\n")
        f.write("const kr_fn_entry kr_continuation_table[] = {\n")
        if continuations:
            for ret, fn in sorted(continuations.items()):
                f.write(f"    {{ 0x{ret:08x}u, {fn} }},\n")
        else:
            f.write("    { 0, 0 },\n")
        f.write(f"}};\nconst uint32_t kr_continuation_count = {len(continuations)}u;\n\n")
        # What the code was made from, so that a program booting from a disc can check it.
        digest = hashlib.sha256(an.binary.data).digest()
        f.write("const uint8_t kr_boot_sha256[32] = {\n")
        for row in range(0, 32, 16):
            f.write("    " + " ".join(f"0x{b:02x}," for b in digest[row:row + 16]) + "\n")
        f.write(f"}};\nconst uint32_t kr_boot_bytes = {len(an.binary.data)}u;\n")
        f.write(f"const uint32_t kr_boot_base = 0x{an.binary.base:08x}u;\n")
    return [*paths, dispatch]


def emit_functions(an: Analysis, addrs: Iterable[int]) -> str:
    known = set(an.functions)
    mutable = written_literals(an)
    return "".join(FunctionEmitter(an, an.functions[a], known, {}, mutable).emit() for a in addrs)
