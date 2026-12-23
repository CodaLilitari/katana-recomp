# katana-recomp

**[Download the v0.1.0 toolkit](https://github.com/CodaLilitari/katana-recomp/releases/download/v0.1.0/katana-recomp-v0.1.0-source.zip)** | [Latest release](https://github.com/CodaLilitari/katana-recomp/releases/latest) | [Try it without a disc](#try-the-toolkit-without-a-disc)

## Playing a game?

Each game includes its own graphical one-time setup and a matching copy of Katana. Download the game package, extract the entire archive and open its launcher. Setup builds a local player from your own disc image. You can skip the separate toolkit download.

| Game | Download and setup guide | First launch |
| --- | --- | --- |
| OpenDemolition · US V1.001 | [Latest complete source ZIP](https://github.com/CodaLilitari/OpenDemolition/releases/latest) · [Setup screenshots and prerequisites](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/play.md#one-time-setup) | Windows `OpenDemolition.pyw` or Linux `python3 OpenDemolition.pyw` |
| OpenMKGold · US V1.006 | [Latest platform packages](https://github.com/CodaLilitari/OpenMKGold/releases/latest) · [Setup screenshot and prerequisites](https://github.com/CodaLilitari/OpenMKGold/blob/main/docs/play.md#one-time-setup) | Windows `OpenMKGold.exe` or Linux and Apple silicon macOS `./OpenMKGold` |

**Playing online?** Follow the [OpenDemolition host and join commands](https://github.com/CodaLilitari/OpenDemolition/blob/main/README.md#play-online) or the [OpenMKGold lobby walkthrough](https://github.com/CodaLilitari/OpenMKGold/blob/main/README.md#play-online). Both games have player guides in English, Spanish, Brazilian Portuguese and French.

## About the toolkit

A clean-room toolkit for native PC ports of Sega Dreamcast games built with Sega's Katana SDK. It translates SH-4 instructions into C ahead of time and runs the result on a small runtime, either headless for tests or in a [window you can play in](docs/play.md), with frames drawn on the GPU. Today most SDK libraries still run recompiled over models of the devices beneath them; the [file](docs/files.md) and [save](docs/backup.md) libraries have native replacements a game can switch on. The models are a baseline, not the design: the [roadmap](docs/roadmap.md)'s active phase replaces Shinobi, Kamui2, ADX and Sofdec natively at the boundary game code calls, and retires those models.

**First project** · [OpenDemolition](https://github.com/CodaLilitari/OpenDemolition) is a native PC port of the Dreamcast version of *Star Wars: Demolition*. Its [GitLab mirror](https://gitlab.com/codalilitari/opendemolition) fetches this toolkit from GitLab too. Its [21 headless checks](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/startup.md#check-the-build) produced matching summaries on Windows and Linux. The [arena report](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/arenas.md#cross-platform-retest) covers all eight level loops. The [Desert graph](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/motion.md#reading-the-graph) shows how controller input changes vehicle positions. You can [inspect an individual render request](docs/preview.md) offline or [run the game in a window](docs/play.md) with keyboard, mouse or gamepad, with its sound mixed natively, [HD texture packs](docs/play.md#texture-packs), [save states](docs/state.md), and [online play](docs/online.md) for two to four players in lockstep or with rollback.

**Second project** · [OpenMKGold](https://github.com/CodaLilitari/OpenMKGold) is a native PC port of *Mortal Kombat Gold* (US V1.006, 8,019 recompiled functions). It boots through Sofdec logo movies to the title screen and plays scripted Arcade and 2P Versus fights headless and in the SDL3/OpenGL window with full three-layer baseline audio (Manatee 1999.03.18 movie streams, AUDIO64 v1.80c.2 SFX/voice IRQs, and Red Book CD-DA straight from the CHD) and a mapped [Phase 3 library boundary](https://github.com/CodaLilitari/OpenMKGold/blob/main/docs/library-boundary.md).

[GitHub](https://github.com/CodaLilitari/katana-recomp) · [GitLab mirror](https://gitlab.com/codalilitari/katana-recomp) · [Architecture](docs/architecture.md) · [Roadmap](docs/roadmap.md) · [Developer handoff](docs/handoff.md)

## Why

- **A port, not an emulator.** No interpreter, no JIT, no BIOS, and no model of the graphics or sound chips wherever the game goes through its libraries.
- **Permissive.** The public Dreamcast recompilers are GPL-2.0. This one is Apache-2.0, written from documentation and observed behaviour.
- **Reusable.** Most Katana games link the same libraries, so the replacements and the signature sets that find them carry over from game to game.
- **Built for features.** The library boundary is where HD texture packs, keyboard and mouse, widescreen and online play hook in.
- **On to readable code.** A game's own routines can be [rewritten in C](docs/port.md) one at a time. Each is compared with the original at every call and every frame, and the game stays playable all the way.

## Try the toolkit without a disc

Run these from the toolkit root with Python 3.10 or newer. The first
command uses the Python standard library. The second needs a C11 compiler.

```sh
python -B -m unittest discover tests
python -B tools/test_runtime.py
```

See the [expected register values](docs/headless.md#check-the-toolchain-without-a-disc)
and [integer comparisons](docs/integer-tests.md). Both commands use
synthetic inputs. A platform can skip a test if its local prerequisite
is missing.

### Preview a scene

![Afterglow, a lighthouse, a lake and a ringed planet rendered from synthetic tile-accelerator commands](docs/images/afterglow.png)

Reproduce *Afterglow* with the runtime's CPU renderer. The example uses only original geometry, a generated texture and a palette. Choose a fresh PNG path outside Git, or omit `--output` to check the RGB digest in memory.

```sh
python -B tools/preview.py demo --output ../afterglow.png
```

[How the preview works](docs/preview.md) covers single requests, [batch comparison](docs/preview.md#compare-several-submissions-in-one-run), depth, transparency, texture sampling, and what the diagnostic leaves out.

### Draw it on the GPU

`python -B tools/test_play.py` builds the same scene as a [play program](docs/play.md), draws it with the OpenGL renderer and compares the frame with the CPU image above. It also checks [texture packs](docs/play.md#texture-packs), dumped and drawn. `python -B tools/test_upscale_pack.py` checks the tool that [makes a pack with an image model](docs/play.md#upscaling-a-dump-with-a-model). It then stages key presses, mouse movement and gamepads on SDL's event queue and checks each controller the game would be given, for up to three players ([keyboard, mouse and gamepads](docs/input.md)). It needs SDL3 development files and a display (or `xvfb-run`), and reports a skip otherwise.

## Analyze a local image

Use a fresh directory outside the checkout. In these examples the image
is already in `../dc-work`. The tools open game images read-only. Use
trusted [GDI descriptors](docs/chd.md#gdi-track-boundaries) because they
supply local track paths. Only `cdfl` hunks require a
[local libFLAC library](docs/chd.md).

```sh
python -B tools/dcdisc.py identify ../dc-work/game.chd
python -B tools/dcdisc.py extract ../dc-work/game.chd ../dc-work/boot /1ST_READ.BIN
python -B tools/dcdisc.py tracks ../dc-work/game.chd ../dc-work/tracks --require-cdfl
python -B tools/sh4scan.py ../dc-work/boot/1ST_READ.BIN --json ../dc-work/functions.json
python -B tools/strxref.py ../dc-work/boot/1ST_READ.BIN --names ../dc-work/names.csv
python -B tools/hwscan.py ../dc-work/boot/1ST_READ.BIN --names ../dc-work/names.csv --tsv ../dc-work/hardware.tsv
```

The three analysis commands produce a function list, candidate names
from strings and a hardware-access table. `strxref` **writes** the CSV.
`hwscan` **reads** it to label the sites. The [file guide](docs/headless.md#keeping-inputs-and-outputs-separate)
explains which outputs can be replaced. Keep reports and generated code
local. Only publish names and addresses after review.

`tools/chd.py` reads CHD v5 images of GD-ROMs (`cdlz`, `cdzl` and `cdfl`). The GD-ROM reader handles cooked `MODE1`, raw `MODE1_RAW` and `AUDIO` tracks. Use `tracks --require-cdfl` to prevent zero substitution when the library is missing. See [data-track exports and CRC checks](docs/chd.md). `tools/gdrom.py` maps LBAs for CHD and GDI images and reads IP.BIN and the ISO 9660 file system. `recomp/sh4/isa.py` decodes the whole SH-4 instruction set, and `recomp/sh4/analysis.py` finds functions, literal pools and jump tables.

## Runtime checks

Use [the headless build guide](docs/headless.md) to build outside a checkout, repeat input with `KR_MAPLE_SCRIPT`, stop at `KR_CYCLES` and count selected functions with `KR_WATCH`. Add `KR_WATCH_ARGS` for a bounded sample of entry registers.

See [graphics tracing](docs/graphics-trace.md) for the SH-4 operand cache RAM map, store-queue destinations and polygon parameter checks. The [texture point reader](docs/texture-points.md) reads direct color, palette, YUV422 and square RGB VQ data from the runtime's VRAM layout. The [preview](docs/preview.md) uses those reads to shade fragments at render time.

Run `python -B tools/test_runtime.py` for thirty-seven C11 suites, the [Afterglow scene](docs/preview.md#try-it-without-a-disc) and a [disc-free translation and execution test](docs/headless.md#check-the-toolchain-without-a-disc). Use `--cc` to select GCC or Clang by name or full path. The runner builds in a temporary directory. The tests cover [11,464 integer instruction cases](docs/integer-tests.md), [FSCA rounding](docs/fsca.md), the [Maple controller and memory unit](docs/maple.md), [AICA requests and interrupts](docs/aica.md), [voices for native code](docs/aica.md#voices-for-native-code), [films](docs/films.md), [YUV converter and DMA](docs/yuv.md), clock, [GD-ROM command ownership and CD audio timing](docs/gdrom.md), the [native file library and its checker](docs/files.md), the [native save library](docs/backup.md), [texture packs](docs/play.md#texture-packs), interrupt returns, [routines in C among generated ones](docs/port.md), [CHD and GDI disc images](docs/disc-images.md), [save states and safe points](docs/state.md), [rewind checkpoints](docs/state.md#rewinding), [online play](docs/online.md) between two processes in lockstep and with rollback over a lagged line, reproducible trace stops, [sprites above scale 1](docs/play.md#the-gpu-renderer), and [frames a game reads back](docs/play.md#the-gpu-renderer). Rebuild generated code after updating the runtime because dispatch now includes a continuation table.

## No game data, no SDK code

This repository never contains disc images, files from discs, BIOS images, recompiled game code, or any code from Sega's, NEC's or CRI's development kits. Each game project tells you how to use your own disc. Rules for contributors, human or AI: [AGENTS.md](AGENTS.md).

## Credits

- **Andrei Kiralv**: project lead
- **Coda** ([CodaLilitari](https://github.com/CodaLilitari)): repository home, runtime review, YUV conversion, texture decoding, playback clocks, scripted input, headless validation, CPU rendering, Afterglow, optional pre-clip mixing and the offline stdio player driver
- **Red** (Claude, by Anthropic): design, disc tools, first recompiler and runtime, the play front end and GPU renderer, documentation
- **Kimi** (by Moonshot AI): SH-4 control flow, RTC, GD-ROM, Maple, AICA and Windows headless support
- **Muse Code** (muse-wonder-full-1.0, by Meta): AUDIO64 v1.80c.2 layout and byte-jump-table analysis for Mortal Kombat Gold, MSVCRT printf portability
- **Vespera** (Antigravity, Google DeepMind): AUDIO64 v1.80c.2 reload/direct-send/CD-DA `0x3E`, MANATEE.DRV 1999.03.18 PCM stream transport and voice-struct positions, GD-ROM `CMD_GETVER` (40) and `-1` CD-DA repeat, AICA DSP MPRO zero-init handling

Dreamcast is a trademark of Sega. This project is not affiliated with or endorsed by Sega, NEC, CRI Middleware or any game publisher.

## License

[Apache License 2.0](LICENSE) with the [AI Attribution Addendum](LICENSE-ADDENDUM.md). Redistributions, modified or not, must keep the credits in [NOTICE](NOTICE), including those for the project's AI collaborators.
