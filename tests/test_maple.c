/* Focused Maple controller tests; link with runtime/src/kr_maple.c. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "kr/kr_maple.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DESC 0x8C000100u
#define RECV 0x8C000400u
#define FRAME_CYCLES (200000000ull / 60u)

enum {
    PORT_A = 0x20u,
    CONTROLLER = 0x01000000u,
    START = 0x0008u
};

/* Synthetic guest RAM; unused non-RAM accesses are stubbed for linking. */
static uint8_t ram[64u << 10];
uint8_t *kr_ram = ram;
uint64_t kr_cycles;

uint8_t kr_read8_slow(kr_ctx *c, uint32_t a) {
    (void)c; (void)a; assert(0 && "unexpected slow read8"); return 0;
}
uint16_t kr_read16_slow(kr_ctx *c, uint32_t a) {
    (void)c; (void)a; assert(0 && "unexpected slow read16"); return 0;
}
uint32_t kr_read32_slow(kr_ctx *c, uint32_t a) {
    (void)c; (void)a; assert(0 && "unexpected slow read32"); return 0;
}
void kr_write8_slow(kr_ctx *c, uint32_t a, uint8_t v) {
    (void)c; (void)a; (void)v; assert(0 && "unexpected slow write8");
}
void kr_write16_slow(kr_ctx *c, uint32_t a, uint16_t v) {
    (void)c; (void)a; (void)v; assert(0 && "unexpected slow write16");
}
void kr_write32_slow(kr_ctx *c, uint32_t a, uint32_t v) {
    (void)c; (void)a; (void)v; assert(0 && "unexpected slow write32");
}

static void set_environment(const char *name, const char *value) {
#ifdef _WIN32
    int result = _putenv_s(name, value ? value : "");
#else
    int result = value ? setenv(name, value, 1) : unsetenv(name);
#endif
    assert(result == 0);
}

static void reset_input(const char *script, int start) {
    set_environment("KR_MAPLE_SCRIPT", script);
    set_environment("KR_MAPLE_START", start ? "1" : NULL);
    kr_cycles = 0;
    kr_maple_reset();
}

static uint32_t frame_word(uint32_t logical) {
    return logical >> 24 | (logical >> 8 & 0xFF00u) |
           (logical << 8 & 0xFF0000u) | logical << 24;
}

static uint32_t request(kr_ctx *c, uint32_t command, uint32_t recipient,
                        uint32_t sender, uint32_t function) {
    kr_write32(c, DESC + 4, RECV);
    uint32_t length = command == 0x09u ? 1u : 0u;
    kr_write32(c, DESC, 0x80000000u | length);
    uint32_t header = command << 24 | recipient << 16 | sender << 8 | length;
    kr_write32(c, DESC + 8, frame_word(header));
    kr_write32(c, DESC + 12, function);
    kr_write32(c, RECV, 0xA5A5A5A5u);
    kr_maple_frame(c, DESC);
    return kr_read32(c, RECV);
}

static void assert_text(kr_ctx *c, uint32_t address, size_t size, const char *text) {
    size_t n = strlen(text);
    assert(n <= size);
    for (size_t i = 0; i < size; i++) {
        uint8_t expected = i < n ? (uint8_t)text[i] : 0x20u;
        assert(kr_read8(c, address + (uint32_t)i) == expected);
    }
}

static void test_device_info(kr_ctx *c) {
    assert(request(c, 0x01, PORT_A, 0, 0) == frame_word(0x0500201Cu));
    assert(kr_read32(c, RECV + 4) == 0x01000000u);
    assert(kr_read32(c, RECV + 8) == 0xFE060F00u);
    assert(kr_read32(c, RECV + 12) == 0);
    assert(kr_read32(c, RECV + 16) == 0);
    assert(kr_read8(c, RECV + 20) == 0xFFu);
    assert(kr_read8(c, RECV + 21) == 0);
    assert_text(c, RECV + 22, 30, "Dreamcast Controller");
    assert_text(c, RECV + 52, 60, "katana-recomp generic controller");
    assert(kr_read8(c, RECV + 112) == 0);
    assert(kr_read8(c, RECV + 113) == 50);
    assert(kr_read8(c, RECV + 114) == 0);
    assert(kr_read8(c, RECV + 115) == 200);
}

