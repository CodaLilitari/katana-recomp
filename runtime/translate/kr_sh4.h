/* katana-recomp: SH-4 code in a program that translates it itself (kr_translate.h).
 *
 * What an instruction is, and which functions an executable has. The same as recomp/sh4/isa.py and analysis.py, which
 * tools/recompile.py uses: from the same executable both find the same functions, tables and literals, and
 * tests/test_translate.py compares them. So whoever changes one of the two changes the other.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_SH4_H
#define KR_SH4_H

#include <stddef.h>
#include <stdint.h>

/* ---- instructions ------------------------------------------------------------------------------------------ */

enum {
    KR_SH4_BRANCH = 1u << 0,                            /* goes somewhere else, */
    KR_SH4_DELAY = 1u << 1,                             /* after the next instruction has been done, */
    KR_SH4_COND = 1u << 2,                              /* only if T is, or is not, set, */
    KR_SH4_CALL = 1u << 3,                              /* and leaves in PR where to come back to */
    KR_SH4_PCREL = 1u << 4,                             /* has a literal, or its address (mova) */
    KR_SH4_TRAP = 1u << 5,
    KR_SH4_NODELAY = 1u << 6,                           /* may not follow one with KR_SH4_DELAY */
    KR_SH4_TO_SR = 1u << 7,
    /* Which general registers it writes */
    KR_SH4_WRITES_N = 1u << 8, KR_SH4_WRITES_0 = 1u << 9, KR_SH4_MOVES_N = 1u << 10, KR_SH4_MOVES_M = 1u << 11
};

/* X(name, pattern, flags). In a pattern, the first bit first: n and m are registers, i an immediate, d a displacement and
 * b a banked register. Names say what goes where: RM_AT_RN is mov r{m},@r{n}, and D4 a displacement of four bits. */
