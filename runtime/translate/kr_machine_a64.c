/* katana-recomp: machine code for 64-bit ARM, as Apple's chips and many phones have it. kr_machine.h says what for.
 *
 *   x19      the guest's context              x22  kr_cycles
 *   x20      main memory                      x23  kr_next_event
 *   x21      kr_ram_pages                     w25  0x8C000000, where main memory begins for the guest, and w26, 1
 *   w9, w10, w11, w24                         A, C, D and KEPT
 *   w12, w13, x16, x17                        for one piece of code at a time
 *
 * Translated code calls translated code with these as they are. C comes in through `enter`, which sets them up. All calls of C go
 * through short pieces at the beginning, since an instruction can only reach so far.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_machine.h"

#ifdef KR_MACHINE_A64
#include "kr_translate.h"

#include <stdlib.h>
#include <string.h>

enum { CONTEXT = 19, MEMORY, PAGES, CYCLES, NEXT_EVENT, SPARE = 12, SPARE_TOO = 13, FIRST_OF_MEMORY = 25, ONE = 26, NOTHING = 31 };
static const uint8_t is_in[] = {[A] = 9, [C] = 10, [D] = 11, [KEPT] = 24};

/* ---- the buffer ---- */

enum { NATIVES = 1024 };
#define NOWHERE 0xFFFFFFFFu
static uint32_t *code;                                  /* all instructions have four bytes */
static size_t count, room;
static const char *failed;                              /* why, or NULL */
static uint32_t *labels;                                /* where each is, or NOWHERE */
static size_t label_count, label_room;
static struct waiting { uint32_t at; m_label l; } *waiting;     /* instructions that go to a label which is not there yet */
static size_t waiting_count, waiting_room;
static m_label enter, reads[3], writes[3], read_near, write_near, of_c[C_FIXED], of_natives[NATIVES];
static unsigned natives;

static void *grown(void *old, size_t need, size_t *has, size_t each) {
    size_t more = *has ? *has : 4096;
    if (need <= *has || failed) return old;
    while (more < need) more *= 2;
    void *new = realloc(old, more * each);
    if (!new) {
        failed = "there is not enough memory";
        return old;
    }
    *has = more;
    return new;
}
static void put(uint32_t instruction) {
    code = grown(code, count + 1, &room, sizeof *code);
    if (!failed) code[count++] = instruction;
}

/* ---- labels ---- */

m_label m_new_label(void) {
    labels = grown(labels, label_count + 1, &label_room, sizeof *labels);
    if (failed) return 0;
    labels[label_count] = NOWHERE;
    return (m_label)label_count++;
}
void m_place(m_label l) { if (!failed) labels[l] = (uint32_t)count; }
size_t m_place_of(m_label l) { return failed ? 0 : 4u * labels[l]; }

/* A branch has 26 bits for the distance if it is always taken, and 19 if it depends on something. */
static void settle(uint32_t at, uint32_t to) {
    int32_t far = (int32_t)(to - at);
    int is_long = (code[at] & 0x7C000000u) == 0x14000000u;
    int32_t limit = is_long ? 1 << 25 : 1 << 18;
    if (far < -limit || far >= limit) failed = "a function is too long for this processor's branches";
    else code[at] |= is_long ? (uint32_t)far & 0x03FFFFFFu : ((uint32_t)far & 0x7FFFFu) << 5;
}
static void to_label(uint32_t instruction, m_label l) {
    put(instruction);
    if (failed) return;
    uint32_t at = (uint32_t)count - 1u;
    if (labels[l] != NOWHERE) {
        settle(at, labels[l]);
        return;
    }
    waiting = grown(waiting, waiting_count + 1, &waiting_room, sizeof *waiting);
    if (!failed) waiting[waiting_count++] = (struct waiting){at, l};
}
void m_jump(m_label l) { to_label(0x14000000u, l); }

/* ---- instructions ---- */

