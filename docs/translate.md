# A program with the recompiler in it

[`tools/recompile.py`](../tools/recompile.py) makes C from a game's executable, and a compiler makes a program from that. Both the C and the program are made from the game, so they cannot be handed out. Whoever wants to play has to build the program himself, with Python and a compiler.

A program built with `--translate` can be handed out. It has the runtime and the recompiler, and nothing of the game. When it starts it reads the executable from the player's own disc, translates all of it for the processor that it runs on, and plays. For Star Wars: Demolition, 4,480 functions with 206,000 instructions, that takes 0.2 seconds on a slow server. It needs no compiler and keeps no files.

It is the same recompiler at another time. Everything is translated once, before the game begins, and no instruction is looked at again after that. What comes out does the same as the program that a compiler makes from the C, down to the cycle.

## Build it

The [play program](play.md) and the [headless runner](headless.md) take the option in place of the game's executable:

```sh
python -B tools/play.py --translate --boot-sha256 DIGEST --boot-bytes N --scratch ../work/builds
python -B tools/headless.py ../work/1ST_READ.BIN --translate --scratch ../work/tests --build-only
```

`DIGEST` and `N` say which executable the program is made for: the SHA-256 of the disc's boot file and its size. The player checks that before it translates anything. No disc is needed for the build. The headless runner translates whatever it is given.

`--overrides` and `--native` work [as in other builds](headless.md#build-and-run-options): routines that are in C take the place of the game's own. `kr_translated(c, address)` in [`kr_translate.h`](../runtime/translate/kr_translate.h) does what the game's own routine does, also one that has been replaced. `--waits` and `KR_FRAME_CLOCK` are for comparing a [port](port.md), and this does not know them.

## How it works

Everything is in [`runtime/translate`](../runtime/translate):

| File | |
| --- | --- |
| [`kr_sh4.c`](../runtime/translate/kr_sh4.c) | What an instruction is, and which functions an executable has. The same as [`isa.py`](../recomp/sh4/isa.py) and [`analysis.py`](../recomp/sh4/analysis.py) |
| [`kr_translate.c`](../runtime/translate/kr_translate.c) | A function, instruction by instruction, with the shape that [`emit.py`](../recomp/sh4/emit.py) gives the C |
| [`kr_step.c`](../runtime/translate/kr_step.c) | Rare instructions, done by a call |
| [`kr_code_memory.c`](../runtime/translate/kr_code_memory.c) | Memory that can be run, on Windows, Linux and macOS |
| [`kr_machine.h`](../runtime/translate/kr_machine.h) | What it needs from a processor, some sixty small pieces |
| [`kr_machine_x64.c`](../runtime/translate/kr_machine_x64.c), [`kr_machine_a64.c`](../runtime/translate/kr_machine_a64.c) | These for x86-64 and for 64-bit ARM |

The guest's registers stay in memory, in the `kr_ctx`, whenever an instruction has ended. That is what the C does as well, and it keeps everything else simple: whatever is called finds the registers there, and [a function can go on in the middle](architecture.md) after an interrupt or a rewind. A load or store of main memory is made in place, and everything else that an address can mean goes through the runtime's functions. What hardly ever happens stands behind each function: an interrupt that is due, an address outside main memory, doubles.

Calls between translated functions go straight from one to the other. C calls them through `kr_fn_table` as always, by a short piece of code that sets a few registers.

**Another processor** needs one more file like the two that are there. Nothing outside it changes.

**Whoever changes one half changes the other.** `recomp/sh4` and `runtime/translate` have to find the same functions and do the same with them, or two players online would not stay in step. The test below compares them.

## What may be different

Two numbers that are not numbers (NaN) can be added in either order, and what comes out keeps something of the first one. Compilers choose the order they like. Demolition does not depend on that, and [fingerprints](state.md#fingerprints) take the most common case for the same.

## How it was checked

**With made-up functions.** [`check_translator`](../tools/test_runtime.py) in `tools/test_runtime.py` [makes up an executable](../tests/made_up.py) of random functions, with 206 of the 209 instructions (not `rte`, `sleep` and `trapa`), and with branches, loops, calls and tables as compilers write them. [One program](../tests/translate_run.c) calls each of them with random registers and memory, and again from every place where a function can go on in the middle. It is built with the C and with the translator, and registers, memory, time and marked pages have to be the same. The two halves also have to find the same functions, in 2,309 executables: this one, the programs in the tests of `recomp/sh4`, some with functions that nothing calls, and damaged ones. This needs no game, and GitHub runs it on Linux, Windows and both kinds of Macs.

To see whether this test would notice a mistake, about 490 small faults were put into the C, one at a time. It noticed all 71 in `kr_step.c` and all 168 in the code for x86. Of the others it let 60 pass. Most of those change nothing or only the speed, and about a dozen are in rules for finding functions that hardly ever matter.

**With a real game**, Star Wars: Demolition, on 29 and 30 December 2026:

- [OpenDemolition's scripted runs](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/port.md) in a runner made from the C and in one that translates: the same [fingerprint](state.md#fingerprints) at every safe point and the same sound in all 88, together 686,632 frames. They are matches for one to four players, menus, options, films and saves.
- A whole match of 9,800 frames and a walk through the menus of 5,600, as a Windows program (under Wine) and as ARM code (under QEMU): the same fingerprints and sound as on Linux with an x86 processor.
- In the window with every frame played again three times (`--rollback-check 3`), and two players online over a bad line, with 7,000 fingerprints the same.

**How fast.** Playing one frame of a match again takes 1.46 ms, and 1.36 ms with the C, compiled with GCC 13 at `-O2` (a server with two cores, no other work). Translating takes 0.2 to 0.3 seconds and makes 9.6 MB of code.

**Not tried yet:** a whole game on a real ARM processor. The made-up functions ran on one, an Apple chip at GitHub.
