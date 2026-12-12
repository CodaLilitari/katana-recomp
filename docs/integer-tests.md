# Testing the integer emitter without a disc

Run `python -B tools/test_runtime.py` from the toolkit root. Use
`--cc gcc` or `--cc` with a full path to Clang if needed. Look for
`SH-4 integer differential checks passed (11464 cases)`. This step
needs Python 3.10 or newer and a C11 compiler. It runs on synthetic
instructions and two words of test data.

On 12 December 2026 all 11,464 cases passed under Windows Clang 20.1.8,
Ubuntu Clang 21.1.8 and Ubuntu GCC 15.2.0. The GCC suite also passed with
AddressSanitizer and UndefinedBehaviorSanitizer enabled.

## What gets compared

[sh4_vectors.py](../tests/sh4_vectors.py) builds a tiny function for
each opcode and register pairing. Each has one instruction under test,
then `RTS` and a `NOP` delay slot. Discovery starts at its entry with
the gap and pointer scans disabled. The ordinary [C emitter](../recomp/sh4/emit.py)
translates it. The test runner compiles those functions in a temporary
directory and links the same runtime helpers used by a full build.

A separate calculation in Python uses unbounded integers and explicit
word widths for expected results. It does not call the decoder or emitter.
[The C harness](../tests/test_integer.c) compares R1, R2, T, S, MACH,
MACL and both memory words after each call. The first mismatch reports
the vector number, opcode, field, actual value and expected value.

| Group | Instructions | Cases |
| --- | --- | ---: |
| Arithmetic and shifts | ADDC, ADDV, SUBC, SUBV, NEGC, SHAD, SHLD, DMULS.L, DMULU.L | 9,216 |
| Memory | MOV.B, MOV.W and MOV.L with pre-decrement stores or post-increment loads | 48 |
| Accumulation | MAC.W and MAC.L with saturation off and on | 2,200 |

Each instruction runs with distinct source and destination registers
and with both operands naming R1. Arithmetic uses 16 edge values in each
input position and both starting values of T. In the shared-register
runs, varying R2 checks that an unused register remains untouched.
The multiply-accumulate cases use five signed values per operand and
eleven starting accumulator patterns. The memory tests vary T and S.
Checking the product and the two final addresses cannot establish the
order of the two reads from ordinary RAM.

## Three cases worth keeping

- **A store can write its own address register.** With R1 equal to
  `0x8C000004`, `MOV.L R1,@-R1` writes `0x8C000004` at `0x8C000000`.
  R1 then becomes `0x8C000000`. For the reverse load `MOV.L @R1+,R1`,
  R1 keeps the loaded value. See Renesas [SH-4 Software Manual,
  section 9.56, pp. 332-333](https://www.renesas.com/en/document/mas/sh-4-software-manual?r=1055171#page=354).
- **The unsaturated sum can cross the signed limit.** With S clear,
  adding a product of 1 to `0x7FFFFFFFFFFFFFFF` produces
  `0x8000000000000000`. Both signed operands fit in 32 bits, so their
  product fits in a signed 64-bit value. The runtime performs the
  subsequent addition in unsigned 64-bit arithmetic to get defined
  wraparound. The previous signed addition triggered UBSan in both forms.
- **The high word can contain unrelated bits.** With S set, MAC.L
  starts with the signed low 48 bits. Adding 1 to `0x2345000000000000`
  gives `0x2345000000000001`. Starting from the whole 64-bit value would
  incorrectly clamp the result. The test also checks the upper and lower
  saturation limits.

## Reading the manual

The reference is Renesas REJ09B0318-0600, revision 6.00. For the
arithmetic rows see [sections 9.2-9.3, 9.20-9.21, 9.67, 9.83, 9.86 and
9.96-9.97](https://www.renesas.com/en/document/mas/sh-4-software-manual?r=1055171).
Two saturation details merit a hardware check.

- For MAC.L with S set we use the signed 48-bit range on
  [p. 323](https://www.renesas.com/en/document/mas/sh-4-software-manual?r=1055171#page=345)
  and retain MACH bits 31 through 16 as indicated by the writeback on
  [p. 325](https://www.renesas.com/en/document/mas/sh-4-software-manual?r=1055171#page=347).
  The sign handling in the intervening pseudocode is inconsistent with
  the stated range. The model sign-extends bit 47 before adding.
- For MAC.W with S set we saturate signed MACL to 32 bits. On overflow
  we set MACH bit 0 as described on
  [p. 327](https://www.renesas.com/en/document/mas/sh-4-software-manual?r=1055171#page=349).
  The operation on the following page omits this flag update. We preserve
  MACH on an in-range result, including an already-set bit 0.

The comparison tests these interpretations against generated code.
It leaves physical SH-4 behavior, instruction timing, exception handling
and all other opcodes open. The [call and delay-slot test](headless.md#check-the-toolchain-without-a-disc)
separately exercises the dispatcher across translation units.
