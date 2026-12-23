/* A stack of the game's own (docs/state.md#c-that-waits).
 *
 * Generated code keeps nothing on the host's stack that a safe point would lose. A routine in C
 * does: its locals, and where it is. So kr_run has the game on a stack for itself. At a safe point
 * it is left as it is, and whoever asked for safe points runs on the other one. A rewind checkpoint
 * keeps what is on the game's stack, and a rewind puts that back at the same addresses, so the
 * game goes on inside the same calls.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE                     /* MAP_ANONYMOUS */
#endif
#include "kr/kr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The address sanitizer keeps notes of its own about every stack. */
#if defined(__SANITIZE_ADDRESS__)
#define NO_STACK
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define NO_STACK
#endif
#endif
#if !defined(NO_STACK) && !(defined(__x86_64__) && !defined(__ILP32__)) && !(defined(__aarch64__) && !defined(_WIN32))
#define NO_STACK
#endif

#ifdef NO_STACK

int kr_stack_register_state(void) { return 0; }
void kr_run(kr_ctx *c, uint32_t entry) { kr_call(c, entry); }

#else

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif

/* ---- from one stack to another --------------------------------------------------------------------- */

/* Puts away the registers that a function has to keep, notes where in *from, and takes those that
 * were put away at `to`. So it returns on the other stack, from the call that left that one. */
extern void kr_stack_switch(void **from, void *to);

#ifdef __APPLE__
#define SYMBOL "_kr_stack_switch"
#else
#define SYMBOL "kr_stack_switch"
#endif

#if defined(__x86_64__) && defined(_WIN32)
/* Windows also wants to know where the stack is that a thread is on, in three words of the thread's block. */
#define KEPT_BYTES 264u                     /* 200 below, and eight registers */
__asm__(".text\n.p2align 4\n.globl " SYMBOL "\n" SYMBOL ":\n"
        "    pushq %rbp\n    pushq %rbx\n    pushq %rdi\n    pushq %rsi\n"
        "    pushq %r12\n    pushq %r13\n    pushq %r14\n    pushq %r15\n"
        "    subq $200, %rsp\n"
        "    movups %xmm6, (%rsp)\n    movups %xmm7, 16(%rsp)\n    movups %xmm8, 32(%rsp)\n    movups %xmm9, 48(%rsp)\n"
        "    movups %xmm10, 64(%rsp)\n    movups %xmm11, 80(%rsp)\n    movups %xmm12, 96(%rsp)\n"
        "    movups %xmm13, 112(%rsp)\n    movups %xmm14, 128(%rsp)\n    movups %xmm15, 144(%rsp)\n"
        "    movq %gs:0x08, %rax\n    movq %rax, 160(%rsp)\n"
        "    movq %gs:0x10, %rax\n    movq %rax, 168(%rsp)\n"
        "    movq %gs:0x1478, %rax\n    movq %rax, 176(%rsp)\n"
        "    movq %rsp, (%rcx)\n"
        "    movq %rdx, %rsp\n"
        "    movq 160(%rsp), %rax\n    movq %rax, %gs:0x08\n"
        "    movq 168(%rsp), %rax\n    movq %rax, %gs:0x10\n"
        "    movq 176(%rsp), %rax\n    movq %rax, %gs:0x1478\n"
        "    movups (%rsp), %xmm6\n    movups 16(%rsp), %xmm7\n    movups 32(%rsp), %xmm8\n    movups 48(%rsp), %xmm9\n"
        "    movups 64(%rsp), %xmm10\n    movups 80(%rsp), %xmm11\n    movups 96(%rsp), %xmm12\n"
        "    movups 112(%rsp), %xmm13\n    movups 128(%rsp), %xmm14\n    movups 144(%rsp), %xmm15\n"
        "    addq $200, %rsp\n"
        "    popq %r15\n    popq %r14\n    popq %r13\n    popq %r12\n"
        "    popq %rsi\n    popq %rdi\n    popq %rbx\n    popq %rbp\n"
        "    ret\n");
#elif defined(__x86_64__)
#define KEPT_BYTES 48u
__asm__(".text\n.p2align 4\n.globl " SYMBOL "\n" SYMBOL ":\n"
        "    pushq %rbp\n    pushq %rbx\n    pushq %r12\n    pushq %r13\n    pushq %r14\n    pushq %r15\n"
        "    movq %rsp, (%rdi)\n"
        "    movq %rsi, %rsp\n"
        "    popq %r15\n    popq %r14\n    popq %r13\n    popq %r12\n    popq %rbx\n    popq %rbp\n"
        "    ret\n");
