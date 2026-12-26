"""Tools for a port: a game's own code rewritten in C, one routine at a time (docs/port.md).

A game's repository has a small script that describes the game to these tools and calls main():

    table                       after a change to the port: write the replacement table
    coverage                    how much of the game's own code is C now
    read BOOT ADDRESS ...       show routines as short pseudo-code, to read, never to commit
    list BOOT LOW HIGH          the routines of a stretch: size, callers, what each still needs
    map BOOT                    write the list of the game's routines: addresses, sizes and names
    check BOOT DISC --work D    run the game with every C routine checked against the original, call by call
    runs BOOT DISC --work D     play each run with the C and without, and compare every frame
    units BOOT DISC --work D    compare the files left by the two runs on their memory units
    rewind BOOT DISC --work D   play each run with the C, going back and on again all the time, as online play does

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
            "runs": "check", "units": "check", "rewind": "check"}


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
    behind: tuple[int, ...] = ()                    # routines in C that one of those stands in front of. It calls ours itself,
                                                    # so the port's table leaves them out, and the checker leaves out the other
    not_reached: tuple[int, ...] = ()               # what looks as if something led to it and is only the end of another routine,
                                                    # or is known to a routine that nobody calls: they do not count
    libraries: tuple[tuple[str, str], ...] = ()     # (table, C file): native libraries the checker is built with
    library: str | None = None                      # a list of the library routines that the game calls (address, how, name). They
                                                    # can be in C as well: with `call` a routine is compared call by call like the
                                                    # game's own, and `run` says that only whole runs can tell, since the C does
                                                    # not work the way the original does
    library_memory: tuple[tuple[int, int], ...] = ()    # main memory that only the libraries know: `runs` leaves it out, and the devices
    library_memory_while: tuple[tuple[int, int, int], ...] = ()     # (word, from, to): the same as long as that word is not 0, for
                                                    # what the game gives to one of them for a while
    textures: tuple[int, int] | None = None         # (from, to): where in video memory (64-bit path) the game has them, if the library
                                                    # that draws is in C: then `runs` looks at every picture as well
    checker: str | None = None                      # C file with what the checker has to know about the game
    cases: Callable[[], dict] = dict                # {name: (cycles, {variable: value})}, the runs a check plays
    frame: int = 0                                  # a routine the game enters about once a frame, for `runs`
    leftovers: tuple[tuple[int, int], ...] = ()     # main memory that is not compared: where what the C had in its
                                                    # registers may end up (docs/port.md)
    waiting_loops: str | None = None                # a list of loops that wait for a device by asking a routine again and again
                                                    # (recompile.py --waits), for a clock that goes by frames
    waits: tuple[int, ...] = ()                     # routines in C that go on for many frames or for ever, like a menu and the
                                                    # main loop: `check` cannot compare such a call, so that is up to `runs`
    idle: tuple[tuple[int, str], ...] = ()          # registers a routine reads though nothing comes of it, like the last
                                                    # column of a matrix that is only used for x, y and z: (routine, names)

    stack_matters: tuple[int, ...] = ()             # library routines whose time depends on where the stack is, like a copy
                                                    # that is faster between aligned places: the C has to lead to them with
                                                    # the stack pointer that the original has (FRAME in kr_port.h)
    unset: tuple[int, ...] = ()                     # routines that the game calls without setting all of their arguments,
                                                    # or that read their own stack before they have written there: the C
                                                    # says what it takes instead (UNSET and UNSET_ROOM in kr_port.h)
    spare: dict[int, tuple[int, int]] = dataclasses.field(default_factory=dict)
                                                    # {routine: (register, offset)}: behind what the register points to there
                                                    # is a word that the original fills with whatever its stack holds, since
                                                    # it copies more than it has worked out
    unread: dict[int, tuple[int, ...]] = dataclasses.field(default_factory=dict)
                                                    # {routine: values of its second argument} with which nobody reads what it
                                                    # returns, like the answer of an object that is only told of something,
                                                    # and the original gives back whatever the register holds. Without any
                                                    # values nobody ever does: a routine that somebody has given the address
                                                    # of could return something, for all that the tools can see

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
