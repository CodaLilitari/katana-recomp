/* Minimal generic Maple peripherals, a controller and a memory unit, implemented from the
 * public protocol documentation cited in docs/maple.md. No peripheral SDK code is used.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "kr/kr_maple.h"
#include "kr/kr_state.h"
#include "kr_file.h"

#include <errno.h>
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

/* A memory unit: the storage function alone (no screen, no clock), one partition of 256
 * blocks of 512 bytes, written in four accesses of 128 bytes and read in one. */
#define MEMORY_FUNCTION    0x00000002u /* storage, as the wire value */
#define MEMORY_DEFINITION  0x000F4100u
#define MEMORY_BLOCKS      256u
#define MEMORY_BLOCK       512u
#define MEMORY_WRITES      4u
#define MEMORY_ACCESS      (MEMORY_BLOCK / MEMORY_WRITES)
#define MEMORY_IMAGE       (MEMORY_BLOCKS * MEMORY_BLOCK)
#define MEMORY_SOCKETS     2u
/* File Error bits */
#define FE_PARTITION       0x00000001u
#define FE_PHASE           0x00000002u
#define FE_BLOCK           0x00000004u
#define FE_WRITE           0x00000008u
#define FE_LENGTH          0x00000010u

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
#ifndef KR_STANDALONE
static int log_maple;                  /* KR_LOG_MAPLE */
#endif

/* Memory units, by port and expansion socket. Each is kept in a file: the image is read
 * when the unit is plugged in, and a block goes to the file when its write completes. */
static struct memory_unit {
    FILE *file;                        /* NULL: the socket is empty */
    int from_env;                      /* plugged in by KR_MAPLE_MEMORY */
    int failed;                        /* the file could not be written: reported once */
#ifndef KR_STANDALONE
    int block;                         /* a block write in progress, or -1 */
    unsigned phases;                   /* its accesses received, in order */
    uint32_t error;                    /* File Error bits since the last Get Last Error */
    uint8_t pending[MEMORY_BLOCK];
#endif
    uint8_t image[MEMORY_IMAGE];
} memory[MAPLE_PORTS][MEMORY_SOCKETS];
static void memory_from_env(void);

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
#ifndef KR_STANDALONE
    log_maple = getenv("KR_LOG_MAPLE") != NULL;
#endif
    memory_from_env();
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

static unsigned scripted_change;     /* the change in force at the last poll: its place in the script, or 0 */

void kr_maple_reset(void) {
    for (unsigned p = 0; p < MAPLE_PORTS; p++) {
        host[p].buttons = 0;
        host[p].x = host[p].y = 0x80u;
        host[p].left = host[p].right = 0;
    }
    load_inputs();                          /* which ports the host connected is kept */
    /* What the controllers are doing is the game's; how far a script has got is the host's.
     * Memory units are outside the console: a save state leaves them as they are. */
    kr_state_block("controllers", host, sizeof host, KR_STATE_GAME);
    kr_state_block("script-parts", part_begins, sizeof part_begins, KR_STATE_HOST);
    kr_state_block("script-waits", &waits_met, sizeof waits_met, KR_STATE_HOST);
    kr_state_block("script-wait-for", &kr_maple_wait, sizeof kr_maple_wait, KR_STATE_HOST);
    kr_state_block("script-change", &scripted_change, sizeof scripted_change, KR_STATE_HOST);
    kr_state_block("script-start", &start_once, sizeof start_once, KR_STATE_HOST);
}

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

