# Minimal Maple controller

The runtime models a standard controller as the main peripheral of each of the four ports, A to D (addresses `0x20`, `0x60`, `0xA0` and `0xE0`). Port A always has one. Ports B to D answer only once a controller is [plugged in there](#ports-b-to-d). Empty ports and sub-peripherals, such as a memory unit at `0x01` of a port, return `0xFFFFFFFF` (no response). `kr_dev.c` still owns descriptor-list traversal, DMA status, and the completion interrupt; `kr_maple.c` handles one request frame and writes its response to the descriptor's receive address.

Maple DMA frame-header bytes are stored in command, recipient, sender, payload-length order. Consequently, an SH-4 32-bit load sees the byte-swapped value: a port-A Device Info request is `0x00002001`, and its 28-word response header is `0x1C200005`. The helper byte-swaps request and response headers, but not the separately encoded payload words. The public byte-order description and the captured-value regression in `tests/test_maple.c` establish this distinction. [Maple bus: word and frame formats](https://dreamcast.wiki/Maple_bus)

The implemented requests are Device Info (`0x01` → `0x05`, 28 words), Extended Device Info (`0x02` → `0x06`, 48 words), Reset/Shutdown (`0x03`/`0x04` → `0x07`), and controller Get Condition (`0x09` → `0x08`, three words). Unknown commands return `0xFD`; an unsupported Get Condition function returns `0xFE`. Response sender and recipient addresses follow the public frame format: a reply comes from the address that was asked. [Maple bus: frame format and commands](https://dreamcast.wiki/Maple_bus)

Device Info uses the controller function mask and standard controller function definition `0x000F06FE` on the wire. Numeric fields in the 112-byte identification structure are big-endian; product, producer, and extended version/capability strings are space-padded ASCII. Region `0xFF`, direction zero, 5 mA standby current, and 20 mA maximum current are implementation choices, not claims about a particular physical controller. [Maple bus: device information payloads](https://dreamcast.wiki/Maple_bus)

Get Condition returns the host-memory function code `0x01000000`, active-low buttons with the two analog triggers in the high half (right, then left), and four analog axes: stick X and Y, then the unused second stick at centre. `kr_maple_set_analog` sets the stick (128 at rest) and triggers (0 released); until a front end calls it they stay centred and released, so the word after the buttons is `0x80808080` as before. `kr_maple_set_buttons` accepts active-high Maple masks, including Start at `0x0008`. The neutral condition is therefore `0x0000FFFF`, and Start held is `0x0000FFF7`. These two calls set port A; `kr_maple_set_port` and `kr_maple_set_port_analog` set any port, and each port keeps its own state.

## Ports B to D

A controller is plugged into port B, C or D in any of three ways:

- **The front end plugs it in** with `kr_maple_connect(port, 1)`, and pulls it out with `kr_maple_connect(port, 0)`. The [play build](play.md) does this for players 2 to 4 ([input.md](input.md#two-to-four-players)).
- **`KR_MAPLE_PORTS`** counts ports in from A: `KR_MAPLE_PORTS=2` is A and B, `4` is all four. It takes a single digit from 1 to 4; anything else is reported and ignored.
- **A controller script names the port** (below).

A Maple reset keeps what the front end plugged in. `tests/test_maple.c` (`test_ports`) checks each port's replies, that one port's state never shows on another, that sub-units of a plugged-in port stay silent, and every way of plugging in. [Controller peripheral: condition data](https://dreamcast.wiki/Controller_peripheral)

## Headless input

`kr_maple_reset()` clears the host buttons and reads both input variables at runtime initialization. Standalone callers of `kr_maple_frame()` that skip initialization load them on the first valid controller poll. A guest Maple Reset command leaves the schedule and host buttons alone.

Defining `KR_MAPLE_START` adds Start to exactly one successful controller Get Condition response from port A, then clears that one-shot override. A mismatched descriptor length or a Get Condition payload other than one word produces no response and leaves the one-shot input pending. A trace build logs the poll that supplied Start.

`KR_MAPLE_SCRIPT` sets held buttons by virtual frame. This example presses Start during frames 90–95 and 300–305.

```text
KR_MAPLE_SCRIPT=90:0008,96:0000,300:0008,306:0000
```

Each comma-separated entry pairs a decimal frame number with one to four hexadecimal digits for the pressed-button mask. Use a single colon between them and omit whitespace, signs and `0x` prefixes. Frame zero starts at cycle zero. The controller computes the frame as `kr_cycles / (200000000ull / 60u)`, matching the virtual clock in `runtime/src/kr_dev.c`.

An entry can also set the stick and the triggers: a second colon and eight hexadecimal digits, two each for stick X, stick Y, the left trigger and the right trigger. `4000:0010:ff800000` holds Up with the stick fully right from frame 4000, and `4350:0000:80800000` centres it again. While such an entry is in force its four values replace the ones from `kr_maple_set_analog()`; an entry without the field leaves them to the host. A reset centres the host's stick and releases its triggers.

An entry can name its port with a letter before the frame: `B4000:0010` holds Up on port B from frame 4000, and an entry without a letter is port A's. A port that a script names is plugged in for the whole run, so `B5:0000` alone gives a game a second controller that does nothing. Frames must increase strictly within each port's entries; entries for different ports can share a frame, in any order.

Each valid poll of a port uses that port's latest entry at or before that frame. The script starts neutral, holds the final mask indefinitely and skips presses that ended between polls. A zero mask releases all scripted buttons. The controller combines this mask, `kr_maple_set_buttons()` and the one-shot Start with bitwise OR before converting to active-low. A `KR_TRACE` build logs the frame, entry number and mask when a poll first observes a new entry.

### Waiting for the game

Frames counted from the start of a run only suit a build with that run's timing. Replace a library, or make loading faster, and a press on frame 2,875 no longer meets the screen it was meant for. So a script can wait:

```text
KR_MAPLE_SCRIPT=90:0008,96:0000,@8c061640,195:0008,201:0000,@8c05fec0,15:0040,21:0000
```

`@` and a function's address (one to eight hexadecimal digits) begins a new part of the script. The frames after it are counted from the frame on which the game enters that function: the first time it does so after the part before has begun. Here Start is held on frames 90 to 95 of the run, again from 195 frames after the game first enters `0x8C061640`, and Left from 15 frames after it then enters `0x8C05FEC0`.

- Parts are waited for in order, one at a time. A part with no changes only counts an entry, so `@a,@a,10:0004` waits for the second entry of `a`.
- Each change still happens at its own time and sets the whole mask. A release left over from an earlier part is not dropped when the next part begins; of two changes on the same frame the later in the script holds.
- Frames must increase within a part, for each port. Up to 64 functions can be waited for.
- The log gains `Maple frame N reached script wait K (address)` when a part begins, and a change is logged with the frame it was sampled on, as before.
- **Trace builds only.** The wait is met at the function-entry hook, which the play build does not have; there a script with `@` is refused.
- The address must be a function entry of the recompiled code. A function that a native replacement stands in for is never entered.

A run with waits is the same run as one with the frames written out, as long as nothing else differs. Demolition's 21 cases were rewritten this way and still match their references on the baseline. What waits cannot fix is a game that seeds its random numbers from the clock; Demolition does, and [its notes](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/startup.md) have how that is handled.

Schedules support up to 1,024 entries, across all ports. Frames must increase strictly for each port and fit the virtual cycle counter. The runtime reports the first invalid entry on standard error and ignores the entire script. Host buttons and the one-shot Start remain available. See `test_script_transitions`, `test_script_waits`, `test_script_and_host_reset` and `test_invalid_scripts` in `tests/test_maple.c`; `tools/test_runtime.py` builds that file both ways.

The protocol tests in `tests/test_maple.c` use the documented frame layout and a captured DMA header. The implementation contains no peripheral SDK code.
