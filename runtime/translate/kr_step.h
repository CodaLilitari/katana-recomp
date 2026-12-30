/* katana-recomp: one SH-4 instruction in C (kr_step.c). */
#ifndef KR_STEP_H
#define KR_STEP_H

#include "kr/kr.h"

/* Does what the instruction `word` at pc does, if it is one of those that the translator leaves to this. */
void kr_step(kr_ctx *c, uint32_t word, uint32_t pc);

#endif
