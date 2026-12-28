/* katana-recomp runtime: the disc, and the boot ROM's GD-ROM calls.
 *
 * kr_disc_open takes the disc in one of three forms (docs/disc-images.md):
 *
 *   - a CHD image (`.chd`), read through the vendored libchdr when the build defines
 *     KR_WITH_CHD;
 *   - a GDI image (`.gdi`): a list of track files, each of 2352-byte sectors or of
 *     2048-byte ones;
 *   - a directory written by tools/dcdisc.py ("tracks"): disc.toc and one trackNN.iso of
 *     2048-byte sectors per data track. Audio tracks there are optional: `dcdisc.py audio`
 *     writes each as trackNN.raw (2352-byte sectors of 16-bit little-endian stereo), looked
 *     for in the directory given to kr_disc_cdda, else the one KR_CDDA names, else beside
 *     disc.toc. A track without its file plays as silence, in the same time.
 *
 * Every form gives the game the same disc: tracks start where the image says, and a track
 * runs on to where the next one starts. A CHD keeps the gap before the next track as
 * sectors of zeros; a GDI's track file stops before it, and the gap reads as zeros here, so
 * a GDI and a CHD of one disc give the same table of contents and the same sectors.
 * Whatever plays is handed to the mixer as its disc input; the game never sees the
 * samples, only the drive's state.
 *
 * A native file library reaches the same disc through kr/kr_disc.h: sectors by LBA, and
 * play, pause and resume for the music. It sends no commands.
 *
 * GD-ROM calls arrive through the vector at 0x8C0000BC with r6 selecting the group
 * (0: drive functions, -1: miscellaneous) and r7 the function. Drive commands are
 * carried out when they are sent and report "completed" when checked; reads copy
 * straight into memory. Sector addresses in commands are frame addresses (LBA + 150).
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE) && !defined(_DEFAULT_SOURCE)
#define _POSIX_C_SOURCE 200809L      /* fseeko and ftello under -std=c11 */
#endif
#include "kr/kr.h"
#include "kr/kr_disc.h"
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <wchar.h>
#endif
#ifdef KR_WITH_CHD
#include <libchdr/chd.h>
#endif

#define FAD_OFFSET 150u
#define SECTOR 2048u
#define AUDIO_SECTOR 2352u
#define SECTOR_FRAMES 588u           /* stereo sample frames in one sector of an audio track */
#define HD_AREA 45000u               /* the first sector of a GD-ROM's high-density area */
#define CHD_FRAME 2448u              /* a CHD keeps each sector with its 96 bytes of subcode */
#define CHD_PADDING 4u               /* and stores every track as a whole number of 4-frame runs */

/* Where a track's sectors are kept. */
enum { KEPT_NOWHERE, KEPT_IN_FILE, KEPT_IN_CHD };

static struct track {
    int number, data;
    uint32_t lba, frames;            /* frames: up to where the next track starts */
    int kept;
    FILE *f;                         /* kept in a file: its own handle */
    int64_t offset;                  /* where in the file the first sector starts */
    uint32_t width;                  /* bytes kept per sector: 2048 (user data) or 2352 (all of it) */
    uint32_t stored;                 /* sectors kept; those after them read as zeros */
    uint32_t first;                  /* kept in the CHD: the track's first frame there */
} tracks[100];
static int n_tracks;
static int log_gdrom;

/* ---- files ------------------------------------------------------------------------------------ */

/* Paths are UTF-8. Windows' fopen takes the local code page, so it goes through _wfopen. */
static FILE *open_file(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t wide[1024], wmode[8];
    size_t n = 0;
    for (const unsigned char *s = (const unsigned char *)path; *s; ) {
        uint32_t cp;
        int more;
        if (*s < 0x80) { cp = *s; more = 0; }
        else if ((*s & 0xE0) == 0xC0) { cp = *s & 0x1Fu; more = 1; }
        else if ((*s & 0xF0) == 0xE0) { cp = *s & 0x0Fu; more = 2; }
        else if ((*s & 0xF8) == 0xF0) { cp = *s & 0x07u; more = 3; }
        else return NULL;
        s++;
        for (int i = 0; i < more; i++, s++) {
            if ((*s & 0xC0) != 0x80) return NULL;
            cp = cp << 6 | (*s & 0x3Fu);
        }
        if (cp >= 0x10000u) {
            if (n + 2 >= sizeof wide / sizeof wide[0] || cp > 0x10FFFFu) return NULL;
            cp -= 0x10000u;
            wide[n++] = (wchar_t)(0xD800u | cp >> 10);
            wide[n++] = (wchar_t)(0xDC00u | (cp & 0x3FFu));
        } else {
            if (n + 1 >= sizeof wide / sizeof wide[0]) return NULL;
            wide[n++] = (wchar_t)cp;
        }
    }
    wide[n] = 0;
    for (n = 0; mode[n] && n + 1 < sizeof wmode / sizeof wmode[0]; n++) wmode[n] = (wchar_t)mode[n];
    wmode[n] = 0;
    return _wfopen(wide, wmode);
#else
    return fopen(path, mode);
#endif
}

static int seek_to(FILE *f, int64_t at) {
#ifdef _WIN32
    if (_ftelli64(f) == at) return 1;            /* reading on: keep what is buffered */
    return _fseeki64(f, at, SEEK_SET) == 0;
#else
    if (ftello(f) == (off_t)at) return 1;
    return fseeko(f, (off_t)at, SEEK_SET) == 0;
#endif
}

static int64_t file_size(FILE *f) {
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END)) return -1;
    return _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END)) return -1;
    return (int64_t)ftello(f);
#endif
}

static void close_tracks(struct track *list, int count) {
    for (int i = 0; i < count; ++i)
        if (list[i].f) fclose(list[i].f);
}

/* ---- the CHD ------------------------------------------------------------------------------------ */

#ifdef KR_WITH_CHD
static struct image {
    chd_file *chd;
    FILE *handle;                    /* libchdr reads through it and leaves closing it to us */
    uint32_t hunk_bytes, hunk_frames;
    struct hunk { uint32_t number, used; uint8_t *data; } hunks[4];   /* the hunks read last */
    uint32_t clock;
} image;

