/* Focused AICA/Shinobi request-ring tests; link with runtime/src/kr_aica.c.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_aica.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define RAM_SIZE        (2u << 20)
#define IF_DOORBELL     0xC8u
#define IF_REQUEST      0xD0u
#define IF_RESPONSE     0xE4u
#define RING            0x1000u
#define DOORBELL        0x300u
#define RESPONSE        0x2000u
#define ENTRY_SIZE      16u

static uint8_t ram[RAM_SIZE];

static uint16_t get16(uint32_t off) {
    uint16_t v;
    memcpy(&v, ram + off, sizeof v);
    return v;
}

static uint32_t get32(uint32_t off) {
    uint32_t v;
    memcpy(&v, ram + off, sizeof v);
    return v;
}

static void put32(uint32_t off, uint32_t v) {
    memcpy(ram + off, &v, sizeof v);
}

static void put_packet(unsigned index, uint32_t w0, uint32_t w1,
                       uint32_t w2, uint32_t w3) {
    uint32_t off = RING + index * ENTRY_SIZE;
    put32(off, w0);
    put32(off + 4, w1);
    put32(off + 8, w2);
    put32(off + 12, w3);
}

static void fresh_ram(uint8_t fill) {
    memset(ram, fill, sizeof ram);
    kr_aica_reset(ram);
    put32(IF_DOORBELL, DOORBELL);
    put32(IF_REQUEST, RING);
    put32(IF_RESPONSE, RESPONSE);
}

static uint16_t status(unsigned index) {
    return get16(RING + index * ENTRY_SIZE);
}

static void assert_cd(uint8_t vl, uint8_t vr, uint8_t pl, uint8_t pr) {
    uint8_t volume[2], pan[2];
    kr_aica_get_cd_state(volume, pan);
    assert(volume[0] == vl && volume[1] == vr);
    assert(pan[0] == pl && pan[1] == pr);
}

static void assert_ring_free(void) {
    for (unsigned i = 0; i < 32; i++) assert(status(i) == 0);
}

static void assert_response_unchanged(uint8_t fill) {
    assert(get32(IF_RESPONSE) == RESPONSE);
    for (unsigned i = 0; i < 256; i++) assert(ram[RESPONSE + i] == fill);
}

static void test_captured_packets_and_first_doorbell(void) {
    fresh_ram(0xA5);
    put_packet(0, 0x7F000036u, 0x11223344u, 0x55667788u, 0x99AABBCCu);

    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_cd(0, 0, 0, 127);
    assert(get32(DOORBELL) == 0xFFFFFFFFu);
    assert_ring_free();                    /* no garbage remains occupied */
    assert(get32(RING) == 0x7F000000u);    /* only low16 status was cleared */
    assert(get32(RING + 4) == 0x11223344u);
    assert(get32(RING + 8) == 0x55667788u);
    assert(get32(RING + 12) == 0x99AABBCCu);
    assert(get32(RING + ENTRY_SIZE) == 0xA5A50000u);

    put_packet(1, 0x60600035u, 0x01020304u, 0x05060708u, 0x090A0B0Cu);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_cd(96, 96, 0, 127);
    assert_ring_free();
    assert(get32(RING + ENTRY_SIZE) == 0x60600000u);
    assert(get32(RING + ENTRY_SIZE + 4) == 0x01020304u);
    assert_response_unchanged(0xA5);
}

static void test_spurious_writes_and_empty_notification(void) {
    fresh_ram(0);
    put_packet(0, 0x0000003Eu, 0, 0, 0);   /* initialise entry 0 only */
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);

    put_packet(1, 0x02010035u, 0, 0, 0);
    assert(kr_aica_write(DOORBELL, 4, 0) == 0);
    assert(kr_aica_write(DOORBELL, 2, 0xFFFFFFFFu) == 0);
    assert(kr_aica_write(DOORBELL + 4, 4, 0xFFFFFFFFu) == 0);
    assert(status(1) == 0x35u);
    assert_cd(0, 0, 0, 0);
    assert(get32(DOORBELL) == 0xFFFFFFFFu); /* rejected writes are not stored here */

    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_cd(1, 2, 0, 0);
    assert_ring_free();

    uint8_t before[32 * ENTRY_SIZE];
    memcpy(before, ram + RING, sizeof before);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert(memcmp(before, ram + RING, sizeof before) == 0);
    assert_cd(1, 2, 0, 0);
    assert_response_unchanged(0);
}

static void test_transport_complete_noops(void) {
    fresh_ram(0);
    put_packet(0, 0x1234003Eu, 0x11111111u, 0x22222222u, 0x33333333u);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert(status(0) == 0);

    put_packet(1, 0x56780090u, 0x44444444u, 0x55555555u, 0x66666666u);
    put_packet(2, 0x9ABC0030u, 0x77777777u, 0x88888888u, 0x99999999u);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_ring_free();
    assert(get32(RING + ENTRY_SIZE) == 0x56780000u);
    assert(get32(RING + 2 * ENTRY_SIZE) == 0x9ABC0000u);
    assert_cd(0, 0, 0, 0);
}