#else
#define KEPT_BYTES 176u
#define RETURN_AT  88u                      /* x30 */
__asm__(".text\n.p2align 4\n.globl " SYMBOL "\n" SYMBOL ":\n"
        "    sub sp, sp, #176\n"
        "    stp x19, x20, [sp]\n    stp x21, x22, [sp, #16]\n    stp x23, x24, [sp, #32]\n"
        "    stp x25, x26, [sp, #48]\n    stp x27, x28, [sp, #64]\n    stp x29, x30, [sp, #80]\n"
        "    stp d8, d9, [sp, #96]\n    stp d10, d11, [sp, #112]\n    stp d12, d13, [sp, #128]\n    stp d14, d15, [sp, #144]\n"
        "    mov x9, sp\n    str x9, [x0]\n"
        "    mov sp, x1\n"
        "    ldp x19, x20, [sp]\n    ldp x21, x22, [sp, #16]\n    ldp x23, x24, [sp, #32]\n"
        "    ldp x25, x26, [sp, #48]\n    ldp x27, x28, [sp, #64]\n    ldp x29, x30, [sp, #80]\n"
        "    ldp d8, d9, [sp, #96]\n    ldp d10, d11, [sp, #112]\n    ldp d12, d13, [sp, #128]\n    ldp d14, d15, [sp, #144]\n"
        "    add sp, sp, #176\n"
        "    ret\n");
#endif

/* ---- the game's --------------------------------------------------------------------------------------- */

/* As much room as a program's main thread has elsewhere. Only what is touched takes memory. Below it is some that
 * nobody may touch. */
#define STACK_BYTES (8u << 20)
#define GUARD_BYTES 65536u

static uint8_t *area;                       /* its lowest byte */
static uint8_t *top;                        /* and the end */
static void *game_at, *host_at;             /* where each stack was left */
static volatile int on_it, is_over, begins_again;
static kr_ctx *game;
static uint32_t entry;
static void (*errand)(void *arg);           /* for the other stack, before the game goes on */
static void *errand_arg;

static void begin(void) {
    if (entry) kr_call(game, entry);
    else kr_go_on(game);
    is_over = 1;
    kr_stack_switch(&game_at, host_at);
    abort();
}

/* What kr_stack_switch would have left there if it had been called just before begin's first instruction */
static void prepare(void) {
#if defined(__x86_64__)
#ifdef _WIN32
    uint8_t *called_at = top - 40;          /* where begin finds its own return address: a function may use 32 bytes above that */
#else
    uint8_t *called_at = top - 8;
#endif
    uint8_t *at = called_at - 8 - KEPT_BYTES;
    memset(at, 0, (size_t)(top - at));
    void (*first)(void) = begin;
    memcpy(called_at - 8, &first, sizeof first);
#ifdef _WIN32
    uint8_t *stack[3] = {top, area + GUARD_BYTES, area};
    memcpy(at + 160, stack, sizeof stack);
#endif
#else
    uint8_t *at = top - KEPT_BYTES;
    memset(at, 0, KEPT_BYTES);
    void (*first)(void) = begin;
    memcpy(at + RETURN_AT, &first, sizeof first);
#endif
    game_at = at;
}

static int make_room(void) {
    if (area) return 1;
#ifdef _WIN32
    DWORD before;
    uint8_t *at = VirtualAlloc(NULL, STACK_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!at) return 0;
    if (!VirtualProtect(at, GUARD_BYTES, PAGE_NOACCESS, &before)) {
        VirtualFree(at, 0, MEM_RELEASE);
        return 0;
    }
#else
    uint8_t *at = mmap(NULL, STACK_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) return 0;
    if (mprotect(at, GUARD_BYTES, PROT_NONE)) {
        munmap(at, STACK_BYTES);
        return 0;
    }
#endif
    area = at;
    top = at + STACK_BYTES;
    return 1;
}

/* At a safe point: whoever wants them is on the other stack. Returns 0 if the game is not on its own. */
static int leave(void) {
    if (!on_it) return 0;
    kr_stack_switch(&game_at, host_at);
    return 1;
}

static void run_errand(void (*fn)(void *arg), void *arg) {
    if (!on_it) {
        fn(arg);
        return;
    }
    errand = fn;
    errand_arg = arg;
    kr_stack_switch(&game_at, host_at);
}

/* ---- in a checkpoint, and in a snapshot --------------------------------------------------------------- */

/* What is on the stack, and with C that waits, each page of main RAM that it may still write to through a pointer it
 * already has (EDIT in kr_port.h), and which of the routines that are running has it. Those pages count as written from
 * here on. */
#define PAGES (sizeof kr_port_held / sizeof kr_port_held[0])

struct held_page { uint16_t page, depth; };

struct kept {
    uint8_t *bytes, *at;                    /* what is on the stack and where, then what follows */
    unsigned depth, held, shown, waits, calls, here;
    uint32_t outermost, stack;
};

