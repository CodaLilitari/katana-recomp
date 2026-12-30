/* katana-recomp: from SH-4 code to the code of the computer that this runs on. kr_translate.h says what for.
 *
 * What comes out has the shape of the C that recomp/sh4/emit.py writes, statement by statement, and does the same:
 *
 *   A function begins by passing 24 cycles of virtual time, which is where an interrupt may come. A branch backwards passes as many
 *   as the loop has instructions. A loop that only waits for an interrupt passes all of the time at once.
 *   The guest's registers are in memory whenever an instruction ends. So whatever is called finds them there, and so does code that
 *   goes on in the middle of a function: at each place behind a call, and where a loop begins.
 *   What is decided by a mode (single or double floats, one or a pair) looks at it each time.
 *
 * Common instructions are made of the pieces in kr_machine.h, and the others call kr_step. What hardly ever happens stands behind
 * the function: an interrupt, an address outside main memory, doubles.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_translate.h"

#include "kr_code_memory.h"
#include "kr_machine.h"
#include "kr_sh4.h"
#include "kr_step.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(KR_FRAME_CLOCK) || defined(KR_STANDALONE)
#error "The translator knows only the clock that counts instructions."
#endif

/* ---- C that translated code calls ---- */

static void div1(kr_ctx *c, uint32_t m, uint32_t n) { kr_div1(c, (int)m, (int)n); }
static void fipr(kr_ctx *c, uint32_t m, uint32_t n) { kr_fipr(c, (int)m, (int)n); }
static void ftrv(kr_ctx *c, uint32_t n) { kr_ftrv(c, (int)n); }
static void fsca(kr_ctx *c, uint32_t n) { kr_fsca(c, (int)n); }
static uint32_t read8(kr_ctx *c, uint32_t at) { return kr_read8_slow(c, at); }
static uint32_t read16(kr_ctx *c, uint32_t at) { return kr_read16_slow(c, at); }
static void write8(kr_ctx *c, uint32_t at, uint32_t v) { kr_write8_slow(c, at, (uint8_t)v); }
static void write16(kr_ctx *c, uint32_t at, uint32_t v) { kr_write16_slow(c, at, (uint16_t)v); }
static uint32_t read_near(kr_ctx *c, uint32_t at) { return kr_read32_near(c, at); }
static void write_near(kr_ctx *c, uint32_t at, uint32_t v) { kr_write32_near(c, at, v); }

/* All turns of a waiting loop until something is due, but the last one (KR_IDLE_AT) */
static void idle(kr_ctx *c, uint32_t cycles) {
    (void)c;
    if (kr_next_event > kr_cycles) kr_cycles += (kr_next_event - kr_cycles - 1u) / cycles * cycles;
}

#ifdef KR_TRACE
static void entered(kr_ctx *c, uint32_t at) { KR_TRACE_ENTRY(at); }
static void back(kr_ctx *c, uint32_t at) { KR_BACK(at); }
#endif

const void *const kr_translate_c[C_FIXED] = {
    [C_EVENT] = kr_event_at, [C_CALL] = kr_call, [C_RTE] = kr_rte, [C_BAD_JUMP] = kr_bad_jump, [C_FELL_OFF] = kr_fell_off,
    [C_TRAPA] = kr_trapa, [C_SLEEP] = kr_sleep, [C_PREF] = kr_pref_at, [C_STEP] = kr_step, [C_DIV1] = div1, [C_FIPR] = fipr,
    [C_FTRV] = ftrv, [C_FSCA] = fsca, [C_SET_FPSCR] = kr_set_fpscr, [C_IDLE] = idle,
#ifdef KR_TRACE
    [C_ENTERED] = entered, [C_BACK] = back,
#endif
    [C_READ8] = read8, [C_READ16] = read16, [C_READ32] = kr_read32_slow, [C_WRITE8] = write8, [C_WRITE16] = write16,
    [C_WRITE32] = kr_write32_slow, [C_READ_NEAR] = read_near, [C_WRITE_NEAR] = write_near,
};

/* ---- what is being translated ---- */

static kr_sh4_program program;
static struct { uint32_t at; unsigned native; } *instead;      /* the routines that C has taken over, by address */
static uint32_t instead_count;
static m_label *inner;                                  /* of each function */
static uint32_t *numbered;                              /* 1 and the place of an instruction in the function that is being
                                                         * translated, for each two bytes of the executable */

/* Of this function */
static const kr_sh4_function *function;
enum { HAS_LABEL = 1, IS_SLOT = 2, IS_BACK = 4, GOES_ON = 8 };  /* GOES_ON: the function can be entered there again */
static uint8_t *marks;
static m_label *labels;
static uint32_t marks_room;
static int is_near;                                     /* it works in the cache's RAM or sends a store queue */
static m_label leave, lost;                             /* to return; and to where PR says, which is somewhere else */
static int d_has_t;                                     /* D is what T is */
static int failed;

typedef struct { uint32_t at; m_label l; } resumption;
static struct { resumption *of; uint32_t count, room; } resumptions;    /* of all functions: `l` is that of the function */

static void ensure(void *list, uint32_t need, uint32_t *has, size_t each) {
    void **of = list;
    if (need <= *has || failed) return;
    uint32_t more = *has ? *has : 256u;
    while (more < need) more *= 2u;
    void *grown = realloc(*of, more * each);
    if (!grown) {
        failed = 1;
        return;
    }
    *of = grown;
    *has = more;
}

/* What stands behind the function */
typedef enum { EVENT, READ, WRITE, STEP, ANY_CALL, LOAD_PAIR, STORE_PAIR, COPY_PAIR, GO_TO, ENTER_AGAIN } later_kind;
static struct later { later_kind kind; m_label here, back; uint32_t x, y; uint8_t bytes, with_sign, near; } *later;
static uint32_t later_count, later_room;

static struct later *put_later(later_kind kind, uint32_t x, uint32_t y) {
    static struct later none;
    ensure(&later, later_count + 1u, &later_room, sizeof *later);
    if (failed) return &none;
    later[later_count] = (struct later){.kind = kind, .here = m_new_label(), .x = x, .y = y};
    return &later[later_count++];
}
/* For something that goes on after what has just been written */
static void and_back(struct later *l) { m_place(l->back = m_new_label()); }

static uint32_t R(unsigned n) { return IN(r) + 4u * n; }
static uint32_t F(unsigned n) { return IN(fr) + 4u * n; }
static uint32_t PAIR(unsigned n) { return (n & 1u ? IN(xf) : IN(fr)) + 4u * (n & 14u); }
static uint32_t extended(uint32_t v, unsigned bits) { return (uint32_t)((int32_t)(v << (32u - bits)) >> (32u - bits)); }

static uint32_t place_in_function(uint32_t at) {        /* or 0xFFFFFFFF */
    return kr_sh4_inside(&program, at, 2) && !(at & 1u) ? numbered[(at - program.base) / 2u] - 1u : 0xFFFFFFFFu;
}
static int is_here(uint32_t at) { return place_in_function(at) != 0xFFFFFFFFu; }
static m_label label_at(uint32_t at) { return labels[place_in_function(at)]; }

/* ---- pieces ---- */

static void spend(uint32_t cycles, uint32_t pc) {
    struct later *l = put_later(EVENT, pc, 0);
    m_spend(cycles, l->here);
    and_back(l);
    d_has_t = 0;
}
static void read(unsigned bytes, int with_sign, int near) {
    struct later *l = put_later(READ, 0, 0);
    l->bytes = (uint8_t)bytes;
    l->with_sign = (uint8_t)with_sign;
    l->near = (uint8_t)near;
    m_read(bytes, with_sign, l->here);
    and_back(l);
}
static void write(unsigned bytes, int near) {
    struct later *l = put_later(WRITE, 0, 0);
    l->bytes = (uint8_t)bytes;
    l->near = (uint8_t)near;
    m_write(bytes, l->here);
    and_back(l);
}
static void step(const kr_sh4 *s) { m_call_c_with(C_STEP, kr_sh4_word(&program, s->at, 2), s->at); }

