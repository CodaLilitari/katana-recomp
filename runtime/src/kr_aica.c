/* Generic native AICA/Shinobi request-ring transport, based on observed host
 * protocol behaviour. No peripheral SDK code is used.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_aica.h"
#include "kr/kr.h"
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"
#include "kr/kr_voice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AICA_RAM_SIZE       (2u << 20)
#define IF_VOICE_AREA       0xC4u
#define IF_DOORBELL         0xC8u
#define IF_REQUEST_RING     0xD0u
#define IF_RESPONSE         0xE4u
#define IF_POSITIONS        0xE8u
#define IF_FIRST_FREE       0xECu
#define IF_END              0xF0u
#define IF_MANATEE_READY    0xF8u
#define CHANNELS            KR_VOICES
#define MANATEE_CHANNELS    16u
#define MANATEE_VOICE_AREA  0x13600u
#define MANATEE_DOORBELL    0x13400u
#define MANATEE_RING        0x13200u
#define MANATEE_STRUCTS     0x13A00u
#define MANATEE_BANK_TABLE  0x14180u
#define MANATEE_WORK_START  0x13000u
#define MANATEE_WORK_SIZE   0x5000u
#define MANATEE_SEGA        0x41474553u
#define RESPONSE_BYTES      64u
#define SOUND_IRQ           0x20u
#define RING_ENTRIES        32u
#define RING_ENTRY_SIZE     16u
#define RING_SIZE           (RING_ENTRIES * RING_ENTRY_SIZE)
#define DOORBELL_VALUE      0xFFFFFFFFu
#define UNKNOWN_DIAG_LIMIT  8u

static struct sound_interface {
    uint8_t *ram;
    uint32_t doorbell;
    uint32_t ring;
    uint32_t positions;
    uint32_t voice_area;
    unsigned reset;
    uint32_t responses, enabled, pending;
    unsigned producer, published;
    unsigned consumer;
    unsigned unknown_diagnostics;
    int interface_valid;
    int clear_on_doorbell;
    int is_180c;
    int is_manatee;
    uint8_t cd_volume[2];
    uint8_t cd_pan[2];
    uint8_t manatee_vol[MANATEE_CHANNELS];
    uint8_t manatee_pan[MANATEE_CHANNELS];
    uint8_t manatee_base_pan[MANATEE_CHANNELS];
    uint8_t manatee_atten[MANATEE_CHANNELS];
} aica;

static int log_requests;

static uint32_t load32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

/* Every store of the driver's interface goes through these two, so that a rewind
 * checkpoint sees the pages they touch (kr.h). */
static void wrote(const uint8_t *p, size_t n) {
    kr_sound_ram_written((uint32_t)(p - aica.ram), n);
}

static void store32(uint8_t *p, uint32_t v) {
    memcpy(p, &v, sizeof v);
    wrote(p, sizeof v);
}

static int valid_interface(uint32_t doorbell, uint32_t ring) {
    /* Unpublished offsets (zero) and aliases of the header or the request
     * slots must never turn a normal RAM store into a transport operation. */
    return ((doorbell | ring) & 3u) == 0 &&
           doorbell >= IF_END && doorbell <= AICA_RAM_SIZE - 4u &&
           ring >= IF_END && ring <= AICA_RAM_SIZE - RING_SIZE &&
           (doorbell < ring || doorbell >= ring + RING_SIZE);
}

static void clear_ring_except_consumer(void) {
    for (unsigned i = 0; i < RING_ENTRIES; i++) {
        if (i == aica.consumer) continue;
        uint8_t *status = aica.ram + aica.ring + i * RING_ENTRY_SIZE;
        status[0] = 0;
        status[1] = 0;
        wrote(status, 2);
    }
}

/* Manatee (MANATEE.DRV 1999.03.18) voice status structs: sixteen 32-byte
 * entries (8 stereo ports, left then right) starting at 0x13A00
 * (area 0x13600 + 0x400). Measured at driver 0x65D8-0x6684:
 *   +0x00 (byte): status (bit 0 = playing)
 *   +0x0C (u32):  ring-buffer loop count
 *   +0x14 (u32):  total samples played (loops * length + position)
 *   +0x18 (u32):  current sample index within ring buffer */
