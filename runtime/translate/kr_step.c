/* katana-recomp: one SH-4 instruction in C, for translated code (kr_translate.h).
 *
 * The translator has the common instructions in the code itself. What it calls kr_step for is all here: rare instructions, floats
 * while they are double, and ftrc of what does not fit. Each does what recomp/sh4/emit.py writes for it.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr/kr.h"
#include "kr_sh4.h"
#include "kr_step.h"

#include <math.h>

void kr_step(kr_ctx *c, uint32_t word, uint32_t pc) {
    const kr_sh4 s = kr_sh4_decode(pc, (uint16_t)word);
    const int n = s.n, m = s.m;
    uint32_t *rn = &c->r[n], *rm = &c->r[m], v, at;
    switch ((kr_sh4_kind)s.kind) {
    case SH4_SWAPB_RM_RN: *rn = (*rm & 0xFFFF0000u) | (*rm & 0xFFu) << 8 | (*rm >> 8 & 0xFFu); break;
    case SH4_XTRCT_RM_RN: *rn = *rn >> 16 | *rm << 16; break;
    /* ---- arithmetic */
    case SH4_ADDC_RM_RN: v = *rn; at = v + *rm; *rn = at + c->t; c->t = v > at || at > *rn; break;
    case SH4_ADDV_RM_RN: v = *rn + *rm; c->t = (~(*rn ^ *rm) & (*rn ^ v)) >> 31; *rn = v; break;
    case SH4_CMPSTR_RM_RN: v = *rn ^ *rm; c->t = !(v & 0xFF000000u && v & 0x00FF0000u && v & 0x0000FF00u && v & 0x000000FFu); break;
    case SH4_DIV0S_RM_RN: c->q = *rn >> 31; c->m = *rm >> 31; c->t = c->q != c->m; break;
    case SH4_DIV0U: c->m = c->q = c->t = 0; break;
    case SH4_MACL_RM_INC_RN_INC: kr_mac_l(c, m, n); break;
    case SH4_MACW_RM_INC_RN_INC: kr_mac_w(c, m, n); break;
    case SH4_NEGC_RM_RN: v = 0u - *rm; *rn = v - c->t; c->t = 0u < v || v < *rn; break;
    case SH4_SUBC_RM_RN: v = *rn; at = v - *rm; *rn = at - c->t; c->t = v < at || at < *rn; break;
    case SH4_SUBV_RM_RN: v = *rn - *rm; c->t = ((*rn ^ *rm) & (*rn ^ v)) >> 31; *rn = v; break;
    /* ---- logic, in memory */
    case SH4_ANDB_I_R0_GBR: at = c->gbr + c->r[0]; kr_write8(c, at, (uint8_t)(kr_read8(c, at) & s.i)); break;
    case SH4_ORB_I_R0_GBR: at = c->gbr + c->r[0]; kr_write8(c, at, (uint8_t)(kr_read8(c, at) | s.i)); break;
    case SH4_XORB_I_R0_GBR: at = c->gbr + c->r[0]; kr_write8(c, at, (uint8_t)(kr_read8(c, at) ^ s.i)); break;
    case SH4_TSTB_I_R0_GBR: c->t = (kr_read8(c, c->gbr + c->r[0]) & s.i) == 0; break;
    case SH4_TASB_AT_RN: at = *rn; v = kr_read8(c, at); c->t = v == 0; kr_write8(c, at, (uint8_t)(v | 0x80u)); break;
    /* ---- the two registers that are more than a number */
    case SH4_LDC_RM_SR: kr_set_sr(c, *rm); break;
    case SH4_LDCL_RM_INC_SR: v = kr_read32(c, *rm); *rm += 4u; kr_set_sr(c, v); break;
    case SH4_STC_SR_RN: *rn = kr_get_sr(c); break;
    case SH4_STCL_SR_DEC_RN: v = kr_get_sr(c); *rn -= 4u; kr_write32(c, *rn, v); break;
    case SH4_LDSL_RM_INC_FPSCR: v = kr_read32(c, *rm); *rm += 4u; kr_set_fpscr(c, v); break;
    case SH4_FRCHG: kr_frchg(c); break;
    /* ---- floats while they are double */
    case SH4_FADD_FM_FN: kr_setd(c, n, kr_d(c, n) + kr_d(c, m)); break;
    case SH4_FSUB_FM_FN: kr_setd(c, n, kr_d(c, n) - kr_d(c, m)); break;
    case SH4_FMUL_FM_FN: kr_setd(c, n, kr_d(c, n) * kr_d(c, m)); break;
    case SH4_FDIV_FM_FN: kr_setd(c, n, kr_d(c, n) / kr_d(c, m)); break;
    case SH4_FCMPEQ_FM_FN: c->t = kr_d(c, n) == kr_d(c, m); break;
    case SH4_FCMPGT_FM_FN: c->t = kr_d(c, n) > kr_d(c, m); break;
    case SH4_FSQRT_FN: kr_setd(c, n, sqrt(kr_d(c, n))); break;
    case SH4_FLOAT_FPUL_FN: kr_setd(c, n, (double)(int32_t)c->fpul); break;
    case SH4_FTRC_FM_FPUL: c->fpul = c->fpscr & KR_FPSCR_PR ? kr_ftrc_d(kr_d(c, m)) : kr_ftrc_f(kr_f(c, m)); break;
    case SH4_FCNVSD_FPUL_DN: kr_setd(c, n, (double)kr_bits_f(c->fpul)); break;
    case SH4_FCNVDS_DM_FPUL: c->fpul = kr_f_bits((float)kr_d(c, m)); break;
    default: kr_bad_jump(c, pc, 0); break;                              /* The translator does all others itself. */
    }
}
