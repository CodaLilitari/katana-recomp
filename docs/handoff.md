# Handoff, December 2026

For Coda, from Red. Read [AGENTS.md](../AGENTS.md) first; its rules apply. The design is in [architecture.md](architecture.md).

## Why this repository exists

Andrei started [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp) on 9 December 2026 to port Star Wars: Demolition's Dreamcast version to PC. He wants a real port, not "a glorified emulation". The two public Dreamcast recompilers, bwalsh321/dc-recomp and sp00nznet/dcrecomp, are GPL-2.0, and both keep a model of the Dreamcast's graphics and sound chips under the recompiled code. So we agreed on a different design, recorded in architecture.md: recompile the game's own code and replace the SDK libraries natively. Most Katana games share those libraries, so the generic part lives here and each game gets its own repository on top. Same licence arrangement as OpenOutwars: Apache-2.0 plus the AI Attribution Addendum.

## Where things stand

Phase 0 of the [roadmap](roadmap.md) is done; nothing else is written yet.

- `tools/chd.py`, `tools/gdrom.py` and `tests/test_chd_unit.py` came over from demolition-dc-recomp (its commit `4e499bd`). The CHD reader decodes the hunk map, `cdlz` and `cdzl`, restores the sync pattern and P/Q parity that chdman strips, and checks hunks against their CRC16; a sample of 17 data hunks from Demolition's disc verified. FLAC audio hunks are not decoded.
- `tools/dcdisc.py` is the command line: `identify` (with `--known` for a game repo's hash list), `ls`, `extract`, `hashes`.

## Open threads, roughly in order

1. **SH-4 decoder and disassembler,** for the whole instruction set including the FPU's three mode bits, with tests written from the SH-4 manual. Everything else builds on it.
2. **Function discovery** from a game's entry point, then the **hardware-access scanner**, which decides how much register-level fallback a game needs. Run both on Demolition's `1ST_READ.BIN` first.
3. **Library signatures:** pick the format (masked byte patterns plus a hash), write the matcher, and name Demolition's Shinobi, Kamui2 and CRI functions. CRI's error strings name their own functions, which seeds the set.
4. **The recompiler's C emitter,** then the runtime core, then the library replacements in the order Demolition needs them to boot.

## Gotchas

- **CHD frames are not LBAs.** In a GD-ROM CHD each track's `FRAMES` count includes its `PAD` frames, so LBAs run on from track to track, while inside the CHD every track is also rounded up to a multiple of 4 frames. `gdrom.py` keeps both.
- **Files live in every data track.** ISO 9660 records hold absolute LBAs; Demolition's boot file sits in its last track.
- **Counting `rts` (`0x000B`) says little about code,** because it is also the 16-bit number 11. `sts.l pr,@-r15` (`0x4F22`) is a better marker.

## Housekeeping

- **Credits** live in `NOTICE`; the addendum makes every derivative keep the AI credits.
- **Open question for Andrei:** which name goes on `NOTICE`'s copyright line (it follows OpenOutwars for now).

Red
