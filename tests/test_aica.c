/* Focused AICA/Shinobi request-ring tests; link with runtime/src/kr_aica.c.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_aica.h"
#include "kr/kr.h"
#include "kr/kr_mixer.h"

uint64_t kr_cycles;

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* The core's dirty-page marks (kr.h), which this test does not link. */
uint8_t kr_ram_pages[4096];
void kr_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_vram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }
void kr_sound_ram_written(uint32_t offset, size_t bytes) { (void)offset; (void)bytes; }

#define RAM_SIZE        (2u << 20)
#define IF_DOORBELL     0xC8u
#define IF_REQUEST      0xD0u
#define IF_RESPONSE     0xE4u
#define IF_POSITIONS    0xE8u
#define IF_FIRST_FREE   0xECu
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

static unsigned producer;

static void boot_audio64(void) {
    fresh_ram(0);
    kr_cycles = 0;
    producer = 0;
    kr_aica_control_write(1);
    assert(kr_aica_control_read() == 1);
    put32(IF_DOORBELL, 0xB400u);
    put32(IF_REQUEST, 0xB200u);
    put32(IF_RESPONSE, 0xBECu);
    put32(IF_POSITIONS, 0xC34u);
    memset(ram + 0xC34u, 0xA5, 256);
    kr_aica_control_write(0);
    assert(kr_aica_control_read() == 0);
    assert(get32(IF_FIRST_FREE) == 0x30040u);
    for (unsigned i = 0; i < 64; i++) assert(get32(0xC34u + i * 4u) == 0);
}

static void send_packet(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3);

/* AUDIO64 1.80c.2 (Mortal Kombat Gold) publishes the same first-free word
 * as 1.90h.2, keeps its response ring at 0x14A8 and playback positions at
 * 0x14F0, and clears dirty sound RAM (such as MANATEE.DRV's "SEGA" fill)
 * from the request ring and doorbell on reset release. */
static void test_audio64_180c_layout(void) {
    fresh_ram(0);
    kr_cycles = 0;
    producer = 0;
    kr_aica_control_write(1);
    put32(IF_DOORBELL, 0xB400u);
    put32(IF_REQUEST, 0xB200u);
    put32(IF_RESPONSE, 0x14A8u);
    put32(IF_POSITIONS, 0x14F0u);
    memset(ram + 0x14F0u, 0xA5, 256);
    memset(ram + 0xB200u, 'S', 32 * ENTRY_SIZE + 4);
    kr_aica_control_write(0);
    assert(get32(IF_FIRST_FREE) == 0x30040u);
    for (unsigned i = 0; i < 64; i++) assert(get32(0x14F0u + i * 4u) == 0);
    for (unsigned i = 0; i < 32 * ENTRY_SIZE + 4; i++) assert(ram[0xB200u + i] == 0);

    /* Gold's host writes 0xFF in request byte 1; the driver dispatches on
     * byte 0 alone, so these must still open, key on and arm channel 12. */
    send_packet(0x000CFF90u, 0x8B820u, 0x1000u, 0x00007803u);
    send_packet(0x00FFFF9Cu, 0, 0x1000, 0);
    send_packet(0x000CFF92u, 0x1000, 0, 0);
    kr_cycles = (KR_CPU_HZ * 4096u - 1u) / 22050u;
    kr_aica_poll();
    kr_aica_before_read(0x14F0u + 12 * 4u, 4);
    assert(get32(0x14F0u + 12 * 4u) == 4095 && !kr_aica_pending());
    kr_cycles++;
    kr_aica_poll();
    kr_aica_before_read(0x14F0u + 12 * 4u, 4);
    assert(get32(0x14F0u + 12 * 4u) == 4096);
    assert(get32(IF_RESPONSE) == 0x14A9u && ram[0x14A8] == 12);
    assert(kr_aica_pending() == 0x20);
}

/* Forward declarations for mixer-sink tests below. */
static void hear(const int16_t *frames, unsigned count, void *user);
static void listen(unsigned samples);
static int16_t heard[2 * 2048];
static unsigned heard_frames;

