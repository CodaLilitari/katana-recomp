# Architecture

A completed port can [build the C program directly](standalone.md). It shares host services, timing and data access with the earlier development path below. Only the mixed and reference builds translate instructions.

katana-recomp makes native PC programs of Dreamcast games built on Sega's Katana SDK. The aim is a port, not an emulator: the game's own code runs as native code, and **the Dreamcast stops at the SDK's library boundary** wherever it can. Three layers do that.

```
  game code (SH-4)            ──recompiled ahead of time──▶  C, compiled natively
  SDK libraries the game      ──identified, not recompiled──▶ native replacements
   calls (Shinobi, Kamui2,                                     (renderer, input, files,
   CRI ADX / Sofdec, …)                                         saves, audio, movies)
  direct hardware access      ──only where game code does it──▶ register-level fallback
   by game code
```

## 1. Game code, recompiled

- The game's SH-4 machine code is translated ahead of time into C, one C function per game function, and compiled with the runtime. Nothing decodes SH-4 instructions while the game runs: there is no interpreter, and nothing is compiled along the way. The C is made from the game, so it cannot be handed out. A program that is to be handed out can have the recompiler in it instead, which then translates the executable on the player's own disc, [all of it once, before the game starts](translate.md).
- Registers live in a context structure: `R0`–`R15` and the banked `R0`–`R7`, `SR` (with `T`, `S`, `M`, `Q`), `GBR`, `VBR`, `MACH`/`MACL`, `PR`, `FPSCR`, `FPUL`, and both floating-point banks.
- Memory accesses to main RAM (16 MB, physical area 3 and its mirrors) take a fast path straight into a host array. Other addresses go through the runtime, which is where library-owned buffers and the hardware fallback are handled. In [operand cache RAM mode](graphics-trace.md), the virtual address selects one of two 4 KiB banks before the ordinary physical-address mask applies.
- The FPU's meaning depends on `FPSCR.PR`, `SZ` and `FR`: the same opcode is a single- or double-precision operation, or a 32- or 64-bit move. The recompiler tracks the mode through each function and emits the right operation; where it cannot prove the mode, it emits a checked version and logs it.
- Indirect jumps and calls (`jsr @Rn`, `jmp @Rn`, `braf`, `bsrf`, computed tables) go through a dispatch table of known function entries. An unknown target is a hard error with the address logged, never a silent fallback.
- Code a game loads at run time (overlays, modules) is recompiled ahead of time too, from a per-game list of where each module is loaded. There is no interpreter to fall back on, by design.

## 2. SDK libraries, replaced

