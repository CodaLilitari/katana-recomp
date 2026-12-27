/* A native program with a data callback, a resume point and no sound commands.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr_native.h"
#include "kr/kr_mixer.h"
#include "kr/kr_state.h"
#include "kr_host.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

void kr_runtime_init(void);
const uint8_t kr_boot_sha256[32] = {0};
const uint32_t kr_boot_bytes = 32, kr_boot_base = 0x8c001234u;

static unsigned blanks, samples, late, deliveries;

void sample_callback(kr_ctx *c) {
    c->r[0] = c->r[4] + 7;
}

static uint32_t supported = 42;
int kr_native_can_resume(const kr_ctx *c) { return c->resume == supported; }

void kr_native_resume(kr_ctx *c, uint32_t checkpoint) {
    assert(c->resume == 0 && checkpoint == 42);
    c->r[4] = checkpoint;
    kr_call(c, kr_boot_base);
}

static void audio(const int16_t *frames, unsigned count, void *user) {
    (void)user;
    for (unsigned i = 0; i < count * 2; ++i) assert(frames[i] == 0);
    samples += count;
    ++deliveries;
}

static void vblank(kr_ctx *c) {
    (void)c;
    /* Pacing happens here. A later burst of silence cannot fix a dry device. */
    if (samples != kr_audio_tick()) ++late;
    ++blanks;
}

/* A still image belongs in a disk file. Neither a network fingerprint nor
 * a rollback should ever ask the renderer to read back that image. */
static unsigned readbacks, restores;
static uint8_t picture, marker;
static size_t image_size(void *user) { (void)user; return 1; }
static void image_save(void *user, uint8_t *out) {
    (void)user;
    ++readbacks;
    *out = picture;
}
static int image_load(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    if (size != 1) return 0;
    if (apply) { ++restores; picture = *in; }
    return 1;
}

static void check_resume(kr_ctx *c) {
    kr_state_part("image", &(kr_state_code){image_size, image_save, image_load, NULL}, KR_STATE_FILE_ONLY);
    kr_state_block("after-image", &marker, sizeof marker, KR_STATE_GAME);
    c->resume = 42;
    marker = 1;
    picture = 7;
    size_t size = kr_state_size();
    uint8_t *file = malloc(size);
    assert(file && kr_state_save(c, file, size) == size && readbacks == 1);
    uint64_t hash = kr_state_hash(c, KR_STATE_GAME | KR_STATE_HOST);
    picture = 8;
    assert(kr_state_hash(c, KR_STATE_GAME | KR_STATE_HOST) == hash);
    assert(kr_state_ring(2) && kr_state_checkpoint(c, 1));
    marker = 2;
    picture = 9;
    assert(kr_state_checkpoint(c, 2));
    assert(kr_state_rewind(c, 1));
    assert(marker == 1 && picture == 9 && !restores && readbacks == 1);

    /* The new program no longer recognizes this loop. Reject the file
     * before changing any live state, including the rollback history. */
    supported = 43;
    marker = 3;
    c->r[0] = 11;
    assert(!kr_state_load(c, file, size));
    assert(marker == 3 && picture == 9 && c->r[0] == 11 && !restores && kr_state_kept() == 1);
    supported = 42;
    assert(kr_state_load(c, file, size));
    assert(marker == 1 && picture == 7 && c->r[0] == 10 && restores == 1 && !kr_state_kept());
    assert(kr_state_ring(0));
    free(file);
}

int main(void) {
    static const kr_host host = {.vblank = vblank};
    kr_ctx c = {0};
    kr_runtime_init();
    c.r[4] = 3;
    kr_call(&c, 0xac001234u);    /* alias of the same data address */
    assert(c.r[0] == 10);
    check_resume(&c);
    kr_go_on(&c);
    assert(c.r[0] == 49);

    kr_mixer_set_sink(audio, NULL);
    kr_host_attach(&host);
    for (unsigned i = 1; i <= 60 * 525; ++i) {
        kr_cycles = (uint64_t)i * KR_FRAME_CYCLES / 525u;
        kr_event(&c);
    }
    /* Finish the partial interval after the last blank. With no commands
     * there is no reason to wake an output device once per scanline. */
    kr_mixer_render(kr_audio_tick());
    if (blanks != 60 || late || samples != kr_audio_tick() || deliveries > 4 * blanks) {
        fprintf(stderr, "native clock: %u blanks, %u late, %u samples in %u deliveries\n",
                blanks, late, samples, deliveries);
        return 1;
    }
    printf("Native callbacks, checkpoint and mixer clock passed (%u deliveries)\n", deliveries);
    return 0;
}
