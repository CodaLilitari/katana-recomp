# What a frame costs

A recompiled Dreamcast game leaves a PC with time to spare, until [rollback](online.md#rollback) asks for several frames at once. When a player steers with a stick, the others' guess about it is wrong on nearly every frame, and each machine goes back and plays as many frames again as the line is long beyond the input delay. All of them, and the new one, have to fit into 16.7 ms. So what counts is the cost of a frame played again: the game's code and what the runtime does under it, with nothing drawn or heard.

## Measuring it

- [`--rollback-check FRAMES`](online.md#is-this-pc-quick-enough) plays that many frames again after every frame, on one machine and without a line, and says how long one took. It also checks that they come out the same. With `--load-state` it starts in a level, and with `--unthrottled` it does not wait for the clock.
- [`tools/profile_play.py`](../tools/profile_play.py) (Linux) samples the player as it runs and lists the busiest functions, frames played again apart from the rest.
- **Compare builds in turn, not one after the other.** The machine the numbers below are from is shared; the same build took up to a fifth longer an hour later. Runs of 600 frames, taken in turn, differ by 1 to 5%.

## 21 December 2026: half the cost

Demolition, one player driving in the Desert arena, in the cloud workspace (Xeon at 2.1 GHz, two cores). With GCC 13.3 a frame played again took 6.3 ms, and only a quarter of that was the game's own code. Now it takes 3.0 ms, and three fifths of it is. With Clang, which setup uses on Windows, 5.7 ms became 3.0 ms. Each step, measured in turn with the one before:

| What took the time | What was done | ms per frame |
| --- | --- | --- |
| Loads and stores in the operand cache's RAM (`0x7C000000`), where the game keeps its matrices: 170,000 a frame in the arena. Each was tried against every device register first | The slow path in `kr_core.c` looks there and at the store queues first | 6.5 → 5.0 |
| Calls through a pointer searched the table of 4,480 functions every time | What was found last is kept, 1,024 places by address | 5.0 → 4.7 |
| Every load and store of main RAM made two comparisons and looked up where main RAM is | In generated code (`KR_GENERATED_CODE`) one comparison finds the cached addresses, `0x8C000000` up, and the pointer is known to stay. Main RAM's other addresses take the slow path, which knows them all. It compiles faster and is smaller, too | 4.65 → 4.0 |
| Each of some 20,000 polygon parameters a frame was cleared, then copied by a library call; then all of them were read again for a digest | Copied in halves of a fixed size, and the digest's last four steps done as one | 3.6 → 3.3 |
| A rewind checkpoint copied the last four frames' lists, 2 to 5 MB | [Kept by reference](state.md#parts-that-keep-themselves). A checkpoint went from 0.53 to 0.17 ms, a rewind from 1.4 to 0.6 ms | 3.25 → 3.1 |
| The digest of every frame's lists, asked for only if the game reads the frame back, for a save state or for a fingerprint | Worked out when it is asked for | 3.7 → 3.3 |
| 290,000 accesses a frame to the cache's RAM and the store queues still made a call each, over nine tenths of them in four functions | The recompiler has functions that name such an address or send a store queue (118 of 4,480) look there without one (`kr_read32_near` and its kin) | 3.5 → 3.0 |

**Nothing the game can see has changed.** A run from power-on into the arena gives the same four numbers on each of its 4,649 fingerprint lines as before the changes, cycle counts included, so players with and without them stay in step. Demolition's 21 reference cases are the same.

**Tried and left out:**

- Every load and store put in line by force: 2 to 5% faster, but half as long again to compile, which a player's setup would have to wait for.
- `restrict` on the generated functions' context: no difference.
- Generated code asks at each floating-point instruction whether it is single or double precision. With all 7,678 of those questions simply taken out, the game's frames were 2% faster at most, so settling the mode ahead of time would not repay the work.

What is left is mostly the game's own code, whose registers live in memory (`kr_ctx`). Keeping them in local variables between calls would be the next big step, and a much bigger one.

## 22 December 2026: loops that only wait

A game waits for the next frame by looking at a counter over and over until an interrupt has changed it. In virtual time that is hundreds of thousands of turns, and each of them was played. Where a loop does nothing but look at main memory ([`waiting.py`](../recomp/sh4/waiting.py) decides that when the code is generated), the clock now goes on to the last turn before something is due at once (`KR_IDLE_AT`). The interrupt comes in the same turn and at the same cycle as before, and everything after it is the same. A routine [in C](port.md) says the same with `IDLE`.

It helps where a game has little to do. **In a match of Demolition it saved nothing that could be measured:** what goes round there is the graphics library, which looks for a free buffer by calling routines, some 12,000 times a frame.

## A smooth line

Cheaper frames were not the whole of it. On Andrei's PC (i9-12900K, RTX 5070 Ti) a frame played again went from 2.8 to 3.3 ms before to 2.0 to 2.7 ms after, less than the half it was here, and a match with both players steering all the time still stalled for up to 58 ms at 100 to 130 ms each way. Nine frames, the most the window allows, should have taken 25.

[`tools/model_rollback.py`](../tools/model_rollback.py) showed why. It plays two machines by the player's rules on a made-up clock, with what a frame was measured to cost, and came out with late frames, rollbacks and stalls close to the PC's. While frames were played again the next reading came, showed another guess to be wrong, and the machine went back again at once, before it had shown anything. The rules that follow from it were tried there first and are described with [rollback](online.md#rollback): back once for each picture, late frames made up for, time kept by an average, and pictures on an even beat.

On paper, 1,200 frames with both players steering all the time, 2.4 ms for a frame played again and two frames of input delay:

| Line, each way | Rules | Pictures more than 4 ms late | By more than half a frame | Time lost | Longest stall |
| --- | --- | ---: | ---: | ---: | ---: |
| 30 to 35 ms | before | 252 | 28 | 0 ms | 13 ms |
| | now | 0.5 | 0.1 | 0 ms | 11 ms |
| 60 to 70 ms | before | 478 | 209 | 40 ms | 63 ms |
| | now | 1.0 | 0.5 | 9 ms | 18 ms |
| 100 to 130 ms | before | 461 | 448 | 2,978 ms | 80 ms |
| | now | 275 | 7 | 456 ms | 24 ms |
| 100 to 130 ms, three frames of delay | now | 54 | 2 | 56 ms | 23 ms |

A frame of input delay is a frame less to play again after every reading, for 16.7 ms between a press and the game. On a PC half as quick (4 ms a frame) it is what makes the 60 to 70 ms line smooth: 245 late pictures with two frames of delay, 27 with three.

**On the PC, 22 December 2026.** Both players in windows on that one PC, from power-on into the arena: 4,900 frames at 60 a second, both steering all the time for the last 1,200. The host's number, then the guest's:

| Line, each way | Rules | Pictures more than 4 ms late | By more than half a frame | Time lost | The sound broke off |
| --- | --- | ---: | ---: | ---: | ---: |
| 30 to 35 ms | now | 14, 14 | 7, 7 | 87, 71 ms | 1, 1 times |
| 60 to 70 ms | now | 67, 38 | 29, 19 | 503, 277 ms | 5, 4 |
| 100 to 130 ms | before | 479, 465 | 412, 389 | 1,581, 1,387 ms | 23, 20 |
| | now | 327, 294 | 89, 97 | 1,096, 1,002 ms | 15, 14 |
| 100 to 130 ms, three frames of delay | now | 60, 77 | 12, 15 | 201, 136 ms | 2, 2 |

- **Two games on one PC cost each other time.** A frame played again took 2.4 to 2.8 ms there, and 1.8 ms with one game running. On the longest line 2.4 ms leave 275 pictures late on paper and 2.8 ms 487, about what came out; 1.8 ms leave 10. A match between two PCs should be nearer to that. Nobody has played one yet.
- **A PC is less even than paper.** About 14 pictures of each run are the game loading, as on the shortest line. On the middle one that leaves 53 and 24 late where the model has 3.
- **One frame more of delay** leaves a fifth to a quarter of the late pictures on the longest line.
- **One pair is missing from the table.** By the rules before, the 60 to 70 ms line had 878 and 803 late pictures and lost 11.5 and 8.6 seconds. The evening before it had lost 0.3 to 0.5 seconds with the same rules, so something else kept the PC busy in that minute.
- **Alone, going back after every frame** (`--rollback-check`), 5 of 599 pictures came late with 5 frames played again each time, and 85 with 8.

### Two kinds of core

That PC's processor has fast cores and slow ones. Alone in the arena, with five frames played again after each, a frame took 1.68 ms on the fast ones only, 2.44 ms on the slow ones only, and 1.92 and 1.86 ms where Windows put it, first and last of five runs. With Windows told not to hold the program back (`SetProcessInformation`, `ProcessPowerThrottling`) it took 1.73 ms.

On Windows the player now asks for that itself as it starts. It counts most when the window is covered or not in front: Windows may then also let a program's waits grow from 1 ms to 15.6 ms, and in a match the others would feel it. The measurement gave the same order from outside the program; the player's own call has not been timed yet.
