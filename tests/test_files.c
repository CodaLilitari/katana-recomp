/* The native file library against a small ISO 9660 disc the test writes itself.
 * Link with runtime/lib/kr_files.c, runtime/src/kr_disc.c and runtime/src/kr_mixer.c.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_disc.h"
#include "kr/kr_files.h"

#include <assert.h>
#include <stdio.h>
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

uint32_t kr_get_sr(const kr_ctx *c) { return c->sr; }

/* Calls the library makes back into the game. */
static struct { uint32_t target, a, b; } called[8];
static unsigned n_called;
void kr_call(kr_ctx *c, uint32_t target) {
    assert(n_called < 8);
    called[n_called].target = target;
    called[n_called].a = c->r[4];
    called[n_called++].b = c->r[5];
    c->r[0] = 0xDEAD;
    c->pr = 0x1234;                              /* a callee may leave anything here */
}

enum { DATA = 45000, ROOT = 45020, SHELL = 45021, DEEP = 45023, BOOT = 45030, README = 45033, TABLE = 45034,
       LATE = 45040, X = 45041, TRACK_SECTORS = 64 };
#define WORK   0x8C100000u
#define DIR    0x8C200000u
#define DIR2   0x8C210000u
#define NAME   0x8C220000u
#define OUT    0x8C230000u
#define BUFFER 0x8C300000u
#define RECORD(n) (WORK + 0x1080u + 84u * (n))
#define ENTRY(dir, n) ((dir) + 16u + 44u * (n))

static uint8_t image[TRACK_SECTORS][2048];
static uint8_t pattern(uint32_t lba, uint32_t i) { return (uint8_t)(lba * 7u + i * 3u + (i >> 8)); }

static void le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* Append a directory record; returns the next free offset. */
static unsigned rec(uint8_t *sector, unsigned at, const char *name, unsigned name_length, uint32_t lba, uint32_t bytes, int dir) {
    unsigned length = (33 + name_length + 1) & ~1u;
    uint8_t *p = sector + at;
    p[0] = (uint8_t)length;
    le(p + 2, lba);
    le(p + 10, bytes);
    p[25] = dir ? 2 : 0;
    p[32] = (uint8_t)name_length;
    memcpy(p + 33, name, name_length);
    return at + length;
}

static void write_disc(void) {
    for (uint32_t s = 0; s < TRACK_SECTORS; s++)
        for (uint32_t i = 0; i < 2048; i++) image[s][i] = pattern(DATA + s, i);
    uint8_t *volume = image[16];
    memset(volume, 0, 2048);
    volume[0] = 1;
    memcpy(volume + 1, "CD001", 5);
    rec(volume, 156, "\0", 1, ROOT, 2048, 1);
    uint8_t *root = image[ROOT - DATA];
    memset(root, 0, 2048);
    unsigned at = rec(root, 0, "\0", 1, ROOT, 2048, 1);
    at = rec(root, at, "\1", 1, ROOT, 2048, 1);
    at = rec(root, at, "SHELL", 5, SHELL, 2048, 1);             /* half of what the directory says of itself */
    at = rec(root, at, "BOOT.BIN;1", 10, BOOT, 5000, 0);
    at = rec(root, at, "readme.txt;1", 12, README, 10, 0);
    rec(root, at, "AXXXXXXXXXXX8;1", 15, README, 10, 0);        /* shares its hash byte with "A" */
    uint8_t *shell = image[SHELL - DATA];
    memset(shell, 0, 4096);
    at = rec(shell, 0, "\0", 1, SHELL, 4096, 1);
    at = rec(shell, at, "\1", 1, ROOT, 2048, 1);
    at = rec(shell, at, "RESOURCE.TBL;1", 14, TABLE, 3 * 2048 + 1, 0);
    rec(shell, at, "DEEP", 4, DEEP, 2048, 1);
    rec(shell + 2048, 0, "LATE.DAT;1", 10, LATE, 100, 0);          /* in the directory's second sector */
    uint8_t *deep = image[DEEP - DATA];
    memset(deep, 0, 2048);
    at = rec(deep, 0, "\0", 1, DEEP, 2048, 1);
    at = rec(deep, at, "\1", 1, SHELL, 4096, 1);
    rec(deep, at, "X.BIN;1", 7, X, 2048, 0);
    FILE *f = fopen("track03.iso", "wb");
    assert(f && fwrite(image, 2048, TRACK_SECTORS, f) == TRACK_SECTORS && !fclose(f));
    f = fopen("disc.toc", "w");
    assert(f);
    fprintf(f, "1 data 0 20 -\n3 data %d %d track03.iso\n4 audio 45064 75 -\n5 audio 45139 75 -\n", DATA, TRACK_SECTORS);
    assert(!fclose(f));
    assert(kr_disc_open("."));
}