/* Dummy CD-DA source for verifying 0x3E CD send defaults. */
static unsigned cd_tone(int16_t *frames, unsigned count, void *user) {
    (void)user;
    for (unsigned i = 0; i < count; i++) {
        frames[2u * i] = 0x1000;
        frames[2u * i + 1u] = 0x0800;
    }
    return count;
}

/* In AUDIO64 1.80c.2, 0xAD carries 4-bit direct send (DISDL) in byte 3 and
 * ignores byte 10 (which Gold leaves zero); 0x96 sets DISDL, 0x95 sets DSP
 * effect send only without muting the direct output, and 0x3E enables CD-DA
 * direct sends at full level (15, 15). */
static void test_audio64_180c_mixer_send(void) {
    fresh_ram(0);
    kr_cycles = 0;
    producer = 0;
    kr_aica_control_write(1);
    put32(IF_DOORBELL, 0xB400u);
    put32(IF_REQUEST, 0xB200u);
    put32(IF_RESPONSE, 0x14A8u);
    put32(IF_POSITIONS, 0x14F0u);
    kr_aica_control_write(0);
    kr_mixer_set_sink(hear, NULL);
    kr_mixer_cd(cd_tone, NULL);
    send_packet(0x0000FF3Eu, 0, 0, 0);
    listen(2);
    /* 0x3E pan is 0x0F (right) for ch0 and 0x1F (left) for ch1, both full send. */
    assert(heard[0] == 0x0800 && heard[1] == 0x1000);
    kr_mixer_cd(NULL, NULL);
    for (unsigned i = 0; i < 64; i++) {
        ram[0x40000u + 2u * i] = 0x00;
        ram[0x40001u + 2u * i] = 0x20;
    }
    send_packet(0x0003FF90u, 0x00040000u, 128, 0);
    /* 0xAD with byte 3 = 15 (full DISDL), byte 4 = 16 (center), byte 10 = 0. */
    send_packet(0x0F03FFADu, 0x00000010u, 0x00000000u, 0);
    listen(4);
    assert(heard_frames == 4 && heard[0] == 0x2000 && heard[1] == 0x2000);
    /* 0x95 (DSP effect send only in 1.80c.2) must not mute direct send. */
    send_packet(0x0003FF95u, 0, 0, 0);
    listen(2);
    assert(heard[0] == 0x2000 && heard[1] == 0x2000);
    /* 0x96 with byte 3 = 14 drops direct send by one 3 dB step (~0.708). */
    send_packet(0x0E03FF96u, 0, 0, 0);
    listen(2);
    assert(heard[0] > 5780 && heard[0] < 5820 && heard[1] == heard[0]);
    kr_mixer_set_sink(NULL, NULL);
}

/* MANATEE.DRV (1999.03.18): reset release zeroes 0x13000..0x17FFF, sets
 * 0x13474 = 0xFF, 0x13408 = 0x18000 and 0xF8 = "SEGA". Byte writes to
 * doorbell 0x13400 drain the 32-slot ring at 0x13200; PCM streams read
 * their ring buffers from 0x14180 + bank*8, publish status/loops/total/pos
 * in samples at 0x13A00 + ch*32, and mix through kr_mixer. */
