/* katana-recomp runtime: a native file library (kr/kr_files.h).
 *
 * Replacements for the functions of a game's file system library, written from what one
 * game was seen to ask of it and from reading that library in the game's executable
 * (docs/files.md). No header, manual or source of the library was used.
 *
 * What the game can see is kept where the library kept it: an 84-byte record for each
 * file in the work area the game handed over, and directories in the game's own
 * buffers, entry for entry. Code that was not replaced finds the same fields. What the
 * library kept for itself (its drive layer, its request numbers) is not kept.
 *
 * Timing. A request is carried out when it is made, and is reported finished when the
 * library is next served: by kr_files_frame, which the game's system library calls once
 * a frame, by kr_files_serve, or by a wait for it. Until then nothing else can be asked
 * of the drive. That is how the library behaved over a drive that answers at once, and
 * keeping it means a game steps through its loads on the same frames as it did.
 *
 * Results. Where the library's function left a value in R0 that it did not mean as a
 * result (the offset of a field, the status register), the replacement leaves the same:
 * a caller was found that tests what closing a file leaves there.
 *
 * kr_files_instant(1) drops that for reads: a read is finished when it is asked for,
 * whatever else is outstanding. Requests to the drive itself (the music) keep the
 * library's timing; a game's music code can depend on seeing them take a frame.
 *
 * KR_LOG_FILES prints what is opened, read and played.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_files.h"
#include "kr/kr_disc.h"
#include "kr/kr_lib.h"
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR 2048u
#define FRAME 150u                   /* a frame address is a sector number plus this */

/* The record of a file, in the game's memory. */
enum { F_LIBRARY = 0, F_TAG = 4, F_FIRST = 8, F_BYTES = 12, F_SECTORS = 16, F_POSITION = 20, F_TRANSFERRED = 24,
       F_ASKED = 28, F_DONE_FN = 36, F_DONE_ARG = 40, F_ERROR_FN = 52, F_ERROR_ARG = 56, F_REQUEST = 60,
       F_KIND = 72, F_PHASE = 74, F_OPEN = 76, F_STATE = 80, F_ERROR = 82, F_SIZE = 84 };
enum { IDLE = 0, FINISHED = 1, READING = 2, STOPPING = 3, DRIVE = 4, FAILED = 5, FAILED_TOO = 64 };  /* F_STATE */
enum { KIND_READ = 1, KIND_COMMAND = 6, KIND_POLL = 10 };                                           /* F_KIND */
enum { NOT_FOUND = -8, NO_FILE_FREE = -9, NOT_OPEN = -10, NOT_A_DIRECTORY = -11, DIRECTORY_FULL = -12,
       BUSY = -13, NOT_ALIGNED = -14, BAD_ORIGIN = -16, OUT_OF_RANGE = -17, TIMED_OUT = -21, BAD_STATE = -25,
       NOTHING_ASKED = -32, READ_FAILED = -1 };
#define RECORDS 0x1080u              /* in the work area: the drive's own record, then the files' */
#define POLL 64u                     /* in the work area: the 14 bytes a poll of the music gets back */

/* A directory buffer: the number of entries, the room, which directory is in it, a spare
 * word, then the entries. */
enum { D_COUNT = 0, D_ROOM = 4, D_LOADED = 8, D_ENTRIES = 16 };
enum { N_SECTOR = 0, N_BYTES = 4, N_FLAGS = 8, N_HASH = 9, N_NAME = 10, N_SIZE = 44, NAME_LENGTH = 33 };
#define IS_DIRECTORY 2u

struct entry {
    uint32_t sector, bytes;
    uint8_t flags;
    char name[NAME_LENGTH + 1];
};

static struct {
    uint32_t work, files;            /* the game's work area, and how many files it asked for */
    uint32_t current;                /* the current directory's buffer */
    uint32_t active;                 /* the record whose request is outstanding */
    int failed;                      /* that request could not be carried out */
    int serving;
    uint32_t data, root, root_bytes; /* first sector of the data area; the root directory */
    uint32_t error_fn, error_arg;
    int32_t last_error;
    int log;
    int quiet;                       /* make no calls back into the game: see kr_files_check */
} lib;

static int instant;                  /* reads finish when they are asked for */

void kr_files_instant(int on) { instant = on != 0; }

static uint32_t r32(kr_ctx *c, uint32_t a) { return kr_read32(c, a); }
static int32_t r16(kr_ctx *c, uint32_t a) { return (int16_t)kr_read16(c, a); }
static void w32(kr_ctx *c, uint32_t a, uint32_t v) { kr_write32(c, a, v); }
static void w16(kr_ctx *c, uint32_t a, int32_t v) { kr_write16(c, a, (uint16_t)v); }
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static uint32_t record(uint32_t index) { return lib.work + RECORDS + F_SIZE * index; }
static uint32_t drive_record(void) { return record(0); }
static int is_open(kr_ctx *c, uint32_t file) { return file && kr_read16(c, file + F_OPEN); }

