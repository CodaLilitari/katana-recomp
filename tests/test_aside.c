/* What native code does aside leaves nothing behind (kr_state_aside in kr_state.h), and a picture drawn there reaches the window
 * and nobody else (kr_picture_aside in kr_picture.h). No game, no disc and no window.
 * Built as a native program: -DKR_STANDALONE -DKR_FRAME_CLOCK, with runtime/src/kr_{core,disc,voice,mixer,maple,state,stack,
 * picture}.c and runtime/standalone.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_console.h"
#include "kr/kr_maple.h"
#include "kr/kr_mixer.h"
#include "kr/kr_native.h"
#include "kr/kr_picture.h"
#include "kr/kr_port.h"
#include "kr/kr_state.h"
#include "kr/kr_voice.h"
#include "kr_host.h"

#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

void kr_runtime_init(void);
uint8_t *kr_vram_ptr(void);
uint32_t *kr_holly_ptr(uint32_t phys);

const uint8_t kr_boot_sha256[32] = {0};
const uint32_t kr_boot_bytes = 32, kr_boot_base = 0x8c001234u;
int kr_native_can_resume(const kr_ctx *c) { return c->resume == 42; }
void kr_native_resume(kr_ctx *c, uint32_t checkpoint) { (void)c; (void)checkpoint; }
void sample_callback(kr_ctx *c) { (void)c; }

#define ALL (KR_STATE_GAME | KR_STATE_HOST)
#define SCRATCH   0x8C100000u               /* pages that the checks write to */
#define BLANKS    0x8C200000u               /* uint32_t: counted by the game's own routine */
#define PICTURES  0x8C200004u               /* uint32_t: pictures drawn */
#define REGISTERS 0x005F8000u

static kr_ctx game;
static const uint32_t colours[1024];

static uint32_t random_word(void) {
    static uint32_t seed = 0x6B617461u;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void fill(void) {
    for (uint32_t i = 0; i < 16u << 20; i += 4) kr_write32(&game, 0x8C000000u + i, random_word());
    uint32_t words[64];
    for (uint32_t at = 0; at < 8u << 20; at += sizeof words) {
        for (unsigned i = 0; i < 64; i++) words[i] = random_word();
        kr_vram_put(at, words, 64);
    }
    for (uint32_t at = 0; at < KR_SOUND_MEMORY; at += 4) {
        uint32_t w = random_word();
        memcpy(kr_voice_edit(at, 4), &w, 4);
    }
    *EDIT(uint32_t, BLANKS) = *EDIT(uint32_t, PICTURES) = 0;
}

/* ---- the memories, and everything else that is a part of the state ------------------------------------------------- */

static struct { uint8_t bytes[300]; size_t size; unsigned kept, back, dropped; } grows = {.size = 100};
static size_t grows_size(void *user) { (void)user; return grows.size; }
static void grows_save(void *user, uint8_t *out) { (void)user; memcpy(out, grows.bytes, grows.size); }
static int grows_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    if (size > sizeof grows.bytes) return 0;
    if (apply) memcpy(grows.bytes, in, grows.size = size);
    return 1;
}

static uint32_t kept_word = 7;
static size_t word_size(void *user) { (void)user; return 4; }
static void word_save(void *user, uint8_t *out) { (void)user; memcpy(out, &kept_word, 4); }
static int word_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    (void)in;
    (void)apply;
    return size == 4;                       /* it is not used where there is something to keep it by */
}
static void word_keep(void *user, uint8_t *out) { grows.kept++; word_save(user, out); }
static void word_back(void *user, const uint8_t *in) { (void)user; grows.back++; memcpy(&kept_word, in, 4); }
static void word_drop(void *user, const uint8_t *in) { (void)user; (void)in; grows.dropped++; }

static uint32_t left_alone, only_rewound, only_rewound_by_code;
static size_t code_size(void *user) { (void)user; return 4; }
static void code_save(void *user, uint8_t *out) { memcpy(out, user, 4); }
static int code_load(void *user, const uint8_t *in, size_t size, int apply) {
    if (apply && size == 4) memcpy(user, in, 4);
    return 1;
}