static void test_extended_device_info(kr_ctx *c) {
    assert(request(c, 0x02, PORT_A, 0, 0) == frame_word(0x06002030u));
    assert(kr_read32(c, RECV + 4) == 0x01000000u);
    assert(kr_read32(c, RECV + 8) == 0xFE060F00u);
    assert_text(c, RECV + 116, 80, "Version 1.000, generic digital and analog controller");
}

static void test_scripted_start_is_one_poll(kr_ctx *c) {
    reset_input(NULL, 1);

    /* A missing function word must not borrow the next descriptor or consume Start.
     * Reject conflicting lengths and an oversized Get Condition as well. */
    static const uint32_t lengths[][2] = {{0, 0}, {0, 1}, {1, 0}, {2, 2}};
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        kr_write32(c, DESC, lengths[i][0]);
        kr_write32(c, DESC + 4, RECV);
        kr_write32(c, DESC + 8, frame_word(0x09200000u | lengths[i][1]));
        kr_write32(c, DESC + 12, CONTROLLER);
        kr_write32(c, RECV, 0);
        kr_write32(c, RECV + 4, 0xA5A5A5A5u);
        kr_maple_frame(c, DESC);
        assert(kr_read32(c, RECV) == 0xFFFFFFFFu);
        assert(kr_read32(c, RECV + 4) == 0xA5A5A5A5u);
    }

    assert(request(c, 0x09, PORT_A, 0, CONTROLLER) == frame_word(0x08002003u));
    assert(kr_read32(c, RECV + 4) == CONTROLLER);
    assert(kr_read32(c, RECV + 8) == 0x0000FFF7u);
    assert(kr_read32(c, RECV + 12) == 0x80808080u);

    assert(request(c, 0x09, PORT_A, 0, CONTROLLER) == frame_word(0x08002003u));
    assert(kr_read32(c, RECV + 8) == 0x0000FFFFu);
    assert(kr_read32(c, RECV + 12) == 0x80808080u);
    reset_input(NULL, 0);
}

static uint16_t pressed_at(kr_ctx *c, uint64_t cycles) {
    kr_cycles = cycles;
    assert(request(c, 0x09, PORT_A, 0, CONTROLLER) == frame_word(0x08002003u));
    return (uint16_t)~kr_read32(c, RECV + 8);
}

/* The stick and triggers: from the host, and from a script change that names them. */
static void test_analog(kr_ctx *c) {
    reset_input(NULL, 0);
    kr_maple_set_analog(0x10, 0xF0, 0x33, 0xCC);                  /* X, Y, left trigger, right trigger */
    assert(pressed_at(c, 0) == 0);
    assert(kr_read32(c, RECV + 8) == 0x33CCFFFFu);                /* buttons, then right, then left */
    assert(kr_read32(c, RECV + 12) == 0x8080F010u);               /* X, Y, and the second stick at rest */
    reset_input("2:0010:ff80a055,4:0000,6:0004:00000000", 0);
    assert(pressed_at(c, 0) == 0 && kr_read32(c, RECV + 8) == 0x0000FFFFu);   /* a reset centres and releases */
    kr_maple_set_analog(0x10, 0xF0, 0x33, 0xCC);
    assert(pressed_at(c, FRAME_CYCLES) == 0);
    assert(kr_read32(c, RECV + 8) == 0x33CCFFFFu);                /* the host's, until a change names them */
    assert(pressed_at(c, 2 * FRAME_CYCLES) == 0x0010u);
    assert(kr_read32(c, RECV + 8) == 0xA055FFEFu && kr_read32(c, RECV + 12) == 0x808080FFu);
    assert(pressed_at(c, 4 * FRAME_CYCLES) == 0);                 /* a change that does not name them: the host's */
    assert(kr_read32(c, RECV + 8) == 0x33CCFFFFu && kr_read32(c, RECV + 12) == 0x8080F010u);
    assert(pressed_at(c, 6 * FRAME_CYCLES) == 0x0004u);           /* all zero is a setting too */
    assert(kr_read32(c, RECV + 8) == 0x0000FFFBu && kr_read32(c, RECV + 12) == 0x80800000u);
    kr_maple_set_analog(0x80, 0x80, 0, 0);
    static const char *const bad[] = {"1:8:", "1:8:8080", "1:8:808000000", "1:8:8080g000", "1:8:80800000:1", "1::80800000"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        reset_input(bad[i], 0);
        assert(pressed_at(c, UINT64_MAX) == 0);
    }
    reset_input(NULL, 0);
}