/* A record made ready. Opening a file also forgets its callbacks. */
static void reset(kr_ctx *c, uint32_t file, uint32_t tag, uint32_t first, uint32_t bytes, int opening) {
    static const uint8_t always[] = {F_POSITION, F_TRANSFERRED, F_ASKED, 32, F_REQUEST, 68};
    static const uint8_t opened[] = {F_DONE_FN, 44, F_ERROR_FN, 64};
    for (size_t i = 0; i < sizeof always; i++) w32(c, file + always[i], 0);
    for (size_t i = 0; opening && i < sizeof opened; i++) w32(c, file + opened[i], 0);
    w32(c, file + F_TAG, tag);
    w32(c, file + F_FIRST, first);
    w32(c, file + F_BYTES, bytes);
    w32(c, file + F_SECTORS, (uint32_t)(((int32_t)bytes + 0x7FF) >> 11));
    w16(c, file + F_KIND, 0);
    w16(c, file + F_PHASE, 0);
    w16(c, file + F_OPEN, 1);
    w16(c, file + F_STATE, IDLE);
    w16(c, file + F_ERROR, 0);
}

/* The library reads the volume and its directories through the drive's own record, a
 * sector at a time, and the record is left showing the last of them. */
static int own_sector(kr_ctx *c, uint32_t sector, uint8_t *data) {
    uint32_t file = drive_record();
    reset(c, file, 0, sector + FRAME, SECTOR, 0);
    if (kr_disc_read(sector, 1, data) != 1) return 0;
    w32(c, file + F_ASKED, 1);
    w32(c, file + F_TRANSFERRED, SECTOR);
    w32(c, file + F_POSITION, 1);
    w16(c, file + F_PHASE, 2);
    w16(c, file + F_STATE, FINISHED);
    return 1;
}

/* ---- names and directories ------------------------------------------------------------------ */

static uint8_t fold(uint8_t ch) { return ch >= 'a' && ch <= 'z' ? (uint8_t)(ch - 32) : ch; }

/* The byte an entry carries so that most names need no comparing. */
static uint8_t name_hash(const char *name) {
    uint32_t sum = 0xDA;
    for (; *name; name++) sum += fold((uint8_t)*name);
    return (uint8_t)(sum >> 2);
}

static int same_name(const char *a, const char *b, int exact) {
    for (; *a; a++, b++)
        if (exact ? *a != *b : fold((uint8_t)*a) != fold((uint8_t)*b)) return 0;
    return !*b;
}

/* One record of an ISO 9660 directory. Returns its length, or 0 where a sector's records end. */
static unsigned parse(const uint8_t *rec, unsigned room, struct entry *e) {
    unsigned length = rec[0];
    if (length < 34 || length > room) return 0;
    e->sector = le32(rec + 2);
    e->bytes = le32(rec + 10);
    e->flags = rec[25];
    unsigned n = rec[32];
    if (!(e->flags & IS_DIRECTORY)) n = n >= 2 ? n - 2 : 0;      /* a file's name ends in its version, ";1" */
    if (n > NAME_LENGTH) n = NAME_LENGTH;
    if (33 + n > length) n = length - 33;
    memcpy(e->name, rec + 33, n);
    e->name[n] = 0;
    if (e->flags & IS_DIRECTORY) {                               /* the directory itself, and its parent */
        if (e->name[0] == 0) strcpy(e->name, ".");
        else if (e->name[0] == 1) strcpy(e->name, "..");
    }
    return length;
}

static void put_entry(kr_ctx *c, uint32_t at, const struct entry *e) {
    w32(c, at + N_SECTOR, e->sector);
    w32(c, at + N_BYTES, e->bytes);
    kr_write8(c, at + N_FLAGS, e->flags);
    kr_write8(c, at + N_HASH, name_hash(e->name));
    for (size_t i = 0; i <= strlen(e->name); i++) kr_write8(c, at + N_NAME + (uint32_t)i, (uint8_t)e->name[i]);
}

/* Read a directory into a buffer of the game's. A buffer that already holds it is left
 * alone. The directory's own first record says how long it is. */
static int32_t fill(kr_ctx *c, uint32_t dir, uint32_t sector, uint32_t bytes) {
    uint32_t mark = sector + FRAME;
    if (r32(c, dir + D_LOADED) == mark) return 0;
    w32(c, dir + D_LOADED, mark);
    int32_t room = (int32_t)r32(c, dir + D_ROOM), count = 0, left = (int32_t)bytes;
    uint8_t data[SECTOR];
    unsigned at = 0;
    while (left > 0) {
        if (!own_sector(c, sector, data)) {
            w32(c, dir + D_LOADED, 0);
            return READ_FAILED;
        }
        at = 0;
        if (count >= room) break;
        for (;;) {
            struct entry e;
            unsigned length = parse(data + at, SECTOR - at, &e);
            if (!length) break;
            put_entry(c, dir + D_ENTRIES + N_SIZE * (uint32_t)count, &e);
            if (count == 0 && (int32_t)e.bytes != left) left = (int32_t)e.bytes;
            at += length;
            count++;
            if (at >= SECTOR || count >= room) break;
        }
        if (count >= room) break;
        left -= (int32_t)SECTOR;
        sector++;
    }
    w32(c, dir + D_COUNT, (uint32_t)count);
    if (count != room || left == 0) return 0;
    if (left == (int32_t)SECTOR && (at >= SECTOR || data[at] == 0)) return 0;
    w32(c, dir + D_LOADED, 0);                                   /* there was more than fits */
    return DIRECTORY_FULL;
}