static uint32_t two(uint32_t op, unsigned to, unsigned from) { return op | from << 5 | to; }
static uint32_t three(uint32_t op, unsigned to, unsigned a, unsigned b) { return op | b << 16 | a << 5 | to; }
static void number(unsigned to, uint32_t v) {
    if (!(v >> 16)) put(0x52800000u | v << 5 | to);                                             /* movz */
    else if (!(v & 0xFFFFu)) put(0x52A00000u | v >> 16 << 5 | to);                              /* movz, 16 bits up */
    else if (v >> 16 == 0xFFFFu) put(0x12800000u | (~v & 0xFFFFu) << 5 | to);                   /* movn */
    else {
        put(0x52800000u | (v & 0xFFFFu) << 5 | to);
        put(0x72A00000u | v >> 16 << 5 | to);                                                   /* movk */
    }
}
static void get(unsigned to, uint32_t from) { put(two(0xB9400000u | from / 4u << 10, to, CONTEXT)); }
static void give(uint32_t to, unsigned from) { put(two(0xB9000000u | to / 4u << 10, from, CONTEXT)); }
static void copy(unsigned to, unsigned from) { put(three(0x2A000000u, to, NOTHING, from)); }

/* A number that and, orr, eor and tst can have in them: here only bits in one row. 0 if it is not one. */
static uint32_t in_a_row(uint32_t v) {
    unsigned first = 0, length = 0;
    if (!v || v == 0xFFFFFFFFu) return 0;
    while (!(v >> first & 1u)) first++;
    while (first + length < 32u && v >> (first + length) & 1u) length++;
    if (length < 32u && v >> first != (1u << length) - 1u) return 0;
    return ((32u - first) & 31u) << 16 | (length - 1u) << 10 | 0x40000000u;
}
static void do_number(m_op op, unsigned to, unsigned from, uint32_t v) {
    static const uint32_t with_register[] = {[ADD] = 0x0B000000u, [SUB] = 0x4B000000u, [AND] = 0x0A000000u, [OR] = 0x2A000000u, [XOR] = 0x4A000000u};
    static const uint32_t with_row[] = {[AND] = 0x12000000u, [OR] = 0x32000000u, [XOR] = 0x52000000u};
    if (op == ADD || op == SUB) {
        if (v >> 31) {
            v = 0u - v;
            op = op == ADD ? SUB : ADD;
        }
        uint32_t instruction = op == ADD ? 0x11000000u : 0x51000000u;
        if (!(v >> 12)) {
            put(two(instruction | v << 10, to, from));
            return;
        }
        if (!(v & 0xFFFu) && !(v >> 24)) {
            put(two(instruction | 1u << 22 | v >> 12 << 10, to, from));
            return;
        }
    } else if (in_a_row(v)) {
        put(two(with_row[op] | (in_a_row(v) & 0x3FFFFFFFu), to, from));
        return;
    }
    number(SPARE_TOO, v);
    put(three(with_register[op], to, from, SPARE_TOO));
}
static void do_registers(m_op op, unsigned to, unsigned a, unsigned b) {
    static const uint32_t is[] = {[ADD] = 0x0B000000u, [SUB] = 0x4B000000u, [AND] = 0x0A000000u, [OR] = 0x2A000000u, [XOR] = 0x4A000000u};
    put(three(is[op], to, a, b));
}
static void shift(m_way way, unsigned to, unsigned by) {
    switch (way) {
    case LEFT: put(two(0x53000000u | ((32u - by) & 31u) << 16 | (31u - by) << 10, to, to)); break;
    case RIGHT: put(two(0x53007C00u | by << 16, to, to)); break;
    case RIGHT_SIGNED: put(two(0x13007C00u | by << 16, to, to)); break;
    case ROUND_LEFT: by = 32u - by; /* fall through */
    case ROUND_RIGHT: put(three(0x13800000u | (by & 31u) << 10, to, to, to)); break;
    }
}

/* ---- functions ---- */

void m_begin_function(m_label l) {
    m_place(l);
    put(0xA9BF7BFDu);                                   /* stp x29, x30, [sp, #-16]! */
}
static void give_back(void) { put(0xA8C17BFDu); }       /* ldp x29, x30, [sp], #16 */
void m_leave(void) {
    give_back();
    put(0xD65F03C0u);
}
void m_call(m_label l) { to_label(0x94000000u, l); }
void m_go_on_in(m_label l) {
    give_back();
    m_jump(l);
}

