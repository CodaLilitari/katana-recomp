#!/usr/bin/env python3
"""List the library boundary of a game: every function outside the game's own code that
the game's code calls, with what stands behind each one. Read-only.

    python -B tools/boundary.py ../dc-work/boot/1ST_READ.BIN --game 0x8C04D740:0x8C0C13D0
    python -B tools/boundary.py BOOT --game LOW:HIGH --names names.csv --tsv ../dc-work/boundary.tsv

--game gives the address range of the game's own code (a game repository records it).
For each boundary function the report gives:

  callers    game functions that call it directly
  functions  library functions reachable from it through resolved calls, itself included
  code       instructions in those functions
  indirect   unresolved register-indirect calls and jumps among them: where the list of
             reachable functions may be incomplete
  hardware   hardware blocks those functions address (see hwscan.py), "-" for none

A function with no hardware behind it (string, memory and maths routines) can stay
recompiled. The others are what native replacements take over, and their hardware
column says which device model each replacement retires. Calls the game makes through
registers are not seen here; treat the list as a lower bound.
"""

from __future__ import annotations

import argparse
import collections
import csv
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4.analysis import discover  # noqa: E402
from recomp.sh4.files import check_outputs, read_image  # noqa: E402

from hwscan import scan  # noqa: E402


def parse_range(text):
    low, _, high = text.partition(":")
    low, high = int(low, 0), int(high, 0)
    if not 0 <= low < high <= 0x100000000 or low & 1 or high & 1:
        raise argparse.ArgumentTypeError("expected LOW:HIGH with even addresses and LOW below HIGH")
    return low, high


def survey(an, game):
    """Return (rows, unresolved) for the game range. A row is a dict per boundary function."""
    low, high = game
    in_game = lambda a: low <= a < high          # noqa: E731
    callers = collections.defaultdict(set)
    unresolved = 0
    for entry, fn in an.functions.items():
        if not in_game(entry):
            continue
        unresolved += len(fn.unresolved)
        for target in set(fn.calls) | set(fn.tails):
            if not in_game(target) and target in an.functions:
                callers[target].add(entry)

    touched = collections.defaultdict(set)
    for entry, _, _, block, _ in scan(an):
        touched[entry].add(block)

    rows = []
    for target in sorted(callers):
        seen, stack = {target}, [target]
        while stack:
            fn = an.functions[stack.pop()]
            for callee in set(fn.calls) | set(fn.tails):
                if callee in an.functions and callee not in seen and not in_game(callee):
                    seen.add(callee)
                    stack.append(callee)
        blocks = sorted(set().union(*(touched[e] for e in seen)))
        rows.append(dict(address=target, callers=len(callers[target]), functions=len(seen),
                         code=sum(len(an.functions[e].instrs) for e in seen),
                         indirect=sum(len(an.functions[e].unresolved) for e in seen),
                         hardware=blocks))
    return rows, unresolved


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("binary")
    p.add_argument("--base", type=lambda s: int(s, 0), default=0x8C010000)
    p.add_argument("--game", type=parse_range, required=True, help="the game's own code, as LOW:HIGH")
    p.add_argument("--names", help="CSV with address (or entry) and name columns, to label functions")
    p.add_argument("--tsv", help="write every boundary function here")
    args = p.parse_args()
    try:
        check_outputs([args.binary, args.names], [args.tsv])
        b = read_image(args.binary, args.base)
    except (OSError, ValueError) as exc:
        p.error(str(exc))
    names = {}
    if args.names:
        with open(args.names, newline="", encoding="utf-8") as f:
            rows = csv.DictReader(line for line in f if not line.startswith("#"))
            for row in rows:
                key = row.get("address") or row.get("entry")
                if key and row.get("name"):
                    names[int(key, 16) if not key.lower().startswith("0x") else int(key, 0)] = row["name"]

    an = discover(b, [args.base])
    rows, unresolved = survey(an, args.game)
    if args.tsv:                                   # before the listing, which a closed pipe can cut short
        with open(args.tsv, "w", encoding="utf-8", newline="\n") as f:
            f.write("address\tname\tcallers\tfunctions\tcode\tindirect\thardware\n")
            for r in rows:
                f.write(f"{r['address']:#010x}\t{names.get(r['address'], '')}\t{r['callers']}\t{r['functions']}\t"
                        f"{r['code']}\t{r['indirect']}\t{','.join(r['hardware'])}\n")
    with_hw = [r for r in rows if r["hardware"]]
    print(f"{len(rows)} boundary functions called from {args.game[0]:#010x}-{args.game[1]:#010x}; "
          f"{len(with_hw)} reach hardware, {len(rows) - len(with_hw)} do not")
    print(f"{unresolved} register-indirect calls and jumps in the game range are not followed")
    by_block = collections.Counter(block for r in rows for block in r["hardware"])
    for block, count in by_block.most_common():
        print(f"  {block:12} behind {count:3d} boundary functions")
    print()
    print(f"{'address':10}  {'callers':>7}  {'functions':>9}  {'code':>6}  {'indirect':>8}  hardware  name")
    for r in rows:
        print(f"{r['address']:#010x}  {r['callers']:7d}  {r['functions']:9d}  {r['code']:6d}  {r['indirect']:8d}  "
              f"{','.join(r['hardware']) or '-'}  {names.get(r['address'], '')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
