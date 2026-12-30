/* Save states and safe points (docs/state.md).
 *
 * Generated code keeps every guest register in kr_ctx and nothing of the guest's in its
 * own C frames across a call: after an interrupt the runtime already unwinds the host's
 * stack to the outermost kr_call and goes on from c->resume, the guest's return
 * addresses on the guest's stack carrying it back up. A safe point is such a moment:
 * nothing generated is on the host's stack, and the guest is wholly described by its
 * context, its memories and its devices. A snapshot taken there can be restored at any
 * other safe point of the same build, in this process or a later one.
 *
 * With safe points on, the runtime takes one after each vertical blank: the first time
 * an event falls at a poll it can resume (the generated continuation of a loop's back
 * edge, or where an interrupt returns) while only the outermost kr_call is open, so not
 * in an interrupt handler or in a native library's call into the game. Resuming there is
 * exactly what the poll would have done, so turning safe points on does not change a run.
 *
 * A routine written in C (kr_port.h) does keep something on the host's stack. A game that has a
 * stack of its own (kr_run) can have safe points while such a routine waits, too: a rewind
 * checkpoint keeps that stack. In others they wait until the routine has returned.
 *
 * The state is made of parts, each registered by the module that owns it: a block is
 * copied as it is, and a part with code saves and loads itself. Parts marked GAME are
 * what the game can observe, and are what kr_state_hash covers; HOST parts (the mixer's
 * voices, a front end's counters) are restored too but not hashed. A part that is only good for
 * going back in this very run is marked REWIND_ONLY: it is in no snapshot. C that stands for a game's own can keep something in a
 * block like that which the game does not know of.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_STATE_H
#define KR_STATE_H

#include "kr/kr.h"

#include <stddef.h>
#include <stdint.h>

/* FILE_ONLY is for presentation data in a disk snapshot. It participates
 * in neither per-frame hashing nor the in-memory checkpoint ring.
 * NOT_ASIDE: what is done aside (kr_state_aside) leaves this alone, so it need not be put back. */
enum { KR_STATE_GAME = 1u, KR_STATE_HOST = 2u, KR_STATE_REWIND_ONLY = 4u, KR_STATE_MEMORY = 8u,
       KR_STATE_FILE_ONLY = 16u, KR_STATE_NOT_ASIDE = 32u };

/* A block: size bytes at data, fixed for the run. Registering a name again replaces it. */
void kr_state_block(const char *name, void *data, size_t size, unsigned flags);

/* A block whose writers say which of its pages they wrote: pages holds a byte per
 * KR_STATE_PAGE bytes, set to nonzero by every store to that page (kr.h's write functions,
 * and the runtime where it copies into the block itself). Rewind checkpoints copy only those
 * pages and clear the bytes; snapshots and fingerprints treat it as any block. size is a
 * whole number of pages. */
#define KR_STATE_PAGE 4096u
void kr_state_block_pages(const char *name, void *data, size_t size, unsigned flags, uint8_t *pages);

/* A part with code: its size may change, and it may hold what cannot be copied as it is
 * (a pointer: save writes none, and load keeps its own). load gets exactly what save wrote,
 * first with apply 0, to say whether it can take it (1) or not (0), then, if every part
 * can, with apply 1 to take it. A REWIND_ONLY part is told that a snapshot has been loaded by a
 * call with no bytes and apply 1. */
typedef struct {
    size_t (*size)(void *user);
    void (*save)(void *user, uint8_t *out);
    int (*load)(void *user, const uint8_t *in, size_t size, int apply);
    void *user;
} kr_state_code;
void kr_state_part(const char *name, const kr_state_code *code, unsigned flags);

/* For a part with code that would copy much at every rewind checkpoint (below), most of it
 * unchanged since the last: what goes into a checkpoint instead of what save writes. keep
 * writes size bytes that stand for the part as it is now, and back puts it back to that; drop
 * says that a checkpoint with such bytes is gone. From keep to drop the part has to leave alone
 * whatever the bytes refer to. Both keep and back come after the blocks with pages, whose marks are
 * cleared then: they may mark some again. Snapshots and fingerprints use save and load as before. */
typedef struct {
    size_t size;
    void (*keep)(void *user, uint8_t *out);
    void (*back)(void *user, const uint8_t *in);
    void (*drop)(void *user, const uint8_t *in);
} kr_state_keep;
void kr_state_part_keep(const char *name, const kr_state_keep *keep);      /* of a part registered already */

/* Call fn at every safe point from now on (one after each vertical blank), or none with
 * NULL. It runs with nothing generated on the host's stack and may save, load or hash. */
typedef void (*kr_safe_point_fn)(kr_ctx *c, void *user);
void kr_safe_points(kr_safe_point_fn fn, void *user);

/* kr_call(c, entry), for a whole game: on a stack of its own if kr_stack_register_state has made one,
 * which returns whether it could (kr_stack.c has code for the usual processors), or else on this one. */
int kr_stack_register_state(void);
void kr_run(kr_ctx *c, uint32_t entry);
/* fn(arg) on the other stack, which is the one a graphics driver knows: a front end's hooks (kr_host.h) run there. */
void kr_on_host_stack(void (*fn)(void *arg), void *arg);
/* Two players compare fingerprints at safe points, so these have to be at the same places in the C of a port as
 * well (kr_net.h). One more with every change to where they are, to what C leaves behind, or to what a fingerprint takes
 * for the same (3: 0/0 with a sign and without). */
#define KR_SAFE_POINT_RULES 3u

