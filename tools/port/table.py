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


def library(game):
    """{address: (how it is compared, name)} of the library routines that the game calls (Game.library)"""
    if not game.library:
        return {}
    with game.path(game.library).open(encoding="utf-8") as f:
        rows = {int(row["address"], 16): (row["how"], row["name"]) for row in csv.DictReader(line for line in f if not line.startswith("#"))}
    for address, (how, _) in rows.items():
        if how not in ("call", "run") or game.code[0] <= address < game.code[1]:
            raise ValueError(f"{address:08x} in {game.library}: `how` is `call` or `run`, and the game's own routines are not in it")
    return rows


def ported(game):
    """[(address, file)] of every PORT(...) line"""
    rows, seen, known = [], {}, library(game)
    for path in sources(game):
        text = path.read_text(encoding="utf-8")
        lines = LINE.findall(text)
        if len(re.findall(r"^\s*PORT\b", text, re.M)) != len(lines):
            raise ValueError(f"{path.name}: a PORT line is not PORT(8c123456): eight lower-case digits")
        rows += [(int(address, 16), path.name) for address in lines]
    for address, name in rows:
        if address in seen:
            raise ValueError(f"{address:08x} is in {seen[address]} and in {name}")
        if not game.code[0] <= address < game.code[1] and address not in known:
            raise ValueError(f"{address:08x} in {name} is outside the game's code" + (f" and not in {game.library}" if known else ""))
        seen[address] = name
    return sorted(rows)


def claimed(game):
    """{address: table} for every address that a table of someone else already replaces, and for good (Game.behind)"""
    found = {}
    for name in game.replaced:
        with game.path(name).open(encoding="utf-8") as f:
            for row in csv.DictReader(line for line in f if not line.startswith("#")):
                found[int(row["address"], 16)] = name
    for address in game.behind:
        if address not in found:
            raise ValueError(f"{address:08x} is to be behind a native replacement, and there is none")
        del found[address]
    return found


def table_text(game):
    others, out = claimed(game), io.StringIO()
    out.write("address,function\n")
    for address, name in ported(game):
        if address in others:
            raise ValueError(f"{address:08x} in {name} is already replaced by {others[address]}")
        if address not in game.behind:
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
    """what there is and what is done: {name: (routines, bytes)}, the tables that replace the native ones, and {file: (routines, bytes)}"""
    known, files = routines(game), {}
    ours = [(address, name) for address, name in ported(game) if game.code[0] <= address < game.code[1]]
    for address, name in ours:
        if address not in known:
            raise ValueError(f"{address:08x} in {name} is not in {game.routines}")
        n, size = files.get(name, (0, 0))
        files[name] = n + 1, size + known[address][0]
    needed = {a for a, (_, reached, _) in known.items() if reached}
    done, others = {a for a, _ in ours}, claimed(game)

    def sizes(addresses):
        return len(addresses), sum(known[a][0] for a in addresses)

    native = needed & others.keys() - done
    return {"needed": sizes(needed), "done": sizes(needed & done), "native": sizes(native), "tables": sorted({others[a] for a in native}),
            "idle": sizes(known.keys() - needed), "idle_done": sizes(done - needed)}, files


def map_text(game, program, flow, names):
    out = io.StringIO()
    out.write(NOTE.format(game.script) + "address,size,reached,name\n")
    for routine in program.own:
        reached = "yes" if routine in flow.reached and routine not in game.not_reached else "no"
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
    counts, files = coverage(game)
    (needed, needed_bytes), (done, done_bytes), (native, native_bytes) = (counts[k] for k in ("needed", "done", "native"))
    print(f"In C:         {done:5} of {needed} routines, {done_bytes:7,} of {needed_bytes:,} bytes ({done_bytes / needed_bytes:.2%})")
    if native:
        print(f"Native code:  {native:5} more, {native_bytes:,} bytes: replaced by {', '.join(counts['tables'])}")
    others = library(game)
    if others:
        print(f"Libraries:    {len(others.keys() & {a for a, _ in ported(game)}):5} of the {len(others)} routines that the game calls")
    print(f"Never used:   {counts['idle'][0]:5} others, {counts['idle'][1]:,} bytes: nothing in the program leads to them. "
          f"{counts['idle_done'][0]} of those are in C as well.")
    for name, (n, size) in sorted(files.items()):
        print(f"  {game.port}/{name:<16} {n:4} routines {size:7,} bytes")
    return 0
