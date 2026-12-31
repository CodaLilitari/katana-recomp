/* A way in through the router, for whoever hosts (docs/online.md#the-router).
 *
 * A machine at home has an address that only its own network knows. The router has the one that others can reach, and lets nobody
 * in whom nobody has asked for. It can be told to pass a port on: by hand, in its settings, or by a program on the network, in one
 * of three languages: PCP (RFC 6887), NAT-PMP (RFC 6886) and UPnP's Internet Gateway Device. This speaks all three, asks for one UDP
 * port of this machine and nothing else, and gives it back.
 *
 * Only do this if the player has said yes. All of it waits for answers, for seconds if there are none, so it belongs on a thread of
 * its own. No SDL here.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_ROUTER_H
#define KR_ROUTER_H

#include <stdint.h>

typedef enum {
    KR_ROUTER_OPEN,         /* Others reach this machine at `outside` and `outside_port`. */
    KR_ROUTER_BEHIND,       /* The router passes the port on, but is not on the internet itself: behind it is another one, in the
                             * same house or at the provider, who shares one address among many. */
    KR_ROUTER_REFUSED,      /* A router has answered and does not do it. */
    KR_ROUTER_OFF,          /* It has answered, and among what it offers this is missing: switched off, most likely. */
    KR_ROUTER_SILENT,       /* None has answered in any of the three languages. */
    KR_ROUTER_OFFLINE,      /* This machine is on no network. */
    KR_ROUTER_STOPPED       /* `stop` has said so. */
} kr_router_result;

typedef struct {
    unsigned short port;                    /* of this machine */
    unsigned short outside_port;            /* and the router's for it: mostly the same, another one if that was taken */
    char inside[16], outside[16];           /* the addresses of both, "" while unknown. The router may tell its own and still refuse. */
    uint32_t lasts;                         /* seconds until it has to be asked for again, 0 if it need not be */
    const char *how;                        /* "PCP", "NAT-PMP", "UPnP" or, if the player has set it up in the router, "by hand" */

    /* What it takes to ask again and to give the port back */
    int (*stop)(void *user);                /* asked every now and then: 1 to give up */
    void *user;
    int language;
    uint32_t own, gateway;
    uint8_t nonce[12];
    char name[33];
    uint32_t control_address;
    unsigned control_port, service, forever;
    char control_path[256];
    char why[80];                           /* what a router that refuses has said, for the log */
} kr_router;

/* The address of this machine in its own network, the one that faces the router, or "" if it is on none. Returns 1 if that is one which
 * the whole internet can reach. Nothing is sent for this. */
int kr_router_inside(char inside[16]);

/* Ask for UDP `port`. `name` is what the router's own pages show for it. `address` is the one of this machine that the port is on, or
 * NULL for the one that faces the router. */
kr_router_result kr_router_open(kr_router *r, unsigned short port, const char *address, const char *name,
                                int (*stop)(void *user), void *user);

/* Ask for it again, before `lasts` is over. The outside may be another one afterwards. */
kr_router_result kr_router_renew(kr_router *r);

/* Give it back, if it was got. Waits for a second or two at most. Returns 1 if the router says that it is closed now. */
int kr_router_close(kr_router *r);

#endif
