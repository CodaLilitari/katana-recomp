/* The native save library on the Maple model's memory units, with no game: a fake guest
 * memory, and calls back to the "game" recorded. Link with runtime/lib/kr_backup.c and
 * runtime/src/kr_maple.c.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_backup.h"
#include "kr/kr_maple.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The core's dirty-page marks (kr.h), which this test does not link. */
uint8_t kr_ram_pages[4096];
void kr_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_vram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_sound_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }

static uint8_t ram[16u << 20];
uint8_t *kr_ram = ram;
uint64_t kr_cycles;

uint8_t kr_read8_slow(kr_ctx *c, uint32_t a) { (void)c; (void)a; assert(0); return 0; }
uint16_t kr_read16_slow(kr_ctx *c, uint32_t a) { (void)c; (void)a; assert(0); return 0; }
uint32_t kr_read32_slow(kr_ctx *c, uint32_t a) { (void)c; (void)a; assert(0); return 0; }
void kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v) { (void)c; (void)a; (void)v; assert(0); }
void kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v) { (void)c; (void)a; (void)v; assert(0); }
void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) { (void)c; (void)a; (void)v; assert(0); }

#define COMPLETE 0x8C0B0000u     /* the "game's" two functions */
#define PROGRESS 0x8C0B0100u
#define AREA     0x8C200000u
#define NAME     0x8C210000u
#define NAME2    0x8C210020u
#define DATE     0x8C210040u
#define STACK    0x8C210080u
#define INFO     0x8C210100u
#define FOUND    0x8C210200u
#define DATA     0x8C300000u
#define LOADED   0x8C320000u

/* Calls the library makes back into the game. */
static struct { uint32_t target, drive, what, result, steps; } called[16];
static unsigned n_called;
static void (*during_report)(kr_ctx *c);    /* the game asking for more while it is told */

void kr_call(kr_ctx *c, uint32_t target) {
    assert(n_called < 16);
    called[n_called].target = target;
    called[n_called].drive = c->r[4];
    called[n_called].what = c->r[5];
    called[n_called].result = c->r[6];
    called[n_called++].steps = c->r[7];
    c->r[0] = 0xDEAD;
    c->pr = 0x1234;
    if (target == COMPLETE && during_report) {
        void (*then)(kr_ctx *) = during_report;
        during_report = NULL;
        then(c);
    }
}

static void put_name(uint32_t at, const char *name) {
    for (size_t i = 0; i <= strlen(name); i++) ram[(at + i) & 0xFFFFFFu] = (uint8_t)name[i];
}

static uint32_t call(kr_ctx *c, void (*fn)(kr_ctx *), uint32_t a, uint32_t b, uint32_t d, uint32_t e) {
    c->r[4] = a;
    c->r[5] = b;
    c->r[6] = d;
    c->r[7] = e;
    c->r[0] = 0xBAD;
    fn(c);
    return c->r[0];
}

/* One service; returns how many calls it made back. */
static unsigned serve(kr_ctx *c) {
    n_called = 0;
    kr_backup_serve(c);
    return n_called;
}

/* The report of a finished operation, after its progress call. */
static void expect_report(unsigned at, unsigned drive, unsigned what, uint32_t result) {
    assert(called[at].target == COMPLETE && called[at].drive == drive && called[at].what == what);
    assert(called[at].result == result && called[at].steps == 0);
}

static void expect_finished(kr_ctx *c, unsigned drive, unsigned what, uint32_t result, unsigned steps) {
    assert(serve(c) == 2);
    assert(called[0].target == PROGRESS && called[0].drive == drive && called[0].what == what);
    assert(called[0].result == steps && called[0].steps == steps);
    expect_report(1, drive, what, result);
}

static uint8_t *unit_a1(void) { return kr_maple_memory_image(0, 1); }
static uint8_t *block(uint8_t *u, unsigned b) { return u + 512u * b; }
static unsigned fat(uint8_t *u, unsigned b) { return block(u, 254)[2u * b] | block(u, 254)[2u * b + 1] << 8; }
static uint8_t *entry(uint8_t *u, unsigned i) { return block(u, 253 - i / 16u) + 32u * (i % 16u); }

