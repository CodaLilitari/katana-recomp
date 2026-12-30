/* katana-recomp: SH-4 instructions, and the functions of an executable. kr_sh4.h says what this is for, and recomp/sh4/analysis.py
 * more about how functions are found: from an entry along all branches, from there through calls whose target can be worked out,
 * then by addresses that stand somewhere in the data, and last by what looks like a beginning in the gaps.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_sh4.h"

#include <stdlib.h>
#include <string.h>

/* ---- instructions ------------------------------------------------------------------------------------------ */

enum {
    BRANCH = KR_SH4_BRANCH | KR_SH4_NODELAY, DELAY = KR_SH4_DELAY, COND = KR_SH4_COND, CALL = KR_SH4_CALL, PCREL = KR_SH4_PCREL,
    TRAP = KR_SH4_TRAP, NODELAY = KR_SH4_NODELAY, TO_SR = KR_SH4_TO_SR,
    WN = KR_SH4_WRITES_N, W0 = KR_SH4_WRITES_0, MN = KR_SH4_MOVES_N, MM = KR_SH4_MOVES_M
};
struct field { uint8_t shift, bits; };
static struct { const char *name, *pattern; uint16_t flags, mask, value; struct field n, m, b, i, d; } kinds[KR_SH4_KINDS] = {
    [KR_SH4_NONE] = {.name = "none"},
#define X(name_, pattern_, flags_) [SH4_##name_] = {.name = #name_, .pattern = pattern_, .flags = (flags_)},
    KR_SH4_INSTRUCTIONS(X)
#undef X
};
static uint8_t kind_of[65536];                          /* by the instruction's 16 bits */

static void read_pattern(unsigned kind) {
    for (unsigned at = 0; at < 16; at++) {
        char letter = kinds[kind].pattern[at];
        unsigned bit = 15u - at;
        if (letter == '0' || letter == '1') {
            kinds[kind].mask |= (uint16_t)(1u << bit);
            kinds[kind].value |= (uint16_t)((unsigned)(letter - '0') << bit);
            continue;
        }
        struct field *f = letter == 'n' ? &kinds[kind].n : letter == 'm' ? &kinds[kind].m : letter == 'b' ? &kinds[kind].b
                        : letter == 'i' ? &kinds[kind].i : &kinds[kind].d;
        f->shift = (uint8_t)bit;
        f->bits++;
    }
}

/* A pattern with more fixed bits is what an instruction means if two of them fit. */
static void prepare(void) {
    static int is_ready;
    if (is_ready) return;
    is_ready = 1;
    for (unsigned kind = 1; kind < KR_SH4_KINDS; kind++) read_pattern(kind);
    for (int fixed = 16; fixed >= 0; fixed--) {
        for (unsigned kind = 1; kind < KR_SH4_KINDS; kind++) {
            uint16_t free_bits = (uint16_t)~kinds[kind].mask;
            int is = 16;
            for (unsigned bit = 0; bit < 16; bit++) is -= free_bits >> bit & 1;
            if (is != fixed) continue;
            uint16_t some = 0;
            do {                                        /* all that the free bits can be */
                uint8_t *k = &kind_of[kinds[kind].value | some];
                if (!*k) *k = (uint8_t)kind;
                some = (uint16_t)((some - free_bits) & free_bits);
            } while (some);
        }
    }
}

static unsigned of_word(uint16_t word, struct field f) { return word >> f.shift & ((1u << f.bits) - 1u); }

kr_sh4 kr_sh4_decode(uint32_t at, uint16_t word) {
    prepare();
    unsigned kind = kind_of[word];
    kr_sh4 s = {.at = at, .kind = (uint16_t)kind, .flags = kinds[kind].flags};
    if (!kind) return s;
    s.n = (uint8_t)(of_word(word, kinds[kind].n) << (kinds[kind].n.bits == 3));     /* a pair of floats, by the first of them */
    s.m = (uint8_t)(of_word(word, kinds[kind].m) << (kinds[kind].m.bits == 3));
    s.b = (uint8_t)of_word(word, kinds[kind].b);
    s.i = (uint8_t)of_word(word, kinds[kind].i);
    s.d = (uint16_t)of_word(word, kinds[kind].d);
    return s;
}

const char *kr_sh4_name(unsigned kind) { return kind < KR_SH4_KINDS ? kinds[kind].name : "?"; }

static int32_t with_sign(uint32_t v, unsigned bits) { return (int32_t)(v << (32u - bits)) >> (32u - bits); }

int kr_sh4_has_target(const kr_sh4 *s) {
    return s->kind == SH4_BRA || s->kind == SH4_BSR || s->kind == SH4_BT || s->kind == SH4_BF || s->kind == SH4_BTS || s->kind == SH4_BFS;
}
uint32_t kr_sh4_target(const kr_sh4 *s) {
    return s->at + 4u + (uint32_t)with_sign(s->d, s->kind == SH4_BRA || s->kind == SH4_BSR ? 12 : 8) * 2u;
}
uint32_t kr_sh4_literal(const kr_sh4 *s) {
    return s->kind == SH4_MOVW_LIT_RN ? s->at + 4u + s->d * 2u : (s->at & ~3u) + 4u + s->d * 4u;
}

int kr_sh4_writes(const kr_sh4 *s, unsigned reg) {
    return (s->flags & (WN | MN) && s->n == reg) || (s->flags & MM && s->m == reg) || (s->flags & W0 && reg == 0);
}

/* ---- the executable --------------------------------------------------------------------------------------- */

uint32_t kr_sh4_canonical(const kr_sh4_program *p, uint32_t at) {
    int is_ram = at < 0xE0000000u && (at & 0x1C000000u) == 0x0C000000u && (p->base & 0x1C000000u) == 0x0C000000u;
    return is_ram ? (p->base & 0xE0000000u) | (at & 0x1FFFFFFFu) : at;
}

