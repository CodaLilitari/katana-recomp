/* katana-recomp runtime: a native file library.
 *
 * Replacements for the functions of the file system library that Dreamcast games were
 * commonly linked with, written from what one game was seen to ask of it (docs/files.md).
 * A game maps each to the address of the function it replaces with recompile.py
 * --overrides; the names say what each does, not what the library called it.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_FILES_H
#define KR_FILES_H

#include "kr/kr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Finish a read when it is asked for (1), or when the library is next served, as the
 * library itself did (0, the default). Requests to the drive itself keep the library's
 * timing either way. Set it before the game starts the library. */
void kr_files_instant(int on);

/* Make the library's state part of save states (kr_state.h): a front end calls this once,
 * after kr_runtime_init. */
void kr_files_register_state(void);

/* Starting and stopping. */
void kr_files_start(kr_ctx *c);           /* R4 files, R5 work area, R6 entries, R7 directory buffer */
void kr_files_finish(kr_ctx *c);
void kr_files_frame(kr_ctx *c);           /* the once-a-frame housekeeping */
void kr_files_serve(kr_ctx *c);           /* the same on request */
void kr_files_interrupt(kr_ctx *c);       /* the drive's interrupt: nothing to do */
void kr_files_on_error(kr_ctx *c);        /* R4 function, R5 its argument */
void kr_files_unsupported(kr_ctx *c);     /* a function nothing was seen to call */

/* Directories. */
void kr_files_dir_prepare(kr_ctx *c);     /* R4 buffer, R5 entries */
void kr_files_dir_load(kr_ctx *c);        /* R4 name, R5 buffer or 0 */
void kr_files_dir_set(kr_ctx *c);         /* R4 buffer */
void kr_files_info(kr_ctx *c);            /* R4 name, R5 three words out */

/* Files. */
void kr_files_open(kr_ctx *c);            /* R4 name, R5 directory buffer or 0 */
void kr_files_open_range(kr_ctx *c);      /* R4 first sector (frame address), R5 sectors */
void kr_files_close(kr_ctx *c);
void kr_files_size(kr_ctx *c);            /* R4 file, R5 word out: bytes */
void kr_files_sectors(kr_ctx *c);         /* R4 file, R5 word out: sectors */
struct kr_disc_file;                      /* kr_disc.h */
int kr_files_place(kr_ctx *c, uint32_t file, struct kr_disc_file *place);       /* Not the library's: where an open file is on the
                                           * disc, for native code that reads it by itself. 0 if it is not open */
void kr_files_seek(kr_ctx *c);            /* R4 file, R5 sectors, R6 0 start / 1 here / 2 end */
void kr_files_tell(kr_ctx *c);
void kr_files_at_end(kr_ctx *c);          /* R4 file, R5 word out */
void kr_files_read(kr_ctx *c);            /* R4 file, R5 sectors, R6 buffer on a 32-byte boundary */
void kr_files_read_unaligned(kr_ctx *c);  /* the same for any buffer */
void kr_files_read_wait(kr_ctx *c);       /* either, and wait for it */
void kr_files_wait(kr_ctx *c);            /* R4 file: finish its request */
void kr_files_stop(kr_ctx *c);
void kr_files_state(kr_ctx *c);
void kr_files_transferred(kr_ctx *c);
void kr_files_error(kr_ctx *c);
void kr_files_on_file_error(kr_ctx *c);   /* R4 file, R5 function, R6 its argument */

/* The drive: its own file, what is outstanding, and the disc's music. */
void kr_files_drive(kr_ctx *c);
void kr_files_busy(kr_ctx *c);
void kr_files_drive_status(kr_ctx *c);
void kr_files_audio_poll(kr_ctx *c);
void kr_files_audio_play(kr_ctx *c);      /* R4 first track, R5 last, R6 repeats */
void kr_files_audio_pause(kr_ctx *c);
void kr_files_audio_resume(kr_ctx *c);

/* Check a replacement against the function it replaces: run `original`, then `native`
 * with the same arguments in a second copy of main memory, and compare what each left.
 * The game continues from the original's answers. Differences are printed, and a count
 * at exit. Use it for every replaced address, but not for the library's calls to itself. */
void kr_files_check(kr_ctx *c, kr_fn original, kr_fn native, const char *name);
void kr_files_check_report(void);         /* one line, if anything was checked */
unsigned long kr_files_check_differences(void);

#ifdef __cplusplus
}
#endif

#endif
