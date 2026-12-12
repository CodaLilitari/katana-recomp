#!/usr/bin/env python3
"""Find the functions in an SH-4 executable and report what was found. Read-only.

    python -B tools/sh4scan.py ../dc-work/boot/1ST_READ.BIN                         # summary (base 0x8C010000)
    python -B tools/sh4scan.py ../dc-work/boot/1ST_READ.BIN --json ../dc-work/functions.json   # full function list
    python -B tools/sh4scan.py ../dc-work/boot/1ST_READ.BIN --dis 0x8C010000        # disassemble one function
    python -B tools/sh4scan.py ../dc-work/boot/1ST_READ.BIN --dis 0x8C010000:40     # or N instructions linearly

Keep the JSON report local because it describes the game's code.
"""

from __future__ import annotations

import argparse
import collections
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4.analysis import discover  # noqa: E402
from recomp.sh4.files import check_outputs, read_image  # noqa: E402


def _int(s: str) -> int:
    return int(s, 0)


def disassemble(an, spec: str) -> None:
    b = an.binary
    if ":" in spec:
        start, count = spec.split(":")
        addrs = [_int(start) + 2 * k for k in range(int(count, 0))]
    else:
        fn = an.functions.get(_int(spec)) or an.function_at(_int(spec))
        if fn is None:
            sys.exit(f"no function at {spec}")
        print(f"; function {fn.entry:#010x} ({fn.origin}), {len(fn.instrs)} instructions, "
              f"calls {len(fn.calls)}, unresolved {len(fn.unresolved)}")
        addrs = sorted(fn.instrs)
    prev = None
    for a in addrs:
        if prev is not None and a != prev + 2:
            print("        ...")
        prev = a
        ins = b.instr(a)
        if ins is None:
            print(f"{a:08x}: {b.u16(a):04x}  .word")
            continue
        note = ""
        lit = ins.literal
        if lit is not None and ins.mnem != "mova" and b.contains(lit, ins.literal_size):
            v = b.u32(lit) if ins.literal_size == 4 else b.u16(lit)
            note = f"   ; = {v:#x}"
        print(f"{a:08x}: {ins.raw:04x}  {ins.text()}{note}")


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("binary")
    p.add_argument("--base", type=_int, default=0x8C010000)
    p.add_argument("--entry", type=_int, action="append", help="entry point(s); default: base")
    p.add_argument("--json", help="write the function list here")
    p.add_argument("--dis", help="disassemble a function (ADDR) or a range (ADDR:COUNT)")
    p.add_argument("--no-scan", action="store_true", help="skip the pointer and gap scans")
    args = p.parse_args()
    try:
        check_outputs([args.binary], [args.json])
        b = read_image(args.binary, args.base)
    except (OSError, ValueError) as exc:
        p.error(str(exc))
    an = discover(b, args.entry or [args.base], scan_pointers=not args.no_scan, scan_gaps=not args.no_scan)

    if args.dis:
        disassemble(an, args.dis)
        return 0

    code, lits, total = an.coverage()
    origins = collections.Counter(f.origin for f in an.functions.values())
    unresolved = collections.Counter(kind for f in an.functions.values() for _, kind in f.unresolved)
    tables = sum(len(f.tables) for f in an.functions.values())
    absolute_tables = sum(len(f.absolute_tables) for f in an.functions.values())
    bad = sum(len(f.bad) for f in an.functions.values())
    print(f"binary      {args.binary}: {total} bytes at {args.base:#010x}")
    print(f"functions   {len(an.functions)}  by origin: {dict(origins)}")
    print(f"code        {code} bytes ({100 * code / total:.1f}%), literals and tables {lits} bytes "
          f"({100 * lits / total:.1f}%), rest {total - code - lits} bytes")
    print(f"unresolved  {dict(unresolved)}")
    print(f"jump tables {tables} relative + {absolute_tables} absolute resolved; "
          f"undecodable addresses reached: {bad}")
    print(f"VBR         {[hex(v) for v in sorted(set(an.vbr))]}")
    if args.json:
        out = []
        for f in sorted(an.functions.values(), key=lambda x: x.entry):
            out.append({
                "entry": f"{f.entry:#010x}", "end": f"{f.end:#010x}", "origin": f.origin,
                "instructions": len(f.instrs), "calls": [f"{c:#010x}" for c in sorted(f.calls)],
                "tails": [f"{c:#010x}" for c in sorted(f.tails)],
                "unresolved": [[f"{a:#010x}", k] for a, k in f.unresolved],
                "tables": [[f"{t:#010x}", n, s] for t, n, s in f.tables],
                "absolute_tables": [[f"{a:#010x}", f"{t:#010x}", n,
                                     [f"{target:#010x}" for target in targets]]
                                    for a, (t, n, targets) in sorted(f.absolute_tables.items())],
            })
        with open(args.json, "w", encoding="utf-8") as fh:
            json.dump(out, fh, indent=1)
        print(f"wrote {args.json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
