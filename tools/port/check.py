"""Compare the port with the recompiled game.

check   runs the game and compares every routine that is in C with the recompiled one, call by call (check.c).
runs    plays each run twice, once recompiled and once with the C in its place, and compares all that the game can read
        at every frame, and what was drawn.
units   compares just what the two leave on their memory units. By default plays all runs with units.
rewind  plays each run with the C, and once more going back eight frames at every ninth and on again, as online play does:
        also into the middle of C that waits.

All need Linux and a C compiler. The first build takes several minutes; after that only what changed is compiled. The
work folder must be outside the checkout: it holds code made from the game.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

import argparse
import collections
from concurrent.futures import ThreadPoolExecutor
import functools
import gzip
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

import state_diff
from . import table
from .flow import MATRIX, PRODUCT, Flow
from .program import FP, KATANA, MACH, MACL, Program

HERE = Path(__file__).resolve().parent
CHD = KATANA / "third_party/libchdr"
WRAPPED = ("_Exit", "kr_read8_slow", "kr_read16_slow", "kr_read32_slow", "kr_write8_slow", "kr_write16_slow",
           "kr_write32_slow", "kr_ta_write", "kr_event_at", "kr_event", "kr_hle_call", "kr_trace_hit")
READS = {0: 1, 1: 2, FP: 4, FP + 1: 8, **{q: 16 for q in MATRIX}, MACL: 32, MACH: 64}       # as check.h has them
DEAD_STACK = 0x8000                                                     # as kr_state.h has it: below the stack pointer


def write_if_changed(path, text):
    if not path.is_file() or path.read_text(encoding="utf-8") != text:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")


def only_watched(game):
    """the library routines that are to find the stack where the original has it (Game.stack_matters), as long as they are not in C"""
    ours = {a for a, _ in table.ported(game)}
    return [a for a in game.stack_matters if a not in ours]


def wrapped(game, program):
    """every routine that is or could be in C: the game's own, and those of the libraries that it calls"""
    return sorted({*program.own, *table.library(game)} - {*only_watched(game)})


def generate(game, program, boot, work):
    """the recompiled game with every routine of its own going through check_enter"""
    tables = work / "every-routine.csv"
    taken = set(table.claimed(game))
    write_if_changed(tables, "address,function\n" +
                     "".join(f"{a:08x},check_{a:08x}\n" for a in (*wrapped(game, program), *only_watched(game)) if a not in taken))
    libraries = [game.path(name) for name, _ in game.libraries]
    out, done = work / "generated", work / "generated.key"
    waits = [game.path(game.waiting_loops)] if game.waiting_loops else []
    parts = [tables, *libraries, *waits, *sorted((KATANA / "recomp").rglob("*.py"))]
    key = hashlib.sha256(b"".join(p.read_bytes() for p in parts)).hexdigest()
    if out.is_dir() and done.is_file() and done.read_text() == key:
        return out
    command = [sys.executable, "-B", KATANA / "tools/recompile.py", boot, "--out", out, "--base", hex(game.base)]
    for path in (tables, *libraries):
        command += ["--overrides", path]
    for path in waits:
        command += ["--waits", path]
    subprocess.run(command, check=True)
    done.write_text(key)
    return out


def unread(game, address):
    """Game.unread as check.h has it: a bit for each second argument, or all of them"""
    if address not in game.unread:
        return 0
    return sum(1 << n for n in game.unread[address]) or 0xFFFFFFFF


