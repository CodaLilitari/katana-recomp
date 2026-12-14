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

/* ARM reset register (bit 0). Release publishes the observed AUDIO64
 * workspace boundary for a matching interface. No ARM instructions run. */
void kr_aica_control_write(uint32_t value);
uint32_t kr_aica_control_read(void);

/* Sound-driver responses and the SH-4 interrupt line. Only the software
 * interrupt (bit 5) is modeled. Poll at resumable device events. */
void kr_aica_poll(void);
int kr_aica_irq(void);
void kr_aica_enable(uint32_t bits);
void kr_aica_ack(uint32_t bits);
uint32_t kr_aica_enabled(void);
uint32_t kr_aica_pending(void);

/* Bring the requested shared sample counter up to the current virtual time
 * before the core reads the underlying sound RAM. */
void kr_aica_before_read(uint32_t off, uint32_t size);

/* Observe RAM writes. A handled doorbell returns 1, otherwise the core must
 * store the value as ordinary sound RAM. */
int kr_aica_write(uint32_t off, uint32_t size, uint32_t v);

/* Mix the sound up to the present virtual time (kr_mixer.h), before a run ends. */
void kr_aica_finish_audio(void);

/* Read the latest CD mixer values supplied by request commands 35 and 36. */
void kr_aica_get_cd_state(uint8_t volume[2], uint8_t pan[2]);

#ifdef __cplusplus
}
#endif
#endif /* KR_AICA_H */
