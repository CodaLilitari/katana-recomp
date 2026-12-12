# Roadmap

The design is in [architecture.md](architecture.md). The first game is Star Wars: Demolition ([OpenDemolition](https://github.com/CodaLilitari/OpenDemolition)), so its libraries come first: Shinobi 1.68, Kamui2, CRI ADX/ADXF 5.55 and Sofdec 1.31.

## Phase 0: disc tools

- [x] CHD v5 reader for GD-ROMs (`cdlz`, `cdzl`; sync and parity restored; per-hunk CRC16 check) and GDI reader
- [x] LBA mapping across both density areas, IP.BIN, ISO 9660, a command line (`tools/dcdisc.py`)
- [x] Decode `cdfl` hunks with [optional libFLAC](chd.md) for strict data-track exports and verify their CRC16
- [x] Use the track map to [time CD audio requests and report pause, resume and completion](gdrom.md)
- [ ] Export CD audio samples and mix them with the other sound sources

## Phase 1: analysis tools (mostly done)

- [x] SH-4 decoder and disassembler for the whole instruction set, FPU modes included, with tests from the SH-4 manual (`recomp/sh4/isa.py`)
- [x] Function discovery from the entry point: literal pools, jump tables, the call graph, code pointers, gaps (`recomp/sh4/analysis.py`, `tools/sh4scan.py`)
- [x] Hardware-access scanner, by function (`tools/hwscan.py`)
- [x] A namer that uses CRI's error strings (`tools/strxref.py`)
- [ ] Library signature format and matcher
- [x] Guard relative table discovery with comparison, control-flow and index checks, including selected stack reloads
- [ ] Register tracking through moves and stack slots, to resolve more indirect calls

## Phase 2: the recompiler

- [x] C emitter: delay slots, the `SR` flags, `MAC`, both FPU precisions and move sizes (checked at run time for now), store queues (`recomp/sh4/emit.py`, `tools/recompile.py`)
- [x] Dispatch table for indirect jumps; hard errors with addresses for unknown targets
- [ ] Static FPU mode tracking, to drop the run-time PR/SZ checks
- [ ] Ahead-of-time modules for code loaded at run time
- [x] Compare [17 integer instruction forms](integer-tests.md) against an independent calculation using synthetic inputs
- [ ] Extend the instruction reference model to additional integer operations, branches and floating-point modes

## Phase 3: runtime core

- [x] Map SH7750 operand cache RAM in both index modes and test the 4 KiB bank aliases
- [x] Context, memory map with the fast RAM path, store queues with QACR and `pref` (`runtime/`)
- [x] BIOS calls in C: system info, ROM font, GD-ROM from track files (flash contents and the GD-ROM streaming calls still to come)
- [x] Interrupt delivery at safe points (vertical blank through the game's VBR handlers), timer unit, virtual time
- [x] [Drive command ownership](gdrom.md) and [stream marker interrupts](aica.md) for the tested paths
- [ ] Frame timing owned by the runtime; vsync and the interrupts that libraries hook
- [ ] Headless mode with tracing, frame stepping and state queries, for tests and agents (cycle stops, entry counts, device counters and timed input now work, see [headless builds](headless.md))
- [ ] Save states at frame boundaries; determinism checks

## Phase 4: library replacements

In the order a game needs them to reach its menus, then gameplay: system and timing, GD-ROM file system, peripherals, Kamui2 graphics, sound and ADX, backup (VMU), Sofdec. Each gets its `docs/libraries/` page and tests.

## Phase 5: hardware fallback

Register-level handling for what the scanner shows a game's own code doing, one documented case at a time. Demolition already needs one: its game code sends tile-accelerator data through the store queues, so the store queues (with QACR and `pref`) and a **tile-accelerator command translator** that turns TA parameters into GPU draw calls come early, alongside the Kamui2 replacement.

- [x] [Trace guest store-queue destinations and TA parameters](graphics-trace.md), including split blocks, list completion and nonfinite polygon coordinates
- [x] [Count texture references](graphics-trace.md#texture-references) by raw base, format and layout, and distinguish repeated XY positions from other zero-area candidates
- [x] [Read one unfiltered texture point](texture-points.md) from a supplied VRAM buffer and validate the YUV converter through the same memory mapping
- [x] [Preview a selected submission](preview.md) with a bounded CPU renderer and verify the RGB digest of a synthetic scene
- [ ] Verify geometry, texture references, sampling and material state against independent hardware captures
- [ ] Implement and validate guest framebuffer writes and real-time presentation

## Phase 6: platform features

- Keyboard and mouse as first-class input, with rebinding
- Texture dump and replacement by hash (HD texture packs)
- Resolution, widescreen and frame-pacing hooks
- Netcode support: GGPO integration, state hashing, a relay for players behind NAT
