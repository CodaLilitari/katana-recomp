# Working on katana-recomp

These rules apply to human contributors and AI agents alike. The design is in [docs/architecture.md](docs/architecture.md); where the work stands is in [docs/handoff.md](docs/handoff.md).

## Generic only

This repository holds what every Katana game can use: the recompiler, the runtime, the native replacements for the SDK libraries, and the tools. Anything that belongs to one game (its addresses, symbol names, config, patches, feature glue) lives in that game's repository, which uses this one as a submodule. The first is [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp).

## Never commit game files or SDK code

- No disc images, no files from a disc, no BIOS or flash images, no screenshots of game art.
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
- The runtime must stay deterministic for a given input stream (see architecture.md): no wall-clock time, host thread order or uninitialised memory may reach game-visible state.

## Credits

Add yourself to the Credits section of `README.md` when you contribute. AI collaborators also go in `NOTICE`, whose credits the license addendum protects (`LICENSE-ADDENDUM.md`).
