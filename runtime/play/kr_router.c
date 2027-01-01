/* A way in through the router (kr_router.h, docs/online.md#the-router).
 *
 * Written from the documents: PCP, RFC 6887, sections 7 to 9, 11 and 15; NAT-PMP, RFC 6886, section 3; the UPnP Device Architecture
 * 1.1, on discovery, description and control; and the service templates WANIPConnection:1 and :2 and WANPPPConnection:1.
 *
 * Whatever comes in can come from anybody on the network, so nothing of it is believed further than it has to be. Everything is cut to
 * a size, and has a time after which nobody waits for it. A device is only spoken to at the address that its answer has come from. Of
 * what it says only numbers, addresses and the place of its control page are used, and nothing is sent on from it but that place.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#define _CRT_RAND_S
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET sock_t;
#define NO_SOCKET INVALID_SOCKET
#define close_socket closesocket
#else
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#include <sys/types.h>
#include <sys/sysctl.h>
#include <net/if.h>
#include <net/route.h>
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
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

#include "kr_router.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NONE, PCP, NAT_PMP, UPNP, BY_HAND };     /* kr_router.language */
enum { UDP = 17, SMALL_PORT = 5351, SEARCH_PORT = 1900 };
#define SEARCH_GROUP 0xEFFFFFFAu                /* 239.255.255.250 */
#define LEASE 3600u                             /* s: how long the port stays open if this program ends without a word */
#define PAGE_ROOM 65536u                        /* of a device's description, */
#define ANSWER_ROOM 8192u                       /* and of what it answers */
#define DEVICES 6u

/* Where to ask. For tests KR_ROUTER_AT=ADDRESS:PORT:PORT names a router, its port for PCP and NAT-PMP and the one that is searched. */
typedef struct {
    uint32_t gateway;
    unsigned mapping_port, search;
    int is_test;
} where;

static uint64_t now_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
#endif
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFFu); }
static unsigned get16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }

/* ---- addresses, which are numbers here: 192.168.1.1 is 0xC0A80101 ---- */

static void write_address(char out[16], uint32_t a) {
    snprintf(out, 16, "%u.%u.%u.%u", (unsigned)(a >> 24), (unsigned)(a >> 16 & 255u), (unsigned)(a >> 8 & 255u), (unsigned)(a & 255u));
}

/* Four numbers with dots between them, and where they end. 0 if that is not what is there. */
static uint32_t read_address(const char *text, const char **end) {
    uint32_t a = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned value = 0, digits = 0;
        while (*text >= '0' && *text <= '9' && digits < 4) value = value * 10u + (unsigned)(*text++ - '0'), digits++;
        if (!digits || digits > 3 || value > 255 || (i < 3 && *text++ != '.')) return 0;
        a = a << 8 | value;
    }
    if (end) *end = text;
    return a;
}

/* Not one that is only good inside some network. 100.64.0.0/10 is what a provider's customers share an address behind (RFC 6598),
 * and 192.0.0.0/24 is DS-Lite's (RFC 6333). */
static int is_public(uint32_t a) {
    static const struct { uint32_t from; unsigned bits; } others[] = {
        {0x00000000u, 8}, {0x0A000000u, 8}, {0x64400000u, 10}, {0x7F000000u, 8}, {0xA9FE0000u, 16}, {0xAC100000u, 12},
        {0xC0000000u, 24}, {0xC0A80000u, 16}, {0xC6120000u, 15}, {0xE0000000u, 3}};
    for (size_t i = 0; i < sizeof others / sizeof others[0]; i++)
        if ((a ^ others[i].from) >> (32u - others[i].bits) == 0) return 0;
    return 1;
}

static struct sockaddr_in socket_address(uint32_t address, unsigned port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(address);
    a.sin_port = htons((uint16_t)port);
    return a;
}

/* The address that this machine has on the way to another one. Nothing is sent for that. */
static uint32_t own_address(uint32_t towards) {
    sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == NO_SOCKET) return 0;
    struct sockaddr_in to = socket_address(towards, 9), own;
    socklen_t length = sizeof own;
    int known = !connect(s, (struct sockaddr *)&to, sizeof to) && !getsockname(s, (struct sockaddr *)&own, &length);
    close_socket(s);
    return known ? ntohl(own.sin_addr.s_addr) : 0;
}