def wrappers(game, program, flow, work):
    """the C file with one wrapper and one line of the table for each routine"""
    ported, others = dict(table.ported(game)), table.library(game)
    lines, rows = ['#include "check.h"'], []
    for i, a in enumerate(wrapped(game, program)):
        lines.append(f"void f_{a:08x}(kr_ctx *c); void check_{a:08x}(kr_ctx *c); "
                     f"void check_{a:08x}(kr_ctx *c) {{ check_enter(c, &check_table[{i}]); }}")
        ours, reads = "0", 0
        if a in ported:
            lines.append(f"void port_{a:08x}(kr_ctx *c);")
            ours = f"port_{a:08x}"
            reads = sum({READS[q] for q in flow.results(a)})
        rows.append(f'    {{0x{a:08x}u, "{ported.get(a, "")}", f_{a:08x}, {ours}, {reads}, {int(a in game.unset)}, {int(a in game.waits or others.get(a, ("",))[0] == "run")}, '
                    f"{unread(game, a):#x}, {', '.join(map(str, game.spare.get(a, (0, 0))))}, 0, 0, 0, 0, 0, 0, 0, 0}},")
    lines += [f"void f_{a:08x}(kr_ctx *c); void check_{a:08x}(kr_ctx *c); void check_{a:08x}(kr_ctx *c) {{ check_stack(c, 0x{a:08x}u, f_{a:08x}); }}"
              for a in only_watched(game)]
    path = work / "wrappers.c"
    write_if_changed(path, "\n".join(lines) + "\ncheck_routine check_table[] = {\n" + "\n".join(rows) +
                     f"\n}};\nconst uint32_t check_count = {len(rows)};\nconst uint32_t check_frame = 0x{game.frame:08x}u;\n"
                     "const uint32_t check_leftovers[][2] = {" +
                     "".join(f"{{0x{low:08x}u, 0x{high:08x}u}}, " for low, high in game.leftovers) + "{0, 0}};\n")
    return path


def compile_all(game, cc, generated, wrapper, work, counted=None, defines=()):
    """the runner, compiling only what changed since last time. With a folder for `counted`, how often each line of the
    port is played is written there when a run ends (played, below)."""
    objects = work / "objects"
    objects.mkdir(exist_ok=True)
    common = ["-std=c11", "-O1", "-DKR_TRACE", "-DKR_WITH_CHD", "-D_DEFAULT_SOURCE", "-ffp-contract=off",
              "-fno-strict-aliasing", f"-I{KATANA}/runtime/include", f"-I{generated}", f"-I{CHD}/include", f"-I{HERE}",
              f"-I{game.path(game.port)}", *(f"-D{define}" for define in defines)]
    quiet = ["-w", f"-I{CHD}/deps/lzma-26.02/include", f"-I{CHD}/deps/miniz-3.1.2", f"-I{CHD}/deps/zstd-1.6.0"]
    strict = ["-Wall", "-Wextra", "-Werror"]

    def headers(*folders):
        return b"".join(h.read_bytes() for folder in folders for h in sorted(folder.glob("*.h")))

    runtime = headers(KATANA / "runtime/include/kr", KATANA / "runtime/src", generated)
    ours = runtime + headers(game.path(game.port), HERE)
    jobs = [(p, quiet, runtime) for p in [*sorted(generated.glob("*.c")), CHD / "unity.c"]]
    jobs += [(p, strict, runtime) for folder in ("src", "lib") for p in sorted((KATANA / "runtime" / folder).glob("*.c"))]
    natives = [game.path(name) for _, name in game.libraries]
    jobs += [(p, strict, runtime + headers(*{n.parent for n in natives})) for p in natives]
    own = [*table.sources(game), HERE / "check.c", *([game.path(game.checker)] if game.checker else [])]
    jobs += [(p, strict, ours) for p in own] + [(wrapper, quiet, ours)]

    if counted:
        counted.mkdir(exist_ok=True)
        jobs = [(p, [*flags, "-O0", "--coverage"] if p in table.sources(game) else flags, needs) for p, flags, needs in jobs]
        jobs = [(p, [*flags, "-DCHECK_COUNTS_LINES"] if p == HERE / "check.c" else flags, needs) for p, flags, needs in jobs]

    def one(job):
        source, flags, needs = job
        key = hashlib.sha256(source.read_bytes() + needs + " ".join([cc, *common, *flags]).encode())
        made = objects / f"{source.stem}-{key.hexdigest()[:20]}.o"
        if "--coverage" in flags:                                   # The object knows its own name: no other for a while.
            made, finished = counted / f"{source.stem}.o", counted / f"{source.stem}.key"
            if not finished.is_file() or finished.read_text() != key.hexdigest():
                finished.unlink(missing_ok=True)
                if subprocess.run([cc, *common, *flags, "-c", source, "-o", made]).returncode:
                    raise SystemExit(f"{cc} could not compile {source}")
                finished.write_text(key.hexdigest())
            made.with_suffix(".gcda").unlink(missing_ok=True)
        elif not made.is_file():
            if subprocess.run([cc, *common, *flags, "-c", source, "-o", f"{made}.part"]).returncode:
                raise SystemExit(f"{cc} could not compile {source}")
            os.replace(f"{made}.part", made)
        return made

    with ThreadPoolExecutor(os.cpu_count() or 1) as pool:
        made = list(pool.map(one, jobs))
    runner = work / ("port_check_lines" if counted else "port_check")
    subprocess.run([cc, *(["--coverage"] if counted else []), "-o", runner, *made, *(f"-Wl,--wrap={name}" for name in WRAPPED), "-lm", "-lpthread", "-ldl"],
                   check=True)
    return runner