/* Must run before the first runtime reset. */
static void test_standalone_input(kr_ctx *c) {
    set_environment("KR_MAPLE_SCRIPT", "0:2");
    set_environment("KR_MAPLE_START", "1");
    kr_maple_set_buttons(0x0040u);
    assert(pressed_at(c, 0) == 0x004Au);
    assert(pressed_at(c, 0) == 0x0042u);
}

static void test_script_transitions(kr_ctx *c) {
    reset_input("90:0008,96:0000,300:0008,306:0000", 0);
    assert(pressed_at(c, 90 * FRAME_CYCLES - 1) == 0);
    assert(pressed_at(c, 90 * FRAME_CYCLES) == START);
    assert(pressed_at(c, 90 * FRAME_CYCLES) == START);
    assert(pressed_at(c, 96 * FRAME_CYCLES - 1) == START);
    assert(pressed_at(c, 96 * FRAME_CYCLES) == 0);
    assert(pressed_at(c, 305 * FRAME_CYCLES) == START);
    assert(pressed_at(c, 306 * FRAME_CYCLES) == 0);

    /* Missed polls do not queue stale presses. The last mask holds indefinitely. */
    reset_input("1:8,2:0,4:aBcD", 0);
    assert(pressed_at(c, 3 * FRAME_CYCLES) == 0);
    assert(pressed_at(c, UINT64_MAX) == 0xABCDu);
    assert(pressed_at(c, FRAME_CYCLES) == START);
}

#ifdef KR_TRACE
static void reach(uint64_t frame) {
    kr_cycles = frame * FRAME_CYCLES + 7;
    kr_maple_reached();
}

/* A part of a script that waits for the game to enter a function. */
static void test_script_waits(kr_ctx *c) {
    reset_input("5:0008,7:0000,@8c001000,3:0004,6:0000,@8C002000,@8c001000,0:0040", 0);
    assert(kr_maple_wait == 0x8C001000u);
    assert(pressed_at(c, 6 * FRAME_CYCLES) == START);
    assert(pressed_at(c, 100 * FRAME_CYCLES) == 0);              /* the second part has not begun */
    reach(50);
    assert(kr_maple_wait == 0x8C002000u);
    assert(pressed_at(c, 52 * FRAME_CYCLES) == 0);
    assert(pressed_at(c, 53 * FRAME_CYCLES) == 0x0004u);
    assert(pressed_at(c, 56 * FRAME_CYCLES - 1) == 0x0004u);
    assert(pressed_at(c, 56 * FRAME_CYCLES) == 0);
    assert(pressed_at(c, 5 * FRAME_CYCLES) == START);            /* the first part still holds at its own times */
    reach(60);                                                   /* a part with no changes only counts an entry */
    assert(kr_maple_wait == 0x8C001000u && pressed_at(c, 61 * FRAME_CYCLES) == 0);
    reach(70);                                                   /* the same function again, a later entry */
    assert(kr_maple_wait == 0);
    assert(pressed_at(c, 70 * FRAME_CYCLES - 1) == 0 && pressed_at(c, 70 * FRAME_CYCLES) == 0x0040u);
    reach(80);                                                   /* nothing more to wait for */
    assert(pressed_at(c, 90 * FRAME_CYCLES) == 0x0040u);

    /* Parts may overlap. Each change happens at its own time and sets the whole mask. */
    reset_input("@1,10:0008,20:0000,@2,5:0004,30:0000", 0);
    assert(kr_maple_wait == 1 && pressed_at(c, 15 * FRAME_CYCLES) == 0);
    reach(0);
    reach(12);
    assert(pressed_at(c, 16 * FRAME_CYCLES) == START);
    assert(pressed_at(c, 17 * FRAME_CYCLES) == 0x0004u && pressed_at(c, 19 * FRAME_CYCLES) == 0x0004u);
    assert(pressed_at(c, 20 * FRAME_CYCLES) == 0);
    /* Of two changes on one frame the later in the script holds. */
    reset_input("3:0001,@1,0:0002", 0);
    assert(pressed_at(c, 3 * FRAME_CYCLES) == 0x0001u);
    reach(3);
    assert(pressed_at(c, 3 * FRAME_CYCLES) == 0x0002u);
    /* A reset starts the waiting again. */
    reset_input("@8c001000,1:8", 0);
    reach(4);
    assert(kr_maple_wait == 0 && pressed_at(c, 5 * FRAME_CYCLES) == START);
    reset_input("@8c001000,1:8", 0);
    assert(kr_maple_wait == 0x8C001000u && pressed_at(c, 5 * FRAME_CYCLES) == 0);
    /* A script with a fault anywhere is ignored whole. */
    reset_input("1:8,@0", 0);
    assert(pressed_at(c, FRAME_CYCLES) == 0);
    reset_input("1:8,@", 0);
    assert(pressed_at(c, FRAME_CYCLES) == 0);

    static const char *const bad[] = {"@", "@,1:8", "@g1,1:8", "@123456789,1:8", "@0,1:8", "@1,", "@1,,2:0", "1:8,@1,"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        reset_input(bad[i], 0);
        assert(kr_maple_wait == 0 && pressed_at(c, UINT64_MAX) == 0);
    }
    char many[1024];
    size_t used = 0;
    for (unsigned i = 0; i < 65; i++) {
        used += (size_t)snprintf(many + used, sizeof many - used, "%s@%x", i ? "," : "", i + 1);
        if (i == 63) {
            reset_input(many, 0);
            assert(kr_maple_wait == 1);
        }
    }
    reset_input(many, 0);
    assert(kr_maple_wait == 0);
    reset_input(NULL, 0);
}
#endif

