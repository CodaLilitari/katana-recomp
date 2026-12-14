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

/* Set the analog stick (0 left or up, 128 centred, 255 right or down) and the two
 * triggers (0 released, 255 fully pressed). The reset state is centred and released. */
void kr_maple_set_analog(uint8_t x, uint8_t y, uint8_t left_trigger, uint8_t right_trigger);

#ifdef __cplusplus
}
#endif
#endif /* KR_MAPLE_H */