int kr_maple_port_read(unsigned port, uint16_t *buttons, uint8_t *x, uint8_t *y,
                       uint8_t *left_trigger, uint8_t *right_trigger) {
    if (!kr_maple_connected(port)) {
        if (buttons) *buttons = 0;
        if (x) *x = 128;
        if (y) *y = 128;
        if (left_trigger) *left_trigger = 0;
        if (right_trigger) *right_trigger = 0;
        return 0;
    }
    uint16_t sample = host[port].buttons;
    uint8_t sx = host[port].x, sy = host[port].y, sl = host[port].left, sr = host[port].right;
    if (start_once < 0) load_inputs();
    if (script_count) {
        sample |= scripted_buttons(port);
        if (scripted_change && script[scripted_change - 1].analog) {
            sx = script[scripted_change - 1].x;
            sy = script[scripted_change - 1].y;
            sl = script[scripted_change - 1].left;
            sr = script[scripted_change - 1].right;
        }
    }
    if (start_once && port == 0) {
        sample |= MAPLE_START;
#ifdef KR_TRACE
        fprintf(stderr, "katana-recomp: Maple Start supplied on port A\n");
#endif
        start_once = 0;
    }
    if (buttons) *buttons = sample;
    if (x) *x = sx;
    if (y) *y = sy;
    if (left_trigger) *left_trigger = sl;
    if (right_trigger) *right_trigger = sr;
    return 1;
}

#ifndef KR_STANDALONE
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