/* Lets kr_step do it if FPSCR says that floats are double. Goes with and_back. */
static struct later *unless_double(const kr_sh4 *s) {
    struct later *l = put_later(STEP, kr_sh4_word(&program, s->at, 2), s->at);
    m_if_bits(IN(fpscr), KR_FPSCR_PR, 1, l->here);
    return l;
}

/* ---- calls ---- */

static int native_at(uint32_t at, unsigned *native) {
    uint32_t low = 0, high = instead_count;
    while (low < high) {
        uint32_t middle = (low + high) / 2u;
        if (instead[middle].at < at) low = middle + 1u;
        else high = middle;
    }
    if (low == instead_count || instead[low].at != at) return 0;
    *native = instead[low].native;
    return 1;
}
static int is_known(uint32_t at) {
    unsigned native;
    return kr_sh4_function_at(&program, at) || native_at(at, &native);
}
static m_label inner_of(uint32_t at) { return inner[kr_sh4_function_at(&program, at) - program.functions]; }

static void call(uint32_t at) {
    unsigned native;
    if (native_at(at, &native)) m_call_native(native);
    else if (kr_sh4_function_at(&program, at)) m_call(inner_of(at));
    else m_call_c_with(C_CALL, at, 0);
}
static void go_on_in(uint32_t at) {                     /* and return from there */
    unsigned native;
    if (native_at(at, &native)) {
        m_go_on_in_native(native);
    } else if (kr_sh4_function_at(&program, at)) {
        m_go_on_in(inner_of(at));
    } else {
        m_call_c_with(C_CALL, at, 0);
        m_leave();
    }
}

/* ---- loops that only wait ----
 * As recomp/sh4/waiting.py finds them: they look at main memory, and look again until something has changed it. */

enum { RN = 1, RM = 2, R0 = 4, T = 8 };                 /* the registers that an instruction reads or writes */
static int only_works(const kr_sh4 *s, unsigned *reads, unsigned *writes) {
    unsigned in = 0, out = 0;
    switch (s->kind) {
    case SH4_NOP: break;
    case SH4_MOV_I_RN: out = RN; break;
    case SH4_MOVT_RN: in = T, out = RN; break;
    case SH4_ADD_I_RN: case SH4_SHLL2_RN: case SH4_SHLR2_RN: case SH4_SHLL8_RN: case SH4_SHLR8_RN: case SH4_SHLL16_RN: case SH4_SHLR16_RN:
        in = out = RN;
        break;
    case SH4_SHLL_RN: case SH4_SHLR_RN: case SH4_SHAL_RN: case SH4_SHAR_RN: in = RN, out = RN | T; break;
    case SH4_TST_I_R0: case SH4_CMPEQ_I_R0: in = R0, out = T; break;
    case SH4_CMPPZ_RN: case SH4_CMPPL_RN: in = RN, out = T; break;
    case SH4_MOV_RM_RN: case SH4_SWAPB_RM_RN: case SH4_SWAPW_RM_RN: case SH4_EXTSB_RM_RN: case SH4_EXTSW_RM_RN: case SH4_EXTUB_RM_RN:
    case SH4_EXTUW_RM_RN: case SH4_NEG_RM_RN: case SH4_NOT_RM_RN:
        in = RM, out = RN;
        break;
    case SH4_ADD_RM_RN: case SH4_SUB_RM_RN: case SH4_AND_RM_RN: case SH4_OR_RM_RN: case SH4_XOR_RM_RN: case SH4_XTRCT_RM_RN:
        in = RM | RN, out = RN;
        break;
    case SH4_TST_RM_RN: case SH4_CMPEQ_RM_RN: case SH4_CMPHS_RM_RN: case SH4_CMPGE_RM_RN: case SH4_CMPHI_RM_RN: case SH4_CMPGT_RM_RN:
    case SH4_CMPSTR_RM_RN:
        in = RM | RN, out = T;
        break;
    case SH4_AND_I_R0: case SH4_OR_I_R0: case SH4_XOR_I_R0: in = out = R0; break;
    default: return 0;
    }
    *reads = in;
    *writes = out;
    return 1;
}
/* A bit for each general register, and one for T */
static uint32_t bits_of(const kr_sh4 *s, unsigned set) {
    return (set & RN ? 1u << s->n : 0) | (set & RM ? 1u << s->m : 0) | (set & R0 ? 1u : 0) | (set & T ? 1u << 16 : 0);
}

static int is_main_memory(uint32_t at) { return at < 0xE0000000u && (at & 0x1C000000u) == 0x0C000000u; }

enum { LONGEST = 24 };
typedef struct { unsigned count; struct { uint8_t base; uint32_t offset; } of[LONGEST]; } looks;        /* what has to be main memory */

static int only_looks(uint32_t first, uint32_t last, looks *at) {
    kr_sh4 s = kr_sh4_at(&program, last);
    uint32_t end = last + (s.flags & KR_SH4_DELAY ? 2u : 0), before = 0, written = 0, literal[16];
    uint16_t is_literal = 0;
    at->count = 0;
    if (!kr_sh4_has_target(&s) || s.kind == SH4_BSR || kr_sh4_target(&s) != first || (end - first) / 2u >= LONGEST) return 0;
    for (uint32_t pc = first; pc <= end; pc += 2) {
        if (!is_here(pc) || (pc != first && marks[place_in_function(pc)] & HAS_LABEL)) return 0;
    }
    for (uint32_t pc = first; pc <= end; pc += 2) {
        unsigned in, out;
        s = kr_sh4_at(&program, pc);
        uint32_t reads = 0, writes = 0, value = 0;
        int loads_literal = 0;
        if (s.flags & KR_SH4_BRANCH) {
            if (pc != last) {                           /* a way out of the loop */
                if (s.kind != SH4_BT && s.kind != SH4_BF) return 0;
                if (kr_sh4_target(&s) >= first && kr_sh4_target(&s) <= end) return 0;
            }
            if (s.kind != SH4_BRA) reads = 1u << 16;
        } else if (s.kind == SH4_MOVL_LIT_RN || s.kind == SH4_MOVW_LIT_RN) {
            uint32_t from = kr_sh4_literal(&s), size = kr_sh4_literal_size(&s);
            writes = 1u << s.n;
            if (kr_sh4_inside(&program, from, size) && !program.written[from - program.base]) {
                loads_literal = 1;
                value = kr_sh4_word(&program, from, size);
                if (size == 2) value = extended(value, 16);
            }
        } else if (s.kind == SH4_MOVB_AT_RM_RN || s.kind == SH4_MOVW_AT_RM_RN || s.kind == SH4_MOVL_AT_RM_RN ||
                   s.kind == SH4_MOVB_D4_RM_R0 || s.kind == SH4_MOVW_D4_RM_R0 || s.kind == SH4_MOVL_D4_RM_RN) {
            unsigned size = s.kind == SH4_MOVB_D4_RM_R0 ? 1 : s.kind == SH4_MOVW_D4_RM_R0 ? 2 : 4;
            uint32_t offset = s.d * size;               /* s.d is 0 where there is none */
            reads = 1u << s.m;
            writes = s.kind == SH4_MOVB_D4_RM_R0 || s.kind == SH4_MOVW_D4_RM_R0 ? 1u : 1u << s.n;
            if (is_literal >> s.m & 1) {
                if (!is_main_memory(literal[s.m] + offset)) return 0;
            } else {
                at->of[at->count].base = s.m;
                at->of[at->count++].offset = offset;
            }
        } else if (only_works(&s, &in, &out)) {
            reads = bits_of(&s, in);
            writes = bits_of(&s, out);
        } else {
            return 0;
        }
        before |= reads & ~written;                     /* what a turn takes over from the one before it */
        written |= writes;
        is_literal &= (uint16_t)~writes;
        if (loads_literal) {
            is_literal |= (uint16_t)(1u << s.n);
            literal[s.n] = value;
        }
    }
    if (before & written) return 0;
    for (unsigned i = 0; i < at->count; i++)
        if (written >> at->of[i].base & 1) return 0;
    return 1;
}

