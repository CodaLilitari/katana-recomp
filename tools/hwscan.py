#!/usr/bin/env python3
"""List the hardware a Dreamcast executable's code touches directly, by function. Read-only.

    python -B tools/hwscan.py ../dc-work/boot/1ST_READ.BIN                    # summary by hardware block
    python -B tools/hwscan.py ../dc-work/boot/1ST_READ.BIN --names ../dc-work/names.csv  # also label functions (entry,name)
    python -B tools/hwscan.py ../dc-work/boot/1ST_READ.BIN --tsv ../dc-work/hardware.tsv       # every site (keep local)

A "site" is an instruction that loads a hardware address from a literal pool
(or an instruction such as `pref` and `movca.l` that only makes sense on
hardware). Addresses built arithmetically are not seen; treat the result as a
lower bound.
"""

from __future__ import annotations

import argparse
import collections
import csv
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.dc.memmap import classify  # noqa: E402
from recomp.sh4.analysis import discover  # noqa: E402
from recomp.sh4.files import check_outputs, read_image  # noqa: E402


def scan(an):
    b = an.binary
    sites = []
    for fn in an.functions.values():
        for a in sorted(fn.instrs):
            ins = b.instr(a)
            if ins is None:
                continue
            if ins.mnem == "mov.l" and ins.literal is not None and b.contains(ins.literal, 4):
                value = b.u32(ins.literal)
                c = classify(value)
                if c:
                    sites.append((fn.entry, a, value, c[0], c[1]))
            elif ins.mnem in ("pref", "movca.l", "ocbi", "ocbp", "ocbwb"):
                sites.append((fn.entry, a, None, "cache-op", f"cache operation ({ins.mnem})"))
            elif ins.mnem in ("ldc", "ldc.l", "stc", "stc.l") and ins.has("priv"):
                sites.append((fn.entry, a, None, "priv", f"privileged ({ins.text()})"))
    return sites


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("binary")
    p.add_argument("--base", type=lambda s: int(s, 0), default=0x8C010000)
    p.add_argument("--names", help="CSV of entry,name to label functions")
    p.add_argument("--tsv", help="write every site here")
    args = p.parse_args()
    try:
        check_outputs([args.binary, args.names], [args.tsv])
        b = read_image(args.binary, args.base)
    except (OSError, ValueError) as exc:
        p.error(str(exc))
    an = discover(b, [args.base])
    names = {}
    if args.names:
        with open(args.names, newline="", encoding="utf-8") as f:
            for row in csv.DictReader(f):
                names[int(row["entry"], 0)] = row["name"]
    sites = scan(an)
    by_block = collections.defaultdict(lambda: [0, set()])
    descr = {}
    for entry, a, value, key, name in sites:
        by_block[key][0] += 1
        by_block[key][1].add(entry)
        descr[key] = name if key not in ("cache-op", "priv") else key
    print(f"{len(an.functions)} functions; {len(sites)} hardware sites in "
          f"{len({s[0] for s in sites})} functions")
    for key, (count, fns) in sorted(by_block.items(), key=lambda kv: -kv[1][0]):
        sample = ", ".join((names.get(e) or f"{e:#010x}") for e in sorted(fns)[:6])
        print(f"  {key:12} {count:5d} sites {len(fns):4d} functions  {descr[key]}")
        print(f"  {'':12} e.g. {sample}")
    if args.tsv:
        with open(args.tsv, "w", encoding="utf-8") as f:
            f.write("function\tname\tsite\tvalue\tblock\n")
            for entry, a, value, key, name in sorted(sites):
                v = f"{value:#010x}" if value is not None else ""
                f.write(f"{entry:#010x}\t{names.get(entry, '')}\t{a:#010x}\t{v}\t{key}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
