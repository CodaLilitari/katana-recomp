/* Fixture for the headless trace checks in tools/test_runtime.py.
 * Synthetic entries collide in the watch index but have different addresses.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

static void start(kr_ctx *c) {
    KR_ENTER(0x8C010000u);
    c->pr = 0x8C01000Cu;
    KR_ENTER(0x8C014000u);
    c->pr = 0x8C010020u;
    KR_ENTER(0x8C014000u);
    for (;;) KR_POLL(1024);
}

const kr_fn_entry kr_fn_table[] = {{0x8C010000u, start}};
const uint32_t kr_fn_count = 1;
const kr_fn_entry kr_continuation_table[] = {{0, NULL}};
const uint32_t kr_continuation_count = 0;