#define KR_SH4_INSTRUCTIONS(X) \
    X(MOV_I_RN, "1110nnnniiiiiiii", WN) \
    X(MOVW_LIT_RN, "1001nnnndddddddd", PCREL | WN) \
    X(MOVL_LIT_RN, "1101nnnndddddddd", PCREL | WN) \
    X(MOV_RM_RN, "0110nnnnmmmm0011", WN) \
    X(MOVB_RM_AT_RN, "0010nnnnmmmm0000", 0) \
    X(MOVW_RM_AT_RN, "0010nnnnmmmm0001", 0) \
    X(MOVL_RM_AT_RN, "0010nnnnmmmm0010", 0) \
    X(MOVB_AT_RM_RN, "0110nnnnmmmm0000", WN) \
    X(MOVW_AT_RM_RN, "0110nnnnmmmm0001", WN) \
    X(MOVL_AT_RM_RN, "0110nnnnmmmm0010", WN) \
    X(MOVB_RM_DEC_RN, "0010nnnnmmmm0100", MN) \
    X(MOVW_RM_DEC_RN, "0010nnnnmmmm0101", MN) \
    X(MOVL_RM_DEC_RN, "0010nnnnmmmm0110", MN) \
    X(MOVB_RM_INC_RN, "0110nnnnmmmm0100", MM | WN) \
    X(MOVW_RM_INC_RN, "0110nnnnmmmm0101", MM | WN) \
    X(MOVL_RM_INC_RN, "0110nnnnmmmm0110", MM | WN) \
    X(MOVB_R0_D4_RN, "10000000nnnndddd", 0) \
    X(MOVW_R0_D4_RN, "10000001nnnndddd", 0) \
    X(MOVL_RM_D4_RN, "0001nnnnmmmmdddd", 0) \
    X(MOVB_D4_RM_R0, "10000100mmmmdddd", W0) \
    X(MOVW_D4_RM_R0, "10000101mmmmdddd", W0) \
    X(MOVL_D4_RM_RN, "0101nnnnmmmmdddd", WN) \
    X(MOVB_RM_R0_RN, "0000nnnnmmmm0100", 0) \
    X(MOVW_RM_R0_RN, "0000nnnnmmmm0101", 0) \
    X(MOVL_RM_R0_RN, "0000nnnnmmmm0110", 0) \
    X(MOVB_R0_RM_RN, "0000nnnnmmmm1100", WN) \
    X(MOVW_R0_RM_RN, "0000nnnnmmmm1101", WN) \
    X(MOVL_R0_RM_RN, "0000nnnnmmmm1110", WN) \
    X(MOVB_R0_D8_GBR, "11000000dddddddd", 0) \
    X(MOVW_R0_D8_GBR, "11000001dddddddd", 0) \
    X(MOVL_R0_D8_GBR, "11000010dddddddd", 0) \
    X(MOVB_D8_GBR_R0, "11000100dddddddd", W0) \
    X(MOVW_D8_GBR_R0, "11000101dddddddd", W0) \
    X(MOVL_D8_GBR_R0, "11000110dddddddd", W0) \
    X(MOVA_LIT_R0, "11000111dddddddd", PCREL | W0) \
    X(MOVT_RN, "0000nnnn00101001", WN) \
    X(SWAPB_RM_RN, "0110nnnnmmmm1000", WN) \
    X(SWAPW_RM_RN, "0110nnnnmmmm1001", WN) \
    X(XTRCT_RM_RN, "0010nnnnmmmm1101", WN) \
    X(MOVCAL_R0_AT_RN, "0000nnnn11000011", 0) \
    X(ADD_RM_RN, "0011nnnnmmmm1100", WN) \
    X(ADD_I_RN, "0111nnnniiiiiiii", WN) \
    X(ADDC_RM_RN, "0011nnnnmmmm1110", WN) \
    X(ADDV_RM_RN, "0011nnnnmmmm1111", WN) \
    X(CMPEQ_I_R0, "10001000iiiiiiii", 0) \
    X(CMPEQ_RM_RN, "0011nnnnmmmm0000", 0) \
    X(CMPHS_RM_RN, "0011nnnnmmmm0010", 0) \
    X(CMPGE_RM_RN, "0011nnnnmmmm0011", 0) \
    X(CMPHI_RM_RN, "0011nnnnmmmm0110", 0) \
    X(CMPGT_RM_RN, "0011nnnnmmmm0111", 0) \
    X(CMPPZ_RN, "0100nnnn00010001", 0) \
    X(CMPPL_RN, "0100nnnn00010101", 0) \
    X(CMPSTR_RM_RN, "0010nnnnmmmm1100", 0) \
    X(DIV1_RM_RN, "0011nnnnmmmm0100", WN) \
    X(DIV0S_RM_RN, "0010nnnnmmmm0111", 0) \
    X(DIV0U, "0000000000011001", 0) \
    X(DMULS_RM_RN, "0011nnnnmmmm1101", 0) \
    X(DMULU_RM_RN, "0011nnnnmmmm0101", 0) \
    X(DT_RN, "0100nnnn00010000", WN) \
    X(EXTSB_RM_RN, "0110nnnnmmmm1110", WN) \
    X(EXTSW_RM_RN, "0110nnnnmmmm1111", WN) \
    X(EXTUB_RM_RN, "0110nnnnmmmm1100", WN) \
    X(EXTUW_RM_RN, "0110nnnnmmmm1101", WN) \
    X(MACL_RM_INC_RN_INC, "0000nnnnmmmm1111", MM | MN) \
    X(MACW_RM_INC_RN_INC, "0100nnnnmmmm1111", MM | MN) \
    X(MULL_RM_RN, "0000nnnnmmmm0111", 0) \
    X(MULSW_RM_RN, "0010nnnnmmmm1111", 0) \
    X(MULUW_RM_RN, "0010nnnnmmmm1110", 0) \
    X(NEG_RM_RN, "0110nnnnmmmm1011", WN) \
    X(NEGC_RM_RN, "0110nnnnmmmm1010", WN) \
    X(SUB_RM_RN, "0011nnnnmmmm1000", WN) \
    X(SUBC_RM_RN, "0011nnnnmmmm1010", WN) \
    X(SUBV_RM_RN, "0011nnnnmmmm1011", WN) \
    X(AND_RM_RN, "0010nnnnmmmm1001", WN) \
    X(AND_I_R0, "11001001iiiiiiii", W0) \
    X(ANDB_I_R0_GBR, "11001101iiiiiiii", 0) \
    X(NOT_RM_RN, "0110nnnnmmmm0111", WN) \
    X(OR_RM_RN, "0010nnnnmmmm1011", WN) \
    X(OR_I_R0, "11001011iiiiiiii", W0) \
    X(ORB_I_R0_GBR, "11001111iiiiiiii", 0) \
    X(TASB_AT_RN, "0100nnnn00011011", 0) \
    X(TST_RM_RN, "0010nnnnmmmm1000", 0) \
    X(TST_I_R0, "11001000iiiiiiii", 0) \
    X(TSTB_I_R0_GBR, "11001100iiiiiiii", 0) \
    X(XOR_RM_RN, "0010nnnnmmmm1010", WN) \
    X(XOR_I_R0, "11001010iiiiiiii", W0) \
    X(XORB_I_R0_GBR, "11001110iiiiiiii", 0) \
    X(ROTL_RN, "0100nnnn00000100", WN) \
    X(ROTR_RN, "0100nnnn00000101", WN) \
    X(ROTCL_RN, "0100nnnn00100100", WN) \
    X(ROTCR_RN, "0100nnnn00100101", WN) \
    X(SHAD_RM_RN, "0100nnnnmmmm1100", WN) \
    X(SHAL_RN, "0100nnnn00100000", WN) \
    X(SHAR_RN, "0100nnnn00100001", WN) \
    X(SHLD_RM_RN, "0100nnnnmmmm1101", WN) \
    X(SHLL_RN, "0100nnnn00000000", WN) \
    X(SHLR_RN, "0100nnnn00000001", WN) \
    X(SHLL2_RN, "0100nnnn00001000", WN) \
    X(SHLR2_RN, "0100nnnn00001001", WN) \
    X(SHLL8_RN, "0100nnnn00011000", WN) \
    X(SHLR8_RN, "0100nnnn00011001", WN) \
    X(SHLL16_RN, "0100nnnn00101000", WN) \
    X(SHLR16_RN, "0100nnnn00101001", WN) \
    X(BF, "10001011dddddddd", BRANCH | COND) \
    X(BFS, "10001111dddddddd", BRANCH | COND | DELAY) \
    X(BT, "10001001dddddddd", BRANCH | COND) \
    X(BTS, "10001101dddddddd", BRANCH | COND | DELAY) \
    X(BRA, "1010dddddddddddd", BRANCH | DELAY) \
    X(BRAF_RN, "0000nnnn00100011", BRANCH | DELAY) \
    X(BSR, "1011dddddddddddd", BRANCH | DELAY | CALL) \
    X(BSRF_RN, "0000nnnn00000011", BRANCH | DELAY | CALL) \
    X(JMP_RN, "0100nnnn00101011", BRANCH | DELAY) \
    X(JSR_RN, "0100nnnn00001011", BRANCH | DELAY | CALL) \
    X(RTS, "0000000000001011", BRANCH | DELAY) \
    X(RTE, "0000000000101011", BRANCH | DELAY) \
    X(CLRMAC, "0000000000101000", 0) \
    X(CLRS, "0000000001001000", 0) \
    X(CLRT, "0000000000001000", 0) \
    X(SETS, "0000000001011000", 0) \
    X(SETT, "0000000000011000", 0) \
    X(NOP, "0000000000001001", 0) \
    X(LDTLB, "0000000000111000", 0) \
    X(SLEEP, "0000000000011011", 0) \
    X(TRAPA_I, "11000011iiiiiiii", TRAP | NODELAY) \
    X(OCBI_RN, "0000nnnn10010011", 0) \
    X(OCBP_RN, "0000nnnn10100011", 0) \
    X(OCBWB_RN, "0000nnnn10110011", 0) \
    X(PREF_RN, "0000nnnn10000011", 0) \
    X(LDC_RM_SR, "0100mmmm00001110", NODELAY | TO_SR) \
    X(LDC_RM_GBR, "0100mmmm00011110", 0) \
    X(LDC_RM_VBR, "0100mmmm00101110", 0) \
    X(LDC_RM_SSR, "0100mmmm00111110", 0) \
    X(LDC_RM_SPC, "0100mmmm01001110", 0) \
    X(LDC_RM_DBR, "0100mmmm11111010", 0) \
    X(LDC_RM_BANK, "0100mmmm1bbb1110", 0) \
    X(LDCL_RM_INC_SR, "0100mmmm00000111", MM | NODELAY | TO_SR) \
    X(LDCL_RM_INC_GBR, "0100mmmm00010111", MM) \
    X(LDCL_RM_INC_VBR, "0100mmmm00100111", MM) \
    X(LDCL_RM_INC_SSR, "0100mmmm00110111", MM) \
    X(LDCL_RM_INC_SPC, "0100mmmm01000111", MM) \
    X(LDCL_RM_INC_DBR, "0100mmmm11110110", MM) \
    X(LDCL_RM_INC_BANK, "0100mmmm1bbb0111", MM) \
    X(LDS_RM_MACH, "0100mmmm00001010", 0) \
    X(LDS_RM_MACL, "0100mmmm00011010", 0) \
    X(LDS_RM_PR, "0100mmmm00101010", 0) \
    X(LDSL_RM_INC_MACH, "0100mmmm00000110", MM) \
    X(LDSL_RM_INC_MACL, "0100mmmm00010110", MM) \
    X(LDSL_RM_INC_PR, "0100mmmm00100110", MM) \
    X(STC_SR_RN, "0000nnnn00000010", WN) \
    X(STC_GBR_RN, "0000nnnn00010010", WN) \
    X(STC_VBR_RN, "0000nnnn00100010", WN) \
    X(STC_SSR_RN, "0000nnnn00110010", WN) \
    X(STC_SPC_RN, "0000nnnn01000010", WN) \
    X(STC_SGR_RN, "0000nnnn00111010", WN) \
    X(STC_DBR_RN, "0000nnnn11111010", WN) \
    X(STC_BANK_RN, "0000nnnn1bbb0010", WN) \
    X(STCL_SR_DEC_RN, "0100nnnn00000011", MN) \
    X(STCL_GBR_DEC_RN, "0100nnnn00010011", MN) \
    X(STCL_VBR_DEC_RN, "0100nnnn00100011", MN) \
    X(STCL_SSR_DEC_RN, "0100nnnn00110011", MN) \
    X(STCL_SPC_DEC_RN, "0100nnnn01000011", MN) \
    X(STCL_SGR_DEC_RN, "0100nnnn00110010", MN) \
    X(STCL_DBR_DEC_RN, "0100nnnn11110010", MN) \
    X(STCL_BANK_DEC_RN, "0100nnnn1bbb0011", MN) \
    X(STS_MACH_RN, "0000nnnn00001010", WN) \
    X(STS_MACL_RN, "0000nnnn00011010", WN) \
    X(STS_PR_RN, "0000nnnn00101010", WN) \
    X(STSL_MACH_DEC_RN, "0100nnnn00000010", MN) \
    X(STSL_MACL_DEC_RN, "0100nnnn00010010", MN) \
    X(STSL_PR_DEC_RN, "0100nnnn00100010", MN) \
    X(FMOV_XM_XN, "1111nnnnmmmm1100", 0) \
    X(FMOV_AT_RM_XN, "1111nnnnmmmm1000", 0) \
    X(FMOV_XM_AT_RN, "1111nnnnmmmm1010", 0) \
    X(FMOV_RM_INC_XN, "1111nnnnmmmm1001", MM) \
    X(FMOV_XM_DEC_RN, "1111nnnnmmmm1011", MN) \
    X(FMOV_R0_RM_XN, "1111nnnnmmmm0110", 0) \
    X(FMOV_XM_R0_RN, "1111nnnnmmmm0111", 0) \
    X(FLDI0_FN, "1111nnnn10001101", 0) \
    X(FLDI1_FN, "1111nnnn10011101", 0) \
    X(FLDS_FM_FPUL, "1111mmmm00011101", 0) \
    X(FSTS_FPUL_FN, "1111nnnn00001101", 0) \
    X(FABS_FN, "1111nnnn01011101", 0) \
    X(FNEG_FN, "1111nnnn01001101", 0) \
    X(FADD_FM_FN, "1111nnnnmmmm0000", 0) \
    X(FSUB_FM_FN, "1111nnnnmmmm0001", 0) \
    X(FMUL_FM_FN, "1111nnnnmmmm0010", 0) \
    X(FDIV_FM_FN, "1111nnnnmmmm0011", 0) \
    X(FCMPEQ_FM_FN, "1111nnnnmmmm0100", 0) \
    X(FCMPGT_FM_FN, "1111nnnnmmmm0101", 0) \
    X(FMAC_FR0_FM_FN, "1111nnnnmmmm1110", 0) \
    X(FSQRT_FN, "1111nnnn01101101", 0) \
    X(FLOAT_FPUL_FN, "1111nnnn00101101", 0) \
    X(FTRC_FM_FPUL, "1111mmmm00111101", 0) \
    X(FCNVSD_FPUL_DN, "1111nnn010101101", 0) \
    X(FCNVDS_DM_FPUL, "1111mmm010111101", 0) \
    X(FIPR_FVM_FVN, "1111nnmm11101101", 0) \
    X(FTRV_XMTRX_FVN, "1111nn0111111101", 0) \
    X(FSCA_FPUL_DN, "1111nnn011111101", 0) \
    X(FSRRA_FN, "1111nnnn01111101", 0) \
    X(FRCHG, "1111101111111101", 0) \
    X(FSCHG, "1111001111111101", 0) \
    X(LDS_RM_FPSCR, "0100mmmm01101010", 0) \
    X(LDS_RM_FPUL, "0100mmmm01011010", 0) \
    X(LDSL_RM_INC_FPSCR, "0100mmmm01100110", MM) \
    X(LDSL_RM_INC_FPUL, "0100mmmm01010110", MM) \
    X(STS_FPSCR_RN, "0000nnnn01101010", WN) \
    X(STS_FPUL_RN, "0000nnnn01011010", WN) \
    X(STSL_FPSCR_DEC_RN, "0100nnnn01100010", MN) \
    X(STSL_FPUL_DEC_RN, "0100nnnn01010010", MN)