static void image_close(struct image *im) {
    if (im->chd) chd_close(im->chd);
    if (im->handle) fclose(im->handle);
    for (int i = 0; i < 4; i++) free(im->hunks[i].data);
    memset(im, 0, sizeof *im);
}

/* The 2448 bytes of one frame of the CHD, or NULL if its hunk cannot be read. */
static const uint8_t *chd_frame(uint32_t frame) {
    uint32_t number = frame / image.hunk_frames, at = frame % image.hunk_frames * CHD_FRAME;
    struct hunk *oldest = &image.hunks[0];
    for (int i = 0; i < 4; i++) {
        struct hunk *h = &image.hunks[i];
        if (h->used && h->number == number) {
            h->used = ++image.clock;
            return h->data + at;
        }
        if (h->used < oldest->used) oldest = h;
    }
    if (!oldest->data && !(oldest->data = malloc(image.hunk_bytes))) return NULL;
    oldest->used = 0;
    if (chd_read(image.chd, number, oldest->data) != CHDERR_NONE) {
        fprintf(stderr, "katana-recomp: the CHD's hunk %u cannot be read\n", number);
        return NULL;
    }
    oldest->number = number;
    oldest->used = ++image.clock;
    return oldest->data + at;
}
#endif

/* ---- reading sectors ----------------------------------------------------------------------------- */

/* Sectors k to k + n - 1 of data track t: 2048 bytes of user data each. Sectors after
 * those the image keeps read as zeros. Returns the number read. */
static uint32_t read_data(struct track *t, uint32_t k, uint32_t n, uint8_t *dst) {
    if (t->kept == KEPT_NOWHERE) return 0;
    uint32_t done = 0;
    while (done < n) {
        uint32_t at = k + done;
        uint8_t *out = dst + (size_t)done * SECTOR;
        if (at >= t->stored) {
            memset(out, 0, (size_t)(n - done) * SECTOR);
            return n;
        }
        uint32_t run = n - done;
        if (run > t->stored - at) run = t->stored - at;
        if (t->kept == KEPT_IN_FILE && t->width == SECTOR) {
            if (!seek_to(t->f, t->offset + (int64_t)at * SECTOR)) return done;
            size_t got = fread(out, SECTOR, run, t->f);
            done += (uint32_t)got;
            if (got != run) return done;
        } else if (t->kept == KEPT_IN_FILE) {
            /* Whole Mode 1 sectors: sync and header, then the user data. Read a run at once. */
            static uint8_t raw[28 * AUDIO_SECTOR];
            if (run > 28) run = 28;
            if (!seek_to(t->f, t->offset + (int64_t)at * AUDIO_SECTOR) ||
                    fread(raw, AUDIO_SECTOR, run, t->f) != run) return done;
            for (uint32_t i = 0; i < run; i++) memcpy(out + (size_t)i * SECTOR, raw + (size_t)i * AUDIO_SECTOR + 16, SECTOR);
            done += run;
        } else {
#ifdef KR_WITH_CHD
            const uint8_t *frame = chd_frame(t->first + at);
            if (!frame) return done;
            memcpy(out, frame + (t->width == AUDIO_SECTOR ? 16u : 0u), SECTOR);
            done++;
#else
            return done;
#endif
        }
    }
    return done;
}

/* `bytes` bytes of audio track t from byte `at` of it, as 16-bit little-endian stereo. Bytes
 * after the sectors the image keeps are zeros. Returns 0 if the image cannot be read. */
static int read_audio(struct track *t, uint64_t at, unsigned bytes, uint8_t *dst) {
    if (t->kept == KEPT_NOWHERE) return 0;
    uint64_t kept = (uint64_t)t->stored * AUDIO_SECTOR;
    if (at + bytes > kept) {
        unsigned zeros = at >= kept ? bytes : (unsigned)(at + bytes - kept);
        memset(dst + (bytes - zeros), 0, zeros);
        bytes -= zeros;
    }
    if (!bytes) return 1;
    if (t->kept == KEPT_IN_FILE)
        return seek_to(t->f, t->offset + (int64_t)at) && fread(dst, 1, bytes, t->f) == bytes;
#ifdef KR_WITH_CHD
    /* A CHD keeps CD audio with the high byte of each sample first. */
    while (bytes) {
        const uint8_t *frame = chd_frame(t->first + (uint32_t)(at / AUDIO_SECTOR));
        if (!frame) return 0;
        unsigned from = (unsigned)(at % AUDIO_SECTOR), n = AUDIO_SECTOR - from;
        if (n > bytes) n = bytes;
        for (unsigned i = 0; i < n; i++) dst[i] = frame[(from + i) ^ 1u];
        dst += n;
        at += n;
        bytes -= n;
    }
    return 1;
#else
    return 0;
#endif
}

/* Read 2048-byte sectors by LBA. Returns the number read. */
uint32_t kr_disc_read(uint32_t lba, uint32_t count, uint8_t *dst) {
    uint32_t done = 0;
    while (done < count) {
        struct track *t = NULL;
        for (int i = 0; i < n_tracks; i++)
            if (tracks[i].lba <= lba + done && lba + done < tracks[i].lba + tracks[i].frames) t = &tracks[i];
        if (!t || !t->data) break;
        uint32_t first = lba + done - t->lba;
        uint32_t n = count - done;
        if (n > t->frames - first) n = t->frames - first;
        uint32_t got = read_data(t, first, n, dst + (size_t)done * SECTOR);
        done += got;
        if (got != n) break;
    }
    return done;
}

size_t kr_disc_read_file(void *file, uint64_t offset, void *to, size_t bytes) {
    const struct kr_disc_file *f = file;
    uint8_t *out = to, sector[SECTOR];
    if (offset >= f->bytes) return 0;
    if (bytes > f->bytes - offset) bytes = (size_t)(f->bytes - offset);
    size_t done = 0;
    while (done < bytes) {
        uint32_t lba = f->lba + (uint32_t)((offset + done) / SECTOR), skip = (uint32_t)((offset + done) % SECTOR);
        size_t left = bytes - done, whole = left / SECTOR;
        if (!skip && whole) {
            uint32_t got = kr_disc_read(lba, (uint32_t)whole, out + done);
            done += (size_t)got * SECTOR;
            if (got != whole) break;
        } else {                                       /* the first or the last one, of which only a part is wanted */
            size_t part = SECTOR - skip < left ? SECTOR - skip : left;
            if (kr_disc_read(lba, 1, sector) != 1) break;
            memcpy(out + done, sector + skip, part);
            done += part;
        }
    }
    return done;
}