#define MANATEE_STRUCT_SIZE 32u

static void publish_manatee_voice(unsigned ch) {
    struct kr_voice_now v;
    kr_voice_look(ch, &v);
    uint32_t base = MANATEE_STRUCTS + ch * MANATEE_STRUCT_SIZE;
    aica.ram[base] = v.playing ? 1u : 0u;
    wrote(aica.ram + base, 1);
    if (v.playing) {
        store32(aica.ram + base + 12u, v.loops);
        store32(aica.ram + base + 20u, v.loops * v.length + v.position);
        store32(aica.ram + base + 24u, v.position);
    }
}

void kr_aica_before_read(uint32_t off, uint32_t size) {
    if (aica.is_manatee && !aica.reset && size && size <= 4u &&
        off >= MANATEE_STRUCTS &&
        off < MANATEE_STRUCTS + MANATEE_CHANNELS * MANATEE_STRUCT_SIZE) {
        publish_manatee_voice((off - MANATEE_STRUCTS) / MANATEE_STRUCT_SIZE);
        return;
    }
    if (!aica.positions || off < aica.positions ||
        off >= aica.positions + CHANNELS * 4u || !size || size > 4u) return;
    unsigned channel = (off - aica.positions) / 4u;
    store32(aica.ram + aica.positions + 4u * channel, kr_voice_position(channel));
}

void kr_aica_poll(void) {
    kr_mixer_render(kr_audio_tick());
    if (!aica.responses) return;
    /* Reserve one byte so that a full queue cannot look empty. Keep
     * any excess notifications pending until the host acknowledges. */
    for (int voice; aica.published < RESPONSE_BYTES - 1u && (voice = kr_voice_come()) >= 0;) {
        aica.ram[aica.responses + aica.producer] = (uint8_t)voice;
        wrote(aica.ram + aica.responses + aica.producer, 1);
        aica.producer = (aica.producer + 1u) % RESPONSE_BYTES;
        aica.published++;
        store32(aica.ram + IF_RESPONSE, aica.responses + aica.producer);
        aica.pending |= SOUND_IRQ;
    }
}

void kr_aica_enable(uint32_t bits) { aica.enabled = bits & SOUND_IRQ; }
uint32_t kr_aica_enabled(void) { return aica.enabled; }
uint32_t kr_aica_pending(void) { return aica.pending; }
int kr_aica_irq(void) { return (aica.enabled & aica.pending) != 0; }

void kr_aica_ack(uint32_t bits) {
    if (bits & SOUND_IRQ) {
        aica.pending = 0;
        aica.published = 0;
    }
}

static void invalidate_interface(void) {
    aica.responses = aica.producer = aica.published = 0;
    aica.pending = 0;
    aica.positions = 0;
    aica.voice_area = 0;
    aica.interface_valid = 0;
    aica.clear_on_doorbell = 1;
    aica.is_180c = 0;
    aica.is_manatee = 0;
    kr_voice_forget();
}

uint32_t kr_aica_control_read(void) {
    return aica.reset;
}

/* Measured AUDIO64 interface layouts. The doorbell, request-ring and
 * first-free offsets in the interface header agree in both; the response
 * and playback-position buffers sit elsewhere, and each driver publishes
 * its own first-free word when its reset handler runs:
 *
 *   AUDIO64 1.90h.2 (19,180 bytes): response 0xBEC,  positions 0xC34
 *   AUDIO64 1.80c.2 (20,732 bytes): response 0x14A8, positions 0x14F0
 *
 * Both publish 0x30040 (1.80c.2: stores of the literal at driver
 * 0x144-0x154, to 0xEC and its own 0xB408) and drain the request ring on
 * startup so reloading over dirty sound RAM (such as after MANATEE.DRV's
 * sdMemClear "SEGA" fill) leaves every slot free.
 * Do not assume other drivers share a table or allocation boundary. */
static const struct { uint32_t response, positions, first_free; }
    audio64_layouts[] = {
        { 0xBECu,  0xC34u,  0x30040u },
        { 0x14A8u, 0x14F0u, 0x30040u },
    };