static void file_bytes(const char *path, long at, uint8_t *out, size_t n) {
    FILE *f = fopen(path, "rb");
    assert(f && fseek(f, at, SEEK_SET) == 0 && fread(out, 1, n, f) == n);
    fclose(f);
}

static void fill(uint32_t at, unsigned blocks, unsigned seed) {
    for (unsigned i = 0; i < 512u * blocks; i++) ram[(at + i) & 0xFFFFFFu] = (uint8_t)(i * 13u + seed + (i >> 9));
}

static uint32_t save(kr_ctx *c, unsigned drive, uint32_t name, unsigned blocks, uint32_t flags) {
    kr_write32(c, STACK, DATE);
    kr_write32(c, STACK + 4, flags);
    c->r[15] = STACK;
    return call(c, kr_backup_save, drive, name, DATA, blocks);
}

static void test_start_and_mount(kr_ctx *c) {
    remove("backup-a1.bin");
    remove("backup-b2.bin");
    kr_maple_reset();
    assert(kr_maple_memory(0, 1, "backup-a1.bin") == 0);
    kr_backup_start(0xFF, 0);
    assert(call(c, kr_backup_on_complete, COMPLETE, 0, 0, 0) == 116);
    assert(call(c, kr_backup_on_progress, PROGRESS, 0, 0, 0) == 120);

    /* The first service finds the unit and asks for its size; the second reports it. */
    assert(serve(c) == 0);
    assert(kr_backup_busy());
    assert(call(c, kr_backup_stat, 0, 0, 0, 0) == KR_BACKUP_BUSY);
    assert(call(c, kr_backup_info, 0, INFO, 0, 0) == KR_BACKUP_BUSY);
    expect_finished(c, 0, KR_BACKUP_SIZE, 15, 1);
    assert(!kr_backup_busy());
    assert(call(c, kr_backup_stat, 0, 0, 0, 0) == 0);
    assert(call(c, kr_backup_stat, 8, 0, 0, 0) == 0);
    assert(serve(c) == 0);

    /* Not mounted yet: everything is refused. */
    assert(call(c, kr_backup_info, 0, INFO, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_find_first, 0, FOUND, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_exists, 0, NAME, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_unmount, 0, 0, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_info, 8, INFO, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_exists, 8, NAME, 0, 0) == KR_BACKUP_NOT_READY);

    /* The work area: 15 blocks and 32 bytes, or it is refused at once. */
    assert(call(c, kr_backup_mount, 0, AREA, 7711, 0) == KR_BACKUP_NO_AREA);
    assert(call(c, kr_backup_mount, 0, 0, 7712, 0) == KR_BACKUP_NO_AREA);
    assert(call(c, kr_backup_mount, 0, AREA, 7712, 0) == 0);
    assert(call(c, kr_backup_mount, 0, AREA, 7712, 0) == KR_BACKUP_BUSY);
    expect_finished(c, 0, KR_BACKUP_MOUNT, 0, 1);
}

static void test_info(kr_ctx *c, unsigned free_blocks, unsigned free_from_start) {
    memset(ram + (INFO & 0xFFFFFFu), 0xEE, 64);
    assert(call(c, kr_backup_info, 0, INFO, 0, 0) == 0);
    for (unsigned i = 0; i < 32u; i++) assert(kr_read8(c, INFO + i) == unit_a1()[255u * 512u + 0x10 + i]);
    assert(kr_read16(c, INFO + 32) == 256 && kr_read16(c, INFO + 34) == 200);
    assert(kr_read16(c, INFO + 36) == free_blocks && kr_read16(c, INFO + 38) == free_blocks);
    assert(kr_read16(c, INFO + 40) == 128 && kr_read16(c, INFO + 42) == free_from_start);
    assert(kr_read16(c, INFO + 44) == 512 && kr_read16(c, INFO + 46) == 0);
    /* The unit's date, 1 January 2000, a Saturday: the unit counts from Monday, this from Sunday. */
    assert(kr_read16(c, INFO + 48) == 2000);
    static const uint8_t rest[6] = {1, 1, 0, 0, 0, 6};
    for (unsigned i = 0; i < 6u; i++) assert(kr_read8(c, INFO + 50 + i) == rest[i]);
    assert(kr_read8(c, INFO + 56) == 0xEE);
}

