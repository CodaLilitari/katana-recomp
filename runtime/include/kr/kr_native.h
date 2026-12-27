/* Interface for a game that no longer needs the recompiler.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_NATIVE_H
#define KR_NATIVE_H
#include "kr.h"

/* Provided by the game along with kr_boot_base, kr_boot_bytes and kr_boot_sha256.
 * Only explicit, portable C checkpoints may cross process boundaries. */
int kr_native_can_resume(const kr_ctx *saved);
void kr_native_resume(kr_ctx *c, uint32_t checkpoint);

#endif