static void test_wraparound_reuse_and_order(void) {
    fresh_ram(0);
    put_packet(0, 0x0000003Eu, 0, 0, 0);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);

    uint8_t volume[2] = {0, 0}, pan[2] = {0, 0};
    for (unsigned n = 1; n <= 70; n++) {
        unsigned index = n & 31u;
        uint8_t a = (uint8_t)n;
        uint8_t b = (uint8_t)(255u - n);
        uint32_t command = (n & 1u) ? 0x35u : 0x36u;
        put_packet(index, (uint32_t)b << 24 | (uint32_t)a << 16 | command,
                   n, n + 1, n + 2);
        if (n & 1u) {
            volume[0] = a;
            volume[1] = b;
        } else {
            pan[0] = a;
            pan[1] = b;
        }
        assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
        assert(status(index) == 0);
        assert_cd(volume[0], volume[1], pan[0], pan[1]);
    }
    assert_cd(69, 186, 70, 185);
    assert_ring_free();
    assert_response_unchanged(0);
}

static void test_interface_change_reinitialises_transport(void) {
    const uint32_t new_ring = 0x3000u;
    const uint32_t new_doorbell = 0x400u;
    fresh_ram(0xA5);
    put_packet(0, 0x7F000036u, 0, 0, 0);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_cd(0, 0, 0, 127);

    put32(IF_DOORBELL, new_doorbell);
    put32(IF_REQUEST, new_ring);
    put32(new_ring, 0x60600035u);
    put32(new_ring + 4, 0);
    put32(new_ring + 8, 0);
    put32(new_ring + 12, 0);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 0);
    assert(kr_aica_write(new_doorbell, 4, 0xFFFFFFFFu) == 1);
    assert_cd(96, 96, 0, 127);
    assert(get16(new_ring) == 0);
    for (unsigned i = 1; i < 32; i++)
        assert(get16(new_ring + i * ENTRY_SIZE) == 0);

    put32(new_ring + ENTRY_SIZE, 0x01020036u);
    assert(kr_aica_write(new_doorbell, 4, 0xFFFFFFFFu) == 1);
    assert_cd(96, 96, 2, 1);
    assert_response_unchanged(0xA5);
}

static void test_same_address_driver_reload_reinitialises_ring(void) {
    fresh_ram(0);
    put_packet(0, 0x0000003Eu, 0, 0, 0);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);

    /* A later driver image can rewrite identical interface values and refill the ring. */
    assert(kr_aica_write(IF_DOORBELL, 4, DOORBELL) == 0);
    put32(IF_DOORBELL, DOORBELL);
    assert(kr_aica_write(IF_REQUEST, 4, RING) == 0);
    put32(IF_REQUEST, RING);
    memset(ram + RING, 0xA5, 32 * ENTRY_SIZE);
    put_packet(0, 0x7F000036u, 0, 0, 0);

    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_cd(0, 0, 0, 127);
    assert_ring_free();
    assert_response_unchanged(0);
}

static void test_image_reload_preserves_producer_position(void) {
    fresh_ram(0);
    put_packet(0, 0x0000003Eu, 0, 0, 0);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    put_packet(1, 0x60600035u, 0, 0, 0);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_cd(96, 96, 0, 0);

    /* Replacing the ARM image fills the old ring with arbitrary bytes. Stream a
     * sequential image through the same write path as the core. Every request status
     * must already be free when the copy ends, before any host doorbell. */
    for (uint32_t off = 0; off < RING + 32 * ENTRY_SIZE; off += 4) {
        if (off == RING + ENTRY_SIZE) {
            /* A split write must also keep just the high half of the word. */
            assert(kr_aica_write(off, 1, 0xAA) == 1);
            assert(kr_aica_write(off + 1, 1, 0xBB) == 1);
            assert(kr_aica_write(off + 2, 2, 0xCCDD) == 1);
            assert(get32(off) == 0xCCDD0000u);
            continue;
        }
        uint32_t value = 0xA5A5A5A5u;
        /* All-ones words in a sequential copy are data, even at the doorbell. */
        if (off == 0 || off == 4 || off == DOORBELL || off == RING + 8)
            value = 0xFFFFFFFFu;
        if (off == IF_DOORBELL) value = 0;
        if (off == IF_REQUEST) value = 0;  /* replacement header is not the live interface */
        if (off == IF_RESPONSE) value = 0xBC84u;
        if (kr_aica_write(off, 4, value) == 0) put32(off, value);
    }
    assert_ring_free();
    assert(get32(RING + 4) == 0xA5A5A5A5u);  /* image payload remains intact */
    assert(get32(RING + 8) == 0xFFFFFFFFu);

    /* The next host request is entry 2, not entry 0. */
    put_packet(2, 0, 0x44444444u, 0x55555555u, 0x66666666u);
    assert(kr_aica_write(RING + 2 * ENTRY_SIZE, 4, 0x56780090u) == 0);
    put32(RING + 2 * ENTRY_SIZE, 0x56780090u);
    assert(status(0) == 0 && status(1) == 0 && status(3) == 0);
    assert(status(2) == 0x90u);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_ring_free();
    assert(get32(RING + 2 * ENTRY_SIZE) == 0x56780000u);
    assert(get32(RING + 2 * ENTRY_SIZE + 4) == 0x44444444u);

    put_packet(3, 0x7F000036u, 0, 0, 0);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
    assert_cd(96, 96, 0, 127);
    assert_ring_free();
    assert(get32(IF_RESPONSE) == 0xBC84u);
    for (unsigned i = 0; i < 256; i++) assert(ram[RESPONSE + i] == 0);
}