/* ---- branches ---- */

/* Goes to `target` from a branch at `from`, whose slot is part of the loop if it has one. */
static void go_to(uint32_t target, uint32_t from, int has_slot) {
    if (!is_here(target)) {
        go_on_in(target);
        return;
    }
    if (target <= from) {
        uint32_t cycles = (from - target) / 2u + (has_slot ? 2u : 1u);
        looks at;
        if (only_looks(target, from, &at)) {
            m_label not = m_new_label();
            for (unsigned i = 0; i < at.count; i++) {
                m_get(A, R(at.of[i].base));
                if (at.of[i].offset) m_do_number(ADD, A, at.of[i].offset);
                m_if(A, IS_NOT_BELOW, 0xE0000000u, not);
                m_do_number(AND, A, 0x1C000000u);
                m_if(A, IS_OTHER, 0x0C000000u, not);
            }
            m_call_c_with(C_IDLE, cycles, 0);
            m_place(not);
        }
        spend(cycles, target);
    }
    m_jump(label_at(target));
}

/* KEPT is an address: goes on where it says, if that is one of these. */
typedef struct { uint32_t value, target; } choice;
static int by_value(const void *a, const void *b) {
    uint32_t x = ((const choice *)a)->value, y = ((const choice *)b)->value;
    return x < y ? -1 : x > y;
}
static void choose(const choice *of, uint32_t count, uint32_t from, m_label none) {
    if (count > 4) {
        m_label upper = m_new_label();
        m_if(KEPT, IS_NOT_BELOW, of[count / 2u].value, upper);
        choose(of, count / 2u, from, none);
        m_place(upper);
        choose(of + count / 2u, count - count / 2u, from, none);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        m_label l;
        if (of[i].target > from) {
            l = label_at(of[i].target);
        } else {                                        /* Backwards, so time passes first. */
            struct later *g = put_later(GO_TO, of[i].target, from);
            l = g->here;
        }
        m_if(KEPT, IS_SAME, of[i].value, l);
    }
    m_jump(none);
}
static void bad_jump(uint32_t from) {                    /* to KEPT */
    m_number(A, from);
    m_call_c(C_BAD_JUMP, A, KEPT);
    m_leave();
}
static void by_table(const kr_sh4_table *t, uint32_t from) {
    m_label none = m_new_label();
    choice *of = malloc((t->count + 1u) * sizeof *of);
    uint32_t count = 0;
    if (!of) {
        failed = 1;
        return;
    }
    for (uint32_t i = 0; i < t->count; i++) {
        uint32_t target = program.targets[t->first + i];
        /* The game loads what stands in the table, and that can be another name for the same place in main memory. */
        if (is_here(target)) of[count++] = (choice){t->size == 4 ? kr_sh4_word(&program, t->table + 4u * i, 4) : target, target};
    }
    qsort(of, count, sizeof *of, by_value);
    uint32_t distinct = 0;
    for (uint32_t i = 0; i < count; i++)
        if (!distinct || of[distinct - 1u].value != of[i].value) of[distinct++] = of[i];
    choose(of, distinct, from, none);
    free(of);
    m_place(none);
    bad_jump(from);
}

static int writes_t(const kr_sh4 *s) {
    switch (s->kind) {
    case SH4_ADDC_RM_RN: case SH4_ADDV_RM_RN: case SH4_CMPEQ_I_R0: case SH4_CMPEQ_RM_RN: case SH4_CMPHS_RM_RN: case SH4_CMPGE_RM_RN:
    case SH4_CMPHI_RM_RN: case SH4_CMPGT_RM_RN: case SH4_CMPPZ_RN: case SH4_CMPPL_RN: case SH4_CMPSTR_RM_RN: case SH4_DIV1_RM_RN:
    case SH4_DIV0S_RM_RN: case SH4_DIV0U: case SH4_DT_RN: case SH4_NEGC_RM_RN: case SH4_SUBC_RM_RN: case SH4_SUBV_RM_RN:
    case SH4_TASB_AT_RN: case SH4_TST_RM_RN: case SH4_TST_I_R0: case SH4_TSTB_I_R0_GBR: case SH4_ROTL_RN: case SH4_ROTR_RN:
    case SH4_ROTCL_RN: case SH4_ROTCR_RN: case SH4_SHAL_RN: case SH4_SHAR_RN: case SH4_SHLL_RN: case SH4_SHLR_RN: case SH4_CLRT:
    case SH4_SETT: case SH4_LDC_RM_SR: case SH4_LDCL_RM_INC_SR: case SH4_FCMPEQ_FM_FN: case SH4_FCMPGT_FM_FN:
        return 1;
    default:
        return 0;
    }
}

static void instruction(const kr_sh4 *s);

static void do_slot(const kr_sh4 *of) {
    kr_sh4 s = kr_sh4_at(&program, of->at + 2u);
    if (!s.kind) m_call_c_with(C_FELL_OFF, of->at + 2u, 0);
    else if (s.flags & (KR_SH4_BRANCH | KR_SH4_NODELAY)) m_call_c_with(C_BAD_JUMP, s.at, 0);
    else instruction(&s);
    d_has_t = 0;
}

static void after_call(uint32_t back) {
    m_if_in(IN(resume), IS_OTHER, 0, leave);
    m_if_in(IN(pr), IS_OTHER, back, lost);
}

static void branch(const kr_sh4 *s) {
    uint32_t pc = s->at, back = pc + 4u, to;
    switch (s->kind) {
    case SH4_BT: case SH4_BF: case SH4_BTS: case SH4_BFS: {
        int has_slot = s->flags & KR_SH4_DELAY, is_set = s->kind == SH4_BT || s->kind == SH4_BTS, is_kept = 0, in_d = d_has_t;
        to = kr_sh4_target(s);
        if (has_slot) {
            kr_sh4 slot = kr_sh4_at(&program, pc + 2u);
            in_d = 0;
            if (writes_t(&slot)) {
                is_kept = 1;
                m_get(KEPT, IN(t));
            }
            do_slot(s);
        }
        int is_direct = is_here(to) && to > pc;
        m_label l = is_direct ? label_at(to) : m_new_label();
        m_relation is = is_set == is_direct ? IS_OTHER : IS_SAME;       /* It jumps if so. Else it goes on here if not. */
        if (is_kept) m_if(KEPT, is, 0, l);
        else if (in_d) m_if(D, is, 0, l);
        else m_if_in(IN(t), is, 0, l);
        if (is_direct) break;
        go_to(to, pc, has_slot);
        m_place(l);
        break;
    }
    case SH4_BRA:
        do_slot(s);
        go_to(kr_sh4_target(s), pc, 1);
        break;
    case SH4_BSR:
        m_put_number(IN(pr), back);
        do_slot(s);
        call(kr_sh4_target(s));
        after_call(back);
        break;
    case SH4_BSRF_RN: case SH4_JSR_RN: {
        int is_static = s->kind == SH4_JSR_RN && kr_sh4_known(&program, function, pc, s->n, &to) &&
                        is_known(kr_sh4_canonical(&program, to));
        m_get(KEPT, R(s->n));
        if (s->kind == SH4_BSRF_RN) m_do_number(ADD, KEPT, back);
        m_put_number(IN(pr), back);
        do_slot(s);
        if (is_static) {
            struct later *l = put_later(ANY_CALL, 0, 0);
            m_if(KEPT, IS_OTHER, to, l->here);
            call(kr_sh4_canonical(&program, to));
            and_back(l);
        } else {
            m_call_c(C_CALL, KEPT, NO_REG);
        }
        after_call(back);
        break;
    }
    case SH4_RTS:
        do_slot(s);
        m_leave();
        break;
    case SH4_RTE:
        do_slot(s);
        m_call_c(C_RTE, NO_REG, NO_REG);
        m_leave();
        break;
    case SH4_JMP_RN: {
        const kr_sh4_table *t = kr_sh4_table_of(&program, function, pc);
        int is_static = !t && kr_sh4_known(&program, function, pc, s->n, &to);
        m_get(KEPT, R(s->n));
        do_slot(s);
        if (t) {
            by_table(t, pc);
            break;
        }
        uint32_t place = is_static ? kr_sh4_canonical(&program, to) : 0;
        if (is_static && (is_here(place) || is_known(place))) {
            m_label other = m_new_label();
            m_if(KEPT, IS_OTHER, to, other);
            go_to(place, pc, 1);
            m_place(other);
        }
        m_call_c(C_CALL, KEPT, NO_REG);
        m_leave();
        break;
    }
    case SH4_BRAF_RN: {
        const kr_sh4_table *t = kr_sh4_table_of(&program, function, pc);
        m_get(KEPT, R(s->n));
        m_do_number(ADD, KEPT, back);
        do_slot(s);
        if (t) by_table(t, pc);
        else bad_jump(pc);
        break;
    }
    default:
        m_call_c_with(C_BAD_JUMP, pc, 0);
        break;
    }
}

