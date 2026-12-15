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

#define MAPLE_PORT_A       0x20u       /* port A's main unit; B, C and D are 0x60, 0xA0, 0xE0 */
#define MAPLE_PORTS        4u
#define MAPLE_FUNCTION     0x01000000u /* controller function code in host memory */
#define MAPLE_START        0x0008u
#define MAPLE_NO_RESPONSE  0xFFFFFFFFu
#define MAPLE_MAX_CHANGES  1024u
#define MAPLE_MAX_WAITS    64u
#define NOT_YET            UINT64_MAX

/* What the host says each port's controller is doing. Port A always answers; B, C and D
 * answer once the host connects them, KR_MAPLE_PORTS counts them in, or the script
 * names them. */
static struct {
    uint16_t buttons;
    uint8_t x, y, left, right;
} host[MAPLE_PORTS] = {{0, 0x80u, 0x80u, 0, 0}, {0, 0x80u, 0x80u, 0, 0}, {0, 0x80u, 0x80u, 0, 0}, {0, 0x80u, 0x80u, 0, 0}};
static uint8_t host_connected[MAPLE_PORTS];
static unsigned env_ports;             /* KR_MAPLE_PORTS */
static unsigned script_ports;          /* ports the script names, as bits */
static int start_once = -1;
/* The script is parts. The first counts frames from the start of the run. Each later
 * part begins with a function to wait for, and counts from the frame the game enters
 * it: the first time it does so once the part before has begun. */
static struct {
    uint64_t frame;                 /* counted from where its part begins */
    uint16_t pressed;
    uint8_t part;
    uint8_t port;                   /* 0 to 3: A to D */
    uint8_t analog;                 /* the change also sets the stick and triggers */
    uint8_t x, y, left, right;
} script[MAPLE_MAX_CHANGES];
static unsigned script_count;
static uint32_t wait_for[MAPLE_MAX_WAITS];
static uint64_t part_begins[MAPLE_MAX_WAITS + 1];
static unsigned wait_count, waits_met;
uint32_t kr_maple_wait;
#ifdef KR_TRACE
static unsigned last_change[MAPLE_PORTS];
#endif

static unsigned script_error(unsigned entry, const char *reason) {
    fprintf(stderr, "katana-recomp: ignoring KR_MAPLE_SCRIPT at entry %u (%s)\n",
            entry, reason);
    wait_count = 0;
    script_ports = 0;
    return 0;
}

