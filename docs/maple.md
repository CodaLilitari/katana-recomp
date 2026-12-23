# Minimal Maple controller and memory unit

The runtime models a standard controller as the main peripheral of each of the four ports, A to D (addresses `0x20`, `0x60`, `0xA0` and `0xE0`). Port A always has one. Ports B to D answer only once a controller is [plugged in there](#ports-b-to-d). A [memory unit](#memory-units) can sit in either expansion socket of a controller, `0x01` and `0x02` of its port. Empty ports and empty sockets return `0xFFFFFFFF` (no response). `kr_dev.c` still owns descriptor-list traversal, DMA status, and the completion interrupt; `kr_maple.c` handles one request frame and writes its response to the descriptor's receive address.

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

### The fourth controller

Katana's peripheral library asks port D only if the system bus says that it is revision 2 or newer (`SB_SBREV`, `0x005F689C`; in Demolition the test is in `0x8C0378B8`). Until 23 December 2026 the runtime answered 0 there. So a fourth controller was plugged in and would have replied, but no game ever asked it. Now the register reads `0x0B`, as on the console's last chip ([System Architecture, p. 15](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=15)).

Kamui reads the same register to know which faults of the graphics chip it has to work around. For the last chip it sets `SPAN_SORT_CFG` to `0x101` and begins the region array with an entry that has no lists and leaves its tile on the chip. The [preview](preview.md) and the player leave that entry out. A game keeps some of this in memory, so its fingerprints are other ones than before.

A front end can say something else to a game before the run, with `kr_dev_set_bus_revision`. The player does so in one case, a match of two online, because one of them may have an older build. Three or four players all need a build with the newer answer ([online.md](online.md#how-it-works)).

## Memory units

A memory unit sits in expansion socket 1 or 2 of a controller and is kept in a file: a 128 KiB image, its 256 blocks of 512 bytes in order. The file is read when the unit is plugged in, and each block goes to it as soon as the game finishes writing that block. A missing file is created, formatted. A file of any other size is left alone, and the socket stays empty. The image is an input like the disc: the same file and the same presses make the same run. If a block cannot be written to the file, that is reported once and the game still sees it written.

Andrei decided on 15 December 2026 to put saves on the baseline first, as sound was. This unit is what the [native save library](backup.md) is checked against, file for file, and the same units serve it.

- **The front end plugs one in** with `kr_maple_memory(port, socket, path)`, and pulls it out with a null path. `kr_maple_memory_folder(folder)` plugs in a folder of them. `A1.bin` is socket 1 of port A, made if it is missing; `A2.bin`, `B1.bin` … `D2.bin` are used when they are there. The [play build](play.md#saves)'s `--memory FOLDER` does this.
- **`KR_MAPLE_MEMORY`** names such a folder for any run. A reset reads it again; units the front end plugged in stay. Unset, there are none, which is what the reference cases assume.
- A unit answers only while its port has a controller.

A controller's replies carry a bit for each socket with a unit in it. Port A's controller answers from `0x21` with a unit in socket 1, and from `0x23` with both. That is how the host learns a unit is there; it then asks the unit itself. [Maple bus: sub-peripherals](https://dreamcast.wiki/Maple_bus)

The unit has the storage function only: no screen and no clock, like the memory cards other makers sold. Its function definition, `0x000F4100`, means one partition, 512-byte blocks, four accesses to write a block and one to read it. [VMU peripheral: the storage function](https://dreamcast.wiki/VMU_peripheral)

| Request | Reply |
| --- | --- |
| Device Info, Extended Device Info | `0x05` with 28 words, `0x06` with 48: the storage function, `0x000F4100`, "Memory Unit" |
| Get Media Info (`0x0A`) | `0x08`: the function and 24 bytes of layout (below) |
| Block Read (`0x0B`), phase 0 | `0x08`: the function, the location as asked, and the block's 512 bytes |
| Block Write (`0x0C`), phases 0 to 3 | `0x07`; each brings the next 128 bytes |
| Get Last Error (`0x0D`), phase 4 | `0x07`, and the block is written: to the unit, then to the file |
| Reset, Shutdown | `0x07`; a write in progress is dropped |
| Anything else | `0xFD` |

A location word holds the partition, the phase and the block number, most significant byte first, as the bus sends words; Demolition asks for blocks 255, 254, then 253 down to 241 this way. Block data travels in the order the unit holds it. [Maple bus: the location word](https://dreamcast.wiki/Maple_bus)

A request gets a File Error (`0xFB`) with one word of error bits for the wrong length (16), a partition other than 0 (1), a block past 255 (4), or accesses out of order (2). Get Last Error reports every error since the one before, and clears them. A write that went wrong is not stored, nor is one whose Get Last Error names another block or phase. The error bits, the four accesses and the Get Last Error that completes a write are from Sega's [storage function specification](https://segaretro.org/images/5/51/Ft1_080e.pdf); a reply of one word is a reading, since no game here has been seen to get one.

**The layout's 16-bit fields are little-endian.** They are the same bytes the root block holds from offset `0x40`: the last block (255), the partition (0), the root block (255), the FAT (254) and its size (1), the directory (253) and its size (13), the icon (0), the save area's first block (200) and its size (31), and no area for programs. Public descriptions give each pair as the high and low halves of a word, which on this bus would make them big-endian. Katana's save library reads them with plain 16-bit loads and rejects a unit whose last block is not 255, 511, 1023 or 2047. With big-endian fields, Demolition decided no unit was there (in its binary: the reader at `0x8C03991C`, the check at `0x8C033B8C`).

A new unit is formatted as a Visual Memory is. The root block is block 255: sixteen bytes of `0x55`, a fixed date (1 January 2000), then the layout above. The FAT is block 254, the directory is 13 empty blocks from 253 down to 241, and blocks 0 to 199 are free for files. Blocks 200 to 240 are free in the FAT but outside the area for files. [VMS flash memory](http://mc.pp.se/dc/vms/flashmem.html)

**Demolition with a unit plugged in** reads the root block, the FAT and the directory, and offers to create its save. It writes six blocks from 199 down, then the directory and the FAT, and reads the six back. At the next start it reads them again and says the game loaded. [OpenDemolition's saves notes](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/saves.md) have the run.

**A native save library** works on the same units without the bus: `kr_maple_memory_image(port, socket)` is the unit's image, or NULL when the socket is empty or the port has no controller, and `kr_maple_memory_store(port, socket, block)` puts a changed block into its file, as a completed write on the bus does. A build with [Katana's](backup.md) sends no storage requests at all; the unit still answers Device Info, so the peripheral library still sees it in its socket.

`tests/test_maple.c` checks the replies, a new unit's format, writes in order and out of it, errors and how they are reported, both sockets, ports without a controller, files that are not images, the folder and the variable. `tests/test_dev_dma.c` runs a descriptor list like the game's through the DMA walk, with and without a unit. 56 deliberate faults in the unit and the walk were each caught by these tests.

### The descriptor list

A Maple DMA list is a run of descriptors: a control word (bit 31 marks the last; bits 17–16 the port, bits 10–8 the pattern, bits 7–0 the frame's length in words), the receive address, then the frame. Pattern 7 is a NOP, and it is one word on its own. Once a unit is plugged in, Katana's peripheral library puts five NOPs after port A's condition request, and the word after them begins the request to the unit. Read as a whole descriptor, each NOP sent the walk into the words after it: the unit's request was never answered, and the library stopped asking after ten frames. MAME's Dreamcast bus model (BSD-3-Clause) has the same bit positions, but reads a receive address and a frame after a NOP; the game's lists have none. Other patterns are handled as ordinary frames; no game here has used them.

### Watching the bus

`KR_LOG_MAPLE` prints every frame except a controller's condition, which is asked for every frame. `maple: frame 307 to 01 command 0B words 2 00000002 000000FF -> 08 from 01 words 130` is a read of block 255 from the unit in port A's socket 1.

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

The protocol tests in `tests/test_maple.c` use the documented frame layout and a captured DMA header. The implementation contains no peripheral SDK code, and no code from the emulators named in [AGENTS.md](../AGENTS.md#clean-room-no-gpl-code).