static void test_manatee_pcm_stream(void) {
    fresh_ram(0x53);
    kr_cycles = 0;
    kr_aica_control_write(1);
    put32(0xC4u, 0x13600u);
    put32(IF_DOORBELL, 0x13400u);
    put32(IF_REQUEST, 0x13200u);
    put32(IF_FIRST_FREE, 0);
    kr_aica_control_write(0);
    assert(ram[0x13400u] == 0 && ram[0x13474u] == 0xFFu);
    assert(get32(0x13408u) == 0x18000u);
    assert(get32(0xF8u) == 0x41474553u);
    assert(get32(0x13A00u + 24u) == 0);

    /* Populate banks 0x0E (right, +0x1000) and 0x0F (left, +0x2000), 64 PCM16 samples each. */
    put32(0x14180u + 0x0Fu * 8u, 0x40000u);
    put32(0x14180u + 0x0Fu * 8u + 4u, 128u);
    put32(0x14180u + 0x0Eu * 8u, 0x40100u);
    put32(0x14180u + 0x0Eu * 8u + 4u, 128u);
    for (unsigned i = 0; i < 64; i++) {
        ram[0x40000u + 2u * i] = 0x00;
        ram[0x40001u + 2u * i] = 0x20;
        ram[0x40100u + 2u * i] = 0x00;
        ram[0x40101u + 2u * i] = 0x10;
    }

    kr_mixer_set_sink(hear, NULL);
    /* Slot 0: 0x2E reset; 1-2: 0x25 full vol L/R; 3-4: 0x26 stereo pan; 5: 0x21 stereo PCM16 start. */
    put32(0x13200u + 0 * 16u, 0x0000002Eu);
    put32(0x13200u + 1 * 16u, 0xFF200025u);
    put32(0x13200u + 2 * 16u, 0xFF100025u);
    put32(0x13200u + 2 * 16u + 4u, 0xFF000000u);
    put32(0x13200u + 3 * 16u, 0x80200026u);
    put32(0x13200u + 4 * 16u, 0x00100026u);
    put32(0x13200u + 4 * 16u + 4u, 0x80000000u);
    put32(0x13200u + 5 * 16u, 0x00800021u);
    put32(0x13200u + 5 * 16u + 4u, 0x0F000000u);
    put32(0x13200u + 5 * 16u + 8u, 0x0000000Eu);
    assert(kr_aica_write(0x13400u, 1, 1) == 1);
    assert(ram[0x13400u] == 0);
    for (unsigned i = 0; i < 6; i++) assert(ram[0x13200u + i * 16u] == 0);
    assert(ram[0x13A00u] == 1 && ram[0x13A20u] == 1);

    listen(100);                                      /* 100 samples = 1 wrap + 36 */
    assert(heard_frames == 100 && heard[0] == 0x2000 && heard[1] == 0x1000);
    kr_aica_before_read(0x13A00u + 24u, 4);
    kr_aica_before_read(0x13A20u + 24u, 4);
    assert(get32(0x13A00u + 12u) == 1u);
    assert(get32(0x13A00u + 20u) == 100u);
    assert(get32(0x13A00u + 24u) == 36u);
    assert(get32(0x13A20u + 24u) == 36u);

    /* Stop port 0 via 0x22. */
    put32(0x13200u, 0x00000022u);
    assert(kr_aica_write(0x13400u, 1, 1) == 1);
    assert(ram[0x13A00u] == 0 && ram[0x13A20u] == 0);
    listen(200);
    assert(!kr_mixer_playing(0) && !kr_mixer_playing(1) && heard[2 * 199] == 0);
    kr_mixer_set_sink(NULL, NULL);

    /* AUDIO64 1.90h.2 does not touch Manatee's 0x13A00 voice structs. */
    boot_audio64();
    memset(ram + 0x13A00u, 0xA5, 64u);
    kr_aica_before_read(0x13A00u + 24u, 4);
    assert(get32(0x13A00u + 24u) == 0xA5A5A5A5u);
}

static void send_packet(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3) {
    uint32_t slot = 0xB200u + 16u * (producer++ & 31u);
    put32(slot, w0);
    put32(slot + 4, w1);
    put32(slot + 8, w2);
    put32(slot + 12, w3);
    assert(kr_aica_write(0xB400u, 4, 0xFFFFFFFFu) == 1);
    assert(get16(slot) == 0);
}

static uint32_t position(unsigned ch) {
    uint32_t off = 0xC34u + ch * 4u;
    kr_aica_before_read(off, 4);
    return get32(off);
}

static void test_reset_and_workspace(void) {
    fresh_ram(0);
    kr_aica_control_write(1);
    assert(!kr_aica_write(DOORBELL, 4, 0xFFFFFFFFu));
    kr_aica_control_write(0);
    assert(get32(IF_FIRST_FREE) == 0);     /* unknown layout stays untouched */

    boot_audio64();
    put32(IF_FIRST_FREE, 0x36000u);
    kr_aica_control_write(0);
    assert(get32(IF_FIRST_FREE) == 0x36000u);
    kr_aica_control_write(1);
    assert(!kr_aica_write(0xB400u, 4, 0xFFFFFFFFu));
    put32(0xB200u, 0xABCD1234u);
    put32(0xC34u, 0x12345678u);
    kr_aica_control_write(0);
    assert(get32(IF_FIRST_FREE) == 0x36000u);
    assert(position(0) == 0x12345678u);
    assert(get32(0xB200u) == 0xABCD1234u);

    kr_aica_control_write(1);
    put32(IF_FIRST_FREE, 0);
    put32(IF_POSITIONS, RAM_SIZE - 4u);
    kr_aica_control_write(0);
    assert(get32(IF_FIRST_FREE) == 0);
    kr_aica_before_read(RAM_SIZE - 4u, 4);

    boot_audio64();
    assert(!kr_aica_write(IF_POSITIONS + 1u, 1, 0));
    put32(0xC34u, 0xABCDu);
    assert(position(0) == 0xABCDu);
}

