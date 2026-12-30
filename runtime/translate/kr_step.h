/* katana-recomp: one SH-4 instruction in C (kr_step.c). */
#ifndef KR_STEP_H
#define KR_STEP_H

#include "kr/kr.h"

/* Does what the instruction `word` at pc does. Not for branches, sleep, trapa and pref. */
void kr_step(kr_ctx *c, uint32_t word, uint32_t pc);

#endif
