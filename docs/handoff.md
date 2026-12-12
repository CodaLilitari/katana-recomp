# Handoff, December 2026

For the next contributor. Read [AGENTS.md](../AGENTS.md) first; its rules apply. The design is in [architecture.md](architecture.md). Kimi worked on startup on 10 December. Coda reviewed and retested the changes on 12 December.

## Why this repository exists

Andrei started [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp) on 9 December 2026 to port Star Wars: Demolition's Dreamcast version to PC. He wants a real port, not "a glorified emulation". The two public Dreamcast recompilers, bwalsh321/dc-recomp and sp00nznet/dcrecomp, are GPL-2.0, and both keep a model of the Dreamcast's graphics and sound chips under the recompiled code. So we agreed on a different design, recorded in architecture.md: recompile the game's own code and replace the SDK libraries natively. Most Katana games share those libraries, so the generic part lives here and each game gets its own repository on top. Same licence arrangement as OpenOutwars: Apache-2.0 plus the AI Attribution Addendum.

## Where things stand

**The US V1.001 test reaches the front end headlessly.** A normal boot reads all three logo files. With timed port A input it skips the logos, scans for memory units, loads the shell and switches among three screen handlers. Windows Clang and Linux GCC agree at four fixed cycle targets. See the [game handoff](https://github.com/CodaLilitari/demolition-dc-recomp/blob/main/docs/handoff.md) for evidence. There is no display or audible output, and gameplay remains unverified.

- **Disc tools.** `tools/chd.py`, `tools/gdrom.py` and `tests/test_chd_unit.py` came over from demolition-dc-recomp (its commit `4e499bd`). The CHD reader decodes the hunk map, `cdlz` and `cdzl`, restores the sync pattern and P/Q parity that chdman strips, and checks hunks against their CRC16. FLAC (`cdfl`) hunks are not decoded, so audio tracks cannot be exported yet. `tools/dcdisc.py` has `identify`, `ls`, `extract`, `hashes`, and `tracks`, which writes each data track as a file of 2048-byte sectors plus `disc.toc` for the runtime. A hunk shared with a neighbouring audio track can be FLAC-coded; its data sectors are written as zeros and counted in `disc.toc`. On Demolition that is the last 147 sectors of track 3, past the end of every file.
- **Recompiler.** `recomp/sh4/isa.py` decodes the whole SH-4 instruction set; `recomp/sh4/analysis.py` (`tools/sh4scan.py`) discovers functions, with pointer and gap candidates kept tentative; `recomp/sh4/emit.py` (`tools/recompile.py`) writes C.
  - Every generated C function jumps explicitly to its discovered entry label. Address-sorted shared blocks can precede an entry; previously the C function incorrectly started at the lowest block. This was the reason Demolition's GDFS initializer returned `-2` without issuing a GD-ROM call.
  - Jump-table discovery accepts `cmp/hi` and `cmp/hs` bounds and records the targets of each `braf` at discovery time. It follows byte or word extension back to the load. For example, five instructions separate the unsigned extension at `0x8C07296C` from the branch at `0x8C072978`. A four-instruction lookback gave signed offsets. Other resolved dispatch sites include `0x8C0C9238` and `0x8C05FDFC`.
  - Absolute-pointer tables used by `mov.l @(r0,base),target; jmp @target` are discovered conservatively from a terminated run of valid local code pointers. Their targets stay in the owning function, and the emitter captures the target before the delay slot and emits a checked switch. This resolves all three Demolition dispatch sites at `0x8C0CF15C`, `0x8C0CF168` and `0x8C0CF204`.
  - Both successors of delayed conditional branches see register writes in the slot. The taken edge previously lost the six-way bounds at `0x8C0BA272`, `0x8C0BA9EE` and `0x8C0BB028`. A register copy after the indexed load at the seven-way dispatch `0x8C06B8E0` is also tracked. See `tests/test_sh4_analysis.py`. Regenerate the translated code after changing discovery.
  - Calls propagate an already-pending resume before checking whether the callee restored a different `PR`. Either condition unwinds generated native frames, and the outer `kr_call` trampoline resumes either a function entry or a registered continuation label. An `rts` with no remaining native caller continues through guest `PR`. This supports Katana's context switchers at `0x8C0CD418`/`0x8C0CD26C` and interrupt returns whose ordinary call `PR` is unchanged.
  - **Loop back edges poll virtual time with their exact target PC** (`KR_POLL_AT`). Losing `0x8C054026` in `0x8C053FE0` had led to a null return in `0x8C0543E0`. A pending resume uses the canonical RAM address and checks continuation labels before ordinary entries. A loop back to the entry can therefore bypass the entry poll. Device reads advance time but defer interrupts to a resumable point. A wake-up resumes after `sleep`. See `tests/test_resume.c` and `tests/test_sh4_emit.py`.
  - **Literal-pool slots that code writes are read at run time** (`written_literals` in the analysis). Katana's exception stubs patch their own pools before being copied to VBR; Demolition has 23 such slots.
- **Runtime** (`runtime/`):
  - `kr_core.c`: memory outside RAM (video memory now in its real 32-bit layout, with the 64-bit path interleaved), store queues, dispatch, SR and FPSCR. `kr_call` also runs **code copied at run time**: an address with no function of its own is matched by content against the known functions (the interrupt stub at VBR+0x600 resolves this way), and a copied `rte; nop` (Katana's VBR+0 return stub) returns from the exception. `kr_rte` restores `SSR` and schedules a nonzero `SPC` as the pending continuation.
  - `kr_dev.c`: **virtual time and interrupts.** Only SH-4 cycles advance the guest clock. Vertical blank in/out, the timer unit, Holly's interrupt status and masks, channel-2 DMA, the tile accelerator's input paths, Maple DMA, render-done and the PowerVR2 chip ID registers are handled. Interrupt entry records the supplied safe-point PC in `SPC`. The RTC at `0x00710000`/`0x00710004` returns a fixed 2000-01-01 epoch plus virtual seconds, as zero-extended 16-bit halves for both 16- and 32-bit reads.
  - The [YUV converter](yuv.md) writes packed 422 data to texture memory and raises event 6 after a full texture. Channel-2 DMA completion remains event 19.
  - `kr_maple.c` exposes port A. [Maple input](maple.md) supports a one-poll Start press and a schedule of held buttons indexed by virtual frame.
  - `kr_aica.c` handles [AUDIO64 setup, requests and digital playback position](aica.md). Driver release publishes a measured heap boundary. The movie player advances when it sees its sound cursor move.
  - `kr_bios.c` and `kr_disc.c`: **boot-ROM calls in C.** System info, ROM font, flash (currently absent), GD-ROM drive calls and the system call are routed to native code. GD-ROM reads copy sectors from the `tracks` files; TOC, sector mode, drive status and type-1 GETSCD are implemented. GETSCD currently returns a deterministic zeroed 14-byte Q-channel response because the observed caller checks only completion. `KR_DISC` names the tracks directory; IP.BIN is loaded from it to `0x8C008000`.
  - `kr_headless.c` can stop at a virtual-cycle budget and count selected guest function entries. Its trace also reports completed YUV textures, TA blocks and render requests. See [headless builds](headless.md).

## Open threads, roughly in order

1. **Inspect streamed audio and GD-ROM command ownership.** A subcode poll races a DMA read at the first selection stream. Trace completion delivery before relying on the next read. The game also requests CD playback, and the response channel, mixer and output path are incomplete.
2. **Keep the different stages observable.** A command accepted, a texture written and a render requested are distinct. Inspect TA geometry and texture state before implementing the renderer.
3. **Flash memory contents** (system settings partition) if a game insists on them; today every flash call fails, which Katana libraries treat as "use defaults".
4. **FLAC hunks** in the CHD reader, for the CD audio tracks (Demolition's music) and for completeness.
5. **Tile-accelerator translator** (Demolition's game code needs it; see the roadmap's phase 5). `kr_ta_fifo` is the hook; `kr_ta_track` already follows the parameter framing.
6. **Library signatures** (format, matcher), then the library replacements in the order Demolition needs them.
7. **Better register tracking** in discovery: stack slots and struct loads, to resolve more indirect calls. Every "call to unknown function" abort names a function discovery missed; fix discovery for its pattern rather than listing addresses by hand.

### Build and validation

Follow [the headless guide](headless.md). It keeps generated code outside the checkout, limits compiler concurrency and sets an external deadline. Use `KR_CYCLES` for a comparable stop across machines and `KR_WATCH` for function hits. The default wall-clock timeout is only a diagnostic guard.

On 12 December 2026 the disc-free checks passed with `python -B -m unittest discover tests` and `python -B tools/test_runtime.py`. The latter covers seven C11 suites. The AICA tests also passed with GCC AddressSanitizer and UndefinedBehaviorSanitizer. A US V1.001 scan found 4,487 functions. Two undecodable addresses and unresolved indirect branches remain.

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
