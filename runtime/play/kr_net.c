/* Online play in lockstep over UDP (kr_net.h, docs/online.md).
 *
 * Packets begin "KRNP", a version, a type, the sender's controller port and one more byte.
 * Numbers are little-endian; frames go as 32 bits. Byte 7 carries the offered feature
 * bits on HELLO and the agreed bits on WELCOME. Older builds send zero for both.
 *
 *   HELLO     guest to host: the guest's identity (64 bits), sent until a WELCOME comes, then
 *             which port it has and KR_NET_MACHINE (32 bits each). Builds before December 2026
 *             neither send these two nor read them.
 *   WAITING   host to guest: its port, the number of players and how many are in. Only with
 *             more than two players, until the last one is in
 *   WELCOME   host to guest: its port, the number of players, the delay, the host's identity,
 *             then the same number of a port again if everyone has it, or else 0, and the
 *             host's KR_NET_MACHINE
 *   READINGS  either way: for each port, the frame each side has every reading up to (its
 *             acknowledgements), the sender's latest fingerprint and its frame, the frame the
 *             host found two fingerprints different at, then blocks: a port, a count, the first
 *             frame and that many readings of six bytes (buttons, stick X and Y, triggers)
 *   BYE       leaving; FULL and REFUSED answer a HELLO the host cannot take
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define NO_SOCKET INVALID_SOCKET
#define close_socket closesocket
#else
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
typedef int sock_t;
#define NO_SOCKET (-1)
#define close_socket close
#endif

#include "kr_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAGIC 0x504E524Bu            /* "KRNP" */
#define RELAY_MAGIC 0x4C52524Bu      /* "KRRL" */
#define RELAY_DEFAULT_PORT 7847u
#define VERSION 1u
#define RING 512u                    /* frames of readings kept for each port */
#define PER_BLOCK 48u                /* readings of one port in one packet, at most */
#define SILENCE_MS 15000u            /* a player not heard from for this long has gone */
#define RESEND_MS 16u                /* what is not acknowledged goes again this often */
#define HELLO_MS 250u
#define CHECKS 32u                   /* fingerprints kept for comparing */
#define HEADER 8u
#define READINGS_HEAD (HEADER + 16u + 4u + 8u + 4u)

enum { HELLO = 1, WELCOME, READINGS, BYE, FULL, REFUSED, WAITING };

typedef struct {
    struct sockaddr_storage address;
    socklen_t length;
    int joined;
    uint64_t heard;                  /* when the last packet came, in ms */
    uint8_t offered;                 /* what its HELLO named: features, port and KR_NET_MACHINE */
    uint32_t revision, machine;
    uint64_t acked[KR_NET_PORTS];    /* readings of each port it has, as it last said */
} peer;

struct kr_net {
    sock_t s;
    int hosting, ready, over;
    unsigned port, players, delay;
    uint64_t identity;
    uint8_t offered, shared, polling;
    uint32_t revision;               /* of this machine's port, or 0 */
    int same_port;
    uint32_t machine;                /* the lowest KR_NET_MACHINE that anybody has */
    unsigned short listening;
    peer peers[KR_NET_PORTS];        /* the host: by port; a guest: [0] is the host */
    kr_net_pad pad[KR_NET_PORTS][RING];
    uint64_t known[KR_NET_PORTS];    /* every reading of the port up to this frame is in */
    uint64_t sent, hello, started;   /* ms */
    uint64_t waiting;                /* a guest: when the host last said that others are still to come, */
    unsigned told_here, told_players;                       /* how many had come by then, and of how many */
    int changed;                     /* a new reading of our own to send at once */
    /* Keeping time (kr_net_ahead): when each of our readings was given, how long the line is
     * there and back, and when each player's newest reading came. */
    uint64_t given[RING];
    unsigned rtt;                    /* ms, smoothed; 0 before the first measure */
    uint64_t newest_at[KR_NET_PORTS];
    uint64_t fingerprint_frame, fingerprint;   /* our latest */
    struct { uint64_t frame, hash[KR_NET_PORTS]; uint8_t have; } checks[CHECKS];
    uint64_t desync;
    char status[96];
    /* KR_NET_LAG=MS[:JITTER]: every packet this machine sends is held for MS ms and up to JITTER
     * ms more, in the order sent: a long line, on one machine, for trying rollback. */
    unsigned lag, jitter;
    uint32_t lag_seed;
    uint64_t lag_last;                  /* when the last held packet goes: a line keeps its order */
    struct held *held;
    unsigned held_first, held_count;
    int relay;
    uint32_t relay_room;
    uint64_t relay_ping;
    struct sockaddr_storage relay_addr;
    socklen_t relay_len;
};

#define HELD 1024u
struct held {
    uint64_t due;
    struct sockaddr_storage address;
    socklen_t length;
    unsigned size;
    uint8_t data[1500];
};