void kr_aica_control_write(uint32_t value) {
    unsigned was_reset = aica.reset;
    aica.reset = value & 1u;
    if (aica.reset) {
        kr_voice_end();
        invalidate_interface();
        return;
    }
    if (!was_reset || !aica.ram) return;
    uint8_t *ram = aica.ram;
    /* MANATEE.DRV (1999.03.18, 33,536-byte ARM binary): header at 0xC4..0xD0
     * places its status block at 0x13600, doorbell at 0x13400, ring at 0x13200
     * and leaves 0xEC zero. On release (driver 0x043C and 0x0170-0x0184) it
     * zeroes 0x13000..0x17FFF, sets 0x13474 = 0xFF, 0x13408 = 0x18000 and
     * writes "SEGA" to 0x00F8. */
    if (load32(ram + IF_VOICE_AREA) == MANATEE_VOICE_AREA &&
        load32(ram + IF_DOORBELL) == MANATEE_DOORBELL &&
        load32(ram + IF_REQUEST_RING) == MANATEE_RING &&
        load32(ram + IF_FIRST_FREE) == 0) {
        memset(ram + MANATEE_WORK_START, 0, MANATEE_WORK_SIZE);
        wrote(ram + MANATEE_WORK_START, MANATEE_WORK_SIZE);
        ram[0x13474u] = 0xFFu;
        wrote(ram + 0x13474u, 1);
        store32(ram + 0x13408u, 0x18000u);
        store32(ram + IF_MANATEE_READY, MANATEE_SEGA);
        aica.is_manatee = 1;
        aica.doorbell = MANATEE_DOORBELL;
        aica.ring = MANATEE_RING;
        aica.voice_area = MANATEE_VOICE_AREA;
        aica.interface_valid = 1;
        memset(aica.manatee_vol, 0x80, sizeof aica.manatee_vol);
        memset(aica.manatee_pan, 0x80, sizeof aica.manatee_pan);
        memset(aica.manatee_base_pan, 0, sizeof aica.manatee_base_pan);
        memset(aica.manatee_atten, 0, sizeof aica.manatee_atten);
        return;
    }
    if (load32(ram + IF_DOORBELL) != 0xB400u ||
        load32(ram + IF_REQUEST_RING) != 0xB200u ||
        load32(ram + IF_FIRST_FREE) != 0) return;
    uint32_t first_free = 0;
    for (unsigned i = 0; i < sizeof audio64_layouts / sizeof *audio64_layouts; i++)
        if (load32(ram + IF_RESPONSE) == audio64_layouts[i].response &&
            load32(ram + IF_POSITIONS) == audio64_layouts[i].positions) {
            first_free = audio64_layouts[i].first_free;
        }
    if (!first_free) return;
    store32(ram + IF_FIRST_FREE, first_free);
    aica.responses = load32(ram + IF_RESPONSE);
    aica.positions = load32(ram + IF_POSITIONS);
    aica.is_180c = aica.responses == 0x14A8u;
    memset(ram + aica.positions, 0, CHANNELS * 4u);
    wrote(ram + aica.positions, CHANNELS * 4u);
    memset(ram + 0xB200u, 0, RING_SIZE);
    wrote(ram + 0xB200u, RING_SIZE);
    store32(ram + 0xB400u, 0);
}

/* What the driver leaves the disc input at when it starts, and on request 0x3E: both
 * sends off, the pans at opposite ends. A game sets both before it plays a track. */
static void mix_cd_defaults(void) {
    kr_mixer_cd_send(0, 0);
    kr_mixer_cd_pan(0x0F, 0x1F);
}

/* One event when a playing voice reaches a position */
static void arm_marker(unsigned channel, uint32_t marker) {
    if (aica.responses) kr_voice_mark(channel, marker);
}

