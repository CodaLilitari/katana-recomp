/* katana-recomp: machine code for x86-64, by the calling conventions of Windows and of everything else. kr_machine.h says what for.
 *
 *   rbx      the guest's context and 128, so that most of it is within one byte's reach
 *   r12      main memory                      r14  kr_cycles
 *   r13      kr_ram_pages                     r15  kr_next_event
 *   eax, ecx, edx, ebp                        A, C, D and KEPT
 *
 * Translated code calls translated code with these as they are. C comes in through `enter`, which sets them up.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_machine.h"

#ifdef KR_MACHINE_X64
#include "kr_translate.h"

#include <stdlib.h>
#include <string.h>

enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
static const uint8_t is_in[] = {[A] = EAX, [C] = ECX, [D] = EDX, [KEPT] = EBP};
#ifdef _WIN32
enum { ROOM = 40 };                                     /* on the stack for what is called, and for 16 bytes' alignment */
#else
enum { ROOM = 8 };
#endif

/* ---- the buffer ----
 * It begins with addresses: of the C that is called and of what `enter` loads. */
enum { NATIVES = 1024, RAM = C_FIXED + NATIVES, PAGES, CYCLES, NEXT_EVENT, ADDRESSES };
#define NOWHERE 0xFFFFFFFFu
static uint8_t *code;
static size_t count, room;
static const char *failed;                              /* why, or NULL */
static unsigned natives;
static uint32_t *labels;                                /* where each is, or NOWHERE */
static size_t label_count, label_room;
static struct waiting { uint32_t at; m_label l; } *waiting;     /* four bytes that depend on a label which is not there yet */
static size_t waiting_count, waiting_room;
static m_label enter, reads[3], writes[3], read_near, write_near;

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

static void bytes(unsigned n, const uint8_t *b) {
    code = grown(code, count + n, &room, 1);
    if (failed) return;
    memcpy(code + count, b, n);
    count += n;
}
#define B(...) bytes(sizeof (uint8_t[]){__VA_ARGS__}, (const uint8_t[]){__VA_ARGS__})
static void word(uint32_t v) { B((uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)); }
static void address(const void *p) {
    uint64_t v = (uint64_t)(uintptr_t)p;
    word((uint32_t)v);
    word((uint32_t)(v >> 32));
}

/* ---- labels ---- */

m_label m_new_label(void) {
    labels = grown(labels, label_count + 1, &label_room, sizeof *labels);
    if (failed) return 0;
    labels[label_count] = NOWHERE;
    return (m_label)label_count++;
}
static void settle(uint32_t at, uint32_t to) {
    uint32_t v = to - (at + 4u);
    memcpy(code + at, &v, 4);
}
/* The distance to a label from behind these four bytes */
static void distance(m_label l) {
    word(0);
    if (failed) return;
    uint32_t at = (uint32_t)count - 4u;
    if (labels[l] != NOWHERE) {
        settle(at, labels[l]);
        return;
    }
    waiting = grown(waiting, waiting_count + 1, &waiting_room, sizeof *waiting);
    if (!failed) waiting[waiting_count++] = (struct waiting){at, l};
}
void m_place(m_label l) { if (!failed) labels[l] = (uint32_t)count; }
size_t m_place_of(m_label l) { return failed ? 0 : labels[l]; }
void m_jump(m_label l) {
    B(0xE9);
    distance(l);
}

/* An instruction on what stands at an address of the table: its first bytes, and then the distance */
static void on_address(unsigned which) { word(8u * which - ((uint32_t)count + 4u)); }

/* ---- operands ---- */

static void in(unsigned reg, uint32_t offset) {         /* a register, and a place in the context */
    int32_t from_rbx = (int32_t)offset - 128;
    if (from_rbx >= -128 && from_rbx < 128) {
        B((uint8_t)(0x43u | reg << 3), (uint8_t)from_rbx);
    } else {
        B((uint8_t)(0x83u | reg << 3));
        word((uint32_t)from_rbx);
    }
}
static void both(unsigned reg, unsigned other) { B((uint8_t)(0xC0u | reg << 3 | other)); }
static int is_short(uint32_t v) { return v < 0x80u || v >= 0xFFFFFF80u; }

