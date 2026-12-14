#!/usr/bin/env python3
"""Merge run-time profiles of the library boundary into one table. Read-only.

A trace runner started with KR_BOUNDARY=LOW:HIGH (a game's own code range) prints, at
its stop, what crossed that range's edge during the run: see runtime/src/kr_boundary.c.
This tool reads one or more such logs and adds them up.

    KR_BOUNDARY=8c04d740:8c0c13d0 KR_CYCLES=... ./kr_headless 1ST_READ.BIN 2> ../dc-work/run.log
    python -B tools/boundary_profile.py ../dc-work/run.log --tsv ../dc-work/profile.tsv
    python -B tools/boundary_profile.py LOG... --names names.csv --static boundary.tsv

Rows, one per kind and address:

  call      a function outside the range that code inside it called or jumped to
  callback  a function inside the range entered from outside it
  direct    a function inside the range that touched a device itself

Columns: runs (logs it appears in), calls, irq (entries from interrupt handlers),
callers (most distinct return addresses seen in one run, "+" when the runner's limit
was reached), tail (where a stub jumped on), via (the stub it was reached through),
devices (accesses while it was the innermost boundary call, by device), sample (the
arguments R4-R7 of an early call, with any string they point at).

--static takes the table written by boundary.py and reports the difference: functions
that the static pass listed and no run called, and functions that runs reached and the
static pass could not see (through stubs and function pointers).
"""

from __future__ import annotations

import argparse
import csv
import re
import sys

KINDS = ("call", "callback", "direct")
HEAD = re.compile(r"katana-recomp: boundary (call|callback|direct) ([0-9a-f]{8}) calls=(\d+) irq=(\d+) "
                  r"callers=(\d+)(\+?) tail=([0-9a-f]{8}) via=([0-9a-f]{8}) devices=(\S+)$")
SAMPLE = re.compile(r"katana-recomp: boundary   sample ([0-9a-f]{8}) pr=([0-9a-f]{8}) (.*)$")
TOTAL = re.compile(r"katana-recomp: boundary (interrupt|unowned) devices=(\S+)$")
RANGE = re.compile(r"katana-recomp: boundary range=([0-9a-f]{8}):([0-9a-f]{8}) entries=(\d+) dropped=(\d+) "
                   r"overflow=(\d+) interrupts=(\d+) unfinished=(\d+)$")


def devices(text: str) -> dict[str, int]:
    if text == "-":
        return {}
    out = {}
    for item in text.split(","):
        name, _, count = item.rpartition(":")
        if not name or not count.isdigit():
            raise ValueError(f"malformed device list: {text}")
        out[name] = int(count)
    return out


def parse(lines) -> dict:
    """One log: {'range', 'rows': {(kind, address): row}, 'interrupt', 'unowned', counters}."""
    run = {"rows": {}, "interrupt": {}, "unowned": {}, "range": None, "dropped": 0, "overflow": 0,
           "interrupts": 0, "unfinished": 0}
    last = None
    for raw in lines:
        line = raw.rstrip("\r\n")
        m = HEAD.search(line)
        if m:
            kind, address = m.group(1), int(m.group(2), 16)
            last = run["rows"][(kind, address)] = {
                "calls": int(m.group(3)), "irq": int(m.group(4)), "callers": int(m.group(5)),
                "more": bool(m.group(6)), "tail": int(m.group(7), 16), "via": int(m.group(8), 16),
                "devices": devices(m.group(9)), "samples": []}
            continue
        m = SAMPLE.search(line)
        if m and last is not None:
            last["samples"].append(f"pr={m.group(2)} {m.group(3)}")
            continue
        m = TOTAL.search(line)
        if m:
            run[m.group(1)] = devices(m.group(2))
            continue
        m = RANGE.search(line)
        if m:
            run["range"] = (int(m.group(1), 16), int(m.group(2), 16))
            for key, group in (("dropped", 4), ("overflow", 5), ("interrupts", 6), ("unfinished", 7)):
                run[key] = int(m.group(group))
    if run["range"] is None:
        raise ValueError("no boundary profile in this log (was KR_BOUNDARY set, and is it a trace build?)")
    return run


def add(total: dict[str, int], part: dict[str, int]) -> None:
    for name, count in part.items():
        total[name] = total.get(name, 0) + count