/* A piece of code that goes to a C function */
static m_label towards(const void *function) {
    m_label l = m_new_label();
    uint64_t v = (uint64_t)(uintptr_t)function;
    m_place(l);
    put(0x58000050u);                                   /* ldr x16, two instructions further on */
    put(0xD61F0200u);                                   /* br x16 */
    put((uint32_t)v);
    put((uint32_t)(v >> 32));
    return l;
}
unsigned m_native(kr_fn fn) {
    if (natives == NATIVES) failed = "too many routines are in C";
    if (failed) return 0;
    of_natives[natives] = towards(fn);
    return natives++;
}
static void context_first(void) { put(three(0xAA000000u, 0, NOTHING, CONTEXT)); }
void m_call_native(unsigned native) {
    context_first();
    m_call(of_natives[native]);
}
void m_go_on_in_native(unsigned native) {
    context_first();
    m_go_on_in(of_natives[native]);
}
void m_call_c(m_function f, m_reg x, m_reg y) {
    if (x != NO_REG) copy(1, is_in[x]);
    if (y != NO_REG) copy(2, is_in[y]);
    context_first();
    m_call(of_c[f]);
}
void m_call_c_with(m_function f, uint32_t x, uint32_t y) {
    number(1, x);
    if (y) number(2, y);
    else copy(2, NOTHING);
    context_first();
    m_call(of_c[f]);
}

size_t m_entry_for_c(m_label l) {
    size_t here = 4u * count;
    put(0x10000051u);                                   /* adr x17, two instructions further on */
    m_jump(enter);
    m_jump(l);
    return here;
}

static void constant(unsigned to, const void *p) {
    uint64_t v = (uint64_t)(uintptr_t)p;
    for (unsigned i = 0; i < 4; i++) put((i ? 0xF2800000u : 0xD2800000u) | i << 21 | (uint32_t)(v >> (16u * i) & 0xFFFFu) << 5 | to);
}
static void make_enter(void) {
    m_place(enter);
    put(0xA9BB7BFDu);                                   /* stp x29, x30, [sp, #-80]! */
    for (unsigned i = 0; i < 4; i++) put(0xA9000000u | (2u + 2u * i) << 15 | (20u + 2u * i) << 10 | 31u << 5 | (19u + 2u * i));    /* x19 to x26 */
    put(three(0xAA000000u, CONTEXT, NOTHING, 0));
    constant(MEMORY, &kr_ram);
    put(two(0xF9400000u, MEMORY, MEMORY));
    constant(PAGES, kr_ram_pages);
    constant(CYCLES, &kr_cycles);
    constant(NEXT_EVENT, &kr_next_event);
    number(FIRST_OF_MEMORY, 0x8C000000u);
    number(ONE, 1);
    put(0xD63F0220u);                                   /* blr x17 */
    for (unsigned i = 0; i < 4; i++) put(0xA9400000u | (2u + 2u * i) << 15 | (20u + 2u * i) << 10 | 31u << 5 | (19u + 2u * i));
    put(0xA8C57BFDu);                                   /* ldp x29, x30, [sp], #80 */
    put(0xD65F03C0u);
}

/* What the slow ways of m_read and m_write call. A and C are what they were afterwards, but for what is read into A. */
static m_label make_read(m_function f) {
    m_label l = m_new_label();
    m_place(l);
    put(0xA9BF2BFEu);                                   /* stp x30, x10, [sp, #-16]! */
    m_call_c(f, A, NO_REG);
    copy(is_in[A], 0);
    put(0xA8C12BFEu);                                   /* ldp x30, x10, [sp], #16 */
    put(0xD65F03C0u);
    return l;
}
static m_label make_write(m_function f) {
    m_label l = m_new_label();
    m_place(l);
    if (f == C_WRITE_NEAR) {                            /* Most of these go to a store queue. */
        put(two(0x53007C00u | 26u << 16, SPARE, is_in[A]));                     /* lsr */
        put(two(0x71000000u | 0x38u << 10, NOTHING, SPARE));                    /* cmp */
        put(0x54000000u | 5u << 5 | 1u);                                        /* b.ne, to behind this */
        do_number(AND, SPARE, is_in[A], 0x3Cu);
        put(three(0x8B000000u, SPARE, CONTEXT, SPARE));                         /* add x12, x19, x12 */
        put(two(0xB9000000u | IN(sq) / 4u << 10, is_in[C], SPARE));
        put(0xD65F03C0u);
    }
    put(0xA9BE27FEu);                                   /* stp x30, x9, [sp, #-32]! */
    put(0xF9000BEAu);                                   /* str x10, [sp, #16] */
    m_call_c(f, A, C);
    put(0xF9400BEAu);
    put(0xA8C227FEu);
    put(0xD65F03C0u);
    return l;
}