/* What the driver would do with a request: the voices know where they are, and the mixer makes them heard (kr_voice.h). */
static void complete_request(const uint8_t packet[RING_ENTRY_SIZE]) {
    /* The driver dispatches on byte 0 alone (1.80c.2: `ands r0, r0, #0xff`
     * at driver 0x3A74; 1.90h.2's loop reads the same ready byte). Some
     * hosts write 0xFF in byte 1; the driver clears but never reads it. */
    unsigned channel = packet[2];
    uint32_t words[4];
    memcpy(words, packet, sizeof words);
    kr_mixer_render(kr_audio_tick());          /* everything up to this request sounds first */
    switch (packet[0]) {
    case 0x35:
        aica.cd_volume[0] = packet[2];
        aica.cd_volume[1] = packet[3];
        kr_voice_disc_level(packet[2], packet[3]);
        break;
    case 0x36:
        aica.cd_pan[0] = packet[2];
        aica.cd_pan[1] = packet[3];
        kr_voice_disc_side(packet[2], packet[3]);
        break;
    case 0x3E:                         /* setup */
        /* AUDIO64 1.80c.2 (0x3D00) writes 0x1F0F/0x1F1F (direct send 15,15);
         * 1.90h.2 (0x3454) leaves both sends off (0,0) until 0x35 arrives. */
        mix_cd_defaults();
        if (aica.is_180c) kr_mixer_cd_send(15, 15);
        break;
    case 0x90: {                       /* digital open: the pitch's high byte comes first */
        unsigned pitch = (unsigned)packet[13] << 8 | packet[14];
        kr_voice_open(channel, words[1], words[2], packet[12], (int)(pitch >> 11), pitch);
        break;
    }
    case 0x91: kr_voice_close(channel); break;
    case 0x92: arm_marker(channel, words[1]); break;
    case 0x93:                         /* play: word 2 bit 0 loops, word 3 may carry loop points */
        kr_voice_start(channel, words[2] & 1u, words[3] & 0xFFFFu, words[3] >> 16);
        break;
    case 0xAD:                         /* start an effect: level, pan and send, then that play, */
        if (aica.is_180c) {            /* looping when word 3 is set, and an event if asked for */
            /* 1.80c.2 (0x4868): byte 3 is 4-bit DISDL, byte 4 is pan; byte 10 is unused. */
            kr_voice_send(channel, packet[3] & 15u);
            kr_voice_side(channel, packet[4]);
        } else {
            kr_voice_level(channel, packet[3]);
            kr_voice_side(channel, packet[4]);
            kr_voice_send(channel, packet[10]);
        }
        kr_voice_start(channel, words[3] != 0, words[3] & 0xFFFFu, words[3] >> 16);
        if (words[2] & 0xFFFFu) arm_marker(channel, words[2] & 0xFFFFu);
        if ((packet[6] | packet[7]) && aica.unknown_diagnostics < UNKNOWN_DIAG_LIMIT) {
            aica.unknown_diagnostics++;    /* the driver would bend the pitch of this one play */
            fprintf(stderr, "katana-recomp: AICA request 00ad with a pitch offset %02x%02x is not handled\n",
                    packet[6], packet[7]);
        }
        break;
    case 0x94: kr_voice_stop(channel); break;
    case 0x95:
        /* 1.80c.2 (0x46D0) writes DSP effect send only (unmodelled); 1.90h.2
         * (0x4010) carries direct send in byte 5. */
        if (!aica.is_180c) kr_voice_send(channel, packet[5]);
        break;
    case 0x96:
        /* AUDIO64 1.80c.2 (0x4720) writes 4-bit direct send (DISDL), leaving
         * TL at 0; 1.90h.2 (0x4078) writes 8-bit TL attenuation. */
        if (aica.is_180c) kr_voice_send(channel, packet[3] & 15u);
        else kr_voice_level(channel, packet[3]);
        break;
    case 0x97: kr_voice_side(channel, packet[3]); break;
    case 0x30:                         /* [start, end), in samples */
        if (words[2] <= 0xFFFFu) kr_voice_loop(channel, words[1], words[2]);
        break;
    case 0xAC: kr_voice_pitch(channel, (int)words[2], words[1]); break;    /* without losing sample phase */
    case 0x9C: case 0x9D: {            /* a mask of voices, started or stopped together */
        uint64_t mask = (uint64_t)words[1] << 32 | words[2];
        for (unsigned i = 0; i < CHANNELS; i++, mask >>= 1) {
            if (!(mask & 1u)) continue;
            if (packet[0] == 0x9C) kr_voice_start_again(i, packet[2] & 1u);
            else kr_voice_stop(i);
        }
        break;
    }
    default:
        /* Unknown requests still complete at the transport layer. Bound diagnostics
         * by count, rather than host time, to keep execution deterministic. */
        if (aica.unknown_diagnostics < UNKNOWN_DIAG_LIMIT) {
            aica.unknown_diagnostics++;
            fprintf(stderr, "katana-recomp: unhandled AICA request %04x\n",
                    (unsigned)packet[0]);
        }
        break;
    }
}