static unsigned written;                    /* how often write_all has run */
static void write_all(kr_ctx *c, void *user) {
    CHECK(kr_aside && user == &written);
    written++;
    kr_write8(c, SCRATCH + 1u, 0x11);
    kr_write16(c, 0xAC000000u + (SCRATCH & 0xFFFFFFu) + 0x1002u, 0x2222);       /* past the cache */
    kr_write32(c, 0x0C000000u + (SCRATCH & 0xFFFFFFu) + 0x2004u, 0x33333333u);  /* and its physical address */
    uint32_t *over = kr_port_edit(SCRATCH + 0x3FFCu, 8);                        /* from one page into the next */
    over[0] = 0x44444444u;
    over[1] = 0x55555555u;
    kr_ram_written(SCRATCH + 0x5FF0u, 0x1020);                                  /* as the disc does it: over three pages */
    memset(kr_ram + (SCRATCH & 0xFFFFFFu) + 0x5FF0u, 0x66, 0x1020);
    CHECK(kr_read8(c, SCRATCH + 1u) == 0x11 && kr_read16(c, SCRATCH + 0x1002u) == 0x2222);
    CHECK(kr_read32(c, SCRATCH + 0x2004u) == 0x33333333u && kr_read32(c, SCRATCH + 0x4000u) == 0x55555555u);
    kr_write32(c, SCRATCH + 0x2004u, 0x77777777u);                              /* once more: it is kept as it was at first */

    kr_write32(c, 0x7C001010u, 0x88888888u);                                    /* the operand cache */
    CHECK(kr_read32(c, 0x7C001010u) == 0x88888888u);
    kr_write32(c, 0xE0000004u, 0x99999999u);                                    /* a store queue, sent to main memory */
    kr_write32(c, 0xFF000038u, 0x0C);
    kr_pref(c, 0xE0000000u + (SCRATCH & 0x3FFFFFFu) + 0x8000u);
    CHECK(kr_read32(c, SCRATCH + 0x8004u) == 0x99999999u);

    const uint32_t words[4] = {1, 2, 3, 4};
    kr_vram_put(0x3FFFF8u, words, 4);
    kr_vram_move(0x500000u, 0x3FFFF8u, 16);
    kr_write32(c, 0xA5700000u, 5);                                              /* the 32-bit path */
    CHECK(kr_read32(c, 0xA5700000u) == 5 && kr_read32(c, 0xA4500004u) == 2);
    memset(kr_voice_edit(0x1FF0, 32), 0xAA, 32);
    kr_write32(c, 0xA0810000u, 6);
    CHECK(kr_read32(c, 0xA0810000u) == 6);
    kr_write32(c, 0xA0000000u + REGISTERS + 0xB0u, 0xABCDEFu);
    CHECK(*kr_holly_ptr(REGISTERS + 0xB0u) == 0xABCDEFu);

    kr_voice_open(3, 0x8000, 512, KR_MIXER_PCM16, 0, 0);
    kr_voice_start(3, 1, 0, 0);
    kr_voice_stop(5);
    grows.size = 300;
    memset(grows.bytes, 9, sizeof grows.bytes);
    kept_word = 8;
    only_rewound = 9;

    for (unsigned i = 0; i < 16; i++) c->r[i] ^= 0x5A5A5A5Au, c->fr[i] = ~c->fr[i], c->xf[i] = 0;
    c->pr = c->macl = c->mach = c->gbr = 1;
    kr_set_fpscr(c, 1);
    kr_set_sr(c, 0x400000F0u);
    CHECK(fegetround() == FE_TOWARDZERO);
    CHECK(!kr_state_aside(c, write_all, user));                                 /* nothing aside of something aside */
}

