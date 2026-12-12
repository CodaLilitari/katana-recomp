# Handoff, December 2026

For the next contributor. Read [AGENTS.md](../AGENTS.md) first; its rules apply. The design is in [architecture.md](architecture.md). Kimi worked on startup on 10 December. Coda reviewed and retested the changes on 12 December.

## Why this repository exists

Andrei started [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp) on 9 December 2026 to port Star Wars: Demolition's Dreamcast version to PC. He wants a real port, not "a glorified emulation". The two public Dreamcast recompilers, bwalsh321/dc-recomp and sp00nznet/dcrecomp, are GPL-2.0, and both keep a model of the Dreamcast's graphics and sound chips under the recompiled code. So we agreed on a different design, recorded in architecture.md: recompile the game's own code and replace the SDK libraries natively. Most Katana games share those libraries, so the generic part lives here and each game gets its own repository on top. Same licence arrangement as OpenOutwars: Apache-2.0 plus the AI Attribution Addendum.

## Where things stand

**Demolition now gets past the first movie transfer wait.** Its US v1.001 boot executable recompiles into 4,487 functions across 16 C files (30.5 MB). Headless builds on Windows and Linux reach a later startup loop. The [game handoff](https://github.com/CodaLilitari/demolition-dc-recomp/blob/main/docs/handoff.md) records the disc reads and trace locations. There is still no verified playback or playable menu.

- **Disc tools.** `tools/chd.py`, `tools/gdrom.py` and `tests/test_chd_unit.py` came over from demolition-dc-recomp (its commit `4e499bd`). The CHD reader decodes the hunk map, `cdlz` and `cdzl`, restores the sync pattern and P/Q parity that chdman strips, and checks hunks against their CRC16. FLAC (`cdfl`) hunks are not decoded, so audio tracks cannot be exported yet. `tools/dcdisc.py` has `identify`, `ls`, `extract`, `hashes`, and `tracks`, which writes each data track as a file of 2048-byte sectors plus `disc.toc` for the runtime. A hunk shared with a neighbouring audio track can be FLAC-coded; its data sectors are written as zeros and counted in `disc.toc`. On Demolition that is the last 147 sectors of track 3, past the end of every file.
- **Recompiler.** `recomp/sh4/isa.py` decodes the whole SH-4 instruction set; `recomp/sh4/analysis.py` (`tools/sh4scan.py`) discovers functions, with pointer and gap candidates kept tentative; `recomp/sh4/emit.py` (`tools/recompile.py`) writes C.
  - Every generated C function jumps explicitly to its discovered entry label. Address-sorted shared blocks can precede an entry; previously the C function incorrectly started at the lowest block. This was the reason Demolition's GDFS initializer returned `-2` without issuing a GD-ROM call.
  - Jump-table discovery accepts `cmp/hi` and `cmp/hs` bounds and records the targets of each `braf` at discovery time. It follows byte or word extension back to the load. For example, five instructions separate the unsigned extension at `0x8C07296C` from the branch at `0x8C072978`. A four-instruction lookback gave signed offsets. Other resolved dispatch sites include `0x8C0C9238` and `0x8C05FDFC`.
  - Absolute-pointer tables used by `mov.l @(r0,base),target; jmp @target` are discovered conservatively from a terminated run of valid local code pointers. Their targets stay in the owning function, and the emitter captures the target before the delay slot and emits a checked switch. This resolves all three Demolition dispatch sites at `0x8C0CF15C`, `0x8C0CF168` and `0x8C0CF204`.
  - Calls propagate an already-pending resume before checking whether the callee restored a different `PR`. Either condition unwinds generated native frames, and the outer `kr_call` trampoline resumes either a function entry or a registered continuation label. An `rts` with no remaining native caller continues through guest `PR`. This supports Katana's context switchers at `0x8C0CD418`/`0x8C0CD26C` and interrupt returns whose ordinary call `PR` is unchanged.
  - **Loop back edges poll virtual time with their exact target PC** (`KR_POLL_AT`). Losing `0x8C054026` in `0x8C053FE0` had led to a null return in `0x8C0543E0`. A pending resume uses the canonical RAM address and checks continuation labels before ordinary entries. A loop back to the entry can therefore bypass the entry poll. Device reads advance time but defer interrupts to a resumable point. A wake-up resumes after `sleep`. See `tests/test_resume.c` and `tests/test_sh4_emit.py`.
  - **Literal-pool slots that code writes are read at run time** (`written_literals` in the analysis). Katana's exception stubs patch their own pools before being copied to VBR; Demolition has 23 such slots.
- **Runtime** (`runtime/`):
  - `kr_core.c`: memory outside RAM (video memory now in its real 32-bit layout, with the 64-bit path interleaved), store queues, dispatch, SR and FPSCR. `kr_call` also runs **code copied at run time**: an address with no function of its own is matched by content against the known functions (the interrupt stub at VBR+0x600 resolves this way), and a copied `rte; nop` (Katana's VBR+0 return stub) returns from the exception. `kr_rte` restores `SSR` and schedules a nonzero `SPC` as the pending continuation.
  - `kr_dev.c`: **virtual time and interrupts.** Only SH-4 cycles advance the guest clock. Vertical blank in/out, the timer unit, Holly's interrupt status and masks, channel-2 DMA, the tile accelerator's input paths, Maple DMA, render-done and the PowerVR2 chip ID registers are handled. Interrupt entry records the supplied safe-point PC in `SPC`. The RTC at `0x00710000`/`0x00710004` returns a fixed 2000-01-01 epoch plus virtual seconds, as zero-extended 16-bit halves for both 16- and 32-bit reads.
  - The [YUV converter](yuv.md) writes packed 422 data to texture memory and raises event 6 after a full texture. Channel-2 DMA completion remains event 19.
  - `kr_maple.c`: one controller on port A, with Device Info, Extended Info, Reset, Shutdown and Get Condition. Neutral input is `0x0000FFFF`/`0x80808080`; `KR_MAPLE_START=1` injects Start for one successful poll. See [maple.md](maple.md).
  - `kr_aica.c`: native request-ring transport for the observed Shinobi host protocol, including replacement driver images and ring wraparound. CD volume/pan state is recorded; other commands complete only at the transport layer. Response streaming, audio effects and AICA register behavior remain pending. See [aica.md](aica.md).
  - `kr_bios.c` and `kr_disc.c`: **boot-ROM calls in C.** System info, ROM font, flash (currently absent), GD-ROM drive calls and the system call are routed to native code. GD-ROM reads copy sectors from the `tracks` files; TOC, sector mode, drive status and type-1 GETSCD are implemented. GETSCD currently returns a deterministic zeroed 14-byte Q-channel response because the observed caller checks only completion. `KR_DISC` names the tracks directory; IP.BIN is loaded from it to `0x8C008000`.
  - `kr_headless.c` prints virtual time, PR, SR and the last 256 entries on a diagnostic stop in trace builds. Windows and POSIX check the timeout on the guest thread at device events. A hang outside those events needs an external process deadline. Set `KR_ABORT_ON_MENU=1` to dump the trace on a guest return-to-menu request.

## Open threads, roughly in order

1. **Trace the next movie wait.** The first YUV conversions complete. In the new trace, inspect the calls around `0x8C011A74` and `0x8C011B48` and the GD-ROM command sequence. Establish the condition for submitting more data. Keep rendering, sound and decoder progress separate.
2. **AICA effects and remaining GD-ROM behavior.** Request transport completes commands, but audio effects, response streaming and external interrupts are not implemented. Accesses at physical `0x00702C00`, `0x007028B4` and several `0x00703xxx` registers still use unhandled zero/discard fallbacks. GD-ROM command 40 is also unimplemented but non-fatal through the observed initialization path.
3. **Flash memory contents** (system settings partition) if a game insists on them; today every flash call fails, which Katana libraries treat as "use defaults".
4. **FLAC hunks** in the CHD reader, for the CD audio tracks (Demolition's music) and for completeness.
5. **Tile-accelerator translator** (Demolition's game code needs it; see the roadmap's phase 5). `kr_ta_fifo` is the hook; `kr_ta_track` already follows the parameter framing.
6. **Library signatures** (format, matcher), then the library replacements in the order Demolition needs them.
7. **Better register tracking** in discovery: stack slots and struct loads, to resolve more indirect calls. Every "call to unknown function" abort names a function discovery missed; fix discovery for its pattern rather than listing addresses by hand.

### Running it

`tools/headless.sh path/to/1ST_READ.BIN` recompiles into `generated/headless`, builds with `-DKR_TRACE` and runs. With the disc: write the tracks once with `python3 tools/dcdisc.py tracks game.chd DIR` (about 700 MB for Demolition; keep it outside the repository), then run `KR_DISC=DIR build/headless/kr_headless path/to/1ST_READ.BIN`. By default the trace build stops at the first device event after 20 seconds. `KR_TIMEOUT` sets seconds and zero disables the timeout.

### Validation on 12 December 2026

On 12 December, `python -m unittest discover tests` passed 31 tests. `python tools/test_runtime.py` passed all six C11 suites under Windows Clang 20 and Linux GCC 15 with warnings treated as errors. The DMA and resume suites also passed with GCC AddressSanitizer and UndefinedBehaviorSanitizer. Disc-backed trace builds passed the earlier failure points and stopped on diagnostic timeouts. These are bounded startup observations.

## Gotchas

- **CHD frames are not LBAs.** In a GD-ROM CHD each track's `FRAMES` count includes its `PAD` frames, so LBAs run on from track to track, while inside the CHD every track is also rounded up to a multiple of 4 frames. `gdrom.py` keeps both.
- **Files live in every data track.** ISO 9660 records hold absolute LBAs; Demolition's boot file sits in its last track.
- **Counting `rts` (`0x000B`) says little about code,** because it is also the 16-bit number 11. `sts.l pr,@-r15` (`0x4F22`) is a better marker.
- **Katana programs do not set VBR.** They keep the boot ROM's (`0x8C00F400`) and copy their own stubs to VBR+0, +0x100, +0x400 and +0x600 (Shinobi's installer patches the stubs' literal pools first). `ldc rN,vbr` hits found by raw scanning were literal-pool data.
- **Kamui2 checks the PowerVR2 chip:** ID `0x17FD11DB` and revision `0x11`, or it spins forever on purpose.

## Housekeeping

- **Credits** live in `NOTICE`; the addendum makes every derivative keep the AI credits.
- **Open question for Andrei:** which name goes on `NOTICE`'s copyright line (it follows OpenOutwars for now).

Red, with updates by Kimi and Coda