/* Find a name in a directory buffer. Returns the entry's address, or 0. */
static uint32_t find(kr_ctx *c, const char *name, uint32_t dir, int exact) {
    int32_t count = (int32_t)r32(c, dir + D_COUNT);
    uint8_t hash = name_hash(name);
    for (int32_t i = 0; i < count; i++) {
        uint32_t at = dir + D_ENTRIES + N_SIZE * (uint32_t)i;
        if (kr_read8(c, at + N_HASH) != hash) continue;
        char have[NAME_LENGTH + 1];
        kr_lib_string(c, at + N_NAME, have, sizeof have);
        if (same_name(name, have, exact)) return at;
    }
    return 0;
}

/* Find a name in a directory on the disc. */
static int lookup(kr_ctx *c, uint32_t sector, uint32_t bytes, const char *name, struct entry *out) {
    uint8_t data[SECTOR];
    for (uint32_t done = 0; done < bytes; done += SECTOR, sector++) {
        if (!own_sector(c, sector, data)) return 0;
        for (unsigned at = 0; at < SECTOR;) {
            unsigned length = parse(data + at, SECTOR - at, out);
            if (!length) break;
            if (same_name(name, out->name, 0)) return 1;
            at += length;
        }
    }
    return 0;
}

/* Follow a path from the root to a directory. Either slash separates its parts. */
static int walk(kr_ctx *c, const char *path, uint32_t *sector, uint32_t *bytes) {
    uint32_t at = lib.root, size = lib.root_bytes;
    for (;;) {
        while (*path == '/' || *path == '\\') path++;
        if (!*path) break;
        char part[NAME_LENGTH + 1];
        size_t n = 0;
        for (; *path && *path != '/' && *path != '\\'; path++)
            if (n < NAME_LENGTH) part[n++] = *path;
        part[n] = 0;
        struct entry e;
        if (!lookup(c, at, size, part, &e) || !(e.flags & IS_DIRECTORY)) return 0;
        at = e.sector;
        size = e.bytes;
    }
    *sector = at;
    *bytes = size;
    return 1;
}

void kr_files_dir_prepare(kr_ctx *c) {
    uint32_t dir = c->r[4];
    w32(c, dir + D_COUNT, 0);
    w32(c, dir + D_ROOM, c->r[5]);
    w32(c, dir + D_LOADED, 0);
    c->r[0] = dir;
}

void kr_files_dir_load(kr_ctx *c) {
    char name[256];
    kr_lib_string(c, c->r[4], name, sizeof name);
    uint32_t dir = c->r[5] ? c->r[5] : lib.current, sector, bytes;
    if (name[0] == '/' || name[0] == '\\') {
        if (!walk(c, name, &sector, &bytes)) { c->r[0] = (uint32_t)NOT_FOUND; return; }
    } else {
        uint32_t at = find(c, name, lib.current, 0);
        if (!at) { c->r[0] = (uint32_t)NOT_FOUND; return; }
        if (!(kr_read8(c, at + N_FLAGS) & IS_DIRECTORY)) { c->r[0] = (uint32_t)NOT_A_DIRECTORY; return; }
        sector = r32(c, at + N_SECTOR);
        bytes = r32(c, at + N_BYTES);
    }
    int32_t result = fill(c, dir, sector, bytes);
    if (lib.log)
        fprintf(stderr, "files: directory \"%s\" fad %u -> %08x, %u entries, result %d\n", name, sector + FRAME,
                dir, r32(c, dir + D_COUNT), result);
    c->r[0] = (uint32_t)result;
}

/* Make a directory the current one: its entries are copied into the current directory's buffer. */
void kr_files_dir_set(kr_ctx *c) {
    uint32_t from = c->r[4], to = lib.current;
    int32_t have = (int32_t)r32(c, from + D_COUNT), room = (int32_t)r32(c, to + D_ROOM);
    int32_t n = room > have ? have : room;
    if (n < 0) n = 0;
    w32(c, to + D_LOADED, r32(c, from + D_LOADED));
    for (uint32_t i = 0; i < (uint32_t)n * N_SIZE; i++)
        kr_write8(c, to + D_ENTRIES + i, kr_read8(c, from + D_ENTRIES + i));
    w32(c, to + D_COUNT, (uint32_t)n);
    c->r[0] = room >= have ? 0 : (uint32_t)DIRECTORY_FULL;
}

/* Where a named file of the current directory is, how long, and its flags. */
void kr_files_info(kr_ctx *c) {
    char name[256];
    kr_lib_string(c, c->r[4], name, sizeof name);
    uint32_t out = c->r[5], at = find(c, name, lib.current, 0);
    if (!at) { c->r[0] = (uint32_t)NOT_FOUND; return; }
    w32(c, out, r32(c, at + N_SECTOR) + FRAME);
    w32(c, out + 4, r32(c, at + N_BYTES));
    kr_write8(c, out + 8, kr_read8(c, at + N_FLAGS));
    c->r[0] = 0;
}

/* ---- requests --------------------------------------------------------------------------------- */