static const kr_net_pad neutral = {0, 0x80u, 0x80u, 0, 0};

static uint64_t now_ms(void) {
#ifdef _WIN32
    /* Not GetTickCount64, which moves only every 10 to 16 ms: a whole frame. */
    static LARGE_INTEGER a_second;
    LARGE_INTEGER now;
    if (!a_second.QuadPart) QueryPerformanceFrequency(&a_second);
    QueryPerformanceCounter(&now);
    return (uint64_t)(now.QuadPart / a_second.QuadPart) * 1000u +
           (uint64_t)(now.QuadPart % a_second.QuadPart) * 1000u / (uint64_t)a_second.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
#endif
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static unsigned joined(const kr_net *n);
static unsigned get16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32; }

static void header(uint8_t *p, unsigned type, unsigned port, unsigned extra) {
    put32(p, MAGIC);
    p[4] = VERSION;
    p[5] = (uint8_t)type;
    p[6] = (uint8_t)port;
    p[7] = (uint8_t)extra;
}

/* A frame on the wire is its low 32 bits: take the frame nearest `around` that has them.
 * (Not "near": Windows' headers make that a macro.) */
static uint64_t widen(uint32_t low, uint64_t around) {
    uint64_t f = (around & ~UINT64_C(0xFFFFFFFF)) | low;
    if (f + UINT64_C(0x80000000) < around) f += UINT64_C(0x100000000);
    else if (f > around + UINT64_C(0x80000000) && f >= UINT64_C(0x100000000)) f -= UINT64_C(0x100000000);
    return f;
}

static void send_now(kr_net *n, const struct sockaddr_storage *address, socklen_t length, const uint8_t *data,
                     size_t size) {
    sendto(n->s, (const char *)data, (int)size, 0, (const struct sockaddr *)address, length);
}

/* Send what KR_NET_LAG held, as it falls due (all of it, with `all`). */
static void send_held(kr_net *n, uint64_t now, int all) {
    while (n->held_count) {
        struct held *h = &n->held[n->held_first];
        if (!all && h->due > now) break;
        send_now(n, &h->address, h->length, h->data, h->size);
        n->held_first = (n->held_first + 1u) % HELD;
        n->held_count--;
    }
}

static void send_to(kr_net *n, const peer *to, const uint8_t *data, size_t size) {
    if (!n->lag && !n->jitter) {
        send_now(n, &to->address, to->length, data, size);
        return;
    }
    if (!n->held && !(n->held = malloc(HELD * sizeof *n->held))) return;
    if (n->held_count == HELD || size > sizeof n->held[0].data) send_held(n, 0, 1);   /* in order, late */
    if (size > sizeof n->held[0].data) {
        send_now(n, &to->address, to->length, data, size);
        return;
    }
    uint64_t due = now_ms() + n->lag;
    if (n->jitter) {
        n->lag_seed = n->lag_seed * 1664525u + 1013904223u;
        due += (n->lag_seed >> 8) % (n->jitter + 1u);
    }
    if (due < n->lag_last) due = n->lag_last;
    n->lag_last = due;
    struct held *h = &n->held[(n->held_first + n->held_count) % HELD];
    h->due = due;
    h->address = to->address;
    h->length = to->length;
    h->size = (unsigned)size;
    memcpy(h->data, data, size);
    n->held_count++;
}

static int same_address(const struct sockaddr_storage *a, const struct sockaddr_storage *b) {
    if (a->ss_family != b->ss_family || a->ss_family != AF_INET) return 0;
    const struct sockaddr_in *x = (const struct sockaddr_in *)a, *y = (const struct sockaddr_in *)b;
    return x->sin_port == y->sin_port && x->sin_addr.s_addr == y->sin_addr.s_addr;
}

static void set_status(kr_net *n, const char *text) {
    snprintf(n->status, sizeof n->status, "%s", text);
}

static void end(kr_net *n, const char *why) {
    if (!n->over) set_status(n, why);
    n->over = 1;
}

/* Frames up to the delay have no readings to wait for. */
static void start_rings(kr_net *n) {
    for (unsigned p = 0; p < KR_NET_PORTS; p++) {
        for (unsigned f = 0; f <= n->delay; f++) n->pad[p][f % RING] = neutral;
        n->known[p] = n->delay;
    }
}

static int network_up(char *error, size_t size) {
#ifdef _WIN32
    static int up;
    WSADATA data;
    if (!up && WSAStartup(MAKEWORD(2, 2), &data)) {
        snprintf(error, size, "no network (WSAStartup)");
        return 0;
    }
    up = 1;
#else
    (void)error;
    (void)size;
#endif
    return 1;
}