/* The router that everything goes to which is not on this network, or 0 */
static uint32_t default_gateway(void) {
#if defined(_WIN32)
    /* GetBestRoute fills a MIB_IPFORWARDROW: 14 numbers, of which the fourth is the next stop on the way there. For an address on a
     * network that this machine is on itself, that is this machine. */
    static const uint32_t far_away[] = {0xC6336401u, 0xC0000201u};      /* 198.51.100.1 and 192.0.2.1, which nobody has (RFC 5737) */
    typedef unsigned long(__stdcall *best_route)(unsigned long to, unsigned long from, unsigned long *row);
    union { FARPROC any; best_route is; } find = {NULL};
    unsigned long row[14] = {0};
    uint32_t gateway = 0;
    HMODULE library = LoadLibraryA("iphlpapi.dll");
    if (library) find.any = GetProcAddress(library, "GetBestRoute");
    for (unsigned i = 0; find.any && !gateway && i < 2; i++)
        if (!find.is(htonl(far_away[i]), 0, row) && ntohl(row[3]) != own_address(far_away[i])) gateway = ntohl(row[3]);
    if (library) FreeLibrary(library);
    return gateway;
#elif defined(__APPLE__)
    int name[] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, RTF_GATEWAY};
    size_t size = 0;
    uint32_t gateway = 0;
    char *table = NULL;
    if (sysctl(name, 6, NULL, &size, NULL, 0) || !size || !(table = malloc(size)) || sysctl(name, 6, table, &size, NULL, 0)) size = 0;
    for (size_t at = 0; at + sizeof(struct rt_msghdr) <= size && !gateway;) {
        struct rt_msghdr head;
        memcpy(&head, table + at, sizeof head);
        if (head.rtm_msglen < sizeof head || at + head.rtm_msglen > size) break;
        uint32_t to = 1, by = 0;
        const char *a = table + at + sizeof head, *end = table + at + head.rtm_msglen;
        for (unsigned i = 0; i < RTAX_MAX && a < end; i++) {
            if (!(head.rtm_addrs & (1 << i))) continue;
            struct sockaddr_in one;
            memset(&one, 0, sizeof one);
            size_t length = (unsigned char)a[0];
            memcpy(&one, a, length < (size_t)(end - a) ? length < sizeof one ? length : sizeof one : 0);
            if (i == RTAX_DST) to = ntohl(one.sin_addr.s_addr);
            if (i == RTAX_GATEWAY && one.sin_family == AF_INET) by = ntohl(one.sin_addr.s_addr);
            a += length ? (length + 3u) & ~(size_t)3u : 4u;
        }
        if (!to && by && !(head.rtm_flags & RTF_IFSCOPE)) gateway = by;
        at += head.rtm_msglen;
    }
    free(table);
    return gateway;
#else
    FILE *f = fopen("/proc/net/route", "r");
    char line[256];
    uint32_t gateway = 0;
    unsigned long best = ~0ul;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long to, by, flags, metric, mask;          /* the bytes as they stand in memory */
        if (sscanf(line, "%*s %lx %lx %lx %*d %*d %lu %lx", &to, &by, &flags, &metric, &mask) != 5) continue;
        if (to || mask || !(flags & 2u) || metric >= best) continue;
        best = metric;
        gateway = ntohl((uint32_t)by);
    }
    if (f) fclose(f);
    return gateway;
#endif
}

/* ---- waiting ---- */

static int stopped(const kr_router *r) { return r->stop && r->stop(r->user); }

/* Whether there is something to read before `until`, or whether it can be written to. An error counts as something to read. After that
 * time the answer is no, even if there is: a device that never ends speaking would be listened to for ever. */
static int wait_for(const kr_router *r, sock_t s, int to_write, uint64_t until) {
#ifndef _WIN32
    if (s >= FD_SETSIZE) return 0;
#endif
    for (;;) {
        uint64_t now = now_ms(), left = until > now ? until - now : 0;
        if (!left || stopped(r)) return 0;
        fd_set set, failed;
        FD_ZERO(&set);
        FD_ZERO(&failed);
        FD_SET(s, &set);
        FD_SET(s, &failed);                                 /* where Windows tells of a connection that did not come about */
        struct timeval wait = {0, (long)(left < 50u ? left : 50u) * 1000};
        int n = select((int)s + 1, to_write ? NULL : &set, to_write ? &set : NULL, &failed, &wait);
        if (n > 0) return 1;
#ifndef _WIN32
        if (n < 0 && errno != EINTR) return 0;
#else
        if (n < 0) return 0;
#endif
    }
}

static void do_not_block(sock_t s) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
#endif
}

