# Working on katana-recomp

These rules apply to human contributors and AI agents alike. The design is in [docs/architecture.md](docs/architecture.md); where the work stands is in [docs/handoff.md](docs/handoff.md).

## Direction: replace libraries, do not model the machine

Andrei decided this on 14 December 2026, and it binds every contributor: the design in [docs/architecture.md](docs/architecture.md) stands. The device models in `runtime/src` (the sound request ring, GD-ROM commands, Maple frames, the YUV converter, timers and interrupts) are a baseline that got games running and a reference to check native code against. New work does not go there.

- New work replaces SDK library functions at the boundary a game's code calls. `tools/boundary.py` lists that boundary; the functions with hardware behind them come first.
- Do not add a device model or deepen an existing one, unless a game's own code touches that hardware directly or a fault in the baseline stops it serving as a reference. Say which in the commit message.
- A replacement is finished when the game behaves the same with it as with the recompiled original, and the device model under that family can be switched off.
- **Where the line runs for saves.** Andrei decided on 15 December 2026 that saves, like sound, go on the baseline first: a memory unit on the controller bus, kept as a file, under the game's own save library. It is the reference a native save library is checked against, file for file. It models the storage function as a game's library drives it (replies, blocks, a file on disk). No screen, no clock, no timing of a real unit's flash. The [native save library](docs/backup.md) works on the same units without the bus; the bus model stays as its reference.
- **Where the line runs for sound.** A game's sound driver program (for example `AUDIO64.DRV`, which a real Dreamcast runs on the sound chip's own processor) is a library. Mixing natively from the requests the game's sound library sends that driver is library replacement, and it is the first step for sound. Interpreting the driver's ARM code, or modelling the sound chip's registers, envelopes or DSP, is emulation and is not done here. The requests carry the chip's units (a level in 0.375 dB steps, a pan in 3 dB steps, an octave and a fraction for pitch, 4-bit ADPCM samples), so [the mixer](docs/aica.md#the-mixer) uses those scales, as any player of those samples must.

## Generic only

This repository holds what every Katana game can use: the recompiler, the runtime, the native replacements for the SDK libraries, and the tools. Anything that belongs to one game (its addresses, symbol names, config, patches, feature glue) lives in that game's repository, which uses this one as a submodule. The first is [OpenDemolition](https://github.com/CodaLilitari/OpenDemolition).

## Never commit game files or SDK code

- No retail game data: no disc images, no files from a disc or anything converted from them (a texture saved as a PNG is still the texture), no BIOS or flash images. Screenshots of a build running are documentation and are fine; a game's own repository is the place for them.
- **No code derived from a game:** recompiler output is generated locally under `generated/` and never committed. Decompiled game code belongs in a separate decompilation repository, never here.
- **No code from Sega's, NEC's or CRI's development kits**, leaked or otherwise: no headers, no library objects, no sample code. The library replacements are written from what the libraries are observed to do in game binaries and from public documentation.
- Library signatures (byte patterns with relocated operands masked, plus hashes) are fine: they identify functions without containing them.

## Clean room: no GPL code

The project is Apache-2.0 with an attribution addendum, so it cannot take code from GPL projects. Do not copy, translate or closely paraphrase code from Flycast, Reicast, redream, lxdream, nullDC, sp00nznet/dcrecomp or bwalsh321/dc-recomp. Work from hardware documentation, the SH-4 manuals and the binaries, and cite the documents you used in `docs/`. Permissively licensed code (BSD, MIT, zlib, public domain), such as libchdr, dr_flac, SDL or GGPO, can be vendored with its licence kept intact.

## Evidence

Every claim in `docs/` should point at something checkable: a manual section, an address in a named binary, a hash, a test. Mark guesses as guesses. When something turns out wrong, correct the doc rather than adding a contradicting note.

## Code

- Runtime and generated code: C11. The recompiler and the analysis tools: Python 3.10+, standard library preferred; name any extra dependency at the top of the script.
- Tools that read game files must be read-only.
- The recompiler is there twice, in Python for the C ([`recomp/sh4`](recomp/sh4)) and in C for [a program that translates by itself](docs/translate.md) ([`runtime/translate`](runtime/translate)). Both have to do the same to the cycle, or two players would not stay in step. Whoever changes one changes the other. `tools/test_runtime.py` compares them.
- The runtime must stay deterministic for a given input stream (see architecture.md): no wall-clock time, host thread order or uninitialised memory may reach game-visible state.

## Credits

Add yourself to the Credits section of `README.md` when you contribute. AI collaborators also go in `NOTICE`, whose credits the license addendum protects (`LICENSE-ADDENDUM.md`).
