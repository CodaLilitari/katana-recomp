#!/usr/bin/env python3
"""Compare two save states part by part (docs/state.md): which parts differ, by how many bytes
and where. For main RAM and video RAM the places are given as guest addresses, grouped into
runs; for the context, register by register. Use it to find what a desync or another host
changed. Exit status: 0 the same, 1 different, 2 not two snapshots of the same parts.
"""

import argparse
import struct
import sys
from pathlib import Path

CONTEXT = ([f"r{i}" for i in range(16)] + [f"rbank{i}" for i in range(8)] +
           ["t", "s", "q", "m", "sr", "gbr", "vbr", "ssr", "spc", "sgr", "dbr", "mach", "macl", "pr", "resume",
            "fpscr", "fpul"] + [f"fr{i}" for i in range(16)] + [f"xf{i}" for i in range(16)] +
           [f"sq{i}" for i in range(16)])
BASES = {"ram": 0x8C000000, "video-ram": 0xA5000000, "sound-ram": 0x00800000}


def read(path):
    data = Path(path).read_bytes()
    if len(data) < 16 or data[:8] != b"KRSTATE1":
        raise ValueError(f"{path}: not a save state")
    version, count = struct.unpack_from("<II", data, 8)
    if version != 1:
        raise ValueError(f"{path}: version {version}, expected 1")
    parts, at = {}, 16
    for _ in range(count):
        if at >= len(data):
            raise ValueError(f"{path}: cut short")
        n = data[at]
        name = data[at + 1:at + 1 + n].decode("ascii")
        flags = data[at + 1 + n]
        size = struct.unpack_from("<Q", data, at + 2 + n)[0]
        start = at + 10 + n
        if start + size > len(data):
            raise ValueError(f"{path}: part {name} runs past the end")
        parts[name] = (flags, data[start:start + size])
        at = start + size
    if at != len(data):
        raise ValueError(f"{path}: something after the last part")
    return parts


def runs(a, b, gap=64):
    """Ranges of differing bytes, merged across gaps shorter than `gap`."""
    out = []
    n = min(len(a), len(b))
    step = 4096
    for page in range(0, n, step):
        if a[page:page + step] == b[page:page + step]:
            continue
        for i in range(page, min(page + step, n)):
            if a[i] != b[i]:
                if out and i - out[-1][1] <= gap:
                    out[-1][1] = i + 1
                    out[-1][2] += 1
                else:
                    out.append([i, i + 1, 1])
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("first", type=Path)
    parser.add_argument("second", type=Path)
    parser.add_argument("--runs", type=int, default=12, help="differing runs to list per part (default 12)")
    args = parser.parse_args(argv)
    try:
        a, b = read(args.first), read(args.second)
    except (OSError, ValueError, struct.error) as exc:
        print(exc, file=sys.stderr)
        return 2
    if list(a) != list(b):
        print("the two have different parts:", sorted(set(a) ^ set(b)), file=sys.stderr)
        return 2
    different = 0
    for name, (flags, first) in a.items():
        second = b[name][1]
        if first == second:
            continue
        different += 1
        kind = {1: "GAME", 2: "HOST"}.get(flags, f"flags {flags}")
        if len(first) != len(second):
            print(f"{name} ({kind}): {len(first)} bytes and {len(second)} bytes")
            continue
        if name == "cpu":
            words = len(first) // 4
            x, y = struct.unpack(f"<{words}I", first), struct.unpack(f"<{words}I", second)
            changed = [f"{CONTEXT[i] if i < len(CONTEXT) else i}: {x[i]:08x} {y[i]:08x}" for i in range(words) if x[i] != y[i]]
            print(f"cpu (GAME): {', '.join(changed)}")
            continue
        found = runs(first, second)
        total = sum(r[2] for r in found)
        base = BASES.get(name)
        print(f"{name} ({kind}): {total} of {len(first)} bytes differ, in {len(found)} runs")
        for start, end, count in found[:args.runs]:
            where = f"{base + start:08x}-{base + end - 1:08x}" if base is not None else f"+{start:#x}-{end - 1:#x}"
            print(f"    {where} ({end - start} bytes, {count} differ)")
        if len(found) > args.runs:
            print(f"    ... {len(found) - args.runs} more runs")
    if not different:
        print("the same")
    return 1 if different else 0


if __name__ == "__main__":
    sys.exit(main())