static void check_memories(void) {
    kr_state_part("grows", &(kr_state_code){grows_size, grows_save, grows_load, NULL}, KR_STATE_GAME);
    kr_state_part("kept-word", &(kr_state_code){word_size, word_save, word_load, NULL}, KR_STATE_GAME);
    kr_state_part_keep("kept-word", &(kr_state_keep){4, word_keep, word_back, word_drop});
    kr_state_block("left-alone", &left_alone, sizeof left_alone, KR_STATE_GAME | KR_STATE_NOT_ASIDE);
    kr_state_block("only-rewound", &only_rewound, sizeof only_rewound, KR_STATE_HOST | KR_STATE_REWIND_ONLY);
    kr_state_part("rewound-by-code", &(kr_state_code){code_size, code_save, code_load, &only_rewound_by_code},
                  KR_STATE_HOST | KR_STATE_REWIND_ONLY);
    fill();
    for (unsigned i = 0; i < 16; i++) game.r[i] = random_word(), game.fr[i] = random_word(), game.xf[i] = random_word();
    kr_write32(&game, 0xFF00001Cu, 0x21);                                       /* half of the operand cache is memory */
    kr_write32(&game, 0x7C001010u, 0x12345678u);
    kr_write32(&game, 0xE0000004u, 0x23456789u);
    kr_voice_open(5, 0x4000, 4096, KR_MIXER_PCM16, 0, 0);
    kr_voice_start(5, 1, 0, 0);
    game.resume = 42;

    /* Whether a page was written stays as it was, too: what the next checkpoint finds is right, and it does not look at more. */
    CHECK(kr_state_ring(4));
    kr_state_verify_pages(1);
    CHECK(kr_state_checkpoint(&game, 1));
    kr_write32(&game, SCRATCH + 0x3000u, 1);                                    /* one that write_all writes as well */
    kr_write32(&game, SCRATCH + 0x9000u, 2);                                    /* and one that it does not */
    uint8_t *ram = malloc(16u << 20), *vram = malloc(8u << 20);
    uint8_t pages[sizeof kr_ram_pages];
    CHECK(ram && vram);
    memcpy(ram, kr_ram, 16u << 20);
    memcpy(vram, kr_vram_ptr(), 8u << 20);
    memcpy(pages, kr_ram_pages, sizeof pages);
    kr_ctx context = game;
    uint64_t before = kr_state_hash(&game, ALL);

    CHECK(kr_state_aside(&game, write_all, &written) && written == 1);
    CHECK(kr_state_aside(&game, write_all, &written) && written == 2);
    CHECK(!kr_aside && !memcmp(&context, &game, sizeof game) && fegetround() == FE_TONEAREST);
    CHECK(!memcmp(ram, kr_ram, 16u << 20) && !memcmp(vram, kr_vram_ptr(), 8u << 20));
    CHECK(!memcmp(pages, kr_ram_pages, sizeof pages));
    CHECK(grows.size == 100 && !grows.bytes[0] && kept_word == 7 && !only_rewound);
    CHECK(grows.kept == 3 && grows.back == 2 && grows.dropped == 2);            /* one more is the checkpoint's */
    CHECK(kr_state_hash(&game, ALL) == before && !kr_state_unmarked());

    CHECK(kr_state_checkpoint(&game, 2) && !kr_state_unmarked());
    kr_write32(&game, SCRATCH + 0xA000u, 3);
    CHECK(kr_state_aside(&game, write_all, &written));
    CHECK(kr_state_rewind(&game, 2) && kr_state_hash(&game, ALL) == before);
    CHECK(kr_state_rewind(&game, 1) && kr_read32(&game, SCRATCH + 0x9000u) != 2);
    CHECK(kr_state_ring(0));
    free(ram);
    free(vram);
}

/* The check of it finds what is not put back. */
static void change_what_is_left_alone(kr_ctx *c, void *user) { (void)c; (void)user; left_alone++; }
static void change_what_is_rewound(kr_ctx *c, void *user) { (void)c; (void)user; only_rewound_by_code++; }
static void write_behind_its_back(kr_ctx *c, void *user) { (void)c; (void)user; kr_ram[0x123456] ^= 1; }
static void check_the_check(void) {
    fprintf(stderr, "(Three changes that are not put back follow, on purpose.)\n");
    CHECK(kr_state_aside(&game, change_what_is_left_alone, NULL) && left_alone == 1 && kr_state_unmarked() == 1);
    CHECK(kr_state_aside(&game, change_what_is_rewound, NULL) && only_rewound_by_code == 1 && kr_state_unmarked() == 2);
    CHECK(kr_state_aside(&game, write_behind_its_back, NULL) && kr_state_unmarked() == 3);
    kr_state_verify_pages(0);
    CHECK(kr_state_aside(&game, change_what_is_left_alone, NULL) && left_alone == 2 && kr_state_unmarked() == 3);
}

/* ---- time ------------------------------------------------------------------------------------------------------------- */

