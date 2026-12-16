/* katana-recomp runtime: the disc, and the boot ROM's GD-ROM calls.
 *
 * The disc is read from track files written by tools/dcdisc.py ("tracks"): a directory
 * with disc.toc and one trackNN.iso of 2048-byte sectors per data track. KR_DISC names
 * the directory.
 *
 * Audio tracks are optional. `dcdisc.py audio` writes each as trackNN.raw (2352-byte
 * sectors of 16-bit little-endian stereo); they are looked for in the directory given to
 * kr_disc_cdda, else the one KR_CDDA names, else beside disc.toc. A track without its
 * file plays as silence, in the same time. What plays is handed to the mixer as its disc
 * input; the game never sees the samples, only the drive's state.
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
#include "kr/kr.h"
#include "kr/kr_disc.h"
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAD_OFFSET 150u
#define SECTOR 2048u
#define AUDIO_SECTOR 2352u
#define SECTOR_FRAMES 588u           /* stereo sample frames in one sector of an audio track */

static struct track {
    int number, data;
    uint32_t lba, frames;
    FILE *f;
} tracks[100];
static int n_tracks;
static int log_gdrom;

/* Read 2048-byte sectors by LBA. Returns the number read. */
uint32_t kr_disc_read(uint32_t lba, uint32_t count, uint8_t *dst) {
    uint32_t done = 0;
    while (done < count) {
        struct track *t = NULL;
        for (int i = 0; i < n_tracks; i++)
            if (tracks[i].lba <= lba + done && lba + done < tracks[i].lba + tracks[i].frames) t = &tracks[i];
        if (!t || !t->data || !t->f) break;
        uint32_t first = lba + done - t->lba;
        uint32_t n = count - done;
        if (n > t->frames - first) n = t->frames - first;
        if (fseek(t->f, (long)first * SECTOR, SEEK_SET) != 0) break;
        size_t got = fread(dst + (size_t)done * SECTOR, SECTOR, n, t->f);
        done += (uint32_t)got;
        if (got != n) break;
    }
    return done;
}

/* ---- the GD-ROM calls ---------------------------------------------------------------------- */

enum { NO_ACTIVE = 0, PROCESSING = 1, COMPLETED = 2, FAILED = -1 };
enum { DRIVE_PAUSED = 1, DRIVE_STANDBY = 2, DRIVE_PLAYING = 3 };
#define DISC_GDROM 0x80u

enum {
    CMD_PIOREAD = 16, CMD_DMAREAD = 17, CMD_GETTOC = 18, CMD_GETTOC2 = 19,
    CMD_PLAY = 20, CMD_PLAY2 = 21, CMD_PAUSE = 22, CMD_RELEASE = 23, CMD_INIT = 24,
    CMD_SEEK = 27, CMD_STOP = 33, CMD_GETSCD = 34, CMD_GETSES = 35,
};

static struct request { uint32_t id; int32_t result; uint32_t status[4]; } active;
static uint32_t next_id = 1;
static uint32_t sector_mode[4] = {0, 0x2000, 0x400, 2048};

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
        const struct track *t = NULL;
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
            if (!t->f || t->data || fseek(t->f, (long)at, SEEK_SET) ||
                    fread(bytes, 4, want, t->f) != want) break;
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

/* Accept only the local track names produced by dcdisc.py. Parse numbers
 * without overflowing scanf conversions, including on 32-bit hosts. */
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
        if (!number(strtok(NULL, ws), &lba) || !number(strtok(NULL, ws), &frames) ||
            !frames || lba + frames + FAD_OFFSET > 0xFFFFFFu ||
            (lba < 45000u && lba + frames > 45000u)) return 0;
        char *file = strtok(NULL, ws);
        if (!file || strtok(NULL, ws)) return 0;
        if (*count) {
            const struct track *prev = &list[*count - 1];
            if ((int)n <= prev->number || lba < prev->lba + prev->frames) return 0;
        }
        struct track *t = &list[*count];
        *t = (struct track){(int)n, !strcmp(type, "data"), lba, frames, NULL};
        if (strcmp(file, "-")) {
            char expected[16];
            snprintf(expected, sizeof expected, "track%02u.iso", (unsigned)n);
            if (!t->data || strcmp(file, expected)) return 0;
            int len = snprintf(path, sizeof path, "%s/%s", dir, file);
            if (len < 0 || (size_t)len >= sizeof path) return 0;
            t->f = fopen(path, "rb");
            if (!t->f) { perror(path); return 0; }
        }
        (*count)++;
    }
    return *count > 0 && !ferror(toc);
}

static void close_tracks(struct track *list, int count) {
    for (int i = 0; i < count; ++i)
        if (list[i].f) fclose(list[i].f);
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
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        /* The longest track a disc holds is under a gigabyte, so a long offset will do. */
        long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
        if (size < 0 || (uint64_t)size != (uint64_t)t->frames * AUDIO_SECTOR) {
            fprintf(stderr, "katana-recomp: %s is not %u sectors of %u bytes; track %d stays silent\n",
                    path, t->frames, AUDIO_SECTOR, t->number);
            fclose(f);
            continue;
        }
        t->f = f;
        found++;
    }
    if (found)
        fprintf(stderr, "katana-recomp: disc audio for %d of %d audio tracks from %s\n", found, wanted, dir);
}

int kr_disc_open(const char *dir) {
    char path[1024];
    int len = snprintf(path, sizeof path, "%s/disc.toc", dir);
    if (len < 0 || (size_t)len >= sizeof path) return 0;
    FILE *toc = fopen(path, "r");
    if (!toc) { perror(path); return 0; }
    struct track pending[99];
    int count = 0;
    int ok = parse_toc(toc, dir, pending, &count);
    fclose(toc);
    if (!ok) {
        close_tracks(pending, count);
        fprintf(stderr, "katana-recomp: invalid or incomplete disc.toc in %s\n", dir);
        return 0;
    }
    close_tracks(tracks, n_tracks);
    memcpy(tracks, pending, (size_t)count * sizeof *tracks);
    n_tracks = count;
    audio_clear();
    const char *audio_dir = cdda_dir[0] ? cdda_dir : getenv("KR_CDDA");
    open_audio(tracks, n_tracks, audio_dir && *audio_dir ? audio_dir : dir);
    kr_mixer_cd(cd_frames, NULL);
    active.id = 0;
    log_gdrom = getenv("KR_LOG_GDROM") != NULL;
    fprintf(stderr, "katana-recomp: disc with %d tracks from %s\n", n_tracks, dir);
    return 1;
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

static uint32_t rd(kr_ctx *c, uint32_t a) { return kr_read32(c, a); }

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
    }
    fprintf(stderr, "katana-recomp: gdrom command %u not implemented (params %08x)\n", cmd, params);
    return FAILED;
}

/* Returns 1 if handled. */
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
    kr_state_block("disc-request", &active, sizeof active, KR_STATE_GAME);
    kr_state_block("disc-next-id", &next_id, sizeof next_id, KR_STATE_GAME);
    kr_state_block("disc-sector-mode", sector_mode, sizeof sector_mode, KR_STATE_GAME);
    kr_state_part("disc-audio", &(kr_state_code){audio_size, audio_save, audio_load, NULL}, KR_STATE_GAME);
    kr_state_block("disc-audio-pass", &audio.pass, sizeof audio.pass, KR_STATE_HOST);
    kr_state_block("disc-audio-cursor", &audio.cursor, sizeof audio.cursor, KR_STATE_HOST);
}
