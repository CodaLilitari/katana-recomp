/* Run synthetic single-instruction functions against independent Python results.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "integer_ops.h"

const kr_fn_entry kr_fn_table[] = {{0, 0}}, kr_continuation_table[] = {{0, 0}};
const uint32_t kr_fn_count = 0, kr_continuation_count = 0;

static const char *const fields[] = {"R1", "R2", "T", "S", "MACH", "MACL", "RAM[0]", "RAM[4]"};

int main(void) {
    const uint32_t base = 0x8c000000u;
    FILE *vectors = fopen("integer.txt", "r");
    if (!vectors) return 1;
    kr_ram = calloc(1, 16u << 20);
    if (!kr_ram) return 1;
    kr_next_event = UINT64_MAX;
    uint32_t index, count = 0;
    while (fscanf(vectors, "%" SCNx32, &index) == 1) {
        uint32_t word, in[8], expected[8];
        if (index >= sizeof ops / sizeof ops[0] || fscanf(vectors, "%" SCNx32, &word) != 1) return 1;
        for (size_t i = 0; i < 8; ++i)
            if (fscanf(vectors, "%" SCNx32, &in[i]) != 1) return 1;
        for (size_t i = 0; i < 8; ++i)
            if (fscanf(vectors, "%" SCNx32, &expected[i]) != 1) return 1;
        kr_ctx c = {0};
        c.r[1] = in[0]; c.r[2] = in[1];
        c.t = in[2]; c.s = in[3];
        c.mach = in[4]; c.macl = in[5];
        kr_write32(&c, base, in[6]);
        kr_write32(&c, base + 4, in[7]);
        ops[index](&c);
        const uint32_t actual[] = {c.r[1], c.r[2], c.t, c.s, c.mach, c.macl,
                                   kr_read32(&c, base), kr_read32(&c, base + 4)};
        ++count;
        for (size_t i = 0; i < 8; ++i) {
            if (actual[i] != expected[i]) {
                fprintf(stderr, "vector %" PRIu32 ", opcode %04" PRIx32 ", %s: got %08" PRIx32
                        ", expected %08" PRIx32 "\n", count, word, fields[i], actual[i], expected[i]);
                return 1;
            }
        }
    }
    if (!feof(vectors) || ferror(vectors) || count != 11464) return 1;
    fclose(vectors);
    free(kr_ram);
    printf("SH-4 integer differential checks passed (%" PRIu32 " cases)\n", count);
    return 0;
}