/* Report a request finished: what the game sees of it changes here. */
static void finish(kr_ctx *c, uint32_t file, int failed) {
    int32_t kind = r16(c, file + F_KIND);
    w32(c, file + F_REQUEST, 0);
    w16(c, file + F_KIND, 0);
    if (failed) {
        w16(c, file + F_STATE, FAILED);
        w16(c, file + F_ERROR, READ_FAILED);
        uint32_t fn = r32(c, file + F_ERROR_FN), arg = r32(c, file + F_ERROR_ARG);
        if (lib.error_fn && !lib.quiet) kr_lib_call(c, lib.error_fn, lib.error_arg, (uint32_t)READ_FAILED, 0, 0);
        if (fn && !lib.quiet) kr_lib_call(c, fn, arg, (uint32_t)READ_FAILED, 0, 0);
        return;
    }
    w16(c, file + F_STATE, FINISHED);
    if (kind == KIND_READ) {
        uint32_t asked = r32(c, file + F_ASKED), fn = r32(c, file + F_DONE_FN);
        w32(c, file + F_TRANSFERRED, asked * SECTOR);
        w32(c, file + F_POSITION, r32(c, file + F_POSITION) + asked);
        w16(c, file + F_PHASE, 2);
        if (fn && !lib.quiet) kr_lib_call(c, fn, r32(c, file + F_DONE_ARG), 0, 0, 0);
    }
}

/* Report the outstanding request finished. */
static void serve(kr_ctx *c) {
    uint32_t file = lib.active;
    if (!file || lib.serving) return;
    lib.serving = 1;
    int failed = lib.failed;
    lib.active = 0;
    lib.failed = 0;
    finish(c, file, failed);
    lib.serving = 0;
}

void kr_files_frame(kr_ctx *c) { serve(c); c->r[0] = 1; }
void kr_files_serve(kr_ctx *c) { serve(c); c->r[0] = 1; }
void kr_files_interrupt(kr_ctx *c) { (void)c; }

static void differs(const char *name, const uint32_t *arg, const char *what, uint32_t theirs, uint32_t ours);

static void ask(kr_ctx *c, int aligned) {
    uint32_t file = c->r[4], count = c->r[5], buffer = c->r[6];
    if (!is_open(c, file)) { c->r[0] = (uint32_t)NOT_OPEN; return; }
    if (lib.active && !instant) { c->r[0] = 0; return; }        /* the drive is busy: nothing is read */
    if (aligned && (buffer & 31u)) { c->r[0] = (uint32_t)NOT_ALIGNED; return; }
    int32_t first = (int32_t)r32(c, file + F_FIRST), at = first + (int32_t)r32(c, file + F_POSITION);
    int32_t end = first + (int32_t)r32(c, file + F_SECTORS);
    if (at < end && at + (int32_t)count > end) count = (uint32_t)(end - at);
    if (at >= end || !count) {
        w32(c, file + F_TRANSFERRED, 0);
        w16(c, file + F_STATE, FINISHED);
        c->r[0] = 0;
        return;
    }
    int failed;
    if (lib.quiet && !kr_is_ram(buffer)) {
        /* Shadow check of a read into non-RAM (e.g. AICA sound RAM): verify the disc
         * sectors against what the original library wrote without mutating hardware. */
        failed = at < (int32_t)FRAME;
        if (!failed) {
            size_t bytes = (size_t)count * SECTOR;
            uint8_t *tmp = malloc(bytes);
            if (!tmp) failed = 1;
            else {
                failed = kr_disc_read((uint32_t)at - FRAME, count, tmp) != count;
                if (!failed) {
                    for (size_t i = 0; i < bytes; i++) {
                        uint8_t theirs = kr_read8(c, buffer + (uint32_t)i);
                        if (theirs != tmp[i]) {
                            uint32_t a4[4] = {file, count, buffer, 0};
                            char where[80];
                            snprintf(where, sizeof where, "non-ram sectors byte %llu of %llu",
                                     (unsigned long long)i, (unsigned long long)bytes);
                            differs("kr_files_read", a4, where, theirs, tmp[i]);
                            break;
                        }
                    }
                }
                free(tmp);
            }
        }
    } else {
        failed = at < (int32_t)FRAME || !kr_disc_read_guest(c, (uint32_t)at - FRAME, count, buffer);
    }
    if (failed)
        fprintf(stderr, "katana-recomp: files: reading %u sectors at frame address %d failed\n", count, at);
    if (lib.log)
        fprintf(stderr, "files: read fad %d count %u -> %08x%s\n", at, count, buffer, aligned ? "" : " unaligned");
    w32(c, file + F_REQUEST, 1);
    w32(c, file + F_ASKED, count);
    w16(c, file + F_STATE, READING);
    w16(c, file + F_PHASE, 1);
    w16(c, file + F_KIND, KIND_READ);
    w32(c, file + F_TRANSFERRED, 0);
    if (instant) {                          /* finished already; the drive's own request, if any, stays out */
        finish(c, file, failed);
    } else {
        lib.failed = failed;
        lib.active = file;
    }
    c->r[0] = count;
}

void kr_files_read(kr_ctx *c) { ask(c, 1); }
void kr_files_read_unaligned(kr_ctx *c) { ask(c, 0); }

