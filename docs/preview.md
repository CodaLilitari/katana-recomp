# Preview render requests

The CPU preview turns one tile-accelerator submission into an RGB image on the host. It runs during a headless trace. It never writes that image to emulated VRAM, opens a window, or changes the scheduled render interrupt. A preview is useful for finding a shifted texture or comparing builds. It cannot establish console accuracy, game speed, or what the video output would scan out.

## Try it without a disc

![Afterglow, an original scene with a lighthouse shining across a lake, a ringed planet and two wooded shores](images/afterglow.png)

*Afterglow* is an original test scene. [The generator](../tests/preview_demo.c) submits polygons and sprites through store queues, writes a radial alpha ramp into texture memory and sets the hardware registers. The lighthouse and its reflection use additive light. The near side of the rings is submitted before the far side. Depth and transparency determine where the arcs disappear.

From the toolkit root, use Python 3.10 or newer and a C11 compiler. The first command builds in a temporary directory, checks the image and prints a JSON summary. The second also saves a new file in an existing directory outside Git. Pick an unused filename.

```sh
python -B tools/preview.py demo
python -B tools/preview.py demo --cc clang --output ../afterglow.png
```

The example covers 350 tiles at 800 × 448, emits 9,309 triangles including six sprites, and samples 162,526 textured fragments. All 358,400 pixels receive a primary-buffer write. SHA-256 of the **RGB bytes** is `e70e65f493f373c5d05e5211d48d5221e97efd30aeb79400eb23a2702e8be17e`. [The Python tests](../tests/test_preview.py) independently decode this page's PNG and check those bytes. PNG compression may differ across hosts.

## Use your own trace build

[Build a runner](headless.md) with `--build-only`. Use the same local executable, load address, track directory, virtual cycle target and controller script that produced the trace you are investigating. Start with its `render_requests` count. Numbering starts at one and counts writes to `STARTRENDER`, independently of video frames or controller events. A trace with zero requests has no candidate.

For example, for a trace that reaches at least 30 requests within 200 million cycles, substitute your paths and target. On Windows use the runner's `.exe` name.

```sh
python -B tools/preview.py capture ../work/kr_headless ../work/boot.bin --disc ../work/tracks --request 30 --cycles 200000000 --output ../work/request-30.png
```

Omit `--disc` for a standalone program. Use `--script` for a [Maple script](maple.md), `--base` for a nondefault boot address and `--timeout` for a host deadline in seconds. Use a trusted local build. The helper clears inherited `KR_*` options and runs the program in a temporary working directory. Without `--output` it only prints metadata. It rejects a missing parent directory, an existing destination, a non-PNG suffix and paths in a source checkout. Keep private captures and input files outside the repository.

For a local report, import [`tools/preview.py`](../tools/preview.py) and pass runner stderr text, stdout bytes and a request number to `decode`. Its result is a pair of fields and RGB bytes. `png_bytes(fields, rgb)` checks the RGB digest again and returns an in-memory PNG. `destination(path, ".html")` applies the same outside-checkout checks to a proposed report name. Open that path in exclusive creation mode only after all frames pass.

### Compare several submissions in one run

Repeat `--request` in strictly increasing order to check up to 16 submissions without restarting the guest. For example, this prints three JSON lines in request order after verifying all three images. Single-image output still requires just one request.

```sh
python -B tools/preview.py capture ../work/kr_headless ../work/boot.bin --disc ../work/tracks --request 8 --request 9 --request 30 --cycles 200000000
```

Use `decode_many(log, payload, [8, 9, 30])` to obtain a list of `(fields, rgb)` pairs. The decoder reads each image by its declared dimensions, so a line break or a P6 header inside the pixels never splits a frame. It checks that request numbers match and cycles never go backwards. Equal cycle values are possible.

The runner keeps each selected image until the trace stops. Sixteen 640 × 480 images use 18.75 MiB of pixel storage inside the runner, plus the recorder and temporary rasterization buffers. The caller needs additional memory for the output. Every selected request must be reached and reconstructed before the runner starts writing. A failed write can still leave partial bytes on the pipe. Discard them on any error.

### Runner interface

For a custom harness, set `KR_CYCLES` and the following environment variables on the **runner**. They only exist in `KR_TRACE` builds.

| Option | Meaning |
| --- | --- |
| `KR_PREVIEW_REQUEST` | One to sixteen increasing decimal numbers from 1 through 4,294,967,295, separated by commas without spaces. Unset disables the recorder. |
| `KR_PREVIEW_RGB` | Omitted or 0 gives just a summary. Set to 1 with a request list to emit consecutive binary P6 images on stdout at a clean cycle stop. |

All trace lines stay on stderr. Read stdout as bytes. The P6 header uses ASCII with line feeds, width and height separated by a single space, then a maximum of 255. The payload is top-down RGB without row padding. The next header immediately follows its last byte. The Python helper checks the header, dimensions, length, counter relationships, nonblack count and 64-bit FNV-1a fingerprint before computing SHA-256. Both digests cover only the payload. Avoid shell redirection that treats native output as text.

