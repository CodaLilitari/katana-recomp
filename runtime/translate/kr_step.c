/* katana-recomp: one SH-4 instruction in C, for translated code (kr_translate.h).
 *
 * The translator has the common instructions in the code itself. For the rest it calls kr_step, which does what
 * recomp/sh4/emit.py writes for the same instruction. Branches, sleep, trapa and pref are never done here.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr_sh4.h"
#include "kr_step.h"

#include <math.h>

#define PR (c->fpscr & KR_FPSCR_PR)
#define SZ (c->fpscr & KR_FPSCR_SZ)

static uint32_t from8(uint8_t v) { return (uint32_t)(int32_t)(int8_t)v; }
static uint32_t from16(uint16_t v) { return (uint32_t)(int32_t)(int16_t)v; }

/* ldc, lds, stc and sts: the register that is not a general one. NULL for SR and FPSCR, which are more than a number. */
static uint32_t *other(kr_ctx *c, const kr_sh4 *s) {
    switch (s->kind) {
    case SH4_LDC_RM_GBR: case SH4_LDCL_RM_INC_GBR: case SH4_STC_GBR_RN: case SH4_STCL_GBR_DEC_RN: return &c->gbr;
    case SH4_LDC_RM_VBR: case SH4_LDCL_RM_INC_VBR: case SH4_STC_VBR_RN: case SH4_STCL_VBR_DEC_RN: return &c->vbr;
    case SH4_LDC_RM_SSR: case SH4_LDCL_RM_INC_SSR: case SH4_STC_SSR_RN: case SH4_STCL_SSR_DEC_RN: return &c->ssr;
    case SH4_LDC_RM_SPC: case SH4_LDCL_RM_INC_SPC: case SH4_STC_SPC_RN: case SH4_STCL_SPC_DEC_RN: return &c->spc;
    case SH4_LDC_RM_DBR: case SH4_LDCL_RM_INC_DBR: case SH4_STC_DBR_RN: case SH4_STCL_DBR_DEC_RN: return &c->dbr;
    case SH4_STC_SGR_RN: case SH4_STCL_SGR_DEC_RN: return &c->sgr;
    case SH4_LDC_RM_BANK: case SH4_LDCL_RM_INC_BANK: case SH4_STC_BANK_RN: case SH4_STCL_BANK_DEC_RN: return &c->rbank[s->b];
    case SH4_LDS_RM_MACH: case SH4_LDSL_RM_INC_MACH: case SH4_STS_MACH_RN: case SH4_STSL_MACH_DEC_RN: return &c->mach;
    case SH4_LDS_RM_MACL: case SH4_LDSL_RM_INC_MACL: case SH4_STS_MACL_RN: case SH4_STSL_MACL_DEC_RN: return &c->macl;
    case SH4_LDS_RM_PR: case SH4_LDSL_RM_INC_PR: case SH4_STS_PR_RN: case SH4_STSL_PR_DEC_RN: return &c->pr;
    case SH4_LDS_RM_FPUL: case SH4_LDSL_RM_INC_FPUL: case SH4_STS_FPUL_RN: case SH4_STSL_FPUL_DEC_RN: return &c->fpul;
    default: return NULL;
    }
}

static void give_other(kr_ctx *c, const kr_sh4 *s, uint32_t v) {
    uint32_t *to = other(c, s);
    if (to) *to = v;
    else if (s->kind == SH4_LDC_RM_SR || s->kind == SH4_LDCL_RM_INC_SR) kr_set_sr(c, v);
    else kr_set_fpscr(c, v);
}
static uint32_t take_other(kr_ctx *c, const kr_sh4 *s) {
    const uint32_t *from = other(c, s);
    if (from) return *from;
    return s->kind == SH4_STC_SR_RN || s->kind == SH4_STCL_SR_DEC_RN ? kr_get_sr(c) : c->fpscr;
}