/* ---- Manatee (MANATEE.DRV 1999.03.18) PCM stream protocol -------------------------------- */

/* Measured at driver 0x7D20-0x7D40: TL = clamp(atten + 256 - 2 * vol, 0, 255). */
static unsigned manatee_tl(unsigned atten, unsigned vol) {
    int tl = (int)atten + 256 - 2 * (int)vol;
    return tl < 0 ? 0u : tl > 255 ? 255u : (unsigned)tl;
}

/* Measured at driver 0x7D60-0x7D90 with tables 0x7CF4 (DIPAN -> linear 0..31)
 * and 0x7CD4 (linear 0..31 -> DIPAN). */
static unsigned manatee_dipan(unsigned base_dipan, unsigned pan) {
    int base_lin = base_dipan < 16u ? 16 + (int)base_dipan : 31 - (int)base_dipan;
    int lin = base_lin + (int)(pan >> 2) - 32;
    if (lin < 0) lin = 0;
    if (lin > 31) lin = 31;
    return lin < 16 ? (unsigned)(31 - lin) : (unsigned)(lin - 16);
}

static void manatee_start_half(unsigned ch, unsigned bank, unsigned fmt,
                               unsigned atten, unsigned pitch, unsigned base_dipan) {
    uint32_t entry = MANATEE_BANK_TABLE + bank * 8u;
    if (entry + 8u > AICA_RAM_SIZE) return;
    uint32_t addr = load32(aica.ram + entry);
    uint32_t bytes = load32(aica.ram + entry + 4u);
    if (!addr || !bytes || addr >= AICA_RAM_SIZE || bytes > AICA_RAM_SIZE - addr) return;

    unsigned mix_fmt;
    if (fmt == 0u) {
        if (bytes > 0x1F000u) bytes = 0x1F000u;
        mix_fmt = KR_MIXER_PCM16;
    } else if (fmt == 1u) {
        if (bytes > 0xF000u) bytes = 0xF000u;
        mix_fmt = KR_MIXER_PCM8;
    } else {
        if (bytes > 0x7000u) bytes = 0x7000u;
        mix_fmt = KR_MIXER_ADPCM_STREAM;
    }

    aica.manatee_base_pan[ch] = (uint8_t)base_dipan;
    aica.manatee_atten[ch] = (uint8_t)atten;
    kr_voice_open(ch, addr, bytes, mix_fmt, (int)(pitch >> 11), pitch);
    kr_voice_level(ch, manatee_tl(atten, aica.manatee_vol[ch]));
    kr_voice_pan(ch, manatee_dipan(base_dipan, aica.manatee_pan[ch]));
    kr_voice_send(ch, 15u);
    kr_voice_start(ch, 1, 0, 0);
    publish_manatee_voice(ch);
}

static int manatee_sounds(unsigned ch) {
    struct kr_voice_now v;
    kr_voice_look(ch, &v);
    return v.playing;
}