static kr_ctx ctx;
#define MARK 0x8C0FFFF0u                         /* PR on entry: every replacement must leave it */
static uint32_t call(void (*fn)(kr_ctx *), uint32_t a, uint32_t b, uint32_t d, uint32_t e) {
    ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = d; ctx.r[7] = e;
    ctx.pr = MARK;
    for (int i = 8; i < 16; i++) ctx.r[i] = 0x51000000u + (uint32_t)i;
    fn(&ctx);
    assert(ctx.pr == MARK);
    for (int i = 8; i < 16; i++) assert(ctx.r[i] == 0x51000000u + (uint32_t)i);
    return ctx.r[0];
}
static uint32_t name(const char *text) {
    strcpy((char *)ram + (NAME & 0xFFFFFFu), text);
    return NAME;
}
static uint32_t word(uint32_t a) { return kr_read32(&ctx, a); }
static int16_t half(uint32_t a) { return (int16_t)kr_read16(&ctx, a); }
static const char *text(uint32_t a) { return (const char *)ram + (a & 0xFFFFFFu); }
static uint8_t hash(const char *s) {
    unsigned sum = 0xDA;
    for (; *s; s++) sum += (unsigned char)(*s >= 'a' && *s <= 'z' ? *s - 32 : *s);
    return (uint8_t)(sum >> 2);
}
static void expect_entry(uint32_t dir, uint32_t n, const char *entry_name, uint32_t lba, uint32_t bytes, int is_dir) {
    uint32_t at = ENTRY(dir, n);
    assert(word(at) == lba && word(at + 4) == bytes && ram[(at + 8) & 0xFFFFFFu] == (is_dir ? 2 : 0));
    assert(ram[(at + 9) & 0xFFFFFFu] == hash(entry_name) && !strcmp(text(at + 10), entry_name));
}
static uint32_t state(uint32_t file) { return call(kr_files_state, file, 0, 0, 0); }

static void test_start(void) {
    assert(call(kr_files_start, 2, WORK + 4, 8, DIR) == (uint32_t)-14);       /* the work area must be aligned */
    assert(call(kr_files_start, 2, WORK, 4, DIR) == (uint32_t)-12);           /* six entries do not fit in four */
    assert(word(DIR) == 4 && word(DIR + 8) == 0);
    call(kr_files_finish, 0, 0, 0, 0);
    memset(ram + (DIR & 0xFFFFFFu), 0xEE, 16 + 44 * 8);
    assert(call(kr_files_start, 2, WORK, 8, DIR) == 0);
    assert(word(DIR) == 6 && word(DIR + 4) == 8 && word(DIR + 8) == ROOT + 150);
    expect_entry(DIR, 0, ".", ROOT, 2048, 1);
    expect_entry(DIR, 1, "..", ROOT, 2048, 1);
    expect_entry(DIR, 2, "SHELL", SHELL, 2048, 1);
    expect_entry(DIR, 3, "BOOT.BIN", BOOT, 5000, 0);
    expect_entry(DIR, 4, "readme.txt", README, 10, 0);
    expect_entry(DIR, 5, "AXXXXXXXXXXX8", README, 10, 0);
    assert(hash("A") == hash("AXXXXXXXXXXX8"));
    assert(ram[(ENTRY(DIR, 6)) & 0xFFFFFFu] == 0xEE);                          /* nothing past the last entry */
    assert(call(kr_files_start, 9, WORK + 64, 8, DIR2) == 0);                  /* a second start changes nothing */
    for (uint32_t n = 0; n <= 2; n++) assert(word(RECORD(n)) == WORK);
    assert(half(RECORD(0) + 76) == 1 && half(RECORD(1) + 76) == 0 && half(RECORD(2) + 76) == 0);
    /* The drive's own record shows the library's last read of its own: the root directory. */
    assert(word(RECORD(0) + 8) == ROOT + 150 && word(RECORD(0) + 12) == 2048 && word(RECORD(0) + 16) == 1);
    assert(word(RECORD(0) + 20) == 1 && word(RECORD(0) + 24) == 2048 && word(RECORD(0) + 28) == 1);
    assert(half(RECORD(0) + 74) == 2 && half(RECORD(0) + 80) == 1);
    assert(call(kr_files_drive, 0, 0, 0, 0) == RECORD(0) && call(kr_files_busy, 0, 0, 0, 0) == 0);
}

