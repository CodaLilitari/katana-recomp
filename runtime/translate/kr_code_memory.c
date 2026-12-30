/* katana-recomp: memory that can be run. Every system wants to be asked in its own way, and none lets a program write to it at the
 * same time. In a file of its own, since windows.h has names that others here use as well.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE                                 /* for MAP_ANONYMOUS, */
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE                                /* and there MAP_JIT */
#endif
#include "kr_code_memory.h"

#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

uint8_t *kr_made_executable(const void *code, size_t bytes) {
#ifdef _WIN32
    DWORD before;
    void *at = VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!at) return NULL;
    memcpy(at, code, bytes);
    if (!VirtualProtect(at, bytes, PAGE_EXECUTE_READ, &before)) return NULL;
    FlushInstructionCache(GetCurrentProcess(), at, bytes);
#elif defined(__APPLE__) && defined(__aarch64__)
    void *at = mmap(NULL, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (at == MAP_FAILED) return NULL;
    pthread_jit_write_protect_np(0);
    memcpy(at, code, bytes);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(at, bytes);
#else
    void *at = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) return NULL;
    memcpy(at, code, bytes);
    if (mprotect(at, bytes, PROT_READ | PROT_EXEC)) return NULL;
    __builtin___clear_cache((char *)at, (char *)at + bytes);
#endif
    return at;
}
