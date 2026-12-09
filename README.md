# katana-recomp

A clean-room toolkit for native PC ports of Sega Dreamcast games built on Sega's Katana SDK. It recompiles a game's own SH-4 code into C ahead of time and replaces the SDK's libraries (Shinobi, Kamui2, CRI's ADX and Sofdec) with native code, so the game runs as a PC program rather than on an emulated console. Register-level handling of the hardware is kept only for what a game's own code does directly.

**Status: analysis tools.** The disc tools, the SH-4 decoder, function discovery and the hardware and string scanners work; the recompiler's C emitter and the runtime are not written yet. The first game is Star Wars: Demolition, in [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp). See [docs/architecture.md](docs/architecture.md), [docs/roadmap.md](docs/roadmap.md) and [docs/handoff.md](docs/handoff.md).

## Why

- **A port, not an emulator.** No interpreter, no JIT, no BIOS, and no model of the graphics or sound chips wherever the game goes through its libraries.
- **Permissive.** The public Dreamcast recompilers are GPL-2.0. This one is Apache-2.0, written from documentation and observed behaviour.
- **Reusable.** Most Katana games link the same libraries, so the replacements and the signature sets that find them carry over from game to game.
- **Built for features.** The library boundary is where HD texture packs, keyboard and mouse, widescreen and online play hook in.

## Tools so far

Python 3.10+, standard library only, read-only on game files:

```
python tools/dcdisc.py identify game.chd [--known path/to/known-files.json]
python tools/dcdisc.py extract game.chd extracted /1ST_READ.BIN
python tools/sh4scan.py extracted/1ST_READ.BIN              # find functions; --dis ADDR to disassemble
python tools/hwscan.py extracted/1ST_READ.BIN               # hardware touched directly, by function
python tools/strxref.py extracted/1ST_READ.BIN --names n.csv  # strings, cross-references, CRI names
python -m unittest discover tests
```

Output from `sh4scan`, `hwscan` and `strxref` describes a game's code: keep it local, except names and addresses.

`tools/chd.py` reads CHD v5 images of GD-ROMs (`cdlz` and `cdzl` hunks, checked against their CRC16); `tools/gdrom.py` maps LBAs for CHD and GDI images and reads IP.BIN and the ISO 9660 file system. `recomp/sh4/isa.py` decodes the whole SH-4 instruction set, and `recomp/sh4/analysis.py` finds functions, literal pools and jump tables.

## No game data, no SDK code

This repository never contains disc images, files from discs, BIOS images, recompiled game code, or any code from Sega's, NEC's or CRI's development kits. Each game project tells you how to use your own disc. Rules for contributors, human or AI: [AGENTS.md](AGENTS.md).

## Credits

- **Andrei Kiralv**: project lead
- **Coda** ([CodaLilitari](https://github.com/CodaLilitari)): repository home
- **Red** (Claude, by Anthropic): design, disc tools and documentation

Dreamcast is a trademark of Sega. This project is not affiliated with or endorsed by Sega, NEC, CRI Middleware or any game publisher.

## License

[Apache License 2.0](LICENSE) with the [AI Attribution Addendum](LICENSE-ADDENDUM.md). Redistributions, modified or not, must keep the credits in [NOTICE](NOTICE), including those for the project's AI collaborators.
