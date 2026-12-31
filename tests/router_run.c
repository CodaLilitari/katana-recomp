/* kr_router.c by itself, for tests/test_router.py, which plays the router. Takes a port, then what to do: open, renew and close, in any
 * order. "wait" waits for a line, stop=MS has it told to give up after that time, and from=ADDRESS names the one to open the port for.
 * Prints how it stands after each. After close that is "open" if the router has confirmed it. "inside" prints this machine's address and
 * whether everybody can reach that.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_router.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
static unsigned long long now(void) { return GetTickCount64(); }
#else
static unsigned long long now(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (unsigned long long)t.tv_sec * 1000u + (unsigned long long)t.tv_nsec / 1000000u;
}
#endif

static unsigned long long stop_at;
static int shall_stop(void *user) { (void)user; return stop_at && now() >= stop_at; }

int main(int argc, char **argv) {
    static const char *const names[] = {"open", "behind", "refused", "off", "silent", "offline", "stopped"};
    static kr_router r;
    const char *address = NULL;
    for (int i = 2; i < argc; i++) {
        kr_router_result result = KR_ROUTER_OPEN;
        unsigned long long began = now();
        if (!strncmp(argv[i], "stop=", 5)) { stop_at = now() + strtoull(argv[i] + 5, NULL, 10); continue; }
        if (!strncmp(argv[i], "from=", 5)) { address = argv[i] + 5; continue; }
        if (!strcmp(argv[i], "inside")) {
            char inside[16];
            int is_public = kr_router_inside(inside);
            printf("%s %d\n", inside, is_public);
            continue;
        }
        if (!strcmp(argv[i], "wait")) { if (getchar() == EOF) return 1; continue; }
        if (!strcmp(argv[i], "open"))
            result = kr_router_open(&r, (unsigned short)atoi(argv[1]), address, "Afterglow <v1> & more, a name that goes on", shall_stop, NULL);
        else if (!strcmp(argv[i], "renew")) result = kr_router_renew(&r);
        else if (!kr_router_close(&r)) result = KR_ROUTER_SILENT;
        printf("%s: %s how=%s inside=%s outside=%s:%u lasts=%u ms=%llu gateway=%u.%u.%u.%u why=%s\n", argv[i], names[result], r.how, r.inside,
               r.outside, (unsigned)r.outside_port, (unsigned)r.lasts, now() - began, (unsigned)(r.gateway >> 24), (unsigned)(r.gateway >> 16 & 255u),
               (unsigned)(r.gateway >> 8 & 255u), (unsigned)(r.gateway & 255u), r.why);
        fflush(stdout);
    }
    return 0;
}
