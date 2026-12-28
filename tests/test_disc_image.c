/* Disc images (docs/disc-images.md): a GDI and a CHD that tools/test_runtime.py writes of one
 * small disc, read through kr_disc.c, which this file includes to see its tracks. Built with
 * KR_WITH_CHD and libchdr. Also SHA-256, which a program uses to check a disc's boot file.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_disc.c"

#include <assert.h>

uint8_t kr_ram_pages[4096];
void kr_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_vram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_sound_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
static uint8_t ram[16u << 20];
uint8_t *kr_ram = ram;
uint64_t kr_cycles;
uint8_t kr_read8_slow(kr_ctx *c, uint32_t a) { (void)c; (void)a; abort(); }
uint16_t kr_read16_slow(kr_ctx *c, uint32_t a) { (void)c; (void)a; abort(); }
uint32_t kr_read32_slow(kr_ctx *c, uint32_t a) { (void)c; (void)a; abort(); }
void kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v) { (void)c; (void)a; (void)v; abort(); }
void kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v) { (void)c; (void)a; (void)v; abort(); }
void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) { (void)c; (void)a; (void)v; abort(); }

/* The disc the runner writes (tools/test_runtime.py, disc_image): its tracks, where each
 * starts, how many sectors each image file keeps, and the byte every user-data byte of a data
 * sector holds, (sector * 7 + byte) & 0xFF. Audio samples are (frame * 3 + track) & 0x7FFF on
 * the left and its negation on the right. */
static const struct { int number, data; uint32_t lba, frames, kept; } disc[] = {
    {1, 1, 0, 30, 20},           /* the file stops 10 sectors short: zeros */
    {2, 0, 30, 44970, 4},        /* audio, then the long gap to the high-density area */
    {3, 1, 45000, 40, 40},       /* IP.BIN, the file system, the boot file */
    {4, 0, 45040, 9, 9},         /* audio up to the next track */
    {5, 0, 45049, 6, 5},         /* a sector short */
    {6, 1, 45055, 12, 12},       /* the last track runs as long as its file */
};
#define TRACKS 6

static uint8_t data_byte(uint32_t lba, uint32_t i) { return (uint8_t)((lba * 7u + i) & 0xFFu); }

static int16_t left_sample(int track, uint64_t frame) { return (int16_t)((frame * 3u + (uint64_t)track) & 0x7FFFu); }

static void check_tracks(const char *what) {
    assert(n_tracks == TRACKS);
    for (int i = 0; i < TRACKS; i++) {
        const struct track *t = &tracks[i];
        if (t->number != disc[i].number || t->data != disc[i].data || t->lba != disc[i].lba ||
                t->frames != disc[i].frames) {
            fprintf(stderr, "%s: track %d is %d %d %u %u\n", what, disc[i].number, t->number, t->data, t->lba, t->frames);
            assert(0);
        }
    }
}

/* Every sector of every data track, and a stretch of every audio track. */
static void check_contents(const char *what) {
    static uint8_t sector[SECTOR * 64];
    for (int i = 0; i < TRACKS; i++) {
        if (!disc[i].data) continue;
        if (disc[i].number == 3) continue;              /* its own pattern: checked below */
        memset(sector, 0xA5, sizeof sector);           /* what is not read stays wrong */
        assert(kr_disc_read(disc[i].lba, disc[i].frames, sector) == disc[i].frames);
        for (uint32_t k = 0; k < disc[i].frames; k++)
            for (uint32_t b = 0; b < SECTOR; b++) {
                uint8_t want = k < disc[i].kept ? data_byte(disc[i].lba + k, b) : 0;
                if (sector[k * SECTOR + b] != want) {
                    fprintf(stderr, "%s: lba %u byte %u is %u, not %u\n", what, disc[i].lba + k, b, sector[k * SECTOR + b], want);
                    assert(0);
                }
            }
    }
    /* No track past the last one, and a read stops where the data stops. */
    assert(kr_disc_read(45067, 1, sector) == 0);
    assert(kr_disc_read(45066, 2, sector) == 1);
    assert(kr_disc_read(29, 2, sector) == 1);           /* sector 30 is audio */
    static uint8_t bytes[AUDIO_SECTOR * 10];
    for (int i = 0; i < TRACKS; i++) {
        if (disc[i].data) continue;
        uint32_t span = disc[i].frames < 10 ? disc[i].frames : 10;
        struct track *t = &tracks[i];
        memset(bytes, 0xA5, sizeof bytes);
        assert(read_audio(t, 0, span * AUDIO_SECTOR, bytes));
        for (uint64_t f = 0; f < (uint64_t)span * SECTOR_FRAMES; f++) {
            int16_t l = (int16_t)(bytes[4 * f] | bytes[4 * f + 1] << 8), r = (int16_t)(bytes[4 * f + 2] | bytes[4 * f + 3] << 8);
            int kept = f < (uint64_t)disc[i].kept * SECTOR_FRAMES;
            int16_t want = kept ? left_sample(disc[i].number, f) : 0;
            if (l != want || r != (int16_t)(kept ? -want : 0)) {
                fprintf(stderr, "%s: track %d frame %llu is %d %d\n", what, disc[i].number, (unsigned long long)f, l, r);
                assert(0);
            }
        }
    }
}