uint32_t kr_sh4_word(const kr_sh4_program *p, uint32_t at, unsigned size) {
    const uint8_t *b = p->data + (at - p->base);
    uint32_t v = 0;
    for (unsigned i = 0; i < size; i++) v |= (uint32_t)b[i] << (8 * i);
    return v;
}

kr_sh4 kr_sh4_at(const kr_sh4_program *p, uint32_t at) {
    if (at & 1u || !kr_sh4_inside(p, at, 2)) return (kr_sh4){.at = at};
    return kr_sh4_decode(at, (uint16_t)kr_sh4_word(p, at, 2));
}

/* Lists that grow */
#define LIST(type) struct { type *of; uint32_t count, room; }
#define ADD(list, ...) do { \
    if ((list)->count == (list)->room) { \
        uint32_t more = (list)->room ? 2u * (list)->room : 64u; \
        void *grown = realloc((list)->of, more * sizeof *(list)->of); \
        if (!grown) { w->failed = 1; break; } \
        (list)->of = grown; \
        (list)->room = more; \
    } \
    (list)->of[(list)->count++] = __VA_ARGS__; \
} while (0)

typedef LIST(uint32_t) addresses;
struct literal { uint32_t at, size; };

/* Where a function is still to be followed, and what came before: the last nine instructions, and up to 40 before those for finding
 * how long a table is */
enum { CLOSE = 9, FAR = 40, FAR_ENOUGH = 48 };
struct lead { uint32_t start; uint8_t close, far; uint32_t before[CLOSE], earlier[FAR]; };

enum { FROM_ENTRY, FROM_CALL, FROM_JUMP, FROM_VECTOR, FROM_POINTER, FROM_GAP };     /* The last two are guesses. */
struct found { uint32_t at; uint8_t how; };

typedef struct {
    kr_sh4_program *p;
    int failed;                                         /* there is not enough memory */

    /* What is known of each byte: an instruction begins there; or some data, and how long that is */
    uint8_t *code, *data, *rejected;
    uint32_t *function;                                 /* 1 and the number of the function that begins there */
    LIST(kr_sh4_function) functions;                    /* in the order in which they were found */
    addresses instructions, targets;
    LIST(struct literal) literals;
    LIST(kr_sh4_table) tables;
    LIST(struct found) pending;
    addresses vectors;

    /* Of the function that is being followed. turn is another number for each. */
    uint32_t turn, *has, *started, *marked;             /* an instruction of it; followed from here; data by its own account, */
    uint8_t *mark;                                      /* and how long */
    uint32_t entry;
    int is_bad;
    addresses path;
    LIST(struct lead) leads;
    LIST(struct found) calls;
} finder;

static uint32_t place(const finder *w, uint32_t at) { return at - w->p->base; }
static int inside(const finder *w, uint32_t at, uint32_t size) { return kr_sh4_inside(w->p, at, size); }
static kr_sh4 at_path(const finder *w, uint32_t i) { return kr_sh4_at(w->p, w->path.of[i]); }

static int in_data(const finder *w, uint32_t at) {
    return (inside(w, at, 1) && w->data[place(w, at)]) || (inside(w, at - 2u, 1) && w->data[place(w, at - 2u)] == 4);
}
static unsigned own_mark(const finder *w, uint32_t at) {
    return inside(w, at, 1) && w->marked[place(w, at)] == w->turn ? w->mark[place(w, at)] : 0;
}
static int is_data(const finder *w, uint32_t at) { return in_data(w, at) || own_mark(w, at) || own_mark(w, at - 2u) == 4; }
static void mark_data(finder *w, uint32_t at, unsigned size) {
    w->marked[place(w, at)] = w->turn;
    w->mark[place(w, at)] = (uint8_t)size;
}
static int in_code(const finder *w, uint32_t at) { return inside(w, at, 1) && w->code[place(w, at)]; }

/* ---- what registers hold ----
 * Along a list of instructions that run one after the other: literals, small numbers, and what simple instructions make of them */

struct values { uint32_t of[16]; uint16_t known; };

static void go_over(const kr_sh4_program *p, const kr_sh4 *s, struct values *v) {
    int has = v->known >> s->n & 1, both = has && (v->known >> s->m & 1), is_known = 0;
    unsigned to = s->n;
    uint32_t value = 0, small = (uint32_t)with_sign(s->i, 8);
    switch (s->kind) {
    case SH4_MOVA_LIT_R0: to = 0, value = kr_sh4_literal(s), is_known = 1; break;
    case SH4_MOVL_LIT_RN: case SH4_MOVW_LIT_RN: {
        unsigned size = kr_sh4_literal_size(s);
        if (!kr_sh4_inside(p, kr_sh4_literal(s), size)) break;
        value = kr_sh4_word(p, kr_sh4_literal(s), size), is_known = 1;
        if (size == 2) value = (uint32_t)with_sign(value, 16);
        break;
    }
    case SH4_MOV_I_RN: value = small, is_known = 1; break;
    case SH4_MOV_RM_RN: value = v->of[s->m], is_known = v->known >> s->m & 1; break;
    case SH4_OR_RM_RN: value = v->of[s->n] | v->of[s->m], is_known = both; break;
    case SH4_AND_RM_RN: value = v->of[s->n] & v->of[s->m], is_known = both; break;
    case SH4_XOR_RM_RN: value = v->of[s->n] ^ v->of[s->m], is_known = both; break;
    case SH4_ADD_RM_RN: value = v->of[s->n] + v->of[s->m], is_known = both; break;
    case SH4_ADD_I_RN: value = v->of[s->n] + small, is_known = has; break;
    case SH4_OR_I_R0: to = 0, value = v->of[0] | s->i, is_known = v->known & 1; break;
    case SH4_AND_I_R0: to = 0, value = v->of[0] & s->i, is_known = v->known & 1; break;
    case SH4_XOR_I_R0: to = 0, value = v->of[0] ^ s->i, is_known = v->known & 1; break;
    default:
        for (unsigned r = 0; r < 16; r++)
            if (kr_sh4_writes(s, r)) v->known &= (uint16_t)~(1u << r);
        return;
    }
    v->known &= (uint16_t)~(1u << to);
    v->known |= (uint16_t)((unsigned)is_known << to);
    v->of[to] = value;
}

