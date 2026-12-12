/* Generic native AICA/Shinobi request-ring transport, based on observed host
 * protocol behaviour. No peripheral SDK code is used.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_aica.h"

#include <stdio.h>
#include <string.h>

#define AICA_RAM_SIZE       (2u << 20)
#define IF_DOORBELL         0xC8u
#define IF_REQUEST_RING     0xD0u
#define IF_END              0xE8u  /* through the response offset at 0xE4 */
#define RING_ENTRIES        32u
#define RING_ENTRY_SIZE     16u
#define RING_SIZE           (RING_ENTRIES * RING_ENTRY_SIZE)
#define DOORBELL_VALUE      0xFFFFFFFFu
#define UNKNOWN_DIAG_LIMIT  8u

static struct {
    uint8_t *ram;
    uint32_t doorbell;
    uint32_t ring;
    uint32_t upload_cursor;
    unsigned consumer;
    unsigned unknown_diagnostics;
    int interface_valid;
    int retain_interface;
    int clear_on_doorbell;
    int driver_reloading;
    uint8_t cd_volume[2];
    uint8_t cd_pan[2];
} aica;

static uint32_t load32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void store32(uint8_t *p, uint32_t v) {
    memcpy(p, &v, sizeof v);
}

static int valid_interface(uint32_t doorbell, uint32_t ring) {
    /* Unpublished offsets (zero) and aliases of the header or the request
     * slots must never turn a normal RAM store into a transport operation. */
    return ((doorbell | ring) & 3u) == 0 &&
           doorbell >= IF_END && doorbell <= AICA_RAM_SIZE - 4u &&
           ring >= IF_END && ring <= AICA_RAM_SIZE - RING_SIZE &&
           (doorbell < ring || doorbell >= ring + RING_SIZE);
}

static void clear_ring_except_consumer(void) {
    for (unsigned i = 0; i < RING_ENTRIES; i++) {
        if (i == aica.consumer) continue;
        uint8_t *status = aica.ram + aica.ring + i * RING_ENTRY_SIZE;
        status[0] = 0;
        status[1] = 0;
    }
}

static void complete_request(const uint8_t packet[RING_ENTRY_SIZE]) {
    uint16_t command = (uint16_t)packet[0] | (uint16_t)packet[1] << 8;
    switch (command) {
    case 0x35:
        aica.cd_volume[0] = packet[2];
        aica.cd_volume[1] = packet[3];
        break;
    case 0x36:
        aica.cd_pan[0] = packet[2];
        aica.cd_pan[1] = packet[3];
        break;
    case 0x3E:                         /* setup */
    case 0x90:                         /* digital open */
    case 0x30:                         /* loop points */
        /* Transport completion is sufficient for bring-up. The audio effects of
         * these requests are intentionally still pending. */
        break;
    default:
        /* Unknown requests still complete at the transport layer. Bound diagnostics
         * by count, rather than host time, to keep execution deterministic. */
        if (aica.unknown_diagnostics < UNKNOWN_DIAG_LIMIT) {
            aica.unknown_diagnostics++;
            fprintf(stderr, "katana-recomp: unhandled AICA request %04x\n",
                    (unsigned)command);
        }
        break;
    }
}

static void consume_requests(void) {
    if (aica.clear_on_doorbell) {
        /* Initially entry 0 is the producer's first slot and every later slot is
         * uninitialised. Keep the current entry and all non-status payload bytes. */
        clear_ring_except_consumer();
        aica.clear_on_doorbell = 0;
    }

    /* At most one pass is possible without a producer notification. The copied packet
     * remains available to command handlers after only its low16 status is cleared. */
    for (unsigned n = 0; n < RING_ENTRIES; n++) {
        uint8_t *entry = aica.ram + aica.ring + aica.consumer * RING_ENTRY_SIZE;
        if (entry[0] == 0 && entry[1] == 0) break;

        uint8_t packet[RING_ENTRY_SIZE];
        memcpy(packet, entry, RING_ENTRY_SIZE);
        complete_request(packet);
        entry[0] = 0;
        entry[1] = 0;
        aica.consumer = (aica.consumer + 1u) & (RING_ENTRIES - 1u);
    }
}

void kr_aica_reset(uint8_t *ram) {
    memset(&aica, 0, sizeof aica);
    aica.ram = ram;
    aica.clear_on_doorbell = 1;
}

int kr_aica_write(uint32_t off, uint32_t size, uint32_t v) {
    if (!aica.ram || (size != 1 && size != 2 && size != 4) || off > AICA_RAM_SIZE - size)
        return 0;

    /* A write at the ARM entry point begins a sequential replacement image. Track its
     * extent so the first subsequent command is not mistaken for image data. */
    if (off == 0 && size == 4u && aica.interface_valid) {
        aica.driver_reloading = 1;
        aica.retain_interface = 1;
        aica.upload_cursor = size;
        return 0;
    } else if (aica.driver_reloading) {
        if (off == aica.upload_cursor) {
            aica.upload_cursor += size;
            /* The host checks for a free slot before writing its next command. Clear
             * occupied statuses as the image overwrites them, retaining every payload
             * byte and the host's current producer position. */
            if (off + size > aica.ring && off < aica.ring + RING_SIZE) {
                for (uint32_t i = 0; i < size; i++) {
                    uint32_t rel = off + i - aica.ring;
                    int status = rel < RING_SIZE && rel % RING_ENTRY_SIZE < 2u;
                    aica.ram[off + i] = status ? 0 : (uint8_t)(v >> (8u * i));
                }
                return 1;
            }
            /* An all-ones word inside the image is data, even at the doorbell. */
            return 0;
        }
        aica.driver_reloading = 0;
    }

    /* Interface writes outside an image upload select a new transport generation.
     * An in-place replacement instead retains the host's cached live interface. */
    if ((off < IF_DOORBELL + 4u && off + size > IF_DOORBELL) ||
        (off < IF_REQUEST_RING + 4u && off + size > IF_REQUEST_RING)) {
        aica.interface_valid = 0;
        aica.retain_interface = 0;
        aica.clear_on_doorbell = 1;
        return 0;
    }
    if (size != 4u || v != DOORBELL_VALUE) return 0;

    /* Read the published offsets only when selecting a new interface. */
    uint32_t doorbell = aica.doorbell;
    uint32_t ring = aica.ring;
    if (!aica.interface_valid || !aica.retain_interface) {
        doorbell = load32(aica.ram + IF_DOORBELL);
        ring = load32(aica.ram + IF_REQUEST_RING);
    }
    if (off != doorbell) return 0;
    if (!valid_interface(doorbell, ring)) {
        aica.interface_valid = 0;
        return 0;
    }

    store32(aica.ram + doorbell, v);

    if (!aica.interface_valid || aica.doorbell != doorbell || aica.ring != ring) {
        aica.consumer = 0;
        aica.doorbell = doorbell;
        aica.ring = ring;
        aica.clear_on_doorbell = 1;
        aica.interface_valid = 1;
    }
    consume_requests();
    return 1;
}

void kr_aica_get_cd_state(uint8_t volume[2], uint8_t pan[2]) {
    if (volume) {
        volume[0] = aica.cd_volume[0];
        volume[1] = aica.cd_volume[1];
    }
    if (pan) {
        pan[0] = aica.cd_pan[0];
        pan[1] = aica.cd_pan[1];
    }
}