void m_begin(void) {
    m_forget();
    for (unsigned i = 0; i < C_FIXED; i++) of_c[i] = towards(kr_translate_c[i]);
    enter = m_new_label();
    make_enter();
    for (unsigned i = 0; i < 3; i++) {
        reads[i] = make_read(C_READ8 + i);
        writes[i] = make_write(C_WRITE8 + i);
    }
    read_near = make_read(C_READ_NEAR);
    write_near = make_write(C_WRITE_NEAR);
}
const char *m_why(void) { return failed; }
const void *m_finish(size_t *size) {
    for (size_t i = 0; i < waiting_count && !failed; i++) {
        if (labels[waiting[i].l] == NOWHERE) failed = "something goes to nowhere";
        else settle(waiting[i].at, labels[waiting[i].l]);
    }
    *size = 4u * count;
    return failed ? NULL : code;
}
void m_forget(void) {
    free(code);
    free(labels);
    free(waiting);
    code = NULL;
    labels = NULL;
    waiting = NULL;
    count = room = label_count = label_room = waiting_count = waiting_room = 0;
    natives = 0;
    failed = NULL;
}

/* ---- numbers ---- */

void m_number(m_reg to, uint32_t v) { number(is_in[to], v); }
void m_get(m_reg to, uint32_t from) { get(is_in[to], from); }
void m_get_part(m_reg to, uint32_t from, unsigned size, int with_sign) {
    uint32_t op = size == 1 ? (with_sign ? 0x39C00000u : 0x39400000u) : with_sign ? 0x79C00000u : 0x79400000u;
    put(two(op | from / size << 10, is_in[to], CONTEXT));
}
void m_put(uint32_t to, m_reg from) { give(to, is_in[from]); }
void m_put_number(uint32_t to, uint32_t v) {
    if (v) number(SPARE, v);
    give(to, v ? SPARE : NOTHING);
}
void m_copy(m_reg to, m_reg from) { copy(is_in[to], is_in[from]); }
void m_do(m_op op, m_reg to, m_reg with) { do_registers(op, is_in[to], is_in[to], is_in[with]); }
void m_do_number(m_op op, m_reg to, uint32_t v) { do_number(op, is_in[to], is_in[to], v); }
void m_do_from(m_op op, m_reg to, uint32_t with) {
    get(SPARE, with);
    do_registers(op, is_in[to], is_in[to], SPARE);
}
void m_do_in(m_op op, uint32_t to, m_reg with) {
    get(SPARE, to);
    do_registers(op, SPARE, SPARE, is_in[with]);
    give(to, SPARE);
}
void m_do_number_in(m_op op, uint32_t to, uint32_t v) {
    get(SPARE, to);
    do_number(op, SPARE, SPARE, v);
    give(to, SPARE);
}
void m_shift(m_way way, m_reg to, unsigned by) { shift(way, is_in[to], by); }
void m_shift_in(m_way way, uint32_t to, unsigned by) {
    get(SPARE, to);
    shift(way, SPARE, by);
    give(to, SPARE);
}
void m_invert(m_reg to) { put(three(0x2A200000u, is_in[to], NOTHING, is_in[to])); }
void m_negate(m_reg to) { put(three(0x4B000000u, is_in[to], NOTHING, is_in[to])); }
void m_multiply(m_reg to, m_reg with) { put(three(0x1B007C00u, is_in[to], is_in[to], is_in[with])); }
void m_multiply_long(int with_sign, uint32_t high, uint32_t low) {
    put(three(with_sign ? 0x9B207C00u : 0x9BA07C00u, SPARE, is_in[A], is_in[C]));
    give(low, SPARE);
    put(two(0xD360FC00u, SPARE, SPARE));                /* lsr x12, x12, #32 */
    give(high, SPARE);
}
/* The processor takes the lower five bits. A negative number means to the right, by 1 and what is left when all its bits are
 * turned over, so by 32 if the lower five are 0. */
