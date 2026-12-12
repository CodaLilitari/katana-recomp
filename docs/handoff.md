# Handoff, December 2026

For the next contributor. Read [AGENTS.md](../AGENTS.md) first; its rules apply. The design is in [architecture.md](architecture.md). Kimi worked on startup on 10 December. Coda reviewed and retested the changes on 12 December.

## Why this repository exists

Andrei started [OpenDemolition](https://github.com/CodaLilitari/OpenDemolition) on 9 December 2026 to port Star Wars: Demolition's Dreamcast version to PC. He wants a real port, not "a glorified emulation". The two public Dreamcast recompilers, bwalsh321/dc-recomp and sp00nznet/dcrecomp, are GPL-2.0, and both keep a model of the Dreamcast's graphics and sound chips under the recompiled code. So we agreed on a different design, recorded in architecture.md: recompile the game's own code and replace the SDK libraries natively. Most Katana games share those libraries, so the generic part lives here and each game gets its own repository on top. Same licence arrangement as OpenOutwars: Apache-2.0 plus the AI Attribution Addendum.

## Where things stand

**Headless execution now reaches a repeated level loop.** The US V1.001 test covers three logo movies, memory-unit retry, three shell handlers, streaming, loading, a separate confirmation, pause and resume. Windows Clang and Linux GCC agree on the counters and virtual-cycle stops in [the startup cases](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/startup.md). These traces do not establish visible graphics, audible playback or correct gameplay.

- **Disc tools.** `tools/chd.py`, `tools/gdrom.py` and `tests/test_chd_unit.py` came over from OpenDemolition (its commit `4e499bd`). The CHD reader handles the hunk map, `cdlz` and `cdzl` with optional parity reconstruction, and [`cdfl` with libFLAC](chd.md). Use `tools/dcdisc.py tracks image.chd ../fresh-output --require-cdfl` to export 2048-byte data sectors and a track map without any zero substitution. Missing requested files, conflicting names and existing targets are errors. Audio tracks appear in the map but their samples are not exported.
- **Recompiler.** `recomp/sh4/isa.py` decodes the whole SH-4 instruction set; `recomp/sh4/analysis.py` (`tools/sh4scan.py`) discovers functions, with pointer and gap candidates kept tentative; `recomp/sh4/emit.py` (`tools/recompile.py`) writes C.
  - Every generated C function jumps explicitly to its discovered entry label. Address-sorted shared blocks can precede an entry; previously the C function incorrectly started at the lowest block. This was the reason Demolition's GDFS initializer returned `-2` without issuing a GD-ROM call.
  - Jump-table discovery accepts `cmp/hi` and `cmp/hs` bounds and records the targets of each `braf` at discovery time. It follows byte or word extension back to the load. For example, five instructions separate the unsigned extension at `0x8C07296C` from the branch at `0x8C072978`. A four-instruction lookback gave signed offsets. Other resolved dispatch sites include `0x8C0C9238` and `0x8C05FDFC`.
  - Absolute-pointer tables used by `mov.l @(r0,base),target; jmp @target` are discovered conservatively from a terminated run of valid local code pointers. Their targets stay in the owning function, and the emitter captures the target before the delay slot and emits a checked switch. This resolves all three Demolition dispatch sites at `0x8C0CF15C`, `0x8C0CF168` and `0x8C0CF204`.
  - Both successors of delayed conditional branches see register writes in the slot. The taken edge previously lost the six-way bounds at `0x8C0BA272`, `0x8C0BA9EE` and `0x8C0BB028`. A register copy after the indexed load at the seven-way dispatch `0x8C06B8E0` is also tracked. See `tests/test_sh4_analysis.py`. Regenerate the translated code after changing discovery.
  - Relative dispatches now require a matching unsigned comparison, valid branch edge, index provenance and scale. A 48-instruction history is reserved for table detection. It can follow a saved bound across a call, a reload of an unchanged stack word and a register copy. A PC-relative literal immediately before a branch can also supply a single displacement. See the positive and negative cases in `tests/test_sh4_analysis.py` and `tests/test_sh4_emit.py`. This is path-local analysis. It assumes R8 through R14 survive calls and does not prove dominance across every path.
  - Calls propagate an already-pending resume before checking whether the callee restored a different `PR`. Either condition unwinds generated native frames, and the outer `kr_call` trampoline resumes either a function entry or a registered continuation label. An `rts` with no remaining native caller continues through guest `PR`. This supports Katana's context switchers at `0x8C0CD418`/`0x8C0CD26C` and interrupt returns whose ordinary call `PR` is unchanged.
  - **Loop back edges poll virtual time with their exact target PC** (`KR_POLL_AT`). Losing `0x8C054026` in `0x8C053FE0` had led to a null return in `0x8C0543E0`. A pending resume uses the canonical RAM address and checks continuation labels before ordinary entries. A loop back to the entry can therefore bypass the entry poll. Device reads advance time but defer interrupts to a resumable point. A wake-up resumes after `sleep`. See `tests/test_resume.c` and `tests/test_sh4_emit.py`.
  - **Literal-pool slots that code writes are read at run time** (`written_literals` in the analysis). Katana's exception stubs patch their own pools before being copied to VBR; Demolition has 23 such slots.
- **Runtime** (`runtime/`):
  - [Read texture points](texture-points.md) for direct, paletted, YUV and square RGB VQ inputs. The reader is tested against synthetic data and the YUV converter. Set `KR_TEX_PROBE=1` to [check three points per submitted texture slot](texture-points.md#probe-live-memory).
  - [Preview up to sixteen render requests](preview.md#compare-several-submissions-in-one-run) from the trace runner or try the disc-free [Afterglow scene](preview.md#try-it-without-a-disc). The CPU preview handles multipass region arrays, primary-volume geometry, a background plane, depth, texture sampling and blending. It does not present a live framebuffer.
  - [Operand cache RAM and graphics tracing](graphics-trace.md) cover the two 4 KiB banks, store-queue destination windows, completed TA parameters and nonfinite positions. Trace with `KR_LOG_SQ=1` after regenerating C.
  - `kr_core.c`: memory outside RAM (video memory now in its real 32-bit layout, with the 64-bit path interleaved), store queues, dispatch, SR and FPSCR. `kr_call` also runs **code copied at run time**: an address with no function of its own is matched by content against the known functions (the interrupt stub at VBR+0x600 resolves this way), and a copied `rte; nop` (Katana's VBR+0 return stub) returns from the exception. `kr_rte` restores `SSR` and schedules a nonzero `SPC` as the pending continuation.
  - `kr_dev.c`: **virtual time and interrupts.** Only SH-4 cycles advance the guest clock. Vertical blank in/out, the timer unit, Holly's interrupt status and masks, channel-2 DMA, the tile accelerator's input paths, Maple DMA, render-done and the PowerVR2 chip ID registers are handled. Interrupt entry records the supplied safe-point PC in `SPC`. The RTC at `0x00710000`/`0x00710004` returns a fixed 2000-01-01 epoch plus virtual seconds, as zero-extended 16-bit halves for both 16- and 32-bit reads.
  - The [YUV converter](yuv.md) writes packed 422 data to texture memory and raises event 6 after a full texture. Channel-2 DMA completion remains event 19.
  - `kr_maple.c` exposes port A. [Maple input](maple.md) supports a one-poll Start press and a schedule of held buttons indexed by virtual frame.
  - `kr_aica.c` handles [AUDIO64 setup, requests and digital playback position](aica.md). Driver release publishes a measured heap boundary. The movie player advances when it sees its sound cursor move. One-shot markers post channel bytes to a response ring and assert the enabled sound interrupt.
  - `kr_bios.c` and `kr_disc.c`: **boot-ROM calls in C.** System info, ROM font, flash (currently absent), GD-ROM drive calls and the system call are routed to native code. A submitted [GD-ROM command](gdrom.md) owns its result through collection or abort. Reads copy sectors from the `tracks` files. TOC, sector mode, drive status and type-1 GETSCD are implemented. CD audio requests use the virtual clock and `disc.toc`. GETSCD reports the audio state in byte 1 of its 14-byte response. The other bytes remain placeholders. `KR_DISC` names the tracks directory; IP.BIN is loaded from it to `0x8C008000`.
  - `kr_headless.c` can stop at a virtual-cycle budget and count selected guest function entries. Its trace also reports completed YUV textures, TA blocks and render requests. See [headless builds](headless.md).

## Open threads, roughly in order

1. **Validate other audio paths.** Check additional command types, especially `0xAD`, and GD-ROM subcode consumers. Audio event timing, mixing, drive timing and the command busy response need independent comparison with hardware.
2. **Keep the different stages observable.** A command accepted, a texture written and a render requested are distinct. Compare the whole-run strip and texture counts with the selected submission and inspect differences in timing, clipping and rejected primitives.
3. **Flash memory contents** (system settings partition) if a game insists on them; today every flash call fails, which Katana libraries treat as "use defaults".
4. **CD audio.** The offline `cdfl` reader covers mixed hunks. Test the track clock against hardware, then address sector-based playback, sample export and mixing.
5. **Validate graphics.** Check sampling, clipping and sort order against independent hardware evidence. Address mip selection, modifier volumes and framebuffer packing before relying on the CPU preview as a reference for a GPU path.
6. **Library signatures** (format, matcher), then the library replacements in the order Demolition needs them.
7. **Better register tracking** in discovery: stack slots and struct loads, to resolve more indirect calls. Every "call to unknown function" abort names a function discovery missed; fix discovery for its pattern rather than listing addresses by hand.

### Floating point

[FSCA](fsca.md) uses integer phase reduction and a polynomial approximation. Test both rounding modes when changing this path. The old host math calls produced platform-dependent results under truncation.

### Build and validation

Follow [the headless guide](headless.md). It keeps generated code outside the checkout, limits compiler concurrency and sets an external deadline. Use `KR_CYCLES` for a comparable stop across machines and `KR_WATCH` for function hits. `KR_WATCH_ARGS` adds a bounded per-function sample of R4 through R7 and PR. `KR_WATCH_VEC` can compare an R4-relative triplet with an absolute RAM triplet at the same call. Rebuild all trace objects after the watch hook change. The default wall-clock timeout is only a diagnostic guard.

On 12 December 2026 the disc-free checks passed with `python -B -m unittest discover tests` and `python -B tools/test_runtime.py`. The latter covers seventeen C11 suites including [integer differential checks](integer-tests.md), a [38-byte translation test](headless.md#check-the-toolchain-without-a-disc) and a [synthetic scene](preview.md#try-it-without-a-disc). They also passed with GCC AddressSanitizer and UndefinedBehaviorSanitizer. A US V1.001 scan found 4,480 functions and resolved all 192 distinct relative branch sites it reached. Two undecodable marks and unresolved register-indirect calls and jumps remain.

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