/* Whether the last call has only failed because there was nothing yet after all */
static int is_early(void) {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

static void send_datagram(sock_t s, const void *data, size_t size) { (void)!send(s, (const char *)data, (int)size, 0); }

/* ---- PCP and NAT-PMP: short datagrams to one port of the router ---------------------------------------------------- */

/* An IPv4 address as PCP has it: the last four of sixteen bytes, after ten zeroes and FF FF */
static void put_mapped(uint8_t *p, uint32_t address) {
    memset(p, 0, 10);
    p[10] = p[11] = 0xFF;
    put32(p + 12, address);
}

static void ask_pcp(const kr_router *r, sock_t s, uint32_t seconds) {
    uint8_t p[60] = {2, 1};                                 /* version, MAP */
    put32(p + 4, seconds);
    put_mapped(p + 8, r->own);
    memcpy(p + 24, r->nonce, sizeof r->nonce);
    p[36] = UDP;
    put16(p + 40, r->port);
    put16(p + 42, seconds ? r->outside_port : 0);
    put_mapped(p + 44, 0);
    send_datagram(s, p, sizeof p);
}

static void ask_nat_pmp(const kr_router *r, sock_t s, uint32_t seconds) {
    uint8_t p[12] = {0, 1};                                 /* version, a UDP port */
    put16(p + 4, r->port);
    put16(p + 6, seconds ? r->outside_port : 0);
    put32(p + 8, seconds);
    send_datagram(s, p, sizeof p);
}

/* Both have the same port. One router speaks this, another that, and one that speaks the older language says so when it hears the
 * newer one. With `seconds` 0 the port is given back. */
static kr_router_result ask_shortly(kr_router *r, const where *w, uint32_t seconds) {
    static const unsigned waits[] = {250, 500, 750};        /* ms, for the first question and the times it is asked again */
    static const uint8_t what_address[2] = {0, 0};
    sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == NO_SOCKET) return KR_ROUTER_SILENT;
    struct sockaddr_in own = socket_address(r->own, 0), to = socket_address(w->gateway, w->mapping_port);
    kr_router_result result = KR_ROUTER_SILENT;
    if (bind(s, (struct sockaddr *)&own, sizeof own) || connect(s, (struct sockaddr *)&to, sizeof to)) {
        close_socket(s);
        return result;
    }
    do_not_block(s);
    int newer = r->language != NAT_PMP, older = r->language != PCP, has_port = 0, has_address = !seconds, refused = 0;
    for (unsigned turn = 0; turn < 3 && result == KR_ROUTER_SILENT && (newer || older); turn++) {
        uint64_t until = now_ms() + waits[turn];
        int speak_older = older && (turn || !newer);
        if (newer) ask_pcp(r, s, seconds);
        while (result == KR_ROUTER_SILENT && (newer || older)) {
            if (speak_older && older) {
                if (!has_address) send_datagram(s, what_address, sizeof what_address);
                if (!has_port) ask_nat_pmp(r, s, seconds);
                speak_older = 0;
            }
            if (!wait_for(r, s, 0, until)) break;
            uint8_t in[1100];
            int got = (int)recv(s, (char *)in, sizeof in, 0);
            if (got < 0 && !is_early()) newer = older = 0;  /* "Nobody has that port." */
            if (got < 4 || !(in[1] & 0x80u)) continue;
            if (in[0] == 2) {
                if (got < 60 || memcmp(in + 24, r->nonce, sizeof r->nonce)) {
                    if (in[3] == 1) older = 0;              /* That was about the older language, which it does not speak. */
                } else if (in[3]) {
                    newer = 0;
                    refused |= in[3] != 1;
                    speak_older = older;
                    snprintf(r->why, sizeof r->why, "PCP result %u", (unsigned)in[3]);
                } else if (newer && in[1] == 0x81u && in[36] == UDP && get16(in + 40) == r->port) {
                    r->outside_port = (unsigned short)get16(in + 42);
                    r->lasts = get32(in + 4);
                    if (get32(in + 52) == 0xFFFFu) write_address(r->outside, get32(in + 56));
                    r->language = PCP;
                    r->how = "PCP";
                    result = KR_ROUTER_OPEN;
                }
            } else if (in[0] == 0 && get16(in + 2)) {
                if (get16(in + 2) == 1) {                   /* "I do not know that version": the newer one */
                    newer = 0;
                    speak_older = older;
                    continue;
                }
                older = 0;
                refused = 1;
                snprintf(r->why, sizeof r->why, "NAT-PMP result %u", get16(in + 2));
            } else if (in[0] == 0 && older) {
                if (in[1] == 0x80u && got >= 12) {
                    write_address(r->outside, get32(in + 8));
                    has_address = 1;
                } else if (in[1] == 0x81u && got >= 16 && get16(in + 8) == r->port) {
                    r->outside_port = (unsigned short)get16(in + 10);
                    r->lasts = get32(in + 12);
                    has_port = 1;
                }
                if (!has_port || !has_address) continue;
                r->language = NAT_PMP;
                r->how = "NAT-PMP";
                result = KR_ROUTER_OPEN;
            }
        }
    }
    if (result == KR_ROUTER_SILENT && has_port) {           /* It has the port, and will not say what address it has. */
        r->language = NAT_PMP;
        r->how = "NAT-PMP";
        result = KR_ROUTER_OPEN;
    }
    close_socket(s);
    return result == KR_ROUTER_SILENT && refused ? KR_ROUTER_REFUSED : result;
}

/* ---- the web, as far as a router's pages need it ------------------------------------------------------------------- */

/* What a program on this network has: http://ADDRESS[:PORT]/PATH, nothing with a name in it. */
typedef struct {
    uint32_t address;
    unsigned port;
    char path[256];
    int rank;                                               /* who is asked first, see end_search */
} place;