/* ---- functions ---- */

void m_begin_function(m_label l) {
    m_place(l);
    B(0x48, 0x83, 0xEC, ROOM);                          /* sub rsp */
}
static void give_back(void) { B(0x48, 0x83, 0xC4, ROOM); }
void m_leave(void) {
    give_back();
    B(0xC3);
}
void m_call(m_label l) {
    B(0xE8);
    distance(l);
}
void m_go_on_in(m_label l) {
    give_back();
    m_jump(l);
}
unsigned m_native(kr_fn fn) {
    if (natives == NATIVES) failed = "too many routines are in C";
    if (failed) return 0;
    uint64_t v = (uint64_t)(uintptr_t)fn;
    memcpy(code + 8u * (C_FIXED + natives), &v, 8);
    return natives++;
}
static void context_first(void) {                       /* lea: the first argument is the context */
#ifdef _WIN32
    B(0x48, 0x8D, 0x4B, 0x80);
#else
    B(0x48, 0x8D, 0x7B, 0x80);
#endif
}
static void call_address(unsigned which) {
    B(0xFF, 0x15);
    on_address(which);
}
void m_call_native(unsigned native) {
    context_first();
    call_address(C_FIXED + native);
}
void m_go_on_in_native(unsigned native) {
    context_first();
    give_back();
    B(0xFF, 0x25);
    on_address(C_FIXED + native);
}

static void second_and_third(m_reg x, m_reg y) {
#ifdef _WIN32                                           /* edx and r8d */
    if (y != NO_REG) {
        B(0x41, 0x89);
        both(is_in[y], 0);
    }
    if (x != NO_REG && x != D) {
        B(0x89);
        both(is_in[x], EDX);
    }
#else                                                   /* esi and edx */
    if (x != NO_REG) {
        B(0x89);
        both(is_in[x], ESI);
    }
    if (y != NO_REG && y != D) {
        B(0x89);
        both(is_in[y], EDX);
    }
#endif
}
void m_call_c(m_function f, m_reg x, m_reg y) {
    second_and_third(x, y);
    context_first();
    call_address(f);
}
void m_call_c_with(m_function f, uint32_t x, uint32_t y) {
#ifdef _WIN32
    B(0xBA);
    word(x);
    B(0x41, 0xB8);
#else
    B(0xBE);
    word(x);
    B(0xBA);
#endif
    word(y);
    context_first();
    call_address(f);
}

size_t m_entry_for_c(m_label l) {
    size_t here = count;
    B(0x48, 0x8D, 0x05);                                /* lea rax */
    distance(l);
    m_jump(enter);
    return here;
}

static void make_enter(void) {
    m_place(enter);
    B(0x53, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, ROOM);
#ifdef _WIN32
    B(0x48, 0x8D, 0x99);                                /* lea rbx, [rcx + 128] */
#else
    B(0x48, 0x8D, 0x9F);                                /* lea rbx, [rdi + 128] */
#endif
    word(128);
    B(0x4C, 0x8B, 0x25);                                /* r12: where the pointer to main memory is, and that */
    on_address(RAM);
    B(0x4D, 0x8B, 0x24, 0x24, 0x4C, 0x8B, 0x2D);        /* r13 */
    on_address(PAGES);
    B(0x4C, 0x8B, 0x35);
    on_address(CYCLES);
    B(0x4C, 0x8B, 0x3D);
    on_address(NEXT_EVENT);
    B(0xFF, 0xD0, 0x48, 0x83, 0xC4, ROOM, 0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5D, 0x5B, 0xC3);
}

