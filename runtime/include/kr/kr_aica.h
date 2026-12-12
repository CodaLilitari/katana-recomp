/* Generic native AICA/Shinobi request-ring transport.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_AICA_H
#define KR_AICA_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reset the transport and use the caller-owned 2 MiB AICA RAM allocation.
 * The RAM contents are not cleared by this function. */
void kr_aica_reset(uint8_t *ram);

/* Observe all RAM writes. Handle a 32-bit FFFFFFFF notification at the live
 * doorbell, or a replacement image store overlapping the cached request ring.
 * Returns 1 if the RAM store is complete, 0 for the core's plain-storage path. */
int kr_aica_write(uint32_t off, uint32_t size, uint32_t v);

/* Read the latest CD mixer values supplied by request commands 35 and 36. */
void kr_aica_get_cd_state(uint8_t volume[2], uint8_t pan[2]);

#ifdef __cplusplus
}
#endif
#endif /* KR_AICA_H */