/* A path goes into a line of a request, so it is only taken if it has nothing in it that could end that line. */
static int read_path(const char *text, size_t length, char out[256]) {
    if (length >= 256) return 0;
    for (size_t i = 0; i < length; i++)
        if (text[i] <= 0x20 || text[i] >= 0x7F || text[i] == '"' || text[i] == '<' || text[i] == '>') return 0;
    memcpy(out, text, length);
    out[length] = 0;
    return 1;
}

static int read_place(const char *text, size_t length, place *p) {
    char copy[320];
    if (length >= sizeof copy) return 0;
    memcpy(copy, text, length);
    copy[length] = 0;
    const char *at = copy;
    for (const char *scheme = "http://"; *scheme; scheme++, at++)
        if (tolower((unsigned char)*at) != *scheme) return 0;
    p->address = read_address(at, &at);
    p->port = 80;
    if (!p->address) return 0;
    if (*at == ':') {
        p->port = 0;
        for (at++; *at >= '0' && *at <= '9' && p->port < 65536u; at++) p->port = p->port * 10u + (unsigned)(*at - '0');
        if (!p->port || p->port > 65535u) return 0;
    }
    if (!*at) at = "/";
    return *at == '/' && read_path(at, strlen(at), p->path);
}

/* A field in the head of an answer, whatever its letters' size: what follows the colon, without the spaces around it */
static const char *head_field(const char *head, const char *name, size_t *length) {
    size_t n = strlen(name);
    for (const char *line = strchr(head, '\n'); line; line = strchr(line, '\n')) {
        line++;
        size_t i = 0;
        while (i < n && tolower((unsigned char)line[i]) == name[i]) i++;
        if (i < n || line[n] != ':') continue;
        const char *from = line + n + 1, *to;
        while (*from == ' ' || *from == '\t') from++;
        for (to = from; *to && *to != '\r' && *to != '\n';) to++;
        while (to > from && (to[-1] == ' ' || to[-1] == '\t')) to--;
        *length = (size_t)(to - from);
        return from;
    }
    return NULL;
}

/* An answer that came in pieces, each with its length before it, put together in place */
static void join_pieces(char *text) {
    char *from = text, *to = text;
    for (;;) {
        char *end;
        unsigned long n = strtoul(from, &end, 16);
        char *line = end == from ? NULL : strchr(end, '\n');
        if (!n || !line) break;
        from = line + 1;
        size_t there = strlen(from);
        if (n > there) n = (unsigned long)there;
        memmove(to, from, n);
        to += n;
        from += n;
        while (*from == '\r' || *from == '\n') from++;
    }
    *to = 0;
}

/* Send a request and wait for up to `ms` for the answer. Returns its number, 200 if all is well and 0 if none came. What it says is in
 * `text` then, without its head. */
static int fetch(const kr_router *r, uint32_t address, unsigned port, const char *request, char *text, size_t room, unsigned ms) {
    uint64_t until = now_ms() + ms;
    size_t length = strlen(request), sent = 0, got = 0;
    struct sockaddr_in to = socket_address(address, port);
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == NO_SOCKET) return 0;
    do_not_block(s);
    int error = 0, code = 0;
    socklen_t size = sizeof error;
    text[0] = 0;
    if (connect(s, (struct sockaddr *)&to, sizeof to) &&
        (!wait_for(r, s, 1, until) || getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&error, &size) || error)) length = 0;
    while (sent < length && wait_for(r, s, 1, until)) {
#ifdef MSG_NOSIGNAL
        int n = (int)send(s, request + sent, (int)(length - sent), MSG_NOSIGNAL);
#else
        int n = (int)send(s, request + sent, (int)(length - sent), 0);
#endif
        if (n < 0 && is_early()) continue;
        if (n <= 0) break;
        sent += (size_t)n;
    }
    const char *body = NULL;
    size_t whole = 0;
    int in_pieces = 0, has_length = 0;
    while (length && sent == length && got + 1 < room && wait_for(r, s, 0, until)) {
        int n = (int)recv(s, text + got, (int)(room - 1 - got), 0);
        if (n < 0 && is_early()) continue;
        if (n <= 0) break;                                              /* It is done, or gone. */
        for (int i = 0; i < n; i++)
            if (!text[got + (size_t)i]) text[got + (size_t)i] = ' ';    /* so that all of it is one string */
        got += (size_t)n;
        text[got] = 0;
        if (!body && (body = strstr(text, "\r\n\r\n")) != NULL) {
            size_t field;
            const char *value = head_field(text, "content-length", &field);
            body += 4;
            has_length = value && field && value < body;
            if (has_length) whole = (size_t)strtoul(value, NULL, 10);
            value = head_field(text, "transfer-encoding", &field);
            in_pieces = value && value < body && field >= 7 && !strncmp(value + field - 7, "chunked", 7);
        }
        size_t there = body ? got - (size_t)(body - text) : 0;
        if (body && !in_pieces && has_length && there >= whole) break;  /* Some keep the line open all the same. */
        if (body && in_pieces && there >= 5 && !strcmp(text + got - 5, "0\r\n\r\n")) break;
    }
    close_socket(s);
    if (body && !strncmp(text, "HTTP/1.", 7) && text[7] && text[8] == ' ') code = atoi(text + 9);
    if (code < 100 || code > 599) code = 0;
    if (!code) body = text + got;
    memmove(text, body, strlen(body) + 1);
    if (in_pieces) join_pieces(text);
    return code;
}

