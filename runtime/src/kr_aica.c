/* Generic native AICA/Shinobi request-ring transport, based on observed host
 * protocol behaviour. No peripheral SDK code is used.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_aica.h"
#include "kr/kr.h"
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"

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
#define CHANNELS            64u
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

typedef struct {
    uint64_t tick;
    uint32_t position, phase, step;
    uint32_t length, start, end, marker, loops;
    int loop, playing;
} voice;

static struct sound_interface {
    uint8_t *ram;
    uint32_t doorbell;
    uint32_t ring;
    uint32_t positions;
    uint32_t voice_area;
    unsigned reset;
    uint32_t responses, enabled, pending;
    unsigned producer, published;
    uint64_t armed, ready;
    voice voices[CHANNELS];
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

/* AICA output ticks from absolute virtual time. Splitting seconds off first
 * avoids overflow even when the cycle counter is close to UINT64_MAX. */
static uint64_t audio_tick(void) { return kr_audio_tick(); }

/* One sample at natural pitch = 1024 fine steps, shifted by eight to
 * preserve fractional phase even at octave -8. */
#define PHASE_ONE (1u << 18)

static uint32_t pitch_step(unsigned octave, unsigned fine) {
    return (1024u + (fine & 1023u)) << ((octave & 15u) ^ 8u);
}

static void advance(voice *v) {
    if (!v->playing) return;
    uint64_t now = audio_tick();
    uint64_t elapsed = now - v->tick;
    v->tick = now;
    uint64_t phase = (elapsed % PHASE_ONE) * v->step + v->phase;
    uint64_t next = v->position + (elapsed / PHASE_ONE) * v->step + phase / PHASE_ONE;
    v->phase = (uint32_t)(phase % PHASE_ONE);
    if (v->marker) {
        /* Test the unwrapped advance, including crossings between polls.
         * The full-length marker fires at the wrap to the loop start. */
        uint32_t target = v->marker;
        if (target <= v->position && v->loop) target += v->end - v->start;
        if (next >= target) {
            uint64_t bit = UINT64_C(1) << (v - aica.voices);
            aica.ready |= bit;
            aica.armed &= ~bit;
            v->marker = 0;
        }
    }
    if (next >= v->end) {
        if (v->loop) {
            uint64_t span = v->end - v->start;
            uint64_t over = next - v->end;
            v->loops += (uint32_t)(over / span + 1u);
            next = v->start + over % span;
        } else {
            next = v->end;
            v->playing = 0;
        }
    }
    v->position = (uint32_t)next;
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
    voice *v = &aica.voices[ch];
    uint32_t base = MANATEE_STRUCTS + ch * MANATEE_STRUCT_SIZE;
    aica.ram[base] = v->playing ? 1u : 0u;
    wrote(aica.ram + base, 1);
    if (v->playing) {
        store32(aica.ram + base + 12u, v->loops);
        store32(aica.ram + base + 20u, v->loops * v->length + v->position);
        store32(aica.ram + base + 24u, v->position);
    }
}

void kr_aica_before_read(uint32_t off, uint32_t size) {
    if (aica.is_manatee && !aica.reset && size && size <= 4u &&
        off >= MANATEE_STRUCTS &&
        off < MANATEE_STRUCTS + MANATEE_CHANNELS * MANATEE_STRUCT_SIZE) {
        unsigned ch = (off - MANATEE_STRUCTS) / MANATEE_STRUCT_SIZE;
        advance(&aica.voices[ch]);
        publish_manatee_voice(ch);
        return;
    }
    if (!aica.positions || off < aica.positions ||
        off >= aica.positions + CHANNELS * 4u || !size || size > 4u) return;
    unsigned channel = (off - aica.positions) / 4u;
    voice *v = &aica.voices[channel];
    advance(v);
    store32(aica.ram + aica.positions + 4u * channel, v->position);
}

