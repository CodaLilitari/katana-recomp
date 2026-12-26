#!/usr/bin/env python3
"""Recompile an SH-4 executable to C outside the checkout. Keep the output local.

    python -B tools/recompile.py ../dc-work/boot/1ST_READ.BIN --out ../dc-work/generated
    python -B tools/recompile.py ../dc-work/boot/1ST_READ.BIN --out ../dc-work/with-overrides --overrides ../dc-work/overrides.csv

--overrides takes a CSV of `address,function` naming native replacements: calls to
those addresses go to the named C function instead of the recompiled code.
"""

from __future__ import annotations

import argparse
import csv
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4.analysis import discover  # noqa: E402
from recomp.sh4.files import read_image  # noqa: E402
from recomp.sh4.emit import emit_all  # noqa: E402


def read_waits(paths):
    """The player and the recompiler must agree even if the list has comments or repeated addresses."""
    waits = set()
    for name in paths:
        with open(name, encoding="utf-8") as f:
            waits.update(int(word, 16) for line in f for word in line.split("#")[0].split())
    return waits


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("binary")
    p.add_argument("--base", type=lambda s: int(s, 0), default=0x8C010000)
    p.add_argument("--out", required=True)
    p.add_argument("--overrides", action="append", default=[],
                   help="CSV of address,function naming native replacements (repeatable)")
    p.add_argument("--waits", action="append", default=[], metavar="FILE",
                   help="where loops begin that wait for a device by asking a routine again and again: an address on each line "
                        "(repeatable). Only a clock that goes by frames needs to know")
    p.add_argument("--per-file", type=int, default=300)
    args = p.parse_args()
    t0 = time.time()
    if args.per_file <= 0:
        p.error("--per-file must be positive")
    try:
        binary = read_image(args.binary, args.base)
    except (OSError, ValueError) as exc:
        p.error(str(exc))
    an = discover(binary, [args.base])
    overrides = {}
    for table in args.overrides:
        with open(table, newline="", encoding="utf-8") as f:
            for row in csv.DictReader(f):
                address = int(row["address"], 16)
                if overrides.setdefault(address, row["function"]) != row["function"]:
                    p.error(f"{address:08x} is given two replacements")
    try:
        waits = read_waits(args.waits)
        paths = emit_all(an, args.out, overrides, per_file=args.per_file,
                         protected_inputs=(args.binary, *args.overrides, *args.waits), waits=waits)
    except (OSError, ValueError) as exc:
        p.error(str(exc))
    size = sum(os.path.getsize(p) for p in paths)
    print(f"{len(an.functions)} functions -> {len(paths)} C files, {size / 1e6:.1f} MB in {time.time() - t0:.1f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