static void test_directories(void) {
    assert(call(kr_files_dir_prepare, DIR2, 16, 0, 0) == DIR2);
    assert(word(DIR2) == 0 && word(DIR2 + 4) == 16 && word(DIR2 + 8) == 0);
    assert(call(kr_files_dir_load, name("NOWHERE"), DIR2, 0, 0) == (uint32_t)-8);
    assert(call(kr_files_dir_load, name("BOOT.BIN"), DIR2, 0, 0) == (uint32_t)-11);
    assert(call(kr_files_dir_load, name("shell"), DIR2, 0, 0) == 0);           /* names match in either case */
    assert(word(DIR2) == 5 && word(DIR2 + 8) == SHELL + 150);                  /* its second sector too */
    assert(word(RECORD(0) + 8) == SHELL + 1 + 150 && half(RECORD(0) + 80) == 1);
    expect_entry(DIR2, 0, ".", SHELL, 4096, 1);
    expect_entry(DIR2, 1, "..", ROOT, 2048, 1);
    expect_entry(DIR2, 2, "RESOURCE.TBL", TABLE, 3 * 2048 + 1, 0);
    expect_entry(DIR2, 3, "DEEP", DEEP, 2048, 1);
    expect_entry(DIR2, 4, "LATE.DAT", LATE, 100, 0);
    /* A buffer that holds the directory already is not read again. */
    kr_write32(&ctx, ENTRY(DIR2, 4), 7);
    assert(call(kr_files_dir_load, name("SHELL"), DIR2, 0, 0) == 0 && word(ENTRY(DIR2, 4)) == 7);
    kr_write32(&ctx, DIR2 + 8, 0);
    assert(call(kr_files_dir_load, name("SHELL"), DIR2, 0, 0) == 0 && word(ENTRY(DIR2, 4)) == LATE);
    /* A path from the root, with either slash. */
    assert(call(kr_files_dir_load, name("/SHELL/DEEP"), DIR2, 0, 0) == 0 && word(DIR2) == 3);
    expect_entry(DIR2, 2, "X.BIN", X, 2048, 0);
    assert(call(kr_files_dir_load, name("\\shell"), DIR2, 0, 0) == 0 && word(DIR2) == 5);
    assert(call(kr_files_dir_load, name("/SHELL/RESOURCE.TBL"), DIR2, 0, 0) == (uint32_t)-8);
    assert(call(kr_files_dir_load, name("/"), DIR2, 0, 0) == 0 && word(DIR2 + 8) == ROOT + 150);
    /* A file's place and size by name, from the current directory. */
    assert(call(kr_files_info, name("Boot.Bin"), OUT, 0, 0) == 0);
    assert(word(OUT) == BOOT + 150 && word(OUT + 4) == 5000 && ram[(OUT + 8) & 0xFFFFFFu] == 0);
    assert(call(kr_files_info, name("BOOT"), OUT, 0, 0) == (uint32_t)-8);
    assert(call(kr_files_info, name("A"), OUT, 0, 0) == (uint32_t)-8);         /* the start of a name is not the name */
    assert(call(kr_files_info, name("axxxxxxxxxxx8"), OUT, 0, 0) == 0);
    /* Making a directory current copies it; one that is too big is cut and reported. */
    assert(call(kr_files_dir_load, name("SHELL"), DIR2, 0, 0) == 0);
    assert(call(kr_files_dir_set, DIR2, 0, 0, 0) == 0);
    assert(word(DIR) == 5 && word(DIR + 8) == SHELL + 150);
    expect_entry(DIR, 4, "LATE.DAT", LATE, 100, 0);
    assert(call(kr_files_info, name("late.dat"), OUT, 0, 0) == 0 && word(OUT) == LATE + 150);
    kr_write32(&ctx, DIR + 4, 3);
    assert(call(kr_files_dir_set, DIR2, 0, 0, 0) == (uint32_t)-12 && word(DIR) == 3);
    kr_write32(&ctx, DIR + 4, 8);
    assert(call(kr_files_dir_load, name("/"), 0, 0, 0) == 0);                  /* no buffer: the current directory */
    assert(word(DIR) == 6 && word(DIR + 8) == ROOT + 150);
}