void kr_files_wait(kr_ctx *c) {
    uint32_t file = c->r[4];
    serve(c);
    int32_t state = is_open(c, file) ? r16(c, file + F_STATE) : NOT_OPEN;
    switch (state) {
    case IDLE: c->r[0] = (uint32_t)NOTHING_ASKED; break;
    case FINISHED: c->r[0] = 0; break;
    case FAILED:
    case FAILED_TOO: c->r[0] = (uint32_t)r16(c, file + F_ERROR); break;
    case READING:
    case STOPPING:
    case DRIVE:
        fprintf(stderr, "katana-recomp: files: a wait for %08x cannot end (state %d)\n", file, state);
        c->r[0] = (uint32_t)TIMED_OUT;
        break;
    default: c->r[0] = (uint32_t)BAD_STATE;
    }
}

/* Read and wait for it. The library tried again until the drive was free; here whatever
 * is outstanding is finished first. */
void kr_files_read_wait(kr_ctx *c) {
    uint32_t file = c->r[4];
    serve(c);
    ask(c, !(c->r[6] & 31u));
    if ((int32_t)c->r[0] < 0) return;
    c->r[4] = file;
    kr_files_wait(c);
}

static int32_t stop(kr_ctx *c, uint32_t file) {
    if (!is_open(c, file)) return NOT_OPEN;
    int32_t state = r16(c, file + F_STATE);
    if (state == READING || state == DRIVE) {
        if (lib.active != file) return BUSY;
        serve(c);
    }
    w16(c, file + F_STATE, IDLE);
    return 0;
}

void kr_files_stop(kr_ctx *c) { c->r[0] = (uint32_t)stop(c, c->r[4]); }

/* ---- files ------------------------------------------------------------------------------------ */

static uint32_t take_record(kr_ctx *c, uint32_t tag, uint32_t first, uint32_t bytes) {
    for (uint32_t i = 1; i <= lib.files; i++) {
        uint32_t file = record(i);
        if (is_open(c, file)) continue;
        reset(c, file, tag, first, bytes, 1);
        lib.last_error = 0;
        return file;
    }
    lib.last_error = NO_FILE_FREE;
    return 0;
}

void kr_files_open(kr_ctx *c) {
    char name[256];
    kr_lib_string(c, c->r[4], name, sizeof name);
    uint32_t dir = c->r[5] ? c->r[5] : lib.current, at = find(c, name, dir, 0), file = 0;
    if (!at) lib.last_error = NOT_FOUND;
    else file = take_record(c, (at - dir - D_ENTRIES) / N_SIZE + 1, r32(c, at + N_SECTOR) + FRAME, r32(c, at + N_BYTES));
    if (lib.log) {
        if (file) fprintf(stderr, "files: open \"%s\" fad %u bytes %u -> %08x\n", name, r32(c, file + F_FIRST),
                          r32(c, file + F_BYTES), file);
        else fprintf(stderr, "files: open \"%s\" failed (%d)\n", name, lib.last_error);
    }
    c->r[0] = file;
}

/* Open a run of sectors that has no name. */
void kr_files_open_range(kr_ctx *c) {
    uint32_t first = c->r[4], sectors = c->r[5], file = 0;
    if ((int32_t)first < (int32_t)(lib.data + FRAME)) lib.last_error = NOTHING_ASKED;
    else file = take_record(c, 0, first, sectors << 11);
    if (lib.log) fprintf(stderr, "files: open fad %u sectors %u -> %08x\n", first, sectors, file);
    c->r[0] = file;
}

void kr_files_close(kr_ctx *c) {
    uint32_t file = c->r[4];
    if (is_open(c, file)) {
        int32_t state = r16(c, file + F_STATE);
        if (state == READING || state == STOPPING || state == DRIVE) stop(c, file);
        w16(c, file + F_OPEN, 0);
    }
    if (file) c->r[0] = F_OPEN;                 /* what the library left there, and a caller tests it */
}

void kr_files_size(kr_ctx *c) {
    uint32_t file = c->r[4];
    if (!is_open(c, file)) { c->r[0] = 0; return; }
    w32(c, c->r[5], r32(c, file + F_BYTES));
    c->r[0] = 1;
}

void kr_files_sectors(kr_ctx *c) {
    uint32_t file = c->r[4];
    if (!is_open(c, file)) { c->r[0] = 0; return; }
    w32(c, c->r[5], r32(c, file + F_SECTORS));
    c->r[0] = 1;
}

int kr_files_place(kr_ctx *c, uint32_t file, struct kr_disc_file *place) {
    if (!is_open(c, file)) return 0;
    *place = (struct kr_disc_file){r32(c, file + F_FIRST) - FRAME, r32(c, file + F_BYTES)};
    return 1;
}

void kr_files_seek(kr_ctx *c) {
    uint32_t file = c->r[4];
    if (!is_open(c, file)) { c->r[0] = (uint32_t)NOT_OPEN; return; }
    int32_t to = (int32_t)c->r[5], sectors = (int32_t)r32(c, file + F_SECTORS);
    switch (c->r[6]) {
    case 0: break;
    case 1: to += (int32_t)r32(c, file + F_POSITION); break;
    case 2: to += sectors; break;
    default: c->r[0] = (uint32_t)BAD_ORIGIN; return;
    }
    if (to < 0 || to > sectors) { c->r[0] = (uint32_t)OUT_OF_RANGE; return; }
    w32(c, file + F_POSITION, (uint32_t)to);
    c->r[0] = 0;
}

