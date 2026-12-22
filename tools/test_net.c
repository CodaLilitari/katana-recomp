/* Test feature negotiation and time keeping with real UDP peers on loopback. No SDL or disc.
 * From the Katana root (add -lws2_32 on Windows):
 *   cc -std=c11 -Wall -Wextra -Werror tools/test_net.c runtime/play/kr_net.c -o /tmp/test-net
 *   timeout 10s /tmp/test-net
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#define _POSIX_C_SOURCE 200809L
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define closesocket close
#endif

#include "../runtime/play/kr_net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static const uint64_t identity = UINT64_C(0x1234567887654321);
enum { HELLO = 1, WELCOME = 2, HELLO_SIZE = 20, WELCOME_SIZE = 24, BEFORE_PORTS = 4 };   /* so much shorter then */

static kr_net *peer(unsigned players, unsigned short port, uint8_t offer) {
    char address[32], error[160];
    snprintf(address, sizeof address, "127.0.0.1:%u", (unsigned)port);
    kr_net *n = port ? kr_net_join(address, identity, error, sizeof error)
                     : kr_net_host("127.0.0.1", 0, players, 2, identity, error, sizeof error);
    if (!n) fprintf(stderr, "%s\n", error);
    CHECK(n && kr_net_listening(n));
    if (offer) kr_net_offer(n, offer);  /* unmodified callers offer nothing */
    CHECK(!kr_net_ready(n) && kr_net_features(n) == 0);
    return n;
}

static void session(unsigned players, uint8_t host, uint8_t guest, uint8_t expected) {
    kr_net *p[KR_NET_PORTS] = {peer(players, 0, host)};
    for (unsigned i = 1; i < players; i++) p[i] = peer(players, kr_net_listening(p[0]), guest);
    for (unsigned attempt = 0; attempt < 250; attempt++) {
        unsigned ready = 0;
        for (unsigned i = 0; i < players; i++) {
            CHECK(kr_net_poll(p[i], 1));
            CHECK(kr_net_features(p[i]) == (kr_net_ready(p[i]) ? expected : 0));
            ready += kr_net_ready(p[i]);
        }
        if (ready == players) break;
    }
    for (unsigned i = 0; i < players; i++) {
        CHECK(kr_net_ready(p[i]) && kr_net_players(p[i]) == players);
        kr_net_close(p[i]);
    }
}

static void forward(SOCKET s, kr_net *to, const uint8_t *packet, int size) {
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(kr_net_listening(to));
    CHECK(sendto(s, (const char *)packet, size, 0, (struct sockaddr *)&addr, sizeof addr) == size);
}

/* Only forward handshake packets. The ready host may also send readings. */
static void receive_packet(SOCKET s, kr_net *from, uint8_t *packet, int type, int size, int mask) {
    for (unsigned i = 0; i < 100; i++) {
        CHECK(kr_net_poll(from, 4));
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        struct timeval wait = {0, 2000};
        int ready = select((int)s + 1, &fds, NULL, NULL, &wait);
        CHECK(ready >= 0);
        if (!ready) continue;
        int n = (int)recv(s, (char *)packet, 2048, 0);
        CHECK(n >= 8 && memcmp(packet, "KRNP\1", 5) == 0);
        if (packet[5] == 3) continue;
        CHECK(n == size && packet[5] == type && packet[7] == mask);
        return;
    }
    CHECK(0 && "missing handshake packet");
}

/* A loopback intermediary lets us drop or alter a packet without changing
 * the transport. Both endpoints use their normal public entry points. */
static SOCKET between(unsigned short *port) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(s != INVALID_SOCKET);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof addr;
    CHECK(!bind(s, (struct sockaddr *)&addr, length));
    CHECK(!getsockname(s, (struct sockaddr *)&addr, &length));
    *port = ntohs(addr.sin_port);
    return s;
}

static void routed(unsigned players, int unsupported) {
    kr_net *host = peer(players, 0, 0x81);
    unsigned short port;
    SOCKET s = between(&port);
    kr_net *guest = peer(players, port, 0x83);
    uint8_t packet[2048];
    receive_packet(s, guest, packet, HELLO, HELLO_SIZE, 0x83);
    forward(s, host, packet, HELLO_SIZE);
    receive_packet(s, host, packet, WELCOME, WELCOME_SIZE, players == 2 ? 0x81 : 0);
    CHECK(!kr_net_ready(guest) && !kr_net_features(guest));
    if (unsupported) {
        packet[7] = players == 2 ? 0x85 : 1;  /* unoffered bit, or any bit in a larger session */
        forward(s, guest, packet, WELCOME_SIZE);
        CHECK(!kr_net_poll(guest, 100));
        CHECK(!kr_net_ready(guest) && !kr_net_features(guest));
        CHECK(strstr(kr_net_status(guest), "unsupported"));
    } else {
        /* Lose the first WELCOME. Late offers must not change either side.
         * Even a duplicate HELLO with different bits gets the same answer. */
        kr_net_offer(guest, 0);
        kr_net_offer(host, 0);
        receive_packet(s, guest, packet, HELLO, HELLO_SIZE, 0x83);
        packet[7] = 0;
        forward(s, host, packet, HELLO_SIZE);
        receive_packet(s, host, packet, WELCOME, WELCOME_SIZE, 0x81);
        forward(s, guest, packet, WELCOME_SIZE);
        CHECK(kr_net_poll(guest, 100) && kr_net_ready(guest) && kr_net_ready(host));
        CHECK(kr_net_features(guest) == 0x81 && kr_net_features(host) == 0x81);
    }
    kr_net_close(guest);
    kr_net_close(host);
    closesocket(s);
}