static void test_files(void) {
    assert(call(kr_files_dir_load, name("SHELL"), DIR2, 0, 0) == 0);
    assert(call(kr_files_open, name("MISSING.BIN"), DIR2, 0, 0) == 0);
    uint32_t table = call(kr_files_open, name("resource.tbl"), DIR2, 0, 0);
    assert(table == RECORD(1));
    assert(word(table + 4) == 3 && word(table + 8) == TABLE + 150 && word(table + 12) == 3 * 2048 + 1);
    assert(word(table + 16) == 4 && word(table + 20) == 0 && half(table + 76) == 1 && state(table) == 0);
    uint32_t boot = call(kr_files_open, name("BOOT.BIN"), 0, 0, 0);            /* no buffer: the current directory */
    assert(boot == RECORD(2) && word(boot + 16) == 3);
    assert(call(kr_files_open, name("readme.txt"), 0, 0, 0) == 0);             /* both files are in use */
    assert(call(kr_files_size, table, OUT, 0, 0) == 1 && word(OUT) == 3 * 2048 + 1);
    assert(call(kr_files_sectors, table, OUT, 0, 0) == 1 && word(OUT) == 4);
    assert(call(kr_files_size, RECORD(3), OUT, 0, 0) == 0 && call(kr_files_sectors, 0, OUT, 0, 0) == 0);

    assert(call(kr_files_tell, table, 0, 0, 0) == 0);
    assert(call(kr_files_seek, table, 3, 0, 0) == 0 && call(kr_files_tell, table, 0, 0, 0) == 3);
    assert(call(kr_files_seek, table, (uint32_t)-2, 1, 0) == 0 && call(kr_files_tell, table, 0, 0, 0) == 1);
    assert(call(kr_files_seek, table, (uint32_t)-1, 2, 0) == 0 && call(kr_files_tell, table, 0, 0, 0) == 3);
    assert(call(kr_files_seek, table, 5, 0, 0) == (uint32_t)-17 && call(kr_files_seek, table, (uint32_t)-1, 0, 0) == (uint32_t)-17);
    assert(call(kr_files_seek, table, 0, 3, 0) == (uint32_t)-16 && call(kr_files_seek, RECORD(3), 0, 0, 0) == (uint32_t)-10);
    assert(call(kr_files_at_end, table, OUT, 0, 0) == 0 && word(OUT) == 0);
    assert(call(kr_files_seek, table, 4, 0, 0) == 0 && call(kr_files_at_end, table, OUT, 0, 0) == 0 && word(OUT) == 1);
    assert(call(kr_files_at_end, 0, OUT, 0, 0) == (uint32_t)-10 && call(kr_files_tell, 0, 0, 0, 0) == 0);
    assert(call(kr_files_seek, table, 0, 0, 0) == 0);

    /* A read is carried out at once and reported finished when the library is next served. */
    assert(call(kr_files_read, table, 2, BUFFER + 4, 0) == (uint32_t)-14);
    memset(ram + (BUFFER & 0xFFFFFFu), 0, 5 * 2048);
    assert(call(kr_files_read, table, 2, BUFFER, 0) == 2);
    assert(state(table) == 2 && call(kr_files_busy, 0, 0, 0, 0) == table && call(kr_files_transferred, table, 0, 0, 0) == 0);
    for (uint32_t i = 0; i < 2 * 2048; i++) assert(ram[(BUFFER & 0xFFFFFFu) + i] == pattern(TABLE + i / 2048, i % 2048));
    assert(ram[(BUFFER & 0xFFFFFFu) + 2 * 2048] == 0);
    assert(call(kr_files_tell, table, 0, 0, 0) == 0);                          /* the position moves when it finishes */
    assert(call(kr_files_read, boot, 1, BUFFER, 0) == 0 && state(boot) == 0);  /* the drive is busy */
    assert(call(kr_files_read_unaligned, boot, 1, BUFFER + 1, 0) == 0);
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == (uint32_t)-13);
    assert(call(kr_files_audio_play, 4, 4, 0, 0) == (uint32_t)-13 && call(kr_files_audio_pause, 0, 0, 0, 0) == (uint32_t)-13);
    assert(call(kr_files_frame, WORK, 0, 0, 0) == 1);
    assert(state(table) == 1 && call(kr_files_busy, 0, 0, 0, 0) == 0);
    assert(call(kr_files_transferred, table, 0, 0, 0) == 2 * 2048 && call(kr_files_tell, table, 0, 0, 0) == 2);
    call(kr_files_frame, WORK, 0, 0, 0);                                       /* nothing outstanding: nothing happens */
    assert(state(table) == 1 && call(kr_files_tell, table, 0, 0, 0) == 2);

    /* A read that runs past the end is cut; at the end there is nothing to read. */
    assert(call(kr_files_read_unaligned, table, 9, BUFFER + 1, 0) == 2 && state(table) == 2);
    assert(ram[(BUFFER & 0xFFFFFFu) + 1] == pattern(TABLE + 2, 0));
    assert(call(kr_files_wait, table, 0, 0, 0) == 0 && state(table) == 1 && call(kr_files_tell, table, 0, 0, 0) == 4);
    assert(call(kr_files_read, table, 1, BUFFER, 0) == 0 && state(table) == 1 && call(kr_files_transferred, table, 0, 0, 0) == 0);
    assert(call(kr_files_busy, 0, 0, 0, 0) == 0);
    assert(call(kr_files_read, table, 0, BUFFER, 0) == 0);

    /* Waiting: for nothing, for a file that is not open, and for one file while another's read is out. */
    assert(call(kr_files_wait, boot, 0, 0, 0) == (uint32_t)-32 && call(kr_files_wait, RECORD(3), 0, 0, 0) == (uint32_t)-25);
    assert(call(kr_files_read, boot, 1, BUFFER, 0) == 1);
    assert(call(kr_files_wait, table, 0, 0, 0) == 0 && state(boot) == 1);     /* serving finishes whatever is out */

    /* Read and wait in one call: whatever else is outstanding is finished first. */
    assert(call(kr_files_seek, table, 1, 0, 0) == 0 && call(kr_files_seek, boot, 0, 0, 0) == 0);
    assert(call(kr_files_read, boot, 1, BUFFER, 0) == 1 && state(boot) == 2);
    memset(ram + (BUFFER & 0xFFFFFFu), 0, 3 * 2048);
    assert(call(kr_files_read_wait, table, 2, BUFFER + 3, 0) == 0);            /* any buffer will do */
    assert(state(boot) == 1 && state(table) == 1 && call(kr_files_tell, table, 0, 0, 0) == 3);
    assert(call(kr_files_transferred, table, 0, 0, 0) == 2 * 2048 && call(kr_files_busy, 0, 0, 0, 0) == 0);
    assert(ram[(BUFFER & 0xFFFFFFu) + 3] == pattern(TABLE + 1, 0) && ram[(BUFFER & 0xFFFFFFu) + 2] == 0);
    assert(call(kr_files_read_wait, table, 4, BUFFER, 0) == 0 && call(kr_files_tell, table, 0, 0, 0) == 4);
    assert(call(kr_files_read_wait, table, 4, BUFFER, 0) == 0 && call(kr_files_transferred, table, 0, 0, 0) == 0);
    assert(call(kr_files_read_wait, RECORD(3), 1, BUFFER, 0) == (uint32_t)-10);
    assert(call(kr_files_seek, boot, 1, 0, 0) == 0);

    /* Stopping and closing finish what is under way. */
    assert(call(kr_files_read, boot, 1, BUFFER, 0) == 1 && state(boot) == 2);
    assert(call(kr_files_stop, boot, 0, 0, 0) == 0 && state(boot) == 0 && call(kr_files_tell, boot, 0, 0, 0) == 2);
    assert(call(kr_files_busy, 0, 0, 0, 0) == 0 && call(kr_files_stop, RECORD(3), 0, 0, 0) == (uint32_t)-10);
    assert(call(kr_files_read, boot, 1, BUFFER, 0) == 1);
    assert(call(kr_files_close, boot, 0, 0, 0) == 76);                         /* not a result, but callers test it */
    ctx.r[0] = 0x777;
    kr_files_close(&ctx);                                                      /* R4 is still the file: closed already */
    assert(ctx.r[0] == 76);
    ctx.r[4] = 0;
    ctx.r[0] = 0x777;
    kr_files_close(&ctx);
    assert(ctx.r[0] == 0x777);                                                 /* no file: R0 is left alone */
    assert(half(boot + 76) == 0 && call(kr_files_busy, 0, 0, 0, 0) == 0 && state(boot) == (uint32_t)-10);
    assert(call(kr_files_read, boot, 1, BUFFER, 0) == (uint32_t)-10 && call(kr_files_transferred, boot, 0, 0, 0) == 0);
    call(kr_files_close, boot, 0, 0, 0);                                       /* closing twice is harmless */
    assert(call(kr_files_open, name("README.TXT"), 0, 0, 0) == boot && word(boot + 16) == 1);
    call(kr_files_close, boot, 0, 0, 0);
    call(kr_files_close, table, 0, 0, 0);
}

