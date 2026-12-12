# Reproducible FSCA approximation

The [SH instruction reference](https://shared-ptr.com/sh_insns.html) describes FSCA as a pair of single-precision approximations with absolute error at most 2⁻²¹. A turn is 65,536 steps. Whole turns in the high half of FPUL do not affect the phase. This implementation aims for that numerical bound and consistent results on the tested builds. Exact console lookup-table values and imprecision exceptions remain unverified.

## Why change the host math calls?

At [6888cf7](https://github.com/CodaLilitari/katana-recomp/commit/6888cf75c96f0041729e7e839279278fe6e9e72b), the translated C source agreed between Windows Clang 20 and Linux GCC 15 after line-ending normalization. Some disc-backed runs still took different numbers of virtual cycles. One local diagnostic on the Mos Eisley script saw different FR4 words at the entry to `0x8C073060` from `PR=0x8C07322C`, after a transform routine with three FSCA instructions. This was an early observation in a sampled register trace. It does not prove the first point of divergence.

A standalone sweep of the earlier double-precision sine and cosine expressions followed by conversion to float found differing pairs for **107 phases** under `FE_TOWARDZERO`. At phase `0x4000`, for example, the two sine words were `3F7FFFFF` and `3F800000`. Testing only the host default rounding mode missed this difference.

## Implementation and checks

[The runtime](../runtime/src/kr_core.c) folds each phase into the first quadrant with integer operations. It supplies exact endpoints and evaluates the sine series through the degree-19 term in double precision. At π/2 the omitted term is at most (π/2)²¹ / 21!, below 3 × 10⁻¹⁶ before rounding. Cosine uses the same path one quarter turn ahead. The result is rounded to float with the runtime's selected rounding mode. Keep floating-point contraction disabled in the build.

Run `python -B tools/test_runtime.py`. The [FSCA fixture](../tests/test_fsca.c) checks all phases under both supported modes, including a nonzero high word, exact axes, register placement and quarter-turn symmetry. It also checks the full output using a 32-bit rolling checksum. Starting at zero, multiply by 65,599 and add each raw word, alternating sine then cosine, in increasing phase order. Discard carries past bit 31 after each word.

| Mode | Checksum |
| --- | --- |
| Nearest | `8C289600` |
| Toward zero | `0DCE8200` |

An independent Python calculation used `math.sin` on a full turn in the default rounding mode and exact axis values. For the second column of each pair it added 16,384 steps modulo 65,536. It rounded the double reference to binary32 with `struct.pack`. For truncation it decremented the unsigned word by one when rounding had increased the absolute value. Both checksums matched. These are regression targets for this implementation, not measurements from a Dreamcast.
