"""The parts of a build with --translate: a program that has the recompiler in it and nothing of the game (docs/translate.md)."""

import csv
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]


def replaced(tables):
    """{address: C function}: the routines that a build has in C. Later tables may repeat an earlier one but not change it."""
    found = {}
    for path in tables:
        with open(path, newline="", encoding="utf-8") as stream:
            for row in csv.DictReader(stream):
                address, name = int(row["address"], 16), row["function"]
                if not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", name) or address & 1:
                    raise ValueError(f"{path}: {row['address']} {name!r} is not an address and a C function")
                if found.setdefault(address, name) != name:
                    raise ValueError(f"{address:08x} is given two replacements")
    return dict(sorted(found.items()))


def prepare(args, work):
    """Compiler flags, the program's sources and the runtime's"""
    if args.waits:
        raise ValueError("--translate has the clock that counts instructions, so it knows no --waits")
    rows = replaced(args.overrides)
    out = work / "kr_replaced.c"
    out.write_text("/* written by tools/translate.py */\n#include \"kr_translate.h\"\n" +
                   "".join(f"void {name}(kr_ctx *c);\n" for name in sorted(set(rows.values()))) +
                   "const kr_fn_entry kr_replaced[] = {\n" + "".join(f"    {{0x{a:08x}u, {name}}},\n" for a, name in rows.items()) +
                   f"    {{0, 0}}}};\nconst uint32_t kr_replaced_count = {len(rows)}u;\n", encoding="ascii")
    folder = ROOT / "runtime/translate"
    sources = [out, *sorted(folder.glob("*.c"))]
    if getattr(args, "boot_sha256", None):                  # The player looks whether the disc is the right one.
        boot = work / "kr_boot.c"
        boot.write_text("/* written by tools/translate.py */\n#include \"kr/kr.h\"\nconst uint8_t kr_boot_sha256[32] = {" +
                        ", ".join(f"0x{b:02x}" for b in bytes.fromhex(args.boot_sha256)) +
                        f"}};\nconst uint32_t kr_boot_bytes = {args.boot_bytes}u, kr_boot_base = 0x{args.base:08x}u;\n", encoding="ascii")
        sources.append(boot)
    return ["-DKR_TRANSLATES", "-I", folder], sources, sorted((ROOT / "runtime/src").glob("*.c"))