/* The game's own routine for what happens by itself */
static void told(kr_ctx *c, unsigned what) {
    (void)c;
    if (what & KR_AT_BLANK) ++*EDIT(uint32_t, BLANKS);
    if (what & KR_PICTURE_DRAWN) ++*EDIT(uint32_t, PICTURES);
}
static void wait_for_blank(kr_ctx *c) {
    for (uint32_t before = *VIEW(uint32_t, BLANKS); *VIEW(uint32_t, BLANKS) == before;) IDLE(8);
}

static unsigned shown, safe_points, saved;
static void vblank(kr_ctx *c) { (void)c; CHECK(!kr_aside); shown++; }
static void at_safe_point(kr_ctx *c, void *user) { (void)c; (void)user; CHECK(!kr_aside); safe_points++; }
static void save(kr_ctx *c) { (void)c; CHECK(!kr_aside); saved++; }

static int16_t heard[2][2 * 44100];
static size_t heard_count;
static unsigned hearing;
static void sink(const int16_t *frames, unsigned count, void *user) {
    (void)user;
    CHECK(!kr_aside && heard_count + 2u * count <= 2u * 44100u);
    memcpy(heard[hearing] + heard_count, frames, count * 4u);
    heard_count += 2u * count;
}

static void wait_aside(kr_ctx *c, void *user) {
    uint32_t blanks = *VIEW(uint32_t, BLANKS), pictures = *VIEW(uint32_t, PICTURES);
    uint64_t began = kr_cycles;
    kr_voice_stop(5);                               /* Nobody hears this, */
    memset(kr_voice_edit(0x4000, 4096), 0, 4096);
    kr_picture_draw(1, &(kr_picture_look){.fog = colours, .palette = colours});     /* and nobody sees this, but it takes its time. */
    for (int i = 0; i < 3; i++) wait_for_blank(c);
    CAN_SAVE(42);                                   /* There is none here. */
    CHECK(*VIEW(uint32_t, BLANKS) == blanks + 3u && *VIEW(uint32_t, PICTURES) == pictures + 1u);
    CHECK(kr_cycles - began > 2u * KR_FRAME_CYCLES);
    ++*(unsigned *)user;
}

/* The game itself: a second, with a sound that changes, and in every frame something aside or not */
static unsigned waited;
static void second(kr_ctx *c, int also_aside) {
    kr_voice_open(5, 0x4000, 4096, KR_MIXER_PCM16, -1, 100);
    kr_voice_start(5, 1, 0, 0);
    for (unsigned i = 0; i < 60; i++) {
        if (also_aside) {
            kr_port_saver = save;                   /* A snapshot is waited for. */
            CHECK(kr_state_aside(c, wait_aside, &waited) && kr_port_saver == save);
            kr_port_saver = NULL;
        }
        if (i % 7u == 0) kr_voice_pitch(5, -1, 100u + i);
        if (i == 30) kr_voice_side(5, 3);
        wait_for_blank(c);
    }
    kr_voice_close(5);
}

static void check_time(void) {
    static const kr_host window = {.vblank = vblank};
    kr_host_attach(&window);
    kr_safe_points(at_safe_point, NULL);
    kr_mixer_set_sink(sink, NULL);
    for (uint32_t i = 0; i < 2048; i++) kr_write16(&game, 0xA0804000u + 2u * i, (uint16_t)(20000.0f * kr_turn_sine(i * 512u)));
    CHECK(kr_state_ring(2) && kr_state_checkpoint(&game, 1));
    uint64_t began = kr_cycles;
    second(&game, 0);
    kr_mixer_render(kr_audio_tick());
    unsigned frames = shown, stops = safe_points;
    size_t samples = heard_count;
    uint64_t ended = kr_cycles, print = kr_state_hash(&game, ALL);
    CHECK(frames == 60 && stops == 60 && ended > began && samples > 2u * 43000u);

    CHECK(kr_state_rewind(&game, 1) && kr_cycles == began);
    hearing = 1;
    heard_count = shown = safe_points = 0;
    second(&game, 1);
    kr_mixer_render(kr_audio_tick());
    CHECK(waited == 60 && shown == frames && safe_points == stops && !saved);
    CHECK(kr_cycles == ended && kr_state_hash(&game, ALL) == print);
    CHECK(heard_count == samples && !memcmp(heard[0], heard[1], samples * 2u));
    kr_mixer_set_sink(NULL, NULL);
    kr_safe_points(NULL, NULL);
    CHECK(kr_state_ring(0));
}

