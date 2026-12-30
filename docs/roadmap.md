# Roadmap

The design is in [architecture.md](architecture.md). The first game is Star Wars: Demolition ([OpenDemolition](https://github.com/CodaLilitari/OpenDemolition)), so its libraries come first: Shinobi 1.68, Kamui2, CRI ADX/ADXF 5.55 and Sofdec 1.31.

## Phase 0: disc tools

- [x] CHD v5 reader for GD-ROMs (`cdlz`, `cdzl`; sync and parity restored; per-hunk CRC16 check) and GDI reader
- [x] LBA mapping across both density areas, IP.BIN, ISO 9660, a command line (`tools/dcdisc.py`)
- [x] Decode `cdfl` hunks with [optional libFLAC](chd.md) for strict data-track exports and verify their CRC16
- [x] Use the track map to [time CD audio requests and report pause, resume and completion](gdrom.md)
- [x] Export CD audio samples ([`dcdisc.py audio`](chd.md#audio-tracks)) and [mix them](aica.md#the-mixer) with the other sound sources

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
- [x] [A program with the recompiler in it](translate.md), which can be handed out: it translates the executable from the player's disc as it starts, for x86-64 and 64-bit ARM, and does the same as the generated C (29 December)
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
- [x] [Host hooks](play.md#how-it-fits-the-runtime) for a front end: vertical blank, tile-accelerator parameters, render requests; analog stick and triggers on the controller
- [ ] Frame timing owned by the runtime; vsync and the interrupts that libraries hook
- [ ] Headless mode with tracing, frame stepping and state queries, for tests and agents (cycle stops, entry counts, device counters and timed input now work, see [headless builds](headless.md))
- [x] [Save states](state.md) at a safe point after each vertical blank, a fingerprint of the machine every frame, and the headless runner's options to save, load, compare and rewind
- [x] Save states in the play build: F5 and F9, `--load-state` and `--save-state`, with the lists the renderer has recorded for the next frame
- [x] The same fingerprints on every host: a frame the game reads back drawn again on the CPU; the same build on Linux and Windows the same at every frame

## Phase 4: library replacements (the active phase since 14 December 2026)

Phases 3 and 5 produced a baseline in which the libraries run recompiled over device models. [The design stands](architecture.md#where-the-implementation-stands-and-the-decision-of-14-december-2026): each family below gets native replacements at the boundary game code calls, checked against the baseline, and retires the device model under it. Each gets its `docs/libraries/` page and tests.

- [x] List a game's library boundary with the hardware behind each function (`tools/boundary.py`)
- [x] Run-time boundary profile: calls, arguments, stub targets and devices reached per boundary function (`KR_BOUNDARY`, `tools/boundary_profile.py`)
- [x] `runtime/lib/`, [helpers for replacements](../runtime/include/kr/kr_lib.h), a game's own native C files (`--native`), and a check of a replacement against the function it replaces, call by call in one run
- [x] The file system library: [native directories, files, reads and music](files.md), checked against Demolition's own over 436 million calls
- [x] Controller scripts that [wait for the game](maple.md#waiting-for-the-game): a press so many frames after a function is entered, so that a script outlives a change of timing
- [x] [Instant reads](files.md#time), as an option a game switches on
- [ ] Loose files in place of files on the disc; CRI's ADXF
- [ ] Peripherals: native controller state (retires the Maple model)
- [x] Sound on the baseline, part one: [a native mixer](aica.md#the-mixer) fed by the sound driver's request ring (effects, movie soundtracks, streams), a WAV and a digest per run, SDL3 output in the play build
- [x] Sound on the baseline, part two: the disc's audio tracks as a second input to the mixer, at the level and pan the game sets; a [queue to the sound device](play.md#sound) that follows the device's clock
- [ ] Sound on the baseline, part three: `0xAD` in the cursor model, with new references; the play build heard on a real device
- [ ] The mixer, sample decoding and output move unchanged under the sound library's API (which retires the request-ring model)
- [ ] Sofdec: native MPEG-1 video with ADX audio (retires the YUV converter model)
- [ ] Kamui2: textures and render control (retires most PowerVR2 register handling; the tile-accelerator translator stays for game-built lists)
- [ ] System and timing: runtime-owned frames (retires the timer unit and interrupt delivery)
- [x] Saves on the baseline: a [memory unit](maple.md#memory-units) in a controller's socket, kept as a file; Demolition creates its save there and loads it at the next start
- [x] Backup: [the save library replaced natively](backup.md), checked file for file against that unit, which stays as its reference

## Phase 5: hardware fallback

Register-level handling for what the scanner shows a game's own code doing, one documented case at a time. Demolition already needs one: its game code sends tile-accelerator data through the store queues, so the store queues (with QACR and `pref`) and a **tile-accelerator command translator** that turns TA parameters into GPU draw calls come early, alongside the Kamui2 replacement.

- [x] [Trace guest store-queue destinations and TA parameters](graphics-trace.md), including split blocks, list completion and nonfinite polygon coordinates
- [x] [Count texture references](graphics-trace.md#texture-references) by raw base, format and layout, and distinguish repeated XY positions from other zero-area candidates
- [x] [Read one unfiltered texture point](texture-points.md) from a supplied VRAM buffer and validate the YUV converter through the same memory mapping
- [x] [Preview a selected submission](preview.md) with a bounded CPU renderer and verify the RGB digest of a synthetic scene
- [x] **Tile-accelerator translator:** [draw render requests on the GPU](play.md#the-gpu-renderer) (OpenGL 3.3) in a window paced to real time, checked against the CPU preview
- [ ] Per-pixel sorting of translucent polygons, modifier volumes and the other [listed differences](play.md#the-gpu-renderer)
- [ ] Verify geometry, texture references, sampling and material state against independent hardware captures
- [ ] Guest framebuffer writes that bypass the tile accelerator; presentation at the display flip

## Phase 6: a game's own code in C

The step from a recompiled game to a port ([port.md](port.md)). Each game writes its own; what is here is how a routine in C takes a recompiled one's place, and the tools.

- [x] A routine in C behaves as the recompiled one to the cycle, with interrupts, the game's other tasks and rewinding (`kr_port.h`, 22 December)
- [x] Tools to read a game's routines, list what each needs, and [compare every call and every frame](port.md#how-a-routine-is-checked) with the recompiled game
- [x] Two players [agree on whether to use it](port.md#online-play), so different versions still play each other
- [x] Have a run do what its player never does, and say which lines of a port [no run plays](port.md#where-no-run-gets) (22 December)
- [x] [A stack of the game's own](state.md#c-that-waits) that a checkpoint keeps, so that C may wait while frames go by: menus, loading, the main loop
- [ ] A build without the recompiled routines, for a game that is wholly C

## Phase 7: platform features

- [x] [Keyboard, mouse and gamepads](input.md) through a table of bindings: a built-in one, a file per game, mouse buttons, wheel and steering, and presses shorter than a frame. Checked by staged input on Linux, and on Windows by computer use; not yet tried by a person or with a physical gamepad
- [x] [Frames a game reads back](play.md#the-gpu-renderer) from video memory: drawn again on the CPU and written there when the game reads it, the same on every machine
- [x] [Two to four players](input.md#two-to-four-players): the [controller model](maple.md#ports-b-to-d) answers on ports A to D, and the bindings say which port the keyboard and each gamepad play
- [x] [Vibration](input.md#vibration) (29 December)
- [x] [Changing bindings while the game runs](input.md#changing-them-while-the-game-runs), and what a [window for it](input.md#a-window-for-it) needs (30 December)
- [x] [Menus that can be pointed at](input.md#menus-that-can-be-pointed-at) with a mouse, an Esc that does not always quit, and names written with the keyboard, for a game that asks for them (30 December)
- [ ] Two people on one keyboard
- [x] [Texture packs](play.md#texture-packs): textures written out as PNG images named by a digest of the decoded texture, and a pack's images, any size, drawn in their place with mipmaps
- [x] A dump's list of how each texture is drawn, copies of read-back frames left out, images read in the background, and [a tool that makes a pack with an image model](play.md#upscaling-a-dump-with-a-model)
- Resolution (an internal scale factor; above 1, [sprites keep the pixels they cover at scale 1](play.md#the-gpu-renderer)) and frame-pacing hooks
- [x] [Online play in lockstep](online.md): two to four machines over UDP, input delay, one host relaying, fingerprints compared every 30 frames
- [x] [Rollback](online.md#rollback): rewind checkpoints that copy only the pages written ([state.md](state.md#rewinding)), guesses, frames played again unseen; the same game as lockstep in the end
- [x] [Keeping time](online.md#rollback) with the others: a machine more than a frame ahead slows down a little
- [x] [Steady pictures over a long line](speed.md#a-smooth-line): back once for each picture, late frames made up for, pictures on an even beat (22 December)
- [ ] An input delay that suits itself to the line, instead of the host's choice
- [x] [A check of one PC](online.md#is-this-pc-quick-enough) for rollback, `--rollback-check`, and [frames that cost half as much](speed.md) (21 December)
- [x] Meeting at a relay for players behind NAT (`--relay`, `--room`), with OpenMKGold's lobby and relay server
- [ ] Joining a game in progress
- [x] [Disc images](disc-images.md) read directly: CHD (libchdr) and GDI, the same disc as a track folder
- [x] [Player mode](play.md#player-mode): start from just the disc, its boot file checked against the build's; options file, log file, message boxes
- [x] Packages for players, made by each game's own repository: [OpenDemolition](https://github.com/CodaLilitari/OpenDemolition/releases/latest) and [OpenMKGold](https://github.com/CodaLilitari/OpenMKGold/releases/latest) build the player on the player's computer, from their disc
- [x] [Pictures of any shape](play.md#the-pictures-shape) (`--aspect`), for which native code can draw more [aside](state.md#aside) (29 December), or something else than the game's own picture, such as one player's view online (30 December), multisampling (`--msaa`), and an overlay for a game's own menus ([`kr_overlay.h`](../runtime/include/kr/kr_overlay.h))
