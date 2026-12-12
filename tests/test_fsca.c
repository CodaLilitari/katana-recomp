/* Exhaustive FSCA phase coverage. No disc or firmware required.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <assert.h>
#include <stdio.h>

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

static uint32_t sweep(uint32_t mode) {
    kr_ctx c = {0};
    kr_set_fpscr(&c, mode);
    uint32_t hash = 0;
    for (uint32_t i = 0; i < 65536; ++i) {
        c.fpul = 0xBEEF0000u | i;
        kr_fsca(&c, 2);
        assert(c.fpul == (0xBEEF0000u | i) && c.fpscr == mode);
        float s = kr_f(&c, 2), t = kr_f(&c, 3);
        double angle = (double)i * (6.283185307179586 / 65536.0);
        assert(fabs(s - sin(angle)) <= 0x1p-21);
        assert(fabs(t - cos(angle)) <= 0x1p-21);
        if (!(i & 0x3FFFu)) {
            const float axis[] = {0, 1, 0, -1, 0};
            assert(s == axis[i >> 14] && t == axis[(i >> 14) + 1]);
        }
        c.fpul = i + 0x4000u;
        kr_fsca(&c, 14);
        assert(kr_f(&c, 14) == t && kr_f(&c, 15) == -s);
        hash = (hash * 65599u + c.fr[2]) * 65599u + c.fr[3];
    }
    return hash;
}

int main(void) {
    uint32_t nearest = sweep(0);
    uint32_t truncate = sweep(1);
    /* Reference binary32 sweeps, independently computed as in docs/fsca.md. */
    assert(nearest == 0x8C289600u && truncate == 0x0DCE8200u);
    printf("FSCA phase tests passed (%08x %08x)\n", nearest, truncate);
    return 0;
}