Total = collections.namedtuple("Total", "name calls compared interrupted wrong other_time other_stack left longest")
NOTHING = (0,) * 8


MEMORY = "KR_MAPLE_MEMORY"
left_on_units, one_at_a_time = {}, threading.RLock()


def units_left_by(game, runner, args, case):
    """{file: bytes}: the memory units as a run leaves them, for another that goes on with them"""
    with one_at_a_time:
        key = str(runner), case
        if key not in left_on_units:
            left_on_units[key] = play(game, runner, args, case, {"PORT_CHECK": "original"}, units=True)
        return left_on_units[key]


@functools.lru_cache
def digest_of(file, _changed):
    return hashlib.sha256(Path(file).read_bytes()).hexdigest()


def kept_in(args, runner):
    """where `check` keeps what each run came to with this program. If it is stopped, it goes on from there the next time."""
    return args.work / "compared" / digest_of(runner, runner.stat().st_mtime_ns)[:16]


def name_of(env, files, of_case=()):
    """a run by all that it is played with"""
    all_of_it = hashlib.sha256()
    for name, value in sorted(env.items()):
        if (name.startswith(("KR_", "PORT_CHECK")) or name in of_case) and name != MEMORY:
            all_of_it.update(f"{name}={Path(value[1:]).read_text() if value.startswith('@') else value}\0".encode())
    for name, content in sorted(files.items()):
        all_of_it.update(f"{name} {hashlib.sha256(content).hexdigest()}\0".encode())
    return all_of_it.hexdigest() + ".gz"


def play(game, runner, args, case, settings, may_fail=False, units=False, keep=False):
    """play one run: (what the runner exited with, its log), or with `units` what is on its memory units afterwards. With `keep` only if
    that has not been done before."""
    cycles, variables = game.cases()[case]
    before = variables.get(MEMORY)                                  # None: it has none; "": new ones; or the run that left them,
    before, change = before if isinstance(before, tuple) else (before, None)            # and what to do with them first
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("KR_", "PORT_CHECK"))}
    env.update(KR_CYCLES=str(cycles), KR_TIMEOUT="3600", KR_DISC=str(args.disc), **settings)
    env.update((k, v) for k, v in variables.items() if k != MEMORY)
    if "KR_LIBFLAC" in os.environ:
        env["KR_LIBFLAC"] = os.environ["KR_LIBFLAC"]
    with tempfile.TemporaryDirectory(prefix="kr-units-") as folder:
        files = {}
        if before is not None:
            env[MEMORY] = folder
            files = dict(units_left_by(game, runner, args, before)) if before else {}
            files = change(files) if change else files
            for name, content in files.items():
                (Path(folder) / name).write_bytes(content)
        kept = kept_in(args, runner) / name_of(env, files, variables) if keep else None
        if kept and kept.is_file():
            return 0, gzip.decompress(kept.read_bytes()).decode("utf-8", "replace")
        result = subprocess.run([str(runner), str(args.boot), hex(game.base)], capture_output=True, env=env)
        after = {file.name: file.read_bytes() for file in sorted(Path(folder).iterdir())}
    log = result.stderr.decode("utf-8", "replace")
    log += "".join(f"\nport check: unit {name} {hashlib.sha256(content).hexdigest()}" for name, content in after.items())
    if result.returncode and not may_fail:
        said = "\n".join(line for line in log.splitlines() if not re.match("port check (total|entered)", line))
        raise RuntimeError(f"{case}: the runner exited {result.returncode}\n{said[-2000:]}")
    if units:
        return after
    if kept and not result.returncode:
        kept.parent.mkdir(parents=True, exist_ok=True)
        new = kept.with_suffix(".new")
        new.write_bytes(gzip.compress(log.encode(), 6))
        new.replace(kept)
    return result.returncode, log


