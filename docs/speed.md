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
