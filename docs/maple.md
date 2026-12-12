# Minimal Maple controller

The runtime exposes one standard controller as the main peripheral on port A (`0x20`). Other ports and sub-peripherals return `0xFFFFFFFF` (no response). `kr_dev.c` still owns descriptor-list traversal, DMA status, and the completion interrupt; `kr_maple.c` handles one request frame and writes its response to the descriptor's receive address.

Maple DMA frame-header bytes are stored in command, recipient, sender, payload-length order. Consequently, an SH-4 32-bit load sees the byte-swapped value: a port-A Device Info request is `0x00002001`, and its 28-word response header is `0x1C200005`. The helper byte-swaps request and response headers, but not the separately encoded payload words. The public byte-order description and the captured-value regression in `tests/test_maple.c` establish this distinction. [Maple bus: word and frame formats](https://dreamcast.wiki/Maple_bus)

The implemented requests are Device Info (`0x01` → `0x05`, 28 words), Extended Device Info (`0x02` → `0x06`, 48 words), Reset/Shutdown (`0x03`/`0x04` → `0x07`), and controller Get Condition (`0x09` → `0x08`, three words). Unknown commands return `0xFD`; an unsupported Get Condition function returns `0xFE`. Response sender and recipient addresses follow the public frame format. [Maple bus: frame format and commands](https://dreamcast.wiki/Maple_bus)

Device Info uses the controller function mask and standard controller function definition `0x000F06FE` on the wire. Numeric fields in the 112-byte identification structure are big-endian; product, producer, and extended version/capability strings are space-padded ASCII. Region `0xFF`, direction zero, 5 mA standby current, and 20 mA maximum current are implementation choices, not claims about a particular physical controller. [Maple bus: device information payloads](https://dreamcast.wiki/Maple_bus)

Get Condition returns the host-memory function code `0x01000000`, active-low buttons with released analog triggers in the high half, and four centered analog axes (`0x80808080`). `kr_maple_set_buttons` accepts active-high Maple masks, including Start at `0x0008`. The neutral condition is therefore `0x0000FFFF`, and Start held is `0x0000FFF7`. [Controller peripheral: condition data](https://dreamcast.wiki/Controller_peripheral)

For headless scripting only, defining `KR_MAPLE_START` adds Start to exactly one successful controller Get Condition response, then clears that one-shot override. Ordinary button state is unchanged. A mismatched descriptor length or a Get Condition payload other than one word produces no response and leaves the one-shot input pending. A trace build logs the poll that supplied Start.

The host-side protocol checks are in `tests/test_maple.c`. The documented frame layout and a captured DMA header provide the protocol checks. The implementation contains no peripheral SDK code.