/* The next element of this name in a page, whatever stands before the name with a colon. Returns where to go on after it, or NULL. */
static int in_name(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.'; }

static const char *named(const char *at, const char *name) {           /* after "<" or "</": the end of the name if it is this one */
    size_t n = strlen(name);
    const char *colon = at;
    while (in_name(*colon)) colon++;
    if (*colon == ':') at = colon + 1;
    return !strncmp(at, name, n) && !in_name(at[n]) && at[n] != ':' ? at + n : NULL;
}

static const char *element(const char *at, const char *name, const char **text, size_t *length) {
    for (; (at = strchr(at, '<')) != NULL; at++) {
        const char *end = named(at + 1, name), *from;
        if (!end) continue;
        if (!(from = strchr(end, '>'))) return NULL;
        from++;
        *text = from;
        *length = 0;
        if (from[-2] == '/') return from;                               /* <name/> */
        for (end = from; (end = strstr(end, "</")) != NULL; end += 2) {
            const char *after = named(end + 2, name);
            if (!after) continue;
            while (*from == ' ' || *from == '\t' || *from == '\r' || *from == '\n') from++;
            const char *to = end;
            while (to > from && (to[-1] == ' ' || to[-1] == '\t' || to[-1] == '\r' || to[-1] == '\n')) to--;
            *text = from;
            *length = to > from ? (size_t)(to - from) : 0;
            return after;
        }
        return NULL;
    }
    return NULL;
}

/* What is in the first element of that name, if it fits, with "&amp;" read as "&". An empty text if there is none. */
static const char *value_of(const char *page, const char *name, char *out, size_t room) {
    const char *text;
    size_t length, n = 0;
    out[0] = 0;
    if (!element(page, name, &text, &length)) return out;
    for (size_t i = 0; i < length; i++) {
        if (n + 1 >= room) {
            n = 0;
            break;
        }
        out[n++] = text[i];
        if (text[i] == '&' && i + 5 <= length && !strncmp(text + i, "&amp;", 5)) i += 4;
    }
    out[n] = 0;
    return out;
}

/* ---- UPnP: find the router, read what it can do, and ask it ---------------------------------------------------------- */

static const char *const services[] = {"WANIPConnection:1", "WANIPConnection:2", "WANPPPConnection:1"};
#define SERVICE "urn:schemas-upnp-org:service:"
#define GATEWAY "urn:schemas-upnp-org:device:InternetGatewayDevice:"

static void send_search(const where *w, sock_t s) {
    /* The last one is for the router alone. Every television in the house would answer that. */
    static const char *const wanted[] = {GATEWAY "1", GATEWAY "2", SERVICE "WANIPConnection:1", SERVICE "WANPPPConnection:1", "upnp:rootdevice"};
    enum { ALL = sizeof wanted / sizeof wanted[0] };
    struct sockaddr_in all = socket_address(SEARCH_GROUP, SEARCH_PORT), one = socket_address(w->gateway, w->search);
    for (size_t i = 0; i < ALL; i++) {
        char text[320];
        int n = snprintf(text, sizeof text, "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: %s\r\n\r\n",
                         wanted[i]);
        if (!w->is_test && i + 1 < ALL) sendto(s, text, n, 0, (struct sockaddr *)&all, sizeof all);
        if (w->gateway) sendto(s, text, n, 0, (struct sockaddr *)&one, sizeof one);
    }
}

static sock_t begin_search(const kr_router *r, const where *w) {
    sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == NO_SOCKET) return s;
    struct sockaddr_in own = socket_address(r->own, 0);
    if (bind(s, (struct sockaddr *)&own, sizeof own)) {
        close_socket(s);
        return NO_SOCKET;
    }
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (const char *)&own.sin_addr, sizeof own.sin_addr);
    do_not_block(s);
    send_search(w, s);
    return s;
}

static int begins(const char *text, const char *with) { return text && !strncmp(text, with, strlen(with)); }

/* One more that has answered, in its place among the others. It may have answered before, about something less. */
static unsigned add_place(place found[DEVICES], unsigned n, const place *p) {
    unsigned at = 0;
    while (at < n && (found[at].address != p->address || found[at].port != p->port || strcmp(found[at].path, p->path))) at++;
    if (at == n && n < DEVICES) n++;
    else {
        if (at == n) at--;                                  /* All places are taken: the last one goes. */
        if (found[at].rank >= p->rank) return n;
    }
    for (; at && found[at - 1].rank < p->rank; at--) found[at] = found[at - 1];
    found[at] = *p;
    return n;
}