/* ---- the GD-ROM calls ---------------------------------------------------------------------- */

enum { NO_ACTIVE = 0, PROCESSING = 1, COMPLETED = 2, FAILED = -1 };
#ifndef KR_STANDALONE
enum { DRIVE_PAUSED = 1, DRIVE_STANDBY = 2, DRIVE_PLAYING = 3 };
#define DISC_GDROM 0x80u

enum {
    CMD_PIOREAD = 16, CMD_DMAREAD = 17, CMD_GETTOC = 18, CMD_GETTOC2 = 19,
    CMD_PLAY = 20, CMD_PLAY2 = 21, CMD_PAUSE = 22, CMD_RELEASE = 23, CMD_INIT = 24,
    CMD_SEEK = 27, CMD_STOP = 33, CMD_GETSCD = 34, CMD_GETSES = 35,
    CMD_GETVER = 40,
};

static struct request { uint32_t id; int32_t result; uint32_t status[4]; } active;
static uint32_t next_id = 1;
static uint32_t sector_mode[4] = {0, 0x2000, 0x400, 2048};
#endif

/* CDDA transport only. The TOC supplies durations even when no audio samples
 * were exported. Keep the elapsed interval in cycles across pause/resume so
 * fractional sectors never depend on the polling frequency. */
enum { AUDIO_PLAYING = KR_DISC_AUDIO_PLAYING, AUDIO_PAUSED = KR_DISC_AUDIO_PAUSED,
       AUDIO_ENDED = KR_DISC_AUDIO_ENDED };
static struct drive_audio {
    uint32_t first, sectors, repeat, state;
    uint64_t origin, elapsed;
    uint32_t start, pass;            /* first LBA of the range; repeats already played */
    uint64_t cursor;                 /* the next sample frame, counted from the range's start */
} audio;
static char cdda_dir[1024];

static void audio_clear(void) {
    memset(&audio, 0, sizeof audio);
}

/* Whatever sounded before a change of the drive's state is mixed before the change. */
static void audio_sync(void) {
    kr_mixer_render(kr_audio_tick());
}

/* The mixer's disc input: the next `count` frames of what the drive is playing. */
static unsigned cd_frames(int16_t *out, unsigned count, void *user) {
    (void)user;
    if (audio.state != AUDIO_PLAYING) return 0;
    uint64_t length = (uint64_t)audio.sectors * SECTOR_FRAMES;
    unsigned done = 0;
    while (done < count) {
        if (audio.cursor >= length) {
            if (audio.repeat != 15) {            /* 15 repeats for ever */
                if (audio.pass >= audio.repeat) break;
                audio.pass++;
            }
            audio.cursor = 0;
        }
        uint32_t lba = audio.start + (uint32_t)(audio.cursor / SECTOR_FRAMES);
        struct track *t = NULL;
        for (int i = 0; i < n_tracks; i++)
            if (tracks[i].lba <= lba && lba < tracks[i].lba + tracks[i].frames) t = &tracks[i];
        if (!t) break;
        uint64_t begin = (uint64_t)(t->lba - audio.start) * SECTOR_FRAMES;
        uint64_t end = begin + (uint64_t)t->frames * SECTOR_FRAMES;
        unsigned n = count - done;
        if (n > end - audio.cursor) n = (unsigned)(end - audio.cursor);
        int16_t *dst = out + 2u * done;
        unsigned got = 0;
        while (got < n) {
            uint8_t bytes[2048];
            unsigned want = n - got > sizeof bytes / 4u ? (unsigned)(sizeof bytes / 4u) : n - got;
            uint64_t at = (audio.cursor - begin + got) * 4u;
            if (t->data || !read_audio(t, at, want * 4u, bytes)) break;
            for (unsigned i = 0; i < 2u * want; i++)
                dst[2u * got + i] = (int16_t)(uint16_t)(bytes[2u * i] | bytes[2u * i + 1u] << 8);
            got += want;
        }
        memset(dst + 2u * got, 0, (size_t)(n - got) * 2u * sizeof *dst);
        done += n;
        audio.cursor += n;
    }
    return done;
}

void kr_disc_cdda(const char *dir) {
    snprintf(cdda_dir, sizeof cdda_dir, "%s", dir ? dir : "");
}

/* Parse a number of up to 24 bits without overflowing scanf conversions, including on
 * 32-bit hosts. */
static int number(const char *s, uint32_t *out) {
    if (!s || !*s) return 0;
    uint32_t v = 0;
    for (; *s; ++s) {
        unsigned digit = (unsigned)(*s - '0');
        if (digit > 9 || v > (0xFFFFFFu - digit) / 10u) return 0;
        v = v * 10u + digit;
    }
    *out = v;
    return 1;
}

/* A track list in the bounds kr_disc.c works in: 24-bit frame addresses, and no track
 * across the start of the high-density area. */
static int in_bounds(const struct track *t) {
    return t->frames && t->lba + t->frames + FAD_OFFSET <= 0xFFFFFFu &&
           !(t->lba < HD_AREA && t->lba + t->frames > HD_AREA);
}

/* ---- a folder written by tools/dcdisc.py ---------------------------------------------------- */