def side_by_side(one, cases):
    """one(case) of each, as many at once as there are processors, in order"""
    with ThreadPoolExecutor(os.cpu_count() or 1) as pool:
        yield from zip(cases, pool.map(one, cases))


def add_up(logs):
    """({address: Total}, what the checker said, how many words were written without marking their page, the routines
    the game entered, {address: {run: calls}})"""
    totals, notes, unmarked, entered, where = {}, [], 0, set(), collections.defaultdict(dict)
    for case, log in logs.items():
        for line in log.splitlines():
            m = re.match(r"port check total: (\w{8}) (\S+)" + r" (\d+)" * len(NOTHING) + "$", line)
            if m:
                address, now = int(m.group(1), 16), Total(m.group(2), *map(int, m.groups()[2:]))
                old = totals.get(address, Total(now.name, *NOTHING))
                totals[address] = Total(now.name, *(x + y for x, y in zip(old[1:-1], now[1:-1])), max(old.longest, now.longest))
                if now.calls:
                    where[address][case] = now.calls
            elif line.startswith("port check unmarked:"):
                unmarked += int(line.split()[-1])
            elif line.startswith("port check entered:"):
                entered.update(int(a, 16) for a in line.split()[3:])
            elif line.startswith("port check:") and not re.match("port check: (frame|unit) ", line):     # what a call came to
                notes.append(line)
    return totals, notes, unmarked, entered, where


def played(game, counted):
    """how many lines of the port's files were played since the runner was built, out of how many, and which were not"""
    all_lines, all_played, missing = 0, 0, []
    for source in table.sources(game):
        said = subprocess.run(["gcov", "-t", "-o", counted / f"{source.stem}.o", source], cwd=counted, check=True,
                              capture_output=True).stdout.decode("utf-8", "replace")
        counts = {}
        inside = False
        for line in said.splitlines():
            count, _, rest = line.partition(":")
            number, _, code = rest.partition(":")
            if number.strip() == "0":
                inside = Path(code[7:]) == source if code.startswith("Source:") else inside
            elif inside and re.fullmatch(r" *(\d+\*?|#+|=+)", count) and not table.LINE.match(code):
                counts[int(number)] = count.strip()[0].isdigit() + counts.get(int(number), 0)
        never = [number for number, times in sorted(counts.items()) if not times]
        all_lines += len(counts)
        all_played += len(counts) - len(never)
        parts, known = [], sorted(counts)
        for number in never:                                        # one after the other, but for lines without code
            if parts and known.index(number) == known.index(parts[-1][1]) + 1:
                parts[-1][1] = number
            else:
                parts.append([number, number])
        if parts:
            missing.append(f"  {source.name}: " + ", ".join(f"{a}-{b}" if a != b else f"{a}" for a, b in parts))
    return all_played, all_lines, missing


def faults(total):
    text = f"{total.wrong} differences, {total.other_time} took other cycles"
    return text + (f", {total.other_stack} with another stack pointer where it matters" if total.other_stack else "")


