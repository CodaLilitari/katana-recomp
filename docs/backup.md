# The native save library

[`runtime/lib/kr_backup.c`](../runtime/lib/kr_backup.c) replaces the library through which a Dreamcast game kept files on memory units: finding a unit, mounting it, saving, loading, deleting and listing files. It is the second library family with a native replacement, after [files](files.md), and follows the same pattern.

It was written from one game, Star Wars: Demolition, by logging that game's calls and reading the library in its executable. No SDK header, manual or source was used, and the function names here describe what each does; they are not the library's. [OpenDemolition's saves notes](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/saves.md) have the calls, the addresses and how the game uses them. The library was done on the baseline first ([memory units](maple.md#memory-units) on the controller bus under the game's own library), so that this one has a reference: OpenDemolition's save check gives the same unit, byte for byte, either way.

## What a game supplies

| File | What it is |
| --- | --- |
| A replacement table | `address,function` rows for [`recompile.py --overrides`](headless.md#build-and-run-options): which `kr_backup_*` function stands at which address, and the service the library had the system call once a frame |
| A C file | Starting and stopping, which are the game's own: start-up calls `kr_backup_start` with the drives and whether a unit put in is mounted at once, registers the service with the system library as the library did, and calls the game's function if it gave one; stopping refuses while an operation is outstanding, then takes the registration back and calls `kr_backup_finish` |

[`kr/kr_backup.h`](../runtime/include/kr/kr_backup.h) lists the functions with their arguments, the operations and the results.

## Drives and units

There are eight drives. Drive *d* is the unit in socket *d* % 2 + 1 of port *d* / 2: drive 0 is A1, drive 7 is D2. The library works on the [Maple model's units](maple.md#memory-units) directly, through `kr_maple_memory_image` and `kr_maple_memory_store`: it keeps no copy, reads and changes the model's image, and stores the blocks an operation changed in the unit's file when the operation ends. **Nothing goes over the bus.** A unit is there for it when it is there for the bus: in its socket, with a controller in the port.

The work area a game hands over when it mounts a drive is not used. The library kept its copies of the FAT and the directory there, and nothing else read it.

## Time

A replacement takes no virtual time. **An operation asked for is carried out and reported at the next service**, in drive order, as the library's own tasks ran once a frame. Until then the drive is busy: anything else asked of it returns −1, as the library's calls did. The drive is free again before the game is told, so its function may ask for the next operation; that one waits for the next service.

Before the report the progress function, if the game set one, is called once with the step and the number of steps equal: the blocks the operation moved (a verified save counts its blocks twice), or 1. The library called it as it went, and counted its own reads and writes of the FAT and the directory; a game sees the same last call.

Then the service looks at the units: a unit put in gets the size operation (or a mount, if that was asked for at start), and a unit taken out is reported as operation 2. A drive that is busy waits until it is free, as the library's did.

## Operations

What the game's completion function is told: R4 the drive, R5 the operation, R6 the result, R7 0.

| Operation | Asked with | Result |
| --- | --- | --- |
| 18, size | (a unit put in) | the work area it needs, in blocks: 15, so 15 × 512 + 32 = 7,712 bytes |
| 1, mount | `kr_backup_mount(drive, work area, size)` | 0. Asked for at once with a work area too small, or none: `0xFFFFFF00`, and nothing asked |
| 12, save | `kr_backup_save(drive, name, data, blocks)`, the date and flags on the stack | 0, `0xFFFFFF04` no room, `0xFFFFFF08` no free directory entry |
| 11, load | `kr_backup_load(drive, name, buffer, blocks)` | 0, `0xFFFFFF05` no such file; `0xFFFFFF41` a broken chain |
| 7, delete | `kr_backup_delete(drive, name)` | 0, `0xFFFFFF05` |
| 2 | (a unit taken out) | 0 |

Any operation on a unit can also end with `0xFFFFFF01` (no unit, or not mounted) or `0xFFFFFF03` (not formatted: the root block does not begin with sixteen `0x55`). These are answered at once:

| Call | Answer |
| --- | --- |
| `kr_backup_info(drive, out)` | 56 bytes, below |
| `kr_backup_find_first(drive, out)`, `kr_backup_find_next` | a file's name, 12 bytes and a NUL; `0xFFFFFF05` when there are no more |
| `kr_backup_unmount(drive)` | 0; `0xFFFFFF01` for a drive never given a work area. The drive must be mounted again |
| `kr_backup_on_complete(function)`, `kr_backup_on_progress(function)` | 116 and 120, what the library's setters happened to leave in R0 |

`kr_backup_mount` counts the unit mounted from the call, as the library did, even when it then returns −1 because the drive is busy. A unit found missing by any call has to be mounted again, even if it is back by the next.

## The file system

The units the Maple model makes are laid out as a Visual Memory is: root block 255, the FAT in 254, a directory of 13 blocks from 253 down, and blocks 0 to 199 for files. Fields are 16 bits, little-endian. The library took the layout from the unit (Get Media Info); the model always reports this one, so it is fixed here.

- **A name** is up to 12 characters, to a NUL; longer names are cut. Names compare at that length. In the directory a shorter name is followed by zeros.
- **Saving** a name that exists replaces the file: its blocks count as free when the room is checked, and it is deleted first. The new entry is the first free one of the first 200 (the last eight entries are never used). Blocks are taken from the top: the highest free block that is no file's first block. A free block that is some file's first block is marked used, as the library did, and the search goes on. Each is chained in the FAT and the last ends it (`0xFFFA`).
- **The entry**: type `0x33` (data), the copy byte (the low byte of the flags), the first block, the name, the date, the size in blocks, and 0 for the header's block. A save of no blocks gets an entry with first block `0xFFFF`, which nothing can load.
- **The date** comes in as the game's clock gives it (year, month, day, hour, minute, second, weekday from Sunday) and is stored in BCD with the weekday from Monday, as the unit counts. It is taken when the save is asked for.
- **Flag bit 31** reads the file back after it is written and compares it with the game's data (`0xFFFFFF10` if it differs, which it cannot here).
- **Loading** checks the file's chain first: every block a user block that does not link to itself, and the last one ending it. Then it reads as many blocks as asked, or the file's size for 0.
- **Deleting** frees the chain if it is whole and clears the entry either way.

The drive's figures (`kr_backup_info`, 56 bytes): the root block's bytes 16 to 47; then 16-bit values: the unit's blocks (256), the user blocks (200), the free ones (twice), the area a game file fits in (128), how many of its first blocks are free, the block size (512), the root's icon number; then the unit's date as a clock (year in 16 bits, month, day, hour, minute, second, weekday from Sunday).

## What is left out

- The library's write retries: it marked a block that would not write as unusable and took another. A write here cannot fail; if the unit's file cannot be written, that is reported once and the game sees the block written, as on the bus.
- Saving a game file (type `0xCC`, laid out from block 0) and the calls Demolition never made.

## Checking it

`tests/test_backup.c` runs the library on the Maple model's units without a disc, through every result above. `KR_LOG_BACKUP=1` prints each finished operation:

```text
backup: drive 0 size -> 0000000f
backup: drive 0 mount -> 00000000
backup: drive 0 save SWDEMOLI.TIO 6 blocks -> 00000000
```

OpenDemolition's `tools/check_saves.py --native` runs its two starts on a build with the replacement: the save is made and loaded, nothing about storage goes over the bus, and the unit is the baseline's, byte for byte.

With no unit plugged in, a build with the replacement is still not the baseline number for number. The library's start-up took 126,345 cycles and its service 183 a frame; the replacement takes none. Demolition's 21 reference cases reach the same places with the same music, levels, resources and driving; what moves is counts tied to time. In 20 cases a function the intro movies poll (`0x8C0D0CE6`) is called twice more, with 3,600 more store-queue writes; in four, what is drawn differs a little, and in three of those a few frames more or fewer are drawn by the end of the run. Charging the same cycles at the same two places did not make them match either. So the comparison that holds is the unit's.
