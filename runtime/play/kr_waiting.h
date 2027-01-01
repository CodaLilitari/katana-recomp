/* What is in the window while other players are still to come (docs/online.md#waiting).
 *
 * Whoever hosts sees whom the game waits for, where friends on the same network find it, and whether those elsewhere can come in: a
 * button has the router asked (kr_router.h), and nothing is asked of it before. Whoever joins sees how that goes, and what it may be if
 * it does not. An address that leads to somebody's home is not shown until that is wanted: many play with others looking on.
 *
 * No SDL and no sockets here. kr_play.c says how things stand, passes on what is pressed, and does what comes back.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_WAITING_H
#define KR_WAITING_H

#include "kr_router.h"

/* What a button does, and which one is chosen */
typedef enum {
    KR_WAITING_NOTHING,
    KR_WAITING_ASK,         /* have the router asked, or asked again */
    KR_WAITING_COPY,        /* the address, to send it to a friend: kr_waiting_address */
    KR_WAITING_SHOW,        /* or hide it again. The page does that itself. */
    KR_WAITING_RETRY,       /* start over after `failed` */
    KR_WAITING_LEAVE
} kr_waiting_act;

typedef struct {
    int hosting;                    /* or joining */
    unsigned players, here;         /* how many play, and how many have come, this one among them. 0 while a guest has not been told. */
    unsigned number;                /* a guest that is in: which player it is, from 2 on. 0 before. */
    unsigned port;                  /* the host's, UDP */
    char address[64];               /* joining: the host's, without the port */
    unsigned room;                  /* they meet at a relay, in this room. 0 if not. */
    const char *failed;             /* why nothing came of it, or NULL */
    int leads_back;                 /* leaving goes back into the game. Else the program ends. */
    uint64_t ms;                    /* how long the page has been there */

    /* hosting: this machine in its own network, and the way in from outside */
    int only_here;                  /* It listens to nobody but this machine. */
    char inside[16];                /* its address, "" if it is on no network */
    int inside_is_public;           /* which is one that the whole internet can reach */
    int on_windows;                 /* whose firewall may ask the player about the game at this moment */
    enum { KR_WAITING_NOT_ASKED, KR_WAITING_ASKING, KR_WAITING_ANSWERED } router;
    kr_router_result said;          /* and as in kr_router: */
    char outside[16];
    unsigned outside_port;
    const char *how;

    /* the page's own */
    kr_waiting_act chosen;          /* NOTHING: the first button, unless that is the one that leaves */
    int shows;                      /* the address */
    uint64_t copied;                /* until when it says so, in `ms` */
    uint64_t copy_failed;           /* until when to offer another try, without revealing the address */
} kr_waiting;

void kr_waiting_draw(const kr_waiting *w);

/* A key (KR_OVK_... in kr_overlay.h), or the arrow at a place in the picture of 640 by 480. Returns what is to be done now. */
kr_waiting_act kr_waiting_key(kr_waiting *w, unsigned key);
kr_waiting_act kr_waiting_mouse(kr_waiting *w, float x, float y, int clicked);
kr_waiting_act kr_waiting_copy(kr_waiting *w);              /* by a key of its own. Nothing if there is nothing to copy. */

void kr_waiting_copy_failed(kr_waiting *w);

/* What a friend has to be told, as ADDRESS:PORT. "" if it is not known. */
void kr_waiting_address(const kr_waiting *w, char out[32]);

#endif