static void test_save(kr_ctx *c) {
    test_info(c, 200, 128);
    assert(call(c, kr_backup_find_first, 0, FOUND, 0, 0) == KR_BACKUP_NOT_FOUND);

    /* Six blocks, read back after: the highest free blocks, chained downwards. */
    put_name(NAME, "SWDEMOLI.TIO");
    assert(call(c, kr_backup_exists, 0, NAME, 0, 0) == KR_BACKUP_NOT_FOUND);
    static const uint8_t date[8] = {0xD0, 0x07, 1, 1, 0, 0, 9, 6};     /* 2000-01-01 00:00:09, Saturday */
    for (unsigned i = 0; i < 8u; i++) kr_write8(c, DATE + i, date[i]);
    fill(DATA, 6, 1);
    assert(save(c, 0, NAME, 6, 0x80000000u) == 0);
    kr_write8(c, DATE + 6, 33);              /* the date was taken with the request */
    assert(call(c, kr_backup_stat, 0, 0, 0, 0) == KR_BACKUP_BUSY);
    assert(call(c, kr_backup_exists, 0, NAME, 0, 0) == KR_BACKUP_BUSY);
    assert(save(c, 0, NAME, 6, 0) == KR_BACKUP_BUSY);
    assert(call(c, kr_backup_find_first, 0, FOUND, 0, 0) == KR_BACKUP_BUSY);
    expect_finished(c, 0, KR_BACKUP_SAVE, 0, 12);
    assert(call(c, kr_backup_stat, 0, 0, 0, 0) == 0);
    assert(call(c, kr_backup_exists, 0, NAME, 0, 0) == 0);

    uint8_t *u = unit_a1();
    static const uint8_t expected[32] = {0x33, 0x00, 0xC7, 0x00, 'S', 'W', 'D', 'E', 'M', 'O', 'L', 'I',
                                         '.', 'T', 'I', 'O', 0x20, 0x00, 0x01, 0x01, 0x00, 0x00, 0x09, 0x05,
                                         0x06, 0x00, 0x00, 0x00, 0, 0, 0, 0};
    assert(memcmp(entry(u, 0), expected, 32) == 0);
    for (unsigned b = 199; b > 194; b--) assert(fat(u, b) == b - 1u);
    assert(fat(u, 194) == 0xFFFA && fat(u, 193) == 0xFFFC);
    for (unsigned k = 0; k < 6u; k++) assert(memcmp(block(u, 199 - k), ram + (DATA & 0xFFFFFFu) + 512u * k, 512) == 0);

    /* Everything changed is in the file. */
    static uint8_t saved[256u * 512u];
    file_bytes("backup-a1.bin", 0, saved, sizeof saved);
    assert(memcmp(saved, u, sizeof saved) == 0);

    test_info(c, 194, 128);
    memset(ram + (FOUND & 0xFFFFFFu), 0xEE, 16);
    assert(call(c, kr_backup_find_first, 0, FOUND, 0, 0) == 0);
    assert(memcmp(ram + (FOUND & 0xFFFFFFu), "SWDEMOLI.TIO", 13) == 0 && ram[(FOUND & 0xFFFFFFu) + 13] == 0xEE);
    assert(call(c, kr_backup_find_next, 0, FOUND, 0, 0) == KR_BACKUP_NOT_FOUND);
    assert(call(c, kr_backup_find_next, 0, FOUND, 0, 0) == KR_BACKUP_NOT_FOUND);
}