/* Accept only the local track names produced by dcdisc.py. */
static int parse_toc(FILE *toc, const char *dir, struct track *list, int *count) {
    const char *ws = " \t\r\n";
    char line[512], path[1024];
    while (fgets(line, sizeof line, toc)) {
        if (!strchr(line, '\n') && !feof(toc)) return 0;
        char *first = strtok(line, ws);
        if (!first || *first == '#') continue;
        uint32_t n, lba, frames;
        if (!number(first, &n) || n < 1 || n > 99) return 0;
        char *type = strtok(NULL, ws);
        if (!type || (strcmp(type, "audio") && strcmp(type, "data"))) return 0;
        if (!number(strtok(NULL, ws), &lba) || !number(strtok(NULL, ws), &frames)) return 0;
        char *file = strtok(NULL, ws);
        if (!file || strtok(NULL, ws)) return 0;
        struct track *t = &list[*count];
        *t = (struct track){.number = (int)n, .data = !strcmp(type, "data"), .lba = lba, .frames = frames};
        if (!in_bounds(t)) return 0;
        if (*count) {
            const struct track *prev = &list[*count - 1];
            if ((int)n <= prev->number || lba < prev->lba + prev->frames) return 0;
        }
        if (strcmp(file, "-")) {
            char expected[16];
            snprintf(expected, sizeof expected, "track%02u.iso", (unsigned)n);
            if (!t->data || strcmp(file, expected)) return 0;
            int len = snprintf(path, sizeof path, "%s/%s", dir, file);
            if (len < 0 || (size_t)len >= sizeof path) return 0;
            t->f = open_file(path, "rb");
            if (!t->f) { perror(path); return 0; }
            t->kept = KEPT_IN_FILE;
            t->width = SECTOR;
            t->stored = frames;
        }
        (*count)++;
    }
    return *count > 0 && !ferror(toc);
}

/* Open trackNN.raw for each audio track that has one of the right size. */
static void open_audio(struct track *list, int count, const char *dir) {
    int wanted = 0, found = 0;
    char path[1100];
    for (int i = 0; i < count; i++) {
        struct track *t = &list[i];
        if (t->data) continue;
        wanted++;
        int len = snprintf(path, sizeof path, "%s/track%02d.raw", dir, t->number);
        if (len < 0 || (size_t)len >= sizeof path) continue;
        FILE *f = open_file(path, "rb");
        if (!f) continue;
        int64_t size = file_size(f);
        if (size < 0 || (uint64_t)size != (uint64_t)t->frames * AUDIO_SECTOR) {
            fprintf(stderr, "katana-recomp: %s is not %u sectors of %u bytes; track %d stays silent\n",
                    path, t->frames, AUDIO_SECTOR, t->number);
            fclose(f);
            continue;
        }
        t->f = f;
        t->kept = KEPT_IN_FILE;
        t->width = AUDIO_SECTOR;
        t->offset = 0;
        t->stored = t->frames;
        found++;
    }
    if (found)
        fprintf(stderr, "katana-recomp: disc audio for %d of %d audio tracks from %s\n", found, wanted, dir);
}

static int open_folder(const char *dir, struct track *list, int *count) {
    char path[1024];
    int len = snprintf(path, sizeof path, "%s/disc.toc", dir);
    if (len < 0 || (size_t)len >= sizeof path) return 0;
    FILE *toc = open_file(path, "r");
    if (!toc) {
        fprintf(stderr, "katana-recomp: %s is not a disc: give a .chd or .gdi image, or a folder with disc.toc\n", dir);
        return 0;
    }
    int ok = parse_toc(toc, dir, list, count);
    fclose(toc);
    if (!ok) {
        fprintf(stderr, "katana-recomp: invalid or incomplete disc.toc in %s\n", dir);
        return 0;
    }
    const char *audio_dir = cdda_dir[0] ? cdda_dir : getenv("KR_CDDA");
    open_audio(list, *count, audio_dir && *audio_dir ? audio_dir : dir);
    return 1;
}

/* ---- a GDI image ------------------------------------------------------------------------------ */

static int number64(const char *s, int64_t *out) {
    if (!s || !*s) return 0;
    int64_t v = 0;
    for (; *s; ++s) {
        unsigned digit = (unsigned)(*s - '0');
        if (digit > 9 || v > (INT64_MAX - digit) / 10) return 0;
        v = v * 10 + digit;
    }
    *out = v;
    return 1;
}

/* A GDI line: number, first sector, control (4 for data), sector size, file name (quoted if
 * it holds spaces), the track's byte offset in that file. */
static int gdi_fields(char *s, char *field[6]) {
    int n = 0;
    for (;;) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (!*s) return n == 6;
        if (n == 6) return 0;
        if (*s == '"') {
            field[n++] = ++s;
            while (*s && *s != '"') s++;
            if (!*s) return 0;
        } else {
            field[n++] = s;
            while (*s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') s++;
            if (!*s) continue;
        }
        *s++ = 0;
    }
}

static int gdi_error(FILE *gdi, const char *path, const char *what, int track) {
    if (gdi) fclose(gdi);
    if (track) fprintf(stderr, "katana-recomp: %s: track %d %s\n", path, track, what);
    else fprintf(stderr, "katana-recomp: %s: %s\n", path, what);
    return 0;
}