static void test_callbacks(void) {
    /* A run of sectors opened without a name; the game is told when a read ends. */
    assert(call(kr_files_open_range, DATA + 149, 1, 0, 0) == 0);              /* before the data area */
    uint32_t run = call(kr_files_open_range, X + 150, 1, 0, 0);
    assert(run == RECORD(1) && word(run + 12) == 2048 && word(run + 16) == 1);
    kr_write32(&ctx, run + 36, 0x8C0A0000u);
    kr_write32(&ctx, run + 40, 77);
    n_called = 0;
    assert(call(kr_files_read, run, 1, BUFFER, 0) == 1 && n_called == 0);
    assert(call(kr_files_serve, 0, 0, 0, 0) == 1);
    assert(n_called == 1 && called[0].target == 0x8C0A0000u && called[0].a == 77 && state(run) == 1);
    call(kr_files_close, run, 0, 0, 0);

    /* A read the disc cannot supply: the game's two error functions are called, and the file says so. */
    ctx.sr = 0x400000F0u;
    assert(call(kr_files_on_error, 0x8C0B0000u, 5, 0, 0) == 0x400000F0u);
    uint32_t bad = call(kr_files_open_range, DATA + TRACK_SECTORS - 1 + 150, 4, 0, 0);
    assert(bad == RECORD(1) && word(bad + 36) == 0);
    assert(call(kr_files_on_file_error, bad, 0x8C0C0000u, 6, 0) == 0x400000F0u);
    assert(call(kr_files_on_file_error, RECORD(2), 1, 2, 0) == 0 && word(RECORD(2) + 52) == 0);
    n_called = 0;
    assert(call(kr_files_read, bad, 4, BUFFER, 0) == 4 && state(bad) == 2 && n_called == 0);
    call(kr_files_frame, WORK, 0, 0, 0);
    assert(state(bad) == 5 && call(kr_files_error, bad, 0, 0, 0) == (uint32_t)-1 && n_called == 2);
    assert(called[0].target == 0x8C0B0000u && called[0].a == 5 && called[0].b == (uint32_t)-1);
    assert(called[1].target == 0x8C0C0000u && called[1].a == 6 && called[1].b == (uint32_t)-1);
    assert(call(kr_files_wait, bad, 0, 0, 0) == (uint32_t)-1 && call(kr_files_tell, bad, 0, 0, 0) == 0);
    assert(call(kr_files_error, 0, 0, 0, 0) == 0);
    call(kr_files_close, bad, 0, 0, 0);
    call(kr_files_on_error, 0, 0, 0, 0);
}

