# Native AICA/Shinobi transport

This is a clean-room host-protocol implementation, not an ARM CPU emulator and not Sega SDK code. The observed behavior comes from Demolition's US v1.001 `1ST_READ.BIN` (SHA-256 `5a2e46e7b4c0937837923552592319b00f06cf49e433a7da97e24327efbace0f`). The implementation is in `runtime/src/kr_aica.c`; focused tests are in `tests/test_aica.c`.

## Observed interface

AICA RAM is 2 MiB. During initial driver setup at `0x8C0D3C04`, the host reads interface offsets from AICA RAM and caches their converted addresses:

| AICA RAM offset | Purpose | Initial observed value |
| --- | --- | --- |
| `0xC8` | request doorbell offset | `0x0000B400` |
| `0xD0` | request-ring offset | `0x0000B200` |
| `0xE4` | response-stream offset | `0x00000BEC` |

The runtime accepts aligned, non-overlapping ring and doorbell offsets within RAM, beyond the observed header ending at `0xE8` (exclusive). This bounds check is a conservative implementation choice. The request ring has 32 entries of 16 bytes. A zero low 16-bit word means that an entry is free; a nonzero value is its command/occupied status. The host writes four words to an entry and then writes 32-bit `0xFFFFFFFF` to the doorbell. The native consumer accepts entries in order, clears only the low 16-bit status, and preserves all payload bytes.

Initially observed commands are CD pan `0x36` (`0x7F000036`) and CD volume `0x35` (`0x60600035`). Sofdec digital-audio setup subsequently uses `0x90` (open), `0x30` (loop points), and other requests including `0x91`, `0x96`, `0x97`, `0x9D`, and `0xAC`. Transport completion is implemented for every command; unknown command effects produce bounded diagnostics rather than fabricated responses.

## Replacement driver images

The initial image copy is `0x4AEC` bytes from the ARM initialization path at `0x8C0D3CC2`. A later `0x17DC8`-byte image copy returns to `0x8C05B2C8`. The latter overwrites the live request ring with image data. It also leaves the published `0xD0` value as zero and changes `0xE4` to `0x0000BC84`, while the host continues using its cached doorbell `0xB400`, ring `0xB200`, and next producer position.

There is no second ARM reset/release sequence after this later copy. The only observed ARM-control sequence is in `0x8C0D3C04`: the generic accessors at `0x8C0D320A` and `0x8C0D327A` access physical `0x00702C00`, set bit 0 before the initial firmware copy, and clear it afterward.

The native transport therefore models the host-visible replacement behavior directly:

1. A 32-bit write at AICA RAM offset zero after interface initialization begins a sequential image upload.
2. As sequential image writes overwrite request-status words, only their low 16 bits are cleared. This makes every slot free by the time the host performs its post-copy occupancy check.
3. The cached interface, producer/consumer position, and non-status image bytes are retained.
4. A sequential all-ones word is still image data, including at the doorbell address. The first non-sequential write ends upload tracking. Doorbells then consume from the preserved position. Outside an upload, even a partial rewrite of an interface offset selects a fresh generation.

This behavior is based on the observed host protocol. It is not presented as complete AICA hardware semantics.

## Startup observations

In Kimi’s initial trace without the transport, request submission failed at `0x8C0D2E54`, leading to `E2012 mwPlyCreate:can't create SFD`, two guest fatal checks, and a null call at virtual cycle `188326193` (frame 56). With the transport, that error and the queue-full loop are gone. Requests complete through ring wraparound. The original run then stalled in a poll at `0x8C0CA6D8`. With the [YUV converter](yuv.md) enabled, the headless run leaves that poll and reaches a later wait during startup.

`tests/test_aica.c` covers captured packets, first initialization, spurious writes, transport-complete commands, ordered wraparound, interface changes, same-address rewrites, sequential replacement images with changed header values, preservation of producer position and payload, invalid offsets, and unchanged response bytes. It builds with strict C11 warnings and passes.

## Still pending

- Audio effects of digital-open, loop, mixer, stream, and other requests; no audio output is claimed.
- The response stream advertised at `0xE4`, response generation, and the external interrupt mechanism. No responses are synthesized.
- Functional behavior for physical `0x00702C00`, `0x007028B4`, `0x007028BC`, and the `0x00703xxx` register range.
- CD audio decoding and FLAC-coded CHD audio hunks.
- The remaining movie startup wait. The role of AICA responses in this wait is unknown.
