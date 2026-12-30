# Headless builds

For a [standalone C program](standalone.md), supply `--standalone` and the port’s manifest instead of the boot executable. Set `KR_DISC` for the resulting program or pass `--disc` to the builder when running immediately.

Use your own boot executable and keep the generated C, executable, disc tracks and logs local. The runner uses Python 3.10+ with the standard library and a C11 compiler. GCC and Clang use the same command line. On Windows, use the LLVM `clang.exe` driver with the Windows SDK and MSVC build tools installed.

## Check the toolchain without a disc

From the Katana checkout, run `python -B tools/test_runtime.py`. Supply
`--cc gcc` or a full compiler path if needed. The final check writes
a 38-byte SH-4 program in a temporary directory, recompiles it at
`0x8C012000`, and builds one function per C translation unit. The test
links the real dispatch table and runtime and runs to a cycle target.

The program in [check_toolchain](../tools/test_runtime.py) calls one
subroutine at `0x8C012020` in three ways. Each call stores its return
address in PR **before** its delay slot executes. The slot copies PR
into R7 with `STS PR,R7`. If the order is reversed, R7 lags behind by
one call. See sections 9.9, 9.10 and 9.49 of the Renesas
[SH-4 Software Manual](https://www.renesas.com/en/document/mas/sh-4-software-manual).

The runner checks these values on the first four entries to the subroutine.
R4 starts at 3 and increases by 1 in the body and 2 in the return slot.
R5 holds a PC-relative literal. The loop branch slot increments R6 once
per group of three calls.

| Call | Instruction | PR and R7 | R4 | R5 | R6 |
| ---: | --- | --- | ---: | --- | ---: |
| 1 | `BSR` | `0x8C012008` | 3 | `0x12345678` | 0 |
| 2 | `JSR @R1` | `0x8C01200E` | 6 | `0x12345678` | 0 |
| 3 | `BSRF R1` | `0x8C012014` | 9 | `0x12345678` | 0 |
| 4 | `BSR` | `0x8C012008` | 12 | `0x12345678` | 1 |

The expected last line is `SH-4 translation, link and execution test passed`.
The test checks control flow, the literal pool and register effects. It
makes no assertion about physical instruction timing.

### Finding register-relative calls

A `BSRF Rn` destination is the sum of the call address, 4 and Rn,
wrapped to 32 bits. The [scanner](../recomp/sh4/analysis.py) evaluates
the register before the slot, then maps the result to the loaded RAM
segment. It only uses up to 48 instructions of straight-line history.
It stops at a branch and its slot, a trap or a status-register load.
Unknown, odd, out-of-image, undecodable and known data targets remain
unresolved. The generated code still dispatches using the live register.

[RegisterRelativeCalls](../tests/test_sh4_analysis.py) disables the pointer
and gap scans so a second discovery route cannot mask a missed call.
See section 9.10 of the manual linked above.

## Keeping inputs and outputs separate

Use a separate local work directory for each executable or compiler
configuration. Keep the original image, program and any CSV inputs
outside the output directory. The [analysis sequence](../README.md#analyze-a-local-image)
can run without compiling the generated code.

| Command | Reads | Writes |
| --- | --- | --- |
| `sh4scan.py` | Executable | Optional `--json` function list |
| `strxref.py` | Executable | Optional `--names` candidate CSV |
| `hwscan.py` | Executable and optional `--names` CSV | Optional `--tsv` site list |
| `recompile.py` | Executable and optional `--overrides` CSV | `funcs.h`, numbered C files and `dispatch.c` in `--out` |

Supply an even 32-bit `--base`. The image must contain at least two bytes
and fit between that address and the end of the address space. Choose a
positive `--per-file` for recompilation.

For example, to inspect generated sources without invoking a compiler,
start in the Katana root after extracting the boot file.

```sh
python -B tools/recompile.py ../dc-work/boot/1ST_READ.BIN --out ../dc-work/generated
```

These commands **can replace an ordinary existing report or generated
source**. They [check file identity](../recomp/sh4/files.py) before writing
so an output that aliases an input through an existing hard link or
symbolic link is rejected. Recompilation checks all planned names before
writing the header. The [tests](../tests/test_output_paths.py) exercise
collisions with an input, with another output and with a directory. Use
a private work directory that other processes are not modifying during
a run.

Prefer a fresh destination when the function count or chunk size changes.
The standalone recompiler leaves any surplus C files from the previous
run in place. The `headless.py` build helper always uses a fresh directory.

## First build from a game checkout

If your CHD contains FLAC-compressed hunks, see [CHD data tracks](chd.md). Add `--require-cdfl` to `tracks` to stop if the decoder is missing. Otherwise the exporter can substitute zeros for unreadable `cdfl` sectors and records the count in `disc.toc`.

Start at the root of a game checkout that includes the `katana-recomp` submodule. The example assumes a fresh directory named `dc-work` outside **all** Git checkouts. Replace `../dc-work` if that location is unsuitable. The disc tools write files at the named locations, so use new output directories and keep the original image separate.

```sh
python3 -B katana-recomp/tools/dcdisc.py extract "../dc-work/game.chd" "../dc-work/boot" /1ST_READ.BIN
python3 -B katana-recomp/tools/dcdisc.py tracks "../dc-work/game.chd" "../dc-work/tracks"
python3 -B katana-recomp/tools/headless.py "../dc-work/boot/1ST_READ.BIN" --disc "../dc-work/tracks" --scratch "../dc-work/builds"
```

On Windows use `python` or `py -3` in place of `python3`. For example, once the boot file and tracks exist, run this in PowerShell.

```powershell
python -B katana-recomp/tools/headless.py "../dc-work/boot/1ST_READ.BIN" --disc "../dc-work/tracks" --scratch "../dc-work/builds" --cc "C:\Program Files\LLVM\bin\clang.exe"
```

From the toolkit itself use `python3 -B tools/headless.py PATH/1ST_READ.BIN`. On POSIX, `sh tools/headless.sh PATH/1ST_READ.BIN` forwards the same arguments. Without a disc directory the runner only has the boot file, which limits how far startup can proceed.

## Build and run options

- Each invocation creates and prints a fresh `kr-headless-*` directory under `--scratch` or the system temporary directory. The helper checks both the supplied and resolved paths for ancestor `.git` directories and files, including submodules. It never cleans up or reuses a previous build.
- Add `--discard-intermediates` to keep just the executable after building. The compiler still needs room for the generated C, object files and link list. They live in a fresh temporary subdirectory and are removed on normal completion or a handled compiler error. A forced stop can leave files behind. This option never examines older builds. Omit it to keep intermediate files for inspection.
- Use `--build-only` to stop after linking. Run the printed executable directly with the same boot file and optional load address to repeat a test without rebuilding. Set `KR_DISC` to the track directory for a direct run. The helper's external deadline only applies when the helper launches the executable.
- Use `--cc` or `CC` for a single compiler path or command name. The default is `clang` on Windows and `cc` elsewhere. The helper uses up to four compiler jobs. Set `-j 1` for a serial build.
- `--base` sets the address for both recompilation and loading. The default is `0x8C010000`. `--per-file` sets functions per translation unit and `--overrides` takes the same CSV as `tools/recompile.py`; give it more than once for more than one table. `--native FILE.c` (repeatable) compiles a game's own file of native replacements with the runtime; the replacements Katana has are in `runtime/lib` and are always linked ([the file library](files.md)).
- `--translate` builds a runner that [translates the boot file as it starts](translate.md). With `--build-only` it needs none.
- Runtime `KR_*` variables pass through. `--disc` overrides `KR_DISC` and must point to a directory containing `disc.toc`. Relative disc paths are resolved from the invoking directory. The runner itself works in the new build directory.
- The trace build checks `KR_TIMEOUT` in seconds at device events. Its default is 20. Zero disables that check. The helper also enforces an independent run deadline of at least 30 seconds or `KR_TIMEOUT` plus ten seconds, whichever is larger. Use `--run-timeout SECONDS` to choose a different external deadline, including when `KR_TIMEOUT=0`.

The helper forwards ordinary process exit codes. A trace stop or diagnostic timeout returns 3. Check the diagnostic line for the reason. The helper returns 124 if it has to terminate a subprocess on its own deadline. Recompilation and linking each have 90 seconds, and each compiler invocation has 240 seconds. Compiler and runtime diagnostics appear on the console.

For a reproducible report record the input hash, toolkit revision, compiler version, options, runtime variables and final diagnostic. A wall-clock deadline can stop different machines at different guest cycles. A linked executable or a long run alone does not demonstrate working graphics, audio or gameplay.

## Repeat a guest-time checkpoint

Trace builds provide the following controls. They use virtual time for input and observations. Only the independent timeout uses the host clock.

| Variable | Behavior |
| --- | --- |
| `KR_CYCLES` | Stop successfully at the first device event at or beyond this unsigned decimal cycle number. Zero or unset disables it. The stop can overshoot the requested number. |
| `KR_WATCH` | Comma-separated guest function entries, each eight hexadecimal digits with no prefix. Up to 32 distinct even addresses. Reports counts, first and last cycle, and corresponding return addresses. |
| `KR_WATCH_ARGS` | Decimal 0 to 64. Log the first N hits of each watched address with cycle, PR and hexadecimal R4 through R7. Zero or unset disables this output. |
| `KR_WATCH_VEC` | At a watched entry, sample three aligned words from main RAM at an absolute address or R4 plus an offset. See below. Disabled by default. |
| `KR_WATCH_HASH` | `ADDRESS:FILE`. At every entry of this watched function, write a line to the file: its number, the cycle, and a fingerprint of [what the game can still read](state.md#what-a-routine-may-read). `KR_WATCH_HASH_WITHOUT` leaves up to 128 parts of main memory out, as `FROM-TO,...` (or `WORD?FROM-TO`: only while the word at that address is not 0), and with `matrix` or `mac` among them the second bank of floats, or MACH and MACL. Where a [port's routine](port.md) waits in C at that moment, registers and the stack from its entry on are left out, and the line ends with the routine's address and the stack pointer it was entered with, otherwise with two zeros. `KR_WATCH_HASH_LIKE=FILE` leaves out the same in a run of the recompiled game, given the file that such a run wrote. `KR_WATCH_HASH_SAVE=NUMBER:FILE` writes a [save state](state.md) at that entry and ends the run there. |
| `KR_NO_PORT` | Any value but `0`: run the recompiled routines where the game has [its own code in C](port.md). |
| `KR_MAPLE_SCRIPT` | [Timed port A button changes](maple.md). For example, `90:0008,96:0000` holds Start on frames 90 through 95. A part can [wait for the game to enter a function](maple.md#waiting-for-the-game): `@8c061640,195:0008`. |
| `KR_MAPLE_MEMORY` | A folder of [memory units](maple.md#memory-units): `A1.bin` in socket 1 of port A, made and formatted if missing, and any of `A2.bin` to `D2.bin` that are there. Unset, there are none, as the reference cases assume. |
| `KR_LOG_MAPLE` | When set, print [every Maple frame](maple.md#watching-the-bus) except a controller's condition, with its reply. |
| `KR_TEX_PROBE` | Set to `1` for [three point reads per texture reference](texture-points.md#probe-live-memory). The default `0` skips these reads. |
| `KR_PREVIEW_REQUEST` | Select up to sixteen [render requests](preview.md#compare-several-submissions-in-one-run) by 1-based number for counters and fingerprints. Use increasing numbers separated by commas. Omitted by default. |
| `KR_PREVIEW_RGB` | Set to 1 on a runner with a preview request to add binary P6 on stdout. Use [the capture helper](preview.md#use-your-own-trace-build) for a verified local PNG. |
| `KR_LOG_SQ` | When set, summarize [store-queue destinations](graphics-trace.md) by guest instruction and address window. Check the untracked count. |
| `KR_LOG_GDROM` | When set with a disc, trace the drive calls and sector transfers to standard error. |
| `KR_LOG_AICA` | When set, print [every request the sound driver is sent](aica.md#observed-interface) as four words with its cycle. |
| `KR_PICTURES` | A file to write a line to at every render request: its number, the cycle, and digests of what was sent for it (without the words that nobody looks at), of [all that holds for it](../runtime/include/kr/kr_picture.h) and of its palettes. For every 60th there is one of all textures as well, of the part of video memory that `KR_PICTURES_TEXTURES` gives as `FROM-TO` in its 64-bit path. The line ends with the reason if a picture cannot be drawn. `KR_PICTURES_SHOW=N` also writes out every word of picture N. [`runs`](port.md#the-libraries) compares two such files. |
| `KR_AUDIO` | A new file to write the [mixed sound](aica.md#the-mixer) to: WAV, 16-bit stereo, 44.1 kHz. An existing file is refused. The stop report adds `audio frames=N peak=P fnv64=H`, a digest of the samples. Unset, nothing is mixed. |
| `KR_AUDIO_RAMP` | With `KR_AUDIO`: a number of samples, 0 to 4410, over which a level, pan or send change on a sounding voice [arrives](aica.md#the-mixer). Unset or 0 is at once, which is what reference digests use. The audio line ends `ramp=N` when it is set. |
| `KR_CDDA` | A directory of `trackNN.raw` files from [`dcdisc.py audio`](chd.md#audio-tracks), for the disc's music in the mixed sound. Unset, they are looked for beside `disc.toc`; a track without its file is silent. |
| `KR_LOG_FILES` | Any value. The [native file library](files.md) prints what is opened, read and played. |
| `KR_LOG_BACKUP` | Any value but `0`. The [native save library](backup.md) prints each operation it finishes, with its result. |
| `KR_CALLS` | Up to 32 function entry addresses, comma-separated. [Logs every call](#logging-calls-to-chosen-functions) of each with its arguments, and what it returned. `KR_CALLS_LIMIT` (default 2000) bounds the lines per address. |
| `KR_BOUNDARY` | A game's code range as `LOW:HIGH` in hexadecimal, to [profile the library boundary](#profiling-the-library-boundary). |
| `KR_ABORT_ON_MENU` | When set, stop on a request to return to the console system menu or reset. This is separate from entering a game's menu. |
| `KR_STATE_HASHES` | A file to write a line to at every [safe point](state.md#the-headless-runner) (one after each vertical blank): its number, the cycle, and fingerprints of the game's state and the host's. |
| `KR_STATE_SAVE`, `KR_STATE_LOAD` | `N:FILE` writes a [save state](state.md) at safe point N; `FILE` loads one at the first safe point and goes on from there. |
| `KR_STATE_TEST`, `KR_STATE_STOP` | `N:M` saves at safe point N, runs to M, loads, runs to M again and compares the fingerprints; `M` stops at safe point M. |

A watch counts `KR_ENTER` before the entry's cycle increment. A continuation that bypasses the prologue does not count again. Equal bucket indices never combine two addresses. A count of zero means no entry was observed. The trace also counts completed YUV textures, 32-byte TA FIFO writes and render-start requests. See [the graphics counter reference](graphics-trace.md) for polygon, vertex, strip, list and error counts. None of these counters indicates that an image was displayed.

To compare two callers, set `KR_WATCH` to the callee's entry and `KR_WATCH_ARGS=2`. The following synthetic example shows the second entry. The total count continues to grow beyond the sample limit.

```text
katana-recomp: args 8c014000 hit=2 cycle=48 pr=8c010020 r4=12345678 r5=00000005 r6=80000001 r7=00000007
```

R4 through R7 are the guest's live register words. Determine which ones are arguments from the call site. The trace never follows a pointer. Keep logs private because register values may contain input data. Recompile and relink older trace builds when updating the watch hook.

### Sampling a position

For an entry already in `KR_WATCH`, set `KR_WATCH_VEC` to a comma-separated list of up to four unique sources. Use eight hexadecimal digits for the entry and the absolute address or unsigned byte offset. Use lowercase `r4+` for a relative source. The following example matches the synthetic [trace fixture](../tests/test_trace.c).

```text
KR_WATCH=8c014000
KR_WATCH_VEC=8c014000:r4+00000004,8c014000:8c001004
```

Source numbers start at zero in list order. The trace reports the first 1,024 hits per source, independently of `KR_WATCH_ARGS`. Each line identifies the entry, hit number, cycle, PR, effective address and three hexadecimal words. Interpret the words as floats only when the caller and field layout justify that. The sampler reads main RAM directly. It never follows a second pointer or touches a device register. Invalid absolute sources fail at startup. A relative source with an invalid base, bad alignment or a span crossing the RAM boundary reports `unavailable`. Keep raw traces local.

### Profiling the library boundary

`KR_BOUNDARY=LOW:HIGH` names a game's own code range in hexadecimal (a game repository records it). At the stop the runner then prints what crossed the edge of that range during the run. [`kr_boundary.c`](../runtime/src/kr_boundary.c) holds the rules; in short:

| Line | Meaning |
| --- | --- |
| `boundary call ADDRESS` | A function outside the range that code inside it called or jumped to. `tail` is where a stub jumped on with its stack and return address untouched, and `via` the stub a target was reached through. `devices` counts accesses made while this was the innermost such call |
| `boundary callback ADDRESS` | A function inside the range entered from outside it. `irq` counts entries from interrupt handling |
| `boundary direct ADDRESS` | A function inside the range that touched a device itself, with no library in between |
| `boundary   sample` | `R4`–`R7` of the first three calls, with any string of four or more printable characters they point at |
| `boundary interrupt`, `boundary unowned` | Device accesses during interrupt handling, and by library code that no call from the range started |

Device names: `sysinfo`, `romfont`, `flash-call`, `gdrom-call` and `system` are boot-ROM calls; `gdrom-sectors` counts sectors read; `ta-poly`, `ta-yuv` and `ta-tex` are the three tile-accelerator paths, counted per 32-byte block; `sq-control` and `cache-control` are the SH-4's store-queue address and cache registers; `holly` is the system bus block (interrupt status, DMA control, the G2 bus); `sh4` is every other on-chip register.

Two things make the attribution exact. Generated code reports each function entry (`KR_ENTER`) and each place a call comes back to (`KR_BACK`, a no-op outside trace builds), so the function being run is always known. And an interrupt counts as lasting from its delivery until execution is back at the interrupted address with the interrupted stack pointer: Katana's system library finishes part of its interrupt work after the return-from-exception, on the interrupted stack, and that work is not the interrupted function's.

[`tools/boundary_profile.py`](../tools/boundary_profile.py) merges the logs of several runs into one table, and with `--static` compares it with the list from `boundary.py`: which listed functions no run called, and which functions runs reached that the static pass could not see through stubs and function pointers. The profile only observes. With `KR_BOUNDARY` unset, a run prints nothing extra.

### Logging calls to chosen functions

The boundary profile says which library functions a game calls. `KR_CALLS` shows what one of them is asked and what it answers, which is what a native replacement has to reproduce:

```text
calls: #20 call 8c029906 cycle=109745897 pr=8c0bc6f4 r4=8cfff9f4"RESOURCE.TBL" r5=8c0f61cc r6=00000000 r7=8c31a053
calls: #20 ret  8c029906 cycle=109747281 r0=8c31af94
```

Each call gets a number, the cycle, the return address and R4 to R7; an argument that points at text is followed by the text. The second line has R0 at the return. Calls are logged whoever makes them, another library included. A function that the logged one jumps on to, with the stack and return address untouched, is part of the same call, so a stub and the function behind it are logged once, under the stub. Past `KR_CALLS_LIMIT` lines for an address its calls are only counted, and the stop report ends with `calls ADDRESS count=N` for each. Do not log a function that is polled in a loop without a small limit: Demolition calls one of its file library's 435 million times.

Like every trace, the log describes a game's code. Keep it local.

### Exit status

A cycle target returns 0 unless a requested [preview](preview.md#runner-interface) fails, which returns 4. Check the reported cycle, counts and input observations before interpreting it as progress. Bad watch lists or diagnostic limits return 2. Missing requested disc data at startup or a bad boot image returns 1. The headless fixture in `tests/test_trace.c` exercises two colliding entries, an unvisited entry, reproducibility and error handling through `tools/test_runtime.py`.
