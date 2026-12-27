"""Build a port from its own C functions, without a game executable or the SH-4 translator."""

import csv
import hashlib
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]


def bindings(tables):
    """A callback can still be stored as an address in the game's data."""
    entries = {}
    for path in tables:
        with path.open("r", encoding="ascii", newline="") as stream:
            rows = csv.DictReader(stream)
            if rows.fieldnames != ["address", "function"]:
                raise ValueError(f"{path}: expected address,function")
            for row in rows:
                pc, name = row["address"] or "", row["function"] or ""
                if (None in row or not re.fullmatch(r"(?:0[xX])?[0-9a-fA-F]{8}", pc)
                        or not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", name)):
                    raise ValueError(f"{path}:{rows.line_num}: invalid native binding")
                address = int(pc, 16)
                if address & 1 or not address or address in entries:
                    raise ValueError(f"{path}:{rows.line_num}: duplicate or invalid address {pc}")
                entries[address] = name
    if not entries:
        raise ValueError("--standalone needs the port's --overrides tables")
    return sorted(entries.items())


def revision(entries, sources):
    """Include the targets of data callbacks and all supplied C units in the peer identity.

    A binding can change meaning without changing its address or the port's own
    revision. Paths, command-line order and checkout line endings are local choices.
    """
    digest = hashlib.sha256()
    for address, name in entries:
        digest.update(f"{address:08x},{name}\n".encode("ascii"))
    for source in sorted(sources, key=lambda p: p.name):
        digest.update(source.name.encode("utf-8") + b"\0")
        digest.update(source.read_bytes().replace(b"\r\n", b"\n") + b"\0")
    return digest.hexdigest()[:16]


def prepare(args, work):
    if args.binary is not None or args.waits:
        raise ValueError("--standalone does not use a boot executable or --waits")
    if not args.native:
        raise ValueError("--standalone needs the port's --native sources")
    entries = bindings(args.overrides)
    # Only a sorted list of names and identifiers. There is no disc input to this step.
    with (work / "kr_bindings.inc").open("x", encoding="ascii", newline="\n") as out:
        for address, name in entries:
            out.write(f"KR_BIND(0x{address:08x}u, {name})\n")
    print(f"Native C player: {len(entries)} bindings, no recompiler", flush=True)
    return ["-DKR_STANDALONE", "-DKR_FRAME_CLOCK", "-DKR_PATIENCE=KR_CPU_HZ",
            f"-DKR_NATIVE_REVISION=0x{revision(entries, args.native)}ULL", "-I", work]


def runtime(root):
    excluded = {"kr_aica.c", "kr_bios.c", "kr_dev.c"}
    shared = sorted(p for p in (root / "runtime/src").glob("*.c") if p.name not in excluded)
    return shared + sorted((root / "runtime/standalone").glob("*.c"))
