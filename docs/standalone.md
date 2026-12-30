# Building a C port without the translator

Use `--standalone` when a port supplies its own entry, every game callback it needs and all of the library calls those routines make. An incomplete port still has the [mixed build](port.md). A boot-file build with no overrides serves as the recompiled reference.

## Inputs

Here `game.c` and `callbacks.csv` stand for the game project's C files and binding tables. Supply each file with a separate option. Use a scratch directory outside Git.

```sh
python -B tools/play.py --standalone --native game.c --overrides callbacks.csv --scratch ../work/native
python -B tools/headless.py --standalone --native game.c --overrides callbacks.csv --scratch ../work/tests --build-only
```

For the windowed build see [SDL3 and compiler choices](play.md#build-and-run). The player accepts a disc image. A headless run with `KR_DISC` set to the image or track folder takes no positional argument. Tests may instead supply a known program data file alongside the disc. The port checks its size and SHA-256. Keep all disc data local.

[The build helper](../tools/standalone.py) accepts CSV with the header `address,function`. Callback identifiers are nonzero even 32-bit addresses in eight hexadecimal digits, optionally prefixed by `0x`. Give a C identifier as the function. Each address must appear exactly once, including across tables. The only generated binding output is a sorted list of `KR_BIND` entries. The player also writes its window and disc names. Nothing in this path invokes the SH-4 code generator.

## Runtime contract

- Export `kr_boot_base`, `kr_boot_bytes` and `kr_boot_sha256` for the verified initial data. Bind the base address to a C entry. It supplies the initial state the game needs and calls its ordinary C startup routine. A port can retain the console's numeric layout for pointers, callback keys, state and constants. No instruction is fetched from that storage.
- [Callback dispatch](../runtime/standalone/kr_bindings.c) binds each key to a `void function(kr_ctx *)`. [The core](../runtime/src/kr_core.c) reports an unknown key and its caller, then stops. There is no generated function, continuation or copied-code lookup behind it. An explicit `--no-port` is an error.
- [The native clock](../runtime/standalone/kr_frame.c) delivers vertical blanks and completed pictures directly to C. The two builds share [presentation](../runtime/src/kr_present.inc), geometry, media, files and the front ends. The native target omits `kr_dev.c`, `kr_bios.c` and `kr_aica.c`. It uses the native disc and controller services without the GD command and Maple frame handlers. It retains storage for game buffers and operations the game itself uses.
- This target selects `KR_FRAME_CLOCK` and a `KR_CPU_HZ` patience limit. A wait list belongs to translated loops and is rejected here. Engine identity for peers includes the native tag, initial data identity, port revision, bindings, supplied C units and timing. Both ends need the same port and stack support. [The network code](../runtime/play/kr_play.c) refuses an incompatible connection before play.

## More than the console drew

A native port can draw a picture a second time for a [wider window](play.md#the-pictures-shape), with `kr_picture_aside` in [kr_picture.h](../runtime/include/kr/kr_picture.h). It is called where the game has begun its own picture, once for each. Whatever the second drawing changes in the game's memory is [undone](state.md#aside), so the port needs neither a second set of variables nor another identity for online play. `kr_picture_beside` says how much more there is to see at each side. Only code that runs aside (`kr_aside`) may go by it, because the game must not know what window somebody has.

## Two ways to resume

For process-local rollback the game keeps its C stack. A checkpoint can be taken while a routine waits across frames. That continuation must stay in the same process.

For an offline file save, place `CAN_SAVE` calls at explicit loop boundaries. The game implements both functions in [kr_native.h](../runtime/include/kr/kr_native.h). `kr_native_can_resume` validates the key and the saved frame layout before any state is applied. `kr_native_resume` reconstructs the C call chain and continues the named loop. Requests for a save during loading may therefore wait. The format version is `0x4e000001` and the player's default is `quick-native.state`. Older translated saves use a different version and filename.

An offline save keeps the last resolved picture for screens that wait without redrawing. [The renderer](../runtime/play/kr_gl.c) validates its dimensions before applying it. On a change of resolution the saved picture is scaled until the next draw. This part has `KR_STATE_FILE_ONLY`, so GPU readback, the picture bytes and local display settings stay outside rollback checkpoints and game fingerprints.

## Checking the separation

```sh
python -B -m unittest discover -s tests -p test_standalone.py
python -B tools/test_runtime.py
```

[The C test](../tests/test_standalone.c) links a small program without a translator, device dispatcher, BIOS or sound command emulator. It calls a C function through an aliased address. A synthetic image counts readbacks and restores. Rewinding restores the game while leaving that image alone. A file restore brings the image back with the game. Rejecting an unsupported checkpoint leaves the running program and its rewind history untouched.

The same test runs for 60 display intervals without changing a voice. At every display callback the mixer must already have supplied the samples due. The delivery count is bounded to catch a regression to one or two samples per scanline. Comparing complete audio files alone cannot detect late delivery.

[These tests](../tests/test_standalone.py) cover both front ends, invalid and duplicate keys, mixed arguments, peer revisions, compiler selection and the translation units used by the standalone path. For an end-to-end check, build an actual port in an isolated source directory without the translator, its input image or the three omitted device units. Check the link input list, run it with the owner's disc, then compare with the previous build using the same scripts. Compare rollback and offline file saves separately.
