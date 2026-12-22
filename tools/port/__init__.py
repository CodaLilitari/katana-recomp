"""Tools for a port: a game's own code rewritten in C, one routine at a time (docs/port.md).

A game's repository has a small script that describes the game to these tools and calls main():

    table                       after a change to the port: write the replacement table
    coverage                    how much of the game's own code is C now
    read BOOT ADDRESS ...       show routines as short pseudo-code, to read, never to commit
    list BOOT LOW HIGH          the routines of a stretch: size, callers, what each still needs
    map BOOT                    write the list of the game's routines: addresses, sizes and names
    check BOOT DISC --work D    run the game with every C routine checked against the original, call by call
    runs BOOT DISC --work D     play each run with the C and without, and compare every frame

BOOT is the game's boot executable and DISC its disc. The tools only read them. What they make from the game's code goes
to a work folder outside the checkout.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""

from collections.abc import Callable
import dataclasses
import importlib
import os
from pathlib import Path
import sys

KATANA = Path(__file__).resolve().parents[2]
COMMANDS = {"table": "table", "coverage": "table", "map": "table", "read": "read", "list": "read", "check": "check",
            "runs": "check"}


@dataclasses.dataclass(frozen=True)
class Game:
    """What the tools need to know about a game. Paths are relative to its repository."""
    name: str
    root: Path
    script: str                                     # the game's own script that calls main()
    boot_sha256: str                                # of the boot executable the port is for
    code: tuple[int, int]                           # where the game's own code begins and ends, without the libraries
    table: str                                      # the replacement table that `table` writes
    revision: tuple[str, str]                       # the header it writes, and the macro with the port's revision
    routines: str                                   # the list that `map` writes: address, size, name
    base: int = 0x8C010000                          # where the boot executable is loaded
    port: str = "port"                              # the folder with the port's C
    names: tuple[str, ...] = ()                     # tables with the columns address and name
    replaced: tuple[str, ...] = ()                  # replacement tables that are not the port's
    libraries: tuple[tuple[str, str], ...] = ()     # (table, C file): native libraries the checker is built with
    checker: str | None = None                      # C file with what the checker has to know about the game
    cases: Callable[[], dict] = dict                # {name: (cycles, {variable: value})}, the runs a check plays
    frame: int = 0                                  # a routine the game enters about once a frame, for `runs`
    stack: int = 0x8D000000                         # where the stack begins that the game runs on, for `runs` too
    leftovers: tuple[tuple[int, int], ...] = ()     # main memory that `runs` leaves out: where what the C had in its
                                                    # registers may end up (docs/port.md)
    idle: tuple[tuple[int, str], ...] = ()          # registers a routine reads though nothing comes of it, like the last
                                                    # column of a matrix that is only used for x, y and z: (routine, names)

    def path(self, name):
        return self.root / name


def main(game, argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if not argv or argv[0] not in COMMANDS:
        print(f"usage: python3 -B {game.script} COMMAND ...\n\n{__doc__.strip()}")
        return 0 if argv and argv[0] in ("-h", "--help") else 2
    try:
        return importlib.import_module(f".{COMMANDS[argv[0]]}", __package__).main(game, argv[0], argv[1:])
    except BrokenPipeError:                         # "... | head" has seen enough
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        return 0
