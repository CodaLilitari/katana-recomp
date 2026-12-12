"""Independent integer expectations for test_integer.c. See docs/integer-tests.md."""

from itertools import product
from pathlib import Path
import struct
import sys


MASK = (1 << 32) - 1
RAM = 0x8C000000
EDGES = (0, 1, 2, 31, 32, 33, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000,
         0x80000001, 0xFFFFFFDF, 0xFFFFFFE0, 0xFFFFFFFE, MASK)
# Fields in one row of CPU state: R1, R2, T, S, MACH, MACL, RAM[0:4], RAM[4:8].
INITIAL = (0xDDCCBBAA, 0x11223344)
ALU = (0x312E, 0x312F, 0x312A, 0x312B, 0x612A, 0x412C, 0x412D, 0x312D, 0x3125)
MOV = (0x2124, 0x2125, 0x2126, 0x6124, 0x6125, 0x6126)
MAC = (0x412F, 0x012F)


def signed(word, bits):
    sign = 1 << (bits - 1)
    return (word & (sign - 1)) - (word & sign)


def alu(op, same):
    for x, y, t in product(EDGES, EDGES, (0, 1)):
        m = x if same else y
        hi, lo = INITIAL
        s = (x ^ y) & 1
        before = x, y, t, s, hi, lo, *INITIAL
        if op == 0x312E:  # ADDC
            result = x + m + t
            t = result > MASK
        elif op in (0x312A, 0x612A):  # SUBC, NEGC
            result = (x if op == 0x312A else 0) - m - t
            t = result < 0
        elif op in (0x312F, 0x312B):  # ADDV, SUBV
            term = signed(m, 32)
            result = signed(x, 32) + (term if op == 0x312F else -term)
            t = not -(1 << 31) <= result < (1 << 31)
        elif op in (0x412C, 0x412D):  # SHAD, SHLD
            if m < 1 << 31:
                result = x << (m % 32)
            else:
                count = (-m) % 32 or 32
                result = (signed(x, 32) if op == 0x412C else x) >> count
        else:  # DMULS.L, DMULU.L
            result = x
            value = signed(x, 32) * signed(m, 32) if op == 0x312D else x * m
            hi, lo = divmod(value % (1 << 64), 1 << 32)
        yield before, (result & MASK, y, int(t), s, hi, lo, *INITIAL)


def moves(op, same):
    size = 1 << (op & 3)
    for i, word in enumerate((0x89ABCDEF, 0x02030104, 0x7FFF0080, 0x80008000)):
        t, s = divmod(i, 2)
        if op in MOV[:3]:  # MOV.B/W/L Rm,@-Rn
            x, y = RAM + 4, 0x12345678
            stored = (x if same else y).to_bytes(4, "little")[:size]
            after = word.to_bytes(4, "little")[:4 - size] + stored
            out = x - size, y, int.from_bytes(after, "little")
        else:  # MOV.B/W/L @Rm+,Rn
            x, y = (RAM, 7) if same else (7, RAM)
            out = signed(word, 8 * size) & MASK, y if same else y + size, word
        yield (x, y, t, s, *INITIAL, word, 0), (*out[:2], t, s, *INITIAL, out[2], 0)


def accumulate(op, same):
    size = 2 if op == 0x412F else 4
    bits = size * 8
    high = 1 << (bits - 1)
    values = (0, 1, -1, -high, high - 1)
    accumulators = (0, 1, -1, (1 << 63) - 1, 1 << 63, 0x2345000000000000,
                    0x56787FFFFFFFFFFF, 0xABC0800000000000, 0x135600007FFFFFFF,
                    0x1234000080000000, 0x1234000100000000)
    for a, b, initial, s in product(values, values, accumulators, (0, 1)):
        hi, lo = divmod(initial % (1 << 64), 1 << 32)
        first, second = a % (1 << bits), b % (1 << bits)
        if same and size == 2:
            first, second = first | (second << 16), 0
        x, y = RAM, RAM + 4
        t = (a ^ b) & 1
        before = x, y, t, s, hi, lo, first, second
        precision = (32 if size == 2 else 48) if s else 64
        total = signed(initial, precision) + a * b
        if s:
            limit = 1 << (precision - 1)
            clamped = min(limit - 1, max(-limit, total))
            if size == 2 and total != clamped:
                hi |= 1
            total = clamped
        lo = total & MASK
        if not s:
            hi = (total >> 32) & MASK
        elif size == 4:
            hi = (hi & 0xFFFF0000) | ((total >> 32) & 0xFFFF)
        x += size * (2 if same else 1)
        if not same:
            y += size
        yield before, (x, y, t, s, hi, lo, first, second)


def generate(folder):
    # Only this part uses the implementation under test. Each opcode is
    # followed by RTS and NOP, with both speculative scan passes disabled.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from recomp.sh4.analysis import Binary, discover
    from recomp.sh4.emit import FunctionEmitter

    names = []
    with (folder / "integer_ops.h").open("x", encoding="ascii") as header, \
            (folder / "integer.txt").open("x", encoding="ascii") as cases:
        for op, same in product(ALU + MOV + MAC, (False, True)):
            word = op - 0x10 if same else op  # Rm = R1 instead of R2
            entry = 0x1000 + len(names) * 8
            binary = Binary(struct.pack("<3H", word, 0x000B, 9), entry)
            scan = discover(binary, [entry], scan_pointers=False, scan_gaps=False)
            header.write(FunctionEmitter(scan, scan.functions[entry], {entry}, {}).emit())
            reference = alu if op in ALU else moves if op in MOV else accumulate
            for before, after in reference(op, same):
                values = (len(names), word, *before, *after)
                print(" ".join(f"{v:x}" for v in values), file=cases)
            names.append(f"f_{entry:08x}")
        print("static void (*const ops[])(kr_ctx *) = {", ", ".join(names), "};", file=header)


if __name__ == "__main__":
    scratch = Path.cwd().resolve()
    if any((parent / ".git").exists() for parent in (scratch, *scratch.parents)):
        sys.exit("Run tools/test_runtime.py to generate the fixtures outside Git.")
    generate(scratch)