void kr_files_tell(kr_ctx *c) {
    uint32_t file = c->r[4];
    c->r[0] = is_open(c, file) ? r32(c, file + F_POSITION) : 0;
}

void kr_files_at_end(kr_ctx *c) {
    uint32_t file = c->r[4];
    if (!is_open(c, file)) { c->r[0] = (uint32_t)NOT_OPEN; return; }
    w32(c, c->r[5], (int32_t)r32(c, file + F_POSITION) >= (int32_t)r32(c, file + F_SECTORS));
    c->r[0] = 0;
}

void kr_files_state(kr_ctx *c) {
    uint32_t file = c->r[4];
    c->r[0] = (uint32_t)(is_open(c, file) ? r16(c, file + F_STATE) : NOT_OPEN);
}

void kr_files_transferred(kr_ctx *c) {
    uint32_t file = c->r[4];
    c->r[0] = is_open(c, file) ? r32(c, file + F_TRANSFERRED) : 0;
}

void kr_files_error(kr_ctx *c) {
    uint32_t file = c->r[4];
    c->r[0] = is_open(c, file) ? (uint32_t)r16(c, file + F_ERROR) : 0;
}

void kr_files_on_file_error(kr_ctx *c) {
    uint32_t file = c->r[4];
    if (!file) return;
    if (!is_open(c, file)) { c->r[0] = 0; return; }
    w32(c, file + F_ERROR_FN, c->r[5]);
    w32(c, file + F_ERROR_ARG, c->r[6]);
    c->r[0] = kr_get_sr(c);
}

/* ---- the drive and the disc's music ----------------------------------------------------------- */

void kr_files_drive(kr_ctx *c) { c->r[0] = drive_record(); }
void kr_files_busy(kr_ctx *c) { c->r[0] = lib.active; }

void kr_files_drive_status(kr_ctx *c) {
    c->r[0] = kr_disc_audio_state() == KR_DISC_AUDIO_PLAYING ? 3 : 1;      /* playing, or paused */
}

/* Take the drive's own record for a request. No, if its last one is outstanding; and the
 * drive takes nothing while a file's is. */
static int claim(kr_ctx *c) {
    uint32_t file = drive_record();
    if (lib.active == file) return 0;
    reset(c, file, 0, 0, 0, 0);
    return !lib.active;
}

static void pend(kr_ctx *c, int kind) {
    uint32_t file = drive_record();
    w32(c, file + F_REQUEST, 1);
    w16(c, file + F_STATE, DRIVE);
    w16(c, file + F_KIND, kind);
    lib.active = file;
    c->r[0] = 0;
}

/* Ask what the music is doing. The answer is in the work area when the request is finished. */
void kr_files_audio_poll(kr_ctx *c) {
    if (!claim(c)) { c->r[0] = (uint32_t)BUSY; return; }
    uint32_t state = kr_disc_audio_state();
    for (uint32_t i = 0; i < 14; i++) kr_write8(c, lib.work + POLL + i, i == 1 ? (uint8_t)state : 0);
    pend(c, KIND_POLL);
}

void kr_files_audio_play(kr_ctx *c) {
    uint32_t first = c->r[4], last = c->r[5], repeat = c->r[6];
    if ((int32_t)first < 3 || !claim(c)) { c->r[0] = (uint32_t)BUSY; return; }
    lib.failed = !kr_disc_audio_play(first, last, repeat);
    if (lib.log) fprintf(stderr, "files: play tracks %u-%u repeat %u%s\n", first, last, repeat, lib.failed ? " failed" : "");
    pend(c, KIND_COMMAND);
}

void kr_files_audio_pause(kr_ctx *c) {
    if (!claim(c)) { c->r[0] = (uint32_t)BUSY; return; }
    kr_disc_audio_pause();
    if (lib.log) fprintf(stderr, "files: pause the music\n");
    pend(c, KIND_COMMAND);
}

void kr_files_audio_resume(kr_ctx *c) {
    if (!claim(c)) { c->r[0] = (uint32_t)BUSY; return; }
    kr_disc_audio_resume();
    if (lib.log) fprintf(stderr, "files: resume the music\n");
    pend(c, KIND_COMMAND);
}

/* ---- starting and stopping -------------------------------------------------------------------- */

void kr_files_on_error(kr_ctx *c) {
    lib.error_fn = c->r[4];
    lib.error_arg = c->r[5];
    c->r[0] = kr_get_sr(c);
}

void kr_files_start(kr_ctx *c) {
    uint32_t files = c->r[4], work = c->r[5], entries = c->r[6], dir = c->r[7];
    if (lib.work) { c->r[0] = 0; return; }
    if (work & 31u) { c->r[0] = (uint32_t)NOT_ALIGNED; return; }
    memset(&lib, 0, sizeof lib);
    lib.log = getenv("KR_LOG_FILES") != NULL;
    uint8_t volume[SECTOR];
    lib.work = work;
    lib.files = files;
    lib.current = dir;
    for (uint32_t i = 0; i <= files; i++) {
        w16(c, record(i) + F_OPEN, 0);
        w32(c, record(i) + F_LIBRARY, work);
    }
    reset(c, drive_record(), 0, 0, 0, 1);
    if (!kr_disc_data_start(&lib.data) || !own_sector(c, lib.data + 16, volume) ||
            volume[0] != 1 || memcmp(volume + 1, "CD001", 5)) {
        fprintf(stderr, "katana-recomp: files: the disc has no ISO 9660 volume\n");
        lib.work = 0;
        c->r[0] = (uint32_t)READ_FAILED;
        return;
    }
    lib.root = le32(volume + 156 + 2);
    lib.root_bytes = le32(volume + 156 + 10);
    w32(c, dir + D_COUNT, 0);
    w32(c, dir + D_ROOM, entries);
    w32(c, dir + D_LOADED, 0);
    int32_t result = fill(c, dir, lib.root, lib.root_bytes);
    if (lib.log)
        fprintf(stderr, "files: start with %u files, root fad %u, %u entries, result %d\n", files, lib.root + FRAME,
                r32(c, dir + D_COUNT), result);
    c->r[0] = (uint32_t)result;
}