def check_calls(game, runner, args, cases):
    totals, notes, unmarked, entered, chosen, started = {}, [], 0, set(), args.only, time.time()
    told = set()
    for old in (args.work / "compared").glob("*"):          # by another program, before something was changed
        if old != kept_in(args, runner):
            shutil.rmtree(old)
    for turn in range(8):
        settings = {"PORT_CHECK": "check", "PORT_CHECK_ONLY": chosen, "PORT_CHECK_EVERY": str(args.every)}
        found, more, lost, seen, where = add_up(dict(side_by_side(
            lambda case: play(game, runner, args, case, settings, keep=not args.lines)[1], cases)))
        notes += more
        unmarked += lost
        entered |= seen
        for address, now in found.items():
            old = totals.get(address, Total(now.name, *NOTHING))
            totals[address] = Total(now.name, max(old.calls, now.calls), *(x + y for x, y in zip(old[2:-1], now[2:-1])),
                                    max(old.longest, now.longest))
        # A routine that is only called from inside others was hardly compared by itself: do those alone, in the runs that
        # call them most.
        few = [a for a, t in sorted(totals.items())
               if t.compared + t.left < min(t.calls, 100) and (not args.only or f"{a:08x}" in args.only)]
        inside = ",".join(f"{a:08x}" for a in few)
        print(f"Pass {turn + 1}: {sum(t.compared for t in found.values()):,} calls compared, "
              f"{sum(t.wrong for t in found.values())} differences", flush=True)
        for address, t in sorted(found.items()):
            if (t.wrong or t.other_time or t.other_stack) and address not in told:
                told.add(address)
                print(f"  {address:08x} {t.name}: {faults(t)}", flush=True)
                print("".join(f"    {note}\n" for note in more if f" {address:08x} " in note[:22])[:1200], end="", flush=True)
        if not inside or inside == chosen:
            break
        chosen = inside
        cases = sorted({case for a in few for case in sorted(where[a], key=where[a].get)[-4:]}, key=cases.index)

    for line in notes[:40]:
        print(line)
    for address, t in sorted(totals.items()):
        if t.wrong or t.other_time or t.other_stack:
            print(f"{address:08x} {t.name}: {t.compared} calls compared, {faults(t)}")
    unseen = [f"{a:08x}" for a, t in sorted(totals.items())
              if not t.compared and not t.left and (not args.only or f"{a:08x}" in args.only)]
    left = [f"{a:08x}" for a, t in sorted(totals.items()) if t.left and not t.compared]
    wrong, other, stack = (sum(getattr(t, what) for t in totals.values()) for what in ("wrong", "other_time", "other_stack"))
    print(f"{len(totals)} routines in C: {sum(1 for t in totals.values() if t.compared)} compared in "
          f"{sum(t.compared for t in totals.values()):,} calls, {sum(t.interrupted for t in totals.values()):,} of them with an "
          f"interrupt or timer event in between. Differences: {wrong}. Other cycles: {other}. Another stack pointer: {stack}. "
          f"Unmarked writes: {unmarked}. "
          f"Never compared: {' '.join(unseen) or 'none'}. " +
          (f"For runs alone, since other tasks run meanwhile: {' '.join(left)}. " if left else "") +
          f"({time.time() - started:.0f} s)")
    known = table.routines(game)
    needed = {a for a, (_, reached, _) in known.items() if reached}
    size = sum(known[a][0] for a in needed & entered) / max(1, sum(known[a][0] for a in needed))
    print(f"These runs enter {len(needed & entered)} of the {len(needed)} routines the game can reach, {size:.0%} of their bytes.")
    if entered - needed:
        print(f"Entered, though {game.routines} says nothing leads there: " + " ".join(f"{a:08x}" for a in sorted(entered - needed)))
    if args.lines:
        number, lines, missing = played(game, args.work / "lines")
        print(f"Lines of the port that were played: {number:,} of {lines:,}" + ("" if number == lines else ". Not these:"))
        print("\n".join(missing), end="\n" if missing else "")
    return not (wrong or unmarked or other or stack)


