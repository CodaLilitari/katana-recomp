/* Minimal generic Maple controller support.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_MAPLE_H
#define KR_MAPLE_H

#include "kr/kr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Clear host buttons and reload KR_MAPLE_START and KR_MAPLE_SCRIPT at runtime init. */
void kr_maple_reset(void);

/* Handle one Maple DMA descriptor. The descriptor's control word and list traversal
 * remain the caller's responsibility. */
void kr_maple_frame(kr_ctx *c, uint32_t desc);

/* Set currently pressed buttons using active-high Maple button masks. */
void kr_maple_set_buttons(uint16_t pressed);

#ifdef __cplusplus
}
#endif
#endif /* KR_MAPLE_H */
