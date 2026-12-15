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

/* The same for any port, 0 to 3 for A to D: the two calls above are port A's. */
void kr_maple_set_port(unsigned port, uint16_t pressed, uint8_t x, uint8_t y,
                       uint8_t left_trigger, uint8_t right_trigger);
void kr_maple_set_port_analog(unsigned port, uint8_t x, uint8_t y, uint8_t left_trigger, uint8_t right_trigger);

/* Plug a controller into port B, C or D, or pull it out. Port A always has one. A port
 * also answers when KR_MAPLE_PORTS counts it in (KR_MAPLE_PORTS=2: A and B) or the
 * script names it (docs/maple.md). A reset keeps what the host connected. */
void kr_maple_connect(unsigned port, int connected);
int kr_maple_connected(unsigned port);

#ifdef __cplusplus
}
#endif
#endif /* KR_MAPLE_H */