def drawn(log):
    """what a run's summary says of what was sent to the tile accelerator, and when the run ended, but not in what; and
    what is on its memory units"""
    return [re.sub(r", pr \w+ sr \w+$", "", line) for line in log.splitlines()
            if re.match(r"katana-recomp: (ta |yuv_textures=|cycle target)|port check: unit ", line)]


def different(files, without, stack=0):
    """what of that which the game can still read differs in two save states, in a few words. While C waits that is no
    register to speak of, and nothing below the stack pointer that it was entered with."""
    a, b = (state_diff.read(file) for file in files)
    word_at = lambda address: struct.unpack_from("<I", a["ram"][1], int(address, 16) & 0xFFFFFF)[0]
    without = [w.split("?")[-1] for w in without if "?" not in w or word_at(w.split("?")[0])]
    found = []
    for name, (_, x) in a.items():
        y = b[name][1]
        if x == y or ("devices" in without and name not in ("cpu", "ram", "operand-cache")):
            continue
        if name == "cpu":
            words = zip(state_diff.CONTEXT, struct.iter_unpack("<I", x), struct.iter_unpack("<I", y))
            keeps = [f"r{i}" for i in range(8, 16)] + [f"fr{i}" for i in range(12, 16)] + ["pr", "gbr", "fpscr"]
            keeps = keeps[-2:] if stack else keeps
            keeps += [] if "matrix" in without else [f"xf{i}" for i in range(16)]
            found += [register for register, before, after in words if before != after and register in keeps]
        elif name == "ram":
            top = ((stack or struct.unpack_from("<I", a["cpu"][1], 60)[0]) & 0xFFFFFF) or 1 << 24
            ends = [w.split("-") for w in without if "-" in w]
            hidden = [(top - DEAD_STACK, top)] + [(int(low, 16) & 0xFFFFFF, (int(high, 16) - 1 & 0xFFFFFF) + 1) for low, high in ends]
            for low, high in hidden:
                x = x[:low] + y[low:high] + x[high:]
            found += [f"{0x8C000000 + low:08x}-{0x8C000000 + high:08x}" for low, high, _ in state_diff.runs(x, y)]
        else:
            found.append(name)
    return found


def pictures(prints, case):
    """what there is to say of the pictures of two runs, and whether they are the same (KR_PICTURES): what was sent for each, all that
    holds for it, its palettes, and now and then all textures"""
    ours, theirs = ([line.split() for line in (prints / f"{case}-{how}-pictures.txt").read_text().splitlines()]
                    for how in ("play", "original"))
    text, fine = f"; {len(ours):,} pictures", len(ours) == len(theirs)
    if not fine:
        text += f" and not {len(theirs):,}"
    for column, what in ((2, "what was sent"), (3, "how it looks"), (4, "its palettes"), (5, "the textures"), (6, "why it cannot be drawn")):
        differ = [x[0] for x, y in zip(ours, theirs) if x[column:column + 1] != y[column:column + 1]]
        if differ:
            text += f", {len(differ):,} of them different in {what}, from number {int(differ[0]):,} on"
            fine = False
    return text + ", all the same" * fine, fine