static uint8_t poll_byte(uint32_t i) { return ram[((WORK + 64) & 0xFFFFFFu) + i]; }

static void test_music(void) {
    uint32_t drive = RECORD(0);
    assert(call(kr_files_drive_status, 0, 0, 0, 0) == 1);
    memset(ram + ((WORK + 64) & 0xFFFFFFu), 0xFF, 16);
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == 0 && state(drive) == 4 && call(kr_files_busy, 0, 0, 0, 0) == drive);
    for (uint32_t i = 0; i < 14; i++) assert(poll_byte(i) == 0);
    assert(poll_byte(14) == 0xFF);
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == (uint32_t)-13 && state(drive) == 4);   /* its own request is out */
    call(kr_files_frame, WORK, 0, 0, 0);
    assert(state(drive) == 1);

    assert(call(kr_files_audio_play, 2, 2, 0, 0) == (uint32_t)-13 && state(drive) == 1);   /* not a track of this area */
    assert(call(kr_files_audio_play, 4, 5, 0, 0) == 0 && state(drive) == 4);
    assert(call(kr_files_drive_status, 0, 0, 0, 0) == 3);
    assert(call(kr_files_wait, drive, 0, 0, 0) == 0 && state(drive) == 1);
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == 0 && poll_byte(1) == 0x11);
    call(kr_files_serve, 0, 0, 0, 0);
    assert(call(kr_files_audio_pause, 0, 0, 0, 0) == 0 && call(kr_files_drive_status, 0, 0, 0, 0) == 1);
    call(kr_files_frame, WORK, 0, 0, 0);
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == 0 && poll_byte(1) == 0x12);
    call(kr_files_frame, WORK, 0, 0, 0);
    assert(call(kr_files_audio_resume, 0, 0, 0, 0) == 0 && call(kr_files_drive_status, 0, 0, 0, 0) == 3);
    call(kr_files_frame, WORK, 0, 0, 0);
    kr_cycles += 3 * KR_CPU_HZ;                                                /* both tracks are two seconds */
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == 0 && poll_byte(1) == 0x13);
    call(kr_files_frame, WORK, 0, 0, 0);
    assert(call(kr_files_drive_status, 0, 0, 0, 0) == 1);

    /* While a file is being read the drive takes no request, and the drive's record shows none. */
    assert(call(kr_files_dir_load, name("/"), 0, 0, 0) == 0);
    uint32_t boot = call(kr_files_open, name("BOOT.BIN"), 0, 0, 0);
    assert(boot == RECORD(1) && call(kr_files_read, boot, 1, BUFFER, 0) == 1);
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == (uint32_t)-13 && state(drive) == 0);
    call(kr_files_close, boot, 0, 0, 0);

    /* A range that is not audio tracks: the request is taken and ends as a failure. */
    assert(call(kr_files_audio_play, 3, 4, 0, 0) == 0);
    call(kr_files_frame, WORK, 0, 0, 0);
    assert(state(drive) == 5 && call(kr_files_wait, drive, 0, 0, 0) == (uint32_t)-1);
}

