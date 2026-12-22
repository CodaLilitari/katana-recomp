#!/usr/bin/env python3
"""Where a play build's time goes, by function (Linux, GCC or Clang, nm).

    python -B tools/profile_play.py KR_PLAY [--top N] -- [the player's own arguments]

runs the player and samples its main thread, which runs the game and sends the drawing, as that
thread uses processor time (the kernel gives a sample every 1 to 4 ms of it). It then prints the
share of each function, with the generated ones, the game's own code, first together and then the
busiest of them by address. Frames that a rollback plays again are counted apart from the others,
since they are what a slow line costs; `--rollback-check 8` among the player's arguments makes
plenty of them (docs/online.md#is-this-pc-quick-enough). For example, from a state saved in a level:

    python -B tools/profile_play.py kr_play -- disc.chd --load-state level.state --frames 4650 \\
        --unthrottled --mute --rollback-check 8

The player has to have its symbols (tools/play.py leaves them in). Without a display it runs under
xvfb-run, if that is installed.
"""

import argparse
import bisect
from collections import Counter
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

SAMPLER = r"""
#define _GNU_SOURCE
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#define MOST (1u << 21)
static uint64_t *seen; static volatile uint32_t count; static const volatile int *again; static uintptr_t base; static timer_t timer;
static void sample(int s, siginfo_t *i, void *u) {
    (void)s; (void)i;
#if defined(__x86_64__)
    uint64_t pc = (uint64_t)((ucontext_t *)u)->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    uint64_t pc = ((ucontext_t *)u)->uc_mcontext.pc;
#endif
    if (count < MOST) seen[count++] = pc | (uint64_t)(again && *again) << 63;
}
static int first(struct dl_phdr_info *i, size_t n, void *to) { (void)n; *(uintptr_t *)to = i->dlpi_addr; return 1; }
__attribute__((constructor)) static void begin(void) {
    const char *target = getenv("KR_PROFILE_TARGET"), *flag = getenv("KR_PROFILE_AGAIN");
    char exe[4096] = "";
    if (!target || readlink("/proc/self/exe", exe, sizeof exe - 1) <= 0 || strcmp(exe, target)) return;    /* xvfb-run's own programs */
    dl_iterate_phdr(first, &base);
    if (flag && *flag) again = (const int *)(base + strtoul(flag, NULL, 16));
    if (!(seen = calloc(MOST, sizeof *seen))) return;
    struct sigaction a = {.sa_sigaction = sample, .sa_flags = SA_SIGINFO | SA_RESTART};
    sigaction(SIGPROF, &a, NULL);
    struct sigevent e = {.sigev_notify = SIGEV_THREAD_ID, .sigev_signo = SIGPROF};
    e._sigev_un._tid = (int)syscall(SYS_gettid);
    timer_create(CLOCK_THREAD_CPUTIME_ID, &e, &timer);
    timer_settime(timer, 0, &(struct itimerspec){{0, 1000000}, {0, 1000000}}, NULL);
}
__attribute__((destructor)) static void end(void) {
    if (!seen) return;
    timer_delete(timer);
    FILE *out = fopen(getenv("KR_PROFILE_OUT"), "w"), *maps = fopen("/proc/self/maps", "r");
    char line[4096];
    if (!out) return;
    fprintf(out, "%lx\n", (unsigned long)base);
    while (maps && fgets(line, sizeof line, maps)) if (strstr(line, "r-xp")) fputs(line, out);
    fprintf(out, "samples\n");
    for (uint32_t i = 0; i < count; i++) fprintf(out, "%d %lx\n", (int)(seen[i] >> 63), (unsigned long)(seen[i] << 1 >> 1));
    fclose(out);
}
"""


def symbols(player):
    """(address, size, name) of each function, in order, and the address of the player's flag for frames played again."""
    functions, again = [], None
    for line in subprocess.run(["nm", "-n", "-S", player], check=True, capture_output=True, text=True).stdout.splitlines():
        fields = line.split()
        if len(fields) == 4 and fields[2] in "tTwW":
            functions.append((int(fields[0], 16), int(fields[1], 16), fields[3]))
        elif len(fields) == 4 and fields[3] == "again" and fields[2] in "bB":
            again = fields[0]
    return functions, again


def report(path, functions, top):
    head, _, samples = path.read_text(encoding="utf-8", errors="replace").partition("samples\n")
    head = head.splitlines()
    base, starts = int(head[0], 16), [start for start, *_ in functions]
    modules = []
    for line in head[1:]:
        fields = line.split(maxsplit=5)
        low, high = (int(x, 16) for x in fields[0].split("-"))
        modules.append((low, high, Path(fields[5]).name if len(fields) > 5 else "?"))

    def name(pc):
        at = bisect.bisect_right(starts, pc - base) - 1
        if at >= 0 and pc - base < starts[at] + functions[at][1]:
            return functions[at][2]
        return next((f"[{module}]" for low, high, module in modules if low <= pc < high), "[?]")

    known, counts = {}, {"0": Counter(), "1": Counter()}
    for line in samples.splitlines():
        kind, pc = line.split()
        if pc not in known:
            known[pc] = name(int(pc, 16))
        counts[kind][known[pc]] += 1
    for kind, title in (("1", "Frames played again"), ("0", "Everything else")):
        total = sum(counts[kind].values())
        if not total:
            continue
        game = {n: k for n, k in counts[kind].items() if re.match(r"f_[0-9a-f]{8}", n)}
        rest = Counter({n: k for n, k in counts[kind].items() if n not in game})
        rest["the game's own code"] = sum(game.values())
        print(f"{title}: {total} samples")
        for n, k in rest.most_common(top):
            print(f"  {100 * k / total:5.1f}%  {n}")
        print("  of the game's own code:", ", ".join(f"{n} {100 * k / total:.1f}%" for n, k in Counter(game).most_common(8)))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("player", type=Path, help="a play build with its symbols")
    parser.add_argument("--top", type=int, default=25, help="how many functions to list (default 25)")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("arguments", nargs="*", help="the player's own arguments, after --")
    args = parser.parse_args()
    if not sys.platform.startswith("linux"):
        parser.error("this samples a Linux program")
    player = args.player.resolve(strict=True)
    functions, again = symbols(player)
    if not functions:
        parser.error(f"{player} has no symbols")
    wrapper = []
    if not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")) and shutil.which("xvfb-run"):
        wrapper = ["xvfb-run", "-a", "-s", "-screen 0 1280x960x24"]
    with tempfile.TemporaryDirectory(prefix="kr-profile-") as tmp:
        source, library, out = Path(tmp) / "sampler.c", Path(tmp) / "sampler.so", Path(tmp) / "samples.txt"
        source.write_text(SAMPLER, encoding="ascii")
        subprocess.run([args.cc, "-O2", "-shared", "-fPIC", source, "-o", library, "-lrt"], check=True)
        settings = {"LD_PRELOAD": library, "KR_PROFILE_TARGET": player, "KR_PROFILE_OUT": out, "KR_PROFILE_AGAIN": again or ""}
        status = subprocess.run([*wrapper, "env", *(f"{k}={v}" for k, v in settings.items()), player, *args.arguments]).returncode
        if not out.is_file():
            sys.exit(f"the player ended with status {status} and left no samples")
        report(out, functions, args.top)
    sys.exit(status)


if __name__ == "__main__":
    main()