def check_runs(game, runner, args, cases, flow):
    prints = args.work / "fingerprints"
    prints.mkdir(exist_ok=True)
    without = [f"{low:08x}-{high:08x}" for low, high in game.leftovers + game.library_memory]
    without += [f"{word:08x}?{low:08x}-{high:08x}" for word, low, high in game.library_memory_while]
    without += ["devices"] * bool(game.library_memory)              # What stands for a library may not need them.
    still_read = flow.wanted(game.frame, flow.results(game.frame))[0][game.frame]
    without += [name for name, registers in (("matrix", MATRIX), ("mac", PRODUCT)) if not still_read & registers]

    def both(case, stop=None):
        """play a run with the C and as it was: ([the lines of fingerprints], [the log]) of each, and at a frame where it has
        to stop the two save states. As it was, it leaves out the same where C waited."""
        lines, logs, states = [], [], []
        for how in ("play", "original"):                    # as check.c calls them
            file, state = (prints / f"{case}-{how}.{kind}" for kind in ("txt", "state"))
            settings = {"PORT_CHECK": how, "PORT_CHECK_ONLY": args.only}
            settings.update(KR_WATCH=f"{game.frame:08x}", KR_WATCH_HASH=f"{game.frame:08x}:{file}")
            settings["KR_WATCH_HASH_WITHOUT"] = ",".join(without)
            if how == "original":
                settings["KR_WATCH_HASH_LIKE"] = str(prints / f"{case}-play.txt")
            if stop:
                settings["KR_WATCH_HASH_SAVE"] = f"{stop}:{state}"
            elif game.textures:
                settings.update(KR_PICTURES=str(prints / f"{case}-{how}-pictures.txt"),
                                KR_PICTURES_TEXTURES="{:x}-{:x}".format(*game.textures))
            logs.append(play(game, runner, args, case, settings)[1])
            lines.append([line.split() for line in file.read_text().splitlines()])
            states.append(state)
        return lines[::-1], logs[::-1], states[::-1]

    def one(case):
        """(whether they are the same, what there is to say)"""
        lines, logs, _ = both(case)
        columns = slice(0, 3, 2) if "devices" in without else slice(0, 3)       # without the clock, or with it
        first = next((i for i, (x, y) in enumerate(zip(*lines)) if x[columns] != y[columns]), None)
        late = sum(x[1] != y[1] for x, y in zip(*lines))
        if first is None and len(lines[0]) != len(lines[1]):
            first = min(map(len, lines))
        if game.library_memory:                                     # C has other ways to a texture than the chip's converter.
            logs = [re.sub(r" yuv_textures=\d+", "", log) for log in logs]
        same_picture = drawn(logs[0]) == drawn(logs[1])
        waits = collections.Counter(line[3] for line in lines[1] if int(line[3], 16))
        text = f"{len(lines[0]):,} frames, all the same"
        if first is not None:
            text = f"{len(lines[0]):,} frames, different from frame {first + 1}"
            if first < min(map(len, lines)):
                _, _, states = both(case, first + 1)
                found = different(states, without, int(lines[1][first][4], 16))
                text += f", in {', '.join(found[:8])}{' and more' * (len(found) > 8)}" if found else ", in time only"
                for state in states:
                    state.unlink()
        if late and first is None:
            text += f", {late:,} of them at another moment"
        if waits:
            text += f"; C waits at {sum(waits.values()):,} of them ({', '.join(routine for routine, _ in waits.most_common(4))})"
        said, same_pictures = pictures(prints, case) if game.textures else ("", True)
        return (first is None and same_picture and same_pictures,
                text + ("" if same_picture else "; something else was drawn or saved") + said)

    fine = True
    for case, (same, text) in side_by_side(one, cases):
        fine = fine and same
        print(f"{case}: {text}", flush=True)
    return fine


def check_units(game, runner, args, cases):
    """Compare final files even when a replacement completes a save in a different number of frames.
    Both runs start with the same units from the original, in separate temporary folders (play)."""
    def one(case):
        original, ours = (play(game, runner, args, case, {"PORT_CHECK": how, "PORT_CHECK_ONLY": args.only}, units=True)
                          for how in ("original", "play"))
        if not original and not ours:
            return True, "neither left a file"
        differences = []
        for name in sorted(original.keys() | ours.keys()):
            if name not in ours:
                differences.append(f"{name} missing in C")
            elif name not in original:
                differences.append(f"{name} only in C")
            elif original[name] != ours[name]:
                a, b = original[name], ours[name]
                at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                differences.append(f"{name} differs at offset {at:#x} ({len(a):,} and {len(b):,} bytes)")
        if differences:
            return False, "; ".join(differences)
        count = len(ours)
        size = sum(map(len, ours.values()))
        return True, (f"{count} file{'s' if count != 1 else ''}, {size:,} byte{'s' if size != 1 else ''}, "
                      "all the same")

    fine = True
    for case, (same, text) in side_by_side(one, cases):
        fine = fine and same
        print(f"{case}: {text}", flush=True)
    return fine