/* What `reg` holds after the last of `count` instructions, by the last 48 of them */
static int holds(const kr_sh4_program *p, const uint32_t *path, uint32_t count, unsigned reg, uint32_t *value) {
    struct values v = {.known = 0};
    for (uint32_t i = count > FAR_ENOUGH ? count - FAR_ENOUGH : 0; i < count; i++) {
        kr_sh4 s = kr_sh4_at(p, path[i]);
        go_over(p, &s, &v);
    }
    *value = v.of[reg];
    return v.known >> reg & 1;
}

/* ---- tables ----------------------------------------------------------------------------------------------- */

static int is_store(const kr_sh4 *s) {                  /* to memory, by one of the instructions that `harmless` has */
    switch (s->kind) {
    case SH4_MOVB_RM_AT_RN: case SH4_MOVW_RM_AT_RN: case SH4_MOVL_RM_AT_RN: case SH4_MOVB_RM_DEC_RN: case SH4_MOVW_RM_DEC_RN:
    case SH4_MOVL_RM_DEC_RN: case SH4_MOVB_R0_D4_RN: case SH4_MOVW_R0_D4_RN: case SH4_MOVL_RM_D4_RN: case SH4_MOVB_RM_R0_RN:
    case SH4_MOVW_RM_R0_RN: case SH4_MOVL_RM_R0_RN: case SH4_MOVB_R0_D8_GBR: case SH4_MOVW_R0_D8_GBR: case SH4_MOVL_R0_D8_GBR:
    case SH4_FMOV_XM_AT_RN: case SH4_FMOV_XM_DEC_RN: case SH4_FMOV_XM_R0_RN: case SH4_STSL_MACH_DEC_RN: case SH4_STSL_MACL_DEC_RN:
    case SH4_STSL_PR_DEC_RN: case SH4_STSL_FPSCR_DEC_RN: case SH4_STSL_FPUL_DEC_RN:
        return 1;
    default:
        return 0;
    }
}
static int is_move(const kr_sh4 *s) {                   /* mov, mov.b, mov.w and mov.l, whatever from and to */
    return (s->kind >= SH4_MOV_I_RN && s->kind <= SH4_MOVL_D8_GBR_R0);
}
static int is_float_move(const kr_sh4 *s) { return s->kind >= SH4_FMOV_XM_XN && s->kind <= SH4_FMOV_XM_R0_RN; }
static int harmless(const kr_sh4 *s) {                  /* between a comparison and the load from a table */
    switch (s->kind) {
    case SH4_MOVA_LIT_R0: case SH4_ADD_RM_RN: case SH4_ADD_I_RN: case SH4_XOR_RM_RN: case SH4_XOR_I_R0: case SH4_NOP:
    case SH4_EXTUB_RM_RN: case SH4_EXTUW_RM_RN:
        return 1;
    default:
        return is_move(s) || is_float_move(s) || (is_store(s) && !is_move(s));
    }
}

/* The small number that `reg` was given last. Only r8 to r14 are what they were after a call. */
static int small_number(const finder *w, const uint32_t *path, uint32_t count, unsigned reg, int32_t *value) {
    int is_saved = reg >= 8 && reg <= 14;
    for (uint32_t i = count; i-- > 0;) {
        kr_sh4 s = kr_sh4_at(w->p, path[i]);
        if (s.flags & TRAP || (!is_saved && s.flags & (CALL | TO_SR))) return 0;
        if (!kr_sh4_writes(&s, reg)) continue;
        if (!is_saved && i && kr_sh4_at(w->p, path[i - 1]).flags & CALL) return 0;        /* in the slot of a call */
        *value = with_sign(s.i, 8);
        return s.kind == SH4_MOV_I_RN;
    }
    return 0;
}

/* How many entries a table has, by the comparison that comes before the load from it: the branch after that goes away if the index
 * is too large. */