static int open_gdi(const char *path, struct track *list, int *count) {
    static char names[99][260];
    FILE *gdi = open_file(path, "r");
    if (!gdi) { perror(path); return 0; }
    char dir[1024];
    size_t cut = 0;
    for (size_t i = 0; path[i]; i++)
        if (path[i] == '/' || path[i] == '\\') cut = i + 1;
    if (cut >= sizeof dir) return gdi_error(gdi, path, "the path is too long", 0);
    memcpy(dir, path, cut);
    dir[cut] = 0;
    char line[1024], file[1400];
    int expected = -1;
    while (fgets(line, sizeof line, gdi)) {
        if (!strchr(line, '\n') && !feof(gdi)) return gdi_error(gdi, path, "a line is too long", 0);
        char *field[6], *s = line;
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (!*s) continue;
        if (expected < 0) {
            uint32_t n;
            char *end = s + strlen(s);
            while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) *--end = 0;
            if (!number(s, &n) || n < 1 || n > 99) return gdi_error(gdi, path, "does not start with a track count", 0);
            expected = (int)n;
            continue;
        }
        if (*count == expected) return gdi_error(gdi, path, "lists more tracks than its count", 0);
        uint32_t n, lba, control, width;
        int64_t offset;
        if (!gdi_fields(s, field) || !number(field[0], &n) || !number(field[1], &lba) ||
                !number(field[2], &control) || !number(field[3], &width) || !number64(field[5], &offset))
            return gdi_error(gdi, path, "has a line that is not a track", 0);
        if (n < 1 || n > 99 || (*count && (int)n <= list[*count - 1].number))
            return gdi_error(gdi, path, "is out of order", (int)n);
        if ((width != SECTOR && width != AUDIO_SECTOR) || control > 15 || (!(control & 4) && width != AUDIO_SECTOR))
            return gdi_error(gdi, path, "has a sector size or type the disc cannot have", (int)n);
        if (strlen(field[4]) >= sizeof names[0]) return gdi_error(gdi, path, "has too long a file name", (int)n);
        int len = snprintf(file, sizeof file, "%s%s", dir, field[4]);
        struct track *t = &list[*count];
        *t = (struct track){.number = (int)n, .data = (control & 4) != 0, .lba = lba, .kept = KEPT_IN_FILE,
                            .offset = offset, .width = width};
        if (len < 0 || (size_t)len >= sizeof file || !(t->f = open_file(file, "rb"))) {
            fprintf(stderr, "katana-recomp: %s: track %u: cannot open %s\n", path, (unsigned)n, field[4]);
            fclose(gdi);
            return 0;
        }
        snprintf(names[*count], sizeof names[0], "%s", field[4]);
        (*count)++;
    }
    int bad = ferror(gdi);
    fclose(gdi);
    if (bad || expected < 0 || *count != expected) return gdi_error(NULL, path, "does not list as many tracks as its count", 0);
    /* Two tracks may share a file, each from its own offset: a track ends where the next
     * one in its file begins, or at the end of the file. */
    for (int i = 0; i < *count; i++) {
        struct track *t = &list[i];
        int64_t end = file_size(t->f);
        for (int j = 0; j < *count; j++)
            if (j != i && !strcmp(names[j], names[i]) && list[j].offset > t->offset && list[j].offset < end)
                end = list[j].offset;
        if (end <= t->offset || (end - t->offset) % t->width || (end - t->offset) / t->width > 0xFFFFFF)
            return gdi_error(NULL, path, "is empty, or not a whole number of sectors", t->number);
        t->stored = (uint32_t)((end - t->offset) / t->width);
    }
    /* A track runs on to where the next one starts: the gap after its file reads as zeros. */
    for (int i = 0; i < *count; i++) {
        struct track *t = &list[i];
        if (i + 1 < *count && list[i + 1].lba < t->lba + t->stored)
            return gdi_error(NULL, path, "runs into the next track", t->number);
        t->frames = i + 1 < *count ? list[i + 1].lba - t->lba : t->stored;
        if (!in_bounds(t)) return gdi_error(NULL, path, "lies outside the disc", t->number);
    }
    return 1;
}

/* ---- a CHD image ------------------------------------------------------------------------------ */

#ifdef KR_WITH_CHD
static struct image pending_image;

/* One field of a track's CHGD record, as text up to the next space. */
static const char *field_of(const char *record, const char *key, char *out, size_t size) {
    size_t n = strlen(key);
    for (const char *s = record; *s; ) {
        while (*s == ' ') s++;
        const char *end = s;
        while (*end && *end != ' ') end++;
        if ((size_t)(end - s) > n && !strncmp(s, key, n) && s[n] == ':') {
            size_t len = (size_t)(end - s) - n - 1;
            if (len >= size) return NULL;
            memcpy(out, s + n + 1, len);
            out[len] = 0;
            return out;
        }
        s = end;
    }
    return NULL;
}
#endif

static int open_chd(const char *path, FILE *stream, struct track *list, int *count) {
#ifndef KR_WITH_CHD
    if (stream) fclose(stream);
    (void)list;
    (void)count;
    fprintf(stderr, "katana-recomp: %s: this build reads no CHD images (it was made without KR_WITH_CHD)\n", path);
    return 0;
#else
    struct image *im = &pending_image;
    image_close(im);
    im->handle = stream ? stream : open_file(path, "rb");
    if (!im->handle) { perror(path); return 0; }
    if (stream && !seek_to(stream, 0)) { perror("CHD seek"); return 0; }
    chd_error err = chd_open_file(im->handle, CHD_OPEN_READ, NULL, &im->chd);
    if (err != CHDERR_NONE) {
        fprintf(stderr, "katana-recomp: %s: %s\n", path, chd_error_string(err));
        im->chd = NULL;
        return 0;
    }
    const chd_header *h = chd_get_header(im->chd);
    if (h->unitbytes != CHD_FRAME || !h->hunkbytes || h->hunkbytes % CHD_FRAME) {
        fprintf(stderr, "katana-recomp: %s is not an image of a CD or GD-ROM\n", path);
        return 0;
    }
    im->hunk_bytes = h->hunkbytes;
    im->hunk_frames = h->hunkbytes / CHD_FRAME;
    uint64_t total = h->logicalbytes / CHD_FRAME;
    uint32_t lba = 0;
    uint64_t first = 0;
    for (uint32_t i = 0; i < 99; i++) {
        char record[512], value[32], type[16];
        uint32_t len = 0, n, frames, pad = 0;
        if (chd_get_metadata(im->chd, GDROM_TRACK_METADATA_TAG, i, record, sizeof record - 1, &len, NULL, NULL) != CHDERR_NONE)
            break;
        record[len < sizeof record ? len : sizeof record - 1] = 0;
        if (!field_of(record, "TRACK", value, sizeof value) || !number(value, &n) ||
                !field_of(record, "TYPE", type, sizeof type) ||
                !field_of(record, "FRAMES", value, sizeof value) || !number(value, &frames) ||
                (field_of(record, "PAD", value, sizeof value) && !number(value, &pad))) {
            fprintf(stderr, "katana-recomp: %s: unreadable track record \"%s\"\n", path, record);
            return 0;
        }
        int data = !strcmp(type, "MODE1") || !strcmp(type, "MODE1_RAW");
        if (!data && strcmp(type, "AUDIO")) {
            fprintf(stderr, "katana-recomp: %s: track %u is %s, which a GD-ROM does not have\n", path, (unsigned)n, type);
            return 0;
        }
        struct track *t = &list[*count];
        *t = (struct track){.number = (int)n, .data = data, .lba = lba, .frames = frames, .kept = KEPT_IN_CHD,
                            .width = strcmp(type, "MODE1") ? AUDIO_SECTOR : SECTOR, .stored = frames,
                            .first = (uint32_t)first};
        if (n < 1 || n > 99 || (*count && (int)n <= list[*count - 1].number) || pad > frames ||
                first + frames > total || !in_bounds(t)) {
            fprintf(stderr, "katana-recomp: %s: track %u lies outside the image or the disc\n", path, (unsigned)n);
            return 0;
        }
        (*count)++;
        lba += frames;                                        /* sectors on the disc run on */
        first += (frames + CHD_PADDING - 1) / CHD_PADDING * CHD_PADDING;   /* frames in the image are padded */
    }
    if (!*count) {
        fprintf(stderr, "katana-recomp: %s has no GD-ROM track list (CHGD): it is not an image of a Dreamcast disc\n", path);
        return 0;
    }
    return 1;
#endif
}

