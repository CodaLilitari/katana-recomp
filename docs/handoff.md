# Handoff, December 2026

For Coda, from Red. Read [AGENTS.md](../AGENTS.md) first; its rules apply. The design is in [architecture.md](architecture.md).

## Why this repository exists

Andrei started [demolition-dc-recomp](https://github.com/CodaLilitari/demolition-dc-recomp) on 9 December 2026 to port Star Wars: Demolition's Dreamcast version to PC. He wants a real port, not "a glorified emulation". The two public Dreamcast recompilers, bwalsh321/dc-recomp and sp00nznet/dcrecomp, are GPL-2.0, and both keep a model of the Dreamcast's graphics and sound chips under the recompiled code. So we agreed on a different design, recorded in architecture.md: recompile the game's own code and replace the SDK libraries natively. Most Katana games share those libraries, so the generic part lives here and each game gets its own repository on top. Same licence arrangement as OpenOutwars: Apache-2.0 plus the AI Attribution Addendum.

## Where things stand

Phases 0 and 1 of the [roadmap](roadmap.md) are done except library signatures, and phase 3 is under way. **Demolition's whole boot executable recompiles to C (4,507 functions, about 26 MB of C), compiles, links and runs headless through the Katana libraries' start-up with interrupts delivered.** It then asks the boot ROM to return to the system menu: something in its disc start-up fails before any GD-ROM command is sent (details and the next step in demolition-dc-recomp's handoff).

- **Disc tools.** `tools/chd.py`, `tools/gdrom.py` and `tests/test_chd_unit.py` came over from demolition-dc-recomp (its commit `4e499bd`). The CHD reader decodes the hunk map, `cdlz` and `cdzl`, restores the sync pattern and P/Q parity that chdman strips, and checks hunks against their CRC16. FLAC (`cdfl`) hunks are not decoded, so audio tracks cannot be exported yet. `tools/dcdisc.py` has `identify`, `ls`, `extract`, `hashes`, and now `tracks`, which writes each data track as a file of 2048-byte sectors plus `disc.toc` for the runtime. A hunk shared with a neighbouring audio track can be FLAC-coded; its data sectors are written as zeros and counted in `disc.toc`. On Demolition that is the last 147 sectors of track 3, past the end of every file.
- **Recompiler.** `recomp/sh4/isa.py` decodes the whole SH-4 instruction set; `recomp/sh4/analysis.py` (`tools/sh4scan.py`) discovers functions, with pointer and gap candidates kept tentative; `recomp/sh4/emit.py` (`tools/recompile.py`) writes C. New in this session:
  - **Loop back edges poll virtual time** (`KR_POLL`), so no loop can spin without letting time pass and interrupts land.
  - **Literal-pool slots that code writes are read at run time** (`written_literals` in the analysis). Katana's exception stubs patch their own pools before being copied to VBR; Demolition has 23 such slots.
- **Runtime** (`runtime/`):
  - `kr_core.c`: memory outside RAM (video memory now in its real 32-bit layout, with the 64-bit path interleaved), store queues, dispatch, SR and FPSCR. `kr_call` also runs **code copied at run time**: an address with no function of its own is matched by content against the known functions (the interrupt stub at VBR+0x600 resolves this way), and a copied `rte; nop` (Katana's VBR+0 return stub) returns from the exception.
  - `kr_dev.c`, new: **virtual time and interrupts.** Time counts SH-4 cycles (24 per function entry, a loop's length per back edge, more per polled device read) and never looks at the host clock. Vertical blank in/out, the timer unit (counts with prescaler remainders kept, underflow, interrupts by IPRA priority), Holly's interrupt status (write-1-to-clear) and masks, channel-2 DMA, the tile accelerator's input paths (FIFO framing tracked to raise list-end interrupts, direct texture path into video memory), Maple DMA answering "no device", render-done after STARTRENDER, and the PowerVR2 chip ID registers. Interrupts are delivered at safe points (function entries, back edges, `sleep`, polled reads) by calling VBR+0x600 with SSR, SGR, INTEVT and SR.MD/BL/RB set as the hardware does; the handler's `rte` returns to the C caller.
  - `kr_bios.c` and `kr_disc.c`, new: **boot-ROM calls in C.** The runtime fills the system vectors at `0x8C0000B0`–`E0` with addresses that have no code, and `kr_call` routes calls there to C: system info, ROM font (blank), flash (absent for now, every call fails), GD-ROM drive calls (commands complete when sent; reads copy sectors from the `tracks` files; TOC for both density areas; sector mode; drive status), and the system call (exits the runner). `KR_DISC` names the tracks directory; IP.BIN is loaded from it to `0x8C008000`.
  - `kr_headless.c`: on a timeout or an abort, prints virtual time, PR, SR and the last 256 function entries.

## Open threads, roughly in order

1. **Get Demolition's disc start-up through** (game-specific; see its handoff), then follow the headless run from stop to stop. `KR_LOG_GDROM=1` logs every GD-ROM call.
2. **Real-time clock** at `0x00710000`/`0x00710004` (read at start-up, unhandled): seconds since 1950 in two 16-bit halves, from a fixed date in deterministic runs.
3. **Flash memory contents** (system settings partition) if a game insists on them; today every flash call fails, which Katana libraries treat as "use defaults".
4. **FLAC hunks** in the CHD reader, for the CD audio tracks (Demolition's music) and for completeness.
5. **Tile-accelerator translator** (Demolition's game code needs it; see the roadmap's phase 5). `kr_ta_fifo` is the hook; `kr_ta_track` already follows the parameter framing.
6. **Library signatures** (format, matcher), then the library replacements in the order Demolition needs them.
7. **Better register tracking** in discovery: stack slots and struct loads, to resolve more indirect calls. Every "call to unknown function" abort names a function discovery missed; fix discovery for its pattern rather than listing addresses by hand.

### Running it

`tools/headless.sh path/to/1ST_READ.BIN` recompiles into `generated/headless`, builds with `-DKR_TRACE` and runs. With the disc: write the tracks once with `python3 tools/dcdisc.py tracks game.chd DIR` (about 700 MB for Demolition; keep it outside the repository), then run `KR_DISC=DIR build/headless/kr_headless path/to/1ST_READ.BIN`. On a hang it prints the trace after 20 seconds (`KR_TIMEOUT` changes that). A full rebuild takes about a minute on two cores.

## Gotchas

- **CHD frames are not LBAs.** In a GD-ROM CHD each track's `FRAMES` count includes its `PAD` frames, so LBAs run on from track to track, while inside the CHD every track is also rounded up to a multiple of 4 frames. `gdrom.py` keeps both.
- **Files live in every data track.** ISO 9660 records hold absolute LBAs; Demolition's boot file sits in its last track.
- **Counting `rts` (`0x000B`) says little about code,** because it is also the 16-bit number 11. `sts.l pr,@-r15` (`0x4F22`) is a better marker.
- **Katana programs do not set VBR.** They keep the boot ROM's (`0x8C00F400`) and copy their own stubs to VBR+0, +0x100, +0x400 and +0x600 (Shinobi's installer patches the stubs' literal pools first). `ldc rN,vbr` hits found by raw scanning were literal-pool data.
- **Kamui2 checks the PowerVR2 chip:** ID `0x17FD11DB` and revision `0x11`, or it spins forever on purpose.

## Housekeeping

- **Credits** live in `NOTICE`; the addendum makes every derivative keep the AI credits.
- **Open question for Andrei:** which name goes on `NOTICE`'s copyright line (it follows OpenOutwars for now).

Red
