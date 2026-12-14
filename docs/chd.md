# CHD data tracks

A CHD v5 hunk can span a data track and an audio track. A data sector in a
`cdfl` hunk needs a FLAC decoder even when the caller only wants its 2048 user
bytes. Katana reads the image in place. The `tracks` command writes data tracks
as `trackNN.iso` and lists every track in `disc.toc`. Audio tracks have a dash
in the file column. The runtime uses the [track lengths](gdrom.md) for drive status.
Audio samples remain in the image. There is no audible output.

## Where the user bytes begin

The GD-ROM reader uses each CHGD track's own type. Hunk compression and
sector layout are independent. In a decoded 2448-byte CHD frame, offsets
start at zero and the end of each slice below is exclusive.

| Track type | Sector returned by `read_raw_sector` | User data returned by `read_sector` |
| --- | --- | --- |
| `MODE1` | 2048 bytes | `frame[0:2048]` |
| `MODE1_RAW` | 2352 bytes | `frame[16:2064]` |
| `AUDIO` | 2352 bytes | Rejected |

Applying the raw-sector offset to a cooked track silently lost the first
16 bytes of every sector. File length and hunk CRC could both look correct.
The [test image](../tests/test_chd.py) includes both layouts, audio and
padding. Its checks compare the actual bytes from a read and an export.
For an independent check, four synthetic GDIs were compressed with
`chdman` 0.285. All eight data tracks matched their source payloads
across both track orders, uneven track lengths and the `cdzl` and `cdlz` codecs.

Each track in the GD-ROM reader must have CHGD metadata and a supported
type. The reader rejects mixed CD and GD-ROM metadata, unordered track
numbers, invalid frame ranges and broken metadata chains. It skips
storage alignment between tracks when mapping logical sector addresses.

## Choose fresh output paths

Use separate, fresh directories outside your checkouts. For example, from
the Katana root you can export all data tracks and extract a single file with

```sh
python -B tools/dcdisc.py tracks /path/to/game.chd /scratch/new-tracks --require-cdfl
python -B tools/dcdisc.py extract /path/to/game.chd /scratch/new-files /1ST_READ.BIN
```

Both commands check all selected output names before writing. A missing
requested file aborts extraction before the first write. They refuse
existing or conflicting targets and create each file exclusively. Unrelated
files can stay in the output directory. A pre-existing `disc.toc` blocks
the entire track export, including a request for a single track. The tool
writes the new manifest only after all selected data tracks finish.

### Audio tracks

```sh
python -B tools/dcdisc.py audio /path/to/game.chd /scratch/new-audio 4 5 12
```