static void test_partial_header_writes_restart_transport(void) {
    /* Even if only the upper bytes of an offset are rewritten with the same
     * value, the next command belongs to entry 0 of the new generation. */
    const uint32_t fields[] = {IF_DOORBELL, IF_REQUEST};
    for (unsigned i = 0; i < 2; i++) {
        fresh_ram(0);
        put_packet(0, 0x0000003Eu, 0, 0, 0);
        assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
        uint32_t size = i + 1;
        uint32_t off = fields[i] + 4 - size;
        assert(kr_aica_write(off, size, 0) == 0);
        memset(ram + off, 0, size);
        put_packet(0, 0x60600035u, 0, 0, 0);
        assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 1);
        assert_cd(96, 96, 0, 0);
        assert_ring_free();
    }
}

static void test_unpublished_or_overlapping_interfaces(void) {
    static const uint32_t offsets[][2] = {
        {0, 0}, {0, RING}, {DOORBELL, 0},
        {IF_RESPONSE, RING}, {DOORBELL, IF_REQUEST},
        {RING, RING}, {RING + 32 * ENTRY_SIZE - 4, RING}
    };
    for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        fresh_ram(0xA5);
        put32(IF_DOORBELL, offsets[i][0]);
        put32(IF_REQUEST, offsets[i][1]);
        uint8_t before[RING + 32 * ENTRY_SIZE];
        memcpy(before, ram, sizeof before);
        assert(kr_aica_write(offsets[i][0], 4, 0xFFFFFFFFu) == 0);
        assert(memcmp(before, ram, sizeof before) == 0);
        assert_cd(0, 0, 0, 0);
    }

    /* A doorbell immediately after the final slot is still valid. */
    fresh_ram(0);
    uint32_t adjacent = RING + 32 * ENTRY_SIZE;
    put32(IF_DOORBELL, adjacent);
    put_packet(0, 0x60600035u, 0, 0, 0);
    assert(kr_aica_write(adjacent, 4, 0xFFFFFFFFu) == 1);
    assert_cd(96, 96, 0, 0);
    assert_ring_free();
}

static void test_invalid_interfaces_fail_safely(void) {
    fresh_ram(0);
    put_packet(0, 0x60600035u, 0, 0, 0);

    put32(IF_REQUEST, RAM_SIZE - 32 * ENTRY_SIZE + 1u);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 0);
    put32(IF_REQUEST, 2);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 0);
    assert(status(0) == 0x35u);
    assert_cd(0, 0, 0, 0);
    assert(get32(DOORBELL) == 0);

    put32(IF_REQUEST, RING);
    put32(IF_DOORBELL, 2);
    assert(kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu) == 0);
    put32(IF_DOORBELL, RAM_SIZE - 2u);
    assert(kr_aica_write(RAM_SIZE - 2u, 4, 0xFFFFFFFFu) == 0);
    assert(status(0) == 0x35u);
    assert_response_unchanged(0);

    kr_aica_reset(NULL);
    assert(kr_aica_write(0, 4, 0xFFFFFFFFu) == 0);
    assert_cd(0, 0, 0, 0);
}

int main(void) {
    test_captured_packets_and_first_doorbell();
    test_spurious_writes_and_empty_notification();
    test_transport_complete_noops();
    test_wraparound_reuse_and_order();
    test_interface_change_reinitialises_transport();
    test_same_address_driver_reload_reinitialises_ring();
    test_image_reload_preserves_producer_position();
    test_partial_header_writes_restart_transport();
    test_unpublished_or_overlapping_interfaces();
    test_invalid_interfaces_fail_safely();
    puts("AICA request-ring tests passed");
    return 0;
}