static int guarded_count(const finder *w, const uint32_t *path, uint32_t count, const kr_sh4 *load, unsigned size, int32_t *entries) {
    unsigned index = load->m, scale = size;
    int has_guard = 0, is_reloaded = 0;
    kr_sh4 reload = {0};
    for (uint32_t pos = count; pos-- > 0;) {
        kr_sh4 s = kr_sh4_at(w->p, path[pos]);
        if (s.flags & COND) {
            uint32_t after = s.at + (s.flags & DELAY ? 4u : 2u), next = pos + (after - s.at) / 2u;
            if (has_guard || next > count) return 0;
            int is_false = s.kind == SH4_BF || s.kind == SH4_BFS;
            uint32_t valid = is_false ? kr_sh4_target(&s) : after, invalid = is_false ? after : kr_sh4_target(&s);
            if ((next < count ? path[next] : load->at) != valid || invalid == load->at) return 0;
            for (uint32_t i = next; i < count; i++)
                if (path[i] == invalid) return 0;
            has_guard = 1;
            continue;
        }
        if (s.kind == SH4_CMPHI_RM_RN || s.kind == SH4_CMPHS_RM_RN) {
            if (!has_guard || scale != 1) return 0;
            if (is_reloaded) {                          /* from the same word of the stack that the compared register came from */
                if (!pos) return 0;
                kr_sh4 first = kr_sh4_at(w->p, path[pos - 1]);
                if (first.kind != reload.kind || first.n != s.n || first.n == 15 || first.m != 15 || first.d != reload.d) return 0;
            } else if (index != s.n) {
                return 0;
            }
            if (!small_number(w, path, pos, s.m, entries)) return 0;
            *entries += s.kind == SH4_CMPHI_RM_RN;
            return 1;
        }
        if (s.kind == SH4_SHLL_RN && !has_guard && !is_reloaded && s.n == index && scale == 2) {
            scale = 1;
            continue;
        }
        if (s.kind == SH4_SHLL2_RN && !has_guard && !is_reloaded && !kr_sh4_writes(&s, index)) continue;
        if (!harmless(&s)) return 0;
        if (is_reloaded) {
            int is_elsewhere = s.kind == SH4_MOVL_RM_D4_RN && s.n == 15 && s.d != reload.d;
            if (kr_sh4_writes(&s, 15) || (is_store(&s) && !is_elsewhere)) return 0;
        } else if (kr_sh4_writes(&s, index)) {
            if (s.kind == SH4_MOV_RM_RN) index = s.m;
            else if (s.kind == SH4_ADD_RM_RN && s.m == index && scale == 2) scale = 1;
            else if (s.kind == SH4_MOVL_D4_RM_RN && s.m == 15 && index != 15) reload = s, is_reloaded = 1;
            else return 0;
        }
    }
    return 0;
}

static uint32_t first_in_path(const finder *w, uint32_t at) {
    uint32_t i = 0;
    while (w->path.of[i] != at) i++;
    return i;
}

/* The table that a braf at the end of the path goes by: of bytes or half words, read with mov.b or mov.w @(r0,Rx) */
static int offset_table(finder *w, const kr_sh4 *jump, const struct lead *lead, kr_sh4_table *t) {
    uint32_t before = w->path.count - 1u;
    unsigned reg = jump->n, extension = 0;
    kr_sh4 load = {0};
    for (uint32_t i = before; i-- > 0 && i + 12u >= before;) {
        kr_sh4 s = at_path(w, i);
        if (s.flags & (KR_SH4_BRANCH | TRAP)) return 0;
        if (!kr_sh4_writes(&s, reg)) continue;
        if (s.kind == SH4_MOVB_R0_RM_RN || s.kind == SH4_MOVW_R0_RM_RN) {
            load = s;
        } else if (s.kind == SH4_MOV_RM_RN) {
            reg = s.m;
            continue;
        } else if ((s.kind == SH4_EXTUB_RM_RN || s.kind == SH4_EXTUW_RM_RN) && !extension) {
            extension = s.kind;
            reg = s.m;
            continue;
        }
        break;
    }
    if (!load.kind) return 0;
    unsigned size = load.kind == SH4_MOVB_R0_RM_RN ? 1 : 2;
    if (extension && extension != (size == 1 ? SH4_EXTUB_RM_RN : SH4_EXTUW_RM_RN)) return 0;

    before = first_in_path(w, load.at);
    if (!holds(w->p, w->path.of, before, 0, &t->table) || !inside(w, t->table, 1)) return 0;
    uint32_t history[FAR_ENOUGH], n = 0;                /* the last 48 of what came earlier and the path */
    uint32_t all = lead->far + before, from = all > FAR_ENOUGH ? all - FAR_ENOUGH : 0;
    for (uint32_t i = from; i < all; i++) history[n++] = i < lead->far ? lead->earlier[i] : w->path.of[i - lead->far];
    int32_t count = 0;
    if (!guarded_count(w, history, n, &load, size, &count) || count <= 0 || count > 1024) return 0;
    t->jump = jump->at;
    t->count = (uint32_t)count;
    t->size = (uint8_t)size;
    t->first = w->targets.count;
    for (uint32_t k = 0; k < t->count; k++) {
        uint32_t at = t->table + k * size;
        if (!inside(w, at, size)) return 0;
        uint32_t offset = kr_sh4_word(w->p, at, size);
        if (!extension) offset = (uint32_t)with_sign(offset, 8 * size);
        ADD(&w->targets, jump->at + 4u + offset);
    }
    for (uint32_t k = 0; k < t->count && !w->failed; k++) {
        uint32_t to = w->targets.of[t->first + k];
        if (to & 1u || !kr_sh4_at(w->p, to).kind || is_data(w, to) || (to >= t->table && to - t->table < size * t->count)) return 0;
    }
    return 1;
}

/* The table that a jmp at the end of the path goes by: of whole addresses, read with mov.l @(r0,Rx). Nothing says how long it is. So
 * it is as long as there are addresses in it of code in this function, before the table. */
static int address_table(finder *w, const kr_sh4 *jump, kr_sh4_table *t) {
    uint32_t before = w->path.count - 1u, at;
    kr_sh4 load = {0};
    for (uint32_t i = before; i-- > 0;) {
        kr_sh4 s = at_path(w, i);
        if (!kr_sh4_writes(&s, jump->n)) continue;
        if (s.kind == SH4_MOVL_R0_RM_RN && s.n == jump->n) load = s;
        break;
    }
    if (!load.kind || !holds(w->p, w->path.of, first_in_path(w, load.at), load.m, &at)) return 0;
    at = kr_sh4_canonical(w->p, at);
    if (at & 3u || !inside(w, at, 4)) return 0;
    *t = (kr_sh4_table){.jump = jump->at, .table = at, .first = w->targets.count, .size = 4};
    for (;; t->count++) {
        if (t->count > 1024 || !inside(w, at + 4u * t->count, 4)) return 0;
        uint32_t to = kr_sh4_canonical(w->p, kr_sh4_word(w->p, at + 4u * t->count, 4));
        if (to < w->entry || to >= at || to & 1u || !kr_sh4_at(w->p, to).kind || is_data(w, to)) break;
        ADD(&w->targets, to);
    }
    return t->count != 0;
}

