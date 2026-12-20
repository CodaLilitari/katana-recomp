/* Test feature negotiation with real UDP peers on loopback. No SDL or disc.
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

/* A loopback intermediary lets us drop or alter a WELCOME without changing
 * the transport. Both endpoints use their normal public entry points. */
static void routed(unsigned players, int unsupported) {
    kr_net *host = peer(players, 0, 0x81);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(s != INVALID_SOCKET);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof addr;
    CHECK(!bind(s, (struct sockaddr *)&addr, length));
    CHECK(!getsockname(s, (struct sockaddr *)&addr, &length));
    kr_net *guest = peer(players, ntohs(addr.sin_port), 0x83);
    uint8_t packet[2048];
    receive_packet(s, guest, packet, 1, 16, 0x83);
    forward(s, host, packet, 16);
    receive_packet(s, host, packet, 2, 20, players == 2 ? 0x81 : 0);
    CHECK(!kr_net_ready(guest) && !kr_net_features(guest));
    if (unsupported) {
        packet[7] = players == 2 ? 0x85 : 1;  /* unoffered bit, or any bit in a larger session */
        forward(s, guest, packet, 20);
        CHECK(!kr_net_poll(guest, 100));
        CHECK(!kr_net_ready(guest) && !kr_net_features(guest));
        CHECK(strstr(kr_net_status(guest), "unsupported"));
    } else {
        /* Lose the first WELCOME. Late offers must not change either side.
         * Even a duplicate HELLO with different bits gets the same answer. */
        kr_net_offer(guest, 0);
        kr_net_offer(host, 0);
        receive_packet(s, guest, packet, 1, 16, 0x83);
        packet[7] = 0;
        forward(s, host, packet, 16);
        receive_packet(s, host, packet, 2, 20, 0x81);
        forward(s, guest, packet, 20);
        CHECK(kr_net_poll(guest, 100) && kr_net_ready(guest) && kr_net_ready(host));
        CHECK(kr_net_features(guest) == 0x81 && kr_net_features(host) == 0x81);
    }
    kr_net_close(guest);
    kr_net_close(host);
    closesocket(s);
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
    return 0;
}