/* Who has answered, the router itself before all others. Once that one has said that it opens ports, nobody else is waited for. A
 * router may have more than one page, and one about the button for its Wi-Fi, say, can be the first to come. */
static unsigned end_search(const kr_router *r, const where *w, sock_t s, place found[DEVICES], uint64_t until) {
    enum { SOMEBODY, SOMEBODY_THAT_OPENS, ROUTER, ROUTER_THAT_OPENS };
    unsigned n = 0;
    while (wait_for(r, s, 0, until)) {
        char text[1500];
        struct sockaddr_in from;
        socklen_t length = sizeof from;
        int got = (int)recvfrom(s, text, sizeof text - 1, 0, (struct sockaddr *)&from, &length);
        if (got <= 0) continue;                             /* Windows tells of a search that nobody took. */
        text[got] = 0;
        size_t field;
        const char *location = head_field(text, "location", &field);
        place p;
        if (strncmp(text, "HTTP/1.", 7) || !location || !read_place(location, field, &p) || p.address != ntohl(from.sin_addr.s_addr))
            continue;
        const char *kind = head_field(text, "st", &field);
        int opens = begins(kind, GATEWAY) || begins(kind, SERVICE "WAN");
        p.rank = p.address == w->gateway ? opens ? ROUTER_THAT_OPENS : ROUTER : opens ? SOMEBODY_THAT_OPENS : SOMEBODY;
        n = add_place(found, n, &p);
        if (p.rank == ROUTER_THAT_OPENS) break;
    }
    close_socket(s);
    return n;
}

/* Have the router do something. Returns 200, or the number of its error, or 0 if there is no telling. */
static int act(const kr_router *r, const char *what, const char *with, char answer[ANSWER_ROOM], unsigned ms) {
    char body[1200], request[2048], host[16], error[8];
    int n = snprintf(body, sizeof body,
                     "<?xml version=\"1.0\"?>\r\n<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                     "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:%s xmlns:u=\"" SERVICE "%s\">%s</u:%s>"
                     "</s:Body></s:Envelope>\r\n", what, services[r->service], with, what);
    write_address(host, r->control_address);
    int m = snprintf(request, sizeof request,
                     "POST %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nContent-Length: %d\r\n"
                     "SOAPAction: \"" SERVICE "%s#%s\"\r\nConnection: close\r\n\r\n%s",
                     r->control_path, host, r->control_port, n, services[r->service], what, body);
    if (n < 0 || n >= (int)sizeof body || m < 0 || m >= (int)sizeof request) return 0;
    int code = fetch(r, r->control_address, r->control_port, request, answer, ANSWER_ROOM, ms);
    if (code == 200 || !code) return code;
    int said = atoi(value_of(answer, "errorCode", error, sizeof error));
    return said > 0 ? said : code;
}

/* Ask for outside_port, which may be taken: then for the ones after ours, and then for any. */
static kr_router_result ask_for_port(kr_router *r, char answer[ANSWER_ROOM], uint32_t others) {
    enum { TAKEN = 718, TAKEN_TOO = 729 };
    char with[700], text[64];
    int refused = 0;
    for (unsigned turn = 0; turn < 8 && !stopped(r); turn++) {
        unsigned port = !turn ? r->outside_port : turn < 4 ? r->port + turn : 49152u + (others >> turn) % 16384u;
        if (port > 65535u) port -= 16384u;
        snprintf(with, sizeof with, "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>", port);
        if (act(r, "GetSpecificPortMappingEntry", with, answer, 3000) == 200) {
            /* Some routers would take the port away from whoever has it. */
            if (read_address(value_of(answer, "NewInternalClient", text, sizeof text), NULL) != r->own ||
                atoi(value_of(answer, "NewInternalPort", text, sizeof text)) != r->port) continue;
            r->outside_port = (unsigned short)port;
            if (strcmp(value_of(answer, "NewPortMappingDescription", text, sizeof text), r->name)) {
                r->language = BY_HAND;                      /* The player has done it already, and it is not ours to take back. */
                r->how = "by hand";
                r->lasts = 0;
                return KR_ROUTER_OPEN;
            }
        }
        char own[16];
        write_address(own, r->own);
        for (;;) {
            snprintf(with, sizeof with,
                     "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>"
                     "<NewInternalPort>%u</NewInternalPort><NewInternalClient>%s</NewInternalClient><NewEnabled>1</NewEnabled>"
                     "<NewPortMappingDescription>%s</NewPortMappingDescription><NewLeaseDuration>%u</NewLeaseDuration>",
                     port, (unsigned)r->port, own, r->name, r->forever ? 0u : LEASE);
            int said = act(r, "AddPortMapping", with, answer, 4000);
            if (said == 200) {
                r->outside_port = (unsigned short)port;
                r->language = UPNP;
                r->how = "UPnP";
                r->lasts = r->forever ? 0 : LEASE;
                return KR_ROUTER_OPEN;
            }
            if (said == TAKEN || said == TAKEN_TOO) break;
            if (!said) {
                snprintf(r->why, sizeof r->why, "UPnP: no answer");
                return KR_ROUTER_SILENT;
            }
            if (!r->forever) {          /* 725 is "for ever or not at all", but not every router has the right number for that. */
                r->forever = 1;         /* So it stays until it is given back. */
                refused = said;
                continue;
            }
            snprintf(r->why, sizeof r->why, "UPnP error %d", refused ? refused : said);
            return KR_ROUTER_REFUSED;
        }
    }
    snprintf(r->why, sizeof r->why, "UPnP: the ports are taken");
    return KR_ROUTER_REFUSED;
}

