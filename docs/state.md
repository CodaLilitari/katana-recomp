# Save states and safe points

The [standalone port](standalone.md#two-ways-to-resume) has its own file version and explicit C resume points. Its disk-only presentation data stays out of the rollback ring. The translated continuation rules below apply to programs with generated code.

A save state is the whole machine at one moment, written so that a run can go back to it, in the same process or in another one, and go on exactly as it went. Online play needs this: lockstep play checks that both machines agree on it every frame, and rollback goes back to it. It is also a feature in its own right. The code is [`kr_state.h`](../runtime/include/kr/kr_state.h) and [`kr_state.c`](../runtime/src/kr_state.c); the test is [`tests/test_state.c`](../tests/test_state.c).

## Safe points

Recompiled code runs on the host's stack: a guest function is a C function, and a guest call is a C call. A snapshot taken in the middle of that would need the C frames too, and those cannot be saved. But generated code keeps every guest register in `kr_ctx` and nothing of the guest's in its own C frames across a call, and the runtime already uses that. After an interrupt handler returns, `kr_rte` sets `c->resume` to where the guest goes on; every generated frame returns as soon as it sees `c->resume` set; and the outermost `kr_call` goes on from there through the generated continuation of that address, the guest's own return addresses carrying it back up ([architecture.md](architecture.md), `tests/test_resume.c`).

A **safe point** is that moment in the outermost `kr_call`: nothing generated is on the host's stack, and the guest is wholly its context, its memories and its devices. With safe points on (`kr_safe_points`), the runtime makes one after each vertical blank:

- The vertical blank asks for one. The first event after it at a poll that a continuation resumes exactly (a loop's back edge, `KR_POLL_AT`, or where an interrupt returns) gives it, if only the outermost `kr_call` is open: not inside an interrupt handler, and not inside a native library's call into the game (`kr_lib_call`). While either of these runs, `kr_safe_point_held` is not 0.
- A function's entry is not such a poll unless the function also loops back to it: resuming there would run `KR_ENTER` again and charge its 24 cycles twice. The runtime waits for the next event. Events come at least once a scan line (`kr_dev.c` keeps the timers fresh), so the safe point is rarely more than a line after the blank.
- Going on from a forced safe point is exactly what the poll would have done next (`goto` the back edge's label), so **turning safe points on does not change a run.** `test_state.c` checks this on synthetic code, and on a game the whole trace log stays the same, byte for byte (OpenDemolition's [state.md](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/state.md)).

The function given to `kr_safe_points` runs at each safe point and may save, load or take a fingerprint. Loading there replaces the context, so the outermost `kr_call` goes on from the loaded `c->resume`.

### C that waits

A game's own routine rewritten in C ([port.md](port.md)) does keep something on the host's stack: its variables, and where it is. If frames go by while it runs, as in a menu or while it waits for the disc, they have no safe point by the rules above. So a front end calls `kr_stack_register_state()` and starts the game with `kr_run` instead of `kr_call`. **Then the game has a stack for itself** ([`kr_stack.c`](../runtime/src/kr_stack.c), 8 MB of which only what is touched takes memory), and a safe point can also be:

- where a routine in C is, at any poll of its own, whether an interrupt came there or not;
- where generated code is that C has called, by the same rules as above up to that call.

At a safe point the game's stack is left as it is, and the function given to `kr_safe_points` runs on the host's own one. A [rewind checkpoint](#rewinding) keeps a copy of what is on the game's stack, a few kilobytes, and a rewind puts it back at the same addresses. So the game goes on in the middle of the same calls. On a front end's side nothing changes: its hooks for a frame, a render and a frame read back run on the host's stack too (`kr_on_host_stack`), since a graphics driver may not like another one.

- **There is no snapshot there, but soon after.** It can be loaded by another build or another run, where the same functions are at other addresses. `kr_state_save` writes nothing while C waits that is still needed. So front ends use `kr_state_save_soon`, which makes one at the next moment at which the recompiled code could go on alone: when another routine in C is entered, or where the C that waits [says so itself](port.md#saving-the-game-while-c-runs). In a game whose menus and matches have such places that is within a frame or two. Only while it loads something it can take until that is done. A snapshot from elsewhere can be loaded at any time: the calls that were going on are left behind.
- **Pages that C holds.** Checkpoints copy only pages marked as written, and `EDIT` in `kr_port.h` marks a page when C asks for its address, which may be long before it writes there. So the runtime notes which pages the routines now running were given, and which routine has each (`kr_port_held`). Those count as written again after each checkpoint and each rewind, until that routine returns. A main loop never returns. It has been given nearly all there is before the first match begins, and every checkpoint copied that: 1,954 pages of Demolition's memory. So it says at the start of each turn that it is done with what it has (`LET_GO`, or `CAN_SAVE`).
- **Which processors.** x86-64 and AArch64, on Linux, macOS and Windows (there only x86-64). Elsewhere, and under the address sanitizer, which keeps notes of its own about every stack, the game runs on the host's stack as before, and frames that go by in C have no safe point. Rollback gets over some of those by going back further.

## What a snapshot holds

The state is made of parts, each registered by the module that owns it with `kr_state_block` (bytes copied as they are) or `kr_state_part` (code that saves and loads itself, for a size that changes or a pointer to leave out). **GAME** parts are what the game can observe; **HOST** parts are restored too, so that a front end goes on smoothly, but are not what a fingerprint of the game covers.

| Module | GAME | HOST |
| --- | --- | --- |
| `kr_core.c` | the context; main RAM; video RAM; sound RAM; the operand cache; Holly's registers; area 0 and the on-chip registers (their non-zero 4 KB pages); the code copies found so far (by function address) | |
| `kr_dev.c` | the clock and the next event; vertical blank in and out; render done; the timer unit's last update and fractions; the tile accelerator's list state; the YUV converter | the parameter being put together for a front end; the video memory a front end watches |
| `kr_aica.c`, `kr_voice.c`, `kr_mixer.c` | the sound driver's request ring (not its pointer to sound RAM), and where its voices are | the mixer's voices and how far it has mixed |
| `kr_disc.c` | the drive's request, the next request number, sector modes, the audio play state | how far the mixer has read an audio track, and its repeats |
| `kr_maple.c` | what the controllers are doing | how far a controller script has got |
| `runtime/lib` | the file library and the save library, once a front end calls `kr_files_register_state` and `kr_backup_register_state` | |

Memory units are outside the console, as a real one is: a save state leaves what is on them as it is.

A snapshot is `KRSTATE1`, a version, the number of parts, then the context (`cpu`) and every part in the order of their names, each with its name, flags and size. The order does not depend on the order modules registered in. `kr_state_load` checks every part first (name, size, and for a part with code whether it can take what it is given) and changes nothing unless all of them fit; it also refuses a snapshot with no `c->resume`, which cannot be of a safe point. A snapshot of a game is about 27 MB, nearly all of it main and video RAM.

### Fingerprints

`kr_state_hash(c, KR_STATE_GAME)` is a 64-bit fingerprint of the context and the GAME parts, in four interleaved multiply-and-shift lanes so that hashing 26 MB a frame costs a few milliseconds. Words are read in the host's order, which is little-endian on every host this runs on.

**One thing is not the same on every host, and does not count.** 0/0, and whatever else has no result, is `FFC00000` on x86 and `7FC00000` on ARM: a number that is none, with a sign and without. A game that keeps one in memory would seem to go another way on an Apple chip than on a PC, and an online match between them would end. No arithmetic tells the two apart, so in a fingerprint they are the same. That costs a millisecond or two. A player from before that has other fingerprints, so a player with a port in C [refuses it](online.md#how-it-works) (`KR_SAFE_POINT_RULES` 3).

### What a routine may read

`kr_state_hash_live` takes the same fingerprint as a routine is entered, without what no routine can read then: the registers it need not keep, what the last interrupt left in its own, and 32 KB of stack below the stack pointer. Two builds that compute the same with other code in between, such as a [port](port.md) and the recompiled game, agree on it. Other parts of main memory can be left out by offset.

## The headless runner

| Variable | Does |
| --- | --- |
| `KR_STATE_HASHES=FILE` | a line at every safe point: its number, the virtual cycle, the GAME fingerprint and the HOST one |
| `KR_STATE_SAVE=N:FILE` | write a snapshot at safe point N, or as soon after it as [C that waits](#c-that-waits) lets it |
| `KR_STATE_LOAD=FILE` | load one at the first safe point, and go on from there |
| `KR_STATE_TEST=N:M` | save at N, or as soon after it, run to M, load, run to M again, and compare every safe point's two fingerprints between the passes; then stop, with status 1 at the first difference |
| `KR_STATE_STOP=M` | stop at safe point M |
| `KR_STATE_REWIND=E:B` | a [rewind checkpoint](#rewinding) at every safe point, and at every Eth one reached for the first time, back B and on again: each safe point gone through again must give the fingerprints it gave the first time (status 1 at the first that does not). At the end it says at how many of them [C waited](#c-that-waits). |
| `KR_STATE_VERIFY_PAGES=1` | with `KR_STATE_REWIND`, compare every page not marked as written at each checkpoint: a page found changed is a writer that does not mark, and fails the run |

The number of a safe point is itself part of the state (the runner's HOST block), so the lines of a run that loaded a snapshot carry on from the run that saved it, and two files can be compared line by line.

### When two fingerprints differ

`tools/state_diff.py FIRST SECOND` compares two snapshots part by part and says which parts differ, by how many bytes and where: main, video and sound RAM as guest addresses, grouped into runs, and the context register by register. Save a snapshot at the first safe point whose fingerprints differ, on both sides, and compare them. It exits with 0 for the same, 1 for different, 2 for two snapshots that do not have the same parts.

## The play build

[`kr_play.c`](../runtime/play/kr_play.c) takes a safe point every frame and does there what it was asked: F5 saves `FOLDER/quick.state` (`--states`, default `states`), F9 loads it back, `--load-state FILE` loads one at the first safe point and `--save-state N:FILE` writes one at safe point N. If [C waits](#c-that-waits) at that moment, F5 and `--save-state` save as soon as they can, and after half a second the title bar says so. A file is written beside its place and renamed over it, so a state is replaced whole or not at all. `KR_STATE_HASHES` works as in the headless runner. F5 and F9 are the window's own keys, so a bindings file cannot take them ([input.md](input.md)).

What the front end adds to the state:

- **The lists sent for the next render** (`kr_scene_state_save`, from the renderer's recorder): at a safe point the game is often part-way through the next frame's lists, and without them the first frame after a load would be drawn from the lists of the run left behind. Each of the four recordings is kept with its parameters, segments and layouts; the region array is read from video memory again at every render.
- **What drew each frame the game may read back** ([play.md](play.md#the-gpu-renderer)): the digest of its lists and the registers, so that a frame read back after a load is drawn again as it would have been. If it came in parts, that is there for the part before the last one too; if none did, the state is as it was before December 2026, and older builds can load it. With them, `kr_dev.c`'s record of the video memory a front end watches and the parameter it is being sent.
- The two PowerVR registers the renderer keeps (punch-through alpha reference, half-pixel offset).

All of these are GAME parts: what the game reads back is drawn from them. The front end's counters of frames, render requests and safe points are HOST parts, so that `--shot` and `--frames` count the same after a load.

After a load the sound queued for the device is dropped (it is sound of the run left behind), and the pace is taken from that moment. The texture cache needs nothing: it checks every texture against video memory at each render.

## Rewinding

Rollback ([online.md](online.md#rollback)) goes back a few frames whenever a guess about another player's controller turns out wrong, so it needs a checkpoint every frame, and a snapshot of the whole machine is some 29 MB. A checkpoint copies only what changed. Measured on Demolition's play build while it drove in the Desert, frame after frame: 650 KB of main RAM in 4 KB pages (at most 800 KB), 5 KB of sound memory, no video memory at all, and every small part; the renderer's recorded lists (2.2 MB, rewritten every frame) are most of the rest.

**Pages written.** Main, video and sound memory are registered with `kr_state_block_pages`: besides the bytes, a byte per 4 KB page that every store to the page sets. For main RAM that is the generated code's stores, in `kr.h`'s write functions (`kr_ram_pages`); then the runtime where it copies into memory itself: a disc read into RAM, the tile accelerator's texture path and YUV converter, a slow-path store to video or sound memory, the sound driver's interface, and a frame read back (`kr_ram_written`, `kr_vram_written`, `kr_sound_ram_written`). The marks cost no time that could be measured: on the same machine a headless build with them ran the `desert` case in 7.5 to 7.8 s, and one from before them (322468c) in 7.6 to 8.3 s.

**The ring.** `kr_state_ring(depth)` keeps the newest checkpoints from then on. Besides the live state it holds a shadow of each block with pages, its bytes at the newest checkpoint, and for each checkpoint the context, every part without pages (as a snapshot would hold it), and, once the next is taken, the pages written in between as they were at this one. `kr_state_checkpoint(c, id)` at a safe point compares each marked page with its shadow: a page that changed goes into the last checkpoint's undo pages and the shadow takes its new bytes. `kr_state_rewind(c, id)` puts back the pages written since the newest checkpoint from the shadow, then each checkpoint's undo pages, newest first, down to the one asked for, then that checkpoint's other parts, and drops the newer ones. The first checkpoint takes the shadows whole, so what was written before it (a boot image read in, a snapshot loaded) needs no mark; loading a snapshot or registering a part starts the ring again.

### Parts that keep themselves

A part whose bytes are many and mostly the same from one checkpoint to the next can give a checkpoint something that stands for them instead (`kr_state_part_keep`, for a part registered with `kr_state_part`). `keep` writes a few bytes and holds on to what they refer to, `back` puts the part back to them, and `drop` says that a checkpoint with them is gone: overwritten by a newer one, rewound past, or let go with the ring. Snapshots and fingerprints still use `save` and `load`, so files and comparisons are as they were.

The renderer's two large parts do this (`kr_scene.c`, `kr_gl.c`):

- **The recorded lists.** A recording's parameters are only ever added to, so a checkpoint keeps where they are and how many there were. A new recording takes a buffer that no recording has and no checkpoint refers to. Going back to a checkpoint drops the later ones, so whatever is then written over belonged to none that is left. A ring of twelve comes to some fifteen buffers, of which a frame fills about 1.5 MB each.
- **What drew each frame the game may read back.** Its digest of the lists is worked out only when something asks: the game reading that frame, a snapshot or a fingerprint. Until then the lists it is to be made from are held the same way.

**What a checkpoint costs.** On Demolition's play build, driving in the Desert, 0.72 ms a frame in the cloud workspace this was first written in: 0.19 ms for the pages, 0.53 ms for the other parts, 0.46 of it the renderer's lists, copied whole. With the lists kept by reference (21 December) 0.17 ms, where the build before took 0.53 in turn with it, and a rewind 0.6 ms instead of 1.4. The first version of all took 4.3 ms there and 3.9 ms on Andrei's PC: it saved the lists word by word, and looked through all 18 MB of the sparse parts (area 0 and the on-chip registers) for pages that were not zero. Now every pointer into those parts is handed out by `backing()` or `kr_p4_ptr()`, which note the page as touched, and only touched pages are looked at; the same bytes come out.

**Missing marks.** A writer that changes memory without marking it would leave the shadow wrong, and a rewind would put back the wrong bytes. `kr_state_verify_pages(1)` compares every unmarked page at each checkpoint, which takes a full copy's time: a page found changed is reported with its offset and counted (`kr_state_unmarked`), and kept as if marked. The sparse parts are scanned whole too, for a page not zero that was never touched. The headless runner's `KR_STATE_VERIFY_PAGES=1` fails a run that finds either.

## Aside

`kr_state_aside(c, fn, user)` calls a function and then leaves the game as it was before: the three memories, all other parts and the context. A native game can draw a picture a second time with it, for a window that shows [more than the game's own](play.md#the-pictures-shape). Its routines write to memory all over the place while they draw, they count and sort and remember, and none of that may be felt later: not by the game, not in a snapshot, and not by another player whose window has another shape.

- **Memory.** Whoever writes to one of the three memories marks the page ([above](#rewinding)). The mark comes before the write, and aside the page is copied first (`KR_WRITES_PAGE` in [`kr.h`](../runtime/include/kr/kr.h)). At the end these pages come back, with their marks. A store costs one comparison more.
- **The other parts** are copied before and come back after, the way a rewind checkpoint has them. The renderer's lists are left out (`KR_STATE_NOT_ASIDE`), because what is drawn aside is recorded elsewhere. So are parts with code that are only for rewinding, as they stand for something of the host's, but not blocks of that kind.
- **Time goes by in it.** Blanks come and a picture gets done, as the game's own routine hears, so whoever waits for these goes on. But nobody else hears of them. The window shows nothing, there is no safe point, no sound is mixed, and what is stored to a memory unit stays out of its file. Then it is as early as before.
- **`kr_aside`** says whether something is being done aside, for code that draws more then. In a recompiled build it is always 0 and `kr_state_aside` returns 0 without calling anything, since generated code marks a page only after it has written to it.

On OpenDemolition a picture of a match writes to some 150 pages, and there are 38 KB of other parts. Copying both there and back takes 35 microseconds, of 0.8 milliseconds for the whole picture (29 December 2026, a cloud workspace).

`kr_state_verify_pages(1)` also compares everything after each time, and counts what is not as before. The headless runner does it with `KR_PICTURE_BESIDE=107 KR_STATE_VERIFY_PAGES=1`: it draws aside as for a window of 16:9, and fails if anything is left of that.

## Checks

`tests/test_state.c` (in `tools/test_runtime.py`) builds synthetic generated functions with their continuation tables and checks:

- that a snapshot comes back whole, a part with code at the size it had; that a snapshot cut short, with something after it, with another number of parts, another name, or a part that refuses it changes nothing at all; and that one with no `c->resume` is refused;
- that a HOST part changes only the HOST fingerprint, and a GAME part or the context only the GAME one;
- that a loop run with safe points ends with the same registers and the same cycle count as without, with one safe point per vertical blank, each within two lines after the blank;
- that a run rewound from its seventh safe point to its third goes on to the same seventh and the same end;
- that no safe point falls inside a second `kr_call`, or at a function's entry, and that with vertical blank delivered through a handler the safe point is where the handler returns to, with `SR.BL` clear.

Five deliberate faults in `kr_state.c` (no call-depth test, no continuation test, applying blocks before every part was checked, accepting a snapshot without `c->resume`, safe points due before they were turned on) each fail it.

For rewinding it checks that three checkpoints, with main, video and sound memory, a block, a part with code and the context changed between them and after the newest, come back exactly at the second and the first, again at the first, and give the first's fingerprints; that an id not kept is refused and changes nothing, that ids must rise and a checkpoint needs a safe point, and that a ring of four keeps the newest four; that a page written past the write functions is reported when pages are checked, and still put back; that loading a snapshot or registering a part drops what is kept; and that a loop writing all three memories, rewound three times (by 3, 6 and 3 safe points) through checkpoints, goes through the 12 safe points again with the same fingerprints, marks every page it writes, and ends as a run without rewinds. Seven deliberate faults each fail it: no mark in the 32-bit store, none in the slow path, the pages written since the newest checkpoint left as they are, undo pages applied oldest first, no undo pages kept, the other parts not put back, and the newer checkpoints kept after a rewind. It passes under AddressSanitizer and UndefinedBehaviorSanitizer.

A part that keeps itself is told of every checkpoint that goes, by whichever way it goes, once each, and nothing is held at the end; a snapshot and a fingerprint are as if it did not.

`tests/test_aside.c` writes aside to all three memories in every way there is, to the operand cache, the store queues, a voice, registers and parts of all kinds, and finds everything as it was, marks included, also for the checkpoints around it. A game that does something aside in each of 60 frames, waiting three blanks and drawing, ends at the same cycle with the same fingerprint, the same sound sample for sample, 60 pictures shown and 60 safe points. A memory unit that is written to aside has the same bytes afterwards, and so has its file. And the check itself finds what is not put back. Some thirty deliberate faults in the runtime each make it fail.

`tools/test_play.py` also has the Afterglow scene read its frame back, at `--scale 1` and `--scale 3`: both times video memory holds exactly the committed CPU preview, in the frame buffer's 0555 format.

`tests/test_scene.c` saves the recorder with two recordings, sends a new list, loads, and finds the two again, the same bytes when saved again; a state cut short, with a buffer that does not exist, more parameters than there are or a parameter in a sixth list is refused and changes nothing. In 20,000 random turns it sends lists, takes checkpoints by reference and goes back to them, and each time the recorder saves the same bytes as it did at that checkpoint. `tools/test_play.py` checks the play build's keys and options on the [Afterglow scene](preview.md#try-it-without-a-disc), whose loop is written as generated code is so that it has safe points: F9 with nothing saved, F5 and F9 in one run, `--save-state` in that run and `--load-state` in a second process, every safe point that comes twice with the same fingerprints both times, and a state cut short refused.

## Not yet

- **Other hosts.** On Demolition a play build on Linux (GCC, Mesa's software renderer) and on Windows (MinGW, an NVIDIA card) gave the same fingerprints at every frame from power-on, and the same state file byte for byte, once a frame read back was drawn on the CPU instead of taken from the GPU (OpenDemolition's [state.md](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/state.md#linux-and-windows)). On 29 December the headless player that Clang had built for ARM64 did so as well, under QEMU, once [0/0 counted as the same](#fingerprints) ([its runs](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/native.md#the-processor-of-an-apple-chip)). Not yet compared: a real Mac or phone, and a whole match with four players.
- **Cost.** A snapshot copies some 29 MB, a rewind checkpoint about 700 KB a frame on Demolition, nearly all of it main RAM.
