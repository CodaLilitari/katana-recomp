# Disc images

The runtime reads a game's disc in three forms, all through `kr_disc_open` (`runtime/src/kr_disc.c`):

| Form | What it is | Notes |
|---|---|---|
| CHD | MAME's compressed image (`.chd`, version 5), as `chdman` makes from a dump | Read through the vendored [libchdr](../third_party/libchdr/README.md), in builds that define `KR_WITH_CHD`: `tools/play.py` and `tools/headless.py` do. LZMA, zlib, FLAC and Zstandard hunks. The track list must be a GD-ROM's (`CHGD` records). |
| GDI | A text list of track files (`.gdi`), as dumping tools write | Track files of 2352-byte sectors (data or audio) or 2048-byte ones (data). Quoted names with spaces, and two tracks in one file, are read. |
| Track folder | `disc.toc` and `trackNN.iso` files, as `tools/dcdisc.py tracks` writes | The form the checks used first. Music comes from `trackNN.raw` files beside it or in the folder `--cdda` names. |

### A CHD from a document picker

A host with a read grant can pass a seekable binary stream to [`kr_disc_open_chd_stream`](../runtime/include/kr/kr_disc.h). The reader seeks back to byte zero. It owns the stream even on failure. A rejected selection leaves the current disc mounted. [The disc image test](../tests/test_disc_image.c) exercises a nonzero initial position, reads files and tracks, rejects a malformed replacement and reads the old disc again.

On Android the player accepts `--chd-fd N` from its launcher. A POSIX test build can opt in with `--define KR_CHD_FD`. The owner must keep the read-only descriptor open for the handoff. The player duplicates it and closes its own copy. Both descriptors share the file position, so avoid other reads while playing. The option cannot be combined with another disc or a network session and cannot come from `options.txt`. See [the player](../runtime/play/kr_play.c) for the checks.

## One disc, whatever the form

The game sees a table of contents (where each track starts, and the lead-out) and sectors, so every form has to give the same ones:

- **A track runs on to where the next one starts.** A CHD stores the gap before the next track as sectors of zeros and counts them in the track (`FRAMES`). A GDI's track file stops before the gap. The reader takes a GDI track's length from where the next track starts, and reads the sectors after its file as zeros. The last track is as long as its file.
- **Where a CHD's tracks start.** Sectors on the disc run on track after track (track 3, the first of the high-density area, lands on sector 45000), while in the image each track is padded to a multiple of 4 frames. This is the layout `tools/gdrom.py` used for the folders the checks ran on.
- **Audio.** A CHD keeps each 16-bit sample with its high byte first; a GDI and a track folder keep the low byte first. The reader hands the mixer the low byte first, whatever the form.
- **Data.** A whole 2352-byte Mode 1 sector holds its 2048 bytes of user data after a 16-byte header.

**Checked on the US V1.001 disc of *Star Wars: Demolition*** (15 December 2026), with a scratch program not kept in the repository: the C reader on the CHD, on a GDI written from it with each track file stopping before its gap (data tracks as 2352-byte and as 2048-byte sectors), and the track folder written by `dcdisc.py` gave the same table of contents, the same 339,190 data sectors, byte for byte, and the same samples in all twelve audio tracks as `dcdisc.py audio` exported them. Reading every data sector of the CHD took 15 seconds on this machine's cloud workspace (LZMA decoding and libchdr's check of every hunk).

## The boot file

`kr_disc_find` looks a name up in the root directory of the disc's ISO 9660 file system, which starts 16 sectors into its data area; case does not matter, nor a version (`;1`). A program that boots from the disc reads IP.BIN (the first 16 sectors of the high-density area), takes the boot file's name from it (offset 0x60), and reads that file.

`tools/recompile.py` writes the SHA-256, size and load address of the executable it translated into `dispatch.c` (`kr_boot_sha256`, `kr_boot_bytes`, `kr_boot_base`). The play program in [player mode](play.md#player-mode) runs a disc only if its boot file has that hash: the code it would run was made from that file and no other. `kr_sha256` (`runtime/src/kr_sha256.c`) is written from FIPS 180-4.

## Paths

Paths are UTF-8. On Windows the reader opens files through `_wfopen`, so an image in a folder whose name is not ASCII can be read; the play program gets its arguments as UTF-8 through SDL's `main`.

## Checking it

`python -B tools/test_runtime.py` builds the `disc_image` suite (`tests/test_disc_image.c`) with libchdr. The runner writes a small GD-ROM as a GDI (with a name that is not ASCII, tracks whose files stop short, two tracks in one file) and as an uncompressed CHD, with IP.BIN, a file system and a boot file on it. The suite checks the table of contents, every data sector, the audio, the file lookup and SHA-256 against the standard's examples, and that wrong images are refused and leave the disc before in place. Nine faults put into the reader on purpose (no byte swap, a GDI track as long as its file, no padding in a CHD, no zeros after a file, and others) were each caught.
