# Reading a graphics trace

A headless run can answer three separate questions. Which memory did the CPU write? How did the tile accelerator frame those commands? Did the guest ask to start rendering? For a visual check, [preview one render request](preview.md) and compare its geometry counts and RGB digest separately. Neither method tests live display output.

## Operand cache RAM

The SH7750 can dedicate half of its operand cache to data. See the [Renesas SH7750 group hardware manual](https://www.renesas.com/en/document/mah/sh7750-sh7750s-sh7750r-group-users-manual-hardware), sections 4.3.6 and 4.3.7 and the CCR bit definitions. Katana uses the original SH7750 mapping.

[kr_core.c](../runtime/src/kr_core.c) checks virtual addresses from `0x7C000000` through `0x7FFFFFFF` before normal physical address translation. CCR at `0xFF00001C` must enable both the operand cache (bit 0) and its RAM mode (bit 5). Bits 11–0 select a byte within one of two 4 KiB banks.

| CCR bit 7 (OIX) | Bank bit | Example locations mapping to bank 0 | Example mapping to bank 1 |
| --- | --- | --- | --- |
| 0 | 13 | `0x7C000000`, `0x7C001000` | `0x7C002000` |
| 1 | 25 | `0x7C000000`, `0x7C002000` | `0x7E000000` |

This allows an 8 KiB scratch buffer starting at `0x7C001000` in normal index mode. Previously, writes fell through to the unmapped path and reads returned zero. Discarding these writes can zero out geometry before it reaches the graphics hardware.

The two banks start at zero. Disabled access follows the unhandled path. Cache tags, eviction, MMU faults, instruction fetches and the effects of cache invalidation on backing bytes are outside this model. The [memory tests](../tests/test_ocram.c) cover both modes, aliasing, disabled access, data widths, paired floating-point transfers and the end of a bank.

## Store queues

Set `KR_LOG_SQ=1` with a [trace build](headless.md) to summarize store-queue flushes at the stop. Regenerate C after changing the emitter. An ordinary prefetch outside the store queues does not count. The address is the bus destination after combining the queue address with its QACR. DMA traffic is separate.

Each row contains the guest `pref` instruction address, the minimum and maximum start addresses of 32-byte writes, and counts for queues 0 and 1. Rows are keyed by instruction and aligned 8 MiB address window. Endpoints do not imply contiguous coverage. For example, a single instruction can flush to main RAM on one call and to the polygon FIFO on another. Old generated code and direct calls to `kr_pref` lack instruction metadata and use PC zero.

The trace table holds 256 distinct keys. Once full, it continues counting known keys and reports the number of **flushes** missing from the table in `sq untracked`. A complete survey requires zero untracked writes. The trace retains no store-queue payloads.

## Tile accelerator

Both store queues and channel-2 DMA can reach `kr_ta_write` in [kr_dev.c](../runtime/src/kr_dev.c). The counters below describe the default FIFO tracker. A replacement FIFO must forward the same blocks to `kr_ta_track` to retain these measurements.

| Field | What it measures |
| --- | --- |
| `ta_blocks` | 32-byte writes to the polygon FIFO, including control words and continuation blocks |
| `polygons`, `sprites`, `modifiers` | Completed global parameters, separated by command and latched list type |
| `textured` | Polygon or sprite headers with the texture bit set |
| `vertices` | Completed vertex parameters, including sprites and modifier volumes. A parameter can describe more than one geometric point. |
| `strips`, `short_strips` | End-marked polygon strips and the subset with fewer than three vertex parameters since the previous strip end, non-vertex parameter or reset |
| `lists` | Ended lists containing vertex parameters, ordered opaque, opaque modifier, translucent, translucent modifier and punch-through |
| `orphans`, `invalid_lists`, `reserved` | Vertex parameters without an open list, headers in reserved list types and reserved command types |
| `partial`, `pending` | Two-block parameters interrupted by list reset, and whether a second block is still due at the trace stop |
| `nonfinite_xyz` | Completed polygon vertex parameters with at least one infinity or NaN in X, Y or Z. Counted once per affected parameter by inspecting exponent bits. |
| `render_requests` | Render-start requests, independent of geometry counts |

The continuation block of a 64-byte parameter is data. Its first word can resemble an end marker. The tracker counts a parameter only after its final block. A reset clears pending state and keeps cumulative counts. End of list clears the latched vertex size. End of strip keeps it for another strip under the same header. Short strips remain measurable even if all positions are finite. These counters cannot establish visibility, correct clipping, texture contents, depth ordering or draw-call correctness.

For field definitions see the KallistiOS [parameter masks](https://kos-docs.dreamcast.wiki/group__pvr__bitmasks.html) and [primitive headers](https://kos-docs.dreamcast.wiki/group__pvr__primitives__headers.html). The [trace fixture](../tests/test_trace.c) mixes both block sizes, false end markers in continuation data, all five list types, nonfinite coordinates, resets, orphan and reserved inputs. It also forces collisions and overflow in the queue trace.

### How to reconcile the geometry line

Read `ta geometry` at the same stop as the parameter counts. Only complete
polygon vertex parameters contribute. A sprite or modifier parameter has
a different layout. The tracker retains two preceding positions and one
pending position. It writes aggregate counts to the trace.

An end-of-strip (EOS) vertex commits a strip. For example, two ordinary
vertices followed by EOS yield one candidate. If a user clip command
intervenes before EOS, the first two vertices are discarded and EOS
starts and ends a one-vertex strip. Neither part contributes a triangle.
See [System Architecture, pp. 179 and 190](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=179).

| Field | What to include |
| --- | --- |
| `complete_strips` | EOS strips with at least three vertices |
| `short_one`, `short_two` | EOS strips of exactly one or two vertices |
| `interrupted_strips`, `dropped_vertices` | Unfinished strips discarded by a completed non-vertex command or list reset, and their total vertex count |
| `open_vertices` | Fully assembled vertices still awaiting EOS at the trace stop |
| `triangle_candidates` | Sum of `n - 2` for each complete strip of length `n` |
| `nonfinite_triangles` | Candidates with a nonfinite X, Y or Z on any of the three vertices |
| `zero_area_xy` | Remaining candidates whose two XY cross-product terms compare equal in double precision, without a tolerance |
| `repeated_xy` | Subset of zero-area candidates with at least two equal XY positions. Signed zeros compare equal. A triangle with three identical positions counts once. |

The nonfinite and zero-area categories are disjoint subsets of the total candidates. A
zero-area triangle can be part of a strip connector. Keep it in the total
when checking the following identities.

```text
strips          = complete_strips + short_one + short_two
short_strips    = short_one + short_two
polygon_vertices = triangle_candidates + 2 * complete_strips
                 + short_one + 2 * short_two + dropped_vertices + open_vertices
```

An unfinished 64-byte vertex has no entry in these sums. Check `pending`
and `partial` separately. The [synthetic trace](../tests/test_trace.c)
covers nonfinite positions in overlapping triangles, collinear points,
dual-volume headers, multiple strips per header and interruption paths.
Run `python -B tools/test_runtime.py` to check the emitted counts.

### Texture references

The `ta textures` line describes references in completed global parameters.
No texture bytes or addresses are printed. For optional sample counts see [probing live memory](texture-points.md#probe-live-memory). These counts include headers
that never receive a vertex. Repeated headers count again.

* `slots` counts one texture control word (TCW) per textured polygon or
  sprite header, plus `secondary` for a second volume. The TCWs are at
  offsets 12 and 20 in the first block. On a sprite the second location
  is color. Modifier volume headers have no TCW. A split header only
  counts after the second block arrives.
* `invalid_dual` counts textured polygon headers that request two volumes
  without the shadow bit or with floating-point color. Only the primary
  slot is counted in these cases.
* `bases` counts distinct raw TCW address fields across the run. Each is
  an eight-byte unit. A 256 KiB bitmap covers all 21 bits in trace builds.
  `high` counts references starting at or above 8 MiB. A low base alone
  cannot show whether an entire texture fits or has been uploaded.
* `linear` counts non-twiddled slots and `stride` the subset selecting
  the programmed stride. On paletted textures these bits select a palette.
  `mip` counts mipmapped twiddled slots. `vq` counts the compression flag
  independently, so the two counts can overlap. For VQ the base refers to
  the codebook.
* `formats` lists eight raw format counts in order. They are ARGB1555,
  RGB565, ARGB4444, YUV422, bump, 4-bit palette, 8-bit palette and reserved.
  The hardware treats the last encoding as 1555. The trace keeps it separate.

The sum of the format counts equals `slots`, which also equals
`textured + secondary`. A single base can hold different data at different
times. Use the counts for deciding which layouts need support. They cannot
establish how many unique images were sampled.

See [System Architecture, pp. 184-185](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=184)
for global parameters, [pp. 212-213](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=212)
for the TCW and [KallistiOS texture formats](https://kos-docs.dreamcast.wiki/group__pvr__txr__fmts.html)
for the equivalent format flags.

## Transfer bounds

Channel 2 moves 32-byte blocks with a maximum of 524,288 blocks per transfer. See [Dreamcast System Architecture, p. 52](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=52). For zero, misaligned or oversized byte counts the runtime clears the start bit and leaves the source, length and completion flags untouched. This is a bounded failure policy for invalid inputs. It prevents wraparound of the synchronous transfer loop. See [the DMA tests](../tests/test_dev_dma.c) and [YUV path](yuv.md).