/* A device that has answered: go through what it says it can do. A router may have several ways out, of which one is connected. */
static kr_router_result ask_device(kr_router *r, const place *device, char *page, char answer[ANSWER_ROOM], uint32_t others) {
    char request[512], host[16], text[320];
    write_address(host, device->address);
    snprintf(request, sizeof request, "GET %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\n\r\n", device->path, host, device->port);
    if (fetch(r, device->address, device->port, request, page, PAGE_ROOM, 3000) != 200) return KR_ROUTER_SILENT;
    place base = *device, other;
    value_of(page, "URLBase", text, sizeof text);
    if (text[0] && read_place(text, strlen(text), &other) && other.address == device->address) base = other;
    kr_router_result result = KR_ROUTER_SILENT;
    value_of(page, "deviceType", text, sizeof text);
    if (text[0] && device->address == r->gateway) result = KR_ROUTER_OFF;       /* unless there is something for this on its page */
    const char *one;
    size_t length;
    for (const char *at = page; (at = element(at, "service", &one, &length)) != NULL && !stopped(r);) {
        char service[1024], type[96];
        if (length >= sizeof service) continue;
        memcpy(service, one, length);
        service[length] = 0;
        value_of(service, "serviceType", type, sizeof type);
        unsigned k = 0;
        while (k < sizeof services / sizeof services[0] &&
               (strncmp(type, SERVICE, sizeof SERVICE - 1) || strcmp(type + sizeof SERVICE - 1, services[k]))) k++;
        if (k == sizeof services / sizeof services[0]) continue;
        if (result == KR_ROUTER_OFF) result = KR_ROUTER_SILENT;
        value_of(service, "controlURL", text, sizeof text);
        if (!text[0]) continue;
        place control = base;
        if (strstr(text, "://")) {
            if (!read_place(text, strlen(text), &control) || control.address != device->address) continue;
        } else {
            char path[640];
            const char *last = strrchr(base.path, '/');
            snprintf(path, sizeof path, "%.*s%s", text[0] == '/' || !last ? 0 : (int)(last - base.path) + 1, base.path, text);
            if (path[0] != '/' || !read_path(path, strlen(path), control.path)) continue;
        }
        r->service = k;
        r->control_address = control.address;
        r->control_port = control.port;
        memcpy(r->control_path, control.path, sizeof r->control_path);
        if (act(r, "GetExternalIPAddress", "", answer, 3000) != 200) continue;
        uint32_t outside = read_address(value_of(answer, "NewExternalIPAddress", text, sizeof text), NULL);
        if (!outside) {                                     /* This way out leads nowhere at the moment. */
            snprintf(r->why, sizeof r->why, "UPnP: the router is not connected");
            result = KR_ROUTER_REFUSED;
            continue;
        }
        write_address(r->outside, outside);
        r->forever = 0;                                     /* That was another one's word, if any. */
        result = ask_for_port(r, answer, others);
        if (result == KR_ROUTER_OPEN) return result;
    }
    return result;
}

/* ---- all of it --------------------------------------------------------------------------------------------------------- */

static uint32_t any_number(void) {
    uint32_t v = 0;
#ifdef _WIN32
    unsigned one;
    if (!rand_s(&one)) v = one;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        if (fread(&v, sizeof v, 1, f) != 1) v = 0;
        fclose(f);
    }
#endif
    return v ? v : (uint32_t)now_ms() * 2654435761u;
}

static where find_router(void) {
    where w = {0, SMALL_PORT, SEARCH_PORT, 0};
    const char *test = getenv("KR_ROUTER_AT"), *end;
    if (test) {
        w.is_test = 1;
        w.gateway = read_address(test, &end);
        if (w.gateway && sscanf(end, ":%u:%u", &w.mapping_port, &w.search) != 2) w.gateway = 0;
    } else {
        w.gateway = default_gateway();
    }
    return w;
}

static int network_up(void) {
#ifdef _WIN32
    WSADATA data;
    return !WSAStartup(MAKEWORD(2, 2), &data);              /* It counts how often. */
#else
    return 1;
#endif
}

