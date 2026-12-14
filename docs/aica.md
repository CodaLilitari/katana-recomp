# Native AICA/Shinobi transport

This is a clean-room host-protocol implementation, not an ARM CPU emulator and not Sega SDK code. The observed behavior comes from Demolition's US v1.001 `1ST_READ.BIN` (SHA-256 `5a2e46e7b4c0937837923552592319b00f06cf49e433a7da97e24327efbace0f`). The implementation is in `runtime/src/kr_aica.c`; focused tests are in `tests/test_aica.c`.

## Observed interface

AICA RAM is 2 MiB. During initial driver setup at `0x8C0D3C04`, the host reads interface offsets from AICA RAM and caches their converted addresses:

| AICA RAM offset | Purpose | Initial observed value |
| --- | --- | --- |
| `0xC8` | request doorbell offset | `0x0000B400` |
| `0xD0` | request-ring offset | `0x0000B200` |
| `0xE4` | response-stream offset | `0x00000BEC` |
| `0xE8` | table of 64 channel cursors | `0x00000C34` |
| `0xEC` | first free sound RAM byte | zero before startup, `0x00030040` after release |

The runtime accepts aligned, non-overlapping ring and doorbell offsets within RAM, beyond the observed header ending at `0xF0` (exclusive). This bounds check is a conservative implementation choice. The request ring has 32 entries of 16 bytes. A zero low 16-bit word means that an entry is free; a nonzero value is its command/occupied status. The host writes four words to an entry and then writes 32-bit `0xFFFFFFFF` to the doorbell. The native consumer accepts entries in order, clears only the low 16-bit status, and preserves all payload bytes.

Initially observed commands are CD pan `0x36` (`0x7F000036`) and CD volume `0x35` (`0x60600035`). Sofdec digital-audio setup subsequently uses `0x90` (open), `0x30` (loop points), and other requests including `0x91`, `0x96`, `0x97`, `0x9D`, and `0xAC`. Transport completion is implemented for every command; unknown command effects produce bounded diagnostics rather than fabricated responses.

`KR_LOG_AICA=1` makes a runner print every request as it is consumed: `sound request cycle=N` and the entry's four 32-bit words. A game repository can tabulate that to see which commands, channels, formats and values its game sends; OpenDemolition's [sound page](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/sound.md) is one. In Demolition every effect is an open (`0x90`) followed by `0xAD` on the same channel, a request this file does not handle yet.

## Reset and the sound heap

The host sets bit 0 of physical `0x00702C00`, copies the driver and clears the bit. Writes during reset are ordinary RAM stores. The native implementation recognizes the measured AUDIO64 interface by its doorbell, ring, response and cursor offsets and requires an unset heap word. On release it publishes `0x30040` and clears the 64 cursors. Other layouts do not get this reservation. A new reset or a write to the request, doorbell or position header invalidates the active cursor state.

**How the boundary was measured.** On 12 December 2026 a private black-box test loaded the US disc's 19,180-byte `AUDIO64.DRV` (SHA-256 `5f99adacb1af9c0648d9b64fdf48a4a6dc17d566bbafa105577da48ce891cb51`) at address zero in Unicorn 2.1.4 ARM little-endian mode. The fixture supplied 2 MiB of zeroed RAM and flat register storage at ARM `0x800000`–`0x80FFFF`, with a two-million-instruction limit. A memory-write hook observed a 32-bit write of `0x30040` at `0xEC` from PC `0x154`. The runtime has no dependency on that tool, the driver binary or an ARM interpreter. This is a measurement of one driver layout.

**Correction to the initial trace.** The later `0x17DC8`-byte copy at `0x8C05B2C8` is the allocated `/SHELL/SOUNDS.SND` bank (LBA 375489, 97,736 bytes). The earlier “replacement driver” interpretation was wrong. The allocator reads the first free byte after reset at `0x8C0D3CFA`. When that field was zero it returned the start of sound RAM, overwriting the request ring and changing the cursor offset from `0xC34` to the unaligned `0x4449`. The corrected run records `0xA0830040` at both the heap base `0x8C1B44F8` and destination `0x8C202910`. This removes the former workaround that cleared status bytes during arbitrary uploads.

## Playback position

The read path at `0x8C0D0CE6` uses the word at `0xE8` plus four times the channel number. At `0x8C0D3230` the host rejects an unaligned source. Restoring the table alone allowed polling but left the decoder in state 4 after two YUV textures. Timed cursors advanced the stream without an input script. A diagnostic trace saw the inner player reach 6 and the outer player reach 3 at the end of the first logo.