/* Requests that finish when they are made. */
static void test_instant(void) {
    kr_files_instant(1);
    assert(call(kr_files_start, 2, WORK, 8, DIR) == 0);
    uint32_t boot = call(kr_files_open, name("BOOT.BIN"), 0, 0, 0), drive = RECORD(0);
    memset(ram + (BUFFER & 0xFFFFFFu), 0, 2048);
    assert(boot == RECORD(1) && call(kr_files_read, boot, 2, BUFFER, 0) == 2);
    assert(state(boot) == 1 && call(kr_files_busy, 0, 0, 0, 0) == 0 && call(kr_files_tell, boot, 0, 0, 0) == 2);
    assert(call(kr_files_transferred, boot, 0, 0, 0) == 2 * 2048 && ram[BUFFER & 0xFFFFFFu] == pattern(BOOT, 0));
    assert(call(kr_files_read_unaligned, boot, 5, BUFFER + 1, 0) == 1 && state(boot) == 1);
    /* The drive's own requests still take until the library is served, and do not hold up a read. */
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == 0 && state(drive) == 4);
    assert(call(kr_files_audio_poll, 0, 0, 0, 0) == (uint32_t)-13 && call(kr_files_busy, 0, 0, 0, 0) == drive);
    assert(call(kr_files_seek, boot, 0, 0, 0) == 0 && call(kr_files_read, boot, 1, BUFFER, 0) == 1);
    assert(state(boot) == 1 && state(drive) == 4 && call(kr_files_busy, 0, 0, 0, 0) == drive);
    assert(call(kr_files_frame, WORK, 0, 0, 0) == 1 && state(drive) == 1);
    assert(call(kr_files_audio_play, 4, 4, 0, 0) == 0 && state(drive) == 4);
    assert(call(kr_files_read_wait, boot, 1, BUFFER, 0) == 0 && state(drive) == 1);   /* a wait serves, as ever */
    kr_write32(&ctx, boot + 36, 0x8C0A0000u);                                  /* the read's own callback still runs */
    n_called = 0;
    assert(call(kr_files_seek, boot, 0, 0, 0) == 0 && call(kr_files_read, boot, 1, BUFFER, 0) == 1 && n_called == 1);
    call(kr_files_finish, 0, 0, 0, 0);
    kr_files_instant(0);
}