/* IP.BIN at the start of the high-density area, then the file system the runner wrote. */
static void check_files(void) {
    uint8_t ip[16 * SECTOR];
    assert(kr_disc_read(45000, 16, ip) == 16);
    assert(!memcmp(ip, "SEGA SEGAKATANA ", 16) && !memcmp(ip + 0x60, "1ST_READ.BIN    ", 16));
    uint32_t lba = 0, size = 0;
    assert(kr_disc_find("1ST_READ.BIN", &lba, &size) && lba == 45020 && size == 5000);
    assert(kr_disc_find("1st_read.bin", &lba, &size) && lba == 45020);
    assert(kr_disc_find("NOTES", &lba, &size) && lba == 45023 && size == 3);     /* recorded as "NOTES." */
    assert(!kr_disc_find("GAME", &lba, &size));         /* a directory, not a file */
    assert(!kr_disc_find("1ST_READ", &lba, &size));
    assert(!kr_disc_find("MISSING.BIN", &lba, &size));
    static uint8_t boot[3 * SECTOR];
    assert(kr_disc_read(45020, 3, boot) == 3);
    for (uint32_t i = 0; i < 5000; i++) assert(boot[i] == (uint8_t)(i * 13u + 5u));
    /* The runner gives the boot file's SHA-256 in the environment. */
    uint8_t digest[32];
    char hex[65];
    kr_sha256(boot, 5000, digest);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    assert(getenv("KR_TEST_BOOT_SHA256") && !strcmp(hex, getenv("KR_TEST_BOOT_SHA256")));
}

static void check_sha256(void) {
    static const struct { const char *text; const char *hex; } vectors[] = {   /* FIPS 180-4 examples */
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    };
    uint8_t digest[32];
    char hex[65];
    for (size_t v = 0; v < sizeof vectors / sizeof vectors[0]; v++) {
        kr_sha256(vectors[v].text, strlen(vectors[v].text), digest);
        for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
        assert(!strcmp(hex, vectors[v].hex));
    }
    static uint8_t million[1000000];
    memset(million, 'a', sizeof million);
    kr_sha256(million, sizeof million, digest);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    assert(!strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

int main(void) {
    check_sha256();
    assert(kr_disc_open("images/d\xC3\xADsc.gdi"));     /* a name that is not ASCII: "dísc" */
    check_tracks("GDI");
    assert(!kr_disc_preload_chd(UINT64_MAX));
    check_contents("GDI");
    check_files();
    assert(kr_disc_open("images/disc.chd"));
    assert(!kr_disc_preload_chd(1));
    check_tracks("CHD");
    check_contents("CHD");
    check_files();
    uint64_t cached = kr_disc_preload_chd(UINT64_MAX);
    assert(cached && kr_disc_preload_chd(cached) == cached);
    check_contents("preloaded CHD");
    check_files();
    /* A document provider may hand out a seekable file with a nonzero
     * cursor. The runtime owns it on both success and failure. */
    FILE *picked = fopen("images/disc.chd", "rb");
    assert(picked && fseek(picked, 37, SEEK_SET) == 0);
    assert(kr_disc_open_chd_stream(picked));
    check_tracks("picked CHD");
    check_contents("picked CHD");
    check_files();
    assert(!kr_disc_open_chd_stream(NULL));
    FILE *broken = fopen("images/broken.chd", "rb");
    assert(broken && !kr_disc_open_chd_stream(broken));
    check_contents("after rejected stream");
    /* Images that are wrong leave the disc before in place. */
    static const char *const wrong[] = {
        "images/count.gdi",          /* lists fewer tracks than its count */
        "images/overlap.gdi",        /* a file longer than the room before the next track */
        "images/audio2048.gdi",      /* an audio track of 2048-byte sectors */
        "images/missing.gdi",        /* a track file that is not there */
        "images/order.gdi",          /* tracks out of order */
        "images/straddle.gdi",       /* a track across the start of the high-density area */
        "images/cd.chd",             /* a CD's track list (CHT2), not a GD-ROM's */
        "images/broken.chd",         /* not a CHD */
        "images/none.gdi",           /* no such file */
        "images",                    /* a folder without disc.toc */
    };
    for (size_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        if (kr_disc_open(wrong[i])) {
            fprintf(stderr, "%s was taken for a disc\n", wrong[i]);
            assert(0);
        }
        check_tracks(wrong[i]);
    }
    /* Two tracks in one file: each ends where the next begins. */
    assert(kr_disc_open("images/shared.gdi"));
    check_tracks("shared");
    check_contents("shared");
    assert(kr_disc_open("images/disc.chd"));
    check_contents("CHD again");
    puts("Disc image tests passed");
    return 0;
}