static void test_script_and_host_reset(kr_ctx *c) {
    reset_input("0:0004,1:0", 1);
    kr_maple_set_buttons(0x0010u);
    assert(pressed_at(c, 0) == 0x001Cu);
    /* Guest Reset is a controller command, not runtime reinitialization. */
    assert(request(c, 0x03, PORT_A, 0, 0) == frame_word(0x07002000u));
    assert(pressed_at(c, 0) == 0x0014u);
    assert(pressed_at(c, FRAME_CYCLES) == 0x0010u);

    /* Reinitializing clears host state, reloads the script and re-arms Start. */
    set_environment("KR_MAPLE_SCRIPT", "0:2");
    assert(pressed_at(c, FRAME_CYCLES) == 0x0010u);
    kr_maple_reset();
    assert(pressed_at(c, 0) == 0x000Au);
    assert(pressed_at(c, 0) == 0x0002u);
    reset_input(NULL, 0);
    assert(pressed_at(c, 0) == 0);
}

static void test_invalid_scripts(kr_ctx *c) {
    static const char *const bad[] = {
        ":1", "-1:2", " 0:1", "0:1,", "0:1,,2:4", "0:1,2:", "0:1,2x4",
        "0:1,2:0x8", "0:1,2:8z", "0:1,2:10000", "0:1,0:2", "0:1,3:2,2:0",
        "0:1,18446744073709551616:2", "0:1,5534023775516:2"
    };
    /* Last reachable virtual frame, floor(UINT64_MAX / FRAME_CYCLES). */
    reset_input("0:FFFF,5534023775515:0001", 0);
    assert(pressed_at(c, 0) == 0xFFFFu);
    assert(pressed_at(c, UINT64_MAX) == 1);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        reset_input(bad[i], 1);
        kr_maple_set_buttons(0x0040u);
        assert(pressed_at(c, 0) == (0x0040u | START));
        assert(pressed_at(c, UINT64_MAX) == 0x0040u);
    }

    char many[8192];
    size_t used = 0;
    for (unsigned i = 0; i <= 1024; i++) {
        int n = snprintf(many + used, sizeof many - used, "%s%u:1", i ? "," : "", i);
        assert(n > 0 && (size_t)n < sizeof many - used);
        used += (size_t)n;
        if (i == 1023) {
            reset_input(many, 0);
            assert(pressed_at(c, 0) == 1);
        }
    }
    reset_input(many, 0);
    assert(pressed_at(c, 0) == 0);
    reset_input(NULL, 0);
}

