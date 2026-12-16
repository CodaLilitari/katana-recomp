# Save states and safe points

A save state is the whole machine at one moment, written so that a run can go back to it, in the same process or in another one, and go on exactly as it went. Online play needs this: lockstep play checks that both machines agree on it every frame, and rollback goes back to it. It is also a feature in its own right. The code is [`kr_state.h`](../runtime/include/kr/kr_state.h) and [`kr_state.c`](../runtime/src/kr_state.c); the test is [`tests/test_state.c`](../tests/test_state.c).

## Safe points

Recompiled code runs on the host's stack: a guest function is a C function, and a guest call is a C call. A snapshot taken in the middle of that would need the C frames too, and those cannot be saved. But generated code keeps every guest register in `kr_ctx` and nothing of the guest's in its own C frames across a call, and the runtime already uses that. After an interrupt handler returns, `kr_rte` sets `c->resume` to where the guest goes on; every generated frame returns as soon as it sees `c->resume` set; and the outermost `kr_call` goes on from there through the generated continuation of that address, the guest's own return addresses carrying it back up ([architecture.md](architecture.md), `tests/test_resume.c`).

A **safe point** is that moment in the outermost `kr_call`: nothing generated is on the host's stack, and the guest is wholly its context, its memories and its devices. With safe points on (`kr_safe_points`), the runtime makes one after each vertical blank:

- The vertical blank asks for one. The first event after it at a poll that a continuation resumes exactly (a loop's back edge, `KR_POLL_AT`, or where an interrupt returns) gives it, if only the outermost `kr_call` is open: not inside an interrupt handler, and not inside a native library's call into the game (`kr_lib_call`).
- A function's entry is not such a poll unless the function also loops back to it: resuming there would run `KR_ENTER` again and charge its 24 cycles twice. The runtime waits for the next event. Events come at least once a scan line (`kr_dev.c` keeps the timers fresh), so the safe point is rarely more than a line after the blank.
- Going on from a forced safe point is exactly what the poll would have done next (`goto` the back edge's label), so **turning safe points on does not change a run.** `test_state.c` checks this on synthetic code, and on a game the whole trace log stays the same, byte for byte (OpenDemolition's [state.md](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/state.md)).

The function given to `kr_safe_points` runs at each safe point and may save, load or take a fingerprint. Loading there replaces the context, so the outermost `kr_call` goes on from the loaded `c->resume`.

## What a snapshot holds

The state is made of parts, each registered by the module that owns it with `kr_state_block` (bytes copied as they are) or `kr_state_part` (code that saves and loads itself, for a size that changes or a pointer to leave out). **GAME** parts are what the game can observe; **HOST** parts are restored too, so that a front end goes on smoothly, but are not what a fingerprint of the game covers.

| Module | GAME | HOST |
| --- | --- | --- |
| `kr_core.c` | the context; main RAM; video RAM; sound RAM; the operand cache; Holly's registers; area 0 and the on-chip registers (their non-zero 4 KB pages); the code copies found so far (by function address) | |
| `kr_dev.c` | the clock and the next event; vertical blank in and out; render done; the timer unit's last update and fractions; the tile accelerator's list state; the YUV converter | the parameter being put together for a front end; the video memory a front end watches |
| `kr_aica.c`, `kr_mixer.c` | the sound driver's request ring and channels (not its pointer to sound RAM) | the mixer's voices and how far it has mixed |
| `kr_disc.c` | the drive's request, the next request number, sector modes, the audio play state | how far the mixer has read an audio track, and its repeats |
| `kr_maple.c` | what the controllers are doing | how far a controller script has got |
| `runtime/lib` | the file library and the save library, once a front end calls `kr_files_register_state` and `kr_backup_register_state` | |

Memory units are outside the console, as a real one is: a save state leaves what is on them as it is.

A snapshot is `KRSTATE1`, a version, the number of parts, then the context (`cpu`) and every part in the order of their names, each with its name, flags and size. The order does not depend on the order modules registered in. `kr_state_load` checks every part first (name, size, and for a part with code whether it can take what it is given) and changes nothing unless all of them fit; it also refuses a snapshot with no `c->resume`, which cannot be of a safe point. A snapshot of a game is about 27 MB, nearly all of it main and video RAM.

`kr_state_hash(c, KR_STATE_GAME)` is a 64-bit fingerprint of the context and the GAME parts, in four interleaved multiply-and-shift lanes so that hashing 26 MB a frame costs a few milliseconds. Words are read in the host's order, which is little-endian on every host this runs on.

## The headless runner

| Variable | Does |
| --- | --- |
| `KR_STATE_HASHES=FILE` | a line at every safe point: its number, the virtual cycle, the GAME fingerprint and the HOST one |
| `KR_STATE_SAVE=N:FILE` | write a snapshot at safe point N |
| `KR_STATE_LOAD=FILE` | load one at the first safe point, and go on from there |
| `KR_STATE_TEST=N:M` | save at N, run to M, load, run to M again, and compare every safe point's two fingerprints between the passes; then stop, with status 1 at the first difference |
| `KR_STATE_STOP=M` | stop at safe point M |

The number of a safe point is itself part of the state (the runner's HOST block), so the lines of a run that loaded a snapshot carry on from the run that saved it, and two files can be compared line by line.

### When two fingerprints differ

`tools/state_diff.py FIRST SECOND` compares two snapshots part by part and says which parts differ, by how many bytes and where: main, video and sound RAM as guest addresses, grouped into runs, and the context register by register. Save a snapshot at the first safe point whose fingerprints differ, on both sides, and compare them. It exits with 0 for the same, 1 for different, 2 for two snapshots that do not have the same parts.

## The play build

[`kr_play.c`](../runtime/play/kr_play.c) takes a safe point every frame and does there what it was asked: F5 saves `FOLDER/quick.state` (`--states`, default `states`), F9 loads it back, `--load-state FILE` loads one at the first safe point and `--save-state N:FILE` writes one at safe point N. A file is written beside its place and renamed over it, so a state is replaced whole or not at all. `KR_STATE_HASHES` works as in the headless runner. F5 and F9 are the window's own keys, so a bindings file cannot take them ([input.md](input.md)).

What the front end adds to the state:

- **The lists sent for the next render** (`kr_scene_state_save`, from the renderer's recorder): at a safe point the game is often part-way through the next frame's lists, and without them the first frame after a load would be drawn from the lists of the run left behind. Each of the four recordings is kept with its parameters, segments and layouts; the region array is read from video memory again at every render.
- **What drew each frame the game may read back** ([play.md](play.md#the-gpu-renderer)): the digest of its lists and the registers, so that a frame read back after a load is drawn again as it would have been. With them, `kr_dev.c`'s record of the video memory a front end watches and the parameter it is being sent.
- The two PowerVR registers the renderer keeps (punch-through alpha reference, half-pixel offset).

All of these are GAME parts: what the game reads back is drawn from them. The front end's counters of frames, render requests and safe points are HOST parts, so that `--shot` and `--frames` count the same after a load.

After a load the sound queued for the device is dropped (it is sound of the run left behind), and the pace is taken from that moment. The texture cache needs nothing: it checks every texture against video memory at each render.

## Checks

`tests/test_state.c` (in `tools/test_runtime.py`) builds synthetic generated functions with their continuation tables and checks:

- that a snapshot comes back whole, a part with code at the size it had; that a snapshot cut short, with something after it, with another number of parts, another name, or a part that refuses it changes nothing at all; and that one with no `c->resume` is refused;
- that a HOST part changes only the HOST fingerprint, and a GAME part or the context only the GAME one;
- that a loop run with safe points ends with the same registers and the same cycle count as without, with one safe point per vertical blank, each within two lines after the blank;
- that a run rewound from its seventh safe point to its third goes on to the same seventh and the same end;
- that no safe point falls inside a second `kr_call`, or at a function's entry, and that with vertical blank delivered through a handler the safe point is where the handler returns to, with `SR.BL` clear.

Five deliberate faults in `kr_state.c` (no call-depth test, no continuation test, applying blocks before every part was checked, accepting a snapshot without `c->resume`, safe points due before they were turned on) each fail it.

`tools/test_play.py` also has the Afterglow scene read its frame back, at `--scale 1` and `--scale 3`: both times video memory holds exactly the committed CPU preview, in the frame buffer's 0555 format.

`tests/test_scene.c` saves the recorder with two recordings, sends a new list, loads, and finds the two again, the same bytes when saved again; a state cut short, with a buffer that does not exist, more parameters than there are or a parameter in a sixth list is refused and changes nothing. `tools/test_play.py` checks the play build's keys and options on the [Afterglow scene](preview.md#try-it-without-a-disc), whose loop is written as generated code is so that it has safe points: F9 with nothing saved, F5 and F9 in one run, `--save-state` in that run and `--load-state` in a second process, every safe point that comes twice with the same fingerprints both times, and a state cut short refused.

## Not yet

- **Other hosts.** On Demolition a play build on Linux (GCC, Mesa's software renderer) and on Windows (MinGW, an NVIDIA card) gave the same fingerprints at every frame from power-on, and the same state file byte for byte, once a frame read back was drawn on the CPU instead of taken from the GPU (OpenDemolition's [state.md](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/state.md#linux-and-windows)). Not yet compared: macOS, ARM, Clang builds of the play program, and a whole match with four players.
- **Cost.** A snapshot copies 27 MB. Rollback takes one every frame; it should copy only what changed.