def merge(runs: list[dict]) -> dict:
    ranges = {run["range"] for run in runs}
    if len(ranges) != 1:
        raise ValueError("the logs were profiled with different ranges")
    out = {"range": ranges.pop(), "rows": {}, "interrupt": {}, "unowned": {}, "runs": len(runs)}
    for key in ("dropped", "overflow", "interrupts", "unfinished"):
        out[key] = sum(run[key] for run in runs)
    for run in runs:
        add(out["interrupt"], run["interrupt"])
        add(out["unowned"], run["unowned"])
        for key, row in run["rows"].items():
            merged = out["rows"].setdefault(key, {"runs": 0, "calls": 0, "irq": 0, "callers": 0, "more": False,
                                                  "tail": 0, "via": 0, "devices": {}, "sample": ""})
            merged["runs"] += 1
            merged["calls"] += row["calls"]
            merged["irq"] += row["irq"]
            merged["callers"] = max(merged["callers"], row["callers"])
            merged["more"] |= row["more"]
            merged["tail"] = merged["tail"] or row["tail"]
            merged["via"] = merged["via"] or row["via"]
            add(merged["devices"], row["devices"])
            named = [s for s in row["samples"] if '"' in s]
            if named and '"' not in merged["sample"]:
                merged["sample"] = named[0]
            elif row["samples"] and not merged["sample"]:
                merged["sample"] = row["samples"][0]
    return out


def device_text(counts: dict[str, int]) -> str:
    return ",".join(f"{name}:{count}" for name, count in sorted(counts.items())) or "-"


def load_names(path: str | None) -> dict[int, str]:
    names = {}
    if path:
        with open(path, newline="", encoding="utf-8") as f:
            for row in csv.reader(f):
                if len(row) >= 2 and not row[0].lstrip().startswith("#"):
                    try:
                        names[int(row[0], 16)] = row[1].strip()
                    except ValueError:
                        continue
    return names


def load_static(path: str) -> set[int]:
    with open(path, newline="", encoding="utf-8") as f:
        return {int(row["address"], 16) for row in csv.DictReader(f, delimiter="\t")}


def table(profile: dict, names: dict[int, str]) -> list[list[str]]:
    rows = [["kind", "address", "name", "runs", "calls", "irq", "callers", "tail", "via", "devices", "sample"]]
    for (kind, address), row in sorted(profile["rows"].items(), key=lambda item: (KINDS.index(item[0][0]), item[0][1])):
        rows.append([kind, f"0x{address:08x}", names.get(address, ""), str(row["runs"]), str(row["calls"]),
                     str(row["irq"]), f"{row['callers']}{'+' if row['more'] else ''}",
                     f"0x{row['tail']:08x}" if row["tail"] else "", f"0x{row['via']:08x}" if row["via"] else "",
                     device_text(row["devices"]), row["sample"]])
    return rows


def main() -> int:
    ap = argparse.ArgumentParser(description="Merge run-time library-boundary profiles from trace runner logs.")
    ap.add_argument("logs", nargs="+", help="runner logs (stderr) from runs with KR_BOUNDARY set")
    ap.add_argument("--names", help="CSV of address,name pairs for the name column")
    ap.add_argument("--static", help="table from boundary.py, to compare the static list with the runs")
    ap.add_argument("--tsv", help="write the merged table here (a new file, outside any checkout)")
    args = ap.parse_args()
    try:
        runs = []
        for path in args.logs:
            with open(path, encoding="utf-8", errors="replace") as f:
                runs.append(parse(f))
        profile = merge(runs)
        names = load_names(args.names)
        rows = table(profile, names)
        if args.tsv:
            with open(args.tsv, "x", newline="", encoding="utf-8") as f:
                csv.writer(f, delimiter="\t", lineterminator="\n").writerows(rows)
        static = load_static(args.static) if args.static else None
    except (OSError, ValueError, KeyError) as exc:
        print(f"boundary_profile: {exc}", file=sys.stderr)
        return 1

    low, high = profile["range"]
    count = {kind: sum(1 for key in profile["rows"] if key[0] == kind) for kind in KINDS}
    with_devices = sum(1 for (kind, _), row in profile["rows"].items() if kind == "call" and row["devices"])
    stubs = sum(1 for (kind, _), row in profile["rows"].items() if kind == "call" and row["tail"])
    print(f"range {low:08x}:{high:08x}, {profile['runs']} run(s), {profile['interrupts']} interrupts")
    print(f"calls: {count['call']} functions, {with_devices} with device accesses, {stubs} that jump on")
    print(f"callbacks: {count['callback']} functions; direct device access: {count['direct']} functions")
    print(f"in interrupts: {device_text(profile['interrupt'])}")
    print(f"outside any call: {device_text(profile['unowned'])}")
    if profile["dropped"] or profile["overflow"] or profile["unfinished"]:
        print(f"incomplete: dropped={profile['dropped']} overflow={profile['overflow']} "
              f"unfinished interrupts={profile['unfinished']}")
    if static is not None:
        called = {address for (kind, address) in profile["rows"] if kind == "call"}
        print(f"static list: {len(static)} functions; {len(static & called)} called in these runs, "
              f"{len(static - called)} never; {len(called - static)} called but not in the static list")
    if not args.tsv:
        for row in rows:
            print("\t".join(row))
    return 0


if __name__ == "__main__":
    sys.exit(main())