static int ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    if (n < m) return 0;
    for (size_t i = 0; i < m; i++) {
        char c = s[n - m + i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != suffix[i]) return 0;
    }
    return 1;
}

uint64_t kr_disc_preload_chd(uint64_t max_bytes) {
#ifdef KR_WITH_CHD
    if (image.chd && image.handle) {
        int64_t bytes = file_size(image.handle);
        if (bytes > 0 && (uint64_t)bytes <= max_bytes && (uint64_t)bytes <= SIZE_MAX &&
            chd_precache(image.chd) == CHDERR_NONE) return (uint64_t)bytes;
    }
#else
    (void)max_bytes;
#endif
    return 0;
}

static int open_disc(const char *path, FILE *stream) {
    struct track pending[99];
    int count = 0;
    memset(pending, 0, sizeof pending);
    int chd = stream != NULL || ends_with(path, ".chd");
    const char *form = chd ? "CHD image" : ends_with(path, ".gdi") ? "GDI image" : "folder";
    int ok = chd ? open_chd(path, stream, pending, &count)
           : ends_with(path, ".gdi") ? open_gdi(path, pending, &count)
           : open_folder(path, pending, &count);
    if (!ok) {
        close_tracks(pending, count);
#ifdef KR_WITH_CHD
        image_close(&pending_image);
#endif
        return 0;
    }
    close_tracks(tracks, n_tracks);
#ifdef KR_WITH_CHD
    image_close(&image);
    image = pending_image;
    memset(&pending_image, 0, sizeof pending_image);
#endif
    memcpy(tracks, pending, (size_t)count * sizeof *tracks);
    n_tracks = count;
    audio_clear();
    kr_mixer_cd(cd_frames, NULL);
#ifndef KR_STANDALONE
    active.id = 0;
#endif
    log_gdrom = getenv("KR_LOG_GDROM") != NULL;
    fprintf(stderr, "katana-recomp: disc with %d tracks from %s %s\n", n_tracks, form, path);
    return 1;
}

int kr_disc_open(const char *path) {
    return open_disc(path, NULL);
}

