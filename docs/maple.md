# Minimal Maple controller

The runtime exposes one standard controller as the main peripheral on port A (`0x20`). Other ports and sub-peripherals return `0xFFFFFFFF` (no response). `kr_dev.c` still owns descriptor-list traversal, DMA status, and the completion interrupt; `kr_maple.c` handles one request frame and writes its response to the descriptor's receive address.

Maple DMA frame-header bytes are stored in command, recipient, sender, payload-length order. Consequently, an SH-4 32-bit load sees the byte-swapped value: a port-A Device Info request is `0x00002001`, and its 28-word response header is `0x1C200005`. The helper byte-swaps request and response headers, but not the separately encoded payload words. The public byte-order description and the captured-value regression in `tests/test_maple.c` establish this distinction. [Maple bus: word and frame formats](https://dreamcast.wiki/Maple_bus)

The implemented requests are Device Info (`0x01` → `0x05`, 28 words), Extended Device Info (`0x02` → `0x06`, 48 words), Reset/Shutdown (`0x03`/`0x04` → `0x07`), and controller Get Condition (`0x09` → `0x08`, three words). Unknown commands return `0xFD`; an unsupported Get Condition function returns `0xFE`. Response sender and recipient addresses follow the public frame format. [Maple bus: frame format and commands](https://dreamcast.wiki/Maple_bus)

Device Info uses the controller function mask and standard controller function definition `0x000F06FE` on the wire. Numeric fields in the 112-byte identification structure are big-endian; product, producer, and extended version/capability strings are space-padded ASCII. Region `0xFF`, direction zero, 5 mA standby current, and 20 mA maximum current are implementation choices, not claims about a particular physical controller. [Maple bus: device information payloads](https://dreamcast.wiki/Maple_bus)

Get Condition returns the host-memory function code `0x01000000`, active-low buttons with the two analog triggers in the high half (right, then left), and four analog axes: stick X and Y, then the unused second stick at centre. `kr_maple_set_analog` sets the stick (128 at rest) and triggers (0 released); until a front end calls it they stay centred and released, so the word after the buttons is `0x80808080` as before. `kr_maple_set_buttons` accepts active-high Maple masks, including Start at `0x0008`. The neutral condition is therefore `0x0000FFFF`, and Start held is `0x0000FFF7`. [Controller peripheral: condition data](https://dreamcast.wiki/Controller_peripheral)

## Headless input

`kr_maple_reset()` clears the host buttons and reads both input variables at runtime initialization. Standalone callers of `kr_maple_frame()` that skip initialization load them on the first valid controller poll. A guest Maple Reset command leaves the schedule and host buttons alone.

Defining `KR_MAPLE_START` adds Start to exactly one successful controller Get Condition response, then clears that one-shot override. A mismatched descriptor length or a Get Condition payload other than one word produces no response and leaves the one-shot input pending. A trace build logs the poll that supplied Start.

`KR_MAPLE_SCRIPT` sets held buttons by virtual frame. This example presses Start during frames 90–95 and 300–305.

```text
KR_MAPLE_SCRIPT=90:0008,96:0000,300:0008,306:0000
```

Each comma-separated entry pairs a decimal frame number with one to four hexadecimal digits for the pressed-button mask. Use a single colon between them and omit whitespace, signs and `0x` prefixes. Frame zero starts at cycle zero. The controller computes the frame as `kr_cycles / (200000000ull / 60u)`, matching the virtual clock in `runtime/src/kr_dev.c`.

Each valid poll uses the latest mask at or before that frame. The script starts neutral, holds the final mask indefinitely and skips presses that ended between polls. A zero mask releases all scripted buttons. The controller combines this mask, `kr_maple_set_buttons()` and the one-shot Start with bitwise OR before converting to active-low. A `KR_TRACE` build logs the frame, entry number and mask when a poll first observes a new entry.

Schedules support up to 1,024 entries. Frames must increase strictly and fit the virtual cycle counter. The runtime reports the first invalid entry on standard error and ignores the entire script. Host buttons and the one-shot Start remain available. See `test_script_transitions`, `test_script_and_host_reset` and `test_invalid_scripts` in `tests/test_maple.c`.

The protocol tests in `tests/test_maple.c` use the documented frame layout and a captured DMA header. The implementation contains no peripheral SDK code.
