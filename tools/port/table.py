"""Which routines of a game are C: the recompiler's replacement table, how much of the game that is, and the list of all.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

import argparse
import csv
import hashlib
import io
import re

LINE = re.compile(r"^PORT\(([0-9a-f]{8})\)", re.M)
NOTE = """# The game's own routines: where each begins, how many bytes there are until the next, whether anything in the
# program leads to it, and its name if we have one. Written by `{} map`.
"""


def sources(game):
    return sorted(game.path(game.port).glob("*.c"))


def ported(game):
    """[(address, file)] of every PORT(...) line"""
    rows, seen = [], {}
    for path in sources(game):
        text = path.read_text(encoding="utf-8")
        lines = LINE.findall(text)
        if len(re.findall(r"^\s*PORT\b", text, re.M)) != len(lines):
            raise ValueError(f"{path.name}: a PORT line is not PORT(8c123456): eight lower-case digits")
        rows += [(int(address, 16), path.name) for address in lines]
    for address, name in rows:
        if address in seen:
            raise ValueError(f"{address:08x} is in {seen[address]} and in {name}")
        if not game.code[0] <= address < game.code[1]:
            raise ValueError(f"{address:08x} in {name} is outside the game's code")
        seen[address] = name
    return sorted(rows)


def claimed(game):
    """{address: table} for every address that a table of someone else already replaces"""
    found = {}
    for name in game.replaced:
        with game.path(name).open(encoding="utf-8") as f:
            for row in csv.DictReader(line for line in f if not line.startswith("#")):
                found[int(row["address"], 16)] = name
    return found


def table_text(game):
    others, out = claimed(game), io.StringIO()
    out.write("address,function\n")
    for address, name in ported(game):
        if address in others:
            raise ValueError(f"{address:08x} in {name} is already replaced by {others[address]}")
        out.write(f"{address:08x},port_{address:08x}\n")
    return out.getvalue()


def revision_text(game):
    """A routine in C leaves other values than the recompiled one in registers and stack that nobody reads. Two players
    compare all of that, so they have to know whether their ports are the same: this number says which one it is."""
    header, macro = game.revision
    digest = hashlib.sha256()
    folder = game.path(game.port)
    for path in sources(game) + sorted(p for p in folder.glob("*.h") if p != game.path(header)):
        digest.update(path.name.encode() + b"\0" + path.read_bytes().replace(b"\r\n", b"\n") + b"\0")
    return (f"/* Which port this is, for online play. Written by `{game.script} table`. */\n"
            f"#define {macro} 0x{digest.hexdigest()[:8]}u\n")


def numbered(game):
    """The port has to tell the runtime its number, in one place. Without that it would stay switched off online."""
    line = f"PORT_REVISION({game.revision[1]})"
    files = [path.name for path in sources(game) if line in path.read_text(encoding="utf-8")]
    if len(files) != 1:
        raise ValueError(f"{line} has to be in one file of {game.port}, and it is in {', '.join(files) or 'none'}")


def written(game):
    """{path: what `table` writes there}"""
    numbered(game)
    return {game.path(game.table): table_text(game), game.path(game.revision[0]): revision_text(game)}


def routines(game):
    """{address: (size, whether anything leads to it, name)} of all of the game's own routines, as `map` lists them"""
    with game.path(game.routines).open(encoding="utf-8") as f:
        return {int(row["address"], 16): (int(row["size"]), row["reached"] == "yes", row["name"])
                for row in csv.DictReader(line for line in f if not line.startswith("#"))}


def coverage(game):
    """what there is and what is done: {name: number}, and {file: (routines, bytes)}"""
    known, files = routines(game), {}
    for address, name in ported(game):
        if address not in known:
            raise ValueError(f"{address:08x} in {name} is not in {game.routines}")
        n, size = files.get(name, (0, 0))
        files[name] = n + 1, size + known[address][0]
    needed = [size for size, reached, _ in known.values() if reached]
    return {"routines": len(needed), "bytes": sum(needed), "idle": len(known) - len(needed),
            "idle_bytes": sum(size for size, reached, _ in known.values() if not reached),
            "done": sum(n for n, _ in files.values()), "done_bytes": sum(size for _, size in files.values()),
            "named": sum(1 for _, _, name in known.values() if name)}, files


def map_text(game, program, flow, names):
    out = io.StringIO()
    out.write(NOTE.format(game.script) + "address,size,reached,name\n")
    for routine in program.own:
        reached = "yes" if routine in flow.reached else "no"
        out.write(f"{routine:08x},{program.size(routine)},{reached},{names.get(routine, '')}\n")
    return out.getvalue()


def main(game, command, argv):
    parser = argparse.ArgumentParser(prog=f"{game.script} {command}", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    if command == "table":
        parser.add_argument("--check", action="store_true", help="only say whether what it writes is up to date")
    if command == "map":
        parser.add_argument("boot", help="the game's boot executable")
        parser.add_argument("--cache", help="folder for what is worked out once (default: in the system's temporary folder)")
    args = parser.parse_args(argv)
    if command == "map":
        from .flow import Flow
        from .program import Program
        from .read import names
        program = Program(game, args.boot, args.cache)
        text = map_text(game, program, Flow(program, args.cache), names(game, own_map=False))
        game.path(game.routines).write_text(text, encoding="utf-8", newline="\n")
        print(f"{game.routines}: {len(routines(game))} routines")
        return 0
    if command == "table":
        texts = written(game)
        if args.check:
            old = [p.name for p, text in texts.items() if not p.is_file() or p.read_text(encoding="utf-8") != text]
            print(f"out of date: {', '.join(old)}; run python3 -B {game.script} table" if old else "up to date")
            return 1 if old else 0
        for path, text in texts.items():
            path.write_text(text, encoding="utf-8", newline="\n")
        print(f"{game.table}: {len(ported(game))} routines")
        return 0
    c, files = coverage(game)
    print(f"In C:         {c['done']:5} of {c['routines']} routines, {c['done_bytes']:7,} of {c['bytes']:,} bytes "
          f"({c['done_bytes'] / c['bytes']:.2%})")
    print(f"Never used:   {c['idle']:5} more, {c['idle_bytes']:,} bytes: nothing in the program leads to them")
    for name, (n, size) in sorted(files.items()):
        print(f"  {game.port}/{name:<16} {n:4} routines {size:7,} bytes")
    return 0
