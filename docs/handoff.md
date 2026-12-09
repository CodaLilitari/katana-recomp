# Handoff, December 2026

For Coda, from Red. Read [AGENTS.md](../AGENTS.md) first; its rules apply. The design is in [architecture.md](architecture.md).

## Why this repository exists

Andrei started [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp) on 9 December 2026 to port Star Wars: Demolition's Dreamcast version to PC. He wants a real port, not "a glorified emulation". The two public Dreamcast recompilers, bwalsh321/dc-recomp and sp00nznet/dcrecomp, are GPL-2.0, and both keep a model of the Dreamcast's graphics and sound chips under the recompiled code. So we agreed on a different design, recorded in architecture.md: recompile the game's own code and replace the SDK libraries natively. Most Katana games share those libraries, so the generic part lives here and each game gets its own repository on top. Same licence arrangement as OpenOutwars: Apache-2.0 plus the AI Attribution Addendum.

## Where things stand

Phase 0 of the [roadmap](roadmap.md) is done and phase 1 mostly; the recompiler's emitter and the runtime are not written yet.

- `tools/chd.py`, `tools/gdrom.py` and `tests/test_chd_unit.py` came over from demolition-dc-recomp (its commit `4e499bd`). The CHD reader decodes the hunk map, `cdlz` and `cdzl`, restores the sync pattern and P/Q parity that chdman strips, and checks hunks against their CRC16; a sample of 17 data hunks from Demolition's disc verified. FLAC audio hunks are not decoded.
- `tools/dcdisc.py` is the command line: `identify` (with `--known` for a game repo's hash list), `ls`, `extract`, `hashes`.
- `recomp/sh4/isa.py`: a table-driven decoder for the whole SH-4 instruction set (209 patterns, checked for overlaps by a test), with FPU instructions rendered per `FPSCR.PR`/`SZ` mode.
- `recomp/sh4/analysis.py` and `tools/sh4scan.py`: function discovery. Pointer and gap candidates are tentative and get rolled back if they collide with known code or data, which keeps false entries from corrupting real functions. On Demolition: 4,403 functions, one undecodable address reached.
- `tools/hwscan.py` (with `recomp/dc/memmap.py`) and `tools/strxref.py`: hardware access by function, and strings with their references. The address classifier is strict on purpose; see its docstring for the false positives it avoids (masks, negative floats in P3, division constants).
- What they found in Demolition is in [its code-layout notes](https://github.com/CodaLilitari/demolition-dc-recomp/blob/main/docs/code-layout.md): the game code is GCC-built and fenced between library blocks, and it drives the tile accelerator through the store queues itself.

## Open threads, roughly in order

1. **The recompiler's C emitter:** one C function per discovered function, a context struct, delay slots, the `T` flag, FPU modes tracked per function, a dispatch table for indirect jumps. Generated code goes to `generated/`, never into git.
2. **Runtime core** to run that output headless: memory with the fast RAM path, the store queues (QACR, `pref`), BIOS calls in C.
3. **Tile-accelerator translator** (Demolition's game code needs it; see the roadmap's phase 5).
4. **Library signatures** (format, matcher), then the library replacements in the order Demolition needs them to boot.
5. **Better register tracking** in discovery: moves and stack slots, to resolve more of the indirect calls (600 unresolved in Demolition's game code).

## Gotchas

- **CHD frames are not LBAs.** In a GD-ROM CHD each track's `FRAMES` count includes its `PAD` frames, so LBAs run on from track to track, while inside the CHD every track is also rounded up to a multiple of 4 frames. `gdrom.py` keeps both.
- **Files live in every data track.** ISO 9660 records hold absolute LBAs; Demolition's boot file sits in its last track.
- **Counting `rts` (`0x000B`) says little about code,** because it is also the 16-bit number 11. `sts.l pr,@-r15` (`0x4F22`) is a better marker.

## Housekeeping

- **Credits** live in `NOTICE`; the addendum makes every derivative keep the AI credits.
- **Open question for Andrei:** which name goes on `NOTICE`'s copyright line (it follows OpenOutwars for now).

Red