/* What the slow ways of m_read and m_write call. A and C are what they were afterwards, but for what is read into A. */
static m_label make_read(m_function f) {
    m_label l = m_new_label();
    m_place(l);
    B(0x51);                                            /* push rcx. With it the stack is aligned. */
    if (ROOM > 8) B(0x48, 0x83, 0xEC, ROOM - 8);
    m_call_c(f, A, NO_REG);
    if (ROOM > 8) B(0x48, 0x83, 0xC4, ROOM - 8);
    B(0x59, 0xC3);
    return l;
}
static m_label make_write(m_function f) {
    m_label l = m_new_label();
    m_place(l);
    if (f == C_WRITE_NEAR) {                            /* Most of these go to a store queue. */
        B(0x89, 0xC2, 0xC1, 0xEA, 26, 0x83, 0xFA, 0x38, 0x75, 13);      /* is it 0xE0000000 to 0xE3FFFFFF? */
        B(0x89, 0xC2, 0x83, 0xE2, 0x3C, 0x89, 0x8C, 0x13);              /* mov [rbx + rdx + ...], ecx */
        word(IN(sq) - 128u);
        B(0xC3);
    }
    B(0x50, 0x51, 0x48, 0x83, 0xEC, ROOM);              /* push rax, push rcx */
    m_call_c(f, A, C);
    B(0x48, 0x83, 0xC4, ROOM, 0x59, 0x58, 0xC3);
    return l;
}