static void test_load(kr_ctx *c) {
    memset(ram + (LOADED & 0xFFFFFFu), 0xEE, 8u * 512u);
    assert(call(c, kr_backup_load, 0, NAME, LOADED, 0) == 0);
    assert(call(c, kr_backup_load, 0, NAME, LOADED, 0) == KR_BACKUP_BUSY);
    expect_finished(c, 0, KR_BACKUP_LOAD, 0, 6);
    assert(memcmp(ram + (LOADED & 0xFFFFFFu), ram + (DATA & 0xFFFFFFu), 6u * 512u) == 0);
    assert(ram[(LOADED & 0xFFFFFFu) + 6u * 512u] == 0xEE);

    /* Fewer blocks than the file has, or more: as many as asked, or as it has. */
    memset(ram + (LOADED & 0xFFFFFFu), 0xEE, 8u * 512u);
    assert(call(c, kr_backup_load, 0, NAME, LOADED, 2) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, 0, 2);
    assert(memcmp(ram + (LOADED & 0xFFFFFFu), ram + (DATA & 0xFFFFFFu), 2u * 512u) == 0);
    assert(ram[(LOADED & 0xFFFFFFu) + 2u * 512u] == 0xEE);
    assert(call(c, kr_backup_load, 0, NAME, LOADED, 8) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, 0, 8);
    assert(memcmp(ram + (LOADED & 0xFFFFFFu), ram + (DATA & 0xFFFFFFu), 6u * 512u) == 0);
    assert(ram[(LOADED & 0xFFFFFFu) + 6u * 512u] == 0xEE);

    /* A file that is not there. Naming the size skips the lookup the library made first. */
    put_name(NAME2, "NOTHERE");
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, KR_BACKUP_NOT_FOUND, 1);
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 1) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, KR_BACKUP_BROKEN, 1);

    /* Names compare to 12 characters. */
    put_name(NAME2, "SWDEMOLI.TIOXYZ");
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, 0, 6);
    put_name(NAME2, "SWDEMOLI.TI");
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, KR_BACKUP_NOT_FOUND, 1);
}