void m_shift_by(int with_sign) {
    unsigned a = is_in[A], by = is_in[C];
    put(0x37000000u | 31u << 19 | 3u << 5 | by);        /* tbnz, to behind the next two */
    put(three(0x1AC02000u, a, a, by));
    put(0x14000000u | 4u);
    put(three(0x2A200000u, SPARE, NOTHING, by));
    put(three(with_sign ? 0x1AC02800u : 0x1AC02400u, a, a, SPARE));
    shift(with_sign ? RIGHT_SIGNED : RIGHT, a, 1);
}

/* ---- comparisons ---- */

static const uint8_t condition[] = {[IS_SAME] = 0, [IS_OTHER] = 1, [IS_LESS] = 11, [IS_AT_LEAST] = 10, [IS_MORE] = 12, [IS_BELOW] = 3,
                                    [IS_NOT_BELOW] = 2, [IS_ABOVE] = 8};
static void put_relation(uint32_t to, unsigned is) {    /* cset */
    put(0x1A9F07E0u | (is ^ 1u) << 12 | is_in[D]);
    m_put(to, D);
}
static void compare(unsigned a, uint32_t b) {
    if (!(b >> 12)) {
        put(two(0x71000000u | b << 10, NOTHING, a));
    } else if (!((0u - b) >> 12)) {
        put(two(0x31000000u | (0u - b) << 10, NOTHING, a));                     /* cmn */
    } else {
        number(SPARE_TOO, b);
        put(three(0x6B000000u, NOTHING, a, SPARE_TOO));
    }
}
void m_compare(uint32_t to, m_relation is, m_reg a, m_reg b) {
    put(three(0x6B000000u, NOTHING, is_in[a], is_in[b]));
    put_relation(to, condition[is]);
}
void m_compare_number(uint32_t to, m_relation is, m_reg a, uint32_t b) {
    compare(is_in[a], b);
    put_relation(to, condition[is]);
}
void m_test(uint32_t to, m_reg a, m_reg b) {
    put(three(0x6A000000u, NOTHING, is_in[a], is_in[b]));
    put_relation(to, condition[IS_SAME]);
}
static void go_if(unsigned a, m_relation is, uint32_t b, m_label l) {
    if (!b && (is == IS_SAME || is == IS_OTHER)) {
        to_label((is == IS_SAME ? 0x34000000u : 0x35000000u) | a, l);           /* cbz, cbnz */
        return;
    }
    compare(a, b);
    to_label(0x54000000u | condition[is], l);
}
void m_if(m_reg a, m_relation is, uint32_t b, m_label l) { go_if(is_in[a], is, b, l); }
void m_if_in(uint32_t a, m_relation is, uint32_t b, m_label l) {
    get(SPARE, a);
    go_if(SPARE, is, b, l);
}
void m_if_bits(uint32_t a, uint32_t bits, int are_set, m_label l) {
    get(SPARE, a);
    do_number(AND, SPARE, SPARE, bits);
    go_if(SPARE, are_set ? IS_OTHER : IS_SAME, 0, l);
}

/* ---- virtual time ---- */

void m_spend(uint32_t cycles, m_label due) {
    unsigned d = is_in[D];
    put(two(0xF9400000u, d, CYCLES));
    if (cycles >> 12) {
        number(SPARE, cycles);
        put(three(0x8B000000u, d, d, SPARE));
    } else {
        put(two(0x91000000u | cycles << 10, d, d));
    }
    put(two(0xF9000000u, d, CYCLES));
    put(two(0xF9400000u, SPARE, NEXT_EVENT));
    put(three(0xEB000000u, NOTHING, d, SPARE));
    to_label(0x54000000u | condition[IS_NOT_BELOW], due);
}