void m_begin(void) {
    m_forget();
    for (unsigned i = 0; i < ADDRESSES; i++) {
        const void *p = i < C_FIXED ? kr_translate_c[i] : i == RAM ? (const void *)&kr_ram : i == PAGES ? (const void *)kr_ram_pages
                      : i == CYCLES ? (const void *)&kr_cycles : i == NEXT_EVENT ? (const void *)&kr_next_event : NULL;
        address(p);
    }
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
    *size = count;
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

void m_number(m_reg to, uint32_t v) {
    if (!v) {
        B(0x31);
        both(is_in[to], is_in[to]);
        return;
    }
    B((uint8_t)(0xB8u + is_in[to]));
    word(v);
}
void m_get(m_reg to, uint32_t from) {
    B(0x8B);
    in(is_in[to], from);
}
void m_get_part(m_reg to, uint32_t from, unsigned size, int with_sign) {
    B(0x0F, (uint8_t)((with_sign ? 0xBEu : 0xB6u) + (size == 2)));
    in(is_in[to], from);
}
void m_put(uint32_t to, m_reg from) {
    B(0x89);
    in(is_in[from], to);
}
void m_put_number(uint32_t to, uint32_t v) {
    B(0xC7);
    in(0, to);
    word(v);
}
void m_copy(m_reg to, m_reg from) {
    B(0x89);
    both(is_in[from], is_in[to]);
}
static const uint8_t op_code[] = {[ADD] = 0x01, [SUB] = 0x29, [AND] = 0x21, [OR] = 0x09, [XOR] = 0x31};
static const uint8_t op_field[] = {[ADD] = 0, [SUB] = 5, [AND] = 4, [OR] = 1, [XOR] = 6};
void m_do(m_op op, m_reg to, m_reg with) {
    B(op_code[op]);
    both(is_in[with], is_in[to]);
}
void m_do_number(m_op op, m_reg to, uint32_t v) {
    B(is_short(v) ? 0x83 : 0x81);
    both(op_field[op], is_in[to]);
    if (is_short(v)) B((uint8_t)v);
    else word(v);
}
void m_do_from(m_op op, m_reg to, uint32_t with) {
    B((uint8_t)(op_code[op] + 2u));
    in(is_in[to], with);
}
void m_do_in(m_op op, uint32_t to, m_reg with) {
    B(op_code[op]);
    in(is_in[with], to);
}
void m_do_number_in(m_op op, uint32_t to, uint32_t v) {
    B(is_short(v) ? 0x83 : 0x81);
    in(op_field[op], to);
    if (is_short(v)) B((uint8_t)v);
    else word(v);
}
static const uint8_t way_field[] = {[LEFT] = 4, [RIGHT] = 5, [RIGHT_SIGNED] = 7, [ROUND_LEFT] = 0, [ROUND_RIGHT] = 1};
void m_shift(m_way way, m_reg to, unsigned by) {
    B(0xC1);
    both(way_field[way], is_in[to]);
    B((uint8_t)by);
}
void m_shift_in(m_way way, uint32_t to, unsigned by) {
    B(0xC1);
    in(way_field[way], to);
    B((uint8_t)by);
}
void m_invert(m_reg to) {
    B(0xF7);
    both(2, is_in[to]);
}
void m_negate(m_reg to) {
    B(0xF7);
    both(3, is_in[to]);
}
void m_multiply(m_reg to, m_reg with) {
    B(0x0F, 0xAF);
    both(is_in[to], is_in[with]);
}
void m_multiply_long(int with_sign, uint32_t high, uint32_t low) {
    B(0xF7);
    both(with_sign ? 5 : 4, ECX);
    m_put(high, D);
    m_put(low, A);
}
/* The processor takes the lower five bits of cl. A negative number means to the right, by 1 and what is left when all its bits are
 * turned over, so by 32 if the lower five are 0. */
void m_shift_by(int with_sign) {
    uint8_t right = with_sign ? 0xF8 : 0xE8;
    B(0x85, 0xC9, 0x78, 4, 0xD3, 0xE0, 0xEB, 6, 0xF7, 0xD1, 0xD3, right, 0xD1, right);
}

/* ---- comparisons ---- */

static const uint8_t condition[] = {[IS_SAME] = 4, [IS_OTHER] = 5, [IS_LESS] = 0xC, [IS_AT_LEAST] = 0xD, [IS_MORE] = 0xF, [IS_BELOW] = 2,
                                    [IS_NOT_BELOW] = 3, [IS_ABOVE] = 7};
static void put_relation(uint32_t to, m_relation is) {  /* setcc dl, movzx edx, dl */
    B(0x0F, (uint8_t)(0x90u | condition[is]), 0xC2, 0x0F, 0xB6, 0xD2);
    m_put(to, D);
}
static void compare_with(m_reg a, uint32_t b) {
    if (!b) {
        B(0x85);
        both(is_in[a], is_in[a]);
        return;
    }
    B(is_short(b) ? 0x83 : 0x81);
    both(7, is_in[a]);
    if (is_short(b)) B((uint8_t)b);
    else word(b);
}
void m_compare(uint32_t to, m_relation is, m_reg a, m_reg b) {
    B(0x39);
    both(is_in[b], is_in[a]);
    put_relation(to, is);
}
void m_compare_number(uint32_t to, m_relation is, m_reg a, uint32_t b) {
    compare_with(a, b);
    put_relation(to, is);
}
void m_test(uint32_t to, m_reg a, m_reg b) {
    B(0x85);
    both(is_in[b], is_in[a]);
    put_relation(to, IS_SAME);
}
static void jump_if(m_relation is, m_label l) {
    B(0x0F, (uint8_t)(0x80u | condition[is]));
    distance(l);
}
void m_if(m_reg a, m_relation is, uint32_t b, m_label l) {
    compare_with(a, b);
    jump_if(is, l);
}
void m_if_in(uint32_t a, m_relation is, uint32_t b, m_label l) {
    B(is_short(b) ? 0x83 : 0x81);
    in(7, a);
    if (is_short(b)) B((uint8_t)b);
    else word(b);
    jump_if(is, l);
}
void m_if_bits(uint32_t a, uint32_t bits, int are_set, m_label l) {
    while (!(bits & 0xFFu)) bits >>= 8, a++;            /* They are all in one byte. */
    B(0xF6);
    in(0, a);
    B((uint8_t)bits);
    jump_if(are_set ? IS_OTHER : IS_SAME, l);
}

/* ---- virtual time ---- */

void m_spend(uint32_t cycles, m_label due) {
    B(0x49, (uint8_t)(is_short(cycles) ? 0x83 : 0x81), 0x06);           /* add qword [r14] */
    if (is_short(cycles)) B((uint8_t)cycles);
    else word(cycles);
    B(0x49, 0x8B, 0x16, 0x49, 0x3B, 0x17);              /* mov rdx, [r14]; cmp rdx, [r15] */
    jump_if(IS_NOT_BELOW, due);
}

/* ---- main memory ---- */

static void place_in_memory(m_label slow) {             /* edx: where in main memory A is */
    B(0x8D, 0x90);
    word(0u - 0x8C000000u);
    B(0x81, 0xFA);
    word(0x01000000u);
    jump_if(IS_NOT_BELOW, slow);
}
void m_read(unsigned size, int with_sign, m_label slow) {
    place_in_memory(slow);
    if (size == 4) B(0x41, 0x8B, 0x04, 0x14);
    else B(0x41, 0x0F, (uint8_t)((with_sign ? 0xBEu : 0xB6u) + (size == 2)), 0x04, 0x14);
}
void m_write(unsigned size, m_label slow) {
    place_in_memory(slow);
    if (size == 2) B(0x66);
    B(0x41, (uint8_t)(size == 1 ? 0x88 : 0x89), 0x0C, 0x14, 0xC1, 0xEA, 12, 0x41, 0xC6, 0x44, 0x15, 0, 1);
}
void m_read_slow(unsigned size, int with_sign, int near) {
    m_call(near ? read_near : reads[size / 2u]);
    if (size != 4) B(0x0F, (uint8_t)((with_sign ? 0xBEu : 0xB6u) + (size == 2)), 0xC0);
}
void m_write_slow(unsigned size, int near) { m_call(near ? write_near : writes[size / 2u]); }

/* ---- floats ---- */

static void on_float(uint8_t op, unsigned reg, uint32_t place) {
    B(0xF3, 0x0F, op);
    in(reg, place);
}
enum { GET_FLOAT = 0x10, PUT_FLOAT = 0x11, ROOT = 0x51, PLUS = 0x58, TIMES = 0x59, MINUS = 0x5C, OVER = 0x5E };
void m_float(m_float_op op, uint32_t to, uint32_t with) {
    static const uint8_t is[] = {[F_ADD] = PLUS, [F_SUB] = MINUS, [F_MUL] = TIMES, [F_DIV] = OVER};
    on_float(GET_FLOAT, 0, to);
    on_float(is[op], 0, with);
    on_float(PUT_FLOAT, 0, to);
}
void m_float_mac(uint32_t to, uint32_t a, uint32_t b) {
    on_float(GET_FLOAT, 0, a);
    on_float(TIMES, 0, b);
    on_float(PLUS, 0, to);
    on_float(PUT_FLOAT, 0, to);
}
void m_float_compare(uint32_t to, int is_more, uint32_t a, uint32_t b) {
    on_float(GET_FLOAT, 0, a);
    B(0x0F, 0x2E);                                      /* ucomiss xmm0 */
    in(0, b);
    if (is_more) B(0x0F, 0x97, 0xC2);                   /* seta dl. It is 0 if one is not a number. */
    else B(0x0F, 0x9B, 0xC0, 0x0F, 0x94, 0xC2, 0x20, 0xC2);             /* setnp al, sete dl, and dl, al */
    B(0x0F, 0xB6, 0xD2);
    m_put(to, D);
}
void m_float_from(uint32_t to, uint32_t number) {
    B(0x0F, 0x57, 0xC0);
    on_float(0x2A, 0, number);
    on_float(PUT_FLOAT, 0, to);
}
void m_float_to(uint32_t to, uint32_t from, m_label rare) {
    on_float(0x2C, EDX, from);
    m_if(D, IS_SAME, 0x80000000u, rare);
    m_put(to, D);
}
void m_float_root(uint32_t to, int is_inverse) {
    on_float(ROOT, 0, to);
    if (is_inverse) {
        m_number(D, 0x3F800000u);                       /* 1 */
        B(0x66, 0x0F, 0x6E, 0xCA, 0xF3, 0x0F, 0x5E, 0xC8);              /* movd xmm1, edx; divss xmm1, xmm0 */
    }
    on_float(PUT_FLOAT, is_inverse ? 1 : 0, to);
}
#endif
