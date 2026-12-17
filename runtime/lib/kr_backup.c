/* katana-recomp runtime: a native save library (docs/backup.md).
 *
 * It keeps no copy of a unit: it reads and changes the Maple model's image of it, and
 * stores the blocks an operation changed in the unit's file when the operation ends. An
 * operation is carried out at the first service call after it was asked for and reported
 * then, as the library's own tasks ran once a frame; it takes no virtual time.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_backup.h"
#include "kr/kr_lib.h"
#include "kr/kr_maple.h"
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DRIVES 8u
#define BLOCK  512u

/* The layout of every unit the Maple model makes, and the one it reports. */
enum {
    LAST_BLOCK = 255,
    ROOT = 255,
    FAT = 254,
    FAT_BLOCKS = 1,
    DIRECTORY = 253,          /* and down: entry i is in block DIRECTORY - i / 16 */
    DIRECTORY_BLOCKS = 13,
    USER_BLOCKS = 200,        /* files are in blocks 0 to 199; only 200 entries are looked at */
    GAME_AREA = 128,          /* a game file starts at block 0 and ends below this */
    WORK_BLOCKS = FAT_BLOCKS + DIRECTORY_BLOCKS + 1,
    WORK_AREA = WORK_BLOCKS * BLOCK + 32,
};
enum { FREE = 0xFFFC, END = 0xFFFA, UNUSABLE = 0xFFFF };   /* FAT values */
enum { DATA_FILE = 0x33, GAME_FILE = 0xCC };              /* a directory entry's first byte */
#define VERIFY 0x80000000u                                /* a save's flags: read it back */

struct op {
    unsigned what;
    char name[13];
    uint32_t buffer, blocks, flags;
    uint8_t date[8];                  /* year (16 bits), month, day, hour, minute, second, weekday */
};

static struct drive {
    int attached;                     /* given a work area */
    int mounted;
    int busy;
    uint64_t asked;                   /* the service count when the operation was asked for */
    struct op op;
    unsigned cursor;                  /* the entry find_next looks at next */
    uint8_t touched[(LAST_BLOCK + 1) / 8];
} drive[DRIVES];

static struct {
    int started, mount_on_insert, log;
    uint32_t drives, present, waiting_in, waiting_out;
    uint32_t complete, progress;
    uint64_t served;
} lib;

static const char *const op_names[] = {[KR_BACKUP_MOUNT] = "mount", [KR_BACKUP_DELETE] = "delete",
                                       [KR_BACKUP_LOAD] = "load", [KR_BACKUP_SAVE] = "save",
                                       [KR_BACKUP_SIZE] = "size"};

