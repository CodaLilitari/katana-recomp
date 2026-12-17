/* Minimal generic Maple peripherals: controllers and memory units.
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

/* Read the live controller state for port (0 to 3 for A to D), combining host input,
 * KR_MAPLE_SCRIPT and KR_MAPLE_START exactly as a Maple Get Condition frame does. For a
 * native controller library (pd*) that bypasses Maple DMA polling. Returns 1 if the port
 * has a controller connected, 0 otherwise (filling released/centred defaults). */
int kr_maple_port_read(unsigned port, uint16_t *buttons, uint8_t *x, uint8_t *y,
                       uint8_t *left_trigger, uint8_t *right_trigger);

/* Plug a memory unit into expansion socket 1 or 2 of a port's controller, kept in the file
 * at path: a 128 KiB image, read now and written a block at a time as the game saves. A
 * missing file is created, formatted. A NULL path pulls the unit out. Returns 0, or -1
 * with the reason on standard error, leaving the socket empty (docs/maple.md#memory-units). */
int kr_maple_memory(unsigned port, unsigned socket, const char *path);

/* Plug in a folder of them: socket 1 of port A has a unit there, A1.bin, made if it is
 * missing, and so does any other socket whose file (A2.bin, B1.bin ... D2.bin) is there.
 * Returns how many, or -1 if A1.bin cannot be used. A unit in a port with no controller
 * answers once one is plugged in. */
int kr_maple_memory_folder(const char *folder);

/* For a native save library (runtime/lib/kr_backup.c), which works on the units without
 * the bus. The image of the unit in a socket, 256 blocks of 512 bytes, or NULL when the
 * socket is empty or its port has no controller: what is written to it is what the bus
 * then reads. A changed block reaches the unit's file when it is stored: 0, or -1 if the
 * file could not be written (reported once on standard error; the image keeps it). */
uint8_t *kr_maple_memory_image(unsigned port, unsigned socket);
int kr_maple_memory_store(unsigned port, unsigned socket, unsigned block);

#ifdef __cplusplus
}
#endif
#endif /* KR_MAPLE_H */