static void test_stereo_cursor(void) {
    boot_audio64();
    send_packet(0x000F0090u, 0xA09FBFC0u, 0x4000u, 0);
    send_packet(0x000F0030u, 0, 0x2000u, 0);
    send_packet(0x000E0090u, 0xA09F7F80u, 0x4000u, 0);
    send_packet(0x000E0030u, 0, 0x2000u, 0);
    kr_cycles = KR_CPU_HZ;
    assert(position(15) == 0);
    send_packet(0x00FF009Cu, 0, 0xC000u, 0);
    kr_cycles += KR_CPU_HZ / 10;
    assert(position(15) == 4410);
    for (unsigned i = 0; i < 40; i++) send_packet(0x0B0F0096u, 0, 0, 0);
    kr_cycles += 9 * KR_CPU_HZ / 10;
    assert(position(15) == 44100u % 8192u);
    assert(position(14) == position(15));    /* polling frequency is immaterial */
    send_packet(0x9D, 0, 0x8000u, 0);
    kr_cycles += KR_CPU_HZ;
    assert(position(15) == 44100u % 8192u);
    assert(position(14) == 88200u % 8192u);
    send_packet(0x9C, 0, 0x8000u, 0);
    assert(position(15) == 0);
    send_packet(0x000E0091u, 0, 0, 0);
    kr_cycles += KR_CPU_HZ;
    assert(position(14) == 0);
    assert(position(15) == 44100u % 8192u);
    assert(get32(IF_RESPONSE) == 0xBECu);
}

static void test_pitch_and_loop(void) {
    boot_audio64();
    send_packet(0x003F0090u, 0xA0880000u, 0x20000u, 0x00007800u);
    send_packet(0x00200090u, 0xA08C0000u, 0x20000u, 0);
    send_packet(0x002000ACu, 0, UINT32_MAX, 0);
    send_packet(0x9C, 0x80000001u, 0, 0);
    kr_cycles = KR_CPU_HZ / 100;      /* 441 output ticks = 220.5 samples */
    assert(position(63) == 220 && position(32) == 220);
    send_packet(0x003F00ACu, 512, 0, 0);
    kr_cycles *= 2;
    assert(position(63) == 882);      /* previous half-sample survived pitch change */
    assert(position(32) == 441);
    kr_cycles = KR_CPU_HZ * 10;
    assert(position(63) == 65536);    /* non-looping, saturated */
    send_packet(0x90, 0xA0000u, 100, 1);
    send_packet(0x30, 20, 100, 0);
    send_packet(0x30, 30, 30, 0);
    send_packet(0x30, 0, 101, 0);
    send_packet(0x9C, 0, 1, 0);
    kr_cycles += KR_CPU_HZ;
    assert(position(0) == 20 + (44100 - 100) % 80);
    kr_cycles = UINT64_MAX;
    uint64_t ticks = (UINT64_MAX / KR_CPU_HZ - 10u) * 44100u +
                     (UINT64_MAX % KR_CPU_HZ) * 44100u / KR_CPU_HZ;
    assert(position(0) == 20 + (ticks - 100) % 80);
}