static uint8_t *unit(unsigned d) { return kr_maple_memory_image(d / 2u, d % 2u + 1u); }
static unsigned get16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static void put16(uint8_t *p, unsigned v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void touch(unsigned d, unsigned block) { drive[d].touched[block >> 3] |= (uint8_t)(1u << (block & 7u)); }
static unsigned fat(const uint8_t *u, unsigned b) { return b <= LAST_BLOCK ? get16(u + FAT * BLOCK + 2u * b) : UNUSABLE; }
static void set_fat(unsigned d, uint8_t *u, unsigned b, unsigned v) {
    if (b > LAST_BLOCK) return;
    put16(u + FAT * BLOCK + 2u * b, v);
    touch(d, FAT);
}
static uint8_t *entry(uint8_t *u, unsigned i) { return u + (DIRECTORY - i / 16u) * BLOCK + 32u * (i % 16u); }
static int is_file(const uint8_t *e) { return e[0] == DATA_FILE || e[0] == GAME_FILE; }

/* As the library checked before every use of a unit. A drive is only mounted once it
 * has been given a work area. */
static uint32_t ready(unsigned d, uint8_t **u) {
    struct drive *v = &drive[d];
    *u = unit(d);
    if (!*u) {
        v->mounted = 0;                       /* taken out: it has to be mounted again */
        return KR_BACKUP_NOT_READY;
    }
    if (!v->mounted) return KR_BACKUP_NOT_READY;
    for (unsigned i = 0; i < 16u; i++)
        if ((*u)[ROOT * BLOCK + i] != 0x55) return KR_BACKUP_UNFORMATTED;
    return 0;
}

static unsigned free_blocks(const uint8_t *u) {
    unsigned n = 0;
    for (unsigned b = 0; b < USER_BLOCKS; b++) n += fat(u, b) == FREE;
    return n;
}

static unsigned free_from_start(const uint8_t *u) {   /* room for a game file */
    unsigned n = 0;
    while (n < GAME_AREA && fat(u, n) == FREE) n++;
    return n;
}

/* Names: up to 12 characters, to a NUL; an entry's has no NUL when it is 12 long. */
static unsigned name_length(const char *s, unsigned most) {
    unsigned n = 0;
    while (n < most && s[n]) n++;
    return n;
}

static int find(uint8_t *u, const char *name) {
    unsigned length = name_length(name, 12);
    for (unsigned i = 0; i < USER_BLOCKS; i++) {
        uint8_t *e = entry(u, i);
        if (is_file(e) && name_length((const char *)e + 4, 12) == length && !memcmp(e + 4, name, length))
            return (int)i;
    }
    return -1;
}

/* Every block of the file is a user block, links to another, and the last ends it. */
static uint32_t check_chain(const uint8_t *u, const uint8_t *e) {
    unsigned b = get16(e + 2), count = get16(e + 24);
    if (b >= USER_BLOCKS) return KR_BACKUP_BROKEN;
    for (unsigned i = 0; i < count; i++) {
        unsigned next = fat(u, b);
        if (i + 1u == count ? next != END : next == b || next >= USER_BLOCKS) return KR_BACKUP_BROKEN;
        b = next;
    }
    return 0;
}

static uint32_t remove_file(unsigned d, uint8_t *u, const char *name) {
    int i = find(u, name);
    if (i < 0) return KR_BACKUP_NOT_FOUND;
    uint8_t *e = entry(u, (unsigned)i);
    if (!check_chain(u, e))                  /* a broken chain is left as it is */
        for (unsigned k = 0, n = get16(e + 24), b = get16(e + 2); k < n; k++) {
            unsigned next = fat(u, b);
            set_fat(d, u, b, FREE);
            b = next;
        }
    memset(e, 0, 32);
    touch(d, DIRECTORY - (unsigned)i / 16u);
    return 0;
}

/* The highest free block that is not some file's first; a free block that is one is
 * marked used, as the library did, and the search goes on. */
static int allocate(unsigned d, uint8_t *u) {
    for (;;) {
        int b = USER_BLOCKS - 1;
        while (b >= 0 && fat(u, (unsigned)b) != FREE) b--;
        if (b < 0) return -1;
        int owned = 0;
        for (unsigned i = 0; i < USER_BLOCKS && !owned; i++)
            owned = is_file(entry(u, i)) && get16(entry(u, i) + 2) == (unsigned)b;
        if (!owned) return b;
        set_fat(d, u, (unsigned)b, END);
    }
}

static uint8_t bcd(unsigned n) { return (uint8_t)((n / 10u) << 4 | n % 10u); }
static unsigned from_bcd(uint8_t b) { return (b >> 4) * 10u + (b & 15u); }

/* A file being written. */
struct file {
    unsigned slot, first, last, count, copy;
    uint8_t name[12], stamp[8];
};

static uint32_t create(unsigned d, uint8_t *u, const struct op *op, struct file *f) {
    if (find(u, op->name) >= 0) remove_file(d, u, op->name);
    unsigned slot = 0;
    while (slot < USER_BLOCKS && entry(u, slot)[0]) slot++;
    if (slot == USER_BLOCKS) return KR_BACKUP_NO_ENTRY;
    memset(f, 0, sizeof *f);
    f->slot = slot;
    f->first = UNUSABLE;
    f->copy = op->flags & 0xFFu;
    memcpy(f->name, op->name, name_length(op->name, 12));
    static const uint8_t to_unit_weekday[8] = {6, 0, 1, 2, 3, 4, 5, 255};   /* Sunday is 0; the unit's Monday is */
    unsigned year = get16(op->date);
    f->stamp[0] = bcd(year / 100u);
    f->stamp[1] = bcd(year % 100u);
    for (unsigned i = 2; i < 7u; i++) f->stamp[i] = bcd(op->date[i]);
    f->stamp[7] = to_unit_weekday[op->date[7] & 7u];
    return 0;
}

static uint32_t write_block(kr_ctx *c, unsigned d, uint8_t *u, struct file *f, uint32_t from) {
    int b = allocate(d, u);
    if (b < 0) return KR_BACKUP_FULL;
    for (unsigned i = 0; i < BLOCK; i++) u[(unsigned)b * BLOCK + i] = kr_read8(c, from + i);
    touch(d, (unsigned)b);
    set_fat(d, u, (unsigned)b, END);
    if (f->first == UNUSABLE) f->first = (unsigned)b;
    else set_fat(d, u, f->last, (unsigned)b);
    f->last = (unsigned)b;
    f->count++;
    return 0;
}

static void close_file(unsigned d, uint8_t *u, const struct file *f) {
    uint8_t *e = entry(u, f->slot);
    e[0] = DATA_FILE;
    e[1] = (uint8_t)f->copy;
    put16(e + 2, f->first);
    memcpy(e + 4, f->name, 12);
    memcpy(e + 16, f->stamp, 8);
    put16(e + 24, f->count);
    put16(e + 26, 0);                         /* where the file's header is, in blocks */
    touch(d, DIRECTORY - f->slot / 16u);
}

/* A file being read. */
struct reading {
    unsigned at, left;
};

static uint32_t open_file(uint8_t *u, const char *name, struct reading *r) {
    int i = find(u, name);
    if (i < 0 || check_chain(u, entry(u, (unsigned)i))) return KR_BACKUP_BROKEN;   /* the library's answer to both */
    r->at = get16(entry(u, (unsigned)i) + 2);
    r->left = get16(entry(u, (unsigned)i) + 24);
    return 0;
}

/* The next block into out; nothing once the file has been read. The file's chain was
 * checked when it was opened, so the end of the chain is the end of the file. */
static uint32_t read_block(const uint8_t *u, struct reading *r, uint8_t *out, int *got) {
    *got = 0;
    if (r->at == END) return r->left ? KR_BACKUP_CUT_SHORT : 0;
    if (r->at > LAST_BLOCK) return KR_BACKUP_BROKEN;
    memcpy(out, u + r->at * BLOCK, BLOCK);
    *got = 1;
    r->at = fat(u, r->at);
    r->left--;
    return 0;
}

static uint32_t do_load(kr_ctx *c, unsigned d, unsigned *steps) {
    struct drive *v = &drive[d];
    uint8_t *u;
    uint32_t result = ready(d, &u);
    if (result) return result;
    unsigned blocks = v->op.blocks;
    if (!blocks) {
        int i = find(u, v->op.name);
        if (i < 0) return KR_BACKUP_NOT_FOUND;
        blocks = get16(entry(u, (unsigned)i) + 24);
    }
    struct reading r;
    if ((result = open_file(u, v->op.name, &r))) return result;
    for (unsigned k = 0; k < blocks; k++) {
        uint8_t block[BLOCK];
        int got;
        if ((result = read_block(u, &r, block, &got))) return result;
        if (got)
            for (unsigned i = 0; i < BLOCK; i++) kr_write8(c, v->op.buffer + k * BLOCK + i, block[i]);
    }
    *steps = blocks;
    return 0;
}

static uint32_t do_save(kr_ctx *c, unsigned d, unsigned *steps) {
    struct drive *v = &drive[d];
    uint8_t *u;
    uint32_t result = ready(d, &u);
    if (result) return result;
    unsigned room = free_blocks(u);
    int old = find(u, v->op.name);
    if (old >= 0) room += get16(entry(u, (unsigned)old) + 24);    /* it is replaced */
    if (room < v->op.blocks) return KR_BACKUP_FULL;
    struct file f;
    if ((result = create(d, u, &v->op, &f))) return result;
    for (unsigned k = 0; k < v->op.blocks && !result; k++)
        result = write_block(c, d, u, &f, v->op.buffer + k * BLOCK);
    close_file(d, u, &f);
    if (result) return result;
    *steps = v->op.blocks;
    if (!(v->op.flags & VERIFY)) return 0;
    struct reading r;
    if ((result = open_file(u, v->op.name, &r))) return result;
    for (unsigned k = 0; k < v->op.blocks; k++) {
        uint8_t block[BLOCK];
        int got;
        if ((result = read_block(u, &r, block, &got))) return result;
        for (unsigned i = 0; got && i < BLOCK; i++)
            if (block[i] != kr_read8(c, v->op.buffer + k * BLOCK + i)) return KR_BACKUP_MISMATCH;
    }
    *steps = 2u * v->op.blocks;
    return 0;
}

static uint32_t do_delete(unsigned d) {
    uint8_t *u;
    uint32_t result = ready(d, &u);
    return result ? result : remove_file(d, u, drive[d].op.name);
}

static uint32_t do_mount(unsigned d) {
    if (!unit(d)) {
        drive[d].mounted = 0;
        return KR_BACKUP_NOT_READY;
    }
    drive[d].attached = drive[d].mounted = 1;
    return 0;
}

/* The blocks the operation changed, into the unit's file. */
static void store(unsigned d) {
    for (unsigned b = 0; b <= LAST_BLOCK; b++)
        if (drive[d].touched[b >> 3] & (1u << (b & 7u))) kr_maple_memory_store(d / 2u, d % 2u + 1u, b);
    memset(drive[d].touched, 0, sizeof drive[d].touched);
}

static void report(kr_ctx *c, unsigned d, unsigned what, uint32_t result) {
    if (lib.log) {
        if (what == KR_BACKUP_PULLED_OUT)
            fprintf(stderr, "backup: drive %u taken out\n", d);
        else if (what == KR_BACKUP_LOAD || what == KR_BACKUP_SAVE || what == KR_BACKUP_DELETE)
            fprintf(stderr, "backup: drive %u %s %s %u blocks -> %08x\n", d, op_names[what], drive[d].op.name,
                    what == KR_BACKUP_DELETE ? 0u : drive[d].op.blocks, result);
        else
            fprintf(stderr, "backup: drive %u %s -> %08x\n", d, op_names[what], result);
    }
    if (lib.complete) kr_lib_call(c, lib.complete, d, what, result, 0);
}

static void finish(kr_ctx *c, unsigned d) {
    struct drive *v = &drive[d];
    unsigned what = v->op.what, steps = 1;
    uint32_t result = 0;
    switch (what) {
    case KR_BACKUP_SIZE: result = unit(d) ? (uint32_t)WORK_BLOCKS : KR_BACKUP_NOT_READY; break;
    case KR_BACKUP_MOUNT: result = do_mount(d); break;
    case KR_BACKUP_LOAD: result = do_load(c, d, &steps); break;
    case KR_BACKUP_SAVE: result = do_save(c, d, &steps); break;
    case KR_BACKUP_DELETE: result = do_delete(d); break;
    }
    store(d);
    if (!steps) steps = 1;                    /* an empty file is still a step */
    if (lib.progress) kr_lib_call(c, lib.progress, d, what, steps, steps);
    v->busy = 0;                              /* before the report: it may ask for the next */
    report(c, d, what, result);
}

static void begin(unsigned d, unsigned what) {
    struct drive *v = &drive[d];
    v->busy = 1;
    v->asked = lib.served;
    memset(&v->op, 0, sizeof v->op);
    v->op.what = what;
}

void kr_backup_start(uint32_t drives, int mount_on_insert) {
    memset(drive, 0, sizeof drive);
    memset(&lib, 0, sizeof lib);
    lib.started = 1;
    lib.drives = drives & ((1u << DRIVES) - 1u);
    lib.mount_on_insert = mount_on_insert;
    const char *log = getenv("KR_LOG_BACKUP");
    lib.log = log && *log && *log != '0';
}

int kr_backup_busy(void) {
    for (unsigned d = 0; d < DRIVES; d++)
        if (drive[d].busy) return 1;
    return 0;
}

void kr_backup_finish(void) {
    memset(drive, 0, sizeof drive);
    memset(&lib, 0, sizeof lib);
}

void kr_backup_serve(kr_ctx *c) {
    if (!lib.started) return;
    lib.served++;
    for (unsigned d = 0; d < DRIVES; d++)
        if (drive[d].busy && drive[d].asked < lib.served) finish(c, d);

    uint32_t before = lib.present, now = 0, idle = 0;
    for (unsigned d = 0; d < DRIVES; d++) {
        if (unit(d)) now |= 1u << d;
        if (!drive[d].busy) idle |= 1u << d;
    }
    now &= lib.drives;
    lib.present = now;
    uint32_t in = (before ^ now) & now, out = (before ^ now) & before;
    for (unsigned d = 0; d < DRIVES; d++) {   /* a unit put in, or one waiting for its drive */
        uint32_t bit = 1u << d;
        if (in & bit) lib.waiting_in |= bit;
        if ((lib.waiting_in & bit) && (idle & bit)) {
            lib.waiting_in &= ~bit;
            begin(d, lib.mount_on_insert ? KR_BACKUP_MOUNT : KR_BACKUP_SIZE);
        }
    }
    for (unsigned d = 0; d < DRIVES; d++) {   /* a unit taken out */
        uint32_t bit = 1u << d;
        if (out & bit) lib.waiting_out |= bit;
        if ((lib.waiting_out & bit) && (idle & bit)) {
            lib.waiting_out &= ~bit;
            drive[d].attached = drive[d].mounted = 0;
            report(c, d, KR_BACKUP_PULLED_OUT, 0);
        }
    }
}

/* The library left these offsets in R0; a game may pass them on. */
void kr_backup_on_complete(kr_ctx *c) {
    lib.complete = c->r[4];
    c->r[0] = 116;
}

void kr_backup_on_progress(kr_ctx *c) {
    lib.progress = c->r[4];
    c->r[0] = 120;
}

/* The drive in R4, or NULL with R0 set: not ready for a drive there is none of, busy for
 * one with an operation outstanding. */
static struct drive *idle_drive(kr_ctx *c) {
    if (c->r[4] >= DRIVES) {
        c->r[0] = KR_BACKUP_NOT_READY;
        return NULL;
    }
    if (drive[c->r[4]].busy) {
        c->r[0] = KR_BACKUP_BUSY;
        return NULL;
    }
    return &drive[c->r[4]];
}

static void take_name(kr_ctx *c, struct op *op, uint32_t name) {
    unsigned n = 0;
    while (n < 12u && name && (op->name[n] = (char)kr_read8(c, name + n))) n++;
    op->name[n] = 0;
}

void kr_backup_mount(kr_ctx *c) {
    if (c->r[4] >= DRIVES) {
        c->r[0] = KR_BACKUP_NOT_READY;
        return;
    }
    struct drive *v = &drive[c->r[4]];
    if (!lib.started || !c->r[5] || (int32_t)c->r[6] < WORK_AREA) {
        c->r[0] = KR_BACKUP_NO_AREA;
        return;
    }
    v->attached = v->mounted = 1;             /* as the library: from here, unless the mount fails */
    if (v->busy) {
        c->r[0] = KR_BACKUP_BUSY;
        return;
    }
    begin(c->r[4], KR_BACKUP_MOUNT);
    c->r[0] = 0;
}

void kr_backup_load(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (!v) return;
    begin(c->r[4], KR_BACKUP_LOAD);
    take_name(c, &v->op, c->r[5]);
    v->op.buffer = c->r[6];
    v->op.blocks = c->r[7];
    c->r[0] = 0;
}

void kr_backup_save(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (!v) return;
    begin(c->r[4], KR_BACKUP_SAVE);
    take_name(c, &v->op, c->r[5]);
    v->op.buffer = c->r[6];
    v->op.blocks = c->r[7];
    uint32_t date = kr_read32(c, c->r[15]);
    for (unsigned i = 0; date && i < 8u; i++) v->op.date[i] = kr_read8(c, date + i);
    v->op.flags = kr_read32(c, c->r[15] + 4u);
    c->r[0] = 0;
}

void kr_backup_delete(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (!v) return;
    begin(c->r[4], KR_BACKUP_DELETE);
    take_name(c, &v->op, c->r[5]);
    c->r[0] = 0;
}

void kr_backup_unmount(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (!v) return;
    if (!v->attached) {
        c->r[0] = KR_BACKUP_NOT_READY;
        return;
    }
    v->mounted = 0;
    c->r[0] = 0;
}

void kr_backup_info(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (!v) return;
    uint8_t *u;
    uint32_t out = c->r[5], result = ready(c->r[4], &u);
    if (result) {
        c->r[0] = result;
        return;
    }
    static const uint8_t from_unit_weekday[8] = {1, 2, 3, 4, 5, 6, 0, 255};
    const uint8_t *root = u + ROOT * BLOCK;
    for (unsigned i = 0; i < 32u; i++) kr_write8(c, out + i, root[0x10 + i]);
    unsigned free_now = free_blocks(u);
    kr_write16(c, out + 32, LAST_BLOCK + 1);
    kr_write16(c, out + 34, USER_BLOCKS);
    kr_write16(c, out + 36, (uint16_t)free_now);
    kr_write16(c, out + 38, (uint16_t)free_now);
    kr_write16(c, out + 40, GAME_AREA);
    kr_write16(c, out + 42, (uint16_t)free_from_start(u));
    kr_write16(c, out + 44, BLOCK);
    kr_write16(c, out + 46, root[0x4E]);                  /* the unit's icon */
    kr_write16(c, out + 48, (uint16_t)(from_bcd(root[0x30]) * 100u + from_bcd(root[0x31])));
    for (unsigned i = 2; i < 7u; i++) kr_write8(c, out + 48 + i, (uint8_t)from_bcd(root[0x30 + i]));
    kr_write8(c, out + 55, from_unit_weekday[root[0x37] & 7u]);
    c->r[0] = 0;
}

static void find_from(kr_ctx *c, struct drive *v, unsigned from) {
    uint8_t *u;
    uint32_t out = c->r[5], result = ready(c->r[4], &u);
    if (result) {
        c->r[0] = result;
        return;
    }
    v->cursor = from;
    for (unsigned i = from; i < USER_BLOCKS; i++) {
        v->cursor = i + 1u;
        const uint8_t *e = entry(u, i);
        if (!is_file(e)) continue;
        for (unsigned k = 0; k < 12u; k++) kr_write8(c, out + k, e[4 + k]);
        kr_write8(c, out + 12, 0);
        c->r[0] = 0;
        return;
    }
    c->r[0] = KR_BACKUP_NOT_FOUND;
}

void kr_backup_find_first(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (v) find_from(c, v, 0);
}

void kr_backup_find_next(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (v) find_from(c, v, v->cursor);
}

void kr_backup_exists(kr_ctx *c) {
    struct drive *v = idle_drive(c);
    if (!v) return;
    uint8_t *u;
    uint32_t result = ready(c->r[4], &u);
    if (result) {
        c->r[0] = result;
        return;
    }
    char name[13];
    unsigned n = 0;
    uint32_t addr = c->r[5];
    while (n < 12u && addr && (name[n] = (char)kr_read8(c, addr + n))) n++;
    name[n] = 0;
    c->r[0] = find(u, name) >= 0 ? 0u : KR_BACKUP_NOT_FOUND;
}

void kr_backup_stat(kr_ctx *c) {
    c->r[0] = (c->r[4] < DRIVES && drive[c->r[4]].busy) ? KR_BACKUP_BUSY : 0u;
}

/* The library's part of a save state. The units themselves are the Maple model's, and
 * outside the console: a save state leaves what is on them as it is. */
void kr_backup_register_state(void) {
    kr_state_block("backup", &lib, sizeof lib, KR_STATE_GAME);
    kr_state_block("backup-drives", drive, sizeof drive, KR_STATE_GAME);
}
