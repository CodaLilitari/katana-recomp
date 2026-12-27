/* For a port: a game's own code rewritten in C, one routine at a time (docs/port.md).
 *
 * The rest of the game is still recompiled, so the C works on the same memory, takes its
 * arguments from the same registers and can be called by either. What this header adds is
 * how a routine in C stands in for a recompiled one without anyone being able to tell.
 *
 * Only a port's own sources include it: the names are short, and the macros in capitals take
 * the CPU's context from the variable `c`.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_KR_PORT_H
#define KR_KR_PORT_H

#include "kr/kr.h"

/* ---- the game's memory ----------------------------------------------------------------------- */

/* What is at an address in main RAM or in the operand cache's. Rewinding and online play copy only
 * the 4 KB pages of main RAM that are marked as written, so nothing may be written through a
 * pointer that did not come from EDIT. VIEW's points at const to keep that honest. EDIT's is good
 * for as long as the routine runs, even if frames go by, or until LET_GO. */
_Noreturn void kr_port_nothing_at(uint32_t address);
static inline uint8_t *kr_port_cache(uint32_t address, uint32_t bytes) {
    uint8_t *at = kr_cache_ram(address, bytes);
    if (!at) kr_port_nothing_at(address);
    return at;
}
static inline const void *kr_port_view(uint32_t address, uint32_t bytes) {
    return KR_IN_CACHE_RAM(address) ? kr_port_cache(address, bytes) : kr_ram + (address & 0x00FFFFFFu);
}
static inline void kr_port_hold(uint32_t page) {
    kr_port_holder *h = &kr_port_held[page];
    if (h->depth < kr_port_depth && kr_port_running[h->depth] == h->entry) return;  /* one that is still running has it */
    if (kr_port_depth) *h = (kr_port_holder){kr_port_depth - 1u, kr_port_running[kr_port_depth - 1u]};
}
static inline void *kr_port_edit(uint32_t address, uint32_t bytes) {
    if (KR_IN_CACHE_RAM(address)) return kr_port_cache(address, bytes);
    uint32_t first = address & 0x00FFFFFFu, page = first >> 12, last = (first + bytes - 1u) >> 12;
    for (;; page++) {
        kr_ram_pages[page & 4095u] = 1;
        kr_port_hold(page & 4095u);
        if (page >= last) return kr_ram + first;
    }
}
#define VIEW(type, address) ((const type *)kr_port_view((address), sizeof(type)))
#define EDIT(type, address) ((type *)kr_port_edit((address), sizeof(type)))

/* Since C may still write there, every checkpoint copies each page that a routine now running has got from EDIT. A loop that
 * goes on for a whole match would have got all there are. LET_GO() at its beginning: nothing is written any more through
 * a pointer from before, neither here nor in the C functions that have called this one. */
#define LET_GO() kr_port_let_go()
static inline void kr_port_let_go(void) { if (kr_port_depth) kr_port_running[kr_port_depth - 1u] = kr_port_next_entry(); }

/* The same for what is always in the operand cache (0x7C000000 up), which the game must have
 * switched on. An object must not go over the end of one of its two banks of 4 KB. Otherwise there
 * is nothing, and the run ends with a message (kr_port_nothing_at). */
#define CACHE(type, address) ((type *)(void *)kr_port_cache((address), sizeof(type)))

/* ---- the tile accelerator --------------------------------------------------------------------- */

/* The store queue at an address from 0xE0000000: eight words to fill. What is not written keeps
 * what it had. SEND sends the queue off, as the SH-4's pref does. */
#define QUEUE(type, address) ((type *)(void *)&c->sq[(address) >> 2 & 8u])
#define SEND(address) kr_pref(c, (address))

/* ---- standing in for a recompiled routine ------------------------------------------------------ */

/* Virtual time, as the recompiled game counts it: 24 cycles to enter a routine, and for each jump
 * back in it one for every instruction from the place it lands on to the jump. Interrupts come at
 * those moments and no others. If the C spends the same in the same places, a run is the
 * recompiled game's to the cycle. So a C function that does the work of one of the game's routines
 * begins with ENTER and that routine's address, and a loop ends each turn but the last with SPEND.
 * An interrupt's handler finds memory as it is at that point. */
#define ENTER(address) do { KR_TRACE_ENTRY(address); kr_port_spend(c, KR_CYCLES_PER_CALL, (address)); } while (0)
#define SPEND(cycles) kr_port_spend(c, (cycles), 0)
static inline void kr_port_spend(kr_ctx *c, unsigned cycles, uint32_t entry) {
    KR_SPEND_AT(cycles, entry);
    if (kr_cycles >= kr_next_event) kr_port_event(c, entry);
}
/* In place of SPEND in a loop that only looks at main memory again until an interrupt changes it: it takes as long as
 * all the turns until something is due, at once. */
#define IDLE(cycles) kr_port_idle(c, (cycles))
static inline void kr_port_idle(kr_ctx *c, unsigned cycles) {
#ifdef KR_FRAME_CLOCK
    KR_LEAP();
#else
    if (kr_next_event > kr_cycles) kr_cycles += (kr_next_event - kr_cycles - 1u) / cycles * cycles;
#endif
    kr_port_spend(c, cycles, 0);
}
/* In place of SPEND in a loop that waits for something else, by asking a library again and again */
#ifdef KR_FRAME_CLOCK
#define WAIT(cycles) kr_port_idle(c, (cycles))
#else
#define WAIT(cycles) SPEND(cycles)
#endif

/* Calls a routine of the game by its address, in C or not. Arguments and results are in `c`. */
#define CALL(address) kr_port_call(c, (address))