static void network_down(void) {
#ifdef _WIN32
    WSACleanup();
#endif
}

static kr_router_result where_it_leads(const kr_router *r, kr_router_result result) {
    uint32_t outside = read_address(r->outside, NULL);
    return result == KR_ROUTER_OPEN && outside && !is_public(outside) ? KR_ROUTER_BEHIND : result;
}

int kr_router_inside(char inside[16]) {
    inside[0] = 0;
    if (!network_up()) return 0;
    where w = find_router();
    uint32_t own = own_address(w.gateway ? w.gateway : 0xC0000201u);
    network_down();
    if (own && (own >> 24 != 127u || w.is_test)) write_address(inside, own);
    return inside[0] && is_public(own);
}

kr_router_result kr_router_open(kr_router *r, unsigned short port, const char *address, const char *name,
                                int (*stop)(void *user), void *user) {
    memset(r, 0, sizeof *r);
    r->port = r->outside_port = port;
    r->stop = stop;
    r->user = user;
    r->how = "";
    size_t n = 0;
    for (; name && *name && n + 1 < sizeof r->name; name++)
        if (isalnum((unsigned char)*name) || strchr(" .-", *name)) r->name[n++] = *name;
    if (!n) snprintf(r->name, sizeof r->name, "Game");
    for (unsigned i = 0; i < sizeof r->nonce; i += 4) put32(r->nonce + i, any_number());
    if (!network_up()) return KR_ROUTER_OFFLINE;
    where w = find_router();
    r->gateway = w.gateway;
    r->own = address ? read_address(address, NULL) : own_address(w.gateway ? w.gateway : 0xC0000201u);
    kr_router_result result = KR_ROUTER_OFFLINE;
    if (r->own && (r->own >> 24 != 127u || w.is_test)) write_address(r->inside, r->own);
    if (r->inside[0] && !stopped(r)) {
        /* The search goes out first: its answers can come while the short languages are tried. */
        uint64_t began = now_ms();
        sock_t s = begin_search(r, &w);
        result = w.gateway ? ask_shortly(r, &w, LEASE) : KR_ROUTER_SILENT;
        if (result == KR_ROUTER_OPEN || s == NO_SOCKET) {
            if (s != NO_SOCKET) close_socket(s);
        } else {
            place found[DEVICES];
            send_search(&w, s);                             /* once more: a datagram may be lost */
            unsigned some = end_search(r, &w, s, found, began + 3500u);
            char *page = malloc(PAGE_ROOM + ANSWER_ROOM);
            for (unsigned i = 0; page && i < some && result != KR_ROUTER_OPEN && !stopped(r); i++) {
                kr_router_result said = ask_device(r, &found[i], page, page + PAGE_ROOM, any_number());
                if (said < result) result = said;           /* They stand in this order: who refuses says more than who is silent. */
            }
            free(page);
        }
        if (result != KR_ROUTER_OPEN && is_public(r->own)) {            /* no router's address, but one of its own */
            memcpy(r->outside, r->inside, sizeof r->outside);
            r->outside_port = port;
            r->how = "directly";
            result = KR_ROUTER_OPEN;
        }
    }
    network_down();
    return stopped(r) && result != KR_ROUTER_OPEN ? KR_ROUTER_STOPPED : where_it_leads(r, result);
}

kr_router_result kr_router_renew(kr_router *r) {
    kr_router_result result = KR_ROUTER_OPEN;
    if (r->language != NONE && r->language != BY_HAND && network_up()) {
        if (r->language == UPNP) {
            char *answer = malloc(ANSWER_ROOM);
            char text[64];
            uint32_t outside = answer && act(r, "GetExternalIPAddress", "", answer, 3000) == 200 ?
                read_address(value_of(answer, "NewExternalIPAddress", text, sizeof text), NULL) : 0;
            if (outside) write_address(r->outside, outside);
            if (answer) result = ask_for_port(r, answer, any_number());
            free(answer);
        } else {
            where w = find_router();
            w.gateway = r->gateway;
            result = ask_shortly(r, &w, LEASE);
        }
        network_down();
    }
    return where_it_leads(r, result);
}

int kr_router_close(kr_router *r) {
    int language = r->language, closed = 0;
    r->stop = NULL;                                         /* This is what comes after it. */
    if (language == NONE || language == BY_HAND || !network_up()) return 0;
    if (language == UPNP) {
        char with[200], *answer = malloc(ANSWER_ROOM);
        snprintf(with, sizeof with, "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol>",
                 (unsigned)r->outside_port);
        closed = answer && act(r, "DeletePortMapping", with, answer, 1500) == 200;
        free(answer);
    } else {
        where w = find_router();
        w.gateway = r->gateway;
        closed = ask_shortly(r, &w, 0) == KR_ROUTER_OPEN;
    }
    r->language = NONE;
    network_down();
    return closed;
}
