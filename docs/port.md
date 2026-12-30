# A port: the game's own code in C

When a port supplies its own startup, callbacks and library functions, [build directly from C](standalone.md). The translation and fallback rules below apply while comparing or replacing routines.

A recompiled game runs, but nobody can read it. This page is about the step after: rewriting a game's own routines in C, by hand and one at a time, inside the recompiled game. The game stays playable all the way, and every routine is compared with the one it replaces while the game runs.

[OpenDemolition](https://github.com/CodaLilitari/OpenDemolition) uses what is described here since 22 December 2026. [OpenMKGold](https://github.com/CodaLilitari/OpenMKGold) started its port a few hours earlier with tools of its own, which these grew out of; it has to deal with registers its game keeps in memory, and nothing there has changed.

## How it fits in

```c
/* 0x8C058D40: the height of a corner of the map */
static float corner_height(kr_ctx *c, uint32_t x, uint32_t z) {
    ENTER(0x8c058d40u);
    uint32_t block = *VIEW(uint32_t, BLOCKS + (x >> 6 << 7) + (z >> 6 << 2));
    return (float)(*VIEW(uint32_t, block + (x & 63u) * 256u + (z & 63u) * 4u) & HEIGHT);
}
PORT(8c058d40) { kr_setf(c, 0, corner_height(c, c->r[4], c->r[5])); }
```

The routine is an ordinary C function that the rest of the port calls directly. The `PORT` line puts it at its address in the game: it takes the arguments from the registers the compiler passed them in and leaves the result where the caller looks. A table made from the `PORT` lines tells `tools/recompile.py --overrides` to send every call of that address there. Recompiled code and C work on the same memory, so each can call the other.

The recompiled routine stays in the build. It is what a check compares with, and what runs when the port is [switched off](#online-play).

## What the C has to respect

[`kr_port.h`](../runtime/include/kr/kr_port.h) has all of it in one place.

| | |
| --- | --- |
| `VIEW(type, address)` | A pointer to read through: main memory, or the operand cache used as memory from `0x7C000000` |
| `EDIT(type, address)` | A pointer to write through, good until the routine returns. It marks the pages of main memory, and rewinding and online play copy only marked pages. |
| `LET_GO()` | At the beginning of a loop that goes on for many frames: nothing is written any more through a pointer from before. Otherwise every checkpoint would copy [all that the loop has ever got](state.md#c-that-waits). |
| `CACHE(type, address)` | The same for what is always in the operand cache, without looking which it is |
| `QUEUE(type, address)`, `SEND(address)` | A store queue, and sending it off |
| `kr_read32(c, address)` and its like | Hardware registers |
| `ENTER(address)` | At the start of a function that stands for one of the game's routines |
| `SPEND(cycles)` | Where the game's loop jumps back |
| `IDLE(cycles)` | The same in a loop that only looks at main memory again until an interrupt changes it: all the turns until then at once |
| `CALL(address)` | A routine that is not in C. Its arguments go into `c` first. |
| `CAN_SAVE(address)`, `CALL_FROM(address, after)` | In a routine that runs for a long time: a place where [the game can be saved](#saving-the-game-while-c-runs), and a call during which it can. Both also let go. |
| `CALL_SEEN_FROM(address, after)` | A call of something that looks at where it has been called from |
| `FRAME(bytes)`, `IN_FRAME(at)` | After `ENTER`: takes as much of the game's stack as the original does, until the C returns. `IN_FRAME(16)` is an address in it, for what other routines are given the address of. |
| `ON_STACK(bytes) f(...)` | A call that has arguments on the stack: the ones after the fourth whole number |
| `UNSET(4, 0.0f)`, `UNSET_ROOM(at, bytes)` | After `ENTER`: a float argument that the game forgets to give, or room on its stack that the original reads though it has not written it, and what the C [takes instead](#what-the-original-leaves-to-chance) |

**Time.** The recompiled game counts virtual time: 24 cycles for entering a routine, and for a jump back one for every instruction it goes back over. Interrupts and timers come at those points and nowhere else. If the C spends the same in the same places, a run stays the same to the cycle. The reader prints what a jump costs, as `(+27)`.

**Where the stack is.** C has its variables somewhere else, so it hardly ever matters where the game's stack pointer is. But a library may copy something from or to its own stack, and do that faster between two places that are both aligned to eight bytes. Then what is below a C function takes another time than below the original. In Demolition that is so for every texture that is loaded and every picture that is begun, however many routines there are in between. `FRAME` puts the stack pointer where the original would have it: what it pushes, and its variables. The reader prints the most a routine ever takes, as in `96 bytes, 12 of stack`, and that includes the arguments of its calls, which `ON_STACK` takes for as long as one of them lasts.

A game's script names such library routines under `stack_matters`. `check` then compares the stack pointer with which they are entered, and says who led there and how much each has taken:

```
port check: 8c0506c0 game.c leads to 8c039fc0 with another stack pointer
port check:     The original 8c0506c0 (196) 8c0bd5a0 (40) 8c0c3e0c (24) 8c039fc0
port check:     Ours         8c0506c0 (192) 8c0bd5a0 (40) 8c0c3e0c (24) 8c039fc0
```

Here the first one has forgotten that it calls the second with five arguments. Such a mistake may cost nothing in one run and a few cycles in another, and those are hard to trace back to it.

**Interrupts.** One that comes at an `ENTER` or a `SPEND` is taken there. The game's handler runs, and the C goes on. The handler may also wake another of the game's tasks, as Demolition's disc library does: that task then runs on top of the waiting C until it gives the CPU back (`kr_port_event` in `kr_core.c`).

**The end of a frame** may come in the middle of a routine in C, whether that waits for something or just works. Rewinding goes back there all the same, since the game has [a stack for itself](state.md#c-that-waits) that a checkpoint keeps. So a routine can wait for the disc, and a menu or the main loop can be in C too. Two things follow from it:

- **Nothing may be kept anywhere but in the game's memory and in local variables.** A `static` variable or allocated memory is not part of a checkpoint, and after a rewind it would hold what has not happened yet. Nor would it come back after something was done [aside](state.md#aside), as for a [picture that only the window shows](play.md#the-pictures-shape).
- **Only one of the game's tasks can be in C at a time.** If a task in C is interrupted and another one runs, that one is on top of it on the same stack until it gives the CPU back.

### Saving the game while C runs

A save state is for another process as well, and that one could not go on in the middle of a C function. So there is none while C waits. It is made a moment later: whoever wants one asks for it with `kr_state_save_soon`, and gets it as the next routine in C is entered from recompiled code. There everything is still in the game's registers and memory.

That is not enough for a routine that runs as long as the game does. With the main loop in C there would never be such a moment. So that routine says where it is not needed itself:

```c
for (;;) {
    c->r[8] = MATCH_OVER;                           /* as the original has them here */
    c->r[14] = 0;
    CAN_SAVE(0x8C05108Eu);
    CALL_FROM(0x8C02B746u, 0x8C051092u);
```

At `CAN_SAVE` the C has nothing in its variables that still matters, and has given the registers and the stack what the original has at that address. Whoever loads such a state goes on there **in the original**, which calls all the rest of the port as it always did. `CALL_FROM` says the same of a whole call: for as long as it takes, the return address on the game's stack is the one in the original. A main loop calls its menus that way, and the game can be saved in them.

What has to be there is in the original's code: which registers it still reads after that point, and what it takes from its stack when it returns. `KR_STATE_TEST=N:M` of the [headless runner](state.md#the-headless-runner) shows whether it is right: it saves, plays on, loads that, and compares every frame that both have played. With the main loop of Demolition in C, 4,000 frames of a match came out the same after a load, every register and every word of memory.

**Floats.** Keep the order of the operations. The SH-4 rounds as the game told it to, Demolition's towards zero, and `a * b * c` in another order gives another number. A float becomes a whole number through `kr_ftrc_f`, which has an answer for every float.

**What may differ** is what nobody can read any more: registers a routine need not keep, and the stack below its pointer. That goes for the matrix in the second bank of floats too. Most routines that load one use it themselves, and the tools know after which ones somebody else does. The registers a product is left in (MACL, MACH) are among those a routine gives back. `PORT` sees to that, since the C may call something that does not.

## The tools

They are in [`tools/port`](../tools/port). A game has a small script that describes it and calls them, like OpenDemolition's [`tools/swd_port.py`](https://github.com/CodaLilitari/OpenDemolition/blob/main/tools/swd_port.py). `Game` in [`__init__.py`](../tools/port/__init__.py) says what goes in: the boot file's SHA-256, where the game's own code begins and ends, and where the port and its table are.

| Command | What it does |
| --- | --- |
| `read BOOT ADDRESS ...` | Shows routines as short pseudo-code |
| `list BOOT LOW HIGH` | The routines of a stretch: size, how often each is called, what each still needs before it can be ported |
| `map BOOT` | Writes the list of the game's routines, and which of them anything leads to |
| `table` | Writes the replacement table and the port's number, after any change to the port. `--check` only says whether they are up to date. |
| `coverage` | How much of the game is C |
| `check BOOT DISC --work D` | Compares every routine in C with the original, call by call |
| `runs BOOT DISC --work D` | Plays each run with the C and without, and compares every frame |
| `units BOOT DISC --work D` | Compares the files that the two runs leave on their memory units |
| `rewind BOOT DISC --work D` | Plays each run with the C, and once more going back eight frames at every ninth and on again |

If a table of the game's native code already replaces a routine, the port cannot have it. There is one exception. OpenDemolition's Online menu stands in front of the game's main menu, adds a line and calls the original for the rest. That original can be in C as well: the script names it under `behind`, the native code calls `port_8c069020`, and the port's table leaves it out. `check` compares it like all others.

**What `read` prints is made from the game's code. Read it, never commit it.** It works out what a routine is given and what its callers read of what it returns ([`flow.py`](../tools/port/flow.py)), follows constants through branches, and names what the game's symbol tables name:

```
add_up(r4, r5) returns r0  // 8C01004C, 28 bytes
   r0 = 0; r1 = (r4 & 7) + 1
 L0058:
   cond = (r1 - 1) == 0
   { r0 = (r0 + r5[0]) + r4; r1 = r1 - 1; r5 = r5 + 4 } // together
   unless cond goto L0058   (+5)
   r5[0] = r0
   return r0
```

(That is the made-up routine from the tests.)

## How a routine is checked

`check` builds the game with every routine of its own wrapped. When one that is in C is called, the recompiled one runs first, as it always does. Then ours runs from the same start in a second copy of main memory ([`check.c`](../tools/port/check.c)). These have to be the same:

- every word of every page that either of them wrote, but for the dead stack, and the operand cache
- the registers a routine has to keep, its result, the store queues, and the matrix where somebody reads it afterwards
- everything sent to the tile accelerator, and every other access to the hardware, in order. Ours never reaches the hardware: it is given what the original was given.
- every call of the boot ROM, with its arguments. The drive's side of it is not in main memory, so it is asked only once, and ours gets the same answers.
- the cycles taken, and the moments at which interrupts and timer events came. What a handler wrote then is written again at the same moment.

If ours takes other cycles, or an event comes at another moment, `check` prints by how much, since which routine was entered or which access to the hardware, and which routines both entered around the place where their ways part. That is mostly enough to find the mistake.

The game goes on from the original's work, so a mistake cannot spread.

Not every call is compared, or a check would take days. In each run it is the first 1,000 calls of a routine and then one in 16 (`--every`), and that for each small second argument by itself: there many routines are told what to do, and what is rare should not drown in what is not. While one routine is compared, those it calls are not. What was hardly compared because of that gets a pass of its own afterwards, in the runs that call it most.

What each run came to is kept in the work folder, for as long as the program stays the same. So a check that takes hours can be stopped, and the next one goes on from there.

`runs` is the other half: the C really takes the original's place for a whole run. At every frame it compares a fingerprint of all that the game can still read (`KR_WATCH_HASH` in [headless builds](headless.md#repeat-a-guest-time-checkpoint)), with the same virtual clock. Where two runs part, it plays both again up to that frame and says which addresses differ, and in which registers.

If a frame ends while a routine in C waits, the original has in registers and on its stack what the C has in local variables. So both leave out the registers then, and the stack from where that routine was entered. `runs` says at how many frames that was so, and in which routines. This is also how the ones are compared that go on for many frames or never return, like a menu or the main loop. `check` cannot: a call has to end before it can be compared. The game's script names them under `waits`, `check` plays the original, and compares what that calls. Nor can it compare a call during which another of the game's tasks gets the CPU, as one of Demolition's does while a film plays or a memory unit is written. It counts those separately, as left to `runs`.

What the runs are is up to the game's script (`cases`): for each its length in cycles and the headless runner's variables, mostly what is on the controllers. `KR_MAPLE_MEMORY` is not a folder there. An empty word stands for new memory units, and the name of another run for what that one leaves on its own, so one run can load what another has saved. A pair of that name and a function changes it first: the function gets `{file: bytes}` and gives back what the run shall find, such as a damaged save, a unit without room, or two of them. What is on them in the end has to be the same too.

Use `units` when a replacement saves in fewer frames. It selects just the runs with `KR_MAPLE_MEMORY`, or accepts a list of those runs with `--cases`. Each side gets a private directory with the same initial files, using the original to prepare any earlier save. The check compares filenames and every final byte. It reports missing files, extra files and the first differing offset in each changed file. If both leave no file it says so. This check says nothing about intermediate frames. The ordinary `runs` comparison still includes those frames.

Both of these runs clear the stack a routine has used when it returns. What the C leaves there is not what the recompiled routine leaves, and a later routine can bring it back to light: a name in a buffer of 32 bytes has something behind its end that nobody ever set or reads.

`rewind` is for online play. It plays each run without memory units as rollback would, going back all the time, into the middle of C too. Every frame gone through again has to be what it was the first time, the run has to end as one without that, and every page that the C wrote has to be marked. A variable that is not part of a checkpoint shows here.

Two things a check cannot see. If all calls of a routine come through a pointer, its result is what any such call reads, which may be too much. (Of those that a library makes only `r0` counts.) And a run only reaches part of the game: `check` says how much.

### What the original leaves to chance

Compiled code now and then uses what nobody has set. C cannot do that, so a game's script says where it is:

| | |
| --- | --- |
| `idle` | A routine reads registers though nothing comes of it: the last column of a matrix that is only used for x, y and z, for example. One such routine makes everything before it look as if it mattered. |
| `unset` | The game calls a routine without one of its arguments, or a routine reads its own stack before it has written there. The C says what it takes instead: `float size = UNSET(4, 0.0f)`, and `UNSET_ROOM` makes such room zero. Call by call it is given what the original had, and `runs` has the C in both. |
| `unread` | With some second arguments nobody reads what a routine returns, like the answer of an object that is only told that time goes by, and the original gives back whatever the register holds. Without any (`()`) nobody ever does: that is for a routine that somebody has given the address of, since such a one could return something for all that the tools can see. |
| `spare` | Behind a result is a word that the original fills from its stack, as it copies four words where there are only three. |
| `leftovers` | When an interrupt comes, or the disc library's task runs, the game keeps the registers of whatever was interrupted in main memory. The C has something else in those it does not need, so the comparisons leave these places out: for Demolition the stack that interrupts have for themselves, the word that keeps the other stack's pointer, and that task's floats and last product. |

It takes a look at the original's code before a routine goes into one of these. A mistake of ours can look the same.

### Where no run gets

`check --lines` says which lines of the port none of its runs has played. For that it builds the port's files once more, with GCC's own counting, and asks `gcov`. What such a line does has never been compared, whatever the numbers of calls say.

A run of a few minutes has no luck: nobody drives into the gate, and the creature in the swamp sleeps on. So the program that `check` builds (`port_check` in the work folder) can be told to call routines that nobody calls. A game's script can give a run such calls along with its input, or they are given by hand, with the headless runner's variables and `PORT_CHECK=check`:

```
PORT_CHECK_CALL="5000 8c0790e0(8c078a20(37),1f4); 5100 8c200300 = [8c20c150] + 50; 5100 8c0a1234([8c200300],f1.5)"
PORT_CHECK_CALL="5000 8c200300 = 8c077900(8c20c160,8c0afa20); 5001 [8c200300] ? [[8c200300]]([8c200300],8,32)"
```

As frame 5,000 begins, in the C or in the original, the routine at `8C0790E0` is called with what another one returns and a number, before frame 5,100 a word is written, and so on. Numbers are hexadecimal, but for the frame's. `[x]` is the word at `x`, and `f` stands before a float. `x ? y` does `y` only if `x` is not 0. The second line looks for an object and, if there is one, calls its method, whose address is the object's first word. The log says what each came to. Everything that follows is the game's own reaction, compared like all the rest. A long list of calls can be in a file, one on each line: `PORT_CHECK_CALL=@FILE`. `PORT_CHECK_ONLY` limits the comparison to some routines, and `PORT_CHECK_SHOW` prints what the ones it names are called with, from where, in which of the game's frames, and at which frame of the run, as a controller script counts them: that is how one finds the addresses of a run's objects. In a call's arguments a hexadecimal number that begins with `f` needs a 0 before it, or it is taken for a float. Such calls are made up, so give them something that could happen. An object without the parts that it always has sends the original into the void as well.

This goes further than one would think. In OpenDemolition a script of a page has each thing that an arena has for itself driven into, shot at and destroyed, one after the other. Those eight runs play three quarters of the port.

## The libraries

A game calls some hundred routines of the libraries that it was linked with, and those are the console: they wait for its devices, and most of their time goes by in that. Once the game itself is C, they are what is left between it and a program that needs no recompiler. A port replaces them the same way, with `PORT` at their addresses, but the C does what a routine was *for*, with [Katana's services](architecture.md): it reads the disc image ([`kr_disc.h`](../runtime/include/kr/kr_disc.h), [`kr_files.h`](files.md)), looks at what the controllers do, starts [voices](aica.md#voices-for-native-code), shows [films](films.md), sends [pictures](../runtime/include/kr/kr_picture.h), and hears of [each vertical blank](../runtime/include/kr/kr_console.h) without an interrupt. The original's insides, with a drive to ask and a sound chip to tell, are gone, so a routine by itself often has nothing left to compare. What still has to be the same is the game: at every frame, all of its memory.

**The list.** `library` in the game's script names a table with the columns `address`, `how` and `name`. With `call` a routine is compared call by call like the game's own, which goes for a copy, a logarithm or the heap. With `run` only whole runs can tell. `table` takes both along, and says how many of them are in C.

**What is left out.** `library_memory` are the places in main memory that only the libraries know, and with any of those `runs` leaves the devices out too. `library_memory_while` are such for a while, as long as a word is not 0: what the game gives to a library to work in and takes back. What was left there by the original is not in the C's, and the game may get that memory again and copy it around unread. For that a C file named by `checker` can have `check_before` and `check_after`, which are called around every routine in both runs, and clear it there. Its `check_answers` can answer for a routine in both, call by call as well. That is for what a library asks the console and Katana's does not have, such as a vibration pack: OpenDemolition has a motor in every controller in some of its runs, and so what the game does with one is compared.

**A clock that goes by frames.** The usual clock counts instructions, and a library's C takes other times than the library. With `KR_FRAME_CLOCK` defined, for the runtime, the generated code and the port alike, code takes no virtual time at all. Time only passes where somebody waits, and then it goes on to the next event at once: a scan line at most, a timer or what a device is done with. So a library and its C take the same time by nature, and two runs can be compared frame by frame. Waiting has to be recognised for that:

- A loop that looks at memory until an interrupt changes it says `IDLE` in C, as before, and the recompiler finds it by itself in the rest.
- One that asks a routine again and again says `WAIT` in place of `SPEND`. For generated code a list of their addresses does the same (`waiting_loops` in the script, `recompile.py --waits`).
- A loop nobody has named could otherwise run forever at the same instant. After half a second's worth of work the usual clock takes over until the next event. The log reports `impatient at` once per address. Look at that loop first. If it waits for a device, name the wait. If finite work exceeds the limit, a game can set the number of cycles with `--define KR_PATIENCE=KR_CPU_HZ` for one second. This leaves the fallback in place. Give the player and the checker the same clock settings.

A build with that clock is another machine: it cannot play online with one that has the usual clock, nor load its save states.

**Pictures.** What a graphics library puts into video memory for the chip is its own business, and a C one leaves most of it out. So its pictures are compared as they are when they are asked for: what was sent, what holds for the whole picture, the palettes, and now and then all textures. With `textures` in the script, which says where in video memory those are, `runs` does that for every picture of a run ([`KR_PICTURES`](headless.md#repeat-a-guest-time-checkpoint)). They need not be asked for at the same moment, only in the same order. If a texture is another one by design, as a film's is that another decoder made, the script's `checker` sets `kr_capture_no_textures` for as long as that goes on, and clears the texture in both runs afterwards.

Demolition's are done in this order, each compared before the next: the C library and the heap, files, memory units, controllers, sound, films, and last its pictures and the console's own system.

## Online play

Two players compare their whole memory, the dead stack included, so both have to run the same code. A port has a number, made from its sources by `table`, and one of its files hands it to the runtime with `PORT_REVISION`. When two players connect, each says which port it has, and the C runs only if the numbers are equal. If not, or if one build is older than ports, both run the recompiled routines. Nobody is refused, and nobody has to update to play. A port without a number stays off online: `table` refuses to write its files until there is one.

`--no-port` switches a player's port off, and `KR_NO_PORT=1` the headless runner's. That is also the quickest way to find out whether a fault comes from the port.

## Tests

- [`tests/test_port.c`](../tests/test_port.c), in `tools/test_runtime.py`: time, interrupts at an entry and in a loop, another task in between, calls from C into code that unwinds, room on the stack, the registers it gives back, and the pages that get marked
- [`tests/test_port.py`](../tests/test_port.py): the tools on a made-up game of five routines assembled in the test. On Linux it also builds that game with a port, which has to pass, and then with seven mistakes that have to be found. Others ask the boot ROM about the drive, wait while frames go by, and leave [something to chance](#what-the-original-leaves-to-chance), and one is made to do what it never does by itself.
- [`tests/test_stack.c`](../tests/test_stack.c): C that waits while frames go by, one routine in another, with generated code and another task in between, a run that goes back into all of that again and again, and a main loop in C that is saved in every way it can be, where the generated one goes on to the same end
- `tools/test_net.c`: agreeing on the port, with a build from before ports on either side
- `tools/test_play.py`: rollback sessions in which every frame ends in the middle of a routine in C, and with frames that have no safe point
