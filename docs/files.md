# The native file library

[`runtime/lib/kr_files.c`](../runtime/lib/kr_files.c) replaces the file system library a Dreamcast game was linked with: directories, files and reads from the disc, and play, pause and resume for the disc's music. It is the first library family with a native replacement, and the pattern for the rest: **the replacement stands at the functions the game calls, and is checked against the library it replaces call by call.**

It was written from one game, Star Wars: Demolition, by logging that game's calls and reading the library in its executable. No SDK header, manual or source was used, and the function names here describe what each does; they are not the library's. [OpenDemolition's notes](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/files.md) have the reading and the evidence. Another game linked with the same library should need only its own table of addresses; a different version of the library may differ, and the check below is how to find out.

## What a game supplies

| File | What it is |
| --- | --- |
| A replacement table | `address,function` rows for [`recompile.py --overrides`](headless.md#build-and-run-options): which `kr_files_*` function stands at which address of this executable |
| A C file | The few things that are the game's own: its start-up function calls `kr_files_start` and registers `kr_files_frame` with the game's system library as the library did. Pass it with `--native FILE.c` to `headless.py` or `play.py`; it is compiled with the runtime |

[`kr/kr_files.h`](../runtime/include/kr/kr_files.h) lists the functions with their arguments. [`kr/kr_lib.h`](../runtime/include/kr/kr_lib.h) has what a replacement needs to call a function of the game and to copy out a string.

## What it keeps, and where

- **A file is the record the library kept**: 84 bytes in the work area the game handed over at start-up, with the same fields in the same places (first sector, size, position, bytes transferred, state, error, the open flag). Code of the game or of another library that looks at a record finds what it would have found.
- **A directory is in the game's own buffer**, entry for entry as the library filled it: sector, size, flags, a hash of the name, the name. Opening a file by name searches that buffer.
- **The drive's own record** shows the last sector the library read for itself, since the library read the volume and directories through it.
- **What a function left in R0 without meaning it as a result** is left there too. A caller was found that tests what closing a file leaves.
- Its own state is small: the work area's address, the current directory's buffer, and which record has a request outstanding.

Sectors come from the track files through [`kr/kr_disc.h`](../runtime/include/kr/kr_disc.h), and the music is the [mixer's disc input](aica.md). No drive command is sent, so the [GD-ROM calls](gdrom.md) go unused in a build that has it.

## Time

A replacement takes no virtual time. **A request is carried out when it is made and reported finished when the library is next served**: by `kr_files_frame` once a frame, by `kr_files_serve`, or by a wait for it. Until then nothing else can be asked of the drive: a read returns 0 and a play, pause or poll of the music returns −13. That is how the library behaved over a drive that answers at once, so a game steps through its loads on the same frames.

It is not the same as running the library, though. The library's own code took time, and a game can be sensitive to that: Demolition's movie player reads more when its decoder has had more time. Expect a build with the replacement to differ from the baseline by a frame here and there. Scripts that [wait for the game](maple.md#waiting-for-the-game) keep input lined up; a game that seeds its random numbers from the clock at start-up needs that seed pinned as well. **Instant reads.** `kr_files_instant(1)`, called before the game starts the library, finishes a read when it is asked for, whatever else is outstanding. Requests to the drive itself (play, pause, a poll of the music) keep the library's timing: Demolition's music code was tried with those instant too, and it then never pauses or restarts a track. With instant reads a game reaches its screens sooner and, if it draws random numbers every frame, draws different ones from then on.

## Checking it against the game's library

```c
void f_8c0292b4(kr_ctx *c);                       /* the game's own function, as recompiled */
void check_read(kr_ctx *c) { kr_files_check(c, f_8c0292b4, kr_files_read, "kr_files_read"); }
```

`kr_files_check` runs the original, then the replacement with the same arguments in a second copy of main memory, and compares what each left: R0, every file record field by field, and what that function writes (a directory buffer, the sectors read, the answer to a poll of the music). The game goes on from the original's answers, so the run is cycle for cycle what it was without the check. The first 40 differences are printed, and the runner ends with `files check: N calls compared, M differences`.

A game builds a second replacement table for this, with every replaced address wrapped as above. Two rules for the wrappers:

- **Let the library's calls to itself through unchecked.** The replacement does its own directory reads inside one call; the library made several calls to its own functions for them. Tell them by the return address.
- **Check calls made in interrupts like any other.** A movie player reads from a per-frame callback. The second copy of memory is kept in step by every call, whoever makes it.

For Demolition this compared 436,461,846 calls over 21 scripted runs and found no difference, after it had found three things the reading had missed. Deliberate faults in the replacement are reported in the thousands.

## Tests

`tests/test_files.c` (in `tools/test_runtime.py`) runs the library against a small ISO 9660 image it writes itself, including the functions no game has been seen to call, and runs the checker against stand-in originals. It fails for 61 of 61 deliberate faults tried in the library and the checker. `test_runtime.py` also builds a program with a replaced subroutine through `headless.py --overrides --native`.

## What is not done or not known

- **Failures.** A read the disc cannot supply sets state 5 and error −1 and calls the game's error functions. The library's own error values depend on what the drive reported, and none has been seen.
- **A read asked for while another request is outstanding** follows the library's code (it returns 0), but no game has been seen to do it.
- **The transfer-mode word** of a record (offset 78) and the library's request numbers (offset 60) are not kept; the second is only zero or not zero.
- **An option structure** of the library that shifts track numbers is ignored.
- **Other versions of the library**, and the CRI file layer some games use on top of it, which is left as the game's own code.
- **Loose files or mods** in place of files on the disc, which is what the boundary at "open by name" is for.