typedef enum {
    KR_SH4_NONE,                                        /* a value that is no instruction */
#define X(name, pattern, flags) SH4_##name,
    KR_SH4_INSTRUCTIONS(X)
#undef X
    KR_SH4_KINDS
} kr_sh4_kind;

typedef struct {
    uint32_t at;                                        /* its address */
    uint16_t kind, flags;                               /* one of the above */
    uint8_t n, m, b, i;                                 /* its fields as they stand there; a pair of floats by its first */
    uint16_t d;
} kr_sh4;

/* What `word` means at an address. kind is KR_SH4_NONE if it means nothing. */
kr_sh4 kr_sh4_decode(uint32_t at, uint16_t word);
/* Where a branch with a displacement goes, */
uint32_t kr_sh4_target(const kr_sh4 *s);
int kr_sh4_has_target(const kr_sh4 *s);
/* where a literal is (for mova: the address it makes), and how long it is */
uint32_t kr_sh4_literal(const kr_sh4 *s);
static inline int kr_sh4_has_literal(const kr_sh4 *s) { return (s->flags & KR_SH4_PCREL) != 0; }
static inline unsigned kr_sh4_literal_size(const kr_sh4 *s) { return s->kind == SH4_MOVW_LIT_RN ? 2 : 4; }
int kr_sh4_writes(const kr_sh4 *s, unsigned reg);
const char *kr_sh4_name(unsigned kind);