Katana games reach almost all of the hardware through Sega's Shinobi library, NEC's Kamui2 (or Sega's Ninja) for graphics, and CRI's middleware for streamed audio and movies. katana-recomp finds those functions in the game binary and does **not** recompile them: calls to them land in native implementations instead.

| Library family | Native replacement | Feature hooks it enables |
| --- | --- | --- |
| Kamui2 / Ninja graphics | renderer on a modern GPU API | resolution, widescreen, texture dump and HD texture replacement ([texture packs](play.md#texture-packs) are in, at the tile-accelerator translator) |
| Shinobi peripherals (controllers, VMU screens) | host input through SDL | keyboard and mouse, rebinding, input for netcode |
| Shinobi GD-ROM file system | reads from the user's CHD or GDI | load times, CD audio tracks |
| Shinobi backup (VMU saves) | save files on disk | |
| Shinobi sound / AICA driver interface | native mixer | |
| CRI ADX, ADXF | native ADX decoding into the mixer | |
| CRI Sofdec | native MPEG-1 video with ADX audio | |
| Shinobi system (vsync, timers, interrupts the game hooks) | host frame timing | fixed-step frames for determinism and netcode |

How it works:

- **Identification.** Each library version gets a signature set: byte patterns of its functions with relocated operands masked out, plus hashes. A matcher names the functions in a game binary; CRI's error strings, which name their own functions, and the call graph fill gaps. Signatures identify code without containing it.
- **The boundary is the library's public API**, the functions game code calls. Library internals that only other library functions call become dead code and are not recompiled.
- **Semantics come from evidence.** No SDK headers or documentation from Sega's kits are used. Each replaced function gets a short page in `docs/libraries/` describing what it does and how that was established: calls observed in game binaries, the data it reads and writes, tests.
- **Game-specific needs stay in the game repo.** For example, mouse aiming for a particular vehicle is a game feature built on the generic input layer.

## 3. Hardware, only as a fallback

Some game code skips the libraries: writing tile-accelerator lists through the store queues, poking PowerVR or AICA registers, reading the controller port directly. Those accesses are handled at register level, but only for what a game actually does:

- A scanner lists every direct hardware access by function and separates library code from game code, so each game knows its fallback surface before work starts.
- Each fallback is documented with the game code that needs it and kept as small as possible.

### Where the implementation stands, and the decision of 14 December 2026

As of December 2026 no library is replaced yet. Every function in the boot executable is recompiled, SDK libraries included, and the runtime answers at the next boundary down, where the libraries meet the machine:

| Library family | What the runtime answers today |
| --- | --- |
| Kamui2 graphics, and the game's own tile-accelerator output | The parameter stream, region array and texture memory at each render request, drawn on the GPU by the [play front end](play.md) or on the CPU by the preview |
| Shinobi sound | The sound driver's request ring and playback cursors ([aica.md](aica.md)). No ARM code runs. Nothing is mixed |
| Shinobi GD-ROM file system, CRI ADX and Sofdec streaming | The boot ROM's GD-ROM commands, from track files ([gdrom.md](gdrom.md)) |
| Shinobi peripherals | Maple frames for one controller ([maple.md](maple.md)) |
| Shinobi system and timing | Interrupts, the timer unit and vertical blank on a virtual clock |

That carried Demolition to its arenas in days, and it is a model of the machine under recompiled code: the thing this project set out not to be. **Andrei decided on 14 December 2026 that the design above stands.** What exists is the baseline and the reference, not the destination:

- **A boundary function is replaced when hardware stands behind it.** `tools/boundary.py` lists every library function a game's code calls and the hardware blocks reachable from each. Those with hardware behind them get native replacements, family by family, and each family that is finished retires the device model under it.
- **Pure library code can stay recompiled.** The C library, maths and libgcc helpers touch no hardware. Running them recompiled is the same as running the game's own code recompiled.
- **The tile-accelerator translator stays**, for the lists a game's own code sends through the store queues. That is the fallback of section 3, used for what it was meant for.
- **The baseline is how replacements are checked.** A native replacement must leave the game doing the same thing: the same files read, the same frames drawn, the same positions frame by frame. The headless cases and the frame comparisons exist for that. They compare behaviour; cycle counts will change and are not the measure. Since 14 December 2026 there is a sharper check for a library whose answers can be compared: run the game's own function and the replacement side by side on every call ([the file library's check](files.md#checking-it-against-the-games-library)). It was needed, because the time a library's own code takes turned out to be something a game can feel.
- **No new device modelling**, and no deepening of the models that exist, except where a game's own code touches the hardware or where a fault in the baseline blocks its use as a reference.

### Offline graphics diagnostics

The [one-request CPU preview](preview.md) runs on the trace thread and reads the same parameter boundaries as the device counters. It matches a retained submission against the active region array and samples texture memory at the render request. The resulting host buffer is private to the diagnostic. It never enters guest memory, controller timing or the emulated video interrupt path. Its CPU time still counts against the host timeout.

## Determinism, save states and online play

- The runtime controls time. Frames advance when the game waits for vertical blank (a library call), so a run is a pure function of the disc and the input stream: no wall-clock time, host thread order or uninitialised memory may reach game-visible state.
- Save states are taken at a [safe point](state.md) after each vertical blank, where nothing generated is on the host's stack: the context, the memories, and the state of every device model and replacement library, each registered by the module that owns it. Recompiled code runs on the host's stack, so a snapshot anywhere else is not possible; the safe point is the same unwinding the runtime already does after an interrupt, and making one does not change a run.
- Online play builds on both: [lockstep with input delay](online.md) first, which is in, then rollback using the save states, with fingerprints of the game exchanged so that machines going out of step are caught.

## What the runtime does without

- **No BIOS.** The BIOS calls games make (system information, GD-ROM, flash) are implemented in C.
- **No interpreter, no JIT,** as above.
- **Not in scope at first:** Windows CE titles, which use a different SDK, and Naomi arcade boards.

## Repositories

| Repository | Holds |
| --- | --- |
| katana-recomp (this one) | the recompiler, runtime, library replacements, signature sets and tools; nothing specific to one game |
| one repository per game, e.g. [OpenDemolition](https://github.com/CodaLilitari/OpenDemolition) | the game's config, symbol names, patches and feature glue, and its [port](port.md): the game's own routines written anew in C, from what they do; uses this repository as a submodule |
| a decompilation repository per game, if anyone wants one | matching C source of a game's own code, which gives the original bytes when it is compiled. That is game-derived and so never lives in the repositories above. |
