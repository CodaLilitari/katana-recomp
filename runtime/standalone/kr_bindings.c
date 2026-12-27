/* Numeric callbacks in game data map only to functions supplied by the port.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#define KR_BIND(key, handler) void handler(kr_ctx *c);
#include "kr_bindings.inc"
#undef KR_BIND

const kr_fn_entry kr_fn_table[] = {
#define KR_BIND(key, handler) {key, handler},
#include "kr_bindings.inc"
#undef KR_BIND
};
const uint32_t kr_fn_count = (uint32_t)(sizeof kr_fn_table / sizeof *kr_fn_table);
