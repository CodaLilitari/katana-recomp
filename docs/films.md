# Films

Many Dreamcast games play films with CRI's Sofdec library. [`kr_film.h`](../runtime/include/kr/kr_film.h) reads such a file (`.SFD`) and gives its pictures and its sound, for native code that takes that library's place. When to show which picture is the game's business; so is making the sound heard, with [voices](aica.md#voices-for-native-code) for example.

A file is an MPEG-1 program stream (ISO/IEC 11172-1) with MPEG-1 video in stream `0xE0` and CRI's ADX sound in `0xC0`. [`kr_film.c`](../runtime/src/kr_film.c) takes the stream apart and decodes ADX, and [`kr_mpeg.c`](../runtime/lib/kr_mpeg.c) decodes the video. Everything but the setup of two filter coefficients is done in whole numbers, so all systems get the same. `kr_disc_read_file` ([`kr_disc.h`](../runtime/include/kr/kr_disc.h)) reads a file on the disc in the way that `kr_film_open` asks for, and `kr_files_place` says where a file is that the [file library](files.md) has open. A picture of 320 × 480 takes about a millisecond of one core of a server.

## When play goes back

A game can decline a manual save during a film and still have to rewind for late input. The decoder and the addresses of its buffers live in the host process. A [checkpoint](state.md) must retain the identity of the file, the index of the next picture and the position in samples per channel. After restoring, open the file again if necessary. Pass the restored positions to `kr_film_picture_at` and `kr_film_sound_at`. The first picture and the first sample both have index zero.

The reader keeps up to eight recently requested pictures of at most 1 MiB each and a ring of 16,384 stereo sample pairs. It can read the file again and decode up to an earlier position if the requested data has fallen out of either window. The other stream keeps its own position. A caller using only `kr_film_next` and `kr_film_sound` needs no history.

## Sources

- Video: ISO/IEC 11172-2. The tables of its annex B are in the source as they are printed there, as strings of bits.
- ADX: public descriptions of the format, and what Demolition's own library makes of its films. By those, a block's scale counts one more than it says, and the two samples that a prediction is made from are kept with sixteen bits after the point, not rounded as they are played.

## How it is checked

- The rewind test in [test_film.c](../tests/test_film.c) checks both mono and stereo, a read across the end of the ring, a repeat without further file reads, a read joining old and new sound, and a return to the first picture and sample after eviction. It also checks ordinary sequential reads after a seek in the other stream.

- [`tests/test_film.c`](../tests/test_film.c) writes streams of random choices and works out from the choices, with the standard's formulas and a cosine transform in floats, what the pictures have to be. Every pixel must be that, unless it is within a hundredth of the middle between two values. The same for sound, and for files put together from both. Then it damages a file sixty times and reads what is left.
- The test uses the decoder's own code tables, so those need somebody else's opinion. `KR_FILM_OUT=FILE` makes it write a video for another decoder. On 23 December 2026 FFmpeg 6.1.1 made the same sixty pictures of that, at most two of 255 steps apart, which is how two transforms may differ. Every one of the 266 codes came up in it or in four of Demolition's films.
- All 24 films on Demolition's disc were decoded beside FFmpeg: 18,404 pictures, at most three steps apart, but for 146 pixels in two films. There a B picture's vectors count whole pixels and a macroblock is left out: FFmpeg forgets to double the vector, while the standard (2.4.4.4) says that it moves as the one before it did. With that mistake put into this decoder too, they are at most three steps apart as well.
- The pictures in Demolition's texture memory while its own library played were compared with these: at most three steps apart. Of its samples 98 of a hundred are the same and the others one apart.
