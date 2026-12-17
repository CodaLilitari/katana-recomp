/* katana-recomp runtime: a native save library.
 *
 * Replacements for the functions of the backup library through which Dreamcast games kept
 * files on memory units, written from what one game was seen to ask of it (docs/backup.md).
 * They work on the units of the Maple model (kr_maple.h) directly: nothing goes over the
 * bus, and they take no virtual time. A game maps each to the address of the function it
 * replaces with recompile.py --overrides; the names say what each does, not what the
 * library called it.
 *
 * Drive d is the unit in socket d % 2 + 1 of port d / 2: drive 0 is A1, drive 7 is D2.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_BACKUP_H
#define KR_BACKUP_H

#include "kr/kr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a finished operation reports, as the function set with kr_backup_on_complete is
 * called: R4 drive, R5 one of these, R6 the result, R7 0. */
enum {
    KR_BACKUP_MOUNT = 1,        /* result 0 */
    KR_BACKUP_PULLED_OUT = 2,   /* a unit was taken out: result 0 */
    KR_BACKUP_DELETE = 7,
    KR_BACKUP_LOAD = 11,
    KR_BACKUP_SAVE = 12,
    KR_BACKUP_SIZE = 18,        /* a unit was found: the result is the work area it needs, in blocks */
};

/* Results. An operation that cannot be asked for now returns KR_BACKUP_BUSY at once. */
#define KR_BACKUP_BUSY        0xFFFFFFFFu   /* -1: the drive has an operation outstanding */
#define KR_BACKUP_NO_AREA     0xFFFFFF00u   /* no work area, or too small; or the library not started */
#define KR_BACKUP_NOT_READY   0xFFFFFF01u   /* no unit, or it is not mounted */
#define KR_BACKUP_UNFORMATTED 0xFFFFFF03u
#define KR_BACKUP_FULL        0xFFFFFF04u   /* not enough free blocks */
#define KR_BACKUP_NOT_FOUND   0xFFFFFF05u
#define KR_BACKUP_NO_ENTRY    0xFFFFFF08u   /* the directory is full */
#define KR_BACKUP_MISMATCH    0xFFFFFF10u   /* a verified save read back differently */
#define KR_BACKUP_BROKEN      0xFFFFFF41u   /* the file's chain of blocks is broken, or there is no such file */
#define KR_BACKUP_CUT_SHORT   0xFFFF0000u   /* the chain ended before the file's size */

/* Starting and stopping. What registers kr_backup_serve to be called once a frame, and
 * calls the game's function after start-up, is the game's own (its glue does it). */
void kr_backup_start(uint32_t drives, int mount_on_insert);   /* drives: bit d for drive d */
int kr_backup_busy(void);                                     /* an operation is outstanding */
void kr_backup_finish(void);

/* Make the library's state part of save states (kr_state.h): a front end calls this once,
 * after kr_runtime_init. */
void kr_backup_register_state(void);

/* The once-a-frame service: operations asked for since the last one are carried out and
 * reported, in drive order; then units put in are sized (or mounted, if asked for at
 * start) and units taken out reported. */
void kr_backup_serve(kr_ctx *c);

void kr_backup_on_complete(kr_ctx *c);    /* R4 function(drive, operation, result, 0) */
void kr_backup_on_progress(kr_ctx *c);    /* R4 function(drive, operation, step, steps) */

/* Operations reported when finished: each returns 0, KR_BACKUP_BUSY, or for the mount an
 * error at once. */
void kr_backup_mount(kr_ctx *c);          /* R4 drive, R5 work area, R6 its size in bytes */
void kr_backup_load(kr_ctx *c);           /* R4 drive, R5 name, R6 buffer, R7 blocks (0: all) */
void kr_backup_save(kr_ctx *c);           /* R4 drive, R5 name, R6 data, R7 blocks; on the stack the
                                             date (8 bytes) and flags (bit 31: read it back) */
void kr_backup_delete(kr_ctx *c);         /* R4 drive, R5 name */

/* Answered at once. */
void kr_backup_unmount(kr_ctx *c);        /* R4 drive */
void kr_backup_info(kr_ctx *c);           /* R4 drive, R5 56 bytes out */
void kr_backup_find_first(kr_ctx *c);     /* R4 drive, R5 13 bytes out: a file's name */
void kr_backup_find_next(kr_ctx *c);      /* the same, the next file */
void kr_backup_exists(kr_ctx *c);         /* R4 drive, R5 name -> 0, KR_BACKUP_NOT_FOUND, or error */
void kr_backup_stat(kr_ctx *c);           /* R4 drive -> 0 idle, KR_BACKUP_BUSY while busy */

#ifdef __cplusplus
}
#endif

#endif