/* ---- the other instructions ---- */

static void compare_registers(const kr_sh4 *s, m_relation is) {
    m_get(A, R(s->n));
    m_get(C, R(s->m));
    m_compare(IN(t), is, A, C);
    d_has_t = 1;
}
static void compare_with(unsigned n, m_relation is, uint32_t v) {
    m_get(A, R(n));
    m_compare_number(IN(t), is, A, v);
    d_has_t = 1;
}

/* Loads and stores: A is the address, and the general registers that the instruction has say whether it can be a near one. */
static void load_to(uint32_t to, unsigned bytes, int near) {
    read(bytes, 1, near);
    m_put(to, A);
}
static void store_from(uint32_t from, unsigned bytes, int near) {
    m_get(C, from);
    write(bytes, near);
}

static void literal_load(const kr_sh4 *s) {
    uint32_t at = kr_sh4_literal(s), size = kr_sh4_literal_size(s);
    if (kr_sh4_inside(&program, at, size) && !program.written[at - program.base]) {
        uint32_t v = kr_sh4_word(&program, at, size);
        m_put_number(R(s->n), size == 2 ? extended(v, 16) : v);
        return;
    }
    m_number(A, at);
    load_to(R(s->n), size, 0);
}

/* fmov to and from memory. With the mode for pairs it does something else, behind the function. */
static void float_move(const kr_sh4 *s, int near) {
    int is_load = s->kind == SH4_FMOV_AT_RM_XN || s->kind == SH4_FMOV_RM_INC_XN || s->kind == SH4_FMOV_R0_RM_XN;
    struct later *l = put_later(is_load ? LOAD_PAIR : STORE_PAIR, kr_sh4_word(&program, s->at, 2), s->at);
    l->near = (uint8_t)near;
    m_if_bits(IN(fpscr), KR_FPSCR_SZ, 1, l->here);
    m_label back_to = m_new_label();
    l->back = back_to;                                  /* `l` may have moved once something else is put there. */
    m_get(A, R(is_load ? s->m : s->n));
    if (s->kind == SH4_FMOV_R0_RM_XN || s->kind == SH4_FMOV_XM_R0_RN) m_do_from(ADD, A, R(0));
    if (s->kind == SH4_FMOV_XM_DEC_RN) m_do_number(SUB, A, 4);
    if (is_load) load_to(F(s->n), 4, near);
    else store_from(F(s->m), 4, near);
    if (s->kind == SH4_FMOV_RM_INC_XN) m_do_number_in(ADD, R(s->m), 4);
    if (s->kind == SH4_FMOV_XM_DEC_RN) m_put(R(s->n), A);
    m_place(back_to);
}
static void move_pair(const struct later *l) {
    kr_sh4 s = kr_sh4_decode(l->y, (uint16_t)l->x);
    int is_load = l->kind == LOAD_PAIR, near = l->near;
    unsigned base = is_load ? s.m : s.n;
    int has_r0 = s.kind == SH4_FMOV_R0_RM_XN || s.kind == SH4_FMOV_XM_R0_RN;
    if (s.kind == SH4_FMOV_XM_DEC_RN) m_do_number_in(SUB, R(base), 8);
    for (uint32_t i = 0; i < 8; i += 4) {
        m_get(A, R(base));
        if (has_r0) m_do_from(ADD, A, R(0));
        if (i) m_do_number(ADD, A, i);
        if (is_load) load_to(PAIR(s.n) + i, 4, near);
        else store_from(PAIR(s.m) + i, 4, near);
    }
    if (s.kind == SH4_FMOV_RM_INC_XN) m_do_number_in(ADD, R(base), 8);
}

static uint32_t other_register(const kr_sh4 *s) {       /* that ldc, lds, stc or sts has. SR is not in one place. */
    switch (s->kind) {
    case SH4_LDC_RM_GBR: case SH4_LDCL_RM_INC_GBR: case SH4_STC_GBR_RN: case SH4_STCL_GBR_DEC_RN: return IN(gbr);
    case SH4_LDC_RM_VBR: case SH4_LDCL_RM_INC_VBR: case SH4_STC_VBR_RN: case SH4_STCL_VBR_DEC_RN: return IN(vbr);
    case SH4_LDC_RM_SSR: case SH4_LDCL_RM_INC_SSR: case SH4_STC_SSR_RN: case SH4_STCL_SSR_DEC_RN: return IN(ssr);
    case SH4_LDC_RM_SPC: case SH4_LDCL_RM_INC_SPC: case SH4_STC_SPC_RN: case SH4_STCL_SPC_DEC_RN: return IN(spc);
    case SH4_LDC_RM_DBR: case SH4_LDCL_RM_INC_DBR: case SH4_STC_DBR_RN: case SH4_STCL_DBR_DEC_RN: return IN(dbr);
    case SH4_STC_SGR_RN: case SH4_STCL_SGR_DEC_RN: return IN(sgr);
    case SH4_LDC_RM_BANK: case SH4_LDCL_RM_INC_BANK: case SH4_STC_BANK_RN: case SH4_STCL_BANK_DEC_RN: return IN(rbank) + 4u * s->b;
    case SH4_LDS_RM_MACH: case SH4_LDSL_RM_INC_MACH: case SH4_STS_MACH_RN: case SH4_STSL_MACH_DEC_RN: return IN(mach);
    case SH4_LDS_RM_MACL: case SH4_LDSL_RM_INC_MACL: case SH4_STS_MACL_RN: case SH4_STSL_MACL_DEC_RN: return IN(macl);
    case SH4_LDS_RM_PR: case SH4_LDSL_RM_INC_PR: case SH4_STS_PR_RN: case SH4_STSL_PR_DEC_RN: return IN(pr);
    case SH4_LDS_RM_FPUL: case SH4_LDSL_RM_INC_FPUL: case SH4_STS_FPUL_RN: case SH4_STSL_FPUL_DEC_RN: return IN(fpul);
    default: return IN(fpscr);
    }
}