/* Two players run the same port only if both have the same. `old` is who has a build from before ports: the guest (1) or
 * the host (2) neither sends its number nor reads the other's. */
static void ports(uint32_t of_host, uint32_t of_guest, int old, int expected) {
    kr_net *host = peer(2, 0, 0);
    unsigned short port;
    SOCKET s = between(&port);
    kr_net *guest = peer(2, port, 0);
    kr_net_offer_port(host, of_host);
    kr_net_offer_port(guest, of_guest);
    uint8_t packet[2048];
    receive_packet(s, guest, packet, HELLO, HELLO_SIZE, 0);
    forward(s, host, packet, old == 1 ? HELLO_SIZE - BEFORE_PORTS : HELLO_SIZE);
    receive_packet(s, host, packet, WELCOME, WELCOME_SIZE, 0);
    CHECK(!kr_net_same_port(guest));                    /* not before it is ready */
    kr_net_offer_port(guest, of_host);                  /* too late to matter */
    forward(s, guest, packet, old == 2 ? WELCOME_SIZE - BEFORE_PORTS : WELCOME_SIZE);
    CHECK(kr_net_poll(guest, 100) && kr_net_ready(guest) && kr_net_ready(host));
    if (old != 2) CHECK(kr_net_same_port(host) == expected);
    if (old != 1) CHECK(kr_net_same_port(guest) == expected);
    kr_net_close(guest);
    kr_net_close(host);
    closesocket(s);
}

/* One machine goes on to frame 30, the other stops at 10. Each knows how far apart they are: the
 * first is ahead, by less and less as the time goes on that the other's readings do not show,
 * and the other is behind. A line of 5 ms each way (KR_NET_LAG), or there would be none to measure. */
static void keeping_time(void) {
#ifdef _WIN32
    CHECK(!_putenv("KR_NET_LAG=5"));
#else
    CHECK(!setenv("KR_NET_LAG", "5", 1));
#endif
    kr_net *p[2] = {peer(2, 0, 0)};
    p[1] = peer(2, kr_net_listening(p[0]), 0);
    for (unsigned i = 0; i < 1000 && !(kr_net_ready(p[0]) && kr_net_ready(p[1])); i++)
        CHECK(kr_net_poll(p[0], 1) && kr_net_poll(p[1], 1));
    CHECK(kr_net_ready(p[0]) && kr_net_ready(p[1]));
    CHECK(kr_net_ahead(p[0], 1) == 0 && kr_net_ahead(p[1], 1) == 0);    /* nothing known yet */
    const kr_net_pad pad = {0, 128, 128, 0, 0};
    for (uint64_t frame = 1; frame <= 30; frame++) {
        kr_net_local(p[0], frame + kr_net_delay(p[0]), &pad);
        if (frame <= 10) kr_net_local(p[1], frame + kr_net_delay(p[1]), &pad);
        for (unsigned i = 0; i < 4; i++) CHECK(kr_net_poll(p[0], 1) && kr_net_poll(p[1], 1));
    }
    for (unsigned i = 0; i < 1000 && !(kr_net_known(p[1], 0) == 32 && kr_net_known(p[0], 1) == 12 && kr_net_rtt(p[0]) &&
                                       kr_net_rtt(p[1])); i++)
        CHECK(kr_net_poll(p[0], 1) && kr_net_poll(p[1], 1));
    double first = kr_net_ahead(p[0], 30), second = kr_net_ahead(p[1], 10);
    unsigned line = kr_net_rtt(p[0]);
    CHECK(line >= 10 && line < 1000);
    CHECK(first < 20 - line / 2 * 0.06 + 0.001 && second <= -20 - kr_net_rtt(p[1]) / 2 * 0.06 + 0.001);
    CHECK(kr_net_ahead(p[0], 40) - first > 9 && kr_net_ahead(p[0], 40) - first < 10.001);
    kr_net_close(p[0]);
    kr_net_close(p[1]);
}

int main(void) {
    session(2, 0, 0, 0);
    session(2, 1, 0, 0);
    session(2, 0, 1, 0);
    session(2, 1, 1, 1);
    session(2, 0xa5, 0x93, 0x81);
    session(3, 1, 1, 0);
    session(4, 0xff, 0xff, 0);
    routed(2, 0);
    routed(2, 1);
    routed(3, 1);
    puts("Loopback feature negotiation passed");
    ports(7, 7, 0, 1);
    ports(7, 8, 0, 0);
    ports(7, 0, 0, 0);
    ports(0, 7, 0, 0);
    ports(0, 0, 0, 0);
    ports(7, 7, 1, 0);
    ports(7, 7, 2, 0);
    puts("Loopback agreement on the port passed");
    keeping_time();
    puts("Loopback time keeping passed");
    return 0;
}