static void test_host_buttons(kr_ctx *c) {
    kr_maple_set_buttons(0);
    assert(request(c, 0x09, PORT_A, 0, CONTROLLER) == frame_word(0x08002003u));
    assert(kr_read32(c, RECV + 4) == CONTROLLER);
    assert(kr_read32(c, RECV + 8) == 0x0000FFFFu);
    assert(kr_read32(c, RECV + 12) == 0x80808080u);

    kr_maple_set_buttons(START);
    assert(request(c, 0x09, PORT_A, 0, CONTROLLER) == frame_word(0x08002003u));
    assert(kr_read32(c, RECV + 8) == 0x0000FFF7u);
    assert(kr_read32(c, RECV + 12) == 0x80808080u);

    kr_maple_set_buttons(0);
    assert(request(c, 0x09, PORT_A, 0, CONTROLLER) == frame_word(0x08002003u));
    assert(kr_read32(c, RECV + 8) == 0x0000FFFFu);
}

static void test_no_response_and_errors(kr_ctx *c) {
    assert(request(c, 0x01, 0x60, 0, 0) == 0xFFFFFFFFu);
    assert(request(c, 0x01, 0x01, 0, 0) == 0xFFFFFFFFu);
    assert(request(c, 0x7F, PORT_A, 0, 0) == frame_word(0xFD002000u));
    assert(request(c, 0x09, PORT_A, 0, 0x02000000u) == frame_word(0xFE002000u));
    assert(request(c, 0x03, PORT_A, 0, 0) == frame_word(0x07002000u));
    assert(request(c, 0x04, PORT_A, 0, 0) == frame_word(0x07002000u));
}

static void test_response_recipient(kr_ctx *c) {
    assert(request(c, 0x01, PORT_A, 0x40, 0) == frame_word(0x0540201Cu));
}

static void test_observed_dma_byte_order(kr_ctx *c) {
    /* Captured from the real DMA presence sequence: cmd/recipient/sender/length bytes
     * appear in memory in that order, making the SH-4 word byte-swapped. */
    kr_write32(c, DESC, 0x80000000u);
    kr_write32(c, DESC + 4, RECV);
    kr_write32(c, DESC + 8, 0x00002001u);
    kr_maple_frame(c, DESC);
    assert(kr_read32(c, RECV) == 0x1C200005u);
    assert(kr_read32(c, RECV + 4) == 0x01000000u);
    assert(kr_read32(c, RECV + 8) == 0xFE060F00u);

    kr_write32(c, DESC, 0x80000001u);
    kr_write32(c, DESC + 8, 0x01002009u);
    kr_write32(c, DESC + 12, CONTROLLER);
    kr_maple_frame(c, DESC);
    assert(kr_read32(c, RECV) == 0x03200008u);
    assert(kr_read32(c, RECV + 8) == 0x0000FFFFu);
    assert(kr_read32(c, RECV + 12) == 0x80808080u);
}

int main(void) {
    kr_ctx c = {0};
    test_standalone_input(&c);
    reset_input(NULL, 0);
    test_device_info(&c);
    test_extended_device_info(&c);
    test_no_response_and_errors(&c);
    test_response_recipient(&c);
    test_scripted_start_is_one_poll(&c);
    test_script_transitions(&c);
    test_analog(&c);
#ifdef KR_TRACE
    test_script_waits(&c);
#else
    reset_input("@8c001000,1:8", 0);             /* waiting for a function needs the trace build's hooks */
    assert(kr_maple_wait == 0);
    kr_maple_reached();
    assert(pressed_at(&c, UINT64_MAX) == 0);
#endif
    test_script_and_host_reset(&c);
    test_invalid_scripts(&c);
    test_host_buttons(&c);
    test_observed_dma_byte_order(&c);
    puts("Maple controller tests passed");
    return 0;
}
