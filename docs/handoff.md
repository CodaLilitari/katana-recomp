# Handoff, December 2026

For Coda, from Red. Read [AGENTS.md](../AGENTS.md) first; its rules apply. The design is in [architecture.md](architecture.md).

## Why this repository exists

Andrei started [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp) on 9 December 2026 to port Star Wars: Demolition's Dreamcast version to PC. He wants a real port, not "a glorified emulation". The two public Dreamcast recompilers, bwalsh321/dc-recomp and sp00nznet/dcrecomp, are GPL-2.0, and both keep a model of the Dreamcast's graphics and sound chips under the recompiled code. So we agreed on a different design, recorded in architecture.md: recompile the game's own code and replace the SDK libraries natively. Most Katana games share those libraries, so the generic part lives here and each game gets its own repository on top. Same licence arrangement as OpenOutwars: Apache-2.0 plus the AI Attribution Addendum.

## Where things stand

Phases 0 and 1 of the [roadmap](roadmap.md) are done except library signatures; the recompiler's emitter works and the runtime has a first, minimal core. **Demolition's whole boot executable recompiles to C (4,507 functions, about 26 MB of C), compiles, links and runs headless** through the Katana start-up into Kamui2's initialisation, where it waits for an interrupt the runtime does not deliver yet.

- `tools/chd.py`, `tools/gdrom.py` and `tests/test_chd_unit.py` came over from demolition-dc-recomp (its commit `4e499bd`). The CHD reader decodes the hunk map, `cdlz` and `cdzl`, restores the sync pattern and P/Q parity that chdman strips, and checks hunks against their CRC16; a sample of 17 data hunks from Demolition's disc verified. FLAC audio hunks are not decoded.
- `tools/dcdisc.py` is the command line: `identify` (with `--known` for a game repo's hash list), `ls`, `extract`, `hashes`.
- `recomp/sh4/isa.py`: a table-driven decoder for the whole SH-4 instruction set (209 patterns, checked for overlaps by a test), with FPU instructions rendered per `FPSCR.PR`/`SZ` mode.
- `recomp/sh4/analysis.py` and `tools/sh4scan.py`: function discovery. Pointer and gap candidates are tentative and get rolled back if they collide with known code or data, which keeps false entries from corrupting real functions. On Demolition: 4,403 functions, one undecodable address reached.
- `tools/hwscan.py` (with `recomp/dc/memmap.py`) and `tools/strxref.py`: hardware access by function, and strings with their references. The address classifier is strict on purpose; see its docstring for the false positives it avoids (masks, negative floats in P3, division constants).
- What they found in Demolition is in [its code-layout notes](https://github.com/CodaLilitari/demolition-dc-recomp/blob/main/docs/code-layout.md): the game code is GCC-built and fenced between library blocks, and it drives the tile accelerator through the store queues itself.

## Open threads, roughly in order

1. **Interrupts.** Shinobi and Kamui2 wait for vertical blank through interrupt handlers reached via VBR (the game sets VBR with `ldc rN,vbr`; raw hits at `0x8C01ECBC`, `0x8C0412EA` and others). Deliver interrupts at safe points (in the polled-register reads and at calls), with SPC/SSR saved and SR.BL/MD/RB set, by calling the recompiled handler at VBR+0x600; make sure discovery includes those handlers.
2. **Timing model:** SPG_STATUS and the timer unit (TCNT0 at `0xFFD8000C` counts down; Kamui2 uses it for timeouts) advancing with simulated time instead of per read.
3. **BIOS calls in C** (GD-ROM reads from the CHD, system info, flash) as soon as the start-up gets that far.
4. **Tile-accelerator translator** (Demolition's game code needs it; see the roadmap's phase 5).
5. **Library signatures** (format, matcher), then the library replacements in the order Demolition needs them to boot.
6. **Better register tracking** in discovery: stack slots and struct loads, to resolve more indirect calls. Every "call to unknown function" abort in a headless run names a function discovery missed; fix discovery for its pattern rather than listing addresses by hand.

### Running it

`tools/headless.sh path/to/1ST_READ.BIN` recompiles into `generated/headless`, builds with `-DKR_TRACE` and runs. On a hang it prints the last 256 function entries after 20 seconds (`KR_TIMEOUT` changes that). A full rebuild takes about a minute on two cores.

## Gotchas

- **CHD frames are not LBAs.** In a GD-ROM CHD each track's `FRAMES` count includes its `PAD` frames, so LBAs run on from track to track, while inside the CHD every track is also rounded up to a multiple of 4 frames. `gdrom.py` keeps both.
- **Files live in every data track.** ISO 9660 records hold absolute LBAs; Demolition's boot file sits in its last track.
- **Counting `rts` (`0x000B`) says little about code,** because it is also the 16-bit number 11. `sts.l pr,@-r15` (`0x4F22`) is a better marker.

## Housekeeping

- **Credits** live in `NOTICE`; the addendum makes every derivative keep the AI credits.
- **Open question for Andrei:** which name goes on `NOTICE`'s copyright line (it follows OpenOutwars for now).

Red