static void instruction(const kr_sh4 *s) {
    const unsigned n = s->n, m = s->m;
    const uint32_t small = extended(s->i, 8);
    const int near = is_near && n != 15 && m != 15;     /* The stack is in main memory. */
    d_has_t = 0;
    switch ((kr_sh4_kind)s->kind) {
    /* ---- moving things */
    case SH4_MOV_I_RN: m_put_number(R(n), small); break;
    case SH4_MOVW_LIT_RN: case SH4_MOVL_LIT_RN: literal_load(s); break;
    case SH4_MOVA_LIT_R0: m_put_number(R(0), kr_sh4_literal(s)); break;
    case SH4_MOV_RM_RN: m_get(A, R(m)); m_put(R(n), A); break;
    case SH4_MOVB_RM_AT_RN: m_get(A, R(n)); store_from(R(m), 1, 0); break;
    case SH4_MOVW_RM_AT_RN: m_get(A, R(n)); store_from(R(m), 2, 0); break;
    case SH4_MOVL_RM_AT_RN: m_get(A, R(n)); store_from(R(m), 4, near); break;
    case SH4_MOVB_AT_RM_RN: m_get(A, R(m)); load_to(R(n), 1, 0); break;
    case SH4_MOVW_AT_RM_RN: m_get(A, R(m)); load_to(R(n), 2, 0); break;
    case SH4_MOVL_AT_RM_RN: m_get(A, R(m)); load_to(R(n), 4, near); break;
    case SH4_MOVB_RM_DEC_RN: case SH4_MOVW_RM_DEC_RN: case SH4_MOVL_RM_DEC_RN: {
        unsigned bytes = s->kind == SH4_MOVB_RM_DEC_RN ? 1 : s->kind == SH4_MOVW_RM_DEC_RN ? 2 : 4;
        m_get(A, R(n));
        m_do_number(SUB, A, bytes);
        store_from(R(m), bytes, bytes == 4 && near);    /* the register as it was, even if it is the same one */
        m_put(R(n), A);
        break;
    }
    case SH4_MOVB_RM_INC_RN: case SH4_MOVW_RM_INC_RN: case SH4_MOVL_RM_INC_RN: {
        unsigned bytes = s->kind == SH4_MOVB_RM_INC_RN ? 1 : s->kind == SH4_MOVW_RM_INC_RN ? 2 : 4;
        m_get(A, R(m));
        read(bytes, 1, bytes == 4 && near);
        if (m != n) m_do_number_in(ADD, R(m), bytes);
        m_put(R(n), A);
        break;
    }
    case SH4_MOVB_R0_D4_RN: m_get(A, R(n)); m_do_number(ADD, A, s->d); store_from(R(0), 1, 0); break;
    case SH4_MOVW_R0_D4_RN: m_get(A, R(n)); m_do_number(ADD, A, s->d * 2u); store_from(R(0), 2, 0); break;
    case SH4_MOVL_RM_D4_RN: m_get(A, R(n)); m_do_number(ADD, A, s->d * 4u); store_from(R(m), 4, near); break;
    case SH4_MOVB_D4_RM_R0: m_get(A, R(m)); m_do_number(ADD, A, s->d); load_to(R(0), 1, 0); break;
    case SH4_MOVW_D4_RM_R0: m_get(A, R(m)); m_do_number(ADD, A, s->d * 2u); load_to(R(0), 2, 0); break;
    case SH4_MOVL_D4_RM_RN: m_get(A, R(m)); m_do_number(ADD, A, s->d * 4u); load_to(R(n), 4, near); break;
    case SH4_MOVB_RM_R0_RN: m_get(A, R(n)); m_do_from(ADD, A, R(0)); store_from(R(m), 1, 0); break;
    case SH4_MOVW_RM_R0_RN: m_get(A, R(n)); m_do_from(ADD, A, R(0)); store_from(R(m), 2, 0); break;
    case SH4_MOVL_RM_R0_RN: m_get(A, R(n)); m_do_from(ADD, A, R(0)); store_from(R(m), 4, near); break;
    case SH4_MOVB_R0_RM_RN: m_get(A, R(m)); m_do_from(ADD, A, R(0)); load_to(R(n), 1, 0); break;
    case SH4_MOVW_R0_RM_RN: m_get(A, R(m)); m_do_from(ADD, A, R(0)); load_to(R(n), 2, 0); break;
    case SH4_MOVL_R0_RM_RN: m_get(A, R(m)); m_do_from(ADD, A, R(0)); load_to(R(n), 4, near); break;
    case SH4_MOVB_R0_D8_GBR: m_get(A, IN(gbr)); m_do_number(ADD, A, s->d); store_from(R(0), 1, 0); break;
    case SH4_MOVW_R0_D8_GBR: m_get(A, IN(gbr)); m_do_number(ADD, A, s->d * 2u); store_from(R(0), 2, 0); break;
    case SH4_MOVL_R0_D8_GBR: m_get(A, IN(gbr)); m_do_number(ADD, A, s->d * 4u); store_from(R(0), 4, 0); break;
    case SH4_MOVB_D8_GBR_R0: m_get(A, IN(gbr)); m_do_number(ADD, A, s->d); load_to(R(0), 1, 0); break;
    case SH4_MOVW_D8_GBR_R0: m_get(A, IN(gbr)); m_do_number(ADD, A, s->d * 2u); load_to(R(0), 2, 0); break;
    case SH4_MOVL_D8_GBR_R0: m_get(A, IN(gbr)); m_do_number(ADD, A, s->d * 4u); load_to(R(0), 4, 0); break;
    case SH4_MOVCAL_R0_AT_RN: m_get(A, R(n)); store_from(R(0), 4, near); break;
    case SH4_MOVT_RN: m_get(A, IN(t)); m_put(R(n), A); break;
    case SH4_SWAPW_RM_RN: m_get(A, R(m)); m_shift(ROUND_LEFT, A, 16); m_put(R(n), A); break;
    /* ---- arithmetic */
    case SH4_ADD_RM_RN: m_get(A, R(m)); m_do_in(ADD, R(n), A); break;
    case SH4_ADD_I_RN: m_do_number_in(ADD, R(n), small); break;
    case SH4_SUB_RM_RN: m_get(A, R(m)); m_do_in(SUB, R(n), A); break;
    case SH4_NEG_RM_RN: m_get(A, R(m)); m_negate(A); m_put(R(n), A); break;
    case SH4_CMPEQ_I_R0: compare_with(0, IS_SAME, small); break;
    case SH4_CMPEQ_RM_RN: compare_registers(s, IS_SAME); break;
    case SH4_CMPHS_RM_RN: compare_registers(s, IS_NOT_BELOW); break;
    case SH4_CMPGE_RM_RN: compare_registers(s, IS_AT_LEAST); break;
    case SH4_CMPHI_RM_RN: compare_registers(s, IS_ABOVE); break;
    case SH4_CMPGT_RM_RN: compare_registers(s, IS_MORE); break;
    case SH4_CMPPZ_RN: compare_with(n, IS_AT_LEAST, 0); break;
    case SH4_CMPPL_RN: compare_with(n, IS_MORE, 0); break;
    case SH4_DIV1_RM_RN: m_call_c_with(C_DIV1, m, n); break;
    case SH4_DMULS_RM_RN: case SH4_DMULU_RM_RN:
        m_get(A, R(n));
        m_get(C, R(m));
        m_multiply_long(s->kind == SH4_DMULS_RM_RN, IN(mach), IN(macl));
        break;
    case SH4_DT_RN: m_get(A, R(n)); m_do_number(SUB, A, 1); m_put(R(n), A); m_compare_number(IN(t), IS_SAME, A, 0); d_has_t = 1; break;
    case SH4_EXTSB_RM_RN: m_get_part(A, R(m), 1, 1); m_put(R(n), A); break;
    case SH4_EXTSW_RM_RN: m_get_part(A, R(m), 2, 1); m_put(R(n), A); break;
    case SH4_EXTUB_RM_RN: m_get_part(A, R(m), 1, 0); m_put(R(n), A); break;
    case SH4_EXTUW_RM_RN: m_get_part(A, R(m), 2, 0); m_put(R(n), A); break;
    case SH4_MULL_RM_RN: m_get(A, R(n)); m_get(C, R(m)); m_multiply(A, C); m_put(IN(macl), A); break;
    case SH4_MULSW_RM_RN: case SH4_MULUW_RM_RN:
        m_get_part(A, R(n), 2, s->kind == SH4_MULSW_RM_RN);
        m_get_part(C, R(m), 2, s->kind == SH4_MULSW_RM_RN);
        m_multiply(A, C);
        m_put(IN(macl), A);
        break;
    /* ---- logic */
    case SH4_AND_RM_RN: m_get(A, R(m)); m_do_in(AND, R(n), A); break;
    case SH4_OR_RM_RN: m_get(A, R(m)); m_do_in(OR, R(n), A); break;
    case SH4_XOR_RM_RN: m_get(A, R(m)); m_do_in(XOR, R(n), A); break;
    case SH4_AND_I_R0: m_do_number_in(AND, R(0), s->i); break;
    case SH4_OR_I_R0: m_do_number_in(OR, R(0), s->i); break;
    case SH4_XOR_I_R0: m_do_number_in(XOR, R(0), s->i); break;
    case SH4_NOT_RM_RN: m_get(A, R(m)); m_invert(A); m_put(R(n), A); break;
    case SH4_TST_RM_RN:
        if (m == n) {
            compare_with(n, IS_SAME, 0);
            break;
        }
        m_get(A, R(n));
        m_get(C, R(m));
        m_test(IN(t), A, C);
        d_has_t = 1;
        break;
    case SH4_TST_I_R0: m_get(A, R(0)); m_do_number(AND, A, s->i); m_compare_number(IN(t), IS_SAME, A, 0); d_has_t = 1; break;
    /* ---- shifts */
    case SH4_ROTL_RN: m_get(A, R(n)); m_shift(ROUND_LEFT, A, 1); m_put(R(n), A); m_do_number(AND, A, 1); m_put(IN(t), A); break;
    case SH4_ROTR_RN: m_get(A, R(n)); m_shift(ROUND_RIGHT, A, 1); m_put(R(n), A); m_shift(RIGHT, A, 31); m_put(IN(t), A); break;
    case SH4_ROTCL_RN:
        m_get(A, R(n));
        m_copy(C, A);
        m_shift(LEFT, A, 1);
        m_do_from(OR, A, IN(t));
        m_put(R(n), A);
        m_shift(RIGHT, C, 31);
        m_put(IN(t), C);
        break;
    case SH4_ROTCR_RN:
        m_get(A, R(n));
        m_get(C, IN(t));
        m_copy(D, A);
        m_shift(RIGHT, A, 1);
        m_shift(LEFT, C, 31);
        m_do(OR, A, C);
        m_put(R(n), A);
        m_do_number(AND, D, 1);
        m_put(IN(t), D);
        break;
    case SH4_SHAD_RM_RN: case SH4_SHLD_RM_RN:
        m_get(A, R(n));
        m_get(C, R(m));
        m_shift_by(s->kind == SH4_SHAD_RM_RN);
        m_put(R(n), A);
        break;
    case SH4_SHAL_RN: case SH4_SHLL_RN:
        m_get(A, R(n));
        m_copy(C, A);
        m_shift(LEFT, A, 1);
        m_put(R(n), A);
        m_shift(RIGHT, C, 31);
        m_put(IN(t), C);
        break;
    case SH4_SHAR_RN: case SH4_SHLR_RN:
        m_get(A, R(n));
        m_copy(C, A);
        m_shift(s->kind == SH4_SHAR_RN ? RIGHT_SIGNED : RIGHT, A, 1);
        m_put(R(n), A);
        m_do_number(AND, C, 1);
        m_put(IN(t), C);
        break;
    case SH4_SHLL2_RN: m_shift_in(LEFT, R(n), 2); break;
    case SH4_SHLR2_RN: m_shift_in(RIGHT, R(n), 2); break;
    case SH4_SHLL8_RN: m_shift_in(LEFT, R(n), 8); break;
    case SH4_SHLR8_RN: m_shift_in(RIGHT, R(n), 8); break;
    case SH4_SHLL16_RN: m_shift_in(LEFT, R(n), 16); break;
    case SH4_SHLR16_RN: m_shift_in(RIGHT, R(n), 16); break;
    /* ---- the system */
    case SH4_NOP: case SH4_LDTLB: case SH4_OCBI_RN: case SH4_OCBP_RN: case SH4_OCBWB_RN: break;
    case SH4_CLRMAC: m_put_number(IN(mach), 0); m_put_number(IN(macl), 0); break;
    case SH4_CLRS: m_put_number(IN(s), 0); break;
    case SH4_SETS: m_put_number(IN(s), 1); break;
    case SH4_CLRT: m_put_number(IN(t), 0); break;
    case SH4_SETT: m_put_number(IN(t), 1); break;
    case SH4_SLEEP: m_call_c_with(C_SLEEP, s->at + 2u, 0); m_if_in(IN(resume), IS_OTHER, 0, leave); break;
    case SH4_TRAPA_I: m_call_c_with(C_TRAPA, s->i, s->at); break;
    case SH4_PREF_RN: m_get(A, R(n)); m_number(C, s->at); m_call_c(C_PREF, A, C); break;
    case SH4_LDC_RM_GBR: case SH4_LDC_RM_VBR: case SH4_LDC_RM_SSR: case SH4_LDC_RM_SPC: case SH4_LDC_RM_DBR: case SH4_LDC_RM_BANK:
    case SH4_LDS_RM_MACH: case SH4_LDS_RM_MACL: case SH4_LDS_RM_PR: case SH4_LDS_RM_FPUL:
        m_get(A, R(m));
        m_put(other_register(s), A);
        break;
    case SH4_LDS_RM_FPSCR: m_get(A, R(m)); m_call_c(C_SET_FPSCR, A, NO_REG); break;
    case SH4_LDCL_RM_INC_GBR: case SH4_LDCL_RM_INC_VBR: case SH4_LDCL_RM_INC_SSR: case SH4_LDCL_RM_INC_SPC: case SH4_LDCL_RM_INC_DBR:
    case SH4_LDCL_RM_INC_BANK: case SH4_LDSL_RM_INC_MACH: case SH4_LDSL_RM_INC_MACL: case SH4_LDSL_RM_INC_PR: case SH4_LDSL_RM_INC_FPUL:
        m_get(A, R(m));
        read(4, 0, near);
        m_do_number_in(ADD, R(m), 4);
        m_put(other_register(s), A);
        break;
    case SH4_STC_GBR_RN: case SH4_STC_VBR_RN: case SH4_STC_SSR_RN: case SH4_STC_SPC_RN: case SH4_STC_SGR_RN: case SH4_STC_DBR_RN:
    case SH4_STC_BANK_RN: case SH4_STS_MACH_RN: case SH4_STS_MACL_RN: case SH4_STS_PR_RN: case SH4_STS_FPSCR_RN: case SH4_STS_FPUL_RN:
        m_get(A, other_register(s));
        m_put(R(n), A);
        break;
    case SH4_STCL_GBR_DEC_RN: case SH4_STCL_VBR_DEC_RN: case SH4_STCL_SSR_DEC_RN: case SH4_STCL_SPC_DEC_RN: case SH4_STCL_SGR_DEC_RN:
    case SH4_STCL_DBR_DEC_RN: case SH4_STCL_BANK_DEC_RN: case SH4_STSL_MACH_DEC_RN: case SH4_STSL_MACL_DEC_RN: case SH4_STSL_PR_DEC_RN:
    case SH4_STSL_FPSCR_DEC_RN: case SH4_STSL_FPUL_DEC_RN:
        m_get(A, R(n));
        m_do_number(SUB, A, 4);
        store_from(other_register(s), 4, near);
        m_put(R(n), A);
        break;
    /* ---- floats */
    case SH4_FMOV_XM_XN: {
        struct later *l = put_later(COPY_PAIR, n, m);
        m_if_bits(IN(fpscr), KR_FPSCR_SZ, 1, l->here);
        m_get(A, F(m));
        m_put(F(n), A);
        and_back(l);
        break;
    }
    case SH4_FMOV_AT_RM_XN: case SH4_FMOV_RM_INC_XN: case SH4_FMOV_R0_RM_XN: float_move(s, is_near && m != 15); break;
    case SH4_FMOV_XM_AT_RN: case SH4_FMOV_XM_DEC_RN: case SH4_FMOV_XM_R0_RN: float_move(s, is_near && n != 15); break;
    case SH4_FLDI0_FN: m_put_number(F(n), 0); break;
    case SH4_FLDI1_FN: m_put_number(F(n), 0x3F800000u); break;
    case SH4_FLDS_FM_FPUL: m_get(A, F(m)); m_put(IN(fpul), A); break;
    case SH4_FSTS_FPUL_FN: m_get(A, IN(fpul)); m_put(F(n), A); break;
    case SH4_FABS_FN: m_do_number_in(AND, F(n), 0x7FFFFFFFu); break;
    case SH4_FNEG_FN: m_do_number_in(XOR, F(n), 0x80000000u); break;
    case SH4_FADD_FM_FN: case SH4_FSUB_FM_FN: case SH4_FMUL_FM_FN: case SH4_FDIV_FM_FN: {
        struct later *l = unless_double(s);
        m_float(s->kind == SH4_FADD_FM_FN ? F_ADD : s->kind == SH4_FSUB_FM_FN ? F_SUB : s->kind == SH4_FMUL_FM_FN ? F_MUL : F_DIV, F(n), F(m));
        and_back(l);
        break;
    }
    case SH4_FCMPEQ_FM_FN: case SH4_FCMPGT_FM_FN: {
        struct later *l = unless_double(s);
        m_float_compare(IN(t), s->kind == SH4_FCMPGT_FM_FN, F(n), F(m));
        and_back(l);
        break;
    }
    case SH4_FMAC_FR0_FM_FN: m_float_mac(F(n), F(0), F(m)); break;
    case SH4_FSQRT_FN: {
        struct later *l = unless_double(s);
        m_float_root(F(n), 0);
        and_back(l);
        break;
    }
    case SH4_FSRRA_FN: m_float_root(F(n), 1); break;
    case SH4_FLOAT_FPUL_FN: {
        struct later *l = unless_double(s);
        m_float_from(F(n), IN(fpul));
        and_back(l);
        break;
    }
    case SH4_FTRC_FM_FPUL: {
        struct later *l = unless_double(s);
        m_float_to(IN(fpul), F(m), l->here);            /* and for what does not fit */
        and_back(l);
        break;
    }
    case SH4_FIPR_FVM_FVN: m_call_c_with(C_FIPR, m * 4u, n * 4u); break;
    case SH4_FTRV_XMTRX_FVN: m_call_c_with(C_FTRV, n * 4u, 0); break;
    case SH4_FSCA_FPUL_DN: m_call_c_with(C_FSCA, n, 0); break;
    case SH4_FSCHG: m_do_number_in(XOR, IN(fpscr), KR_FPSCR_SZ); break;
    default: step(s); break;
    }
}

