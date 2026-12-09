"""SH-4 instruction decoding, as implemented by the Dreamcast's SH7091.

Written from the instruction encodings in Renesas' SH-4 software manual. Every
16-bit value decodes to an `Instr` or to None (reserved). Floating-point
instructions whose meaning depends on FPSCR.PR (precision) or FPSCR.SZ (transfer
size) carry the `pr` or `sz` flag; `Instr.text()` renders them for a given mode,
and the recompiler resolves them per instruction from its mode tracking.

Patterns are 16-character strings, most significant bit first:
  0/1  fixed bits         n  destination register field   m  source register field
  i    immediate          d  displacement                  b  banked register (3 bits)
"""

from __future__ import annotations

from dataclasses import dataclass

__all__ = ["Instr", "decode", "decode_at", "ENTRIES", "Entry"]

# Flags
BRANCH = "branch"      # transfers control
DELAY = "delay"        # has a delay slot
COND = "cond"          # conditional on T
CALL = "call"          # subroutine call (sets PR)
RET = "ret"            # rts / rte
INDIRECT = "indirect"  # target comes from a register
PR_DEP = "pr"          # meaning depends on FPSCR.PR
SZ_DEP = "sz"          # meaning depends on FPSCR.SZ
PRIV = "priv"          # privileged
PCREL = "pcrel"        # reads a PC-relative literal or forms a PC-relative address
TRAP = "trap"
FPU = "fpu"
NODELAY = "nodelay"    # illegal in a delay slot (branches and PC-modifying instructions)


@dataclass(frozen=True)
class Entry:
    pattern: str
    mnem: str
    template: str
    flags: frozenset
    mask: int
    value: int
    fields: tuple   # (letter, shift, width)


def _entry(pattern: str, mnem: str, template: str, *flags: str) -> Entry:
    assert len(pattern) == 16, pattern
    mask = value = 0
    runs: dict[str, list[int]] = {}
    for i, ch in enumerate(pattern):
        bit = 15 - i
        if ch in "01":
            mask |= 1 << bit
            value |= int(ch) << bit
        else:
            runs.setdefault(ch, []).append(bit)
    fields = []
    for letter, bits in runs.items():
        lo, hi = min(bits), max(bits)
        assert hi - lo + 1 == len(bits), f"non-contiguous field in {pattern}"
        fields.append((letter, lo, len(bits)))
    fl = set(flags)
    if BRANCH in fl:
        fl.add(NODELAY)
    return Entry(pattern, mnem, template, frozenset(fl), mask, value, tuple(fields))