/* ---- pages that a routine has been given ------------------------------------------------------------------------------- */

static int is_held(uint32_t address) {
    const kr_port_holder *h = &kr_port_held[(address & 0xFFFFFFu) >> 12];
    return h->entry && h->depth < kr_port_depth && kr_port_running[h->depth] == h->entry;
}
static void takes_pages(kr_ctx *c, void *user) {
    (void)c;
    (void)user;
    *EDIT(uint32_t, SCRATCH) = 1;                   /* the other one's */
    *EDIT(uint32_t, SCRATCH + 0x1000u) = 2;         /* and one of its own, */
    LET_GO();                                       /* which does not let go of the other one's */
}
PORT(8c300000) {
    ENTER(0x8c300000u);
    uint32_t *mine = EDIT(uint32_t, SCRATCH);
    unsigned depth = kr_port_depth;
    CHECK(kr_state_aside(c, takes_pages, NULL));
    CHECK(kr_port_depth == depth && is_held(SCRATCH) && !is_held(SCRATCH + 0x1000u));
    *mine = 3;
}

/* ---- a memory unit ------------------------------------------------------------------------------------------------------- */

#define UNIT "aside-unit.bin"
static uint8_t unit_file(long at) {
    FILE *f = fopen(UNIT, "rb");
    CHECK(f && !fseek(f, at, SEEK_SET));
    int byte = fgetc(f);
    fclose(f);
    CHECK(byte != EOF);
    return (uint8_t)byte;
}
static void write_to_unit(kr_ctx *c, void *user) {
    (void)c;
    uint8_t *aside = kr_maple_memory_image(0, 1), was = *(const uint8_t *)user;
    CHECK(aside && aside == kr_maple_memory_image(0, 1) && aside[513] == was);  /* each time as the unit is */
    aside[513] ^= 0xFF;
    CHECK(kr_maple_memory_store(0, 1, 1) == 0 && kr_maple_memory_store(0, 2, 1) == -1);
    CHECK(kr_maple_memory_image(0, 1)[513] == (uint8_t)~was && !kr_maple_memory_image(0, 2));
}
static void check_unit(void) {
    CHECK(kr_maple_memory(0, 1, UNIT) == 0);
    uint8_t *unit = kr_maple_memory_image(0, 1);
    CHECK(unit);
    for (int i = 0; i < 3; i++) {
        uint8_t was = unit[513], stored = unit_file(514);
        unit[514]++;                                /* not in the file yet, and nothing that is done aside puts it there */
        CHECK(kr_state_aside(&game, write_to_unit, &was));
        CHECK(kr_maple_memory_image(0, 1) == unit && unit[513] == was && unit_file(513) == was && unit_file(514) == stored);
        unit[513] = (uint8_t)(was + 1);             /* and now for good */
        CHECK(kr_maple_memory_store(0, 1, 1) == 0 && unit_file(513) == (uint8_t)(was + 1));
    }
}

/* ---- pictures -------------------------------------------------------------------------------------------------------------- */

static struct {
    unsigned passes, parameters, renders, registers;        /* what came while nothing was done aside, */
    unsigned aside_passes, aside_parameters;                /* and while something was */
    unsigned begins, ends, keeps, differs, left_out;
    uint32_t kept, a_colour;
    int wanted;
} came;
static void render(int incomplete) { CHECK(!kr_aside && !incomplete); came.renders++; }
static void pvr_write(uint32_t address, uint32_t value) { (void)address; (void)value; CHECK(!kr_aside); came.registers++; }
static void picture_pass(int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted) {
    CHECK(!continuation && key == 2 && columns == 20 && rows == 15 && presorted);
    if (kr_aside) came.aside_passes++;
    else came.passes++;
}
static void ta_parameter(const uint32_t *data, unsigned count, unsigned list) {
    CHECK(data && count == 8 && list == 0);
    if (kr_aside) came.aside_parameters++;
    else came.parameters++;
}
static unsigned beside(unsigned width, unsigned height) { return width == 640 && height == 480 ? 107 : 0; }
static int picture_aside(int begins) {
    CHECK(!kr_aside);
    if (!begins) {
        came.ends++;
        return 0;
    }
    came.begins++;
    return came.wanted;
}