static void test_replace_and_delete(kr_ctx *c) {
    uint8_t *u = unit_a1();
    /* Saving over the file: its blocks are freed first, so the new one takes the top again. */
    fill(DATA, 4, 2);
    assert(save(c, 0, NAME, 4, 0x000000FFu) == 0);
    expect_finished(c, 0, KR_BACKUP_SAVE, 0, 4);
    assert(entry(u, 0)[0] == 0x33 && entry(u, 0)[1] == 0xFF && entry(u, 0)[2] == 199 && entry(u, 0)[24] == 4);
    assert(fat(u, 196) == 0xFFFA && fat(u, 195) == 0xFFFC && fat(u, 194) == 0xFFFC);
    for (unsigned k = 0; k < 4u; k++) assert(memcmp(block(u, 199 - k), ram + (DATA & 0xFFFFFFu) + 512u * k, 512) == 0);

    /* A short name: the rest of the entry's name is zeros. The next free entry, the next blocks. */
    put_name(NAME2, "SCORES");
    fill(DATA, 2, 3);
    assert(save(c, 0, NAME2, 2, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_SAVE, 0, 2);
    static const uint8_t name[12] = {'S', 'C', 'O', 'R', 'E', 'S', 0, 0, 0, 0, 0, 0};
    assert(memcmp(entry(u, 1) + 4, name, 12) == 0 && entry(u, 1)[2] == 195 && fat(u, 195) == 194);
    assert(call(c, kr_backup_find_first, 0, FOUND, 0, 0) == 0);
    assert(call(c, kr_backup_find_next, 0, FOUND, 0, 0) == 0);
    assert(memcmp(ram + (FOUND & 0xFFFFFFu), name, 12) == 0);
    assert(call(c, kr_backup_find_next, 0, FOUND, 0, 0) == KR_BACKUP_NOT_FOUND);

    /* More than there is room for, counting the file it would replace. */
    assert(save(c, 0, NAME, 199, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_SAVE, KR_BACKUP_FULL, 1);
    assert(save(c, 0, NAME, 198, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_SAVE, 0, 198);
    assert(fat(u, 0) == 0xFFFA && entry(u, 0)[24] == 198);
    test_info(c, 0, 0);

    /* Deleting: the entry cleared, the blocks free again. */
    assert(call(c, kr_backup_delete, 0, NAME, 0, 0) == 0);
    assert(call(c, kr_backup_delete, 0, NAME, 0, 0) == KR_BACKUP_BUSY);
    expect_finished(c, 0, KR_BACKUP_DELETE, 0, 1);
    for (unsigned i = 0; i < 32u; i++) assert(entry(u, 0)[i] == 0);
    test_info(c, 198, 128);
    assert(call(c, kr_backup_exists, 0, NAME, 0, 0) == KR_BACKUP_NOT_FOUND);
    assert(call(c, kr_backup_delete, 0, NAME, 0, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_DELETE, KR_BACKUP_NOT_FOUND, 1);

    /* A broken chain: loading refuses it, deleting clears the entry and leaves the blocks. */
    entry(u, 1)[24] = 3;                      /* says three blocks; the chain ends after two */
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, KR_BACKUP_BROKEN, 1);
    assert(call(c, kr_backup_delete, 0, NAME2, 0, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_DELETE, 0, 1);
    assert(entry(u, 1)[0] == 0 && fat(u, 195) == 194 && fat(u, 194) == 0xFFFA);

    /* Chains that end too late, or pass through a block that is not a user block. */
    uint8_t *f = entry(u, 2);
    f[0] = 0x33;
    memcpy(f + 4, "BENT", 5);
    f[2] = 150;
    f[24] = 1;
    block(u, 254)[2u * 150] = 151;
    block(u, 254)[2u * 150 + 1] = 0;          /* one block, but the chain goes on */
    put_name(NAME2, "BENT");
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, KR_BACKUP_BROKEN, 1);
    f[24] = 2;
    block(u, 254)[2u * 150] = 250;            /* two blocks, the second the directory's */
    block(u, 254)[2u * 250] = 0xFA;
    block(u, 254)[2u * 250 + 1] = 0xFF;
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, KR_BACKUP_BROKEN, 1);
    block(u, 254)[2u * 250] = 249;            /* as it was */
    block(u, 254)[2u * 250 + 1] = 0;
    block(u, 254)[2u * 150] = 0xFC;
    block(u, 254)[2u * 150 + 1] = 0xFF;
    memset(f, 0, 32);

    /* A free block the FAT forgot is some file's first is not given out again: it is marked. */
    entry(u, 5)[0] = 0x33;
    entry(u, 5)[2] = 199;                     /* a file starting at a free block */
    put_name(NAME2, "AFTER");
    fill(DATA, 1, 4);
    assert(save(c, 0, NAME2, 1, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_SAVE, 0, 1);
    assert(fat(u, 199) == 0xFFFA && entry(u, 0)[2] == 198 && memcmp(entry(u, 0) + 4, "AFTER", 5) == 0);
    memset(entry(u, 5), 0, 32);
}

static void test_directory_full(kr_ctx *c) {
    uint8_t *u = unit_a1();
    /* Empty files take an entry each and no block: 200 entries, then no more. */
    char name[13];
    unsigned used = 0;
    for (unsigned i = 0; i < 200u; i++) used += entry(u, i)[0] != 0;
    for (unsigned i = used; i < 200u; i++) {
        snprintf(name, sizeof name, "EMPTY%03u", i);
        put_name(NAME2, name);
        assert(save(c, 0, NAME2, 0, 0) == 0);
        expect_finished(c, 0, KR_BACKUP_SAVE, 0, 1);
    }
    assert(entry(u, 199)[0] == 0x33 && entry(u, 199)[2] == 0xFF && entry(u, 199)[3] == 0xFF);
    assert(block(u, 241)[8u * 32u] == 0);   /* entry 200 and on are never used */
    put_name(NAME2, "ONEMORE");
    assert(save(c, 0, NAME2, 0, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_SAVE, KR_BACKUP_NO_ENTRY, 1);
    /* An empty file has no chain to load. */
    put_name(NAME2, "EMPTY199");
    assert(call(c, kr_backup_load, 0, NAME2, LOADED, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_LOAD, KR_BACKUP_BROKEN, 1);
    for (unsigned i = used; i < 200u; i++) {
        snprintf(name, sizeof name, "EMPTY%03u", i);
        put_name(NAME2, name);
        assert(call(c, kr_backup_delete, 0, NAME2, 0, 0) == 0);
        expect_finished(c, 0, KR_BACKUP_DELETE, 0, 1);
    }
}

static void request_mount(kr_ctx *c) {
    uint32_t keep[4] = {c->r[4], c->r[5], c->r[6], c->r[7]};
    assert(call(c, kr_backup_mount, 3, AREA, 7712, 0) == 0);
    for (int i = 0; i < 4; i++) c->r[4 + i] = keep[i];
}

static void request_load(kr_ctx *c) {
    uint32_t keep[4] = {c->r[4], c->r[5], c->r[6], c->r[7]};
    assert(call(c, kr_backup_load, 3, NAME2, LOADED, 0) == 0);
    for (int i = 0; i < 4; i++) c->r[4 + i] = keep[i];
}

static void test_units_and_drives(kr_ctx *c) {
    /* Unformatted, unmounted. */
    uint8_t *u = unit_a1();
    u[255u * 512u + 7] = 0;
    assert(call(c, kr_backup_info, 0, INFO, 0, 0) == KR_BACKUP_UNFORMATTED);
    assert(call(c, kr_backup_find_first, 0, FOUND, 0, 0) == KR_BACKUP_UNFORMATTED);
    assert(call(c, kr_backup_exists, 0, NAME, 0, 0) == KR_BACKUP_UNFORMATTED);
    assert(save(c, 0, NAME, 1, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_SAVE, KR_BACKUP_UNFORMATTED, 1);
    u[255u * 512u + 7] = 0x55;
    assert(call(c, kr_backup_unmount, 0, 0, 0, 0) == 0);
    assert(call(c, kr_backup_info, 0, INFO, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_unmount, 0, 0, 0, 0) == 0);
    assert(call(c, kr_backup_mount, 0, AREA, 7712, 0) == 0);
    expect_finished(c, 0, KR_BACKUP_MOUNT, 0, 1);

    /* Socket 2 of port B is drive 3; it answers once B has a controller. Sizing it starts
     * at the next service; the game asks to mount it while told, and that waits a service. */
    assert(kr_maple_memory(1, 2, "backup-b2.bin") == 0);
    assert(serve(c) == 0);
    kr_maple_connect(1, 1);
    assert(serve(c) == 0);
    during_report = request_mount;
    expect_finished(c, 3, KR_BACKUP_SIZE, 15, 1);
    assert(kr_backup_busy());
    expect_finished(c, 3, KR_BACKUP_MOUNT, 0, 1);
    put_name(NAME2, "ON B2");
    fill(DATA, 1, 5);
    assert(save(c, 3, NAME2, 1, 0) == 0);
    expect_finished(c, 3, KR_BACKUP_SAVE, 0, 1);
    uint8_t *b2 = kr_maple_memory_image(1, 2), saved[512];
    assert(memcmp(entry(b2, 0) + 4, "ON B2", 6) == 0);
    file_bytes("backup-b2.bin", 199L * 512, saved, 512);
    assert(memcmp(saved, ram + (DATA & 0xFFFFFFu), 512) == 0);
    assert(entry(unit_a1(), 0)[0] == 0x33 && memcmp(entry(unit_a1(), 0) + 4, "AFTER", 5) == 0);

    /* Taken out: told in the same service, after what it was doing is reported. */
    assert(call(c, kr_backup_load, 3, NAME2, LOADED, 0) == 0);
    kr_maple_connect(1, 0);
    assert(serve(c) == 3);
    expect_report(1, 3, KR_BACKUP_LOAD, KR_BACKUP_NOT_READY);
    expect_report(2, 3, KR_BACKUP_PULLED_OUT, 0);
    assert(call(c, kr_backup_info, 3, INFO, 0, 0) == KR_BACKUP_NOT_READY);
    assert(serve(c) == 0);

    /* Taken out while it has an operation asked for in that service: told after it. */
    kr_maple_connect(1, 1);
    assert(serve(c) == 0);
    expect_finished(c, 3, KR_BACKUP_SIZE, 15, 1);
    assert(call(c, kr_backup_mount, 3, AREA, 7712, 0) == 0);
    expect_finished(c, 3, KR_BACKUP_MOUNT, 0, 1);
    assert(save(c, 0, NAME2, 1, 0) == 0);
    kr_maple_connect(1, 0);
    during_report = request_load;
    expect_finished(c, 0, KR_BACKUP_SAVE, 0, 1);
    assert(serve(c) == 3);
    expect_report(1, 3, KR_BACKUP_LOAD, KR_BACKUP_NOT_READY);
    expect_report(2, 3, KR_BACKUP_PULLED_OUT, 0);
    assert(serve(c) == 0);

    /* Put back: sized again, and not mounted until it is mounted again. */
    kr_maple_connect(1, 1);
    assert(serve(c) == 0);
    expect_finished(c, 3, KR_BACKUP_SIZE, 15, 1);
    assert(call(c, kr_backup_info, 3, INFO, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_unmount, 3, 0, 0, 0) == KR_BACKUP_NOT_READY);

    /* A mount refused because the drive is busy still takes the work area and counts the
     * unit mounted, as the library's did: what the drive was doing finds it so. */
    assert(call(c, kr_backup_load, 3, NAME2, LOADED, 0) == 0);
    assert(call(c, kr_backup_mount, 3, AREA, 7712, 0) == KR_BACKUP_BUSY);
    expect_finished(c, 3, KR_BACKUP_LOAD, 0, 1);
    assert(call(c, kr_backup_unmount, 3, 0, 0, 0) == 0);
    assert(call(c, kr_backup_mount, 3, AREA, 7712, 0) == 0);
    expect_finished(c, 3, KR_BACKUP_MOUNT, 0, 1);

    /* Taken out and put back between two services: the drive has to be mounted again. */
    kr_maple_connect(1, 0);
    assert(call(c, kr_backup_info, 3, INFO, 0, 0) == KR_BACKUP_NOT_READY);
    kr_maple_connect(1, 1);
    assert(call(c, kr_backup_info, 3, INFO, 0, 0) == KR_BACKUP_NOT_READY);
    assert(call(c, kr_backup_mount, 3, AREA, 7712, 0) == 0);
    expect_finished(c, 3, KR_BACKUP_MOUNT, 0, 1);
    assert(call(c, kr_backup_info, 3, INFO, 0, 0) == 0);

    /* Put in while its drive has an operation asked for in that service: sized after it. */
    kr_maple_connect(1, 0);
    assert(serve(c) == 1);
    expect_report(0, 3, KR_BACKUP_PULLED_OUT, 0);
    assert(save(c, 0, NAME2, 1, 0) == 0);
    kr_maple_connect(1, 1);
    during_report = request_load;
    expect_finished(c, 0, KR_BACKUP_SAVE, 0, 1);
    assert(serve(c) == 2);
    expect_report(1, 3, KR_BACKUP_LOAD, KR_BACKUP_NOT_READY);
    expect_finished(c, 3, KR_BACKUP_SIZE, 15, 1);

    /* A drive outside the mask is left alone. */
    kr_backup_finish();
    assert(serve(c) == 0);
    kr_backup_start(0xF7, 0);
    assert(call(c, kr_backup_on_complete, COMPLETE, 0, 0, 0) == 116);
    kr_maple_connect(1, 1);
    assert(serve(c) == 0);
    assert(serve(c) == 1);
    expect_report(0, 0, KR_BACKUP_SIZE, 15);
    assert(serve(c) == 0 && !kr_backup_busy());

    /* Mounting when a unit is put in, if asked for. */
    kr_backup_start(0x08, 1);
    assert(call(c, kr_backup_on_complete, COMPLETE, 0, 0, 0) == 116);
    assert(serve(c) == 0);
    assert(serve(c) == 1);
    expect_report(0, 3, KR_BACKUP_MOUNT, 0);
    assert(call(c, kr_backup_find_first, 3, FOUND, 0, 0) == 0);
    kr_backup_finish();
    kr_maple_connect(1, 0);
    assert(kr_maple_memory(1, 2, NULL) == 0);
}

int main(void) {
    static kr_ctx context;
    kr_ctx *c = &context;
    test_start_and_mount(c);
    test_save(c);
    test_load(c);
    test_replace_and_delete(c);
    test_directory_full(c);
    test_units_and_drives(c);
    kr_maple_memory(0, 1, NULL);
    remove("backup-a1.bin");
    remove("backup-b2.bin");
    puts("Native save library tests passed");
    return 0;
}