static void complete_manatee_request(const uint8_t packet[RING_ENTRY_SIZE]) {
    uint8_t command = packet[0];
    kr_mixer_render(kr_audio_tick());
    switch (command) {
    case 0x21: {                       /* PCM stream start (driver 0x5560 / 0x79BC) */
        unsigned port = packet[2] & 7u;
        unsigned fmt = (packet[2] >> 4) & 3u;
        int stereo = (packet[2] & 0x80u) != 0;
        unsigned atten = packet[3];
        unsigned pitch = (unsigned)packet[4] | ((unsigned)packet[5] << 8);
        manatee_start_half(port * 2u, packet[7], fmt, atten, pitch, stereo ? 0x1Fu : 0x00u);
        if (stereo)
            manatee_start_half(port * 2u + 1u, packet[8], fmt, atten, pitch, 0x0Fu);
        break;
    }
    case 0x22: {                       /* PCM stream stop (driver 0x5638) */
        unsigned port = packet[2] & 7u;
        for (unsigned half = 0; half < 2u; half++) {
            unsigned ch = port * 2u + half;
            kr_voice_stop(ch);
            publish_manatee_voice(ch);
        }
        break;
    }
    case 0x25: {                       /* PCM volume (driver 0x567C / 0x6E14) */
        unsigned port = packet[2] & 7u;
        if (packet[2] & 0x20u) {
            unsigned ch = port * 2u;
            aica.manatee_vol[ch] = packet[3];
            if (manatee_sounds(ch)) kr_voice_level(ch, manatee_tl(aica.manatee_atten[ch], packet[3]));
        }
        if (packet[2] & 0x10u) {
            unsigned ch = port * 2u + 1u;
            aica.manatee_vol[ch] = packet[7];
            if (manatee_sounds(ch)) kr_voice_level(ch, manatee_tl(aica.manatee_atten[ch], packet[7]));
        }
        break;
    }
    case 0x26: {                       /* PCM pan (driver 0x56B0 / 0x6E9C) */
        unsigned port = packet[2] & 7u;
        if (packet[2] & 0x20u) {
            unsigned ch = port * 2u;
            aica.manatee_pan[ch] = packet[3];
            if (manatee_sounds(ch)) kr_voice_pan(ch, manatee_dipan(aica.manatee_base_pan[ch], packet[3]));
        }
        if (packet[2] & 0x10u) {
            unsigned ch = port * 2u + 1u;
            aica.manatee_pan[ch] = packet[7];
            if (manatee_sounds(ch)) kr_voice_pan(ch, manatee_dipan(aica.manatee_base_pan[ch], packet[7]));
        }
        break;
    }
    case 0x2E: {                       /* PCM parameter reset (driver 0x5890 / 0x80E0) */
        unsigned first = packet[2] == 0xFFu ? 0u : (packet[2] & 7u) * 2u;
        unsigned count = packet[2] == 0xFFu ? MANATEE_CHANNELS : 2u;
        for (unsigned ch = first; ch < first + count; ch++) {
            aica.manatee_vol[ch] = 0x80u;
            aica.manatee_pan[ch] = 0x80u;
        }
        break;
    }
    default:
        if (aica.unknown_diagnostics < UNKNOWN_DIAG_LIMIT) {
            aica.unknown_diagnostics++;
            fprintf(stderr, "katana-recomp: unhandled Manatee request %02x\n",
                    (unsigned)command);
        }
        break;
    }
}

static void consume_manatee_requests(void) {
    /* Driver 0x4948-0x498C: scan all 32 slots from 0, clear byte 0 of each
     * consumed slot, then clear doorbell byte at 0x13400. */
    for (unsigned slot = 0; slot < RING_ENTRIES; slot++) {
        uint8_t *entry = aica.ram + aica.ring + slot * RING_ENTRY_SIZE;
        if (entry[0] == 0) continue;
        uint8_t packet[RING_ENTRY_SIZE];
        memcpy(packet, entry, RING_ENTRY_SIZE);
        if (log_requests) {
            fprintf(stderr, "katana-recomp: manatee request cycle=%llu", (unsigned long long)kr_cycles);
            for (unsigned i = 0; i < RING_ENTRY_SIZE; i += 4) fprintf(stderr, " %08x", load32(packet + i));
            fputc('\n', stderr);
        }
        complete_manatee_request(packet);
        entry[0] = 0;
        wrote(entry, 1);
    }
    aica.ram[aica.doorbell] = 0;
    wrote(aica.ram + aica.doorbell, 1);
}