E = _entry
ENTRIES: list[Entry] = [
    # ---- data transfer ------------------------------------------------------
    E("1110nnnniiiiiiii", "mov", "mov #{i8s},r{n}"),
    E("1001nnnndddddddd", "mov.w", "mov.w @({lit:#x}),r{n}", PCREL),
    E("1101nnnndddddddd", "mov.l", "mov.l @({lit:#x}),r{n}", PCREL),
    E("0110nnnnmmmm0011", "mov", "mov r{m},r{n}"),
    E("0010nnnnmmmm0000", "mov.b", "mov.b r{m},@r{n}"),
    E("0010nnnnmmmm0001", "mov.w", "mov.w r{m},@r{n}"),
    E("0010nnnnmmmm0010", "mov.l", "mov.l r{m},@r{n}"),
    E("0110nnnnmmmm0000", "mov.b", "mov.b @r{m},r{n}"),
    E("0110nnnnmmmm0001", "mov.w", "mov.w @r{m},r{n}"),
    E("0110nnnnmmmm0010", "mov.l", "mov.l @r{m},r{n}"),
    E("0010nnnnmmmm0100", "mov.b", "mov.b r{m},@-r{n}"),
    E("0010nnnnmmmm0101", "mov.w", "mov.w r{m},@-r{n}"),
    E("0010nnnnmmmm0110", "mov.l", "mov.l r{m},@-r{n}"),
    E("0110nnnnmmmm0100", "mov.b", "mov.b @r{m}+,r{n}"),
    E("0110nnnnmmmm0101", "mov.w", "mov.w @r{m}+,r{n}"),
    E("0110nnnnmmmm0110", "mov.l", "mov.l @r{m}+,r{n}"),
    E("10000000nnnndddd", "mov.b", "mov.b r0,@({d4x1},r{n})"),
    E("10000001nnnndddd", "mov.w", "mov.w r0,@({d4x2},r{n})"),
    E("0001nnnnmmmmdddd", "mov.l", "mov.l r{m},@({d4x4},r{n})"),
    E("10000100mmmmdddd", "mov.b", "mov.b @({d4x1},r{m}),r0"),
    E("10000101mmmmdddd", "mov.w", "mov.w @({d4x2},r{m}),r0"),
    E("0101nnnnmmmmdddd", "mov.l", "mov.l @({d4x4},r{m}),r{n}"),
    E("0000nnnnmmmm0100", "mov.b", "mov.b r{m},@(r0,r{n})"),
    E("0000nnnnmmmm0101", "mov.w", "mov.w r{m},@(r0,r{n})"),
    E("0000nnnnmmmm0110", "mov.l", "mov.l r{m},@(r0,r{n})"),
    E("0000nnnnmmmm1100", "mov.b", "mov.b @(r0,r{m}),r{n}"),
    E("0000nnnnmmmm1101", "mov.w", "mov.w @(r0,r{m}),r{n}"),
    E("0000nnnnmmmm1110", "mov.l", "mov.l @(r0,r{m}),r{n}"),
    E("11000000dddddddd", "mov.b", "mov.b r0,@({d8x1},gbr)"),
    E("11000001dddddddd", "mov.w", "mov.w r0,@({d8x2},gbr)"),
    E("11000010dddddddd", "mov.l", "mov.l r0,@({d8x4},gbr)"),
    E("11000100dddddddd", "mov.b", "mov.b @({d8x1},gbr),r0"),
    E("11000101dddddddd", "mov.w", "mov.w @({d8x2},gbr),r0"),
    E("11000110dddddddd", "mov.l", "mov.l @({d8x4},gbr),r0"),
    E("11000111dddddddd", "mova", "mova @({lit:#x}),r0", PCREL),
    E("0000nnnn00101001", "movt", "movt r{n}"),
    E("0110nnnnmmmm1000", "swap.b", "swap.b r{m},r{n}"),
    E("0110nnnnmmmm1001", "swap.w", "swap.w r{m},r{n}"),
    E("0010nnnnmmmm1101", "xtrct", "xtrct r{m},r{n}"),
    E("0000nnnn11000011", "movca.l", "movca.l r0,@r{n}"),
    # ---- arithmetic ------------------------------------------------------------
    E("0011nnnnmmmm1100", "add", "add r{m},r{n}"),
    E("0111nnnniiiiiiii", "add", "add #{i8s},r{n}"),
    E("0011nnnnmmmm1110", "addc", "addc r{m},r{n}"),
    E("0011nnnnmmmm1111", "addv", "addv r{m},r{n}"),
    E("10001000iiiiiiii", "cmp/eq", "cmp/eq #{i8s},r0"),
    E("0011nnnnmmmm0000", "cmp/eq", "cmp/eq r{m},r{n}"),
    E("0011nnnnmmmm0010", "cmp/hs", "cmp/hs r{m},r{n}"),
    E("0011nnnnmmmm0011", "cmp/ge", "cmp/ge r{m},r{n}"),
    E("0011nnnnmmmm0110", "cmp/hi", "cmp/hi r{m},r{n}"),
    E("0011nnnnmmmm0111", "cmp/gt", "cmp/gt r{m},r{n}"),
    E("0100nnnn00010001", "cmp/pz", "cmp/pz r{n}"),
    E("0100nnnn00010101", "cmp/pl", "cmp/pl r{n}"),
    E("0010nnnnmmmm1100", "cmp/str", "cmp/str r{m},r{n}"),
    E("0011nnnnmmmm0100", "div1", "div1 r{m},r{n}"),
    E("0010nnnnmmmm0111", "div0s", "div0s r{m},r{n}"),
    E("0000000000011001", "div0u", "div0u"),
    E("0011nnnnmmmm1101", "dmuls.l", "dmuls.l r{m},r{n}"),
    E("0011nnnnmmmm0101", "dmulu.l", "dmulu.l r{m},r{n}"),
    E("0100nnnn00010000", "dt", "dt r{n}"),
    E("0110nnnnmmmm1110", "exts.b", "exts.b r{m},r{n}"),
    E("0110nnnnmmmm1111", "exts.w", "exts.w r{m},r{n}"),
    E("0110nnnnmmmm1100", "extu.b", "extu.b r{m},r{n}"),
    E("0110nnnnmmmm1101", "extu.w", "extu.w r{m},r{n}"),
    E("0000nnnnmmmm1111", "mac.l", "mac.l @r{m}+,@r{n}+"),
    E("0100nnnnmmmm1111", "mac.w", "mac.w @r{m}+,@r{n}+"),
    E("0000nnnnmmmm0111", "mul.l", "mul.l r{m},r{n}"),
    E("0010nnnnmmmm1111", "muls.w", "muls.w r{m},r{n}"),
    E("0010nnnnmmmm1110", "mulu.w", "mulu.w r{m},r{n}"),
    E("0110nnnnmmmm1011", "neg", "neg r{m},r{n}"),
    E("0110nnnnmmmm1010", "negc", "negc r{m},r{n}"),
    E("0011nnnnmmmm1000", "sub", "sub r{m},r{n}"),
    E("0011nnnnmmmm1010", "subc", "subc r{m},r{n}"),
    E("0011nnnnmmmm1011", "subv", "subv r{m},r{n}"),
    # ---- logic -------------------------------------------------------------
    E("0010nnnnmmmm1001", "and", "and r{m},r{n}"),
    E("11001001iiiiiiii", "and", "and #{i8u:#x},r0"),
    E("11001101iiiiiiii", "and.b", "and.b #{i8u:#x},@(r0,gbr)"),
    E("0110nnnnmmmm0111", "not", "not r{m},r{n}"),
    E("0010nnnnmmmm1011", "or", "or r{m},r{n}"),
    E("11001011iiiiiiii", "or", "or #{i8u:#x},r0"),
    E("11001111iiiiiiii", "or.b", "or.b #{i8u:#x},@(r0,gbr)"),
    E("0100nnnn00011011", "tas.b", "tas.b @r{n}"),
    E("0010nnnnmmmm1000", "tst", "tst r{m},r{n}"),
    E("11001000iiiiiiii", "tst", "tst #{i8u:#x},r0"),
    E("11001100iiiiiiii", "tst.b", "tst.b #{i8u:#x},@(r0,gbr)"),
    E("0010nnnnmmmm1010", "xor", "xor r{m},r{n}"),
    E("11001010iiiiiiii", "xor", "xor #{i8u:#x},r0"),
    E("11001110iiiiiiii", "xor.b", "xor.b #{i8u:#x},@(r0,gbr)"),
    # ---- shifts ---------------------------------------------------------------
    E("0100nnnn00000100", "rotl", "rotl r{n}"),
    E("0100nnnn00000101", "rotr", "rotr r{n}"),
    E("0100nnnn00100100", "rotcl", "rotcl r{n}"),
    E("0100nnnn00100101", "rotcr", "rotcr r{n}"),
    E("0100nnnnmmmm1100", "shad", "shad r{m},r{n}"),
    E("0100nnnn00100000", "shal", "shal r{n}"),
    E("0100nnnn00100001", "shar", "shar r{n}"),
    E("0100nnnnmmmm1101", "shld", "shld r{m},r{n}"),
    E("0100nnnn00000000", "shll", "shll r{n}"),
    E("0100nnnn00000001", "shlr", "shlr r{n}"),
    E("0100nnnn00001000", "shll2", "shll2 r{n}"),
    E("0100nnnn00001001", "shlr2", "shlr2 r{n}"),
    E("0100nnnn00011000", "shll8", "shll8 r{n}"),
    E("0100nnnn00011001", "shlr8", "shlr8 r{n}"),
    E("0100nnnn00101000", "shll16", "shll16 r{n}"),
    E("0100nnnn00101001", "shlr16", "shlr16 r{n}"),
    # ---- branches ---------------------------------------------------------------
    E("10001011dddddddd", "bf", "bf {target:#x}", BRANCH, COND),
    E("10001111dddddddd", "bf/s", "bf/s {target:#x}", BRANCH, COND, DELAY),
    E("10001001dddddddd", "bt", "bt {target:#x}", BRANCH, COND),
    E("10001101dddddddd", "bt/s", "bt/s {target:#x}", BRANCH, COND, DELAY),
    E("1010dddddddddddd", "bra", "bra {target:#x}", BRANCH, DELAY),
    E("0000nnnn00100011", "braf", "braf r{n}", BRANCH, DELAY, INDIRECT),
    E("1011dddddddddddd", "bsr", "bsr {target:#x}", BRANCH, DELAY, CALL),
    E("0000nnnn00000011", "bsrf", "bsrf r{n}", BRANCH, DELAY, CALL, INDIRECT),
    E("0100nnnn00101011", "jmp", "jmp @r{n}", BRANCH, DELAY, INDIRECT),
    E("0100nnnn00001011", "jsr", "jsr @r{n}", BRANCH, DELAY, CALL, INDIRECT),
    E("0000000000001011", "rts", "rts", BRANCH, DELAY, RET, INDIRECT),
    E("0000000000101011", "rte", "rte", BRANCH, DELAY, RET, INDIRECT, PRIV),
    # ---- system control ---------------------------------------------------------
    E("0000000000101000", "clrmac", "clrmac"),
    E("0000000001001000", "clrs", "clrs"),
    E("0000000000001000", "clrt", "clrt"),
    E("0000000001011000", "sets", "sets"),
    E("0000000000011000", "sett", "sett"),
    E("0000000000001001", "nop", "nop"),
    E("0000000000111000", "ldtlb", "ldtlb", PRIV),
    E("0000000000011011", "sleep", "sleep", PRIV),
    E("11000011iiiiiiii", "trapa", "trapa #{i8u:#x}", TRAP, NODELAY),
    E("0000nnnn10010011", "ocbi", "ocbi @r{n}"),
    E("0000nnnn10100011", "ocbp", "ocbp @r{n}"),
    E("0000nnnn10110011", "ocbwb", "ocbwb @r{n}"),
    E("0000nnnn10000011", "pref", "pref @r{n}"),
    E("0100mmmm00001110", "ldc", "ldc r{m},sr", PRIV, NODELAY),
    E("0100mmmm00011110", "ldc", "ldc r{m},gbr"),
    E("0100mmmm00101110", "ldc", "ldc r{m},vbr", PRIV),
    E("0100mmmm00111110", "ldc", "ldc r{m},ssr", PRIV),
    E("0100mmmm01001110", "ldc", "ldc r{m},spc", PRIV),
    E("0100mmmm11111010", "ldc", "ldc r{m},dbr", PRIV),
    E("0100mmmm1bbb1110", "ldc", "ldc r{m},r{b}_bank", PRIV),
    E("0100mmmm00000111", "ldc.l", "ldc.l @r{m}+,sr", PRIV, NODELAY),
    E("0100mmmm00010111", "ldc.l", "ldc.l @r{m}+,gbr"),
    E("0100mmmm00100111", "ldc.l", "ldc.l @r{m}+,vbr", PRIV),
    E("0100mmmm00110111", "ldc.l", "ldc.l @r{m}+,ssr", PRIV),
    E("0100mmmm01000111", "ldc.l", "ldc.l @r{m}+,spc", PRIV),
    E("0100mmmm11110110", "ldc.l", "ldc.l @r{m}+,dbr", PRIV),
    E("0100mmmm1bbb0111", "ldc.l", "ldc.l @r{m}+,r{b}_bank", PRIV),
    E("0100mmmm00001010", "lds", "lds r{m},mach"),
    E("0100mmmm00011010", "lds", "lds r{m},macl"),
    E("0100mmmm00101010", "lds", "lds r{m},pr"),
    E("0100mmmm00000110", "lds.l", "lds.l @r{m}+,mach"),
    E("0100mmmm00010110", "lds.l", "lds.l @r{m}+,macl"),
    E("0100mmmm00100110", "lds.l", "lds.l @r{m}+,pr"),
    E("0000nnnn00000010", "stc", "stc sr,r{n}", PRIV),
    E("0000nnnn00010010", "stc", "stc gbr,r{n}"),
    E("0000nnnn00100010", "stc", "stc vbr,r{n}", PRIV),
    E("0000nnnn00110010", "stc", "stc ssr,r{n}", PRIV),
    E("0000nnnn01000010", "stc", "stc spc,r{n}", PRIV),
    E("0000nnnn00111010", "stc", "stc sgr,r{n}", PRIV),
    E("0000nnnn11111010", "stc", "stc dbr,r{n}", PRIV),
    E("0000nnnn1bbb0010", "stc", "stc r{b}_bank,r{n}", PRIV),
    E("0100nnnn00000011", "stc.l", "stc.l sr,@-r{n}", PRIV),
    E("0100nnnn00010011", "stc.l", "stc.l gbr,@-r{n}"),
    E("0100nnnn00100011", "stc.l", "stc.l vbr,@-r{n}", PRIV),
    E("0100nnnn00110011", "stc.l", "stc.l ssr,@-r{n}", PRIV),
    E("0100nnnn01000011", "stc.l", "stc.l spc,@-r{n}", PRIV),
    E("0100nnnn00110010", "stc.l", "stc.l sgr,@-r{n}", PRIV),
    E("0100nnnn11110010", "stc.l", "stc.l dbr,@-r{n}", PRIV),
    E("0100nnnn1bbb0011", "stc.l", "stc.l r{b}_bank,@-r{n}", PRIV),
    E("0000nnnn00001010", "sts", "sts mach,r{n}"),
    E("0000nnnn00011010", "sts", "sts macl,r{n}"),
    E("0000nnnn00101010", "sts", "sts pr,r{n}"),
    E("0100nnnn00000010", "sts.l", "sts.l mach,@-r{n}"),
    E("0100nnnn00010010", "sts.l", "sts.l macl,@-r{n}"),
    E("0100nnnn00100010", "sts.l", "sts.l pr,@-r{n}"),
    # ---- floating point ---------------------------------------------------------
    E("1111nnnnmmmm1100", "fmov", "fmov {Xm},{Xn}", FPU, SZ_DEP),
    E("1111nnnnmmmm1000", "fmov", "fmov{dot} @r{m},{Xn}", FPU, SZ_DEP),
    E("1111nnnnmmmm1010", "fmov", "fmov{dot} {Xm},@r{n}", FPU, SZ_DEP),
    E("1111nnnnmmmm1001", "fmov", "fmov{dot} @r{m}+,{Xn}", FPU, SZ_DEP),
    E("1111nnnnmmmm1011", "fmov", "fmov{dot} {Xm},@-r{n}", FPU, SZ_DEP),
    E("1111nnnnmmmm0110", "fmov", "fmov{dot} @(r0,r{m}),{Xn}", FPU, SZ_DEP),
    E("1111nnnnmmmm0111", "fmov", "fmov{dot} {Xm},@(r0,r{n})", FPU, SZ_DEP),
    E("1111nnnn10001101", "fldi0", "fldi0 fr{n}", FPU),
    E("1111nnnn10011101", "fldi1", "fldi1 fr{n}", FPU),
    E("1111mmmm00011101", "flds", "flds fr{m},fpul", FPU),
    E("1111nnnn00001101", "fsts", "fsts fpul,fr{n}", FPU),
    E("1111nnnn01011101", "fabs", "fabs {Fn}", FPU, PR_DEP),
    E("1111nnnn01001101", "fneg", "fneg {Fn}", FPU, PR_DEP),
    E("1111nnnnmmmm0000", "fadd", "fadd {Fm},{Fn}", FPU, PR_DEP),
    E("1111nnnnmmmm0001", "fsub", "fsub {Fm},{Fn}", FPU, PR_DEP),
    E("1111nnnnmmmm0010", "fmul", "fmul {Fm},{Fn}", FPU, PR_DEP),
    E("1111nnnnmmmm0011", "fdiv", "fdiv {Fm},{Fn}", FPU, PR_DEP),
    E("1111nnnnmmmm0100", "fcmp/eq", "fcmp/eq {Fm},{Fn}", FPU, PR_DEP),
    E("1111nnnnmmmm0101", "fcmp/gt", "fcmp/gt {Fm},{Fn}", FPU, PR_DEP),
    E("1111nnnnmmmm1110", "fmac", "fmac fr0,fr{m},fr{n}", FPU),
    E("1111nnnn01101101", "fsqrt", "fsqrt {Fn}", FPU, PR_DEP),
    E("1111nnnn00101101", "float", "float fpul,{Fn}", FPU, PR_DEP),
    E("1111mmmm00111101", "ftrc", "ftrc {Fm},fpul", FPU, PR_DEP),
    E("1111nnn010101101", "fcnvsd", "fcnvsd fpul,dr{n}", FPU),
    E("1111mmm010111101", "fcnvds", "fcnvds dr{m},fpul", FPU),
    E("1111nnmm11101101", "fipr", "fipr fv{m4},fv{n4}", FPU),
    E("1111nn0111111101", "ftrv", "ftrv xmtrx,fv{n4}", FPU),
    E("1111nnn011111101", "fsca", "fsca fpul,dr{n}", FPU),
    E("1111nnnn01111101", "fsrra", "fsrra fr{n}", FPU),
    E("1111101111111101", "frchg", "frchg", FPU),
    E("1111001111111101", "fschg", "fschg", FPU),
    E("0100mmmm01101010", "lds", "lds r{m},fpscr", FPU),
    E("0100mmmm01011010", "lds", "lds r{m},fpul", FPU),
    E("0100mmmm01100110", "lds.l", "lds.l @r{m}+,fpscr", FPU),
    E("0100mmmm01010110", "lds.l", "lds.l @r{m}+,fpul", FPU),
    E("0000nnnn01101010", "sts", "sts fpscr,r{n}", FPU),
    E("0000nnnn01011010", "sts", "sts fpul,r{n}", FPU),
    E("0100nnnn01100010", "sts.l", "sts.l fpscr,@-r{n}", FPU),
    E("0100nnnn01010010", "sts.l", "sts.l fpul,@-r{n}", FPU),
]
del E