/* ---- behind the function ---- */

static void do_later(void) {
    for (uint32_t i = 0; i < later_count && !failed; i++) {     /* Some of these put others there. */
        struct later l = later[i];
        m_place(l.here);
        d_has_t = 0;
        switch (l.kind) {
        case EVENT:
            m_call_c_with(C_EVENT, l.x, 0);
            m_if_in(IN(resume), IS_OTHER, 0, leave);
            break;
        case READ: m_read_slow(l.bytes, l.with_sign, l.near); break;
        case WRITE: m_write_slow(l.bytes, l.near); break;
        case STEP: m_call_c_with(C_STEP, l.x, l.y); break;
        case ANY_CALL: m_call_c(C_CALL, KEPT, NO_REG); break;
        case LOAD_PAIR: case STORE_PAIR: move_pair(&l); break;
        case COPY_PAIR:
            m_get(A, PAIR(l.y));
            m_get(C, PAIR(l.y) + 4u);
            m_put(PAIR(l.x), A);
            m_put(PAIR(l.x) + 4u, C);
            break;
        case GO_TO: go_to(l.x, l.y, 1); continue;
        case ENTER_AGAIN:
            m_get(A, IN(resume));
            m_put_number(IN(resume), 0);
            for (uint32_t k = 0; k < function->count; k++)
                if (marks[k] & GOES_ON) m_if(A, IS_SAME, program.instructions[function->first + k], labels[k]);
            m_number(C, function->entry);
            m_call_c(C_BAD_JUMP, C, A);
            m_leave();
            continue;
        }
        m_jump(l.back);
    }
}