writes each named audio track (every one, with no numbers) as `trackNN.raw`: its 2352-byte sectors as they are on the disc, 16-bit little-endian stereo at 44.1 kHz, left first. A CHD keeps those samples with the high byte first; the tool turns them round, and stops with an error if what it wrote reads as noise in that order and as sound in the other. It prints one line per track with the duration, the peak and the SHA-256 of the file, creates each file exclusively and needs libFLAC for a CHD that declares `cdfl`. The runtime looks for these files [where `KR_CDDA` points](headless.md#repeat-a-guest-time-checkpoint), or beside `disc.toc`. They are the game's music: keep them outside every checkout and never commit them.

The extractor rejects traversal components, backslashes, drive names and
links in the extracted directory tree. Use a trusted destination and avoid
changing its directories during extraction. If a read or write fails, partial
files may remain. Retry in a fresh location and use only a successful run.

## Export without zero substitution

To select data tracks, put their numbers after the output directory, before
`--require-cdfl`. The flag checks for libFLAC before opening any output if the
CHD header lists `cdfl`. GDI and CHDs without that codec need only Python 3.10+
and its standard library.

* On Linux and macOS, install the system libFLAC shared library or set
  `KR_LIBFLAC` to its absolute path. The reader uses Python's
  `ctypes.util.find_library("FLAC")` when the variable is unset.
* On Windows, supply the absolute path of a trusted libFLAC DLL matching
  Python's architecture. Katana skips automatic DLL discovery on Windows.
  For example, in PowerShell run

  ```powershell
  $env:KR_LIBFLAC = 'C:\Trusted Libraries\libFLAC.dll'
  python -B tools/dcdisc.py tracks 'D:\Discs\game.chd' 'D:\Scratch\tracks' --require-cdfl
  ```

Only the [BSD-licensed libFLAC library](https://xiph.org/flac/license.html)
is used, via `ctypes`. The tool runs no FLAC command-line program. Library
discovery is cached for the process.

Without the flag, `tracks` keeps its compatibility fallback when libFLAC
is unavailable. It writes 2048 zero bytes for each unread `cdfl` data sector,
warns on stderr and records each affected track's count in `disc.toc`. These
substitutions can lose data. Direct reads raise `MissingFlac` in that case.
Invalid library paths, decoder errors, bad subcode, hunk CRC failures and
unknown codecs stop the export even in compatibility mode.

## What the reader verifies

The CHD map supplies a compressed length and CRC for each stored hunk.
For `cdfl`, [tools/chd.py](../tools/chd.py) processes bare FLAC frames in memory
until there are exactly 2352 bytes per CD frame. It interprets the decoded
values as signed 16-bit stereo at 44100 Hz and restores the sector bytes
in big-endian channel order. The [libFLAC stream decoder API](https://xiph.org/flac/api/group__flac__stream__decoder.html)
reports the consumed position with `FLAC__stream_decoder_get_decode_position`.
The read callback can already have buffered the following raw DEFLATE stream.

The reader inflates exactly 96 subcode bytes per frame, interleaves them with
the sectors and checks the resulting hunk against the map's CRC-16/CCITT-FALSE
before caching or returning it. Self-references use the same checked source.
This check runs on every newly decoded `cdfl` hunk, including ordinary
`read_sector` calls. For `cdlz` and `cdzl`, full verification still requires
`read_hunk(index, regen_ecc=True, verify=True)` to restore stripped parity.
The export flag does not verify the entire image.

## Reproduce the checks

```sh
python -B -m unittest discover -s tests -p "test_chd*.py" -v
```

[tests/test_chd.py](../tests/test_chd.py) builds two constant FLAC frames from
[RFC 9639 section 9](https://www.rfc-editor.org/rfc/rfc9639.html#section-9)
with different signed channel values, plus synthetic subcode. The real
decoder test checks the full hunk and user bytes and rejects a damaged FLAC
frame. It skips if no library is available. The CHD CRC failure, truncated or
oversized subcode, missing or incompatible library, strict export, fallback
and output path tests run without a disc or libFLAC.

## GDI track boundaries

See the [GDI field reference](https://dreamcast.wiki/GDI_format) for the
usual one-file-per-track layout with zero offsets. Katana also accepts
nonzero byte offsets and shared files as an extension. Audio tracks
require 2352-byte sectors. As in the [runtime](../runtime/src/kr_disc.c),
a track must fit in 24-bit frame addresses and stay on one side of the
density boundary at LBA 45000.

Use a trusted GDI descriptor and its track files. The descriptor supplies the
input paths, which can point outside its directory. Quote filenames with spaces.

For Mode 1 data tracks, the GDI reader accepts 2048-byte user sectors and
2352-byte raw sectors. The `tracks` command exports 2048 user bytes per sector
and lists audio tracks in `disc.toc`. Gaps between track LBAs are allowed.

Each GDI offset is a byte position in its backing file. If tracks share a
file, the next higher offset in that file ends the current track. The last
track in each file runs to its end. Each span must contain a positive whole
number of sectors at that track's declared width. The reader rejects duplicate
or unordered track numbers, overlapping LBA ranges and short sector reads.

[Synthetic GDI checks](../tests/test_gdi.py) cover shared and separate files,
mixed sector widths, audio, gaps and truncation. Run them from the Katana root
with `python -B -m unittest discover -s tests -p "test_gdi.py" -v`.