/* A float or a pair of them, to or from memory */
static void load_float(kr_ctx *c, unsigned n, uint32_t at) {
    if (SZ) kr_load_pair(c, (int)n, at);
    else c->fr[n] = kr_read32(c, at);
}
static void store_float(kr_ctx *c, unsigned m, uint32_t at) {
    if (SZ) kr_store_pair(c, (int)m, at);
    else kr_write32(c, at, c->fr[m]);
}

void kr_step(kr_ctx *c, uint32_t word, uint32_t pc) {
    const kr_sh4 s = kr_sh4_decode(pc, (uint16_t)word);
    const int n = s.n, m = s.m;
    uint32_t *r = c->r, *rn = &c->r[n], *rm = &c->r[m], v, at;
    const uint32_t small = (uint32_t)(int32_t)(int8_t)s.i;
    switch ((kr_sh4_kind)s.kind) {
    /* ---- moving things */
    case SH4_MOV_I_RN: *rn = small; break;
    case SH4_MOVW_LIT_RN: *rn = from16(kr_read16(c, kr_sh4_literal(&s))); break;
    case SH4_MOVL_LIT_RN: *rn = kr_read32(c, kr_sh4_literal(&s)); break;
    case SH4_MOVA_LIT_R0: r[0] = kr_sh4_literal(&s); break;
    case SH4_MOV_RM_RN: *rn = *rm; break;
    case SH4_MOVB_RM_AT_RN: kr_write8(c, *rn, (uint8_t)*rm); break;
    case SH4_MOVW_RM_AT_RN: kr_write16(c, *rn, (uint16_t)*rm); break;
    case SH4_MOVL_RM_AT_RN: kr_write32(c, *rn, *rm); break;
    case SH4_MOVB_AT_RM_RN: *rn = from8(kr_read8(c, *rm)); break;
    case SH4_MOVW_AT_RM_RN: *rn = from16(kr_read16(c, *rm)); break;
    case SH4_MOVL_AT_RM_RN: *rn = kr_read32(c, *rm); break;
    case SH4_MOVB_RM_DEC_RN: kr_write8(c, *rn - 1u, (uint8_t)*rm); *rn -= 1u; break;        /* the register as it was, even if it is the same */
    case SH4_MOVW_RM_DEC_RN: kr_write16(c, *rn - 2u, (uint16_t)*rm); *rn -= 2u; break;
    case SH4_MOVL_RM_DEC_RN: kr_write32(c, *rn - 4u, *rm); *rn -= 4u; break;
    case SH4_MOVB_RM_INC_RN: v = from8(kr_read8(c, *rm)); *rm += 1u; *rn = v; break;
    case SH4_MOVW_RM_INC_RN: v = from16(kr_read16(c, *rm)); *rm += 2u; *rn = v; break;
    case SH4_MOVL_RM_INC_RN: v = kr_read32(c, *rm); *rm += 4u; *rn = v; break;
    case SH4_MOVB_R0_D4_RN: kr_write8(c, *rn + s.d, (uint8_t)r[0]); break;
    case SH4_MOVW_R0_D4_RN: kr_write16(c, *rn + s.d * 2u, (uint16_t)r[0]); break;
    case SH4_MOVL_RM_D4_RN: kr_write32(c, *rn + s.d * 4u, *rm); break;
    case SH4_MOVB_D4_RM_R0: r[0] = from8(kr_read8(c, *rm + s.d)); break;
    case SH4_MOVW_D4_RM_R0: r[0] = from16(kr_read16(c, *rm + s.d * 2u)); break;
    case SH4_MOVL_D4_RM_RN: *rn = kr_read32(c, *rm + s.d * 4u); break;
    case SH4_MOVB_RM_R0_RN: kr_write8(c, *rn + r[0], (uint8_t)*rm); break;
    case SH4_MOVW_RM_R0_RN: kr_write16(c, *rn + r[0], (uint16_t)*rm); break;
    case SH4_MOVL_RM_R0_RN: kr_write32(c, *rn + r[0], *rm); break;
    case SH4_MOVB_R0_RM_RN: *rn = from8(kr_read8(c, r[0] + *rm)); break;
    case SH4_MOVW_R0_RM_RN: *rn = from16(kr_read16(c, r[0] + *rm)); break;
    case SH4_MOVL_R0_RM_RN: *rn = kr_read32(c, r[0] + *rm); break;
    case SH4_MOVB_R0_D8_GBR: kr_write8(c, c->gbr + s.d, (uint8_t)r[0]); break;
    case SH4_MOVW_R0_D8_GBR: kr_write16(c, c->gbr + s.d * 2u, (uint16_t)r[0]); break;
    case SH4_MOVL_R0_D8_GBR: kr_write32(c, c->gbr + s.d * 4u, r[0]); break;
    case SH4_MOVB_D8_GBR_R0: r[0] = from8(kr_read8(c, c->gbr + s.d)); break;
    case SH4_MOVW_D8_GBR_R0: r[0] = from16(kr_read16(c, c->gbr + s.d * 2u)); break;
    case SH4_MOVL_D8_GBR_R0: r[0] = kr_read32(c, c->gbr + s.d * 4u); break;
    case SH4_MOVCAL_R0_AT_RN: kr_write32(c, *rn, r[0]); break;
    case SH4_MOVT_RN: *rn = c->t; break;
    case SH4_SWAPB_RM_RN: *rn = (*rm & 0xFFFF0000u) | (*rm & 0xFFu) << 8 | (*rm >> 8 & 0xFFu); break;
    case SH4_SWAPW_RM_RN: *rn = *rm >> 16 | *rm << 16; break;
    case SH4_XTRCT_RM_RN: *rn = *rn >> 16 | *rm << 16; break;
    /* ---- arithmetic */
    case SH4_ADD_RM_RN: *rn += *rm; break;
    case SH4_ADD_I_RN: *rn += small; break;
    case SH4_ADDC_RM_RN: v = *rn; at = v + *rm; *rn = at + c->t; c->t = v > at || at > *rn; break;
    case SH4_ADDV_RM_RN: v = *rn + *rm; c->t = (~(*rn ^ *rm) & (*rn ^ v)) >> 31; *rn = v; break;
    case SH4_CMPEQ_I_R0: c->t = r[0] == small; break;
    case SH4_CMPEQ_RM_RN: c->t = *rn == *rm; break;
    case SH4_CMPHS_RM_RN: c->t = *rn >= *rm; break;
    case SH4_CMPGE_RM_RN: c->t = (int32_t)*rn >= (int32_t)*rm; break;
    case SH4_CMPHI_RM_RN: c->t = *rn > *rm; break;
    case SH4_CMPGT_RM_RN: c->t = (int32_t)*rn > (int32_t)*rm; break;
    case SH4_CMPPZ_RN: c->t = (int32_t)*rn >= 0; break;
    case SH4_CMPPL_RN: c->t = (int32_t)*rn > 0; break;
    case SH4_CMPSTR_RM_RN: v = *rn ^ *rm; c->t = !(v & 0xFF000000u && v & 0x00FF0000u && v & 0x0000FF00u && v & 0x000000FFu); break;
    case SH4_DIV1_RM_RN: kr_div1(c, m, n); break;
    case SH4_DIV0S_RM_RN: c->q = *rn >> 31; c->m = *rm >> 31; c->t = c->q != c->m; break;
    case SH4_DIV0U: c->m = c->q = c->t = 0; break;
    case SH4_DMULS_RM_RN: {
        uint64_t p = (uint64_t)((int64_t)(int32_t)*rn * (int32_t)*rm);
        c->mach = (uint32_t)(p >> 32);
        c->macl = (uint32_t)p;
        break;
    }
    case SH4_DMULU_RM_RN: {
        uint64_t p = (uint64_t)*rn * *rm;
        c->mach = (uint32_t)(p >> 32);
        c->macl = (uint32_t)p;
        break;
    }
    case SH4_DT_RN: *rn -= 1u; c->t = *rn == 0; break;
    case SH4_EXTSB_RM_RN: *rn = from8((uint8_t)*rm); break;
    case SH4_EXTSW_RM_RN: *rn = from16((uint16_t)*rm); break;
    case SH4_EXTUB_RM_RN: *rn = *rm & 0xFFu; break;
    case SH4_EXTUW_RM_RN: *rn = *rm & 0xFFFFu; break;
    case SH4_MACL_RM_INC_RN_INC: kr_mac_l(c, m, n); break;
    case SH4_MACW_RM_INC_RN_INC: kr_mac_w(c, m, n); break;
    case SH4_MULL_RM_RN: c->macl = *rn * *rm; break;
    case SH4_MULSW_RM_RN: c->macl = (uint32_t)((int32_t)(int16_t)*rn * (int32_t)(int16_t)*rm); break;
    case SH4_MULUW_RM_RN: c->macl = (uint32_t)(uint16_t)*rn * (uint32_t)(uint16_t)*rm; break;
    case SH4_NEG_RM_RN: *rn = 0u - *rm; break;
    case SH4_NEGC_RM_RN: v = 0u - *rm; *rn = v - c->t; c->t = 0u < v || v < *rn; break;
    case SH4_SUB_RM_RN: *rn -= *rm; break;
    case SH4_SUBC_RM_RN: v = *rn; at = v - *rm; *rn = at - c->t; c->t = v < at || at < *rn; break;
    case SH4_SUBV_RM_RN: v = *rn - *rm; c->t = ((*rn ^ *rm) & (*rn ^ v)) >> 31; *rn = v; break;
    /* ---- logic */
    case SH4_AND_RM_RN: *rn &= *rm; break;
    case SH4_AND_I_R0: r[0] &= s.i; break;
    case SH4_ANDB_I_R0_GBR: at = c->gbr + r[0]; kr_write8(c, at, (uint8_t)(kr_read8(c, at) & s.i)); break;
    case SH4_NOT_RM_RN: *rn = ~*rm; break;
    case SH4_OR_RM_RN: *rn |= *rm; break;
    case SH4_OR_I_R0: r[0] |= s.i; break;
    case SH4_ORB_I_R0_GBR: at = c->gbr + r[0]; kr_write8(c, at, (uint8_t)(kr_read8(c, at) | s.i)); break;
    case SH4_TASB_AT_RN: at = *rn; v = kr_read8(c, at); c->t = v == 0; kr_write8(c, at, (uint8_t)(v | 0x80u)); break;
    case SH4_TST_RM_RN: c->t = (*rn & *rm) == 0; break;
    case SH4_TST_I_R0: c->t = (r[0] & s.i) == 0; break;
    case SH4_TSTB_I_R0_GBR: c->t = (kr_read8(c, c->gbr + r[0]) & s.i) == 0; break;
    case SH4_XOR_RM_RN: *rn ^= *rm; break;
    case SH4_XOR_I_R0: r[0] ^= s.i; break;
    case SH4_XORB_I_R0_GBR: at = c->gbr + r[0]; kr_write8(c, at, (uint8_t)(kr_read8(c, at) ^ s.i)); break;
    /* ---- shifts */
    case SH4_ROTL_RN: c->t = *rn >> 31; *rn = *rn << 1 | c->t; break;
    case SH4_ROTR_RN: c->t = *rn & 1u; *rn = *rn >> 1 | c->t << 31; break;
    case SH4_ROTCL_RN: v = c->t; c->t = *rn >> 31; *rn = *rn << 1 | v; break;
    case SH4_ROTCR_RN: v = c->t; c->t = *rn & 1u; *rn = *rn >> 1 | v << 31; break;
    case SH4_SHAD_RM_RN: *rn = kr_shad(*rn, *rm); break;
    case SH4_SHLD_RM_RN: *rn = kr_shld(*rn, *rm); break;
    case SH4_SHAL_RN: case SH4_SHLL_RN: c->t = *rn >> 31; *rn <<= 1; break;
    case SH4_SHAR_RN: c->t = *rn & 1u; *rn = (uint32_t)((int32_t)*rn >> 1); break;
    case SH4_SHLR_RN: c->t = *rn & 1u; *rn >>= 1; break;
    case SH4_SHLL2_RN: *rn <<= 2; break;
    case SH4_SHLR2_RN: *rn >>= 2; break;
    case SH4_SHLL8_RN: *rn <<= 8; break;
    case SH4_SHLR8_RN: *rn >>= 8; break;
    case SH4_SHLL16_RN: *rn <<= 16; break;
    case SH4_SHLR16_RN: *rn >>= 16; break;
    /* ---- the system's registers */
    case SH4_CLRMAC: c->mach = c->macl = 0; break;
    case SH4_CLRS: c->s = 0; break;
    case SH4_CLRT: c->t = 0; break;
    case SH4_SETS: c->s = 1; break;
    case SH4_SETT: c->t = 1; break;
    case SH4_NOP: case SH4_LDTLB: case SH4_OCBI_RN: case SH4_OCBP_RN: case SH4_OCBWB_RN: break;
    case SH4_LDC_RM_SR: case SH4_LDC_RM_GBR: case SH4_LDC_RM_VBR: case SH4_LDC_RM_SSR: case SH4_LDC_RM_SPC: case SH4_LDC_RM_DBR:
    case SH4_LDC_RM_BANK: case SH4_LDS_RM_MACH: case SH4_LDS_RM_MACL: case SH4_LDS_RM_PR: case SH4_LDS_RM_FPSCR: case SH4_LDS_RM_FPUL:
        give_other(c, &s, *rm);
        break;
    case SH4_LDCL_RM_INC_SR: case SH4_LDCL_RM_INC_GBR: case SH4_LDCL_RM_INC_VBR: case SH4_LDCL_RM_INC_SSR: case SH4_LDCL_RM_INC_SPC:
    case SH4_LDCL_RM_INC_DBR: case SH4_LDCL_RM_INC_BANK: case SH4_LDSL_RM_INC_MACH: case SH4_LDSL_RM_INC_MACL: case SH4_LDSL_RM_INC_PR:
    case SH4_LDSL_RM_INC_FPSCR: case SH4_LDSL_RM_INC_FPUL:
        v = kr_read32(c, *rm);
        *rm += 4u;
        give_other(c, &s, v);
        break;
    case SH4_STC_SR_RN: case SH4_STC_GBR_RN: case SH4_STC_VBR_RN: case SH4_STC_SSR_RN: case SH4_STC_SPC_RN: case SH4_STC_SGR_RN:
    case SH4_STC_DBR_RN: case SH4_STC_BANK_RN: case SH4_STS_MACH_RN: case SH4_STS_MACL_RN: case SH4_STS_PR_RN: case SH4_STS_FPSCR_RN:
    case SH4_STS_FPUL_RN:
        *rn = take_other(c, &s);
        break;
    case SH4_STCL_SR_DEC_RN: case SH4_STCL_GBR_DEC_RN: case SH4_STCL_VBR_DEC_RN: case SH4_STCL_SSR_DEC_RN: case SH4_STCL_SPC_DEC_RN:
    case SH4_STCL_SGR_DEC_RN: case SH4_STCL_DBR_DEC_RN: case SH4_STCL_BANK_DEC_RN: case SH4_STSL_MACH_DEC_RN: case SH4_STSL_MACL_DEC_RN:
    case SH4_STSL_PR_DEC_RN: case SH4_STSL_FPSCR_DEC_RN: case SH4_STSL_FPUL_DEC_RN:
        v = take_other(c, &s);
        *rn -= 4u;
        kr_write32(c, *rn, v);
        break;
    /* ---- floats */
    case SH4_FMOV_XM_XN: if (SZ) kr_fmov_pair(c, m, n); else c->fr[n] = c->fr[m]; break;
    case SH4_FMOV_AT_RM_XN: load_float(c, s.n, *rm); break;
    case SH4_FMOV_XM_AT_RN: store_float(c, s.m, *rn); break;
    case SH4_FMOV_RM_INC_XN: load_float(c, s.n, *rm); *rm += SZ ? 8u : 4u; break;
    case SH4_FMOV_XM_DEC_RN: *rn -= SZ ? 8u : 4u; store_float(c, s.m, *rn); break;
    case SH4_FMOV_R0_RM_XN: load_float(c, s.n, r[0] + *rm); break;
    case SH4_FMOV_XM_R0_RN: store_float(c, s.m, r[0] + *rn); break;
    case SH4_FLDI0_FN: c->fr[n] = 0; break;
    case SH4_FLDI1_FN: c->fr[n] = 0x3F800000u; break;
    case SH4_FLDS_FM_FPUL: c->fpul = c->fr[m]; break;
    case SH4_FSTS_FPUL_FN: c->fr[n] = c->fpul; break;
    case SH4_FABS_FN: c->fr[n] &= 0x7FFFFFFFu; break;
    case SH4_FNEG_FN: c->fr[n] ^= 0x80000000u; break;
    case SH4_FADD_FM_FN: if (PR) kr_setd(c, n, kr_d(c, n) + kr_d(c, m)); else kr_setf(c, n, kr_f(c, n) + kr_f(c, m)); break;
    case SH4_FSUB_FM_FN: if (PR) kr_setd(c, n, kr_d(c, n) - kr_d(c, m)); else kr_setf(c, n, kr_f(c, n) - kr_f(c, m)); break;
    case SH4_FMUL_FM_FN: if (PR) kr_setd(c, n, kr_d(c, n) * kr_d(c, m)); else kr_setf(c, n, kr_f(c, n) * kr_f(c, m)); break;
    case SH4_FDIV_FM_FN: if (PR) kr_setd(c, n, kr_d(c, n) / kr_d(c, m)); else kr_setf(c, n, kr_f(c, n) / kr_f(c, m)); break;
    case SH4_FCMPEQ_FM_FN: c->t = PR ? kr_d(c, n) == kr_d(c, m) : kr_f(c, n) == kr_f(c, m); break;
    case SH4_FCMPGT_FM_FN: c->t = PR ? kr_d(c, n) > kr_d(c, m) : kr_f(c, n) > kr_f(c, m); break;
    case SH4_FMAC_FR0_FM_FN: kr_setf(c, n, kr_f(c, 0) * kr_f(c, m) + kr_f(c, n)); break;
    case SH4_FSQRT_FN: if (PR) kr_setd(c, n, sqrt(kr_d(c, n))); else kr_setf(c, n, sqrtf(kr_f(c, n))); break;
    case SH4_FLOAT_FPUL_FN: if (PR) kr_setd(c, n, (double)(int32_t)c->fpul); else kr_setf(c, n, (float)(int32_t)c->fpul); break;
    case SH4_FTRC_FM_FPUL: c->fpul = PR ? kr_ftrc_d(kr_d(c, m)) : kr_ftrc_f(kr_f(c, m)); break;
    case SH4_FCNVSD_FPUL_DN: kr_setd(c, n, (double)kr_bits_f(c->fpul)); break;
    case SH4_FCNVDS_DM_FPUL: c->fpul = kr_f_bits((float)kr_d(c, m)); break;
    case SH4_FIPR_FVM_FVN: kr_fipr(c, m * 4, n * 4); break;
    case SH4_FTRV_XMTRX_FVN: kr_ftrv(c, n * 4); break;
    case SH4_FSCA_FPUL_DN: kr_fsca(c, n); break;
    case SH4_FSRRA_FN: kr_setf(c, n, 1.0f / sqrtf(kr_f(c, n))); break;
    case SH4_FRCHG: kr_frchg(c); break;
    case SH4_FSCHG: c->fpscr ^= KR_FPSCR_SZ; break;
    default: kr_bad_jump(c, pc, 0); break;
    }
}