static void consume_requests(void) {
    if (aica.clear_on_doorbell) {
        /* Initially entry 0 is the producer's first slot and every later slot is
         * uninitialised. Keep the current entry and all non-status payload bytes. */
        clear_ring_except_consumer();
        aica.clear_on_doorbell = 0;
    }

    /* At most one pass is possible without a producer notification. The copied packet
     * remains available to command handlers after only its low16 status is cleared. */
    for (unsigned n = 0; n < RING_ENTRIES; n++) {
        uint8_t *entry = aica.ram + aica.ring + aica.consumer * RING_ENTRY_SIZE;
        if (entry[0] == 0 && entry[1] == 0) break;

        uint8_t packet[RING_ENTRY_SIZE];
        memcpy(packet, entry, RING_ENTRY_SIZE);
        if (log_requests) {
            fprintf(stderr, "katana-recomp: sound request cycle=%llu", (unsigned long long)kr_cycles);
            for (unsigned i = 0; i < RING_ENTRY_SIZE; i += 4) fprintf(stderr, " %08x", load32(packet + i));
            fputc('\n', stderr);
        }
        complete_request(packet);
        entry[0] = 0;
        entry[1] = 0;
        wrote(entry, 2);
        aica.consumer = (aica.consumer + 1u) & (RING_ENTRIES - 1u);
    }
}

/* The sound interface's part of a save state: all of it but the pointer to sound memory. */
static size_t state_size(void *user) { (void)user; return sizeof aica; }
static void state_save(void *user, uint8_t *out) {
    (void)user;
    struct sound_interface copy = aica;
    copy.ram = NULL;
    memcpy(out, &copy, sizeof copy);
}
static int state_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    if (size != sizeof aica) return 0;
    if (apply) {
        uint8_t *ram = aica.ram;
        memcpy(&aica, in, sizeof aica);
        aica.ram = ram;
    }
    return 1;
}

void kr_aica_reset(uint8_t *ram) {
    log_requests = getenv("KR_LOG_AICA") != NULL;    /* every request the driver is sent, as four words */
    memset(&aica, 0, sizeof aica);
    kr_voice_reset(ram);
    mix_cd_defaults();
    aica.ram = ram;
    aica.clear_on_doorbell = 1;
    kr_state_part("aica", &(kr_state_code){state_size, state_save, state_load, NULL}, KR_STATE_GAME);
}

int kr_aica_write(uint32_t off, uint32_t size, uint32_t v) {
    if (!aica.ram || (size != 1 && size != 2 && size != 4) || off > AICA_RAM_SIZE - size)
        return 0;

    /* A game refills a stream's buffer close behind the playing position, so what was
     * there has to be mixed before this store replaces it. */
    kr_mixer_render(kr_audio_tick());

    /* While reset is asserted the host is free to replace the whole image.
     * Its data must not be mistaken for requests, even at the old doorbell. */
    if (aica.reset) return 0;
    if ((off < IF_DOORBELL + 4u && off + size > IF_DOORBELL) ||
        (off < IF_REQUEST_RING + 4u && off + size > IF_REQUEST_RING) ||
        (off < IF_POSITIONS + 4u && off + size > IF_POSITIONS)) {
        invalidate_interface();
        return 0;
    }
    if (aica.is_manatee) {
        if (off == aica.doorbell && (size == 1u || size == 4u) && (v & 0xFFu) != 0) {
            consume_manatee_requests();
            return 1;
        }
        return 0;
    }
    if (size != 4u || v != DOORBELL_VALUE) return 0;
    uint32_t doorbell = load32(aica.ram + IF_DOORBELL);
    uint32_t ring = load32(aica.ram + IF_REQUEST_RING);
    if (off != doorbell) return 0;
    if (!valid_interface(doorbell, ring)) {
        invalidate_interface();
        return 0;
    }

    store32(aica.ram + doorbell, v);

    if (!aica.interface_valid || aica.doorbell != doorbell || aica.ring != ring) {
        aica.consumer = 0;
        aica.doorbell = doorbell;
        aica.ring = ring;
        aica.clear_on_doorbell = 1;
        aica.interface_valid = 1;
    }
    consume_requests();
    return 1;
}

void kr_aica_get_cd_state(uint8_t volume[2], uint8_t pan[2]) {
    if (volume) {
        volume[0] = aica.cd_volume[0];
        volume[1] = aica.cd_volume[1];
    }
    if (pan) {
        pan[0] = aica.cd_pan[0];
        pan[1] = aica.cd_pan[1];
    }
}

void kr_aica_finish_audio(void) {
    kr_mixer_render(kr_audio_tick());
}