/* kr_files_check: stand-ins for a game's own functions, working in the real memory. */
static void their_start(kr_ctx *c) {
    kr_files_start(c);
    uint32_t result = c->r[0];
    kr_files_finish(c);                          /* so that the replacement starts afresh in its copy */
    kr_write16(c, RECORD(0) + 76, 1);
    c->r[0] = result;
}
static void their_tell(kr_ctx *c) { c->r[0] = kr_read32(c, c->r[4] + 20); }
static void wrong_tell(kr_ctx *c) { c->r[0] = kr_read32(c, c->r[4] + 20) + 1; }
static void their_seek(kr_ctx *c) { kr_write32(c, c->r[4] + 20, c->r[5]); c->r[0] = 0; }
static void wrong_seek(kr_ctx *c) { kr_write32(c, c->r[4] + 20, c->r[5] + 1); c->r[0] = 0; }
static void their_open_boot(kr_ctx *c) {         /* BOOT.BIN, as the library leaves a record */
    static const uint8_t cleared[] = {20, 24, 28, 32, 36, 44, 52, 60, 64, 68, 72, 80};
    uint32_t file = RECORD(1);
    for (unsigned i = 0; i < sizeof cleared; i++) kr_write32(c, file + cleared[i], 0);
    kr_write32(c, file + 4, 4);
    kr_write32(c, file + 8, BOOT + 150);
    kr_write32(c, file + 12, 5000);
    kr_write32(c, file + 16, 3);
    kr_write16(c, file + 76, 1);
    c->r[0] = file;
}
static void their_read(kr_ctx *c) {
    uint32_t file = c->r[4];
    assert(kr_disc_read_guest(c, BOOT + kr_read32(c, file + 20), c->r[5], c->r[6]));
    kr_write32(c, file + 24, 0);
    kr_write32(c, file + 28, c->r[5]);
    kr_write32(c, file + 60, 9);                 /* the library's request numbers are its own */
    kr_write16(c, file + 72, 1);
    kr_write16(c, file + 74, 1);
    kr_write16(c, file + 80, 2);
    c->r[0] = c->r[5];
}
static void wrong_read(kr_ctx *c) { their_read(c); kr_ram[(c->r[6] & 0xFFFFFFu) + 2047]++; }

static uint32_t checked(kr_fn theirs, kr_fn ours, uint32_t a, uint32_t b, uint32_t d, uint32_t e) {
    ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = d; ctx.r[7] = e;
    ctx.pr = MARK;
    kr_files_check(&ctx, theirs, ours, "test");
    assert(ctx.pr == MARK && kr_ram == ram);
    return ctx.r[0];
}

static void test_check(void) {
    checked(wrong_tell, kr_files_tell, RECORD(1), 0, 0, 0);                    /* before a start: nothing is compared */
    assert(kr_files_check_differences() == 0);
    assert(checked(their_start, kr_files_start, 2, WORK, 8, DIR) == 0 && kr_files_check_differences() == 0);
    assert(word(DIR) == 6);                                                    /* the game goes on in its own memory */
    uint32_t boot = checked(their_open_boot, kr_files_open, name("boot.bin"), 0, 0, 0);
    assert(boot == RECORD(1) && kr_files_check_differences() == 0);
    assert(checked(their_seek, kr_files_seek, boot, 1, 0, 0) == 0 && kr_files_check_differences() == 0);
    assert(checked(their_tell, kr_files_tell, boot, 0, 0, 0) == 1 && kr_files_check_differences() == 0);
    assert(checked(wrong_tell, kr_files_tell, boot, 0, 0, 0) == 2 && kr_files_check_differences() == 1);   /* the result */
    assert(checked(wrong_seek, kr_files_seek, boot, 1, 0, 0) == 0 && kr_files_check_differences() == 2);   /* a record */
    assert(checked(their_seek, kr_files_seek, boot, 1, 0, 0) == 0 && kr_files_check_differences() == 2);
    assert(checked(their_read, kr_files_read, boot, 2, BUFFER, 0) == 2 && kr_files_check_differences() == 2);
    assert(ram[BUFFER & 0xFFFFFFu] == pattern(BOOT + 1, 0));
    call(kr_files_frame, WORK, 0, 0, 0);         /* the replacement's own state is the copy's: finish its read there */
    kr_write32(&ctx, boot + 20, 1);
    kr_write16(&ctx, boot + 80, 0);
    assert(checked(wrong_read, kr_files_read, boot, 1, BUFFER, 0) == 1 && kr_files_check_differences() == 3);  /* what was read */
    kr_files_check_report();
}

int main(void) {
    write_disc();
    test_start();
    test_directories();
    test_files();
    test_callbacks();
    test_music();
    call(kr_files_finish, 0, 0, 0, 0);
    assert(half(RECORD(0) + 76) == 0 && call(kr_files_start, 2, WORK, 8, DIR) == 0);
    call(kr_files_finish, 0, 0, 0, 0);
    test_instant();
    test_check();
    puts("files: ok");
    return 0;
}