void kr_files_finish(kr_ctx *c) {
    for (uint32_t i = 0; lib.work && i <= lib.files; i++) w16(c, record(i) + F_OPEN, 0);
    lib.work = 0;
    lib.active = 0;
    lib.failed = 0;
}

void kr_files_unsupported(kr_ctx *c) {
    fprintf(stderr, "katana-recomp: files: a function of the file library that has no native replacement "
                    "was called (it would return to %08x)\n", c->pr);
    exit(2);
}

/* ---- checking the replacements against the library they replace ------------------------------- */

/* kr_files_check runs the game's own function, then the replacement with the same
 * arguments in a second copy of main memory, and compares what each left: the result,
 * every file's record, and whatever else that function writes. The game goes on with
 * the original's answers and timing, so a whole run is checked call by call without
 * being changed by the checking. A game wraps each replaced address with it, and leaves
 * out the library's calls to itself. The runner prints the count when it ends.
 *
 * The copy is made when the library is started. The replacement reads nothing of the
 * game's but the names it is given, which are copied across before each call. */

static struct {
    uint8_t *ram;
    unsigned long calls, differences;
    int pending;
    kr_fn pending_native;
    kr_ctx pending_twin;
    uint32_t pending_arg[4];
    const char *pending_name;
} check;
#define RAM_SIZE (16u << 20)
#define AT(address) ((address) & (RAM_SIZE - 1u))

unsigned long kr_files_check_differences(void) { return check.differences; }

void kr_files_check_report(void) {
    if (!check.ram) return;
    fprintf(stderr, "katana-recomp: files check: %lu calls compared, %lu differences\n", check.calls, check.differences);
}

static void differs(const char *name, const uint32_t *arg, const char *what, uint32_t theirs, uint32_t ours) {
    if (check.differences++ < 40)
        fprintf(stderr, "files check: %s(%08x, %08x, %08x, %08x) %s: the library %08x, the replacement %08x\n",
                name, arg[0], arg[1], arg[2], arg[3], what, theirs, ours);
}

static uint32_t peek(const uint8_t *ram, uint32_t address, unsigned bytes) {
    uint32_t v = 0;
    for (unsigned i = 0; i < bytes; i++) v |= (uint32_t)ram[AT(address + i)] << (8 * i);
    return v;
}

static void check_bytes(const char *name, const uint32_t *arg, const char *what, uint32_t address, uint32_t bytes,
                        const uint8_t *real) {
    if (!memcmp(real + AT(address), check.ram + AT(address), bytes)) return;
    uint32_t i = 0;
    while (real[AT(address + i)] == check.ram[AT(address + i)]) i++;
    char where[64];
    snprintf(where, sizeof where, "%s byte %u of %u", what, i, bytes);
    differs(name, arg, where, real[AT(address + i)], check.ram[AT(address + i)]);
}

static void check_records(const char *name, const uint32_t *arg, const uint8_t *real) {
    static const struct { uint8_t at, bytes; const char *what; } field[] = {
        {F_LIBRARY, 4, "library"}, {F_TAG, 4, "tag"}, {F_FIRST, 4, "first sector"}, {F_BYTES, 4, "bytes"},
        {F_SECTORS, 4, "sectors"}, {F_POSITION, 4, "position"}, {F_TRANSFERRED, 4, "transferred"}, {F_ASKED, 4, "asked"},
        {F_DONE_FN, 4, "done function"}, {F_ERROR_FN, 4, "error function"}, {F_ERROR_ARG, 4, "error argument"},
        {F_KIND, 2, "kind"}, {F_PHASE, 2, "phase"}, {F_OPEN, 2, "open"}, {F_STATE, 2, "state"}, {F_ERROR, 2, "error"},
    };
    for (uint32_t i = 0; i <= lib.files; i++) {
        char what[48];
        for (size_t f = 0; f < sizeof field / sizeof field[0]; f++) {
            uint32_t theirs = peek(real, record(i) + field[f].at, field[f].bytes);
            uint32_t ours = peek(check.ram, record(i) + field[f].at, field[f].bytes);
            if (theirs == ours) continue;
            snprintf(what, sizeof what, "record %u %s", i, field[f].what);
            differs(name, arg, what, theirs, ours);
        }
        int theirs = peek(real, record(i) + F_REQUEST, 4) != 0, ours = peek(check.ram, record(i) + F_REQUEST, 4) != 0;
        snprintf(what, sizeof what, "record %u request outstanding", i);
        if (theirs != ours) differs(name, arg, what, (uint32_t)theirs, (uint32_t)ours);
    }
}