/* braf with a single displacement from a literal right before it */
static int literal_jump(const finder *w, const kr_sh4 *jump, uint32_t *to) {
    uint32_t before = w->path.count - 1u, offset;
    if (!before || (before > 1 && at_path(w, before - 2).flags & DELAY)) return 0;
    kr_sh4 last = at_path(w, before - 1);
    if (last.at != jump->at - 2u || last.n != jump->n || (last.kind != SH4_MOVW_LIT_RN && last.kind != SH4_MOVL_LIT_RN) ||
        !holds(w->p, &w->path.of[before - 1], 1, jump->n, &offset)) return 0;
    *to = jump->at + 4u + offset;
    return *to != jump->at + 2u && !(*to & 1u) && kr_sh4_at(w->p, *to).kind && !is_data(w, *to);
}

/* Where a bsrf goes: only by what stands since the last branch, since a call can change the register */
static int relative_call(const finder *w, const kr_sh4 *call, uint32_t *to) {
    uint32_t before = w->path.count - 1u, first = before > FAR_ENOUGH + 1u ? before - FAR_ENOUGH - 1u : 0, offset;
    for (uint32_t i = before; i-- > first;) {
        kr_sh4 s = at_path(w, i);
        if (!(s.flags & (KR_SH4_BRANCH | TRAP | TO_SR))) continue;
        first = i + (s.flags & DELAY ? 2u : 1u);
        break;
    }
    if (first > before) first = before;
    if (!holds(w->p, &w->path.of[first], before - first, call->n, &offset)) return 0;
    *to = kr_sh4_canonical(w->p, call->at + 4u + offset);
    return !is_data(w, *to) && kr_sh4_at(w->p, *to).kind;
}

/* ---- one function ------------------------------------------------------------------------------------------ */

static void has_instruction(finder *w, const kr_sh4 *s) {
    uint32_t *has = &w->has[place(w, s->at) / 2];
    if (*has != w->turn) ADD(&w->instructions, s->at);
    *has = w->turn;
    if (!kr_sh4_has_literal(s) || s->kind == SH4_MOVA_LIT_R0 || !inside(w, kr_sh4_literal(s), 1)) return;
    struct literal l = {kr_sh4_literal(s), kr_sh4_literal_size(s)};
    mark_data(w, l.at, l.size);
    for (uint32_t i = w->functions.of[w->functions.count - 1].first_literal; i < w->literals.count; i++) {
        if (w->literals.of[i].at != l.at) continue;
        w->literals.of[i] = l;
        return;
    }
    ADD(&w->literals, l);
}

/* A jump that is looked at twice, along two ways, goes by what was found last. */
static void has_table(finder *w, const kr_sh4_table *t) {
    for (uint32_t i = w->functions.of[w->functions.count - 1].first_table; i < w->tables.count; i++)
        if (w->tables.of[i].jump == t->jump) w->tables.of[i].jump = 0;
    ADD(&w->tables, *t);
    if (!t->size) return;
    for (uint32_t k = 0; k < t->count; k++) mark_data(w, t->table + k * t->size, t->size);
}

static void add_lead(finder *w, uint32_t start, const kr_sh4 *slot, int is_far) {
    struct lead l = {.start = start};
    uint32_t n = w->path.count, close = n < CLOSE - 1 ? n : CLOSE - 1;
    if (is_far < 0) {                                   /* From a table: what came before says nothing. */
        ADD(&w->leads, l);
        return;
    }
    for (uint32_t i = n - close; i < n; i++) l.before[l.close++] = w->path.of[i];
    if (slot) l.before[l.close++] = slot->at;
    if (is_far) for (uint32_t i = n > FAR_ENOUGH ? n - FAR_ENOUGH : 0; i < n - close; i++) l.earlier[l.far++] = w->path.of[i];
    ADD(&w->leads, l);
}

static void has_call(finder *w, uint32_t to, uint8_t how) {
    if (inside(w, to, 1) && !(to & 1u)) ADD(&w->calls, (struct found){to, how});
}