static kr_net *open_socket(const char *address, unsigned short port, char *error, size_t size) {
    if (!network_up(error, size)) return NULL;
    struct sockaddr_in any = {0};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    any.sin_port = htons(port);
    if (address) {
        struct addrinfo hints = {0}, *found = NULL;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(address, NULL, &hints, &found) || !found) {
            snprintf(error, size, "cannot find %s", address);
            return NULL;
        }
        any.sin_addr = ((const struct sockaddr_in *)(const void *)found->ai_addr)->sin_addr;
        freeaddrinfo(found);
    }
    kr_net *n = calloc(1, sizeof *n);
    if (!n) {
        snprintf(error, size, "out of memory");
        return NULL;
    }
    n->s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (n->s == NO_SOCKET || bind(n->s, (struct sockaddr *)&any, sizeof any)) {
        snprintf(error, size, "cannot use UDP port %u%s%s", (unsigned)port, address ? " of " : "", address ? address : "");
        if (n->s != NO_SOCKET) close_socket(n->s);
        free(n);
        return NULL;
    }
    /* A game that goes online or comes back from there starts itself anew (kr_play.c). The next one must not get this along with what
     * Windows hands on: the port would stay taken for as long as that one runs. */
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(n->s, FIONBIO, &on);
    SetHandleInformation((HANDLE)n->s, HANDLE_FLAG_INHERIT, 0);
#else
    fcntl(n->s, F_SETFL, fcntl(n->s, F_GETFL, 0) | O_NONBLOCK);
    fcntl(n->s, F_SETFD, FD_CLOEXEC);
#endif
    struct sockaddr_in bound;
    socklen_t length = sizeof bound;
    if (!getsockname(n->s, (struct sockaddr *)&bound, &length)) n->listening = ntohs(bound.sin_port);
    n->started = now_ms();
    const char *lag = getenv("KR_NET_LAG");
    if (lag) {
        char *end;
        unsigned long ms = strtoul(lag, &end, 10), jitter = *end == ':' ? strtoul(end + 1, &end, 10) : 0;
        if (ms <= 2000u && jitter <= 2000u && !*end) {
            n->lag = (unsigned)ms;
            n->jitter = (unsigned)jitter;
            n->lag_seed = 1u;
        }
    }
    return n;
}

kr_net *kr_net_host(const char *address, unsigned short port, unsigned players, unsigned delay, uint64_t identity,
                    char *error, size_t size) {
    if (players < 2 || players > KR_NET_PORTS || delay < 1 || delay > 30) {
        snprintf(error, size, "2 to %u players and a delay of 1 to 30 frames", KR_NET_PORTS);
        return NULL;
    }
    kr_net *n = open_socket(address, port, error, size);
    if (!n) return NULL;
    n->hosting = 1;
    n->players = players;
    n->delay = delay;
    n->identity = identity;
    start_rings(n);
    snprintf(n->status, sizeof n->status, "waiting for %u %s on UDP port %u", players - 1,
             players == 2 ? "player" : "players", (unsigned)n->listening);
    return n;
}

kr_net *kr_net_join(const char *address, uint64_t identity, char *error, size_t size) {
    char host[256];
    const char *colon = strrchr(address, ':');
    unsigned long port = KR_NET_DEFAULT_PORT;
    size_t length = colon ? (size_t)(colon - address) : strlen(address);
    if (colon) {
        char *end;
        port = strtoul(colon + 1, &end, 10);
        if (!colon[1] || *end || !port || port > 65535) {
            snprintf(error, size, "%s: not HOST or HOST:PORT", address);
            return NULL;
        }
    }
    if (!length || length >= sizeof host) {
        snprintf(error, size, "%s: not HOST or HOST:PORT", address);
        return NULL;
    }
    memcpy(host, address, length);
    host[length] = 0;
    if (!network_up(error, size)) return NULL;
    struct addrinfo hints = {0}, *found = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    char service[8];
    snprintf(service, sizeof service, "%lu", port);
    if (getaddrinfo(host, service, &hints, &found) || !found) {
        snprintf(error, size, "cannot find %s", host);
        return NULL;
    }
    /* To a host on this machine, from this machine's own address only: no firewall need ask. */
    const struct sockaddr_in *to = (const struct sockaddr_in *)(const void *)found->ai_addr;
    int loopback = (ntohl(to->sin_addr.s_addr) >> 24) == 127u;
    kr_net *n = open_socket(loopback ? "127.0.0.1" : NULL, 0, error, size);
    if (!n) {
        freeaddrinfo(found);
        return NULL;
    }
    memcpy(&n->peers[0].address, found->ai_addr, found->ai_addrlen);
    n->peers[0].length = (socklen_t)found->ai_addrlen;
    n->peers[0].joined = 1;
    n->peers[0].heard = n->started;
    freeaddrinfo(found);
    n->identity = identity;
    snprintf(n->status, sizeof n->status, "joining %s", address);
    return n;
}