static void check_directory(const char *name, const uint32_t *arg, uint32_t dir, const uint8_t *real) {
    static const char *const head[] = {"directory entries", "directory room", "directory loaded"};
    for (uint32_t i = 0; i < 3; i++)
        if (peek(real, dir + 4 * i, 4) != peek(check.ram, dir + 4 * i, 4))
            differs(name, arg, head[i], peek(real, dir + 4 * i, 4), peek(check.ram, dir + 4 * i, 4));
    int32_t count = (int32_t)peek(real, dir + D_COUNT, 4);
    for (int32_t i = 0; i < count && i < 4096; i++) {
        uint32_t at = dir + D_ENTRIES + N_SIZE * (uint32_t)i;
        char what[48];
        snprintf(what, sizeof what, "directory entry %d", i);
        if (memcmp(real + AT(at), check.ram + AT(at), N_NAME) ||
                strncmp((const char *)real + AT(at + N_NAME), (const char *)check.ram + AT(at + N_NAME), NAME_LENGTH + 1))
            differs(name, arg, what, peek(real, at, 4), peek(check.ram, at, 4));
    }
}

static void run_shadow_check(kr_fn native, kr_ctx *twin, const uint32_t *arg, const char *name,
                             int has_result, uint32_t result) {
    int named = native == kr_files_dir_load || native == kr_files_open || native == kr_files_info;
    if (named && kr_is_ram(arg[0]) && AT(arg[0]) + 256u <= RAM_SIZE)
        memcpy(check.ram + AT(arg[0]), kr_ram + AT(arg[0]), 256);
    uint8_t *real = kr_ram;
    kr_ram = check.ram;
    lib.quiet = 1;
    native(twin);
    lib.quiet = 0;
    kr_ram = real;
    check.calls++;

    if (has_result && native != kr_files_finish && native != kr_files_interrupt && result != twin->r[0])
        differs(name, arg, "result", result, twin->r[0]);
    if (!lib.work) return;
    check_records(name, arg, real);
    if (native == kr_files_start) check_directory(name, arg, arg[3], real);
    if (native == kr_files_dir_prepare) check_directory(name, arg, arg[0], real);
    if (native == kr_files_dir_load) check_directory(name, arg, arg[1] ? arg[1] : lib.current, real);
    if (native == kr_files_dir_set) check_directory(name, arg, lib.current, real);
    if (native == kr_files_info && (!has_result || result == 0)) check_bytes(name, arg, "answer", arg[1], 9, real);
    if ((native == kr_files_size || native == kr_files_sectors) && (!has_result || result == 1))
        check_bytes(name, arg, "answer", arg[1], 4, real);
    if (native == kr_files_at_end && (!has_result || result == 0)) check_bytes(name, arg, "answer", arg[1], 4, real);
    if (native == kr_files_audio_poll && (!has_result || result == 0))
        check_bytes(name, arg, "music", lib.work + POLL, 14, real);
    if ((native == kr_files_read || native == kr_files_read_unaligned) && has_result &&
            (int32_t)result > 0 && result < 8192u && kr_is_ram(arg[2]))
        check_bytes(name, arg, "sectors", arg[2], result * SECTOR, real);
    if (native == kr_files_read_wait && (!has_result || result == 0) && arg[1] < 8192u && kr_is_ram(arg[2])) {
        /* The original was cut at the end of the file; so much the replacement read too. */
        uint32_t file = arg[0], got = peek(real, file + F_TRANSFERRED, 4);
        if (got <= arg[1] * SECTOR) check_bytes(name, arg, "sectors", arg[2], got, real);
    }
}

void kr_files_check(kr_ctx *c, kr_fn original, kr_fn native, const char *name) {
    /* If a previous blocking call (such as gdFsRead waiting across a VBlank interrupt)
     * unwound via c->resume before returning, complete its shadow check once non-ISR
     * code reaches the next file-library call. */
    if (check.pending && check.ram && native != kr_files_frame && native != kr_files_interrupt) {
        check.pending = 0;
        run_shadow_check(check.pending_native, &check.pending_twin, check.pending_arg, check.pending_name, 0, 0);
    }
    uint32_t arg[4] = {c->r[4], c->r[5], c->r[6], c->r[7]};
    kr_ctx twin = *c;
    if (native == kr_files_start && !check.ram) {
        check.ram = malloc(RAM_SIZE);
        if (!check.ram) { perror("katana-recomp: files check"); exit(2); }
        memcpy(check.ram, kr_ram, RAM_SIZE);
    }
    original(c);
    if (!check.ram) return;
    if (c->resume) {
        if (native != kr_files_frame && native != kr_files_interrupt) {
            check.pending = 1;
            check.pending_native = native;
            check.pending_twin = twin;
            memcpy(check.pending_arg, arg, sizeof arg);
            check.pending_name = name;
        }
        return;
    }
    run_shadow_check(native, &twin, arg, name, 1, c->r[0]);
}

/* The library's part of a save state: what it was asked to do and how far it has got. */
void kr_files_register_state(void) {
    kr_state_block("files", &lib, sizeof lib, KR_STATE_GAME);
    kr_state_block("files-instant", &instant, sizeof instant, KR_STATE_GAME);
}
