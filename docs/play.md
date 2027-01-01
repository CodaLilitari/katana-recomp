# The play front end

**Installing a game?** Follow the illustrated [OpenDemolition setup guide](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/play.md#one-time-setup) or [OpenMKGold setup guide](https://github.com/CodaLilitari/OpenMKGold/blob/main/docs/play.md#one-time-setup). Those launchers handle disc extraction and building. This guide covers Katana's standalone player and manual builds.

`runtime/play` provides GPU rendering, [keyboard, mouse and gamepad input](input.md), [sound](#sound) and host pacing for C ports and recompiled programs.

It needs [SDL3](https://www.libsdl.org) (zlib licence) and an OpenGL 3.3 driver. Nothing from SDL or OpenGL is vendored here. SDL3 is the current SDL line; its audio streams and GPU API are what the sound work and a later renderer will build on.

## Build and run

For a complete port, use the game’s installer or [the standalone build instructions](standalone.md). Only a reference or mixed build uses the boot-file commands below. Keep generated files outside the checkout as for [headless builds](headless.md).

```sh
python -B tools/play.py ../dc-work/boot/1ST_READ.BIN --scratch ../dc-work/builds
PATH_TO/kr_play ../dc-work/boot/1ST_READ.BIN --disc ../dc-work/tracks
```

- **Linux and macOS:** install the SDL3 development package and `pkg-config` finds it. If your distribution has none (Ubuntu 24.04, for example), [build SDL3 from source](https://wiki.libsdl.org/SDL3/README-cmake), install it to a prefix outside the checkout and pass that prefix with `--sdl`.
- **Windows:** download an SDL3 development archive from the [SDL releases](https://github.com/libsdl-org/SDL/releases) (`SDL3-devel-…-VC.zip` for Clang, `…-mingw.zip` for GCC), unpack it outside the checkout and pass its folder with `--sdl`. The build copies `SDL3.dll` next to `kr_play.exe`.
- **Windows from Linux:** `--cc x86_64-w64-mingw32-gcc --sdl DIR` with the unpacked `mingw` archive cross-compiles the same program.
- The build is optimised (`-O2`) and has no tracing. On two cores Demolition's 30 MB of generated C takes a little over a minute.
- **To hand it out:** a program with recompiled code in it is made from the game. [`--translate`](translate.md) builds one that has nothing of the game, and translates the player's own disc as it starts.

For a **mixed** build on the [frame clock](port.md), pass `--define KR_FRAME_CLOCK` and the game’s waiting loops with `--waits PATH`. The latter can be repeated. Use the same `KR_PATIENCE` as in port checks. The [standalone build](standalone.md) selects the frame clock itself and has no translated waits. Changes to clock policy or program identity separate online sessions.

`--scale N` multiplies the internal resolution from 1× to 8× (default 2, so 1280 × 960 for a 640 × 480 game). `--msaa 0|2|4|8` enables multisample anti-aliasing on an offscreen renderbuffer resolved cleanly to the frame texture (default 0, off). `--aspect 16:9` gives the picture [another shape](#the-pictures-shape), and `--aspect window` that of the window. `--fullscreen` starts full screen. None of these affect the game's state, snapshots or online play. `--no-port` runs the recompiled routines where the game has [its own code in C](port.md).

| Input | Controller |
| --- | --- |
| Arrow keys or W A S D | D-pad |
| J (or Space), K, U, I | A, B, X, Y |
| Q, E | Left and right triggers |
| Enter | Start |
| Every gamepad connected | Buttons, D-pad, left stick and triggers as labelled |
| Tab (hold) | Fast forward |
| F5, F9 | Save the game's state, load it back ([below](#save-states)) |
| F8 | Another view, in a game that has one (`kr_overlay_register_view_key` in [kr_overlay.h](../runtime/include/kr/kr_overlay.h)), unless the bindings use the key |
| F10, F11, F12, Esc | Let go of or take the mouse, full screen, save the frame as `katana-frame-NNN.ppm`, quit, or [what the game wants there](input.md#menus-that-can-be-pointed-at) |

That is the built-in table. `--bindings FILE` changes it and can give the mouse a part: buttons, the wheel, and steering. [Keyboard, mouse and gamepads](input.md) has the file format, how the mouse steers and how all of it is checked. A game project keeps the file that suits its game.

### The picture's shape

A console's picture is 4:3. `--aspect W:H` makes it wider, up to four times as wide as high. It is as high as before, and there is more to the left and to the right: for 16:9 a picture of 640 by 480 pixels becomes one of 854 by 480, and nothing is stretched. With `--aspect window` it always has the window's shape, or the screen's. `--wide` is `--aspect 16:9`. A shape that is narrower than the picture's own leaves that as it is.

**What is seen beside the picture** depends on the game.

- *Whatever it draws there anyway.* Games leave the edges to the graphics chip, so a room often goes on behind them. What covers the picture from its left edge to its right one and has no texture, as when the screen goes dark, covers the rest as well. Things that a game leaves out because they lie outside its picture are missing, and films and still pictures have black at both sides.
- *What it draws for this.* The C of a [native build](standalone.md) can draw a picture twice: once as ever and once for the window, with all that belongs there ([`kr_picture_aside`](../runtime/include/kr/kr_picture.h)). The second time is [undone](state.md#aside), so the game never finds out, two players online can have windows of different shapes, and a snapshot can be loaded in another one. OpenDemolition draws its matches like that.

What is drawn aside can also be *something else* than the game's own picture, in a window of any shape: in OpenDemolition's matches online each player sees one view on the whole screen, while the game itself draws the views of all of them. Such a picture brings its own palette and its own edges (`kr_picture_differs`). If it takes the place of two of the game's, as where that has a picture for each half of the screen, the second one is left out (`kr_picture_leave_out`).

`kr_picture_keep` is for a game that copies the screen into a texture, for the next screen to begin with. What the window has at that moment is kept, and what is drawn aside can have it as a texture: as wide as it was, and as sharp.

In the renderer, pictures that are drawn aside go into a recorder of their own and are numbered. Those that the game begins next have these in their place, one for one, and take everything else from the game's own: registers, palette, fog, the plane behind it all. Only a palette and edges can be the picture's own. After a snapshot has been loaded nobody has drawn anything aside for the pictures that are on their way. So they are left out until the next one comes, or for a tenth of a second if none does. The program says at the end how many pictures it drew for this window alone, and how many it had to leave as they were. Only those of frames that are played again unseen are not drawn aside, so the second number should be 0.

### Optional picture and sound

- `--surface-filter N` selects 2×, 4×, 8× or 16× anisotropy on original textures. The default is 0 (off). Only opaque-list draws requesting mipmaps and smooth sampling qualify. The GPU generates levels from the decoded base image on first use after each upload. The player keeps the same base sampler for other draws, skips YUV and keeps texture packs on their own samplers. Hardware limits cap the requested level. Without anisotropy support the filter uses trilinear sampling. The log reports the applied level and counts of images and batches. This setting changes the internal GPU image before presentation.
- `--hd-picture` filters the completed colour buffer once as it is fitted to the window. The [presentation shader](../runtime/play/kr_present.h) uses clamped cubic reconstruction when enlarging, area weights when reducing by up to 3× and a bounded grid for smaller windows. At or above the internal resolution, it softens high-contrast staircase corners when the neighbours agree. Aspect ratio, game readback, overlays in the render target and the next render request keep their existing paths. Shader failure falls back to the regular blit.
- `--linear-light` treats completed RGB values as sRGB when downsampling. Decode to linear light, weight by the area covered by each source pixel and encode back to sRGB. For reductions beyond 8× on either axis it samples a bounded 8 × 8 grid. Equal-size and enlarged images keep the ordinary HD filter. This is a display choice. It cannot change blending in the game.
- `--sharpen N` adds local contrast after scaling, from 0 (off) to 100. Try 20 first. Four neighbouring samples set the range of each channel and the effect fades at high contrast. The radius is a display pixel when shrinking and a source pixel when enlarging.
- Both adjustments default to off. Enabling either requests the HD pass. `--hd-picture --no-linear-light --sharpen 0` keeps its earlier appearance. `--no-hd-picture` clears both adjustments and goes back to the regular blit. Command-line options follow `options.txt` and apply in order.
- `--hd-cinematics` reconstructs compatible movie textures at 1440 × 1080. `--4k-cinematics` uses 2880 × 2160. Both are optional and independent of the window filter. The game still draws the movie into the internal frame at the chosen render scale. See [Movie surfaces](#movie-surfaces).
- `--present-shot FRAME=FILE.ppm` records the window back buffer at a vertical blank just before swap, including any black bars. `--shot REQUEST=FILE.ppm` still captures the internal render at a render request. The counters differ. F12 uses the presented view with HD picture enabled.
- `--hd-audio` selects the [48 kHz stereo mix](aica.md#optional-hd-output). `--ramp 2` separately smooths level, send and pan jumps over 2 ms. `--preload-chd` asks libchdr to cache a compressed image before play. Allow extra startup time and RAM equal to the file size. The upper limit is the smaller of 1 GiB and an eighth of installed RAM. Other disc formats, over-budget images and allocation failures use normal reads.
- For packs on a slower drive, `--textures FOLDER --preload-textures` uploads one image at a time before the first frame. It keeps the GPU objects by digest across changes of texture address, without keeping a decoded copy of the whole pack in RAM. The progress bar uses the window only. Press Esc to skip the remainder. The limit of 2 GiB counts RGBA8 texels and their mipmaps, excluding driver overhead and the renderer's other buffers. Images that did not fit can still load in play. Prefer ordinary streaming on a smaller GPU.
- Command-line options follow `options.txt`. The corresponding overrides are `--no-hd-audio --ramp 0 --no-preload-chd --no-hd-picture --no-hd-cinematics --msaa 0 --surface-filter 0 --no-textures --no-preload-textures`.

#### Movie surfaces

[The detector](../runtime/play/kr_cinema.h) looks for a single opaque, axis-aligned pair of triangles with constant depth and a clamped, linear, strided UYVY texture. The quad must cover the stride and use whole 16-line blocks from the top. The two rows of each pair must share chroma, as they do after hardware conversion of a 4:2:0 frame. It copies just the visible rows from the two banks of video memory. Other layouts use the regular texture cache.

[Two GPU passes](../runtime/play/kr_cinema_gl.h) reconstruct the colour with luma guidance and enlarge it with bounded, edge-aware interpolation. They replace only the movie texture for that draw, ahead of pack lookup. To dump the original frames, disable movie filtering. The game controls the shape, position, modulation, overlays, audio and timing. There is no video file lookup or extra playback clock. Repeated bytes reuse the previous output. A missing surface, a dimension change, a failed render, a state load or an unseen replay discards the filter's history. The game-visible CPU readback and the contents of saved states are independent of these buffers.

If a shader, allocation or framebuffer fails, the player reports it and uses regular textures. A successful opt-in reports movie draws and fresh reconstructions separately at exit. The CPU-only `cinema` suite in `tools/test_runtime.py` exercises the layout and byte checks.

### Saves

`--memory FOLDER` plugs in [memory units](maple.md#memory-units) kept in that folder, which is made if it is missing. `A1.bin` is the unit in port A, made and formatted the first time; `A2.bin` and `B1.bin` to `D2.bin` are used if they are there, a port's once it has a controller. A game saves and loads through them as it would on the console, with its own save library over the bus or with [Katana's native one](backup.md) if the build has it; either way the units are the same files. Without the option the game finds no unit, which is what the [checks](#checking-it) and the reference cases assume. `tools/test_play.py` checks that the folder and a formatted unit are made, and that a unit put there is used.

### Online

`--host PORT` and `--join HOST[:PORT]` play a game's multiplayer modes with others over the internet, one controller each, in lockstep, or with `--rollback FRAMES` going on with guesses and playing frames again when one was wrong: [online.md](online.md).

### Save states

F5 saves the whole machine in `states/quick.state` and F9 loads it back, each at the next [safe point](state.md#safe-points), which comes after every vertical blank (or [soon after that](state.md#c-that-waits), if a routine of a port waits there): the game goes on from exactly where it was, sound and picture included. `--states FOLDER` keeps the file somewhere else. `--load-state FILE` starts from a snapshot, and `--save-state N:FILE` writes one at the Nth frame's safe point; `KR_STATE_HASHES=FILE` writes each safe point's fingerprints as the [headless runner](state.md#the-headless-runner) does. A snapshot belongs to one build: another build, or the same one with other options, refuses it and says so. Memory units are not part of it, as a real one would not be. One saved by a run without sound (`--mute`, `--unthrottled`) can be loaded with sound: the mixer makes up for what it did not mix, unheard, within the frame that loads it. [state.md](state.md#the-play-build) has what the front end adds and how it is checked.

## Player mode

Started without a boot executable, the program is a game to hand to players. It runs as `kr_play [DISC] [options]`, or with nothing at all:

1. **The disc.** A `.chd` or `.gdi` image ([disc-images.md](disc-images.md)) or a track folder, named on the command line (dropping an image on the program does this on Windows) or with `--disc`. Without one it takes the path in `disc.txt` beside the program, then the only image in the program's folder or in a `disc` folder there, and else opens a file dialog and keeps what was picked in `disc.txt`.
2. **The check.** It reads IP.BIN and the boot file the disc names, and plays only if the boot file's SHA-256 is the one the build was made from (`kr_boot_sha256`). Otherwise it says which disc it found (from IP.BIN) and which it needs.
3. **Options.** `options.txt` beside the program holds options as on the command line, any number to a line, `#` starting a note; paths in it are relative to the program's folder, and a bindings file or texture pack it names that is not there is left out. The command line comes after it and wins. Online, memory units named there are left out (every machine starts the same).
4. **The log** goes to `last-run.log` beside the program, and what stops the program is also shown in a message box. `KR_PLAY_NO_BOXES=1` turns off the boxes and the dialog, for checks.

`tools/play.py` makes such a program for players with `--name` (the window, the boxes), `--disc-name` (the disc named when the wrong one is given), `--define` (a game's own build switches), `--gui` (on Windows, no console window) and `--allow-warnings` (do not stop at a compiler warning: an installer that builds on players' computers meets compilers nobody here has tried). With a boot executable on the command line the program behaves as before, and only warns if that executable is not the one its code was made from.

**How far it is checked** (15 December 2026). On Linux, under Xvfb, OpenDemolition's play build ran the staged drive script for 4,700 frames twice: in player mode from the game's CHD, and the old way from a track folder. Every one of the 4,699 lines of `KR_STATE_HASHES` was the same, and the same as the build from before this change gave. Not yet: Windows, a run from a GDI in player mode (the GDI reader was checked sector by sector, [disc-images.md](disc-images.md)), and the dialog and message boxes on a desktop.

## Offline control over stdio

For a player built with a disc name, run `kr_play game.chd --agent-stdio --mute --unthrottled` in an empty working directory. Supply your own disc path. The hidden SDL window needs an OpenGL display. This mode skips player settings and physical controllers, mutes audio and disables networking. See [the player loop](../runtime/play/kr_play.c) and [OpenMKGold’s MCP client guide](https://github.com/CodaLilitari/OpenMKGold/blob/main/docs/agent.md).

Send one command per line on standard input. Read the JSON response before sending the next command. The optional game observer supplies the `game` object.

| Command | Result |
| --- | --- |
| `state` | Read the current virtual frame, render count and game observations. |
| `step 12 4 0` | Hold A on port 1 for twelve frames. Port 2 is neutral. |
| `step 30 0 0` | Release both controllers and advance thirty frames. |
| `shot` | Write the current frame to `frame.ppm` in the working directory. Copy it elsewhere before the next capture. |
| `quit` | End the session. |

A step accepts 1 to 7,200 frames and two decimal controller masks. The low sixteen bits are the Maple buttons. Add 65,536 for the left trigger or 131,072 for the right trigger. Both sticks stay centered.

## How it fits the runtime

A front end attaches a [`kr_host`](../runtime/src/kr_host.h) before calling the boot entry. The device layer then calls back on the guest thread:

| Hook | When | What the play front end does |
| --- | --- | --- |
| `vblank` | every vertical blank, before the controller is read | shows the frame, waits for the next 1/60 s, reads host input (online it reads and sends it first) |
| `ta_begin`, `ta_parameter` | tile accelerator initialised or continued; each completed parameter | records the scene ([kr_scene.c](../runtime/src/kr_scene.c)) |
| `pvr_write` | writes to `PT_ALPHA_REF` and `HALF_OFFSET` | tells a written zero from the reset value |
| `render` | a write to `STARTRENDER` | draws the recorded scene on the GPU |
| `picture_pass` | [native code](../runtime/include/kr/kr_picture.h) begins a pass of a picture | records it under the picture's number |
| `beside`, `picture_aside` | native code wants to know how much wider the window is, and draws [a picture for it](#the-pictures-shape) | answers, and records that one apart from the game's |
| `picture_differs`, `picture_leave_out` | what is drawn aside is something else than the game's own picture | takes that one's palette and edges, or shows nothing in the place of one of the game's |
| `picture_keep`, `picture_is_kept` | native code copies the screen, and draws with it | keeps the window's picture as a texture |

With no host attached every hook is skipped, so headless runs behave exactly as before. A host must not change anything the game can observe except through the controller ([kr_maple.h](../runtime/include/kr/kr_maple.h)), which is sampled once per vertical blank. A run therefore stays a pure function of the disc and the per-frame input, which is what save states and online play will rely on. `KR_MAPLE_SCRIPT` ([maple.md](maple.md)) still works and is combined with live input.

**Pacing.** The virtual clock is exactly 60 frames per second of 3,333,333 cycles. The front end sleeps at each vertical blank until the next 1/60 s of host time ([`kr_pace.h`](../runtime/play/kr_pace.h)). More than 4 ms late, it starts again from "now" instead of racing to catch up; online with rollback [the rules differ](online.md#rollback). Demolition's logic runs about ten times faster than real time on one modest core, so there is plenty of room.

**The display.** Pictures wait for the display's own beat, so that none is shown in two halves (`--no-vsync` leaves that out). A display with fewer than 60 pictures a second would hold the game up with it, as many a 4K television does over HDMI, where Windows may have set it to 30 Hz. So the game waits only for one that says it shows 59 or more, and goes on at its own pace on any other. Should a display not say so, or say something else than it does, that shows: when 28 of the last 32 frames took more than a millisecond too long, the game stops waiting too. It looks again when the window comes to another display or the display changes its rate. The log says how many pictures the display shows, at the start and whenever that changes.

This came from Andrei's PC on 22 December 2026. At 30 Hz nearly every frame of every build was late, v0.4.0's too, and the sound started again 278 times in ten seconds. With the television at 60 Hz, 1 of 599 frames was late. The rule for slow frames is tested on a made-up clock ([`tests/test_pace.c`](../tests/test_pace.c)), and nobody has played on a 30 Hz display with it yet.

## The GPU renderer

[kr_gl.c](../runtime/play/kr_gl.c) draws one render request from the same inputs as the [CPU preview](preview.md), which remains the reference: the recorded parameters, the region array, texture memory and the PowerVR2 registers at the request. `kr_scene.c` and `kr_geometry.c` produce triangles with their ISP/TSP words; the renderer maps those onto GPU state and one shader pair.

- **Positions and perspective.** Vertices arrive in screen space with `q = 1/w`. They go to the GPU as clip coordinates `(x·w, y·w, 0, w)`, so colours and texture coordinates get the same perspective correction as the hardware's plane equations.
- **Depth** is `q` itself, larger is nearer. The fragment shader writes `q / (1 + q)` into a 32-bit float depth buffer, which keeps the order and the precision far away. The background depth (`ISP_BACKGND_D`) is the clear value.
- **Lists and passes.** Each pass draws opaque, punch-through, then translucent polygons. The k-th region header for a tile belongs to pass k, and a pass draws, per list, the segment most of its tiles point at; depth is cleared between passes when the headers ask.
- **Shading, blending, fog, colour clamp** follow `kr_shade`, `kr_blend` and `kr_fog` in the reference, including the fog table.
- **Textures** are decoded with the runtime's own reader ([kr_texture.c](../runtime/src/kr_texture.c)) into RGBA and cached. A hash of the source bytes (and the palette entries, for paletted formats), checked once per frame in use, catches uploads and movie frames.
- **Internal resolution** is the tile grid's size times `--scale`, and wider if the [picture's shape](#the-pictures-shape) is. The window shows it letterboxed. A clip that leaves out only the grid's last column or row, as Demolition's does, counts as one that goes up to the edge if there is something beside it.
- **Frame buffers and parts of a picture.** The renderer keeps an image for each frame buffer the game draws into, up to three. A render only writes inside the frame buffer's clip (`FB_X_CLIP`, `FB_Y_CLIP`), and the rest of that image stays. Demolition draws the four views of three or four players in two renders, one for each half of the screen. Until 23 December 2026 each of them was taken for a whole picture, so the window showed the two halves by turns with nothing in the other one. On the console neither is seen before both are done. Nothing says after the first render that a second one follows, so a picture is expected to have as many parts as the one before it, and until they are there, or a tenth of a second has gone by, the last whole one stays in the window. `KR_LOG_SHOWN=1` prints at every frame which render's picture that is.

Known differences from the reference:

| Feature | Status |
| --- | --- |
| Per-pixel sorting of translucent polygons | Sorted per triangle by mean depth, submission order on ties |
| Modifier volumes, two-volume polygons | Not drawn (area 0 only); counted as `unsupported` |
| Secondary accumulation buffer, "outside" user clip | Ignored; counted as `unsupported` |
| Bump maps | Not decoded |
| Triangles with a vertex at or behind the eye plane | Skipped; counted as `dropped` |
| Mip-map selection | Largest level only, like the reference; a [texture pack](#texture-packs)'s images have mipmaps of their own |
| Framebuffer writes that bypass the tile accelerator | Not shown |
| A frame the game reads back from video memory | Drawn again by the CPU's reference renderer and written there when the game reads it (below) |
| Sprites, and polygons laid out like them, above `--scale 1` or with `--msaa` | Drawn over the pixels they cover at scale 1, not the finer ones they would cover (below) |

The program prints these counters when it exits.

**Above `--scale 1`, or with `--msaa`, a sprite covers the pixels it covers at scale 1.** Games draw text and other flat art as sprites, often at fractional positions and sizes, and the console shows a pixel of a sprite only when the pixel's centre lies inside it. Demolition's menu text has slivers between some letters, 0.4 pixels and no texels wide, that cover no centre at 640 × 480 and draw nothing. At `--scale 2` each covered a column of half-pixels and showed as a thin line after a letter. So there the renderer moves a sprite's corners to the scale-1 pixel edges around the centres it covers, and evaluates its depth and texture coordinates from its own planes there ([`kr_sprite.c`](../runtime/play/kr_sprite.c), tested by `tests/test_sprite.c` with 15 deliberate faults each noticed). It also keeps the sprite's samples half a texel inside its texture rectangle, which the moved edges could otherwise reach past. On 15 December 2026 that removed the lines from the three Demolition frames compared at `--scale 2` (choosing an arena, choosing a contestant, and a battle's "Boba Fett Targeted"), and left a frame at `--scale 1` the same byte for byte. Polygons are left as they are: finer detail is what a higher scale is for. The one exception (31 December 2026) is a rectangle that lies flat on the screen with its left upper corner on a whole pixel, as games lay out pictures and displays with ordinary polygons too. Demolition ends all of those 0.4 of a pixel early. At 640 × 480 that is still the same pixel, but above it there was a thin black line in the picture of the loading page, where its two parts meet, and the radar and the gauges had no last column and row. What moves freely is hardly ever on a whole pixel, and stays as fine as it was. The first diagnosis of the slivers, the same day, blamed bilinear filtering at sprite edges; Demolition's text is point-sampled, and `--probe` on a line found the slivers.

**A game that reads its frame back gets it.** The console's renderer writes each frame into video memory, and a game can read it from there. Demolition copies the frame on display into main memory and draws it as a texture while the next screen starts: it tilts away after the memory-unit question, and folds down when a level begins. Frames here are drawn on the GPU and never reach video memory, so that copy came out black. So after each render the play build keeps what drew the frame, for the address it was drawn to: a digest of the lists and every register the [CPU preview's](preview.md) reference renderer reads, palette and fog table included, about 4.6 KB. When the game first reads that memory, the runtime calls the front end's `frame_read` hook ([kr_host.h](../runtime/src/kr_host.h)), which draws the frame again with the reference renderer, at the tile grid's size, from the same lists, and writes it there in the frame buffer's format (`FB_W_CTRL`). Drawing it costs some 100 ms of CPU, once per frame read; nothing is drawn for a game that never looks. The GPU's own picture was used until later on 15 December, and it differed between GPUs and with `--scale`: a few pixels a step apart, which is enough for two machines' fingerprints to part ([state.md](state.md)). This one is the same everywhere. If the lists that drew the frame are gone by the time it is read (the game has sent others for the same place since), video memory is left as it was, and the exit report says so. This hook is the one exception to the rule that a front end changes nothing the game can see but its controllers, which is why what it writes must not depend on the machine. The headless runner attaches no front end, so its runs, and the 21 reference cases, are unchanged. [`tests/test_host.c`](../tests/test_host.c) checks the runtime's side; 13 deliberate faults in it each make the test fail. Found on 15 December 2026, when the frames after both of Demolition's transitions were black.

## Texture packs

A texture pack draws images of your own, at any size, in place of the textures a game draws. `--dump-textures FOLDER` writes the game's textures as it draws them, each once, as PNG images named for a pack. Copy the ones you want to change into another folder, paint over them at whatever size you like, keep the names, and play with `--textures` pointing at that folder:

```sh
kr_play 1ST_READ.BIN --disc TRACKS --dump-textures textures-as-drawn
kr_play 1ST_READ.BIN --disc TRACKS --textures my-pack
```

- **The name is what matters.** A dumped texture is `WIDTHxHEIGHT-DIGEST.png`, for example `128x128-3ab5855cabaadc75.png`. A pack image needs only the digest at the end: `gauge-3ab5855cabaadc75.png` works, and so do subfolders, since the pack is read from its folder and every folder below it. Sixteen hex digits, then `.png` in any case; a seventeenth hex digit makes it no pack image. Two images for one texture: the path that sorts first is used, and the start-up line counts the other.
- **The digest is of the texture as decoded**: 64-bit FNV-1a over its width and height (32 bits each, little-endian), then its texels, top row first, as ARGB8888 in four little-endian bytes (blue, green, red, alpha). It does not depend on where in texture memory the game put the texture, or on which of the hardware's layouts it used (twiddled, VQ, paletted, strided). A texture drawn with another palette is another texture, so a gauge whose colours the game changes has a digest for each set of colours.
- **Images** are RGB or RGBA, any size up to 8,192 a side. The game's texture coordinates are fractions of the image, so an image four times the size lines up with the original. Keep the alpha where the original has it. Each image gets mipmaps, so it stays smooth when it is drawn smaller than it is, and is filtered anisotropically, up to 16 samples, where the driver can (the start-up line says how many): without that, ground seen at a glancing angle came out far blurrier than the console's single level of the same texture, as Demolition's Desert track did with a 4× pack. The game's choice of point or bilinear filtering is kept.
- **What is written**: every texture the first time it is decoded, and never one a pack replaced or has an image coming for. A texture decoded again in the same place within 30 render requests is a movie's or an animation's next frame: it is written only once it has stayed the same for a request. A texture already in the folder is left alone. A copy of a [frame the game read back](#the-gpu-renderer) is left out: it is what this machine's GPU drew, so another machine never draws its digest, and a pack has no use for it. A texture is taken for one when, from its top row down and as far as the frame goes, its texels are the frame's from some column on, within the 16-bit formats' rounding, in nine of ten rows checked and nine of ten texels of each; textures smaller than 8 × 8 or in fewer than four colours never are (`kr_texpack_frame_copy`). The exit line counts them.
- **The list.** The folder also gets `textures.tsv`, a line for each texture written saying how the game draws it, gathered from every use; each run adds to it. Its columns, separated by tabs: the file name, width, height, the texture format (`565`, `1555-vq`, `pal8-4444` and so on: the TCW's format, the palette's for a paletted one, `-vq` if compressed), how it wraps across and down (`repeat`, `mirror`, `clamp`, or several separated by commas), which lists draw it (`opaque`, `translucent`, `punch-through`), whether its alpha is ever `seen` (not where the polygon ignores it, nor on the opaque list unless the texture blends by it), and its filters (`point`, `bilinear`). A tool that remakes the textures needs exactly that: whether edges must still meet, and whether alpha matters.
- **Which texture is that?** `--probe X,Y` with `--shot` lists the polygons covering a pixel, and now each one's `digest=`. With `--dump-textures` as well, it also writes the textures under that pixel, whatever they are. That is how to catch one whose colours change all the time.
- **Optional filter tags.** For a 4× replacement, prefix its filename with `kr-gradient-` to reduce low-contrast stipple in an opaque gradient or `kr-coverage-` to soften a binary alpha contour. Both preserve the digest suffix. [The filters](../runtime/play/kr_texpack.c) act on decoded pack pixels in memory. They skip partially transparent images. Avoid tagging text, thin lines, stars and detailed artwork. Untagged images need no change.
- **Cost.** With neither option there is no digest to compute. One or two background readers prioritize visible textures, then read ahead in index order up to 90% of a 320 MiB decoded image cache, evicting the least recently used images first. This budget excludes images being read and GPU storage. To avoid a large burst, the player normally uploads up to 4 MiB of replacements per vertical blank, allowing one oversized image by itself. Originals remain visible until a replacement is ready. For repeatable captures, `--wait-for-textures` reads on demand, waits for each replacement and bypasses the upload budget. That mode keeps an eighth of system memory for images, bounded to 512 MiB through 2 GiB. See [the upload and cache tests](../tests/test_texpack.c). The run reports both at exit.

```text
katana-recomp: texture pack my-pack: 346 images
katana-recomp: texture pack: 721 textures drawn from it (12 first drawn as they were, until their image was ready), 346 images read (0 could not be) in 5272 ms on 1 threads, 335 of them before they were drawn
katana-recomp: 1 textures written to dumps; 11 copies of a frame the game read back left out; 1551 in its list
```

  With `--wait-for-textures` the first line ends "in N ms, waited for" instead. `KR_TEXTURE_READ_DELAY=MS` starts every background read MS milliseconds late, for tests of a texture drawn before its image is in.

Replacing a texture changes only what is drawn: the game runs the same, frame for frame. SDL reads the images, and its reader is meant for images you trust, so take packs from people you trust. A pack is made from a game's art: it is distributed apart from the game's code, never in a repository of it.

### Upscaling a dump with a model

`tools/upscale_pack.py DUMP PACK --model MODEL` makes a pack from a dump: every texture enlarged by an image model, under its own name. The model is any single-image upscaler [spandrel](https://github.com/chaiNNer-org/spandrel) loads (ESRGAN, Compact, SwinIR, DAT, RGT, SPAN, PLKSR and more), as `.safetensors` or as `.pth`, which is read as weights only, never as code. It needs torch, spandrel, numpy and Pillow, which a ComfyUI install already has; its Python can run the tool. It reads the dump's `textures.tsv`:

- A texture that repeats is upscaled inside a ring of its own opposite edges, so that its edges still meet; a mirrored one inside its mirror image; a clamped one inside copies of its edge texels, unless its opposite edges differ no more than neighbouring lines inside it do (ground drawn a tile to a polygon), when it is framed as repeating.
- Where the game never sees a texture's alpha, the colour is upscaled as it is and the alpha carried over texel for texel. Where it does, texels it cannot see first take the mean colour of their visible neighbours, so that edges do not darken, and the alpha is upscaled by the model too; alpha that was only ever 0 or 255 stays only 0 or 255, so cut-outs stay cut-outs.
- Textures in one colour, and invisible ones, are left out. Large textures go to the model in overlapping pieces whose outer texels count for nothing. On a GPU it runs in bf16 or fp16 by autocast where the model allows; a model that fails in them, or gives what is not a number, runs in fp32 from then on.
- An image already in the pack is kept, so a pack grows with each dump and a run that stopped can start again. `upscaled.txt` in the pack says how each was made.

`--size N` makes images N times the texture's size from a model of a larger scale; `--only` and `--limit` take a few; `--tile` and `--border` set the pieces and the context. The models are other people's work under their own licences; none is included.

On 15 December 2026 Demolition's play build with every native library ran the `steer` script into the Desert level at `--scale 1` under Xvfb: 306 textures written over 4,400 frames, 3.2 MB. With a three-image pack (the sky as a grey 2,048 × 2,048 image with a grid painted on it, and both palettes of the gauge with their colours turned round, at four times the size), request 3,500 showed all three, and the run's frame, request and decode counts were the ones without the pack. The same two runs on Windows (a MinGW build, NVIDIA RTX 5070 Ti) wrote 350 textures too: 348 were the same files as Linux's, byte for byte, and the other two were the frame the game had read back, split in two, as drawn by a different GPU. The pack's frame at request 3,500 was within 8/255 of Linux's in every pixel (largest difference 6).

## How a run went

A run that is held to 60 frames a second (no `--unthrottled`) says at its end how evenly its pictures came:

```text
katana-recomp: held to 60 frames a second: 3 of 4899 frames came more than 4 ms late, 1 of them by more than half a frame, the latest by 9.8 ms, 12 ms lost in all; the controls read 0.0 ms before the game had them
```

A frame is late when its picture comes that much more than 1/60 s after the one before. A long load or a dragged window shows here too. Time lost is how much longer the run took than its frames should have. The last number is [the age of a reading of the controls](input.md#a-bindings-file) when the game gets it. After a match with rollback there is also [how long catching up took](online.md#rollback), and [`--rollback-check`](online.md#is-this-pc-quick-enough) asks that of a PC without a match. Player mode writes all of it to `last-run.log`.

## Checking it

The presentation check in [test_play.py](../tools/test_play.py) compares the same 4× scene with and without the filters. `--present-shot` must change, while `--shot` and `KR_STATE_HASHES` must stay identical. It checks reset paths and rejects invalid sharpening and surface-filter values.

The disc-free surface test renders three minified copies of a striped texture in [Afterglow](../tests/preview_demo.c). Only the smoothly sampled mipmapped copy may change. Its stripes must average to grey. The other samples and the surrounding scene must stay byte-identical. The Windows split-frame test allows a one-step difference in at most one pixel per 2,000 at 4× MSAA. A GeForce RTX 5070 Ti produced this small rounding difference before the filter changes too. [The boundary checks](../tests/test_msaa_parts.py) reject larger differences. Other runs keep their previous comparisons, including the Mac tolerance and the seam allowance for Mesa.

`python -B tools/test_play.py` builds the disc-free [Afterglow scene](preview.md#try-it-without-a-disc) as a play program, draws it on the GPU and compares the frame with the CPU preview's image in `docs/images/afterglow.png`. It then checks [texture packs](#texture-packs) on the scene's one texture: the image written is that texture, texel for texel, under the digest Python works out for it, and `textures.tsv` lists it as drawn (clamped both ways, filtered, translucent, its alpha seen, from an 8-bit palette of ARGB8888); a pack with it at twice the size draws the same frame, waiting for the image and, with each read held back 200 ms, read in the background and drawn as it was until then; and a pack with a clear image takes away the lights it drew and nothing else. The program is built to draw the scene again about every frame, so that a later frame can show an image read in the background. It takes the same `--sdl` option as the build. It passes when at least 99.5% of pixels are within 8/255 per channel. On 14 December 2026, with SDL 3.4.22 and Mesa's software renderer (llvmpipe 25.2) under Xvfb, 99.976% were. It exits with status 77 when SDL3 or a display is missing. On Linux without a display it uses `xvfb-run` when installed.

`python -B tools/test_upscale_pack.py` checks the [upscale tool](#upscaling-a-dump-with-a-model) with small models it makes itself, so it needs no download: a network whose last layer is zero must enlarge each texture texel for texel where it can be seen, and one with random weights must give a repeating texture edges that meet (the middle of nine copies of it), the same result in pieces as whole, each axis framed as the list says, and cut-outs only 0 or 255; one-colour and invisible textures are left out, a second run makes nothing, a model failing in bf16 falls back to fp32, and a `.pth` holding code is refused without running it. It exits with status 77 without torch, spandrel, numpy or Pillow.

It then checks [save states](#save-states): in one run F9 with nothing saved, a state written at the tenth safe point, F5 at frame 20 and F9 at frame 30; in a second process the tenth safe point's state loaded at its start; a state saved two seconds in by a run without sound, loaded with sound and none of the two seconds heard; and a state cut short refused. Every safe point that comes twice, in either run, has the same fingerprints both times.

Last it has the scene read its frame back, at `--scale 1` and `--scale 3`, and finds exactly the CPU preview in video memory both times ([state.md](state.md#checks)). It draws the scene in two parts, into two frame buffers by turns: with the second part it is the picture drawn at once, at two scales and with anti-aliasing, no half picture gets into the window, and it is read back whole. And it plays the scene [online](online.md#checks) between two processes on this machine.

The [picture's shape](#the-pictures-shape) has a small native game of its own, [`tests/wide_demo.c`](../tests/wide_demo.c), whose bars have known colours at every place. In ten windows, from narrower than 4:3 to 4:1, at two scales, with anti-aliasing and with `--rollback-check`, each kind of picture is compared column by column: what the game draws beside its own, what it draws aside, a picture in two parts, one picture with a palette of its own in place of these two, one that does not fit, and one that was kept. The game's fingerprints are the same in all of them. Snapshots are loaded in other shapes, and a window is made larger while the game runs. Of 45 deliberate faults in the renderer and the front end each makes it fail.

For a game, `--shot REQUEST=FILE.ppm` saves the frame drawn for a given render request, and `--unthrottled` removes the pacing; with the same `KR_MAPLE_SCRIPT` the request numbers match the headless runner's, so a GPU frame can be compared with the CPU preview of the same request. `--probe X,Y` with `--shot` lists the polygons that cover one pixel of that frame, in drawing order, with their state words, depth and texture coordinates. OpenDemolition's [play guide](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/play.md) has the measured comparisons.

## Sound

Games can add local audio through [`kr_mixer_set_preclip`](../runtime/include/kr/kr_mixer.h). The callback adds signed samples to the interleaved stereo sum on the render thread before clipping. Keep the sum within the range of `int32_t`. A reset or a null callback detaches it.

The mixer's samples go to SDL3's default playback device. `--mute` switches that off and `--unthrottled` runs without it. `--cdda DIR` names the disc's [audio tracks](chd.md#audio-tracks) (default: `KR_CDDA`, then the `--disc` directory); without them the music is silent and nothing else changes.

The game and the device run on different clocks. The ordinary queue target is 40 ms plus one of the device's own pieces, at least 60 ms. Combining HD audio with CHD preloading or a resident texture pack adds 33 ms of headroom for scene changes. Both targets are capped at 200 ms. For less latency, leave preloading off. On Windows either form of preloading also brings up to 64 MiB of the player's own code and read-only data into memory before the sound clock starts. Pages remain pageable. The counters still report any dry stream, even during silence.

- **`--ramp MS`** softens level and pan changes on a sounding voice over that many milliseconds (0 to 20). The default is 0: [at once, as the game asks](aica.md#the-mixer), clicks included.
- **Once a frame the stream's speed is nudged**, in proportion to how far the smoothed queue is from that target and never by more than 1%. That absorbs the difference between the two clocks, and a display a little off 60 Hz.
- **A stream that has run dry** (the first sound, or the game stalled) starts again behind a cushion of silence. The test is "nothing to hand over", because a stream that converts the sample rate keeps a few samples back and never reports an empty queue.
- **More than 300 ms queued is dropped.** Fast-forward (Tab) is silent.
- **A frame that ends more than 4 ms late is not made up for.** The next one is timed from now. Racing to catch up would hand the device a burst it could only play late. (Online with rollback up to a whole frame is made up for: that is less than the cushion.)

Two lines report it, one at the start and one at exit:

```text
katana-recomp: sound: dummy, 44100 Hz in pieces of 23 ms, 63 ms kept queued
katana-recomp: sound: started 8 times, dropped late sound 0 times, 18 to 104 ms queued at a frame, played at 0.9938 to 1.0057 of its speed
```

`KR_LOG_SOUND=1` adds a line a second, and one for each restart or drop with its frame number. Those two lines are from 14 December 2026: 2,400 paced frames of Demolition's `shell` script at `--scale 1` with SDL's dummy device, under Xvfb and Mesa's software renderer. The eight restarts are frames that renderer took too long over; at the default scale it cannot hold 60 frames a second in a 3D menu and the stream runs dry every few frames, which is what a machine too slow for the game will sound like. **The dummy device's own clock is about one percent off, and nobody has listened to this path.** An earlier version cleared the queue whenever it passed a quarter of a second and never noticed a dry stream. Coda found the first by capturing that version's output on Windows with SDL's disk driver. Demolition's logos and menus came through sample for sample; a 78-second run into an arena lost sound twice, and a repeat of it once, somewhere else. Each loss skipped exactly 11,026 frames and put 2,205 silent ones in their place: the clear, then the cushion. That driver keeps its own time, as she pointed out, so the capture does not show what a real device would have played; the weakness was real either way.

## Not done yet

- **Sound heard on real hardware.** Effects, movie soundtracks, streams and the disc's music are [mixed natively](aica.md#the-mixer), and [the queue to the device](#sound) holds its target against SDL's dummy driver. Nobody has heard it from this build on a real device.
- **Everything under the library boundary.** This front end runs on the baseline: recompiled libraries over device models. [The design](architecture.md#where-the-implementation-stands-and-the-decision-of-14-december-2026) replaces those family by family; the window, input, pacing and the tile-accelerator translator carry over.
- **Presentation detail:** frames are shown when rendered rather than when the game flips the display address.
- **Input:** [bindings, the mouse, up to four players with gamepads of their own, and vibration](input.md) are in, tested by staged input; keys and the mouse have also driven a game on Windows through computer use. No person has played yet.
- **A live GPU check on Windows and on hardware drivers.** The measurements above are from Mesa's software renderer.
