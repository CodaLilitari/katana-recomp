#!/usr/bin/env python3
"""Strings in an SH-4 executable and the functions that reference them. Read-only.

    python -B tools/strxref.py ../dc-work/boot/1ST_READ.BIN --names ../dc-work/names.csv    # names from CRI-style error strings
    python -B tools/strxref.py ../dc-work/boot/1ST_READ.BIN --grep KAMUI          # who references matching strings
    python -B tools/strxref.py ../dc-work/boot/1ST_READ.BIN --map                 # string classes per 64 KB of code

CRI's middleware prints errors such as "E9040803:can't get FAD of '%s'.(ADXF_LoadPartition)":
the name in parentheses is the function reporting the error, which names the
function that references the string (confidence "likely"). Output derived from a
game's binary stays local unless it is just names and addresses.
"""

from __future__ import annotations

import argparse
import collections
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

from recomp.sh4.analysis import Binary, discover  # noqa: E402
from recomp.sh4.files import check_outputs, read_image  # noqa: E402

PRINTABLE = re.compile(rb"[\x20-\x7e\t\r\n]{5,}\x00")
CRI_NAME = re.compile(r"\(([A-Za-z_][A-Za-z0-9_]{2,})\)\s*$")
CRI_PREFIX = re.compile(r"^E\d{4,9}[: ]\s*([A-Za-z_][A-Za-z0-9_]{2,})\s*:")


def strings(b: Binary) -> dict[int, str]:
    out = {}
    for m in PRINTABLE.finditer(b.data):
        out[b.base + m.start()] = m.group()[:-1].decode("latin-1")
    return out


def xrefs(an, strs: dict[int, str]) -> dict[int, set[int]]:
    """string address -> functions whose literal pools hold that address."""
    b = an.binary
    refs = collections.defaultdict(set)
    for fn in an.functions.values():
        for lit, size in fn.literals.items():
            if size == 4 and b.contains(lit, 4):
                v = b.u32(lit)
                if v in strs:
                    refs[v].add(fn.entry)
    return refs


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("binary")
    p.add_argument("--base", type=lambda s: int(s, 0), default=0x8C010000)
    p.add_argument("--names", help="write entry,name,confidence,evidence CSV from CRI-style strings")
    p.add_argument("--grep", help="regular expression: show matching strings and their referencing functions")
    p.add_argument("--map", action="store_true", help="string classes by 64 KB of code")
    args = p.parse_args()
    try:
        check_outputs([args.binary], [args.names])
        b = read_image(args.binary, args.base)
    except (OSError, ValueError) as exc:
        p.error(str(exc))
    an = discover(b, [args.base])
    strs = strings(an.binary)
    refs = xrefs(an, strs)
    print(f"{len(strs)} strings, {len(refs)} referenced from {len({f for s in refs.values() for f in s})} functions")

    if args.grep:
        rx = re.compile(args.grep)
        for a, s in sorted(strs.items()):
            if rx.search(s):
                fns = ", ".join(f"{f:#010x}" for f in sorted(refs.get(a, ())))
                print(f"{a:#010x}  {s[:70]!r}  <- {fns or '-'}")

    if args.names:
        votes = collections.defaultdict(collections.Counter)
        for a, s in strs.items():
            m = CRI_NAME.search(s.strip()) or CRI_PREFIX.search(s.strip())
            if not m:
                continue
            for f in refs.get(a, ()):
                votes[f][m.group(1)] += 1
        with open(args.names, "w", encoding="utf-8") as fh:
            fh.write("entry,name,confidence,evidence\n")
            for f, c in sorted(votes.items()):
                name, n = c.most_common(1)[0]
                conf = "likely" if len(c) == 1 else "guess"
                fh.write(f"{f:#010x},{name},{conf},error string names it ({n} of {sum(c.values())})\n")
        print(f"wrote {len(votes)} names to {args.names}")

    if args.map:
        cls = collections.defaultdict(collections.Counter)
        for a, s in strs.items():
            m = CRI_NAME.search(s.strip()) or CRI_PREFIX.search(s.strip())
            kind = "cri" if m else "other"
            for f in refs.get(a, ()):
                cls[f & ~0xFFFF][kind] += 1
        for chunk in sorted(cls):
            print(f"{chunk:#010x}  {dict(cls[chunk])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
