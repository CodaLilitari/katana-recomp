/* The way in through the router (kr_router.h), asked for, kept open and given back while the game goes on: on a thread of its own, since
 * every word with a router may take seconds.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_WAY_IN_H
#define KR_WAY_IN_H

#include "kr_router.h"

/* Milliseconds to renewal. A zero lifetime means no renewal, even a one-second grant is renewed halfway
 * through, and the longest sleep is twelve hours. Cap before multiplying to keep the timeout in range. */
static inline int32_t kr_way_in_renew_ms(uint32_t seconds) {
    return !seconds ? -1 : (int32_t)(seconds > 86400 ? 86400 : seconds) * 500;
}

/* Have the router asked for UDP `port`, for as long as the program goes on. Only once the player wants that. Again, if it was asked
 * before. `address` and `name` as for kr_router_open. */
void kr_way_in_ask(unsigned short port, const char *address, const char *name);

/* 0 while nothing was asked, 1 while there is no answer yet. Else 2, with the answer and how things stand. */
int kr_way_in_state(kr_router_result *said, kr_router *how);

/* Give it back and end the thread: at the end of the program, and nothing happens if nothing was asked. Takes two seconds at most. */
void kr_way_in_end(void);

#endif