def _build_table() -> list[int]:
    table = [-1] * 65536
    order = sorted(range(len(ENTRIES)), key=lambda k: -bin(ENTRIES[k].mask).count("1"))
    for k in order:
        e = ENTRIES[k]
        free = [b for b in range(16) if not (e.mask >> b) & 1]
        for combo in range(1 << len(free)):
            op = e.value
            for j, b in enumerate(free):
                if (combo >> j) & 1:
                    op |= 1 << b
            if table[op] == -1:
                table[op] = k
    return table


_TABLE = _build_table()


def _sext(value: int, bits: int) -> int:
    sign = 1 << (bits - 1)
    return (value ^ sign) - sign


@dataclass(frozen=True)
class Instr:
    addr: int
    raw: int
    entry: Entry
    n: int = 0
    m: int = 0
    b: int = 0
    imm: int = 0      # raw immediate field
    disp: int = 0     # raw displacement field

    # ---- classification ------------------------------------------------------
    @property
    def mnem(self) -> str:
        return self.entry.mnem

    @property
    def flags(self) -> frozenset:
        return self.entry.flags

    def has(self, flag: str) -> bool:
        return flag in self.entry.flags

    @property
    def target(self) -> int | None:
        """Direct branch target, for bra/bsr/bt/bf (and their /s forms)."""
        m = self.entry.mnem
        if m in ("bra", "bsr"):
            return (self.addr + 4 + _sext(self.disp, 12) * 2) & 0xFFFFFFFF
        if m in ("bt", "bf", "bt/s", "bf/s"):
            return (self.addr + 4 + _sext(self.disp, 8) * 2) & 0xFFFFFFFF
        return None

    @property
    def literal(self) -> int | None:
        """Address of the PC-relative literal this instruction loads (or forms, for mova)."""
        p = self.entry.pattern
        if p.startswith("1001"):              # mov.w @(disp,pc)
            return (self.addr + 4 + self.disp * 2) & 0xFFFFFFFF
        if p.startswith("1101") or p.startswith("11000111"):   # mov.l @(disp,pc) / mova
            return ((self.addr & ~3) + 4 + self.disp * 4) & 0xFFFFFFFF
        return None

    @property
    def literal_size(self) -> int:
        p = self.entry.pattern
        return 2 if p.startswith("1001") else 4

    # ---- rendering -------------------------------------------------------------
    def text(self, pr: int = 0, sz: int = 0) -> str:
        n, m = self.n, self.m
        vals = {
            "n": n, "m": m, "b": self.b,
            "i8s": _sext(self.imm & 0xFF, 8), "i8u": self.imm & 0xFF,
            "d4x1": self.disp, "d4x2": self.disp * 2, "d4x4": self.disp * 4,
            "d8x1": self.disp, "d8x2": self.disp * 2, "d8x4": self.disp * 4,
            "n4": n * 4, "m4": m * 4,
            "dot": "" if sz else ".s",
        }
        lit = self.literal
        if lit is not None:
            vals["lit"] = lit
        tgt = self.target
        if tgt is not None:
            vals["target"] = tgt
        if self.has(PR_DEP):
            vals["Fn"] = f"dr{n}" if pr else f"fr{n}"
            vals["Fm"] = f"dr{m}" if pr else f"fr{m}"
        if self.has(SZ_DEP):
            def x(r: int) -> str:
                if not sz:
                    return f"fr{r}"
                return f"xd{r & ~1}" if r & 1 else f"dr{r}"
            vals["Xn"], vals["Xm"] = x(n), x(m)
        return self.entry.template.format(**vals)

    def __str__(self) -> str:
        return f"{self.addr:08x}: {self.raw:04x}  {self.text()}"


def decode(raw: int, addr: int = 0) -> Instr | None:
    k = _TABLE[raw & 0xFFFF]
    if k < 0:
        return None
    e = ENTRIES[k]
    f = {"n": 0, "m": 0, "b": 0, "imm": 0, "disp": 0}
    for letter, shift, width in e.fields:
        v = (raw >> shift) & ((1 << width) - 1)
        if letter in "nm" and width == 3:
            v <<= 1               # DRn fields (fcnvsd, fcnvds, fsca): keep the even FR index
        key = {"n": "n", "m": "m", "b": "b", "i": "imm", "d": "disp"}[letter]
        f[key] = v
    return Instr(addr=addr, raw=raw & 0xFFFF, entry=e, **f)


def decode_at(data: bytes, offset: int, base: int) -> Instr | None:
    raw = data[offset] | (data[offset + 1] << 8)
    return decode(raw, base + offset)
