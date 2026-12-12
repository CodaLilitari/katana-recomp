/* Focused Maple controller tests; link with runtime/src/kr_maple.c. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "kr/kr_maple.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DESC = 0x8C000100u,
    RECV = 0x8C000400u,
    PORT_A = 0x20u,
    CONTROLLER = 0x01000000u,
    START = 0x0008u
};

/* Synthetic guest RAM; unused non-RAM accesses are stubbed for linking. */
static uint8_t ram[64u << 10];
uint8_t *kr_ram = ram;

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

static void start_environment(int enabled) {
#ifdef _WIN32
    _putenv(enabled ? "KR_MAPLE_START=1" : "KR_MAPLE_START=");
#else
    if (enabled) setenv("KR_MAPLE_START", "1", 1);
    else unsetenv("KR_MAPLE_START");
#endif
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
    kr_maple_set_buttons(0);
    start_environment(1);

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
    start_environment(0);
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
    start_environment(0);
    test_device_info(&c);
    test_extended_device_info(&c);
    test_no_response_and_errors(&c);
    test_response_recipient(&c);
    test_scripted_start_is_one_poll(&c);
    test_host_buttons(&c);
    test_observed_dma_byte_order(&c);
    puts("Maple controller tests passed");
    return 0;
}
