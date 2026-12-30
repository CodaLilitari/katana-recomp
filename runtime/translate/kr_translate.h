/* katana-recomp: a program that has the recompiler in it.
 *
 * tools/recompile.py makes C from a game's executable, and that C is made from the game: nobody may pass it on, nor a program that was
 * built from it. So whoever wants to play such a program has to build it, with a compiler. With this a program can be passed on that
 * has nothing of the game in it. It translates the executable from the player's own disc as it starts, all of it at once, into code
 * for the computer that it runs on. That takes a moment and no compiler, and what comes out does the same as the C would: the same
 * functions, the same virtual time, the same places to go on at, so the same fingerprints (docs/translate.md).
 *
 * Build with -DKR_TRANSLATES. tools/play.py --translate and tools/headless.py --translate do.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_TRANSLATE_H
#define KR_TRANSLATE_H

#include "kr/kr.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Translates an executable that begins with its first function and is loaded at `base`. It has to be in main memory already. Calls of
 * the routines in `replaced` go to C instead, as with --overrides. After that kr_fn_table and kr_continuation_table have everything.
 * Returns 0 if that cannot be done here, and kr_translate_error says why. */
int kr_translate(const uint8_t *data, uint32_t bytes, uint32_t base, const kr_fn_entry *replaced, uint32_t replaced_count);
const char *kr_translate_error(void);

/* Does what the game's own routine does, also if it has been replaced */
void kr_translated(kr_ctx *c, uint32_t address);

/* The routines that a build has in C, by address. The build tools write this from its --overrides. */
extern const kr_fn_entry kr_replaced[];
extern const uint32_t kr_replaced_count;

/* The C that translated code calls, by m_function (kr_machine.h) */
extern const void *const kr_translate_c[];

#ifdef __cplusplus
}
#endif
#endif