/* Goes along from one place until it has been there or it ends. */
static void follow(finder *w, const struct lead *lead) {
    uint32_t at = lead->start, to;
    w->path.count = 0;
    for (unsigned i = 0; i < lead->close; i++) ADD(&w->path, lead->before[i]);
    while (!w->failed) {
        kr_sh4 s = kr_sh4_at(w->p, at), slot = {0};
        if (s.kind && at != lead->start && w->has[place(w, at) / 2] == w->turn) return;
        if (!s.kind || is_data(w, at)) {
            w->is_bad = 1;
            return;
        }
        has_instruction(w, &s);
        ADD(&w->path, at);
        if (w->failed) return;
        if (s.kind == SH4_LDC_RM_VBR && holds(w->p, w->path.of, w->path.count - 1u, s.m, &to)) ADD(&w->vectors, to);
        if (!(s.flags & KR_SH4_BRANCH)) {
            at += 2;
            continue;
        }
        if (s.flags & DELAY) {
            slot = kr_sh4_at(w->p, at + 2u);
            if (!slot.kind || is_data(w, at + 2u)) {
                w->is_bad = 1;
                return;
            }
            has_instruction(w, &slot);
        }
        uint32_t after = at + (s.flags & DELAY ? 4u : 2u);
        const kr_sh4 *with = slot.kind ? &slot : NULL;
        kr_sh4_table t = {0};
        switch (s.kind) {
        case SH4_BT: case SH4_BF: case SH4_BTS: case SH4_BFS:
            add_lead(w, kr_sh4_target(&s), with, 1);
            if (with) ADD(&w->path, slot.at);
            at = after;
            continue;
        case SH4_BRA:
            add_lead(w, kr_sh4_target(&s), with, 0);
            return;
        case SH4_BSR: case SH4_JSR_RN: case SH4_BSRF_RN: {
            int is_known = 1;
            if (s.kind == SH4_BSR) to = kr_sh4_target(&s);
            else is_known = s.kind == SH4_BSRF_RN ? relative_call(w, &s, &to) : holds(w->p, w->path.of, w->path.count - 1u, s.n, &to);
            if (is_known) has_call(w, kr_sh4_canonical(w->p, to), FROM_CALL);
            ADD(&w->path, slot.at);
            at = after;
            if (!kr_sh4_at(w->p, at).kind) return;
            continue;
        }
        case SH4_JMP_RN:
            if (address_table(w, &s, &t)) {
                has_table(w, &t);
                for (uint32_t k = 0; k < t.count; k++) add_lead(w, w->targets.of[t.first + k], NULL, -1);
            } else if (holds(w->p, w->path.of, w->path.count - 1u, s.n, &to)) {
                has_call(w, kr_sh4_canonical(w->p, to), FROM_JUMP);
            }
            return;
        case SH4_BRAF_RN:
            if (literal_jump(w, &s, &to)) {
                t = (kr_sh4_table){.jump = at, .count = 1, .first = w->targets.count};
                ADD(&w->targets, to);
            } else if (!offset_table(w, &s, lead, &t)) {
                return;
            }
            has_table(w, &t);
            for (uint32_t k = 0; k < t.count; k++) add_lead(w, w->targets.of[t.first + k], NULL, -1);
            return;
        default:
            return;
        }
    }
}

