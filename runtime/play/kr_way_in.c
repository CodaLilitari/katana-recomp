/* The way in through the router, on a thread of its own (kr_way_in.h).
 *
 * The log says what comes of it, but never the router's address: players send their logs to others.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_way_in.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <string.h>

enum { SOONEST = 30, LATEST = 86400,        /* s: a port is asked for again after half its time, but not more often or later than this */
       ONCE_MORE = 60000 };                 /* ms, after a router that had opened it has not answered, or has lost it */

static struct {
    SDL_Thread *thread;
    SDL_Mutex *lock;
    SDL_Condition *woken;
    unsigned short port;
    char address[16], name[33];
    /* under the lock */
    int over, answered;
    kr_router_result said;
    kr_router how;
} way;

static int is_over(void *unused) {
    (void)unused;
    SDL_LockMutex(way.lock);
    int over = way.over;
    SDL_UnlockMutex(way.lock);
    return over;
}

static int leads_in(kr_router_result said) { return said == KR_ROUTER_OPEN || said == KR_ROUTER_BEHIND; }

static void tell_log(kr_router_result said, const kr_router *r) {
    static const char *const words[] = {"open", "open, but the router is behind another one", "the router refuses",
        "the router has it switched off, or cannot do it", "no router answers", "this machine is on no network", "given up"};
    fprintf(stderr, "katana-recomp: online: the way in: %s", words[said]);
    if (leads_in(said)) fprintf(stderr, ": UDP port %u for our %u (%s)", (unsigned)r->outside_port, (unsigned)r->port, r->how);
    else if (r->why[0]) fprintf(stderr, " (%s)", r->why);
    fprintf(stderr, "\n");
}

static int SDLCALL keep_open(void *unused) {
    (void)unused;
    static kr_router r;
    kr_router_result said = KR_ROUTER_STOPPED, before = KR_ROUTER_STOPPED;
    int once = 0;                                           /* It has been open before. */
    while (!is_over(NULL)) {
        if (leads_in(said)) said = kr_router_renew(&r);
        else said = kr_router_open(&r, way.port, way.address[0] ? way.address : NULL, way.name, is_over, NULL);
        if (is_over(NULL)) break;
        if (said != before) tell_log(said, &r);
        before = said;
        once |= leads_in(said);
        Sint32 ms = !leads_in(said) ? once ? ONCE_MORE : -1 : !r.lasts ? -1 :
            (Sint32)(r.lasts < SOONEST ? SOONEST : r.lasts > LATEST ? LATEST : r.lasts) * 500;
        SDL_LockMutex(way.lock);
        way.said = said;
        way.how = r;
        way.answered = 1;
        if (!way.over) SDL_WaitConditionTimeout(way.woken, way.lock, ms);
        SDL_UnlockMutex(way.lock);
    }
    if (kr_router_close(&r)) fprintf(stderr, "katana-recomp: online: the way in: closed again\n");
    return 0;
}

void kr_way_in_end(void) {
    if (way.thread) {
        SDL_LockMutex(way.lock);
        way.over = 1;
        SDL_SignalCondition(way.woken);
        SDL_UnlockMutex(way.lock);
        SDL_WaitThread(way.thread, NULL);
    }
    SDL_DestroyCondition(way.woken);
    SDL_DestroyMutex(way.lock);
    memset(&way, 0, sizeof way);
}

void kr_way_in_ask(unsigned short port, const char *address, const char *name) {
    kr_way_in_end();
    way.port = port;
    SDL_strlcpy(way.address, address ? address : "", sizeof way.address);
    SDL_strlcpy(way.name, name, sizeof way.name);
    way.lock = SDL_CreateMutex();
    way.woken = SDL_CreateCondition();
    if (way.lock && way.woken) way.thread = SDL_CreateThread(keep_open, "way in", NULL);
    if (!way.thread) {
        way.answered = 1;
        way.said = KR_ROUTER_SILENT;
    }
}

int kr_way_in_state(kr_router_result *said, kr_router *how) {
    if (!way.port) return 0;
    if (way.thread) SDL_LockMutex(way.lock);
    int answered = way.answered;
    *said = way.said;
    *how = way.how;
    if (way.thread) SDL_UnlockMutex(way.lock);
    return answered ? 2 : 1;
}