/* ---- an executable ------------------------------------------------------------------------------------------- */

typedef struct {                                        /* a table that a jump reads */
    uint32_t jump, table, count;                        /* where the jump is, and the table with so many entries */
    uint32_t first;                                     /* its targets are in `targets` from here on */
    uint8_t size;                                       /* of an entry: 1 or 2 bytes, 4 for whole addresses, 0 for a branch by a literal */
} kr_sh4_table;

typedef struct {
    uint32_t entry;
    uint32_t first, count;                              /* its instructions, in `instructions`, by address */
    uint32_t first_literal, literals;                   /* and the literals it loads, in the order in which they were found */
    uint32_t first_table, tables;
} kr_sh4_function;

typedef struct {
    const uint8_t *data;
    uint32_t base, bytes;
    kr_sh4_function *functions;                         /* by entry */
    uint32_t function_count;
    uint32_t *order;                                    /* and in the order in which they were found */
    uint32_t *instructions;                             /* addresses */
    struct { uint32_t at, size; } *literals;
    kr_sh4_table *tables;
    uint32_t *targets;
    uint8_t *written;                                   /* for each byte: a literal that begins here is written by code, so it is
                                                         * not what it is in the file when it is loaded */
} kr_sh4_program;

/* Finds the functions of an executable that starts at its first byte. `data` has to stay as long as the result is used. Returns 0
 * if there is not enough memory. */