static void test_stream_markers(void) {
    boot_audio64();
    send_packet(0x000C0090u, 0x8B820u, 0x1000u, 0x00007803u);
    send_packet(0x00FF009Cu, 0, 0x1000, 0);
    send_packet(0x000C0092u, 0x1000, 0, 0);
    kr_cycles = (KR_CPU_HZ * 4096u - 1u) / 22050u;
    kr_aica_poll();
    assert(position(12) == 4095 && !kr_aica_pending());
    kr_cycles++;
    kr_aica_poll();
    assert(position(12) == 4096 && get32(IF_RESPONSE) == 0xBEDu);
    assert(ram[0xBEC] == 12 && kr_aica_pending() == 0x20);
    assert(!kr_aica_irq());               /* masked but pending */
    kr_aica_enable(0x20);
    assert(kr_aica_irq());
    kr_aica_ack(1);
    assert(kr_aica_irq());
    kr_aica_ack(0x20);
    assert(!kr_aica_irq());
    send_packet(0x000C0092u, 0x2000, 0, 0);
    kr_cycles = (KR_CPU_HZ * 8192u + 22049u) / 22050u;
    kr_aica_poll();
    assert(kr_aica_irq() && position(12) == 0);
    assert(get32(IF_RESPONSE) == 0xBEEu && ram[0xBED] == 12);
    kr_aica_ack(0x20);
    kr_cycles += KR_CPU_HZ * 3;
    kr_aica_poll();                      /* no repeat without a new request */
    assert(!kr_aica_irq() && get32(IF_RESPONSE) == 0xBEEu);

    for (unsigned i = 0; i < 70; i++) {
        send_packet(0x000C0092u, 0x1000, 0, 0);
        kr_cycles += KR_CPU_HZ;
        kr_aica_poll();
        assert(kr_aica_irq());
        assert(get32(IF_RESPONSE) == 0xBECu + ((i + 3u) & 63u));
        kr_aica_ack(0x20);
    }
    send_packet(0x000C0092u, 0x2001, 0, 0);
    send_packet(0x00FF0092u, 0x1000, 0, 0);
    kr_cycles += KR_CPU_HZ;
    kr_aica_poll();
    assert(!kr_aica_irq());
    send_packet(0x000C0092u, 0x1000, 0, 0);
    send_packet(0x000C0094u, 0, 0, 0);
    kr_cycles += KR_CPU_HZ;
    kr_aica_poll();
    assert(!kr_aica_irq());
}

/* An effect as Demolition starts one: open a compressed sample, then request 0xAD with a
 * level, a pan, an event ten samples before the end and no loop. 10,888 bytes are 21,776
 * samples, and pitch 0x7800 is 22,050 Hz. */