/* Publish a nonzero count only after validating the entire schedule. */
static unsigned parse_script(const char *p) {
    unsigned count = 0;
    uint64_t last[MAPLE_PORTS];            /* each port's last frame in the current part */
    unsigned seen = 0;                      /* ports with a change in the current part, as bits */
    wait_count = 0;
    script_ports = 0;
    if (!p) return 0;
    for (;;) {
        unsigned entry = count + wait_count + 1;
        if (*p == '@') {                    /* a function to wait for: one to eight hex digits */
#ifndef KR_TRACE
            return script_error(entry, "waiting for a function needs a trace build");
#else
            uint32_t address = 0;
            unsigned digits = 0;
            for (p++; *p && *p != ','; p++) {
                unsigned digit;
                if (*p >= '0' && *p <= '9') digit = (unsigned)(*p - '0');
                else if (*p >= 'a' && *p <= 'f') digit = (unsigned)(*p - 'a') + 10u;
                else if (*p >= 'A' && *p <= 'F') digit = (unsigned)(*p - 'A') + 10u;
                else return script_error(entry, "expected a hexadecimal function address");
                if (++digits > 8) return script_error(entry, "address exceeds eight hex digits");
                address = address << 4 | digit;
            }
            if (!address) return script_error(entry, "missing function address");
            if (wait_count == MAPLE_MAX_WAITS) return script_error(entry, "too many functions to wait for");
            wait_for[wait_count++] = address;
            seen = 0;                       /* a new part: each port's frames count afresh */
            if (!*p) return count;
            p++;
            continue;
#endif
        }
        if (count == MAPLE_MAX_CHANGES)
            return script_error(entry, "too many changes");
        unsigned port = 0;                  /* a change may name its port: B4000:0010 */
        if ((*p >= 'A' && *p <= 'D') || (*p >= 'a' && *p <= 'd'))
            port = (unsigned)((*p++ | 0x20) - 'a');
        if (*p < '0' || *p > '9')
            return script_error(entry, "expected decimal frame");
        uint64_t frame = 0;
        do {
            unsigned digit = (unsigned)(*p++ - '0');
            if (frame > (UINT64_MAX / KR_FRAME_CYCLES - digit) / 10u)
                return script_error(entry, "frame exceeds virtual clock range");
            frame = frame * 10u + digit;
        } while (*p >= '0' && *p <= '9');
        if ((seen >> port & 1u) && frame <= last[port])
            return script_error(entry, "frames must be strictly increasing");
        seen |= 1u << port;
        last[port] = frame;
        if (*p != ':') return script_error(entry, "expected ':' after frame");
        p++;

        unsigned mask = 0, digits = 0;
        while (*p && *p != ',' && *p != ':') {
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
        /* Optionally the stick and the triggers: eight hex digits, X Y left right. */
        uint32_t analog = 0;
        script[count].analog = *p == ':';
        if (*p == ':') {
            for (digits = 0, p++; *p && *p != ','; p++) {
                unsigned digit;
                if (*p >= '0' && *p <= '9') digit = (unsigned)(*p - '0');
                else if (*p >= 'a' && *p <= 'f') digit = (unsigned)(*p - 'a') + 10u;
                else if (*p >= 'A' && *p <= 'F') digit = (unsigned)(*p - 'A') + 10u;
                else return script_error(entry, "expected hexadecimal stick and triggers");
                if (++digits > 8) return script_error(entry, "stick and triggers exceed eight hex digits");
                analog = analog << 4 | digit;
            }
            if (digits != 8) return script_error(entry, "stick and triggers need eight hex digits");
        }
        script[count].x = (uint8_t)(analog >> 24);
        script[count].y = (uint8_t)(analog >> 16);
        script[count].left = (uint8_t)(analog >> 8);
        script[count].right = (uint8_t)analog;
        script[count].frame = frame;
        script[count].pressed = (uint16_t)mask;
        script[count].part = (uint8_t)wait_count;
        script[count].port = (uint8_t)port;
        script_ports |= 1u << port;
        count++;
        if (!*p) return count;
        p++;
    }
}

static void load_inputs(void) {
    start_once = getenv("KR_MAPLE_START") != NULL;
    const char *ports = getenv("KR_MAPLE_PORTS");
    env_ports = 1;
    if (ports && *ports) {
        if (ports[0] >= '1' && ports[0] <= '4' && !ports[1]) env_ports = (unsigned)(ports[0] - '0');
        else fprintf(stderr, "katana-recomp: ignoring KR_MAPLE_PORTS=%s (expected 1 to 4)\n", ports);
    }
    script_count = parse_script(getenv("KR_MAPLE_SCRIPT"));
    part_begins[0] = 0;
    for (unsigned i = 1; i <= MAPLE_MAX_WAITS; i++) part_begins[i] = NOT_YET;
    waits_met = 0;
    kr_maple_wait = wait_count ? wait_for[0] : 0;
#ifdef KR_TRACE
    memset(last_change, 0, sizeof last_change);
#endif
}

/* The game has entered the function the script was waiting for: its next part begins. */
void kr_maple_reached(void) {
    if (waits_met >= wait_count) {
        kr_maple_wait = 0;
        return;
    }
    uint64_t frame = kr_cycles / KR_FRAME_CYCLES;
    part_begins[waits_met + 1] = frame;
    fprintf(stderr, "katana-recomp: Maple frame %llu reached script wait %u (%08x)\n",
            (unsigned long long)frame, waits_met + 1, wait_for[waits_met]);
    waits_met++;
    kr_maple_wait = waits_met < wait_count ? wait_for[waits_met] : 0;
}

void kr_maple_reset(void) {
    for (unsigned p = 0; p < MAPLE_PORTS; p++) {
        host[p].buttons = 0;
        host[p].x = host[p].y = 0x80u;
        host[p].left = host[p].right = 0;
    }
    load_inputs();                          /* which ports the host connected is kept */
}

static unsigned scripted_change;     /* the change in force at the last poll: its place in the script, or 0 */

/* Find the port's last change at or before this frame, independent of poll order. Parts
 * can overlap in time; of two changes on one frame the later in the script holds. */
static uint16_t scripted_buttons(unsigned port) {
    uint64_t frame = kr_cycles / KR_FRAME_CYCLES, latest = 0;
    unsigned lo = 0;                        /* the change found: its place in the script, from 1 */
    for (unsigned i = 0; i < script_count; i++) {
        uint64_t begins = part_begins[script[i].part];
        if (begins == NOT_YET) break;       /* parts begin in order */
        if (script[i].port != port) continue;
        uint64_t at = begins + script[i].frame;      /* both are frame counts: no overflow */
        if (at <= frame && (!lo || at >= latest)) {
            latest = at;
            lo = i + 1;
        }
    }
#ifdef KR_TRACE
    if (lo && lo != last_change[port]) {
        if (port)
            fprintf(stderr, "katana-recomp: Maple frame %llu sampled script entry %u (0x%04X) on port %c\n",
                    (unsigned long long)frame, lo, (unsigned)script[lo - 1].pressed, 'A' + (int)port);
        else
            fprintf(stderr, "katana-recomp: Maple frame %llu sampled script entry %u (0x%04X)\n",
                    (unsigned long long)frame, lo, (unsigned)script[lo - 1].pressed);
    }
    last_change[port] = lo;
#endif
    scripted_change = lo;
    return lo ? script[lo - 1].pressed : 0;
}

void kr_maple_set_buttons(uint16_t pressed) {
    host[0].buttons = pressed;
}

void kr_maple_set_analog(uint8_t x, uint8_t y, uint8_t left_trigger, uint8_t right_trigger) {
    kr_maple_set_port_analog(0, x, y, left_trigger, right_trigger);
}

void kr_maple_set_port(unsigned port, uint16_t pressed, uint8_t x, uint8_t y,
                       uint8_t left_trigger, uint8_t right_trigger) {
    if (port >= MAPLE_PORTS) return;
    host[port].buttons = pressed;
    kr_maple_set_port_analog(port, x, y, left_trigger, right_trigger);
}

void kr_maple_set_port_analog(unsigned port, uint8_t x, uint8_t y, uint8_t left_trigger, uint8_t right_trigger) {
    if (port >= MAPLE_PORTS) return;
    host[port].x = x;
    host[port].y = y;
    host[port].left = left_trigger;
    host[port].right = right_trigger;
}

void kr_maple_connect(unsigned port, int connected) {
    if (port > 0 && port < MAPLE_PORTS) host_connected[port] = connected != 0;
}

int kr_maple_connected(unsigned port) {
    if (port >= MAPLE_PORTS) return 0;
    if (start_once < 0) load_inputs();
    return port == 0 || host_connected[port] || port < env_ports || (script_ports >> port & 1u);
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
    uint32_t self = (request >> 16) & 0xFFu;   /* the controller answers from the address it was asked at */
    uint32_t header = command << 24 | recipient << 16 |
                      self << 8 | payload_words;
    kr_write32(c, recv, bswap32(header));
}

void kr_maple_frame(kr_ctx *c, uint32_t desc) {
    uint32_t recv = kr_read32(c, desc + 4);
    uint32_t request = bswap32(kr_read32(c, desc + 8));
    uint32_t command = request >> 24;
    uint32_t words = request & 0xFFu;

    /* Only a connected port's main unit answers. A truncated Get Condition must not take
     * its function word from the next DMA descriptor or use up the scripted Start press. */
    uint32_t address = (request >> 16) & 0xFFu;
    unsigned port = address >> 6;
    if ((address & 0x3Fu) != MAPLE_PORT_A || !kr_maple_connected(port) ||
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

        uint16_t sample = host[port].buttons;
        uint8_t x = host[port].x, y = host[port].y, left = host[port].left, right = host[port].right;
        if (start_once < 0) load_inputs(); /* standalone use without runtime init */
        if (script_count) {
            sample |= scripted_buttons(port);
            if (scripted_change && script[scripted_change - 1].analog) {
                x = script[scripted_change - 1].x;         /* a change that names them sets them */
                y = script[scripted_change - 1].y;
                left = script[scripted_change - 1].left;
                right = script[scripted_change - 1].right;
            }
        }
        if (start_once && port == 0) {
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
                                (uint32_t)right << 16 | (uint32_t)left << 24);
        kr_write32(c, recv + 12, 0x80800000u | (uint32_t)y << 8 | x);
        break;
    }
    default:
        respond(c, recv, request, 0xFD, 0);
        break;
    }
}