A failed preview at a successful cycle stop returns status 4. The diagnostic includes `error=` and a reason. Check the process status before using any output. An unreached request, incomplete list, conflicting pointers, exceeded budget or output failure does not produce a successful preview. Other stop reasons keep their [normal status](headless.md#exit-status).

## How to read the numbers

- `request` and `cycle` locate the selected write. The end of the trace may be much later. `width` and `height` describe the tile grid. The framebuffer clip can be smaller.
- `segments` counts the initial list and its continuations. `regions` counts header visits, including multiple visits to a single tile.
- `triangles` counts emitted primitives before area, face and screen rejection. Each accepted sprite contributes two. `modifiers` counts skipped modifier records. `dual` counts two-volume headers decoded using area 0. Inspect `invalid`, `dropped`, `culled` and `offscreen` before comparing totals to the [whole-run counters](graphics-trace.md).
- `tested` counts candidate positions inside tile-clipped bounding boxes. `covered` counts samples that pass the edge rules. It equals `bad_q + depth_fail + missing + alpha_fail + writes`. Each sample with a failed texture read contributes once to `missing`. Successful textured samples count towards `sampled` even if punch-through alpha later rejects them.
- `writes` includes overdraw and writes to the secondary accumulation buffer. `sorted` counts deferred translucent fragments. `touched` counts distinct primary pixels written by geometry in flushed tiles inside the write clip. A write of black counts. `nonblack` is a separate count of final RGB pixels including the background. Neither value is a substitute for inspecting the image.

## From the FIFO to the image

1. [The recorder](../runtime/src/kr_scene.c) takes complete 32- or 64-byte parameters from the [device tracker](../runtime/src/kr_dev.c). Each `TA_LIST_INIT` starts a scene. Each `TA_LIST_CONT` begins a segment with its own object-list base, grid and allocation sizes. Reusing a base retires the prior scene that owned it. The tracker never infers readiness from a render interrupt alone.
2. On the selected request, read the region array from the linear 32-bit VRAM aperture. `FPU_PARAM_CFG` bit 21 selects five or six words per entry. An entry without lists that leaves its tile on the chip is passed over: Kamui puts one before all others ([why](maple.md#the-fourth-controller)). Fit every nonempty pointer against the expected start of that list for that tile and segment. For each earlier list, add its block size times its tile count. For this list add its block size times `y * columns + x`. Multiple matches or no evidence fail. The latest submission can belong to another buffer. This matches initial block locations without following overflow blocks.
3. [Geometry decoding](../runtime/src/kr_geometry.c) walks only completed strips, alternates the winding and uses the last vertex for flat shading. Sprites infer the fourth depth and UV by evaluating the planes through ABC. [Rasterization](../runtime/src/kr_raster.c) tests the edges at the FPU position, with top and left ties included. It uses separate TSP sampling positions for perspective-correct colors and UVs. User clip is taken from each global header, even when `Group_En` is clear.
4. The [capture path](../runtime/src/kr_capture.c) reads background, textures, palette and fog state synchronously. A nonzero background tag selects a compact, single-volume parameter record relative to `PARAM_BASE`. Interpolate its three vertices across the tile. The initial stored depth comes separately from `ISP_BACKGND_D`. A zero tag selects opaque black. Outside the write clip the host image stays black.
5. Draw opaque polygons, then punch-through, then translucent polygons. Honor the active-low clear and flush flags for consecutive visits to a tile. For automatic sorting, test reciprocal depth against the opaque surface and order surviving fragments per pixel from far to near, breaking ties in submission order. Presorted regions keep submission order. [Material math](../runtime/src/kr_material.c) applies color and blend factors with byte rounding. [Sampling](../runtime/src/kr_sample.c) wraps, mirrors or clamps each tap and reads [texture points](texture-points.md) at the largest level.

## Limits and checks

The recorder retains four scenes of at most eight segments and 65,536 parameters apiece. The live grid limit is 40 × 15 tiles of 32 × 32 pixels. A request allows up to 8,192 region entries, 131,072 stored triangles, 67,108,864 triangle visits, 33,554,432 sample tests and 65,536 deferred fragments per tile pass. These are host safety limits. The renderer expects consecutive passes ending in one flush per visited tile.

This is a software approximation. It uses double-precision planes, rounded color channels and a top-left coverage convention. It treats automatic transparency and punch-through as greater-or-equal depth tests and compares shaded alpha to the punch reference. It does not model fixed-point setup, early clip changes, shadow and modifier effects, secondary volumes, exact overflow chains, mip selection, trilinear passes, framebuffer packing, display timing or real-time presentation. Unsupported texture formats can leave holes. The sampler uses the largest mip level and approximates trilinear passes there. Compare against independent hardware evidence before promoting any of these choices to a fidelity claim.

`python -B tools/test_runtime.py` exercises the [recorder](../tests/test_scene.c), [geometry](../tests/test_geometry.c), [materials](../tests/test_material.c), [sampling](../tests/test_sample.c), [tile renderer](../tests/test_raster.c), [runner integration](../tests/test_trace.c) and the full Afterglow scene. The trace test includes a stale buffer, an interrupted packet, two requests that differ only in the alpha reference, binary output containing line-feed and carriage-return bytes, and unchanged device and watch reports with capture enabled.

## Hardware references

Page numbers refer to the public *Dreamcast/Dev.Box System Architecture* manual.

- [Pages 91–104](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=91) cover setup, region processing, backgrounds, transparency and punch-through. [Pages 113–123](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=113) describe sampling and fog.
- [Pages 174–198](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=174) describe parameter layouts, list allocation and region arrays. [Pages 203–211](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=203) describe depth, culling, shading and blending.
- [Pages 341–366](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=341) give the CORE and TA register layouts. [Table 9-4, issues 18 and 27](https://segaretro.org/images/7/78/DreamcastDevBoxSystemArchitecture.pdf#page=406) qualifies the clip rules on page 180.
- [KallistiOS PVR bit masks](https://kos-docs.dreamcast.wiki/group__pvr__bitmasks.html) and [Marcus Comstedt's PVR notes](https://mc.pp.se/dc/pvr.html) provide independent field and buffer references.