/* ---- one function ---- */

static void mark(uint32_t at, uint8_t what) { if (is_here(at)) marks[place_in_function(at)] |= what; }
static void edge(uint32_t from, uint32_t to) { mark(to, (uint8_t)(HAS_LABEL | (to <= from ? GOES_ON : 0))); }

static void look_over(void) {
    const uint32_t *of = &program.instructions[function->first];
    ensure(&marks, function->count, &marks_room, sizeof *marks);
    labels = failed ? NULL : realloc(labels, marks_room * sizeof *labels);
    if (failed || !labels) {
        failed = 1;
        return;
    }
    memset(marks, 0, function->count);
    is_near = 0;
    mark(function->entry, HAS_LABEL);
    for (uint32_t i = 0; i < function->count; i++) {
        kr_sh4 s = kr_sh4_at(&program, of[i]);
        uint32_t to;
        if (s.kind == SH4_PREF_RN) is_near = 1;
        if (s.kind == SH4_MOVL_LIT_RN && kr_sh4_inside(&program, kr_sh4_literal(&s), 4) &&
            kr_sh4_word(&program, kr_sh4_literal(&s), 4) >> 26 == 0x7C000000u >> 26) is_near = 1;
        if (s.flags & KR_SH4_DELAY) mark(of[i] + 2u, IS_SLOT);
        const kr_sh4_table *t = kr_sh4_table_of(&program, function, of[i]);
        if (s.flags & KR_SH4_CALL) {
            mark(of[i] + 4u, HAS_LABEL | GOES_ON | IS_BACK);
        } else if (s.kind == SH4_SLEEP) {
            mark(of[i] + 2u, HAS_LABEL | GOES_ON);
        } else if (kr_sh4_has_target(&s)) {
            edge(of[i], kr_sh4_target(&s));
        } else if (t) {
            for (uint32_t k = 0; k < t->count; k++) edge(of[i], program.targets[t->first + k]);
        } else if (s.kind == SH4_JMP_RN && kr_sh4_known(&program, function, of[i], s.n, &to)) {
            edge(of[i], kr_sh4_canonical(&program, to));
        }
    }
    /* If something goes to the slot of a branch, that stands there a second time, and what comes after the branch goes around it. */
    for (uint32_t i = 0; i < function->count; i++)
        if ((marks[i] & (HAS_LABEL | IS_SLOT)) == (HAS_LABEL | IS_SLOT)) mark(of[i] + 2u, HAS_LABEL);
    for (uint32_t i = 0; i < function->count; i++) labels[i] = marks[i] & HAS_LABEL ? m_new_label() : 0;
}

static void enter(m_label l, int goes_on) {
    m_begin_function(l);
    if (goes_on) {
        struct later *again = put_later(ENTER_AGAIN, 0, 0);
        m_if_in(IN(resume), IS_OTHER, 0, again->here);
    }
#ifdef KR_TRACE
    m_call_c_with(C_ENTERED, function->entry, 0);
#endif
    spend(KR_CYCLES_PER_CALL, function->entry);
}

