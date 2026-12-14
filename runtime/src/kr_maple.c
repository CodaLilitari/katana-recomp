/* Minimal generic Maple controller, implemented from the public protocol documentation
 * cited in docs/maple.md. No peripheral SDK code is used.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "kr/kr_maple.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAPLE_PORT_A       0x20u
#define MAPLE_FUNCTION     0x01000000u /* controller function code in host memory */
#define MAPLE_START        0x0008u
#define MAPLE_NO_RESPONSE  0xFFFFFFFFu
#define MAPLE_MAX_CHANGES  1024u

static uint16_t buttons;
static uint8_t stick_x = 0x80u, stick_y = 0x80u, trigger_l, trigger_r;
static int start_once = -1;
static struct {
    uint64_t frame;
    uint16_t pressed;
} script[MAPLE_MAX_CHANGES];
static unsigned script_count;
#ifdef KR_TRACE
static unsigned last_change;
#endif

static unsigned script_error(unsigned entry, const char *reason) {
    fprintf(stderr, "katana-recomp: ignoring KR_MAPLE_SCRIPT at entry %u (%s)\n",
            entry, reason);
    return 0;
}

/* Publish a nonzero count only after validating the entire schedule. */
static unsigned parse_script(const char *p) {
    unsigned count = 0;
    if (!p) return 0;
    for (;;) {
        unsigned entry = count + 1;
        if (count == MAPLE_MAX_CHANGES)
            return script_error(entry, "too many changes");
        if (*p < '0' || *p > '9')
            return script_error(entry, "expected decimal frame");
        uint64_t frame = 0;
        do {
            unsigned digit = (unsigned)(*p++ - '0');
            if (frame > (UINT64_MAX / KR_FRAME_CYCLES - digit) / 10u)
                return script_error(entry, "frame exceeds virtual clock range");
            frame = frame * 10u + digit;
        } while (*p >= '0' && *p <= '9');
        if (count && frame <= script[count - 1].frame)
            return script_error(entry, "frames must be strictly increasing");
        if (*p != ':') return script_error(entry, "expected ':' after frame");
        p++;

        unsigned mask = 0, digits = 0;
        while (*p && *p != ',') {
            unsigned digit;
            if (*p >= '0' && *p <= '9') digit = (unsigned)(*p - '0');
            else if (*p >= 'a' && *p <= 'f') digit = (unsigned)(*p - 'a') + 10u;
            else if (*p >= 'A' && *p <= 'F') digit = (unsigned)(*p - 'A') + 10u;
            else return script_error(entry, "expected hexadecimal button mask");
            if (++digits > 4) return script_error(entry, "mask exceeds four hex digits");
            mask = mask * 16u + digit;
            p++;
        }
        if (!digits) return script_error(entry, "missing button mask");
        script[count].frame = frame;
        script[count].pressed = (uint16_t)mask;
        count++;
        if (!*p) return count;
        p++;
    }
}

static void load_inputs(void) {
    start_once = getenv("KR_MAPLE_START") != NULL;
    script_count = parse_script(getenv("KR_MAPLE_SCRIPT"));
#ifdef KR_TRACE
    last_change = 0;
#endif
}

void kr_maple_reset(void) {
    buttons = 0;
    stick_x = stick_y = 0x80u;
    trigger_l = trigger_r = 0;
    load_inputs();
}

/* Find the last change at or before this frame, independent of poll order. */
static uint16_t scripted_buttons(void) {
    uint64_t frame = kr_cycles / KR_FRAME_CYCLES;
    unsigned lo = 0, hi = script_count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (script[mid].frame <= frame) lo = mid + 1;
        else hi = mid;
    }
#ifdef KR_TRACE
    if (lo && lo != last_change)
        fprintf(stderr, "katana-recomp: Maple frame %llu sampled script entry %u (0x%04X)\n",
                (unsigned long long)frame, lo, (unsigned)script[lo - 1].pressed);
    last_change = lo;
#endif
    return lo ? script[lo - 1].pressed : 0;
}

void kr_maple_set_buttons(uint16_t pressed) {
    buttons = pressed;
}

