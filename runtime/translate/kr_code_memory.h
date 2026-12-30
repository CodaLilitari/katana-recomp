/* SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum) */
#ifndef KR_CODE_MEMORY_H
#define KR_CODE_MEMORY_H

#include <stddef.h>
#include <stdint.h>

/* This code in memory where it can be run, for as long as the program lives. NULL if the system does not allow it. */
uint8_t *kr_made_executable(const void *code, size_t bytes);

#endif