int kr_sh4_discover(kr_sh4_program *p, const uint8_t *data, uint32_t bytes, uint32_t base);
void kr_sh4_forget(kr_sh4_program *p);

static inline int kr_sh4_inside(const kr_sh4_program *p, uint32_t at, uint32_t size) {
    return at >= p->base && at - p->base <= p->bytes && size <= p->bytes - (at - p->base);
}
uint32_t kr_sh4_canonical(const kr_sh4_program *p, uint32_t at);        /* the address that a mirror of main memory has here */
kr_sh4 kr_sh4_at(const kr_sh4_program *p, uint32_t at);
uint32_t kr_sh4_word(const kr_sh4_program *p, uint32_t at, unsigned size);       /* 1, 2 or 4 bytes */
const kr_sh4_function *kr_sh4_function_at(const kr_sh4_program *p, uint32_t entry);     /* NULL if none begins there */
const kr_sh4_table *kr_sh4_table_of(const kr_sh4_program *p, const kr_sh4_function *f, uint32_t jump);

/* What `reg` holds before the instruction at `at` of a function, as far as the instructions just before it say so (at most 48 without
 * a gap). Returns 0 if they do not. */
int kr_sh4_known(const kr_sh4_program *p, const kr_sh4_function *f, uint32_t at, unsigned reg, uint32_t *value);

#endif
