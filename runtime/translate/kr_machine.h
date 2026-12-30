/* katana-recomp: what the translator (kr_translate.c) needs from a processor. kr_machine_x64.c and kr_machine_a64.c have it, and one
 * of them is built, whichever fits.
 *
 * Code goes into a buffer in the order of these calls. It holds no absolute address but in a table of its own, so it can be put
 * anywhere. The guest's registers are in memory, in a kr_ctx, and places in it are given as offsets (IN). In between a few of the
 * processor's own are used:
 *
 *   A, C   what an address or a value is in. Lost when C is called, but not by m_read and m_write.
 *   D      is lost as well where time, main memory or floats are concerned. A comparison leaves its 1 or 0 there.
 *   KEPT   stays what it is, whatever is called, until other translated code is.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_MACHINE_H
#define KR_MACHINE_H

#include "kr/kr.h"

#include <stddef.h>
#include <stdint.h>

#if defined(__x86_64__) || defined(_M_X64)
#define KR_MACHINE_X64 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#define KR_MACHINE_A64 1
#endif

#define IN(member) ((uint32_t)offsetof(kr_ctx, member))

typedef enum { A, C, D, KEPT, NO_REG } m_reg;
typedef enum { ADD, SUB, AND, OR, XOR } m_op;
typedef enum { LEFT, RIGHT, RIGHT_SIGNED, ROUND_LEFT, ROUND_RIGHT } m_way;
typedef enum { IS_SAME, IS_OTHER, IS_LESS, IS_AT_LEAST, IS_MORE, IS_BELOW, IS_NOT_BELOW, IS_ABOVE } m_relation;    /* The last three have no sign. */
typedef enum { F_ADD, F_SUB, F_MUL, F_DIV } m_float_op;

/* C that translated code calls */
typedef enum {
    C_EVENT, C_CALL, C_RTE, C_BAD_JUMP, C_FELL_OFF, C_TRAPA, C_SLEEP, C_PREF, C_STEP, C_DIV1, C_FIPR, C_FTRV, C_FSCA, C_SET_FPSCR, C_IDLE,
    C_ENTERED, C_BACK, C_READ8, C_READ16, C_READ32, C_WRITE8, C_WRITE16, C_WRITE32, C_READ_NEAR, C_WRITE_NEAR, C_FIXED
} m_function;

typedef uint32_t m_label;

/* ---- the buffer ---- */
void m_begin(void);
const void *m_finish(size_t *bytes);                    /* All of it. NULL if something went wrong, */
const char *m_why(void);                                /* and what */
void m_forget(void);                                    /* It is not needed any more. */
/* A C function that takes a kr_ctx and nothing else: a number for m_call_native */
unsigned m_native(kr_fn fn);

/* ---- labels ---- */
m_label m_new_label(void);
void m_place(m_label l);                                /* It is here. */
size_t m_place_of(m_label l);
void m_jump(m_label l);

/* ---- functions ----
 * Translated code calls translated code at m_begin_function's label. C calls it at what m_entry_for_c makes. */
void m_begin_function(m_label l);
void m_leave(void);                                     /* return */
void m_call(m_label l);
void m_go_on_in(m_label l);                             /* a call that is the last thing, and does not come back here */
void m_call_native(unsigned native);
void m_go_on_in_native(unsigned native);
/* One of the above with the guest's context, and x and y if they are not NO_REG; or numbers */
void m_call_c(m_function f, m_reg x, m_reg y);
void m_call_c_with(m_function f, uint32_t x, uint32_t y);
size_t m_entry_for_c(m_label l);

/* ---- numbers ---- */
void m_number(m_reg to, uint32_t v);
void m_get(m_reg to, uint32_t from);
void m_get_part(m_reg to, uint32_t from, unsigned bytes, int with_sign);
void m_put(uint32_t to, m_reg from);
void m_put_number(uint32_t to, uint32_t v);
void m_copy(m_reg to, m_reg from);
void m_do(m_op op, m_reg to, m_reg with);
void m_do_number(m_op op, m_reg to, uint32_t v);
void m_do_from(m_op op, m_reg to, uint32_t with);       /* with something in the context, */
void m_do_in(m_op op, uint32_t to, m_reg with);         /* and there */
void m_do_number_in(m_op op, uint32_t to, uint32_t v);
void m_shift(m_way way, m_reg to, unsigned by);
void m_shift_in(m_way way, uint32_t to, unsigned by);
void m_invert(m_reg to);
void m_negate(m_reg to);
void m_multiply(m_reg to, m_reg with);                  /* the lower half */
void m_multiply_long(int with_sign, uint32_t high, uint32_t low);      /* A by C, all of it */
void m_shift_by(int with_sign);                         /* shad and shld: A by C, which is lost */
/* 1 or 0 into the context */
void m_compare(uint32_t to, m_relation is, m_reg a, m_reg b);
void m_compare_number(uint32_t to, m_relation is, m_reg a, uint32_t b);
void m_test(uint32_t to, m_reg a, m_reg b);             /* whether they have no bit in common */

/* ---- where to go on ---- */
void m_if(m_reg a, m_relation is, uint32_t b, m_label l);
void m_if_in(uint32_t a, m_relation is, uint32_t b, m_label l);
void m_if_bits(uint32_t a, uint32_t bits, int are_set, m_label l);     /* any of them, or none */

/* ---- virtual time ---- */
void m_spend(uint32_t cycles, m_label due);             /* goes to `due` if something is */

/* ---- main memory ----
 * The address is in A. What is read comes into A, with all its bits, and what is written is in C. Both go to `slow` if the address is
 * not one of 0x8C000000 to 0x8CFFFFFF. What has to be there: m_read_slow or m_write_slow, and a jump back. */
void m_read(unsigned bytes, int with_sign, m_label slow);
void m_write(unsigned bytes, m_label slow);
void m_read_slow(unsigned bytes, int with_sign, int near);
void m_write_slow(unsigned bytes, int near);

/* ---- floats ---- Places are in the context. A is lost. */
void m_float(m_float_op op, uint32_t to, uint32_t with);
void m_float_mac(uint32_t to, uint32_t a, uint32_t b);
void m_float_compare(uint32_t to, int is_more, uint32_t a, uint32_t b);
void m_float_from(uint32_t to, uint32_t number);
void m_float_to(uint32_t to, uint32_t from, m_label rare);              /* goes there if it is not a number or too large */
void m_float_root(uint32_t to, int is_inverse);

#endif