static int by_number(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* Follows a function from its entry, and takes it unless it was a guess and does not fit in with the others. */
static void take(finder *w, uint32_t entry, uint8_t how) {
    kr_sh4_function f = {.entry = entry, .first = w->instructions.count, .first_literal = w->literals.count,
                         .first_table = w->tables.count};
    uint32_t first_target = w->targets.count, i;
    ADD(&w->functions, f);
    if (w->failed) return;
    w->turn++;
    w->entry = entry;
    w->is_bad = 0;
    w->calls.count = 0;
    w->leads.count = 0;
    add_lead(w, entry, NULL, -1);
    while (w->leads.count && !w->failed) {
        struct lead lead = w->leads.of[--w->leads.count];
        if (!inside(w, lead.start, 2) || lead.start & 1u) {
            w->is_bad = 1;
            continue;
        }
        uint32_t *started = &w->started[place(w, lead.start) / 2];
        if (*started == w->turn) continue;
        *started = w->turn;
        follow(w, &lead);
    }
    if (w->failed) return;
    if (how >= FROM_POINTER) {
        int clashes = w->is_bad;
        for (i = f.first; i < w->instructions.count; i++) clashes |= in_data(w, w->instructions.of[i]);
        for (i = f.first_literal; i < w->literals.count; i++) clashes |= in_code(w, w->literals.of[i].at);
        if (clashes) {
            w->rejected[place(w, entry)] = 1;
            w->instructions.count = f.first;
            w->literals.count = f.first_literal;
            w->tables.count = f.first_table;
            w->targets.count = first_target;
            w->functions.count--;
            return;
        }
    }
    kr_sh4_function *taken = &w->functions.of[w->functions.count - 1];
    taken->count = w->instructions.count - f.first;
    taken->literals = w->literals.count - f.first_literal;
    taken->tables = w->tables.count - f.first_table;
    qsort(w->instructions.of + f.first, taken->count, sizeof(uint32_t), by_number);
    w->function[place(w, entry)] = w->functions.count;
    for (i = f.first; i < w->instructions.count; i++) w->code[place(w, w->instructions.of[i])] = 1;
    for (i = f.first_literal; i < w->literals.count; i++) w->data[place(w, w->literals.of[i].at)] = (uint8_t)w->literals.of[i].size;
    for (unsigned size = 1; size <= 4; size++) {        /* those of whole addresses last, if two of them overlap */
        for (i = f.first_table; i < w->tables.count; i++) {
            const kr_sh4_table *t = &w->tables.of[i];
            if (t->size != size || (size == 4 && !t->jump)) continue;
            for (uint32_t k = 0; k < t->count; k++) w->data[place(w, t->table + k * size)] = (uint8_t)size;
        }
    }
    for (i = 0; i < w->calls.count; i++) ADD(&w->pending, w->calls.of[i]);
    for (i = 0; i < w->vectors.count; i++) {            /* An exception goes to one of three places from there on. */
        static const uint32_t offsets[] = {0x100, 0x400, 0x600};
        for (unsigned k = 0; k < 3; k++) {
            uint32_t at = w->vectors.of[i] + offsets[k];
            if (inside(w, at, 1) && !w->function[place(w, at)]) ADD(&w->pending, (struct found){at, FROM_VECTOR});
        }
    }
}

static void take_pending(finder *w) {
    while (w->pending.count && !w->failed) {
        struct found f = w->pending.of[--w->pending.count];
        if (!inside(w, f.at, 2) || f.at & 1u || w->function[place(w, f.at)] || w->rejected[place(w, f.at)]) continue;
        take(w, f.at, f.how);
    }
}

/* ---- guesses ------------------------------------------------------------------------------------------------ */

/* Whether a function could begin here. If strict, it has to put something on the stack, or be a short one that ends. */
static int looks_like_one(const finder *w, uint32_t entry, int strict) {
    if (entry & 1u || !inside(w, entry, 8) || in_code(w, entry) || in_data(w, entry)) return 0;
    int pushes = 0;
    uint32_t at = entry;
    for (int i = 0; i < (strict ? 12 : 48); i++, at += 2) {
        kr_sh4 s = kr_sh4_at(w->p, at);
        if (!s.kind || in_data(w, at) || (at != entry && strict && in_code(w, at))) return 0;
        if (s.n == 15 && (s.kind == SH4_STSL_PR_DEC_RN || s.kind == SH4_MOVL_RM_DEC_RN || (s.kind == SH4_ADD_I_RN && s.i & 0x80)))
            pushes++;
        if (s.flags & KR_SH4_BRANCH) return !strict || pushes || s.kind == SH4_RTS;
    }
    return pushes > 0;
}

static int is_filler(const finder *w, uint32_t at) {
    uint32_t word = kr_sh4_word(w->p, at, 2);
    return word == 0x0009u || word == 0;
}

/* Whether something could begin here: after filler, literals, or what never goes on */
static int at_boundary(const finder *w, uint32_t at) {
    if (!inside(w, at - 4u, 4)) return 0;
    if (is_filler(w, at - 2u) || in_data(w, at - 2u) || in_data(w, at - 4u)) return 1;
    unsigned kind = kr_sh4_at(w->p, at - 4u).kind;
    return kind == SH4_RTS || kind == SH4_RTE || kind == SH4_BRA || kind == SH4_JMP_RN || kind == SH4_BRAF_RN;
}

static void guess_from_addresses(finder *w) {
    const kr_sh4_program *p = w->p;
    for (uint32_t o = 0; o + 4u <= p->bytes; o += 4) {
        if (w->code[o]) continue;
        uint32_t to = kr_sh4_canonical(p, kr_sh4_word(p, p->base + o, 4));
        if (!inside(w, to, 2) || w->function[place(w, to)] || w->rejected[place(w, to)]) continue;
        if (looks_like_one(w, to, 1) || (at_boundary(w, to) && looks_like_one(w, to, 0)))
            ADD(&w->pending, (struct found){to, FROM_POINTER});
    }
    take_pending(w);
}

static void guess_from_gaps(finder *w, uint32_t end) {
    for (uint32_t at = w->p->base; at < end;) {
        if (in_code(w, at) || in_data(w, at)) {
            at += 2;
            continue;
        }
        unsigned kind = inside(w, at - 4u, 2) ? kr_sh4_at(w->p, at - 4u).kind : KR_SH4_NONE;
        int is_after = in_data(w, at - 2u) || in_data(w, at - 4u) ||
                       (in_code(w, at - 4u) && (kind == SH4_RTS || kind == SH4_BRA || kind == SH4_JMP_RN));
        uint32_t next = at;
        while (inside(w, next, 2) && !in_code(w, next) && !in_data(w, next) && is_filler(w, next)) next += 2;
        if ((is_after || next != at) && !(inside(w, next, 1) && w->rejected[place(w, next)]) && looks_like_one(w, next, 1)) {
            ADD(&w->pending, (struct found){next, FROM_GAP});
            take_pending(w);
        }
        at = next > at + 2u ? next : at + 2u;
    }
}

/* ---- literals that code writes ------------------------------------------------------------------------------- */

/* A function's instructions up to one of them without a gap, 48 at most, into path. How many there are */
static uint32_t straight_before(const kr_sh4_program *p, const kr_sh4_function *f, uint32_t i, uint32_t *path) {
    const uint32_t *of = &p->instructions[f->first];
    uint32_t from = i;
    while (from > 0 && i - from < FAR_ENOUGH && of[from - 1] + 2u == of[from] && kr_sh4_at(p, of[from - 1]).kind) from--;
    memcpy(path, of + from, (i - from) * sizeof *path);
    return i - from;
}

/* Where an instruction stores something, if that can be told, and how much */
static uint32_t stores(const kr_sh4_program *p, const kr_sh4 *s, const uint32_t *path, uint32_t count, uint32_t *at) {
    uint32_t size, base, more = 0;
    switch (s->kind) {
    case SH4_MOVB_RM_AT_RN: case SH4_MOVB_RM_DEC_RN: case SH4_MOVB_R0_D4_RN: case SH4_MOVB_RM_R0_RN: size = 1; break;
    case SH4_MOVW_RM_AT_RN: case SH4_MOVW_RM_DEC_RN: case SH4_MOVW_R0_D4_RN: case SH4_MOVW_RM_R0_RN: size = 2; break;
    case SH4_MOVL_RM_AT_RN: case SH4_MOVL_RM_DEC_RN: case SH4_MOVL_RM_D4_RN: case SH4_MOVL_RM_R0_RN: case SH4_MOVCAL_R0_AT_RN:
    case SH4_FMOV_XM_AT_RN: case SH4_FMOV_XM_DEC_RN: case SH4_FMOV_XM_R0_RN: size = 4; break;
    default: return 0;
    }
    if (!holds(p, path, count, s->n, &base)) return 0;
    switch (s->kind) {
    case SH4_MOVB_RM_DEC_RN: case SH4_MOVW_RM_DEC_RN: case SH4_MOVL_RM_DEC_RN: case SH4_FMOV_XM_DEC_RN: more = 0u - size; break;
    case SH4_MOVB_R0_D4_RN: case SH4_MOVW_R0_D4_RN: case SH4_MOVL_RM_D4_RN: more = s->d * size; break;
    case SH4_MOVB_RM_R0_RN: case SH4_MOVW_RM_R0_RN: case SH4_MOVL_RM_R0_RN: case SH4_FMOV_XM_R0_RN:
        if (!holds(p, path, count, 0, &more)) return 0;
        break;
    default: break;
    }
    *at = kr_sh4_canonical(p, base + more);
    return is_float_move(s) ? 8 : size;                 /* It may be a pair. */
}

/* Libraries have code that writes into its own literals, before it is copied somewhere else for example. */
static int find_written(kr_sh4_program *p) {
    uint32_t *owner = calloc(p->bytes, sizeof *owner);  /* 1 and the place of the literal that each byte belongs to */
    if (!owner) return 0;
    for (uint32_t i = 0; i < p->function_count; i++) {
        const kr_sh4_function *f = kr_sh4_function_at(p, p->order[i]);
        for (uint32_t k = f->first_literal; k < f->first_literal + f->literals; k++) {
            uint32_t at = p->literals[k].at - p->base;
            for (uint32_t b = 0; b < p->literals[k].size && at + b < p->bytes; b++) owner[at + b] = at + 1u;
        }
    }
    for (uint32_t i = 0; i < p->function_count; i++) {
        const kr_sh4_function *f = &p->functions[i];
        for (uint32_t k = 0; k < f->count; k++) {
            uint32_t path[FAR_ENOUGH], at, size;
            kr_sh4 s = kr_sh4_at(p, p->instructions[f->first + k]);
            if (!is_store(&s) && s.kind != SH4_MOVCAL_R0_AT_RN) continue;
            size = stores(p, &s, path, straight_before(p, f, k, path), &at);
            for (uint32_t b = 0; b < size; b++)
                if (kr_sh4_inside(p, at + b, 1) && owner[at + b - p->base]) p->written[owner[at + b - p->base] - 1u] = 1;
        }
    }
    free(owner);
    return 1;
}

/* ---- all of it ----------------------------------------------------------------------------------------------- */

static int by_entry(const void *a, const void *b) {
    return by_number(&((const kr_sh4_function *)a)->entry, &((const kr_sh4_function *)b)->entry);
}

int kr_sh4_discover(kr_sh4_program *p, const uint8_t *data, uint32_t bytes, uint32_t base) {
    *p = (kr_sh4_program){.data = data, .base = base, .bytes = bytes};
    finder f = {.p = p}, *w = &f;
    size_t halves = bytes / 2u + 1u;
    w->code = calloc(bytes, 1);
    w->data = calloc(bytes, 1);
    w->rejected = calloc(bytes, 1);
    w->mark = calloc(bytes, 1);
    w->function = calloc(bytes, sizeof(uint32_t));
    w->marked = calloc(bytes, sizeof(uint32_t));
    w->has = calloc(halves, sizeof(uint32_t));
    w->started = calloc(halves, sizeof(uint32_t));
    p->written = calloc(bytes, 1);
    w->failed = !w->code || !w->data || !w->rejected || !w->mark || !w->function || !w->marked || !w->has || !w->started || !p->written;
    if (!w->failed) {
        ADD(&w->pending, (struct found){base, FROM_ENTRY});
        take_pending(w);
        for (int i = 0; i < 2; i++) guess_from_addresses(w);
        uint32_t end = bytes;
        while (end && !w->code[end - 1u]) end--;
        for (int i = 0; i < 3; i++) guess_from_gaps(w, base + (end ? end + 1u : bytes));
    }
    p->functions = w->functions.of;
    p->function_count = w->functions.count;
    p->instructions = w->instructions.of;
    p->literals = (void *)w->literals.of;
    p->tables = w->tables.of;
    p->targets = w->targets.of;
    if (!w->failed && !(p->order = malloc((p->function_count + 1u) * sizeof *p->order))) w->failed = 1;
    if (!w->failed) {
        for (uint32_t i = 0; i < p->function_count; i++) p->order[i] = p->functions[i].entry;
        qsort(p->functions, p->function_count, sizeof *p->functions, by_entry);
        w->failed = !find_written(p);
    }
    free(w->code);
    free(w->data);
    free(w->rejected);
    free(w->mark);
    free(w->function);
    free(w->marked);
    free(w->has);
    free(w->started);
    free(w->pending.of);
    free(w->vectors.of);
    free(w->path.of);
    free(w->leads.of);
    free(w->calls.of);
    if (w->failed) kr_sh4_forget(p);
    return !w->failed;
}

void kr_sh4_forget(kr_sh4_program *p) {
    free(p->functions);
    free(p->order);
    free(p->instructions);
    free(p->literals);
    free(p->tables);
    free(p->targets);
    free(p->written);
    *p = (kr_sh4_program){0};
}

const kr_sh4_function *kr_sh4_function_at(const kr_sh4_program *p, uint32_t entry) {
    uint32_t low = 0, high = p->function_count;
    while (low < high) {
        uint32_t middle = (low + high) / 2u;
        if (p->functions[middle].entry < entry) low = middle + 1u;
        else high = middle;
    }
    return low < p->function_count && p->functions[low].entry == entry ? &p->functions[low] : NULL;
}

const kr_sh4_table *kr_sh4_table_of(const kr_sh4_program *p, const kr_sh4_function *f, uint32_t jump) {
    for (uint32_t i = f->first_table; i < f->first_table + f->tables; i++)
        if (p->tables[i].jump == jump) return &p->tables[i];
    return NULL;
}

int kr_sh4_known(const kr_sh4_program *p, const kr_sh4_function *f, uint32_t at, unsigned reg, uint32_t *value) {
    const uint32_t *of = &p->instructions[f->first];
    uint32_t low = 0, high = f->count, path[FAR_ENOUGH];
    while (low < high) {
        uint32_t middle = (low + high) / 2u;
        if (of[middle] < at) low = middle + 1u;
        else high = middle;
    }
    return low < f->count && of[low] == at && holds(p, path, straight_before(p, f, low, path), reg, value);
}
