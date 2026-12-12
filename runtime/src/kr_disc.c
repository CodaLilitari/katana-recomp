/* katana-recomp runtime: the disc, and the boot ROM's GD-ROM calls.
 *
 * The disc is read from track files written by tools/dcdisc.py ("tracks"): a directory
 * with disc.toc and one trackNN.iso of 2048-byte sectors per data track. KR_DISC names
 * the directory.
 *
 * GD-ROM calls arrive through the vector at 0x8C0000BC with r6 selecting the group
 * (0: drive functions, -1: miscellaneous) and r7 the function. Drive commands are
 * carried out when they are sent and report "completed" when checked; reads copy
 * straight into memory. Sector addresses in commands are frame addresses (LBA + 150).
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAD_OFFSET 150u
#define SECTOR 2048u

static struct track {
    int number, data;
    uint32_t lba, frames;
    FILE *f;
} tracks[100];
static int n_tracks;
static int log_gdrom;

int kr_disc_open(const char *dir) {
    char path[1024];
    snprintf(path, sizeof path, "%s/disc.toc", dir);
    FILE *toc = fopen(path, "r");
    if (!toc) { perror(path); return 0; }
    char line[512];
    while (fgets(line, sizeof line, toc) && n_tracks < 100) {
        if (line[0] == '#') continue;
        struct track *t = &tracks[n_tracks];
        char type[16], file[256];
        unsigned lba, frames;
        if (sscanf(line, "%d %15s %u %u %255s", &t->number, type, &lba, &frames, file) != 5) continue;
        t->data = strcmp(type, "data") == 0;
        t->lba = lba;
        t->frames = frames;
        t->f = NULL;
        if (strcmp(file, "-") != 0) {
            snprintf(path, sizeof path, "%s/%s", dir, file);
            t->f = fopen(path, "rb");
            if (!t->f) perror(path);
        }
        n_tracks++;
    }
    fclose(toc);
    log_gdrom = getenv("KR_LOG_GDROM") != NULL;
    fprintf(stderr, "katana-recomp: disc with %d tracks from %s\n", n_tracks, dir);
    return n_tracks > 0;
}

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
enum { DRIVE_PAUSED = 1, DRIVE_STANDBY = 2 };
#define DISC_GDROM 0x80u

enum {
    CMD_PIOREAD = 16, CMD_DMAREAD = 17, CMD_GETTOC = 18, CMD_GETTOC2 = 19,
    CMD_PLAY = 20, CMD_PLAY2 = 21, CMD_PAUSE = 22, CMD_RELEASE = 23, CMD_INIT = 24,
    CMD_SEEK = 27, CMD_STOP = 33, CMD_GETSCD = 34, CMD_GETSES = 35,
};

static struct request { uint32_t id; int32_t result; uint32_t status[4]; } active;
static uint32_t next_id = 1;
static uint32_t sector_mode[4] = {0, 0x2000, 0x400, 2048};

static uint32_t rd(kr_ctx *c, uint32_t a) { return kr_read32(c, a); }

/* Copy sectors into guest memory: straight into main RAM when the buffer is there. */
static int read_into(kr_ctx *c, uint32_t fad, uint32_t count, uint32_t buf) {
    if (fad < FAD_OFFSET) return 0;
    uint32_t lba = fad - FAD_OFFSET;
    size_t bytes = (size_t)count * SECTOR;
    if (kr_is_ram(buf) && (buf & 0x00FFFFFFu) + bytes <= (16u << 20)) {
        return kr_disc_read(lba, count, kr_ram + (buf & 0x00FFFFFFu)) == count;
    }
    uint8_t *tmp = malloc(bytes);
    if (!tmp) return 0;
    int ok = kr_disc_read(lba, count, tmp) == count;
    for (size_t i = 0; ok && i < bytes; i++) kr_write8(c, buf + (uint32_t)i, tmp[i]);
    free(tmp);
    return ok;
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
    switch (cmd) {
    case CMD_PIOREAD:
    case CMD_DMAREAD: {
        uint32_t fad = rd(c, params), count = rd(c, params + 4), buf = rd(c, params + 8);
        if (log_gdrom)
            fprintf(stderr, "gdrom: %s fad %u count %u -> %08x\n", cmd == CMD_PIOREAD ? "pio" : "dma", fad, count, buf);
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
        /* Type 1 is the 14-byte Q-channel response. The observed library path only checks
         * completion, not its fields; keep the payload deterministic until a consumer needs it. */
        if (selector != 1 || length < 14 || !kr_is_ram(buf) ||
                (buf & 0x00FFFFFFu) + 14u > (16u << 20)) return FAILED;
        for (uint32_t i = 0; i < 14; i++) kr_write8(c, buf + i, 0);
        return COMPLETED;
    }
    case CMD_INIT:
    case CMD_PAUSE:
    case CMD_RELEASE:
    case CMD_STOP:
    case CMD_SEEK:
        return COMPLETED;
    }
    fprintf(stderr, "katana-recomp: gdrom command %u not implemented (params %08x: %08x %08x %08x %08x)\n",
            cmd, params, params ? rd(c, params) : 0, params ? rd(c, params + 4) : 0,
            params ? rd(c, params + 8) : 0, params ? rd(c, params + 12) : 0);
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
        active.id = 0;
        c->r[0] = 0;
        return 1;
    case 4:                                           /* drive status: r4 status[2] */
        kr_write32(c, c->r[4], DRIVE_PAUSED);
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