/* ---- main memory ---- */

static void place_in_memory(m_label slow) {             /* w11: where in main memory A is */
    put(three(0x4B000000u, is_in[D], is_in[A], FIRST_OF_MEMORY));
    put(two(0x53007C00u | 24u << 16, SPARE, is_in[D]));
    to_label(0x35000000u | SPARE, slow);
}
void m_read(unsigned size, int with_sign, m_label slow) {
    uint32_t op = size == 4 ? 0xB8606800u : size == 2 ? (with_sign ? 0x78E06800u : 0x78606800u) : with_sign ? 0x38E06800u : 0x38606800u;
    place_in_memory(slow);
    put(three(op, is_in[A], MEMORY, is_in[D]));
}
void m_write(unsigned size, m_label slow) {
    place_in_memory(slow);
    put(three(size == 4 ? 0xB8206800u : size == 2 ? 0x78206800u : 0x38206800u, is_in[C], MEMORY, is_in[D]));
    put(two(0x53007C00u | 12u << 16, SPARE, is_in[D]));
    put(three(0x38206800u, ONE, PAGES, SPARE));
}
void m_read_slow(unsigned size, int with_sign, int near) {
    m_call(near ? read_near : reads[size / 2u]);
    if (size != 4) put(two((with_sign ? 0x13000000u : 0x53000000u) | (8u * size - 1u) << 10, is_in[A], is_in[A]));      /* sxtb and its like */
}
void m_write_slow(unsigned size, int near) { m_call(near ? write_near : writes[size / 2u]); }

/* ---- floats ---- */

static void get_float(unsigned to, uint32_t from) { put(two(0xBD400000u | from / 4u << 10, to, CONTEXT)); }
static void give_float(uint32_t to, unsigned from) { put(two(0xBD000000u | to / 4u << 10, from, CONTEXT)); }
enum { PLUS = 0x1E202800, MINUS = 0x1E203800, TIMES = 0x1E200800, OVER = 0x1E201800 };
void m_float(m_float_op op, uint32_t to, uint32_t with) {
    static const uint32_t is[] = {[F_ADD] = PLUS, [F_SUB] = MINUS, [F_MUL] = TIMES, [F_DIV] = OVER};
    get_float(0, to);
    get_float(1, with);
    put(three(is[op], 0, 0, 1));
    give_float(to, 0);
}
void m_float_mac(uint32_t to, uint32_t a, uint32_t b) {
    get_float(0, a);
    get_float(1, b);
    put(three(TIMES, 0, 0, 1));                         /* Not fmadd, which rounds only once. */
    get_float(1, to);
    put(three(PLUS, 0, 0, 1));
    give_float(to, 0);
}
void m_float_compare(uint32_t to, int is_more, uint32_t a, uint32_t b) {
    get_float(0, a);
    get_float(1, b);
    put(three(0x1E202000u, 0, 0, 1));                   /* fcmp. Neither is true if one is not a number. */
    put_relation(to, condition[is_more ? IS_MORE : IS_SAME]);
}
void m_float_from(uint32_t to, uint32_t from) {
    get(SPARE, from);
    put(two(0x1E220000u, 0, SPARE));
    give_float(to, 0);
}
void m_float_to(uint32_t to, uint32_t from, m_label rare) {
    get_float(0, from);
    put(three(0x1E202000u, 0, 0, 0));                   /* Only what is not a number is something else for the guest. */
    to_label(0x54000000u | 6u, rare);
    put(two(0x1E380000u, SPARE, 0));
    give(to, SPARE);
}
void m_float_root(uint32_t to, int is_inverse) {
    get_float(0, to);
    put(two(0x1E21C000u, 0, 0));
    if (is_inverse) {
        put(0x1E2E1001u);                               /* fmov s1, #1.0 */
        put(three(OVER, 0, 1, 0));
    }
    give_float(to, 0);
}
#endif