int kr_disc_open_chd_stream(FILE *stream) {
    return stream && open_disc("from file picker", stream);
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* The disc's ISO 9660 file system starts 16 sectors into its data area; its directory
 * records give absolute sector numbers. Only the root directory is searched. */
int kr_disc_find(const char *name, uint32_t *lba, uint32_t *size) {
    uint32_t area, dir = 0, bytes = 0;
    uint8_t sector[SECTOR];
    if (!kr_disc_data_start(&area)) return 0;
    for (uint32_t i = 16; i < 32 && !bytes; i++) {
        if (kr_disc_read(area + i, 1, sector) != 1) return 0;
        if (memcmp(sector + 1, "CD001", 5)) continue;
        if (sector[0] == 255) return 0;               /* the end of the descriptors: no primary one */
        if (sector[0] == 1) {
            dir = le32(sector + 156 + 2);
            bytes = le32(sector + 156 + 10);
        }
    }
    size_t want = strlen(name);
    for (uint32_t done = 0; done < bytes; done += SECTOR) {
        if (kr_disc_read(dir + done / SECTOR, 1, sector) != 1) return 0;
        for (uint32_t at = 0; at < SECTOR && done + at < bytes; ) {
            uint32_t length = sector[at];
            if (!length) break;                        /* records never straddle sectors */
            if (length < 34 || at + length > SECTOR || 33u + sector[at + 32] > length) return 0;
            const char *text = (const char *)sector + at + 33;
            size_t n = 0;
            while (n < sector[at + 32] && text[n] != ';') n++;
            if (n && text[n - 1] == '.') n--;          /* a name without an extension ends in a dot */
            int same = n == want && !(sector[at + 25] & 2);
            for (size_t i = 0; same && i < n; i++) {
                char a = text[i], b = name[i];
                if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
                if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
                same = a == b;
            }
            if (same) {
                *lba = le32(sector + at + 2);
                *size = le32(sector + at + 10);
                return 1;
            }
            at += length;
        }
    }
    return 0;
}

static void audio_update(void) {
    if (audio.state != AUDIO_PLAYING) return;
    audio.elapsed = kr_cycles - audio.origin;
    uint64_t frames = audio.elapsed / KR_CPU_HZ * 75u +
                      audio.elapsed % KR_CPU_HZ * 75u / KR_CPU_HZ;
    if (audio.repeat != 15 && frames >= (uint64_t)audio.sectors * (1u + audio.repeat)) {
        audio.state = AUDIO_ENDED;
        if (log_gdrom) fprintf(stderr, "gdrom: cdda ended track %u\n", audio.first);
    }
}

static int32_t play_tracks(uint32_t first, uint32_t last, uint32_t repeat) {
    /* Shinobi gdFsDaPlay passes -1 (0xFFFFFFFF) for indefinite repeat in some
     * titles (observed in Mortal Kombat Gold at 0x8C05FD30 -> 0x8C043208). */
    if (repeat == 0xFFFFFFFFu) repeat = 15u;
    if (!first || last > 99 || last < first || repeat > 15) return FAILED;
    uint32_t start = 0, end = 0;
    for (uint32_t n = first; n <= last; n++) {
        const struct track *track = NULL;
        for (int i = 0; i < n_tracks; i++) {
            if (tracks[i].number != (int)n) continue;
            track = &tracks[i];
            break;
        }
        if (!track || track->data) return FAILED;
        if (n == first) start = track->lba;
        else if (end != track->lba || (start >= 45000u) != (track->lba >= 45000u)) return FAILED;
        end = track->lba + track->frames;
    }
    audio.origin = kr_cycles;
    audio.elapsed = 0;
    audio.first = first;
    audio.sectors = end - start;
    audio.repeat = repeat;
    audio.start = start;
    audio.pass = 0;
    audio.cursor = 0;
    audio.state = AUDIO_PLAYING;
    if (log_gdrom) fprintf(stderr, "gdrom: cdda play tracks %u-%u repeat %u sectors %u\n",
                           first, last, repeat, audio.sectors);
    return COMPLETED;
}

static void pause_audio(void) {
    if (audio.state != AUDIO_PLAYING) return;
    audio.state = AUDIO_PAUSED;
    if (log_gdrom) fprintf(stderr, "gdrom: cdda pause track %u\n", audio.first);
}

static void resume_audio(void) {
    if (audio.state != AUDIO_PAUSED) return;
    audio.origin = kr_cycles - audio.elapsed;
    audio.state = AUDIO_PLAYING;
    if (log_gdrom) fprintf(stderr, "gdrom: cdda resume track %u\n", audio.first);
}

/* ---- the same disc for a native library (kr/kr_disc.h) --------------------------------------- */

int kr_disc_audio_play(uint32_t first, uint32_t last, uint32_t repeat) {
    audio_sync();
    audio_update();
    return play_tracks(first, last, repeat) == COMPLETED;
}

void kr_disc_audio_pause(void) {
    audio_sync();
    audio_update();
    pause_audio();
}

void kr_disc_audio_resume(void) {
    audio_sync();
    audio_update();
    resume_audio();
}

uint32_t kr_disc_audio_state(void) {
    audio_sync();
    audio_update();
    return audio.state;
}

int kr_disc_data_start(uint32_t *lba) {
    const struct track *found = NULL;
    for (int i = 0; i < n_tracks; i++) {
        if (!tracks[i].data) continue;
        if (!found || (found->lba < 45000u && tracks[i].lba >= 45000u)) found = &tracks[i];
    }
    if (!found) return 0;
    *lba = found->lba;
    return 1;
}

#ifndef KR_STANDALONE
static uint32_t rd(kr_ctx *c, uint32_t a) { return kr_read32(c, a); }
#endif

/* Copy sectors into guest memory: straight into main RAM when the buffer is there. */
int kr_disc_read_guest(kr_ctx *c, uint32_t lba, uint32_t count, uint32_t buf) {
    size_t bytes = (size_t)count * SECTOR;
    if (kr_is_ram(buf) && (buf & 0x00FFFFFFu) + bytes <= (16u << 20)) {
        kr_ram_written(buf & 0x00FFFFFFu, bytes);
        return kr_disc_read(lba, count, kr_ram + (buf & 0x00FFFFFFu)) == count;
    }
    uint8_t *tmp = malloc(bytes);
    if (!tmp) return 0;
    int ok = kr_disc_read(lba, count, tmp) == count;
    for (size_t i = 0; ok && i < bytes; i++) kr_write8(c, buf + (uint32_t)i, tmp[i]);
    free(tmp);
    return ok;
}

#ifndef KR_STANDALONE
static int read_into(kr_ctx *c, uint32_t fad, uint32_t count, uint32_t buf) {
    return fad >= FAD_OFFSET && kr_disc_read_guest(c, fad - FAD_OFFSET, count, buf);
}

/* Table of contents for one density area: 99 entries, first track, last track, lead-out.
 * Entry: control (4 data, 0 audio) << 28 | address type 1 << 24 | frame address. */
static void get_toc(kr_ctx *c, uint32_t area, uint32_t buf) {
    uint32_t first = 0, last = 0, leadout = 0;
    for (uint32_t i = 0; i < 99; i++) kr_write32(c, buf + 4 * i, 0xFFFFFFFFu);
    for (int i = 0; i < n_tracks; i++) {
        const struct track *t = &tracks[i];
        int high = t->lba >= 45000u;
        if ((uint32_t)high != (area ? 1u : 0u) || t->number < 1 || t->number > 99) continue;
        uint32_t ctrl = t->data ? 4u : 0u;
        kr_write32(c, buf + 4u * (uint32_t)(t->number - 1), (ctrl << 28) | (1u << 24) | (t->lba + FAD_OFFSET));
        uint32_t tag = (ctrl << 28) | (1u << 24) | ((uint32_t)t->number << 16);
        if (!first) first = tag;
        last = tag;
        leadout = (ctrl << 28) | (1u << 24) | (t->lba + t->frames + FAD_OFFSET);
    }
    kr_write32(c, buf + 4 * 99, first);
    kr_write32(c, buf + 4 * 100, last);
    kr_write32(c, buf + 4 * 101, leadout);
}

static int32_t run_command(kr_ctx *c, uint32_t cmd, uint32_t params, uint32_t status[4]) {
    memset(status, 0, 4 * sizeof status[0]);
    audio_sync();
    audio_update();
    switch (cmd) {
    case CMD_PIOREAD:
    case CMD_DMAREAD: {
        uint32_t fad = rd(c, params), count = rd(c, params + 4), buf = rd(c, params + 8);
        if (log_gdrom)
            fprintf(stderr, "gdrom: %s fad %u count %u -> %08x\n", cmd == CMD_PIOREAD ? "pio" : "dma", fad, count, buf);
        KR_TOUCH_N(KR_DEV_GDROM_SECTORS, count);
        if (!read_into(c, fad, count, buf)) {
            fprintf(stderr, "katana-recomp: gdrom read failed: fad %u count %u\n", fad, count);
            return FAILED;
        }
        status[2] = count * SECTOR;
        return COMPLETED;
    }
    case CMD_GETTOC2:
        get_toc(c, rd(c, params), rd(c, params + 4));
        return COMPLETED;
    case CMD_GETTOC:
        get_toc(c, 0, rd(c, params + 4));
        return COMPLETED;
    case CMD_GETSCD: {
        uint32_t selector = rd(c, params), length = rd(c, params + 4), buf = rd(c, params + 8);
        /* Only byte 1 is modeled in the 14-byte Q-channel response. */
        if (selector != 1 || length < 14 || !kr_is_ram(buf) ||
                (buf & 0x00FFFFFFu) + 14u > (16u << 20)) return FAILED;
        for (uint32_t i = 0; i < 14; i++) kr_write8(c, buf + i, i == 1 ? (uint8_t)audio.state : 0);
        return COMPLETED;
    }
    case CMD_PLAY: {
        if (!params) return FAILED;
        uint32_t first = rd(c, params), last = rd(c, params + 4), repeat = rd(c, params + 8);
        return play_tracks(first, last, repeat);
    }
    case CMD_PAUSE:
        pause_audio();
        return COMPLETED;
    case CMD_RELEASE:
        resume_audio();
        return COMPLETED;
    case CMD_INIT:
    case CMD_STOP:
    case CMD_SEEK:
        audio_clear();
        return COMPLETED;
    case CMD_GETVER: {
        /* GDC firmware version string (28 bytes with NUL). Shinobi gdFsInit
         * parses digits at offsets 12, 14 and 15 into (M<<16)|(m1<<8)|m2 and
         * enables GDC >= 1.01 Q-channel subcode polling when >= 0x00010001.
         * Report 1.00 while CMD_GETSCD models only byte 1 (audio state). */
        if (!params) return FAILED;
        uint32_t buf = rd(c, params);
        static const char version[] = "GDC Version 1.00 1998-09-25";
        if (!kr_is_ram(buf) || (buf & 0x00FFFFFFu) + sizeof version > (16u << 20)) return FAILED;
        for (uint32_t i = 0; i < sizeof version; i++) kr_write8(c, buf + i, (uint8_t)version[i]);
        return COMPLETED;
    }
    }
    fprintf(stderr, "katana-recomp: gdrom command %u not implemented (params %08x)\n", cmd, params);
    return FAILED;
}

/* Returns 1 if handled. */
/* Which of r4 to r7 a call looks at, a bit for each */
unsigned kr_gdrom_reads(const kr_ctx *c) {
    if (c->r[6]) return 15u;
    switch (c->r[7]) {
    case 2: case 3: case 9: return 12u;               /* neither r4 nor r5 */
    case 4: case 8: case 10: return 13u;              /* not r5 */
    }
    return 15u;
}

int kr_gdrom_call(kr_ctx *c) {
    if (c->r[6] == 0xFFFFFFFFu) {                     /* miscellaneous group */
        switch (c->r[7]) {
        case 0: c->r[0] = 0; return 1;                /* initialise */
        case 1: c->r[0] = 0; return 1;                /* set a vector: nothing to do */
        }
        return 0;
    }
    if (c->r[6] != 0) return 0;
    if (log_gdrom) fprintf(stderr, "gdrom: call %u r4=%08x r5=%08x\n", c->r[7], c->r[4], c->r[5]);
    switch (c->r[7]) {
    case 0: {                                         /* send a command: r4 command, r5 parameters */
        /* The observed host keeps just one request handle. A subcode poll
         * must not displace a DMA read with an uncollected result. */
        if (active.id) {
            if (log_gdrom) fprintf(stderr, "gdrom: busy id %u, declined command %u\n", active.id, c->r[4]);
            c->r[0] = 0;
            return 1;
        }
        active.id = next_id++;
        if (!next_id) next_id = 1;                     /* zero means not accepted */
        active.result = run_command(c, c->r[4], c->r[5], active.status);
        c->r[0] = active.id;
        return 1;
    }
    case 1: {                                         /* collect a result exactly once */
        if (!active.id || c->r[4] != active.id) { c->r[0] = NO_ACTIVE; return 1; }
        if (c->r[5])
            for (uint32_t i = 0; i < 4; i++) kr_write32(c, c->r[5] + 4 * i, active.status[i]);
        c->r[0] = (uint32_t)active.result;
        active.id = 0;
        return 1;
    }
    case 2:                                           /* run the command server */
        c->r[0] = 0;
        return 1;
    case 3:                                           /* initialise */
    case 9:                                           /* reset */
        audio_sync();
        audio_clear();
        active.id = 0;
        c->r[0] = 0;
        return 1;
    case 4:                                           /* drive status: r4 status[2] */
        audio_update();
        kr_write32(c, c->r[4], audio.state == AUDIO_PLAYING ? DRIVE_PLAYING : DRIVE_PAUSED);
        kr_write32(c, c->r[4] + 4, DISC_GDROM);
        c->r[0] = 0;
        return 1;
    case 8: {                                         /* abort a command */
        if (!active.id || active.id != c->r[4]) { c->r[0] = 1; return 1; }
        active.id = 0;
        c->r[0] = 0;
        return 1;
    }
    case 10:                                          /* sector mode: r4 {0 set / 1 get, part, type, size} */
        if (rd(c, c->r[4]) == 0) {
            for (uint32_t i = 1; i < 4; i++) sector_mode[i] = rd(c, c->r[4] + 4 * i);
        } else {
            for (uint32_t i = 1; i < 4; i++) kr_write32(c, c->r[4] + 4 * i, sector_mode[i]);
        }
        c->r[0] = 0;
        return 1;
    }
    return 0;
}

#endif
/* The drive's part of a save state. How far the mixer has read a track, and how many of
 * its repeats, is the host's: the game sees the drive by virtual time alone. */
static size_t audio_size(void *user) { (void)user; return sizeof audio; }

static void audio_save(void *user, uint8_t *out) {
    (void)user;
    struct drive_audio copy = audio;
    copy.pass = 0;
    copy.cursor = 0;
    memcpy(out, &copy, sizeof copy);
}

static int audio_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    if (size != sizeof audio) return 0;
    if (apply) {
        uint32_t pass = audio.pass;
        uint64_t cursor = audio.cursor;
        memcpy(&audio, in, sizeof audio);
        audio.pass = pass;
        audio.cursor = cursor;
    }
    return 1;
}

void kr_disc_register_state(void) {
#ifndef KR_STANDALONE
    kr_state_block("disc-request", &active, sizeof active, KR_STATE_GAME);
    kr_state_block("disc-next-id", &next_id, sizeof next_id, KR_STATE_GAME);
    kr_state_block("disc-sector-mode", sector_mode, sizeof sector_mode, KR_STATE_GAME);
#endif
    kr_state_part("disc-audio", &(kr_state_code){audio_size, audio_save, audio_load, NULL}, KR_STATE_GAME);
    kr_state_block("disc-audio-pass", &audio.pass, sizeof audio.pass, KR_STATE_HOST);
    kr_state_block("disc-audio-cursor", &audio.cursor, sizeof audio.cursor, KR_STATE_HOST);
}