static void picture_differs(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom) {
    CHECK(kr_aside && left == 1 && top == 2 && right == 638 && bottom == 477);
    came.differs++;
    came.a_colour = palette[1023];
}
static void picture_leave_out(void) { CHECK(kr_aside); came.left_out++; }
static void picture_keep(uint32_t to) { CHECK(!kr_aside); came.keeps++; came.kept = to; }
static int picture_is_kept(void) { return came.keeps == 1; }

static void draw(kr_ctx *c, void *user) {
    static const uint32_t header[8] = {0x80800000u}, vertex[8] = {0xF0000000u}, end[8];
    (void)user;
    if (kr_aside) kr_picture_keep(0x300000);        /* Nobody else has seen that one. */
    kr_picture_pass(2, 1, 20, 15, 1);
    kr_picture_send(c, header, 1);
    for (unsigned i = 0; i < (kr_aside ? 5u : 3u); i++) kr_picture_send(c, vertex, 1);
    kr_picture_send(c, end, 1);
    static const uint32_t others[1024] = {[1023] = 77};
    kr_picture_differs(others, 1, 2, 638, 477);     /* neither of them counts for the game's own */
    kr_picture_leave_out();
    const uint32_t plane[15] = {kr_aside ? 1u : 2u};
    kr_picture_draw(2, &(kr_picture_look){.to = 0x200000, .fog_colour = kr_aside ? 1 : 2, .fog = colours, .palette = colours,
                                          .plane_at = 0x10000, .plane_words = 15, .plane = plane});
}

static void check_pictures(void) {
    static const kr_host window = {.render = render, .pvr_write = pvr_write, .picture_pass = picture_pass,
                                   .ta_parameter = ta_parameter, .beside = beside, .picture_aside = picture_aside,
                                   .picture_differs = picture_differs, .picture_leave_out = picture_leave_out,
                                   .picture_keep = picture_keep, .picture_is_kept = picture_is_kept};
    kr_host_attach(NULL);
    kr_picture_keep(0x200000);
    CHECK(!kr_picture_is_kept());
    CHECK(kr_picture_beside(640, 480) == 0 && !kr_picture_aside(&game, draw, NULL));        /* nobody is there */
    kr_host_attach(&window);
    CHECK(kr_picture_beside(640, 480) == 107 && kr_picture_beside(320, 240) == 0);
    CHECK(!kr_picture_aside(&game, draw, NULL) && came.begins == 1 && !came.ends && !came.aside_passes);

    draw(&game, NULL);
    CHECK(came.passes == 1 && came.parameters == 5 && came.renders == 1 && !kr_picture_is_kept());
    CHECK(!came.differs && !came.left_out);
    kr_picture_keep(0xA5200000u);                   /* where the CPU has it */
    CHECK(came.kept == 0x200000 && kr_picture_is_kept());
    unsigned registers = came.registers;
    CHECK(registers && *kr_holly_ptr(REGISTERS + 0xB0u) == 2);
    uint64_t print = kr_state_hash(&game, ALL);
    came.wanted = 1;
    CHECK(kr_picture_aside(&game, draw, NULL) && came.begins == 2 && came.ends == 1);
    CHECK(came.aside_passes == 1 && came.aside_parameters == 7);
    CHECK(came.differs == 1 && came.a_colour == 77 && came.left_out == 1);
    CHECK(came.passes == 1 && came.parameters == 5 && came.renders == 1 && came.registers == registers);
    CHECK(kr_state_hash(&game, ALL) == print && *kr_holly_ptr(REGISTERS + 0xB0u) == 2);
    CHECK(came.kept == 0x200000 && kr_picture_is_kept());
    kr_host_attach(NULL);
}

int main(void) {
    kr_events_to(told, 0);                          /* before the runtime begins, as a program does */
    kr_runtime_init();
    kr_call_depth = 1;                              /* as if kr_run had called it */
    check_memories();
    check_the_check();
    check_time();
    port_8c300000(&game);
    CHECK(kr_read32(&game, SCRATCH) == 3);
    check_unit();
    check_pictures();
    printf("Aside: nothing is left of it\n");
    return 0;
}