static size_t bytes_of(const struct kept *k) { return (size_t)(top - k->at); }
/* The routines' entries come first, so everything lies as it has to: the stack is a whole number of words. */
static uint32_t *running_of(const struct kept *k) { return (uint32_t *)(void *)(k->bytes + bytes_of(k)); }
static struct held_page *held_of(const struct kept *k) { return (struct held_page *)(void *)(running_of(k) + k->depth); }

static void *room_for(size_t size) {
    void *room = malloc(size);
    if (room) return room;
    fprintf(stderr, "katana-recomp: out of memory for what is on the game's stack\n");
    abort();
}

static void keep(void *user, uint8_t *out) {
    (void)user;
    struct kept k = {.at = game_at, .depth = kr_port_depth, .shown = kr_port_shown, .waits = kr_port_waits, .calls = kr_call_depth,
                     .here = kr_call_here, .outermost = kr_port_outermost, .stack = kr_port_stack};
    static struct held_page held[PAGES];
    for (unsigned page = 0; k.depth && page < PAGES; page++) {
        const kr_port_holder *h = &kr_port_held[page];
        if (!h->entry || h->depth >= k.depth || kr_port_running[h->depth] != h->entry) continue;
        held[k.held++] = (struct held_page){(uint16_t)page, (uint16_t)h->depth};
        kr_ram_pages[page] = 1;
    }
    k.bytes = room_for(bytes_of(&k) + k.depth * sizeof *kr_port_running + k.held * sizeof *held);
    memcpy(k.bytes, k.at, bytes_of(&k));
    if (k.depth) memcpy(running_of(&k), kr_port_running, k.depth * sizeof *kr_port_running);
    if (k.held) memcpy(held_of(&k), held, k.held * sizeof *held);
    memcpy(out, &k, sizeof k);
}

static void back(void *user, const uint8_t *in) {
    (void)user;
    struct kept k;
    memcpy(&k, in, sizeof k);
    memcpy(k.at, k.bytes, bytes_of(&k));
    game_at = k.at;
    kr_port_depth = k.depth;
    kr_port_shown = k.shown;
    kr_port_waits = k.waits;
    kr_port_outermost = k.outermost;
    kr_port_stack = k.stack;
    kr_call_depth = k.calls;
    kr_call_here = k.here;
    /* The same routines are running as then, and what others have been given since is theirs no more: entries go on
     * counting, so none that comes has the number of one before. */
    if (k.depth) memcpy(kr_port_running, running_of(&k), k.depth * sizeof *kr_port_running);
    for (unsigned i = 0; i < k.held; i++) {
        struct held_page h = held_of(&k)[i];
        kr_port_held[h.page] = (kr_port_holder){h.depth, kr_port_running[h.depth]};
        kr_ram_pages[h.page] = 1;
    }
}

static void drop(void *user, const uint8_t *in) {
    (void)user;
    struct kept k;
    memcpy(&k, in, sizeof k);
    free(k.bytes);
}

/* A snapshot can be loaded by another process, where the same functions are at other addresses. So there is none
 * while C waits that is still needed (kr_state_save), and if C waits where one is loaded, that is left behind. */
static size_t no_size(void *user) { (void)user; return 0; }
static void no_save(void *user, uint8_t *out) { (void)user; (void)out; }
static int loaded(void *user, const uint8_t *in, size_t size, int apply) {
    (void)user;
    (void)in;
    (void)size;
    if (apply && kr_port_depth) {
        begins_again = 1;
        kr_port_depth = kr_port_shown = kr_port_waits = 0;
    }
    return 1;
}

/* ---- running ---------------------------------------------------------------------------------------------- */

int kr_stack_register_state(void) {
    if (!make_room()) return 0;
    kr_state_part("stack", &(kr_state_code){no_size, no_save, loaded, NULL}, KR_STATE_REWIND_ONLY);
    kr_state_part_keep("stack", &(kr_state_keep){sizeof(struct kept), keep, back, drop});
    return 1;
}

void kr_run(kr_ctx *c, uint32_t at) {
    if (!area || on_it) {
        kr_call(c, at);
        return;
    }
    kr_safe_point_stack(leave, run_errand);
    game = c;
    entry = at;
    is_over = begins_again = 0;
    prepare();
    for (;;) {
        on_it = 1;
        kr_stack_switch(&host_at, game_at);
        on_it = 0;
        if (is_over) break;
        if (errand) {
            void (*fn)(void *) = errand;
            errand = NULL;
            fn(errand_arg);
            continue;
        }
        kr_safe_point_now(c);
        if (begins_again) {
            begins_again = 0;
            entry = 0;
            prepare();
        }
    }
    kr_safe_point_stack(NULL, NULL);
}

#endif