static void test_effect_start(void) {
    const uint32_t samples = 21776u, marker = samples - 10u;
    boot_audio64();
    kr_aica_enable(0x20);
    send_packet(0x3C0600ADu, 16, 0x000F0000u | marker, 0);       /* not opened: nothing to play */
    kr_cycles = KR_CPU_HZ;
    kr_aica_poll();
    assert(position(6) == 0 && !kr_aica_pending());

    send_packet(0x00060090u, 0x36A28u, 0x2A88u, 0x00007802u);
    kr_cycles += KR_CPU_HZ;
    kr_aica_poll();
    assert(position(6) == 0);                                    /* opened is not playing */
    uint64_t start = kr_cycles;
    send_packet(0x3C0600ADu, 16, 0x000F0000u | marker, 0);
    assert(position(6) == 0);
    kr_cycles = start + KR_CPU_HZ / 2u;
    kr_aica_poll();
    assert(position(6) == 11025 && !kr_aica_pending());
    kr_cycles = start + (KR_CPU_HZ * (uint64_t)marker - 1u) / 22050u;
    kr_aica_poll();
    assert(position(6) == marker - 1u && !kr_aica_pending());
    kr_cycles++;
    kr_aica_poll();                                              /* the event the game asked for */
    assert(position(6) == marker && kr_aica_irq());
    assert(get32(IF_RESPONSE) == 0xBEDu && ram[0xBEC] == 6);
    kr_aica_ack(0x20);
    kr_cycles = start + 2u * KR_CPU_HZ;
    kr_aica_poll();                                              /* it ends, once */
    assert(position(6) == samples && !kr_aica_irq() && get32(IF_RESPONSE) == 0xBEDu);

    /* Started again while it plays, it begins again; with no event asked for, none comes. */
    start = kr_cycles;
    send_packet(0x3C0600ADu, 16, 0x000F0000u, 0);
    kr_cycles = start + KR_CPU_HZ / 10u;
    kr_aica_poll();
    assert(position(6) == 2205);
    send_packet(0x3C0600ADu, 16, 0x000F0000u, 0);
    assert(position(6) == 0);
    kr_cycles += 2u * KR_CPU_HZ;
    kr_aica_poll();
    assert(position(6) == samples && !kr_aica_irq());

    /* A last word that is not zero is loop points, end in the high half, and loops. */
    start = kr_cycles;
    send_packet(0x3C0600ADu, 16, 0x000F0000u | 500u, 1000u << 16 | 100u);
    kr_cycles = start + (KR_CPU_HZ * 499u) / 22050u;
    kr_aica_poll();
    assert(position(6) == 498 && !kr_aica_irq());
    kr_cycles = start + (KR_CPU_HZ * 1050u + 22049u) / 22050u;
    kr_aica_poll();
    assert(position(6) == 150 && kr_aica_irq() && ram[0xBED] == 6);
    kr_aica_ack(0x20);
    kr_cycles += 5u * KR_CPU_HZ;
    kr_aica_poll();
    assert(position(6) >= 100 && position(6) < 1000 && !kr_aica_irq());

    /* Request 0x93 is the same play by itself: bit 0 of word 2 loops, word 3 may move the loop. */
    start = kr_cycles;
    send_packet(0x00060093u, 0, 0, 0);
    kr_cycles = start + 2u * KR_CPU_HZ;
    kr_aica_poll();
    assert(position(6) == 1000);                                 /* once, to the end set above */
    start = kr_cycles;
    send_packet(0x00060093u, 0, 1, 2000u << 16 | 1000u);
    kr_cycles = start + (KR_CPU_HZ * 2500u + 22049u) / 22050u;
    kr_aica_poll();
    assert(position(6) == 1500);
    send_packet(0x00060094u, 0, 0, 0);
    kr_cycles += KR_CPU_HZ;
    kr_aica_poll();
    assert(position(6) == 1500 && !kr_aica_irq());
}

static void test_simultaneous_channel_events(void) {
    boot_audio64();
    kr_aica_enable(0x20);
    for (unsigned i = 0; i < 64; i++)
        send_packet(0x90u | i << 16, 0x40000u, 1024, 1);
    send_packet(0x00FF009Cu, UINT32_MAX, UINT32_MAX, 0);
    for (unsigned i = 0; i < 64; i++)
        send_packet(0x92u | i << 16, 512, 0, 0);
    kr_cycles = KR_CPU_HZ;
    kr_aica_poll();
    assert(kr_aica_irq() && get32(IF_RESPONSE) == 0xBECu + 63u);
    for (unsigned i = 0; i < 63; i++) assert(ram[0xBECu + i] == i);
    kr_aica_poll();
    assert(get32(IF_RESPONSE) == 0xBECu + 63u);
    kr_aica_ack(0x20);
    kr_aica_poll();
    assert(kr_aica_irq() && get32(IF_RESPONSE) == 0xBECu);
    assert(ram[0xBECu + 63u] == 63u);
    kr_aica_control_write(1);
    assert(!kr_aica_irq());
}

