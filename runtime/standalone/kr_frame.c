/* A native game waits for frame boundaries and for its submitted picture.
 * All callback work is ordinary C. There is no device or interrupt dispatcher.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr/kr_console.h"
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"
#include "kr/kr_texture.h"
#include "../src/kr_capture.h"
#include "../src/kr_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/kr_present.inc"

void kr_event_at(kr_ctx *c, uint32_t pc) {
    (void)pc;
#ifdef KR_TRACE
    kr_trace_check_timeout();
#endif
    if (kr_cycles >= next_vblank_in) {
        /* Voice edits, sample writes and disc changes already mix up to
         * their exact tick. Finish the interval here before pacing, even
         * during loading. A scanline is only one or two samples. */
        kr_mixer_render(kr_audio_tick());
        kr_spent = 0;
        next_vblank_in += CYCLES_PER_FRAME;
        if (!kr_aside) {                            /* Else it is only a blank for what is done aside. */
            if (host && host->vblank) kr_on_host_stack(host_vblank, c);
            kr_safe_point_due = 1;
        }
        if (native) to_tell |= KR_AT_BLANK;
    }
    if (kr_cycles >= next_vblank_out) next_vblank_out += CYCLES_PER_FRAME;
    if (render_done_at && kr_cycles >= render_done_at) {
        render_done_at = 0;
        if (native) to_tell |= KR_PICTURE_DRAWN;
    }
    /* The port also waits for short intervals during loading. Keep the same
     * clock granularity whether it is drawing, loading or waiting for input. */
    uint64_t next = next_vblank_in < next_vblank_out ? next_vblank_in : next_vblank_out;
    if (render_done_at && render_done_at < next) next = render_done_at;
    kr_next_event = next < kr_cycles + CYCLES_PER_LINE ? next : kr_cycles + CYCLES_PER_LINE;

    if (in_irq || (c->sr & KR_SR_BL) || ((c->sr & KR_SR_IMASK) >> 4) >= GRAPHICS_LEVEL) return;
    while (to_tell) tell_native(c);
}

void kr_event(kr_ctx *c) { kr_event_at(c, 0); }

_Noreturn void kr_leave(void) {
    fprintf(stderr, "native: the game requested exit\n");
    if (getenv("KR_ABORT_ON_MENU")) abort();
    exit(0);
}

/* The port submits 32-byte geometry packets or writes pixels into texture
 * storage. Movie conversion and transfer are already done in the library. */
void kr_ta_write(kr_ctx *c, uint32_t phys, const uint32_t data[8]) {
    uint32_t dest = phys & 0x01FFFFFFu;
    if (dest < 0x00800000u) {
        if (!kr_aside) COUNT_EVENT(ta_blocks);
        kr_ta_track(c, data);
    } else if (dest >= 0x01000000u) {
        kr_vram_put(dest & 0x007FFFE0u, data, 8);
    } else {
        fprintf(stderr, "native: unsupported picture destination %08x\n", phys);
        abort();
    }
}

void kr_dev_register_state(void) {
    register_clock();
    kr_state_block("ta", &ta, sizeof ta, KR_STATE_GAME);
    register_presentation();
}