def check_rewinds(game, runner, args, cases):
    saves = [case for case in cases if MEMORY in game.cases()[case][1]]
    if saves:                                                       # What is on a unit stays there when a run goes back.
        print(f"Left out, as they have memory units: {', '.join(saves)}", flush=True)
        cases = [case for case in cases if case not in saves]
    prints = args.work / "fingerprints"
    prints.mkdir(exist_ok=True)

    def one(case):
        """(whether it is the same run, what there is to say)"""
        lines = []
        for name, more in (("plain", {}), ("back", {"KR_STATE_REWIND": "9:8", "KR_STATE_VERIFY_PAGES": "1"})):
            file = prints / f"{case}-{name}.txt"
            status, log = play(game, runner, args, case, {"PORT_CHECK": "play", "PORT_CHECK_ONLY": args.only,
                                                          "KR_STATE_HASHES": str(file), **more}, may_fail=bool(more))
            lines.append(file.read_text().splitlines())
        said = re.findall(r"katana-recomp: state: (.*)", log)
        first = next((i + 1 for i, (x, y) in enumerate(zip(*lines)) if x != y), None)
        text = f"{len(lines[0]):,} safe points" + (f", different from the {first}th" if first else "") + "".join(
            f"; {line}" for line in said[-4:])
        return not status and first is None and len(lines[0]) == len(lines[1]), text

    fine = True
    for case, (same, text) in side_by_side(one, cases):
        fine = fine and same
        print(f"{case}: {'the same, ' if same else 'NOT THE SAME, '}{text}", flush=True)
    return fine


def main(game, command, argv):
    parser = argparse.ArgumentParser(prog=f"{game.script} {command}", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("boot", type=Path, help="the game's boot executable")
    parser.add_argument("disc", type=Path, help="its disc: a .gdi, a .chd or a folder of tracks")
    parser.add_argument("--work", type=Path, required=True, help="folder outside the checkout for the build")
    parser.add_argument("--cases", default="", help="which runs to play, with commas (default: all)")
    parser.add_argument("--only", default="", help="addresses with commas: just these routines")
    if command == "check":
        parser.add_argument("--every", type=int, default=16, help="after a routine's first 1,000 calls in a run (for each "
                            "small second argument), compare one in so many (default: 16; 1 for all)")
        parser.add_argument("--lines", action="store_true", help="also say which lines of the port none of the runs plays "
                            "(needs gcc and gcov)")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--define", action="append", default=[], metavar="NAME[=VALUE]", help="for the compiler (repeatable)")
    args = parser.parse_args(argv)
    args.work = args.work.resolve()
    for checkout in (game.root.resolve(), KATANA):
        if args.work == checkout or checkout in args.work.parents:
            parser.error("choose --work outside the checkout")
    known = game.cases()
    cases = [c for c in args.cases.split(",") if c] or list(known)
    if set(cases) - set(known):
        parser.error(f"no such run: {', '.join(sorted(set(cases) - set(known)))}")
    if command == "units":
        with_units = [case for case in cases if MEMORY in known[case][1]]
        if args.cases and cases != with_units:
            parser.error(f"no memory units in: {', '.join(case for case in cases if case not in with_units)}")
        if not with_units:
            parser.error("no runs with memory units")
        cases = with_units
    args.work.mkdir(parents=True, exist_ok=True)
    started = time.time()
    program = Program(game, args.boot, args.work)
    flow = Flow(program, args.work)
    generated = generate(game, program, args.boot, args.work)
    wrapper = wrappers(game, program, flow, args.work)
    counted = args.work / "lines" if command == "check" and args.lines else None
    runner = compile_all(game, args.cc, generated, wrapper, args.work, counted, args.define)
    print(f"Built {runner} in {time.time() - started:.0f} s", flush=True)
    if command == "runs":
        fine = check_runs(game, runner, args, cases, flow)
    else:
        fine = {"check": check_calls, "rewind": check_rewinds, "units": check_units}[command](game, runner, args, cases)
    return 0 if fine else 1