static void test_invalid_channels_and_spans(void) {
    boot_audio64();
    send_packet(0x00400090u, 0xA0880000u, 100, 0);
    send_packet(0x00FF0030u, 0, 1, 0);
    send_packet(0x00000090u, 0xA09FFFFCu, 8, 0);
    send_packet(0x00010090u, 0xA0880000u, UINT32_MAX, 1);
    send_packet(0x00020090u, 0xA0880000u, 100, 4);
    send_packet(0x9C, UINT32_MAX, UINT32_MAX, 0);
    kr_cycles += KR_CPU_HZ;
    for (unsigned i = 0; i < 64; i++) assert(position(i) == 0);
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

/* ---- what the requests make audible ------------------------------------------------------ */

static int16_t heard[2 * 2048];
static unsigned heard_frames;

static void hear(const int16_t *frames, unsigned count, void *user) {
    (void)user;
    assert(heard_frames + count <= 2048);
    memcpy(heard + 2u * heard_frames, frames, 4u * count);
    heard_frames += count;
}

/* Advance the virtual clock by whole output samples (200 MHz / 44.1 kHz is not whole). */
static void listen(unsigned samples) {
    static uint64_t tick;
    if (kr_cycles == 0) tick = 0;
    tick += samples;
    kr_cycles = (tick * KR_CPU_HZ + 44099u) / 44100u;
    heard_frames = 0;
    kr_aica_poll();
}

static void test_requests_reach_the_mixer(void) {
    boot_audio64();
    kr_mixer_set_sink(hear, NULL);
    for (unsigned i = 0; i < 64; i++) {
        ram[0x40000u + 2u * i] = 0x00;                 /* 16-bit samples of 0x2000 */
        ram[0x40001u + 2u * i] = 0x20;
    }
    listen(10);
    assert(heard_frames == 10 && heard[0] == 0);

    /* An effect: open, then 0xAD with a level, a pan, a send level and the key. */
    send_packet(0x00050090u, 0x00040000u, 128, 0x00000000u);
    listen(4);
    assert(heard[0] == 0 && !kr_mixer_playing(5));     /* opening alone starts nothing */
    send_packet(0x100500ADu, 0x0000001Fu, 0x000F0000u, 0);     /* level 16, pan 31: left */
    listen(4);
    assert(heard_frames == 4 && heard[0] > 4090 && heard[0] < 4120 && heard[1] == 0);
    send_packet(0x00050096u, 0, 0, 0);                 /* level 0 */
    send_packet(0x00050097u, 0, 0, 0);                 /* pan 0: right */
    listen(1);
    assert(heard[0] == 0 && heard[1] == 0x2000);
    send_packet(0x0F050097u, 0, 0, 0);                 /* pan 15: the left one step down */
    listen(1);
    assert(heard[1] == 0x2000 && heard[0] > 5780 && heard[0] < 5820);
    send_packet(0x10050097u, 0, 0, 0);                 /* pan 16: the centre */
    listen(1);
    assert(heard[0] == 0x2000 && heard[1] == 0x2000);
    listen(70);                                        /* 64 samples, no loop: it ends by itself */
    assert(!kr_mixer_playing(5) && heard[2 * 69] == 0);

    /* A stream: loop points, then both channels started together with the loop flag. */
    send_packet(0x000E0090u, 0xA0840000u, 128, 0);     /* an SH-4 address for the same memory */
    send_packet(0x000E0030u, 0, 32, 0);
    send_packet(0x00FF009Cu, 0, 1u << 14, 0);
    listen(200);
    assert(kr_mixer_playing(14) && heard[2 * 199] == 0x2000);
    ram[0x40000u + 2u * 20u + 1u] = 0x10;              /* refill one sample behind the cursor */
    assert(kr_aica_write(0x40000u + 2u * 20u + 1u, 1, 0x10) == 0);
    listen(64);
    unsigned changed = 0;
    for (unsigned i = 0; i < 64; i++) changed += heard[2 * i] != 0x2000;
    assert(changed >= 2 && changed <= 4);              /* heard once per lap of 32, with its slopes */
    send_packet(0x0000009Du, 0, 1u << 14, 0);          /* stop: a short release, then silence */
    listen(200);
    assert(!kr_mixer_playing(14) && heard[0] > 0 && heard[2 * 199] == 0);

    kr_mixer_set_sink(NULL, NULL);
    listen(10);
    assert(heard_frames == 0);
}

int main(void) {
    test_requests_reach_the_mixer();
    test_captured_packets_and_first_doorbell();
    test_spurious_writes_and_empty_notification();
    test_transport_complete_noops();
    test_wraparound_reuse_and_order();
    test_interface_change_reinitialises_transport();
    test_same_address_driver_reload_reinitialises_ring();
    test_reset_and_workspace();
    test_audio64_180c_layout();
    test_audio64_180c_mixer_send();
    test_manatee_pcm_stream();
    test_stereo_cursor();
    test_pitch_and_loop();
    test_invalid_channels_and_spans();
    test_stream_markers();
    test_effect_start();
    test_simultaneous_channel_events();
    test_partial_header_writes_restart_transport();
    test_unpublished_or_overlapping_interfaces();
    test_invalid_interfaces_fail_safely();
    puts("AICA request-ring and playback-clock tests passed");
    return 0;
}