static void translate(uint32_t which) {
    function = &program.functions[which];
    const uint32_t *of = &program.instructions[function->first];
    for (uint32_t i = 0; i < function->count; i++) numbered[(of[i] - program.base) / 2u] = i + 1u;
    later_count = 0;
    leave = m_new_label();
    lost = m_new_label();
    look_over();
    int goes_on = 0;
    for (uint32_t i = 0; i < function->count && !failed; i++) {
        if (!(marks[i] & GOES_ON)) continue;
        goes_on = 1;
        ensure(&resumptions.of, resumptions.count + 1u, &resumptions.room, sizeof *resumptions.of);
        if (!failed) resumptions.of[resumptions.count++] = (resumption){of[i], which};
    }
    if (failed) return;
    enter(inner[which], goes_on);
    if (!is_here(function->entry)) {
        m_call_c_with(C_FELL_OFF, function->entry, 0);
        m_leave();
    } else if (of[0] != function->entry) {              /* It may have parts before that. */
        m_jump(label_at(function->entry));
    }
    d_has_t = 0;
    for (uint32_t i = 0; i < function->count; i++) {
        kr_sh4 s = kr_sh4_at(&program, of[i]);
        if (marks[i] & IS_SLOT && !(marks[i] & HAS_LABEL)) continue;    /* It has been done with its branch. */
        if (marks[i] & HAS_LABEL) {
            m_place(labels[i]);
            d_has_t = 0;
        }
#ifdef KR_TRACE
        if (marks[i] & IS_BACK) {
            m_call_c_with(C_BACK, function->entry, 0);
            d_has_t = 0;
        }
#endif
        if (!s.kind) {
            m_call_c_with(C_FELL_OFF, of[i], 0);
            m_leave();
            continue;
        }
        if (s.flags & KR_SH4_BRANCH) branch(&s);
        else instruction(&s);
        if (s.flags & KR_SH4_BRANCH) d_has_t = 0;
        if (s.kind == SH4_BRA || s.kind == SH4_RTS || s.kind == SH4_RTE || s.kind == SH4_JMP_RN || s.kind == SH4_BRAF_RN) continue;
        uint32_t next = of[i] + (s.flags & KR_SH4_DELAY ? 4u : 2u);
        if (is_here(next)) {
            if (s.flags & KR_SH4_DELAY && is_here(of[i] + 2u) && marks[i + 1u] & HAS_LABEL) m_jump(label_at(next));
        } else if (kr_sh4_function_at(&program, next)) {
            go_on_in(next);
        } else {
            m_call_c_with(C_FELL_OFF, next, 0);
            m_leave();
        }
    }
    do_later();
    m_place(lost);
    m_get(A, IN(pr));
    m_put(IN(resume), A);
    m_place(leave);
    m_leave();
    for (uint32_t i = 0; i < function->count; i++) numbered[(of[i] - program.base) / 2u] = 0;
}

/* ---- all of it ---- */

const kr_fn_entry *kr_fn_table, *kr_continuation_table;
uint32_t kr_fn_count, kr_continuation_count;
static kr_fn *own;                                      /* of each function, also of those that are replaced */
static const char *error;
const char *kr_translate_error(void) { return error ? error : "nothing is wrong"; }

static int by_address(const void *a, const void *b) {
    uint32_t x = ((const kr_fn_entry *)a)->addr, y = ((const kr_fn_entry *)b)->addr;
    return x < y ? -1 : x > y;
}
static int by_place(const void *a, const void *b) {     /* If several functions share code, the first of them is meant. */
    const resumption *x = a, *y = b;
    if (x->at != y->at) return x->at < y->at ? -1 : 1;
    return x->l < y->l ? -1 : x->l > y->l;
}

static int make(const kr_fn_entry *replaced, uint32_t replaced_count, size_t **entries) {
    uint32_t count = program.function_count;
    kr_fn_entry *others = calloc(replaced_count + 1u, sizeof *others);
    inner = calloc(count + 1u, sizeof *inner);
    numbered = calloc(program.bytes / 2u + 1u, sizeof *numbered);
    instead = calloc(replaced_count + 1u, sizeof *instead);
    *entries = calloc(count + 1u, sizeof **entries);
    if (!others || !inner || !numbered || !instead || !*entries) {
        free(others);
        return 0;
    }
    m_begin();
    memcpy(others, replaced, replaced_count * sizeof *others);
    qsort(others, replaced_count, sizeof *others, by_address);
    for (instead_count = 0; instead_count < replaced_count; instead_count++) {
        instead[instead_count].at = others[instead_count].addr;
        instead[instead_count].native = m_native(others[instead_count].fn);
    }
    free(others);
    for (uint32_t i = 0; i < count; i++) inner[i] = m_new_label();
    for (uint32_t i = 0; i < count && !failed; i++) translate(i);
    for (uint32_t i = 0; i < count; i++) (*entries)[i] = m_entry_for_c(inner[i]);
    return !failed;
}

static int make_tables(const uint8_t *at, const size_t *entries, const kr_fn_entry *replaced, uint32_t replaced_count) {
    uint32_t count = program.function_count, places = 0;
    kr_fn_entry *functions = calloc(count + 1u, sizeof *functions), *others = calloc(resumptions.count + 1u, sizeof *others);
    own = calloc(count + 1u, sizeof *own);
    if (!functions || !others || !own) return 0;
    for (uint32_t i = 0; i < count; i++) {
        own[i] = (kr_fn)(uintptr_t)(at + entries[i]);
        functions[i] = (kr_fn_entry){program.functions[i].entry, own[i]};
        for (uint32_t k = 0; k < replaced_count; k++)
            if (replaced[k].addr == functions[i].addr) functions[i].fn = replaced[k].fn;
    }
    qsort(resumptions.of, resumptions.count, sizeof *resumptions.of, by_place);
    for (uint32_t i = 0; i < resumptions.count; i++)
        if (!places || others[places - 1u].addr != resumptions.of[i].at)
            others[places++] = (kr_fn_entry){resumptions.of[i].at, own[resumptions.of[i].l]};
    kr_fn_table = functions;
    kr_fn_count = count;
    kr_continuation_table = others;
    kr_continuation_count = places;
    return 1;
}

int kr_translate(const uint8_t *data, uint32_t bytes, uint32_t base, const kr_fn_entry *replaced, uint32_t replaced_count) {
    size_t *entries = NULL, size = 0;
    const void *code = NULL;
    uint8_t *at = NULL;
    failed = 0;
    error = "there is not enough memory";
    if (!kr_sh4_discover(&program, data, bytes, base)) return 0;
    if (make(replaced, replaced_count, &entries)) code = m_finish(&size);
    if (m_why()) error = m_why();
    if (code && !(at = kr_made_executable(code, size))) error = "this system does not let a program make code";
    int is_done = at && make_tables(at, entries, replaced, replaced_count);
    m_forget();
    free(entries);
    free(inner);
    free(numbered);
    free(instead);
    free(marks);
    free(labels);
    free(later);
    free(resumptions.of);
    inner = numbered = labels = NULL;
    instead = NULL;
    marks = NULL;
    later = NULL;
    resumptions.of = NULL;
    marks_room = later_room = resumptions.room = resumptions.count = 0;
    kr_sh4_forget(&program);
    if (is_done) error = NULL;
    return is_done;
}

void kr_translated(kr_ctx *c, uint32_t address) {
    uint32_t low = 0, high = kr_fn_count;
    while (low < high) {
        uint32_t middle = (low + high) / 2u;
        if (kr_fn_table[middle].addr < address) low = middle + 1u;
        else high = middle;
    }
    if (low < kr_fn_count && kr_fn_table[low].addr == address) own[low](c);
    else kr_bad_jump(c, address, 0);
}