/* A snapshot (kr_state.h) is for another process as well, and none could go on in the middle of a C function. So while one
 * waits there is no snapshot, only at its beginning. For a routine that runs as long as the game does, its main loop say,
 * that would be never. Such a one can say where it is not needed: where its C variables hold nothing that still matters,
 * and the game's registers and stack have what the recompiled routine would find there. That one could go on in its place.
 * CAN_SAVE(0x8c051092): here, and it would go on at that address, where a loop of it begins or a call returns to.
 * CALL_FROM(address, 0x8c050c78): CALL, and the same for as long as that takes. The second address is the one that
 * the original calls it from, or rather goes on at afterwards, and is in c->pr from here on, as it is there.
 * Both only do something if the C that waits further out can be done without too. Both also LET_GO.
 * CALL_SEEN_FROM is for a routine that looks at where it is called from, and says nothing about saving. */
#define CAN_SAVE(pc) do { LET_GO(); if (kr_port_saver) kr_port_save_here(c, (pc)); } while (0)
#define CALL_FROM(address, pc) kr_port_call_from(c, (address), (pc))
#define CALL_SEEN_FROM(address, pc) kr_port_call_seen_from(c, (address), (pc))

/* FRAME(24) after ENTER takes as much of the game's stack as the game's routine does, until the C function returns. That
 * matters only if something below it is called whose time depends on where its own stack is, as that of a copy does which
 * is faster between two aligned places. The reader prints the number. */
struct kr_port_frame { kr_ctx *c; uint32_t bytes; };
static inline void kr_port_leave(struct kr_port_frame *f) { f->c->r[15] += f->bytes; }
#define FRAME(size) \
    __attribute__((cleanup(kr_port_leave))) struct kr_port_frame kr_frame = {c, (size)}; \
    c->r[15] -= kr_frame.bytes

/* What such a routine is given the address of can lie in the frame, as it does in the game: IN_FRAME(16) is the address 16
 * bytes from its lower end. */
#define IN_FRAME(at) (c->r[15] + (at))

/* A call with more than four whole numbers (or addresses) or eight floats has the others on the stack, for as long as it
 * takes: ON_STACK(4) f(c, 1, 2, 3, 4, 5); */
#define ON_STACK(bytes) \
    for (uint32_t kr_on_stack = (c->r[15] -= (bytes), 1u); kr_on_stack; c->r[15] += (bytes), kr_on_stack = 0u)

/* Now and then a game calls a routine and forgets one of its arguments: that is then whatever the register holds at the
 * moment. C cannot know this, so the routine says what it takes instead, right after ENTER, always and once:
 * float size = UNSET(4, 0.0f) is 0. Only while the port is checked call by call is it what the original had in fr4. The
 * game's script names such a routine under `unset` (tools/port).
 * UNSET_ROOM(at, 24) is the same for one that reads what nobody has written on its own stack: 24 bytes from `at` on are 0
 * then, or what the original had in the 24 bytes below the stack pointer with which it was called (no more than 256). */
#define UNSET(n, otherwise) (kr_port_given ? kr_port_given((n), (otherwise)) : (otherwise))
#define UNSET_ROOM(at, bytes) (kr_port_given_room ? kr_port_given_room((at), (bytes)) : kr_port_clear((at), (bytes)))
extern float (*kr_port_given)(int n, float otherwise);
extern void (*kr_port_given_room)(uint32_t at, uint32_t bytes);
static inline void kr_port_clear(uint32_t at, uint32_t bytes) { memset(kr_port_edit(at, bytes), 0, bytes); }

_Noreturn void kr_port_too_deep(uint32_t address);
static inline void kr_port_enter(kr_ctx *c, uint32_t address) {
    unsigned depth = kr_port_depth++;
    if (!depth) kr_port_outermost = address, kr_port_stack = c->r[15];
    if (depth >= KR_PORT_DEEPEST) kr_port_too_deep(address);
    kr_port_running[depth] = kr_port_next_entry();
}

/* PORT(8c123456) { ... } stands at that address in the game. `c` holds the arguments in r4 to r7 and
 * fr4 to fr11, and takes the result in r0 or fr0: the braces hand them to the C function and back.
 * The registers for products and the return address come back as they were: a recompiled caller may count on that, and what
 * the C calls may not know it. */
#ifdef KR_STANDALONE
/* A native build has neither a fallback function nor a way to resume an
 * arbitrary C call in a different process. Use explicit CAN_SAVE points. */
#define KR_PORT_FALLBACK(address) ((void)0)
#define KR_PORT_SNAPSHOT(address) ((void)0)
#else
#define KR_PORT_FALLBACK(address) do { \
    void f_##address(kr_ctx *c); \
    if (kr_port_off) { f_##address(c); return; } \
} while (0)
#define KR_PORT_SNAPSHOT(address) do { if (kr_port_saver) kr_port_save_here(c, 0x##address##u); } while (0)
#endif

#define PORT(address) \
    void port_##address(kr_ctx *c); \
    static void port_body_##address(kr_ctx *c); \
    void port_##address(kr_ctx *c) { \
        KR_PORT_FALLBACK(address); \
        uint32_t macl = c->macl, mach = c->mach, pr = c->pr; \
        kr_port_enter(c, 0x##address##u); \
        KR_PORT_SNAPSHOT(address); \
        port_body_##address(c); \
        kr_port_depth--; \
        c->macl = macl; \
        c->mach = mach; \
        c->pr = pr; \
    } \
    static void port_body_##address(kr_ctx *c)

/* Says which port this is (kr_port_register in kr.h). */
#define PORT_REVISION(revision) \
    __attribute__((constructor)) static void kr_port_say_which(void) { kr_port_register(revision); }

#endif
