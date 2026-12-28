/* katana-recomp runtime: the disc as a native library sees it.
 *
 * A native replacement for a game's file library reads sectors and starts music through
 * these, without the drive commands that the boot ROM's GD-ROM calls carry. Both ways
 * in share one disc and one state of what is playing.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_DISC_H
#define KR_DISC_H

#include "kr/kr.h"

#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The disc: a CHD image (builds with KR_WITH_CHD), a GDI image, or a folder written by
 * tools/dcdisc.py tracks (docs/disc-images.md). Returns 1 if it was opened; the disc
 * before stays in place if not. kr_disc_cdda gives a folder of audio tracks for a folder
 * disc; an image holds its own. */
int kr_disc_open(const char *path);
/* A seekable CHD from a file picker. Takes ownership of the stream, including
 * on failure. As with kr_disc_open, a failed open leaves the old disc intact. */
int kr_disc_open_chd_stream(FILE *stream);
/* Optional host-side cache of the open CHD, before play. Returns bytes
 * cached or zero if not a CHD, over budget, or unavailable. */
uint64_t kr_disc_preload_chd(uint64_t max_bytes);
void kr_disc_cdda(const char *dir);
/* A file in the root directory of the disc's ISO 9660 file system: 1, with its first
 * sector and its size in bytes. Case does not matter, nor a version (";1"). */
int kr_disc_find(const char *name, uint32_t *lba, uint32_t *size);

/* Read 2048-byte sectors by LBA into host memory. Returns the number read. */
uint32_t kr_disc_read(uint32_t lba, uint32_t count, uint8_t *dst);
/* The same into guest memory. Returns 1 if every sector was read. */
int kr_disc_read_guest(kr_ctx *c, uint32_t lba, uint32_t count, uint32_t buf);
/* A file as its bytes: up to `bytes` of them from `offset` on, wherever that is. Returns how many there were. `file` points to
 * a struct kr_disc_file, so this is what kr_film_open (kr_film.h) wants. */
struct kr_disc_file { uint32_t lba, bytes; };
size_t kr_disc_read_file(void *file, uint64_t offset, void *to, size_t bytes);
/* The first sector of the area a game's files are in: the first data track of the
 * high-density area, or of the disc if it has none. Returns 0 if there is no data track. */
int kr_disc_data_start(uint32_t *lba);

/* Disc audio. Tracks are numbered as on the disc; `repeat` is how many more times the
 * range plays, 15 meaning for ever. Play returns 0 if the range is not audio tracks. */
enum { KR_DISC_AUDIO_NONE = 0, KR_DISC_AUDIO_PLAYING = 0x11, KR_DISC_AUDIO_PAUSED = 0x12,
       KR_DISC_AUDIO_ENDED = 0x13 };
int kr_disc_audio_play(uint32_t first, uint32_t last, uint32_t repeat);
void kr_disc_audio_pause(void);
void kr_disc_audio_resume(void);
uint32_t kr_disc_audio_state(void);

#ifdef __cplusplus
}
#endif

#endif