static void send_relay_reg(kr_net *n, uint64_t now) {
    uint8_t reg[12];
    put32(reg, RELAY_MAGIC);
    put32(reg + 4, n->relay_room);
    reg[8] = (uint8_t)(n->hosting ? 0u : 1u);
    reg[9] = 0;
    reg[10] = 0;
    reg[11] = 0;
    send_now(n, &n->relay_addr, n->relay_len, reg, sizeof reg);
    n->relay_ping = now;
}

kr_net *kr_net_relay(const char *relay_address, uint32_t room_code, int is_host, unsigned delay, uint64_t identity,
                     char *error, size_t size) {
    if (is_host && (delay < 1 || delay > 30)) {
        snprintf(error, size, "delay must be 1 to 30 frames");
        return NULL;
    }
    char host[256];
    const char *colon = strrchr(relay_address, ':');
    unsigned long port = RELAY_DEFAULT_PORT;
    size_t length = colon ? (size_t)(colon - relay_address) : strlen(relay_address);
    if (colon) {
        char *end;
        port = strtoul(colon + 1, &end, 10);
        if (!colon[1] || *end || !port || port > 65535) {
            snprintf(error, size, "%s: not HOST or HOST:PORT", relay_address);
            return NULL;
        }
    }
    if (!length || length >= sizeof host) {
        snprintf(error, size, "%s: not HOST or HOST:PORT", relay_address);
        return NULL;
    }
    memcpy(host, relay_address, length);
    host[length] = 0;
    if (!network_up(error, size)) return NULL;
    struct addrinfo hints = {0}, *found = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    char service[8];
    snprintf(service, sizeof service, "%lu", port);
    if (getaddrinfo(host, service, &hints, &found) || !found) {
        snprintf(error, size, "cannot find relay %s", host);
        return NULL;
    }
    const struct sockaddr_in *to = (const struct sockaddr_in *)(const void *)found->ai_addr;
    int loopback = (ntohl(to->sin_addr.s_addr) >> 24) == 127u;
    kr_net *n = open_socket(loopback ? "127.0.0.1" : NULL, 0, error, size);
    if (!n) {
        freeaddrinfo(found);
        return NULL;
    }
    memcpy(&n->relay_addr, found->ai_addr, found->ai_addrlen);
    n->relay_len = (socklen_t)found->ai_addrlen;
    freeaddrinfo(found);
    n->relay = 1;
    n->relay_room = room_code;
    n->identity = identity;
    if (is_host) {
        n->hosting = 1;
        n->players = 2;
        n->delay = delay;
        start_rings(n);
        snprintf(n->status, sizeof n->status, "relay room %04u: waiting for opponent", (unsigned)room_code);
    } else {
        n->hosting = 0;
        n->peers[0].address = n->relay_addr;
        n->peers[0].length = n->relay_len;
        n->peers[0].joined = 1;
        n->peers[0].heard = n->started;
        snprintf(n->status, sizeof n->status, "relay room %04u: joining", (unsigned)room_code);
    }
    send_relay_reg(n, n->started);
    return n;
}

unsigned short kr_net_listening(const kr_net *n) { return n->listening; }
void kr_net_offer(kr_net *n, uint8_t features) {
    if (!n->polling) n->offered = features;
}

uint8_t kr_net_features(const kr_net *n) { return n->ready ? n->shared : 0; }

void kr_net_offer_port(kr_net *n, uint32_t revision) {
    if (!n->polling) n->revision = revision;
}

int kr_net_same_port(const kr_net *n) { return n->ready && n->same_port; }
unsigned kr_net_machine(const kr_net *n) { return n->ready ? n->machine : 0; }

int kr_net_ready(const kr_net *n) { return n->ready; }
void kr_net_who(const kr_net *n, unsigned *here, unsigned *players) {
    int knows = n->hosting || n->ready;
    *players = knows ? n->players : n->told_players;
    *here = n->ready ? n->players : n->hosting ? joined(n) : n->told_here;
}
unsigned kr_net_port(const kr_net *n) { return n->port; }
unsigned kr_net_players(const kr_net *n) { return n->players; }
unsigned kr_net_delay(const kr_net *n) { return n->delay; }
uint64_t kr_net_desync(const kr_net *n) { return n->desync; }
const char *kr_net_status(const kr_net *n) { return n->status; }

void kr_net_local(kr_net *n, uint64_t frame, const kr_net_pad *pad) {
    uint64_t *known = &n->known[n->port];
    if (frame != *known + 1) return;                /* one at a time, in order */
    n->pad[n->port][frame % RING] = *pad;
    n->given[frame % RING] = now_ms();
    *known = frame;
    n->changed = 1;
}

unsigned kr_net_rtt(const kr_net *n) { return n->rtt; }