void kr_maple_set_analog(uint8_t x, uint8_t y, uint8_t left_trigger, uint8_t right_trigger) {
    stick_x = x;
    stick_y = y;
    trigger_l = left_trigger;
    trigger_r = right_trigger;
}

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t bswap32(uint32_t v) {
    return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24;
}

static void padded_text(uint8_t *dst, size_t size, const char *text) {
    size_t n = strlen(text);
    if (n > size) n = size;
    memset(dst, ' ', size);
    memcpy(dst, text, n);
}

static void write_info(kr_ctx *c, uint32_t recv, unsigned words) {
    uint8_t info[192];
    memset(info, 0, sizeof info);

    /* Multi-byte fields in these structures are big-endian on the wire. */
    put_be32(info, 0x00000001u);       /* controller function mask */
    put_be32(info + 4, 0x000F06FEu);   /* standard controller definition */
    info[16] = 0xFFu;                  /* all regions */
    info[17] = 0;                      /* connection direction */
    padded_text(info + 18, 30, "Dreamcast Controller");
    padded_text(info + 48, 60, "katana-recomp generic controller");
    put_be16(info + 108, 50);          /* standby: 5.0 mA */
    put_be16(info + 110, 200);         /* maximum: 20.0 mA */
    if (words == 48)
        padded_text(info + 112, 80, "Version 1.000, generic digital and analog controller");

    for (unsigned i = 0; i < words; i++) {
        const uint8_t *p = info + 4u * i;
        uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8 |
                     (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        kr_write32(c, recv + 4u + 4u * i, v);
    }
}

static void respond(kr_ctx *c, uint32_t recv, uint32_t request,
                    uint32_t command, uint32_t payload_words) {
    uint32_t recipient = (request >> 8) & 0xFFu;
    uint32_t header = command << 24 | recipient << 16 |
                      MAPLE_PORT_A << 8 | payload_words;
    kr_write32(c, recv, bswap32(header));
}

void kr_maple_frame(kr_ctx *c, uint32_t desc) {
    uint32_t recv = kr_read32(c, desc + 4);
    uint32_t request = bswap32(kr_read32(c, desc + 8));
    uint32_t command = request >> 24;
    uint32_t words = request & 0xFFu;

    /* A truncated Get Condition must not take its function word from the
     * next DMA descriptor or use up the scripted Start press. */
    if (((request >> 16) & 0xFFu) != MAPLE_PORT_A ||
        (kr_read32(c, desc) & 0xFFu) != words ||
        (command == 0x09u && words != 1u)) {
        kr_write32(c, recv, MAPLE_NO_RESPONSE);
        return;
    }

    switch (command) {
    case 0x01:                              /* Device Info Request */
        respond(c, recv, request, 0x05, 28);
        write_info(c, recv, 28);
        break;
    case 0x02:                              /* Extended Device Info Request */
        respond(c, recv, request, 0x06, 48);
        write_info(c, recv, 48);
        break;
    case 0x03:                              /* Reset */
    case 0x04:                              /* Shutdown */
        respond(c, recv, request, 0x07, 0);
        break;
    case 0x09: {                            /* Get Condition */
        uint32_t function = kr_read32(c, desc + 12);
        if (function != MAPLE_FUNCTION) {
            respond(c, recv, request, 0xFE, 0);
            break;
        }

        uint16_t sample = buttons;
        if (start_once < 0) load_inputs(); /* standalone use without runtime init */
        if (script_count) sample |= scripted_buttons();
        if (start_once) {
            sample |= MAPLE_START;
#ifdef KR_TRACE
            fprintf(stderr, "katana-recomp: Maple Start supplied on port A\n");
#endif
            start_once = 0;                /* exactly one scripted poll */
        }
        respond(c, recv, request, 0x08, 3);
        kr_write32(c, recv + 4, MAPLE_FUNCTION);
        /* Condition bytes in order: buttons (two), right trigger, left trigger, then
         * stick X, stick Y and the unused second stick. */
        kr_write32(c, recv + 8, (uint32_t)(uint16_t)~sample |
                                (uint32_t)trigger_r << 16 | (uint32_t)trigger_l << 24);
        kr_write32(c, recv + 12, 0x80800000u | (uint32_t)stick_y << 8 | stick_x);
        break;
    }
    default:
        respond(c, recv, request, 0xFD, 0);
        break;
    }
}