/* Copy bytes to guest memory in the order they travel on the bus. */
static void write_bytes(kr_ctx *c, uint32_t address, const uint8_t *p, unsigned words) {
    for (unsigned i = 0; i < words; i++, p += 4)
        kr_write32(c, address + 4u * i, (uint32_t)p[0] | (uint32_t)p[1] << 8 |
                                        (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

static const struct identity {
    uint32_t functions, definition;
    const char *product, *producer, *version;
    uint16_t standby, maximum;         /* tenths of a milliampere */
} controller_identity = {
    0x00000001u, 0x000F06FEu,          /* the controller function; standard controller definition */
    "Dreamcast Controller", "katana-recomp generic controller",
    "Version 1.000, generic digital and analog controller", 50, 200
}, memory_identity = {
    MEMORY_FUNCTION, MEMORY_DEFINITION,
    "Memory Unit", "katana-recomp generic memory unit",
    "Version 1.000, storage only: 256 blocks of 512 bytes", 10, 100
};

static void write_info(kr_ctx *c, uint32_t recv, unsigned words, const struct identity *id) {
    uint8_t info[192];
    memset(info, 0, sizeof info);

    /* Multi-byte fields in these structures are big-endian on the wire. */
    put_be32(info, id->functions);
    put_be32(info + 4, id->definition);   /* of the one function */
    info[16] = 0xFFu;                  /* all regions */
    info[17] = 0;                      /* connection direction */
    padded_text(info + 18, 30, id->product);
    padded_text(info + 48, 60, id->producer);
    put_be16(info + 108, id->standby);
    put_be16(info + 110, id->maximum);
    if (words == 48) padded_text(info + 112, 80, id->version);
    write_bytes(c, recv + 4u, info, words);
}

static void respond(kr_ctx *c, uint32_t recv, uint32_t request,
                    uint32_t command, uint32_t payload_words) {
    uint32_t recipient = (request >> 8) & 0xFFu;
    uint32_t self = (request >> 16) & 0xFFu;   /* a unit answers from the address it was asked at, */
    if ((self & 0x3Fu) == MAPLE_PORT_A)        /* and a controller adds a bit for each unit in it */
        for (unsigned socket = 0; socket < MEMORY_SOCKETS; socket++)
            if (memory[self >> 6][socket].file) self |= 1u << socket;
    uint32_t header = command << 24 | recipient << 16 |
                      self << 8 | payload_words;
    kr_write32(c, recv, bswap32(header));
}
#endif

/* ---- memory units ------------------------------------------------------------------------ */

/* The layout a unit reports with Get Media Info, as 16-bit fields: its last block, the
 * partition, the root block, the FAT and its size, the directory and its size, the icon,
 * the save area's first block and size, and no area for programs. A new unit carries the
 * same fields in its root block from offset 0x40. */
static const uint16_t memory_layout[12] = {255, 0, 255, 254, 1, 253, 13, 0, 200, 31, 0, 0};

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* A new unit is formatted as a Visual Memory is: root block 255, the FAT in 254, a
 * directory of 13 blocks from 253 down to 241, and blocks 0 to 199 for files. Its 16-bit
 * fields are little-endian. The date is fixed, so every new unit is the same: 1 January
 * 2000, a Saturday. */
static void format_image(uint8_t *image) {
    static const uint8_t made[8] = {0x20, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x05};
    memset(image, 0, MEMORY_IMAGE);
    uint8_t *root = image + 255u * MEMORY_BLOCK;
    memset(root, 0x55, 16);                        /* formatted */
    memcpy(root + 0x30, made, sizeof made);
    for (unsigned i = 0; i < 12u; i++) put_le16(root + 0x40 + 2u * i, memory_layout[i]);
    uint8_t *fat = image + 254u * MEMORY_BLOCK;
    for (unsigned b = 0; b < MEMORY_BLOCKS; b++) put_le16(fat + 2u * b, 0xFFFCu);   /* free */
    for (unsigned b = 242; b <= 253; b++) put_le16(fat + 2u * b, (uint16_t)(b - 1u));
    put_le16(fat + 2u * 241u, 0xFFFAu);            /* the directory's last block */
    put_le16(fat + 2u * 254u, 0xFFFAu);            /* the FAT */
    put_le16(fat + 2u * 255u, 0xFFFAu);            /* the root */
}

/* Open a unit's file, or create it formatted. A file that is not a whole image is left
 * alone. */
static FILE *open_image(const char *path, uint8_t *image, int *created) {
    *created = 0;
    FILE *f = kr_open_utf8(path, "rb");
    if (f) {
        int whole = fread(image, 1, MEMORY_IMAGE, f) == MEMORY_IMAGE && fgetc(f) == EOF;
        fclose(f);
        if (!whole) {
            fprintf(stderr, "katana-recomp: %s is not a memory unit image of %u bytes; not using it\n",
                    path, MEMORY_IMAGE);
            return NULL;
        }
        f = kr_open_utf8(path, "r+b");
        if (!f) fprintf(stderr, "katana-recomp: cannot write to the memory unit %s\n", path);
        return f;
    }
    if (errno != ENOENT) {
        fprintf(stderr, "katana-recomp: cannot open the memory unit %s\n", path);
        return NULL;
    }
    format_image(image);
    f = kr_open_utf8(path, "w+b");
    if (!f || fwrite(image, 1, MEMORY_IMAGE, f) != MEMORY_IMAGE || fflush(f)) {
        fprintf(stderr, "katana-recomp: cannot create the memory unit %s\n", path);
        if (f) fclose(f);
        return NULL;
    }
    *created = 1;
    return f;
}

int kr_maple_memory(unsigned port, unsigned socket, const char *path) {
    if (port >= MAPLE_PORTS || socket < 1 || socket > MEMORY_SOCKETS) return -1;
    struct memory_unit *m = &memory[port][socket - 1u];
    if (m->file) fclose(m->file);
    m->file = NULL;
    m->from_env = m->failed = 0;
#ifndef KR_STANDALONE
    m->block = -1;
    m->phases = 0;
    m->error = 0;
#endif
    if (!path) return 0;
    int created;
    m->file = open_image(path, m->image, &created);
    if (!m->file) return -1;
    fprintf(stderr, "katana-recomp: memory unit in port %c, socket %u: %s%s\n", 'A' + (int)port,
            socket, path, created ? " (new)" : "");
    return 0;
}

/* A folder of units: socket 1 of port A has one, A1.bin, made if it is missing, and so
 * does any other socket whose file (A2.bin, B1.bin ... D2.bin) is there. */
static int attach_folder(const char *folder, int from_env) {
    int count = 0;
    for (unsigned p = 0; p < MAPLE_PORTS; p++)
        for (unsigned s = 0; s < MEMORY_SOCKETS; s++) {
            char path[4096];
            int n = snprintf(path, sizeof path, "%s/%c%u.bin", folder, 'A' + (int)p, s + 1u);
            if (n < 0 || (size_t)n >= sizeof path) {
                fprintf(stderr, "katana-recomp: the memory unit folder's name is too long\n");
                return -1;
            }
            FILE *f = p || s ? kr_open_utf8(path, "rb") : NULL;
            if (f) fclose(f);
            if (!f && (p || s)) continue;
            if (kr_maple_memory(p, s + 1u, path) == 0) {
                memory[p][s].from_env = from_env;
                count++;
            } else if (!p && !s) {
                return -1;
            }
        }
    return count;
}

int kr_maple_memory_folder(const char *folder) {
    return folder && *folder ? attach_folder(folder, 0) : -1;
}

/* KR_MAPLE_MEMORY names such a folder. A reset reads it again; units the host plugged in
 * stay. */
static void memory_from_env(void) {
    for (unsigned p = 0; p < MAPLE_PORTS; p++)
        for (unsigned s = 0; s < MEMORY_SOCKETS; s++)
            if (memory[p][s].from_env) kr_maple_memory(p, s + 1u, NULL);
    const char *folder = getenv("KR_MAPLE_MEMORY");
    if (folder && *folder) attach_folder(folder, 1);
}

/* Put a block of the image into the unit's file. A failure is reported once; the game
 * still sees the block written, as the image keeps it. */
static int store_block(struct memory_unit *m, unsigned block) {
    if (fseek(m->file, (long)(block * MEMORY_BLOCK), SEEK_SET) ||
        fwrite(m->image + block * MEMORY_BLOCK, 1, MEMORY_BLOCK, m->file) != MEMORY_BLOCK || fflush(m->file)) {
        if (!m->failed)
            fprintf(stderr, "katana-recomp: could not save block %u of a memory unit\n", block);
        m->failed = 1;
        return -1;
    }
    return 0;
}

/* The same units, for a native save library that works on them directly. A unit is
 * there to it as it is to the bus: in its socket, with a controller in the port. */
uint8_t *kr_maple_memory_image(unsigned port, unsigned socket) {
    if (port >= MAPLE_PORTS || socket < 1 || socket > MEMORY_SOCKETS) return NULL;
    struct memory_unit *m = &memory[port][socket - 1u];
    if (!m->file || !kr_maple_connected(port)) return NULL;
#ifdef KR_STANDALONE
    /* What is done aside (kr_state_aside) has a copy to work on, the same one all the time. Nobody else sees it. */
    static struct { uint8_t image[MEMORY_IMAGE]; int whose; } *copies;
    if (kr_aside) {
        unsigned which = port * MEMORY_SOCKETS + socket - 1u;
        if (!copies && !(copies = calloc(MAPLE_PORTS * MEMORY_SOCKETS, sizeof *copies))) return NULL;
        if (copies[which].whose != kr_aside) memcpy(copies[which].image, m->image, MEMORY_IMAGE);
        copies[which].whose = kr_aside;
        return copies[which].image;
    }
#endif
    return m->image;
}

int kr_maple_memory_store(unsigned port, unsigned socket, unsigned block) {
    if (port >= MAPLE_PORTS || socket < 1 || socket > MEMORY_SOCKETS || block >= MEMORY_BLOCKS) return -1;
    struct memory_unit *m = &memory[port][socket - 1u];
    if (kr_aside && m->file) return 0;
    return m->file ? store_block(m, block) : -1;
}

#ifndef KR_STANDALONE
/* The File Error reply: the error bits, which Get Last Error reports again. */
static void file_error(kr_ctx *c, uint32_t recv, uint32_t request, struct memory_unit *m, uint32_t bits) {
    m->error |= bits;
    respond(c, recv, request, 0xFB, 1);
    kr_write32(c, recv + 4, bswap32(bits));
}

static void memory_frame(kr_ctx *c, uint32_t desc, uint32_t recv, uint32_t request, struct memory_unit *m) {
    uint32_t command = request >> 24, words = request & 0xFFu;
    switch (command) {
    case 0x01:                              /* Device Info Request */
        respond(c, recv, request, 0x05, 28);
        write_info(c, recv, 28, &memory_identity);
        return;
    case 0x02:                              /* Extended Device Info Request */
        respond(c, recv, request, 0x06, 48);
        write_info(c, recv, 48, &memory_identity);
        return;
    case 0x03:                              /* Reset */
    case 0x04:                              /* Shutdown */
        m->block = -1;
        m->phases = 0;
        respond(c, recv, request, 0x07, 0);
        return;
    case 0x0A:                              /* Get Media Info */
    case 0x0B:                              /* Block Read */
    case 0x0C:                              /* Block Write */
    case 0x0D:                              /* Get Last Error */
        break;
    default:
        respond(c, recv, request, 0xFD, 0);
        return;
    }

    /* Each of these carries the function, then a location: partition, phase, block. */
    if (words < 2) {
        file_error(c, recv, request, m, FE_LENGTH);
        return;
    }
    if (bswap32(kr_read32(c, desc + 12)) != MEMORY_FUNCTION) {
        respond(c, recv, request, 0xFE, 0);
        return;
    }
    uint32_t location = bswap32(kr_read32(c, desc + 16));
    unsigned phase = location >> 16 & 0xFFu, block = location & 0xFFFFu;
    if (words != (command == 0x0C ? 2u + MEMORY_ACCESS / 4u : 2u)) {
        file_error(c, recv, request, m, FE_LENGTH);
        return;
    }
    if (location >> 24) {
        file_error(c, recv, request, m, FE_PARTITION);
        return;
    }
    if (command != 0x0A && block >= MEMORY_BLOCKS) {
        file_error(c, recv, request, m, FE_BLOCK);
        return;
    }

    switch (command) {
    case 0x0A: {
        uint8_t info[28];
        put_be32(info, MEMORY_FUNCTION);
        for (unsigned i = 0; i < 12u; i++) put_le16(info + 4 + 2u * i, memory_layout[i]);
        respond(c, recv, request, 0x08, 7);
        write_bytes(c, recv + 4, info, 7);
        return;
    }
    case 0x0B:                              /* the whole block in one access */
        if (phase) {
            file_error(c, recv, request, m, FE_PHASE);
            return;
        }
        respond(c, recv, request, 0x08, 2u + MEMORY_BLOCK / 4u);
        kr_write32(c, recv + 4, kr_read32(c, desc + 12));
        kr_write32(c, recv + 8, kr_read32(c, desc + 16));
        write_bytes(c, recv + 12, m->image + block * MEMORY_BLOCK, MEMORY_BLOCK / 4u);
        return;
    case 0x0C:                              /* four accesses of 128 bytes, in order */
        if (phase == 0) {
            m->block = (int)block;
            m->phases = 0;
        }
        if ((int)block != m->block || phase != m->phases || phase >= MEMORY_WRITES) {
            m->block = -1;                  /* the block is not written */
            m->phases = 0;
            file_error(c, recv, request, m, FE_PHASE);
            return;
        }
        for (unsigned i = 0; i < MEMORY_ACCESS / 4u; i++) {
            uint32_t v = kr_read32(c, desc + 20 + 4u * i);
            uint8_t *p = m->pending + phase * MEMORY_ACCESS + 4u * i;
            p[0] = (uint8_t)v;
            p[1] = (uint8_t)(v >> 8);
            p[2] = (uint8_t)(v >> 16);
            p[3] = (uint8_t)(v >> 24);
        }
        m->phases = phase + 1u;
        respond(c, recv, request, 0x07, 0);
        return;
    default: {                              /* Get Last Error: the access after a write stores it */
        uint32_t bits = m->error;
        if (m->block >= 0) {
            if ((int)block == m->block && m->phases == MEMORY_WRITES && phase == MEMORY_WRITES) {
                memcpy(m->image + block * MEMORY_BLOCK, m->pending, MEMORY_BLOCK);
                store_block(m, block);
            } else {
                bits |= FE_PHASE;
            }
            m->block = -1;
            m->phases = 0;
        }
        m->error = 0;
        if (bits) {
            respond(c, recv, request, 0xFB, 1);
            kr_write32(c, recv + 4, bswap32(bits));
        } else {
            respond(c, recv, request, 0x07, 0);
        }
        return;
    }
    }
}

static void log_frame(kr_ctx *c, uint32_t desc, uint32_t recv, uint32_t request) {
    uint32_t reply = bswap32(kr_read32(c, recv)), words = request & 0xFFu;
    fprintf(stderr, "maple: frame %llu to %02X command %02X words %u",
            (unsigned long long)(kr_cycles / KR_FRAME_CYCLES), (unsigned)(request >> 16 & 0xFFu),
            (unsigned)(request >> 24), (unsigned)words);
    for (unsigned i = 0; i < words && i < 2u; i++)
        fprintf(stderr, " %08X", (unsigned)bswap32(kr_read32(c, desc + 12 + 4u * i)));
    if (reply == MAPLE_NO_RESPONSE) fprintf(stderr, " -> none\n");
    else fprintf(stderr, " -> %02X from %02X words %u\n", (unsigned)(reply >> 24),
                 (unsigned)(reply >> 8 & 0xFFu), (unsigned)(reply & 0xFFu));
}

void kr_maple_frame(kr_ctx *c, uint32_t desc) {
    uint32_t recv = kr_read32(c, desc + 4);
    uint32_t request = bswap32(kr_read32(c, desc + 8));
    uint32_t command = request >> 24;
    uint32_t words = request & 0xFFu;

    /* Only a connected port's main unit answers, and a memory unit plugged into it. A
     * truncated Get Condition must not take its function word from the next DMA
     * descriptor or use up the scripted Start press. */
    uint32_t address = (request >> 16) & 0xFFu;
    unsigned port = address >> 6, unit = address & 0x3Fu;
    if (unit == 0x01u || unit == 0x02u) {     /* expansion sockets 1 and 2 */
        struct memory_unit *m = &memory[port][unit - 1u];
        if (!kr_maple_connected(port) || !m->file || (kr_read32(c, desc) & 0xFFu) != words)
            kr_write32(c, recv, MAPLE_NO_RESPONSE);
        else
            memory_frame(c, desc, recv, request, m);
        if (log_maple) log_frame(c, desc, recv, request);
        return;
    }
    if (unit != MAPLE_PORT_A || !kr_maple_connected(port) ||
        (kr_read32(c, desc) & 0xFFu) != words ||
        (command == 0x09u && words != 1u)) {
        kr_write32(c, recv, MAPLE_NO_RESPONSE);
        if (log_maple) log_frame(c, desc, recv, request);
        return;
    }
    switch (command) {
    case 0x01:                              /* Device Info Request */
        respond(c, recv, request, 0x05, 28);
        write_info(c, recv, 28, &controller_identity);
        break;
    case 0x02:                              /* Extended Device Info Request */
        respond(c, recv, request, 0x06, 48);
        write_info(c, recv, 48, &controller_identity);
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

        uint16_t sample = 0;
        uint8_t x = 128, y = 128, left = 0, right = 0;
        kr_maple_port_read(port, &sample, &x, &y, &left, &right);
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
    /* Every frame but the controller's condition, which is asked for each frame. */
    if (log_maple && (command != 0x09u || bswap32(kr_read32(c, recv)) >> 24 != 0x08u))
        log_frame(c, desc, recv, request);
}
#endif