double kr_net_ahead(const kr_net *n, uint64_t frame) {
    if (!n->ready || !n->rtt) return 0;
    uint64_t now = now_ms();
    double ahead = 0;
    int seen = 0;
    for (unsigned p = 0; p < n->players; p++) {
        if (p == n->port || n->known[p] <= n->delay) continue;
        /* Its newest reading was given at its frame known - delay, half the line ago, and it
         * has gone on since at 60 frames a second. */
        double there = (double)(n->known[p] - n->delay) + ((double)n->rtt / 2.0 + (double)(now - n->newest_at[p])) * 0.06;
        if (!seen++ || (double)frame - there > ahead) ahead = (double)frame - there;
    }
    return ahead;
}

int kr_net_frame(kr_net *n, uint64_t frame, kr_net_pad pads[KR_NET_PORTS]) {
    if (!n->ready) return 0;
    for (unsigned p = 0; p < KR_NET_PORTS; p++) {
        if (p >= n->players) {
            pads[p] = neutral;
            continue;
        }
        if (n->known[p] < frame || frame + RING <= n->known[p]) return 0;
        pads[p] = n->pad[p][frame % RING];
    }
    return 1;
}

uint64_t kr_net_known(const kr_net *n, unsigned port) {
    if (port >= KR_NET_PORTS) return 0;
    return port < n->players ? n->known[port] : UINT64_MAX;
}

int kr_net_reading(const kr_net *n, unsigned port, uint64_t frame, kr_net_pad *pad) {
    if (!n->ready || port >= KR_NET_PORTS) return 0;
    if (port >= n->players) {
        *pad = neutral;
        return 1;
    }
    if (!frame || frame > n->known[port] || frame + RING <= n->known[port]) return 0;
    *pad = n->pad[port][frame % RING];
    return 1;
}

/* ---- sending -------------------------------------------------------------------------------- */

static size_t block(const kr_net *n, uint8_t *at, unsigned port, uint64_t acked) {
    uint64_t first = acked + 1, last = n->known[port];
    if (last < first) return 0;
    if (last - first >= PER_BLOCK) last = first + PER_BLOCK - 1;
    at[0] = (uint8_t)port;
    at[1] = (uint8_t)(last - first + 1);
    put16(at + 2, 0);
    put32(at + 4, (uint32_t)first);
    uint8_t *p = at + 8;
    for (uint64_t f = first; f <= last; f++, p += 6) {
        const kr_net_pad *r = &n->pad[port][f % RING];
        put16(p, r->buttons);
        p[2] = r->x;
        p[3] = r->y;
        p[4] = r->left;
        p[5] = r->right;
    }
    return (size_t)(p - at);
}

static void send_readings(kr_net *n, peer *to, unsigned to_port) {
    uint8_t packet[READINGS_HEAD + KR_NET_PORTS * (8u + 6u * PER_BLOCK)];
    unsigned blocks = 0;
    size_t size = READINGS_HEAD;
    for (unsigned q = 0; q < n->players && q < KR_NET_PORTS; q++) {
        if (q == to_port || (!n->hosting && q != n->port)) continue;   /* a guest sends its own only */
        size_t made = block(n, packet + size, q, to->acked[q]);
        if (made) {
            size += made;
            blocks++;
        }
    }
    header(packet, READINGS, n->port, blocks);
    for (unsigned q = 0; q < KR_NET_PORTS; q++) put32(packet + HEADER + 4u * q, (uint32_t)n->known[q]);
    put32(packet + HEADER + 16, (uint32_t)n->fingerprint_frame);
    put64(packet + HEADER + 20, n->fingerprint);
    put32(packet + HEADER + 28, (uint32_t)n->desync);
    send_to(n, to, packet, size);
}

static int behind(const kr_net *n, const peer *to, unsigned to_port) {
    for (unsigned q = 0; q < n->players && q < KR_NET_PORTS; q++) {
        if (q == to_port || (!n->hosting && q != n->port)) continue;
        if (to->acked[q] < n->known[q]) return 1;
    }
    return 0;
}

static void waiting(kr_net *n, unsigned port);