| Request | Cursor behavior | Host evidence |
| --- | --- | --- |
| `0x90`, `0x91` | Open or clear a channel. Open carries channel byte 2, sound address or offset, byte length, format and a high-byte-first pitch word. | `0x8C0D1A4E`, `0x8C03EA54` |
| `0x30` | Loop in samples from start inclusive to end exclusive. The observed PCM16 buffer has 16,384 bytes and 8,192 samples. | `0x8C0D1206`, `0x8C03E644` |
| `0x9C`, `0x9D` | Start or stop a mask. Word at +4 selects channels 32–63 and +8 selects 0–31. | `0x8C0D179C`, `0x8C03E7DA`, `0x8C03E892` |
| `0xAC` | Apply the old pitch up to this tick, then change fraction and octave. | `0x8C0D1B40`, `0x8C0D1644` |
| `0x96`, `0x97` | Acknowledge level and pan requests. These do not move the cursor. | `0x8C03EB66`, request trace |

Each tick is derived from absolute SH-4 virtual cycles at 200 MHz and the 44,100 Hz output clock. Pitch scales the sample step by `(1024 + fine) / 1024 × 2^octave`. The encoded octave is a signed four-bit value. An 18-bit fractional phase preserves the finest step down to octave −8. See the [AICA channel overview](https://iamsh4.github.io/dc-manatee/channel.html) and the conversion constants at `0x8C0D176C` and `0x8C0D177C`. See also the [Dreamcast memory map](https://mc.pp.se/dc/memory.html).

The position advances on cursor reads, pitch changes and key-off. Voices with an armed marker also advance at runtime event checks. Channel formats determine length only. The runtime does not decode or mix audio. Stop freezes the position and restart begins at zero. This is a deterministic model of the observed host interface. It does not claim hardware-exact timing.

## Stream callbacks

Request `0x92` sets a one-shot sample marker for the channel in byte 2. The word at +4 selects a position. The model detects crossings even when no poll lands exactly on the marker. The loop end fires at the wrap. A new request arms the next marker. Request `0x94` stops a channel and cancels its outstanding marker. A mask start with byte 2 set to `0xFF` permits full-buffer looping in the observed stream path.

**Measurement.** Using the same private fixture as the heap test, a channel 12 open with 4,096 bytes of format 3, pitch word `0x7800`, mask stop and mask start was followed by alternating markers at 4,096 and 8,192. The test fed a synthetic moving sample index to the ARM-side monitor at `0x802814`, wrapping at 8,192. A step of 16 produced notifications at 4,096 and zero. A step of 23 produced them at 4,117 and 19. The driver wrote the channel byte at `0xBEC`, advanced the response pointer at `0xE4` to `0xBED`, and wrote `0x20` to `0x8028B8`. The moving-index result constrains a crossing model. It does not establish precise timing, stalled-monitor behavior or all flag semantics.

**Host path.** The host submits events through `0x8C0D2098`. The handler at `0x8C0D35A4` acknowledges the source and the path through `0x8C0D7B60` consumes a byte ring and calls the stream handler at `0x8C0D7330`. The latter can request another event. These addresses are evidence for the test build only. The runtime uses the protocol, with no guest PC hooks.

| SH-4 physical address | Modeled bit 5 |
| --- | --- |
| `0x007028B4` | Interrupt enable |
| `0x007028B8` | Pending, including while disabled |
| `0x007028BC` | Acknowledge on write of one |

Enabled pending events assert Holly external bit 1. See [KallistiOS AICA events](https://kos-docs.dreamcast.wiki/group__asic__events__spu.html) for the distinction between sound IRQ and DMA. Clearing Holly status alone does not acknowledge this source. The runtime polls outside the active interrupt handler so the host can drain its ring. The model reserves one byte of the 64-byte ring to distinguish full from empty, defers excess notifications until acknowledgement and tracks one ready event per channel. These are implementation choices for the observed single-consumer path. Hardware overflow behavior and exact service latency remain unverified.

## Coverage and limits

`tests/test_aica.c` checks reset isolation, invalid offsets and spans, partial header rewrites, command order, wraparound, stereo synchronization, high channel masks, pitch changes, loop offsets, long time jumps, marker crossings, cancellation, wraparound and simultaneous responses. `tests/test_dev_dma.c` checks masking, pending state and source acknowledgement. `tools/test_runtime.py` runs it without game files.

Request `0xAD`, additional driver layouts, DSP registers, mixing and audible output remain open.