/* At a safe point only. A snapshot is the context and every part, with their names; the
 * order parts were registered in does not matter. There is none while a routine in C waits that
 * another process would need to go on: kr_state_can_save says so. */
size_t kr_state_size(void);
static inline int kr_state_can_save(void) { return kr_port_depth == kr_port_shown; }
size_t kr_state_save(const kr_ctx *c, uint8_t *out, size_t size);   /* bytes written; 0 if size is short or there can be none */
/* The same where C may wait: calls save(c), for that to use kr_state_save, at once or else at the next place where the C
 * itself can be done without (CAN_SAVE in kr_port.h). Returns 1 if it has. After 0 ask again at every safe point until
 * then: the C may return first. */
int kr_state_save_soon(kr_ctx *c, void (*save)(kr_ctx *c));
/* 1 if loaded. 0 if it is not a snapshot of the parts registered now (another build or
 * other options) or not of a safe point: then nothing has changed. */
int kr_state_load(kr_ctx *c, const uint8_t *in, size_t size);
/* A 64-bit fingerprint of the context and the parts with any of flags set. */
uint64_t kr_state_hash(const kr_ctx *c, unsigned flags);
/* A fingerprint of what the game may still read as it enters a routine: all it can observe but
 * the registers a routine need not keep, its arguments among them, what the last interrupt left
 * in its own, and KR_STATE_STACK bytes of stack below the stack pointer. A routine written in C
 * leaves something else there than the recompiled one (kr_port.h). `without` names other parts of
 * main memory to leave out, by offset: say, where a task's registers are kept while another runs. With KR_STATE_MEMORY
 * in flags it is only of the context, main memory and the operand cache's, and not of any device: for a game on libraries
 * of its own time and one on native ones, which do not use the devices. */
#define KR_STATE_STACK 0x8000u
#define KR_STATE_RANGES 128u
typedef struct { uint32_t from, to; } kr_state_range;
uint64_t kr_state_hash_live(const kr_ctx *c, const kr_state_range *without, unsigned count, unsigned flags);

/* Rewinding, for rollback (docs/state.md#rewinding): checkpoints in memory, each costing
 * the pages written since the one before and the parts without pages. kr_state_ring keeps
 * the newest depth of them from now on (0 stops, and frees them); registering a part, or
 * loading a snapshot, drops those kept. At a safe point, kr_state_checkpoint takes one
 * (ids must rise; 1 if taken) and kr_state_rewind goes back to the one with that id, as a
 * load would, dropping the newer ones (1 if done; 0 if it is not kept, and then nothing
 * changes). kr_state_verify_pages(1) makes each checkpoint compare every page that was not
 * marked as written, which is slow: kr_state_unmarked() counts those found changed, a
 * missing mark in some writer (they are still kept correctly). It also has everything that was done
 * aside looked at afterwards: a part that is not as it was before is counted there too. */
int kr_state_ring(unsigned depth);
int kr_state_checkpoint(const kr_ctx *c, uint64_t id);
int kr_state_rewind(kr_ctx *c, uint64_t id);
unsigned kr_state_kept(void);                        /* how many checkpoints */
uint64_t kr_state_kept_id(unsigned i);               /* the id of the ith, oldest first */
void kr_state_verify_pages(int on);
unsigned long kr_state_unmarked(void);
/* For the owners of other parts that keep track of what was written: whether pages are being
 * checked, and a place found written without being noted, to count. */
int kr_state_verifying(void);
void kr_state_unmarked_found(const char *where, size_t offset);

/* Aside (docs/state.md#aside): fn(c, user) runs, and then everything is as it was before, the context, the memories and all
 * other parts, to the last byte. So a port can draw a picture once more in another way than the game does (kr_picture.h), or
 * see what comes of something, and neither the game nor a snapshot nor another player can tell.
 *
 * fn may do whatever the game does at that point. If it waits, time goes by for it and what happens by itself happens
 * (kr_console.h), but the host hears nothing of that: no frame is shown, nothing sounds, no safe point comes, and what is saved
 * to a memory unit is not there afterwards. kr_aside (kr.h) says meanwhile which time this is, counted from 1, for whoever keeps
 * something outside the state.
 *
 * Returns 1 if it has been done. 0: something is being done aside already, there is not enough memory, or this is not a native
 * build. The stores of recompiled code do not look whether they have to keep a page first. */
int kr_state_aside(kr_ctx *c, void (*fn)(kr_ctx *c, void *user), void *user);

/* For the runtime. The core says how to tell a place to stop: whether a continuation
 * resumes exactly at a guest address. A vertical blank asks for a safe point; an event at a
 * poll at pc may give one; the outermost kr_call, or whatever has called generated code from C,
 * reports reaching it before it goes on. */
extern unsigned kr_call_depth;      /* how many kr_calls are open */
extern unsigned kr_call_here;       /* and how many there are at the innermost of those places: nothing between may be left */
void kr_safe_point_core(int (*resumable)(uint32_t pc));
extern int kr_safe_point_due;
void kr_safe_point_offer(kr_ctx *c, uint32_t pc);
void kr_safe_point_reached(kr_ctx *c);
/* While the game is on a stack of its own: leave goes to the other one, where kr_run calls the function
 * of kr_safe_points, and returns 1 when the game goes on. errand calls a function there. */
void kr_safe_point_stack(int (*leave)(void), void (*errand)(void (*fn)(void *arg), void *arg));
void kr_safe_point_now(kr_ctx *c);
void kr_go_on(kr_ctx *c);           /* as the outermost kr_call goes on after an interrupt: at c->resume */

#endif