static void send_due(kr_net *n, uint64_t now) {
    if (n->relay && (now - n->relay_ping >= (n->ready ? 2000u : 250u)))
        send_relay_reg(n, now);
    if (n->hosting) {
        if (!n->ready) {                        /* those who have joined wait: tell them so */
            if (now - n->hello >= 1000u) {
                for (unsigned p = 1; p < n->players; p++)
                    if (n->peers[p].joined) waiting(n, p);
                n->hello = now;
            }
            return;
        }
        int resend = now - n->sent >= RESEND_MS, keep_alive = now - n->sent >= 200u;
        for (unsigned p = 1; p < n->players; p++) {
            peer *g = &n->peers[p];
            if (g->joined && (keep_alive || ((n->changed || resend) && behind(n, g, p)) || n->desync))
                send_readings(n, g, p);
        }
        if (n->changed || resend) n->sent = now;
    } else if (!n->ready) {
        if (now - n->hello >= HELLO_MS) {
            uint8_t packet[HEADER + 16];
            header(packet, HELLO, 0, n->offered);
            put64(packet + HEADER, n->identity);
            put32(packet + HEADER + 8, n->revision);
            put32(packet + HEADER + 12, KR_NET_MACHINE);
            send_to(n, &n->peers[0], packet, sizeof packet);
            n->hello = now;
        }
        return;
    } else if (now - n->sent >= 200u || ((n->changed || now - n->sent >= RESEND_MS) &&
                                         behind(n, &n->peers[0], KR_NET_PORTS))) {
        send_readings(n, &n->peers[0], KR_NET_PORTS);
        n->sent = now;
    }
    n->changed = 0;
}

/* ---- fingerprints --------------------------------------------------------------------------------- */

static void check(kr_net *n, unsigned port, uint64_t frame, uint64_t hash) {
    if (!frame) return;
    unsigned slot = CHECKS, oldest = 0;
    for (unsigned i = 0; i < CHECKS; i++) {
        if (n->checks[i].have && n->checks[i].frame == frame) slot = i;
        if (n->checks[i].frame < n->checks[oldest].frame) oldest = i;
    }
    if (slot == CHECKS) {
        slot = oldest;
        if (n->checks[slot].frame > frame) return;  /* older than everything kept */
        memset(&n->checks[slot], 0, sizeof n->checks[slot]);
        n->checks[slot].frame = frame;
    }
    n->checks[slot].hash[port] = hash;
    n->checks[slot].have |= (uint8_t)(1u << port);
    /* Any two fingerprints of the same frame that differ: the host's machine, or a guest's. */
    for (unsigned p = 0; p < KR_NET_PORTS; p++)
        if (p != port && (n->checks[slot].have >> p & 1u) && n->checks[slot].hash[p] != hash &&
                (!n->desync || frame < n->desync)) {
            n->desync = frame;
            char text[96];
            snprintf(text, sizeof text, "out of step from frame %llu: the games differ", (unsigned long long)frame);
            set_status(n, text);
        }
}

void kr_net_fingerprint(kr_net *n, uint64_t frame, uint64_t hash) {
    n->fingerprint_frame = frame;
    n->fingerprint = hash;
    if (n->hosting) check(n, 0, frame, hash);
}

/* ---- receiving ------------------------------------------------------------------------------ */

static void welcome(kr_net *n, unsigned port) {
    uint8_t packet[HEADER + 20];
    header(packet, WELCOME, 0, n->shared);
    packet[HEADER] = (uint8_t)port;
    packet[HEADER + 1] = (uint8_t)n->players;
    packet[HEADER + 2] = (uint8_t)n->delay;
    packet[HEADER + 3] = 0;
    put64(packet + HEADER + 4, n->identity);
    put32(packet + HEADER + 12, n->same_port ? n->revision : 0);
    put32(packet + HEADER + 16, KR_NET_MACHINE);
    send_to(n, &n->peers[port], packet, sizeof packet);
}

static unsigned joined(const kr_net *n) {
    unsigned all = 1;
    for (unsigned p = 1; p < n->players; p++) all += n->peers[p].joined != 0;
    return all;
}

static void waiting(kr_net *n, unsigned port) {
    uint8_t packet[HEADER + 4];
    header(packet, WAITING, 0, 0);
    packet[HEADER] = (uint8_t)port;
    packet[HEADER + 1] = (uint8_t)n->players;
    packet[HEADER + 2] = (uint8_t)joined(n);
    packet[HEADER + 3] = 0;
    send_to(n, &n->peers[port], packet, sizeof packet);
}

/* Someone has come, or gone again before the last one came. */
static void count(kr_net *n) {
    if (joined(n) < n->players) {
        snprintf(n->status, sizeof n->status, "waiting for %u more on UDP port %u", n->players - joined(n),
                 (unsigned)n->listening);
        for (unsigned p = 1; p < n->players; p++)
            if (n->peers[p].joined) waiting(n, p);
        n->hello = now_ms();
        return;
    }
    /* What all have in common, once: a lost WELCOME is repeated with exactly this, even after play starts. */
    n->shared = n->offered;
    n->same_port = n->revision != 0;
    n->machine = KR_NET_MACHINE;
    for (unsigned p = 1; p < n->players; p++) {
        n->shared &= n->peers[p].offered;
        n->same_port &= n->peers[p].revision == n->revision;
        if (n->peers[p].machine < n->machine) n->machine = n->peers[p].machine;
    }
    n->ready = 1;
    snprintf(n->status, sizeof n->status, "%u players, %u frames of delay", n->players, n->delay);
    for (unsigned p = 1; p < n->players; p++) welcome(n, p);
}