void kr_aica_poll(void) {
    kr_mixer_render(audio_tick());
    if (!aica.responses || !(aica.armed | aica.ready)) return;
    for (unsigned i = 0; i < CHANNELS; i++) {
        uint64_t bit = UINT64_C(1) << i;
        if (aica.armed & bit) advance(&aica.voices[i]);
        if (!(aica.ready & bit)) continue;
        /* Reserve one byte so that a full queue cannot look empty. Keep
         * any excess notifications pending until the host acknowledges. */
        if (aica.published == RESPONSE_BYTES - 1u) continue;
        aica.ready &= ~bit;
        aica.ram[aica.responses + aica.producer] = (uint8_t)i;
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
    aica.armed = aica.ready = 0;
    aica.positions = 0;
    aica.voice_area = 0;
    aica.interface_valid = 0;
    aica.clear_on_doorbell = 1;
    aica.is_180c = 0;
    aica.is_manatee = 0;
    memset(aica.voices, 0, sizeof aica.voices);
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
        if (kr_mixer_active()) {
            kr_mixer_render(audio_tick());
            for (unsigned i = 0; i < CHANNELS; i++) {
                if (kr_mixer_playing(i)) kr_mixer_key_off(i);
                kr_mixer_close(i);
            }
        }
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

static void open_voice(voice *v, const uint8_t *packet) {
    memset(v, 0, sizeof *v);
    uint32_t bytes = load32(packet + 8);
    /* Native banks supply an offset. Movie streams supply an SH-4 alias. */
    uint32_t addr = load32(packet + 4);
    if (addr >= AICA_RAM_SIZE) {
        if (addr >= 0xE0000000u) return;
        addr &= 0x1FFFFFFFu;
        if (addr < 0x00800000u) return;
        addr -= 0x00800000u;
    }
    if (!bytes || bytes > AICA_RAM_SIZE || addr > AICA_RAM_SIZE - bytes) return;
    switch (packet[12]) {
    case 0: v->length = bytes / 2u; break;    /* PCM16 */
    case 1: v->length = bytes; break;         /* PCM8 */
    case 2: case 3: v->length = bytes * 2u; break;  /* ADPCM */
    default: return;
    }
    v->end = v->length;
    unsigned pitch = (unsigned)packet[13] << 8 | packet[14];
    v->step = pitch_step(pitch >> 11, pitch);
}

static void disarm(voice *v) {
    uint64_t bit = UINT64_C(1) << (v - aica.voices);
    aica.armed &= ~bit;
    aica.ready &= ~bit;
    v->marker = 0;
}

/* The driver's play: optional loop points in one word (start in the low half, end in the
 * high half), the loop flag as given, and the voice from its first sample. */
static void play_voice(voice *v, uint32_t points, int loop) {
    if (!v->length) return;
    disarm(v);
    uint32_t start = points & 0xFFFFu, end = points >> 16;
    if (points && start < end && end <= v->length) {
        v->start = start;
        v->end = end;
    }
    v->loop = loop != 0;
    v->tick = audio_tick();
    v->position = v->phase = 0;
    v->playing = 1;
}

/* Ask for one event when a playing voice reaches a position. */
static void arm_marker(voice *v, unsigned channel, uint32_t marker) {
    if (!aica.responses || !v->playing || marker <= v->start || marker > v->end) return;
    advance(v);
    if (!v->playing) return;
    v->marker = marker;
    aica.armed |= UINT64_C(1) << channel;
}

static void key_mask(const uint8_t *packet, int play) {
    uint64_t mask = (uint64_t)load32(packet + 4) << 32 | load32(packet + 8);
    for (unsigned i = 0; i < CHANNELS; i++, mask >>= 1) {
        voice *v = &aica.voices[i];
        if (!(mask & 1u) || !v->length) continue;
        disarm(v);
        if (play) {
            if (packet[2] == 0xFFu) v->loop = 1;
            v->tick = audio_tick();
            v->position = v->phase = 0;
        } else {
            advance(v);
        }
        v->playing = play;
    }
}

/* Where a sample is in sound memory. Banks give an offset, movie streams an SH-4 address. */
static uint32_t sound_offset(uint32_t addr) {
    if (addr < AICA_RAM_SIZE) return addr;
    if (addr >= 0xE0000000u) return UINT32_MAX;
    addr &= 0x1FFFFFFFu;
    return addr >= 0x00800000u && addr < 0x00800000u + AICA_RAM_SIZE ? addr - 0x00800000u : UINT32_MAX;
}

/* AUDIO64's pan runs from 0 (right) through 16 (centre) to 31 (left). Below 16 the driver
 * turns it round before it reaches the chip's scale, and sends 0 and 1 to the same end. */
static unsigned driver_pan(unsigned value) {
    value &= 31u;
    if (value >= 16u) return value;
    return value ? (16u - value) & 15u : 15u;
}

/* The disc's two channels each have a pan, 0 (left) through 64 (centre) to 127 (right).
 * The driver keeps the top five bits and folds them onto the chip's scale. */
static unsigned driver_cd_pan(unsigned value) {
    uint32_t pan = (value >> 2) - 16u;
    if (pan & 0x80000000u) pan = (pan ^ 0xFFu) + 0x10u;
    return pan & 31u;
}

/* What the driver leaves the disc input at when it starts, and on request 0x3E: both
 * sends off, the pans at opposite ends. A game sets both before it plays a track. */
static void mix_cd_defaults(void) {
    kr_mixer_cd_send(0, 0);
    kr_mixer_cd_pan(0x0F, 0x1F);
}

/* What the driver would make audible, handed to the mixer in the driver's own order.
 * The cursor model below is separate and unchanged: it decides what the game sees. */
static void mix_request(uint16_t command, const uint8_t packet[RING_ENTRY_SIZE]) {
    unsigned channel = packet[2];
    switch (command) {
    case 0x35: kr_mixer_cd_send((packet[2] & 0x7Fu) >> 3, (packet[3] & 0x7Fu) >> 3); break;
    case 0x36: kr_mixer_cd_pan(driver_cd_pan(packet[2]), driver_cd_pan(packet[3])); break;
    case 0x3E:
        /* AUDIO64 1.80c.2 (0x3D00) writes 0x1F0F/0x1F1F (direct send 15,15);
         * 1.90h.2 (0x3454) leaves both sends off (0,0) until 0x35 arrives. */
        if (aica.is_180c) {
            kr_mixer_cd_send(15, 15);
            kr_mixer_cd_pan(0x0F, 0x1F);
        } else {
            mix_cd_defaults();
        }
        break;
    case 0x90:
        kr_mixer_open(channel, sound_offset(load32(packet + 4)), load32(packet + 8), packet[12],
                      (unsigned)packet[13] << 8 | packet[14]);
        break;
    case 0x91: kr_mixer_close(channel); break;
    case 0x30: kr_mixer_loop_points(channel, load32(packet + 4) & 0xFFFFu, load32(packet + 8) & 0xFFFFu); break;
    case 0x94: kr_mixer_key_off(channel); break;
    case 0x96:
        /* AUDIO64 1.80c.2 (0x4720) writes 4-bit direct send (DISDL), leaving
         * TL at 0; 1.90h.2 (0x4078) writes 8-bit TL attenuation. */
        if (aica.is_180c) kr_mixer_send(channel, packet[3] & 15u);
        else kr_mixer_level(channel, packet[3]);
        break;
    case 0x97: kr_mixer_pan(channel, driver_pan(packet[3])); break;
    case 0xAC: kr_mixer_pitch(channel, load32(packet + 8), load32(packet + 4)); break;
    case 0x93: {                       /* play one channel */
        uint32_t loop = load32(packet + 12);
        if (loop) kr_mixer_loop_points(channel, loop & 0xFFFFu, loop >> 16);
        kr_mixer_key_on(channel, load32(packet + 8) & 1u);
        break;
    }
    case 0x95:
        /* 1.80c.2 (0x46D0) writes DSP effect send only (unmodelled); 1.90h.2
         * (0x4010) carries direct send in byte 5. */
        if (!aica.is_180c) kr_mixer_send(channel, packet[5]);
        break;
    case 0xAD: {                       /* level/send, pan, loop points and key-on in one request */
        uint32_t loop = load32(packet + 12);
        if (aica.is_180c) {
            /* 1.80c.2 (0x4868): byte 3 is 4-bit DISDL, byte 4 is pan; byte 10 is unused. */
            kr_mixer_send(channel, packet[3] & 15u);
            kr_mixer_pan(channel, driver_pan(packet[4]));
        } else {
            kr_mixer_level(channel, packet[3]);
            kr_mixer_pan(channel, driver_pan(packet[4]));
            kr_mixer_send(channel, packet[10]);
        }
        if (loop) kr_mixer_loop_points(channel, loop & 0xFFFFu, loop >> 16);
        kr_mixer_key_on(channel, loop != 0);
        break;
    }
    case 0x9C: case 0x9D: {
        uint64_t mask = (uint64_t)load32(packet + 4) << 32 | load32(packet + 8);
        for (unsigned i = 0; i < CHANNELS; i++, mask >>= 1) {
            if (!(mask & 1u)) continue;
            if (command == 0x9C) kr_mixer_key_on(i, packet[2] & 1u);
            else kr_mixer_key_off(i);
        }
        break;
    }
    }
}

static void complete_request(const uint8_t packet[RING_ENTRY_SIZE]) {
    /* The driver dispatches on byte 0 alone (1.80c.2: `ands r0, r0, #0xff`
     * at driver 0x3A74; 1.90h.2's loop reads the same ready byte). Some
     * hosts write 0xFF in byte 1; the driver clears but never reads it. */
    uint16_t command = packet[0];
    voice *v = packet[2] < CHANNELS ? &aica.voices[packet[2]] : NULL;
    if (kr_mixer_active()) {
        kr_mixer_render(audio_tick());         /* everything up to this request sounds first */
        mix_request(command, packet);
    }
    switch (command) {
    case 0x35:
        aica.cd_volume[0] = packet[2];
        aica.cd_volume[1] = packet[3];
        break;
    case 0x36:
        aica.cd_pan[0] = packet[2];
        aica.cd_pan[1] = packet[3];
        break;
    case 0x90:                         /* digital open */
        if (v) { disarm(v); open_voice(v, packet); }
        break;
    case 0x91:                         /* close */
        if (v) { disarm(v); memset(v, 0, sizeof *v); }
        break;
    case 0x92:                         /* request one position event */
        if (v) arm_marker(v, packet[2], load32(packet + 4));
        break;
    case 0x93:                         /* play: word 2 bit 0 loops, word 3 may carry loop points */
        if (v) play_voice(v, load32(packet + 12), load32(packet + 8) & 1u);
        break;
    case 0xAD:                         /* start an effect: level, pan and send, then that play */
        if (v) {                       /* looping when word 3 is set, and an event if asked for */
            uint32_t points = load32(packet + 12), marker = load32(packet + 8) & 0xFFFFu;
            play_voice(v, points, points != 0);
            if (marker) arm_marker(v, packet[2], marker);
        }
        if ((packet[6] | packet[7]) && aica.unknown_diagnostics < UNKNOWN_DIAG_LIMIT) {
            aica.unknown_diagnostics++;    /* the driver would bend the pitch of this one play */
            fprintf(stderr, "katana-recomp: AICA request 00ad with a pitch offset %02x%02x is not handled\n",
                    packet[6], packet[7]);
        }
        break;
    case 0x94:                         /* stop one channel */
        if (v) {
            advance(v);
            disarm(v);
            v->playing = 0;
        }
        break;
    case 0x30: {                       /* [start, end), in samples */
        uint32_t start = load32(packet + 4), end = load32(packet + 8);
        if (v && start < end && end <= v->length && end <= 0xFFFFu) {
            advance(v);
            disarm(v);
            v->start = start;
            v->end = end;
            v->loop = 1;
        }
        break;
    }
    case 0xAC:                         /* change pitch without losing sample phase */
        if (v) {
            advance(v);
            v->step = pitch_step(load32(packet + 8), load32(packet + 4));
        }
        break;
    case 0x9C: case 0x9D:              /* simultaneous key on/off */
        key_mask(packet, command == 0x9C);
        break;
    case 0x3E:                         /* setup */
    case 0x95: case 0x96: case 0x97:   /* sends, level and pan do not affect position */
        break;
    default:
        /* Unknown requests still complete at the transport layer. Bound diagnostics
         * by count, rather than host time, to keep execution deterministic. */
        if (aica.unknown_diagnostics < UNKNOWN_DIAG_LIMIT) {
            aica.unknown_diagnostics++;
            fprintf(stderr, "katana-recomp: unhandled AICA request %04x\n",
                    (unsigned)command);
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
    uint32_t samples;
    if (fmt == 0u) {
        if (bytes > 0x1F000u) bytes = 0x1F000u;
        samples = bytes / 2u;
        mix_fmt = KR_MIXER_PCM16;
    } else if (fmt == 1u) {
        if (bytes > 0xF000u) bytes = 0xF000u;
        samples = bytes;
        mix_fmt = KR_MIXER_PCM8;
    } else {
        if (bytes > 0x7000u) bytes = 0x7000u;
        samples = bytes * 2u;
        mix_fmt = KR_MIXER_ADPCM_STREAM;
    }
    if (!samples) return;

    voice *v = &aica.voices[ch];
    memset(v, 0, sizeof *v);
    v->length = v->end = samples;
    v->step = pitch_step(pitch >> 11, pitch);
    v->loop = 1;
    v->tick = audio_tick();
    v->playing = 1;
    aica.manatee_base_pan[ch] = (uint8_t)base_dipan;
    aica.manatee_atten[ch] = (uint8_t)atten;
    publish_manatee_voice(ch);

    if (kr_mixer_active()) {
        kr_mixer_open(ch, addr, bytes, mix_fmt, pitch);
        kr_mixer_level(ch, manatee_tl(atten, aica.manatee_vol[ch]));
        kr_mixer_pan(ch, manatee_dipan(base_dipan, aica.manatee_pan[ch]));
        kr_mixer_send(ch, 15u);
        kr_mixer_key_on(ch, 1);
    }
}

static void complete_manatee_request(const uint8_t packet[RING_ENTRY_SIZE]) {
    uint8_t command = packet[0];
    if (kr_mixer_active()) kr_mixer_render(audio_tick());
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
            voice *v = &aica.voices[ch];
            advance(v);
            v->playing = 0;
            publish_manatee_voice(ch);
            if (kr_mixer_active()) kr_mixer_key_off(ch);
        }
        break;
    }
    case 0x25: {                       /* PCM volume (driver 0x567C / 0x6E14) */
        unsigned port = packet[2] & 7u;
        if (packet[2] & 0x20u) {
            unsigned ch = port * 2u;
            aica.manatee_vol[ch] = packet[3];
            if (aica.voices[ch].playing && kr_mixer_active())
                kr_mixer_level(ch, manatee_tl(aica.manatee_atten[ch], packet[3]));
        }
        if (packet[2] & 0x10u) {
            unsigned ch = port * 2u + 1u;
            aica.manatee_vol[ch] = packet[7];
            if (aica.voices[ch].playing && kr_mixer_active())
                kr_mixer_level(ch, manatee_tl(aica.manatee_atten[ch], packet[7]));
        }
        break;
    }
    case 0x26: {                       /* PCM pan (driver 0x56B0 / 0x6E9C) */
        unsigned port = packet[2] & 7u;
        if (packet[2] & 0x20u) {
            unsigned ch = port * 2u;
            aica.manatee_pan[ch] = packet[3];
            if (aica.voices[ch].playing && kr_mixer_active())
                kr_mixer_pan(ch, manatee_dipan(aica.manatee_base_pan[ch], packet[3]));
        }
        if (packet[2] & 0x10u) {
            unsigned ch = port * 2u + 1u;
            aica.manatee_pan[ch] = packet[7];
            if (aica.voices[ch].playing && kr_mixer_active())
                kr_mixer_pan(ch, manatee_dipan(aica.manatee_base_pan[ch], packet[7]));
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
    kr_mixer_reset(ram, AICA_RAM_SIZE);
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
    kr_mixer_render(audio_tick());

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
    kr_mixer_render(audio_tick());
}