static void hello(kr_net *n, const uint8_t *data, size_t size, const struct sockaddr_storage *from, socklen_t length) {
    peer stranger = {0};
    memcpy(&stranger.address, from, length);
    stranger.length = length;
    for (unsigned p = 1; p < n->players; p++)
        if (n->peers[p].joined && same_address(&n->peers[p].address, from)) {
            n->peers[p].heard = now_ms();
            if (n->ready) welcome(n, p);                /* it did not hear the first */
            else waiting(n, p);
            return;
        }
    uint8_t answer[HEADER];
    uint32_t machine = size >= HEADER + 16 ? get32(data + HEADER + 12) : 1u;
    if (size < HEADER + 8 || get64(data + HEADER) != n->identity || (n->players > 2 && machine != KR_NET_MACHINE)) {
        header(answer, REFUSED, 0, 0);
        send_to(n, &stranger, answer, sizeof answer);
        return;
    }
    unsigned port = 1;
    while (port < n->players && n->peers[port].joined) port++;
    if (port == n->players) {
        header(answer, FULL, 0, 0);
        send_to(n, &stranger, answer, sizeof answer);
        return;
    }
    n->peers[port] = stranger;
    n->peers[port].joined = 1;
    n->peers[port].heard = now_ms();
    n->peers[port].offered = data[7];
    n->peers[port].revision = size >= HEADER + 12 ? get32(data + HEADER + 8) : 0;
    n->peers[port].machine = machine;
    for (unsigned q = 0; q < KR_NET_PORTS; q++) n->peers[port].acked[q] = n->delay;
    count(n);
}

/* A guest that leaves while others are still to come makes room for another. Later it ends the match. */
static int makes_room(kr_net *n, unsigned port) {
    if (n->ready) return 0;
    n->peers[port].joined = 0;
    count(n);
    return 1;
}

static void readings(kr_net *n, peer *from, unsigned from_port, const uint8_t *data, size_t size) {
    if (size < READINGS_HEAD) return;
    for (unsigned q = 0; q < KR_NET_PORTS; q++) {
        uint64_t ack = widen(get32(data + HEADER + 4u * q), from->acked[q]);
        if (ack > from->acked[q] && ack <= n->known[q]) {
            /* An answer for one of our own readings: the line there and back, with up to a
             * frame of the other side's waiting to send in it. */
            if (q == n->port && ack > n->delay && ack + RING > n->known[q] && n->given[ack % RING]) {
                uint64_t took = now_ms() - n->given[ack % RING];
                if (took < 5000u) n->rtt = n->rtt ? (unsigned)((7u * n->rtt + (unsigned)took + 4u) / 8u) : (unsigned)took;
            }
            from->acked[q] = ack;
        }
    }
    uint64_t fingerprint_frame = widen(get32(data + HEADER + 16), n->known[n->port]);
    if (n->hosting && get32(data + HEADER + 16)) check(n, from_port, fingerprint_frame, get64(data + HEADER + 20));
    uint32_t desync = get32(data + HEADER + 28);
    if (!n->hosting && desync) {
        uint64_t frame = widen(desync, n->known[n->port]);
        if (!n->desync || frame < n->desync) {
            n->desync = frame;
            char text[96];
            snprintf(text, sizeof text, "out of step from frame %llu: the games differ", (unsigned long long)frame);
            set_status(n, text);
        }
    }
    const uint8_t *at = data + READINGS_HEAD, *end = data + size;
    for (unsigned b = 0; b < data[7]; b++) {
        if ((size_t)(end - at) < 8u) return;
        unsigned port = at[0], count = at[1];
        if ((size_t)(end - at) < 8u + 6u * count || port >= n->players) return;
        /* A guest speaks for its own port only; the host for everyone but the one it sends to. */
        if ((n->hosting && port != from_port) || (!n->hosting && port == n->port)) return;
        uint64_t first = widen(get32(at + 4), n->known[port]);
        const uint8_t *r = at + 8;
        for (unsigned i = 0; i < count; i++, r += 6) {
            uint64_t frame = first + i;
            if (frame != n->known[port] + 1) continue;          /* had it, or a gap: it comes again */
            n->pad[port][frame % RING] = (kr_net_pad){(uint16_t)get16(r), r[2], r[3], r[4], r[5]};
            n->known[port] = frame;
            n->newest_at[port] = now_ms();
        }
        at += 8u + 6u * count;
    }
}

static void receive(kr_net *n) {
    uint8_t data[2048];
    for (;;) {
        struct sockaddr_storage from;
        socklen_t length = sizeof from;
        int got = (int)recvfrom(n->s, (char *)data, sizeof data, 0, (struct sockaddr *)&from, &length);
        if (got < (int)HEADER) {
            if (got < 0) return;                        /* nothing more for now */
            continue;
        }
        size_t size = (size_t)got;
        if (get32(data) != MAGIC || data[4] != VERSION) continue;
        unsigned type = data[5], sender = data[6];
        if (n->hosting) {
            if (type == HELLO) {
                hello(n, data, size, &from, length);
                continue;
            }
            if (sender == 0 || sender >= n->players || !n->peers[sender].joined ||
                    !same_address(&n->peers[sender].address, &from))
                continue;
            peer *g = &n->peers[sender];
            g->heard = now_ms();
            if (type == READINGS) readings(n, g, sender, data, size);
            else if (type == BYE && !makes_room(n, sender)) {
                char text[64];
                snprintf(text, sizeof text, "the player on port %c left", 'A' + sender);
                end(n, text);
            }
            continue;
        }
        if (!same_address(&n->peers[0].address, &from)) continue;
        n->peers[0].heard = now_ms();
        if (type == WAITING && size >= HEADER + 4 && !n->ready) {
            unsigned port = data[HEADER], players = data[HEADER + 1], in = data[HEADER + 2];
            if (port < 1 || port >= players || players > KR_NET_PORTS || in >= players) continue;
            n->port = port;                             /* to say goodbye with */
            n->waiting = now_ms();
            n->told_here = in;
            n->told_players = players;
            snprintf(n->status, sizeof n->status, "port %c, waiting for %u more", 'A' + port, players - in);
        } else if (type == WELCOME && size >= HEADER + 12 && !n->ready) {
            if (get64(data + HEADER + 4) != n->identity) {
                end(n, "the host plays another build");
                continue;
            }
            n->port = data[HEADER];
            n->players = data[HEADER + 1];
            n->delay = data[HEADER + 2];
            if (n->port < 1 || n->port >= n->players || n->players > KR_NET_PORTS || n->delay < 1 || n->delay > 30) {
                end(n, "the host sent a session this build cannot play");
                continue;
            }
            uint32_t machine = size >= HEADER + 20 ? get32(data + HEADER + 16) : 1u;
            if (n->players > 2 && machine != KR_NET_MACHINE) {
                end(n, "the host plays another build");
                continue;
            }
            if (data[7] & ~n->offered) {
                end(n, "the host selected unsupported session features");
                continue;
            }
            n->shared = data[7];
            n->same_port = n->revision && size >= HEADER + 16 && get32(data + HEADER + 12) == n->revision;
            n->machine = machine < KR_NET_MACHINE ? machine : KR_NET_MACHINE;
            start_rings(n);
            for (unsigned q = 0; q < KR_NET_PORTS; q++) n->peers[0].acked[q] = n->delay;
            n->ready = 1;
            snprintf(n->status, sizeof n->status, "port %c of %u players, %u frames of delay", 'A' + n->port,
                     n->players, n->delay);
        } else if (type == READINGS && n->ready) {
            readings(n, &n->peers[0], 0, data, size);
        } else if (type == BYE) {
            end(n, "the host left");
        } else if (type == FULL) {
            end(n, "the host has all its players already");
        } else if (type == REFUSED) {
            end(n, "the host plays another build");
        }
    }
}

int kr_net_poll(kr_net *n, unsigned ms) {
    if (n->over) return 0;
    n->polling = 1;
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(n->s, &ready);
    struct timeval wait = {(long)(ms / 1000u), (long)(ms % 1000u) * 1000};
    select((int)n->s + 1, &ready, NULL, NULL, &wait);
    receive(n);
    uint64_t now = now_ms();
    send_due(n, now);
    send_held(n, now, 0);
    if (n->hosting) {
        for (unsigned p = 1; p < n->players; p++)
            if (n->peers[p].joined && now - n->peers[p].heard > SILENCE_MS && !makes_room(n, p)) {
                char text[64];
                snprintf(text, sizeof text, "nothing from the player on port %c for 15 s", 'A' + p);
                end(n, text);
            }
    } else if (n->ready && now - n->peers[0].heard > SILENCE_MS) {
        end(n, "nothing from the host for 15 s");
    } else if (!n->ready && now - (n->waiting ? n->waiting : n->started) > (n->waiting ? SILENCE_MS : 60000u)) {
        end(n, n->waiting ? "nothing from the host for 15 s" : "the host did not answer for a minute");
    }
    return !n->over;
}

void kr_net_close(kr_net *n) {
    if (!n) return;
    uint8_t packet[HEADER];
    header(packet, BYE, n->port, 0);
    for (unsigned i = 0; i < 3; i++)                    /* it may be lost: say it three times */
        for (unsigned p = 0; p < KR_NET_PORTS; p++)
            if (n->peers[p].joined) send_to(n, &n->peers[p], packet, sizeof packet);
    send_held(n, 0, 1);
    close_socket(n->s);
    free(n->held);
    free(n);
}
