#!/usr/bin/env python3
"""Two machines playing online with rollback, on paper: how smooth a line and a machine let it be.

    python -B tools/model_rollback.py --line 100:30 --frame 2.4 --draw 1.6
    python -B tools/model_rollback.py --line 60:10 --frame 4 --other 1.5 --delay 3

plays 1,200 frames (20 seconds) between two machines on a made-up clock, by the rules of
runtime/play/kr_play.c, kr_net.c and kr_pace.h: what is sent and when, when a guess turns out
wrong, how far a machine goes back, when it waits, holds back or gives time up, and when each
picture comes. Nothing of a game runs; a frame is only what it costs. Both players steer on
every frame, so that every guess is wrong, which is the worst there is. Each result is the mean
of eight runs with other chances on the line, and both machines.

It is for trying a rule, a delay or a slower machine before building anything. --rules before
is how it was until 22 December 2026: back again at once for every reading that came while
frames were played again, 4 ms made up for, time kept by single readings, and pictures shown as
they were ready. docs/speed.md#a-smooth-line has what came of it, and how close it was.
"""

import argparse
import heapq
import random

FRAME = 1000 / 60               # ms
HOLD, LATE, EASE = 3.0, 4.0, 0.05       # KR_PACE_HOLD, KR_PACE_LATE, KR_PACE_EASE
FRAMES, WINDOW = 1200, 8


class Machine:
    """One player's machine. run() yields wherever the other could have done something meanwhile."""

    def __init__(self, line, chance, delay, frame, draw, start, new):
        self.line, self.chance, self.delay, self.cost, self.draw, self.new = line, chance, delay, frame, draw, new
        self.now, self.inbox, self.sent, self.last_due = start, [], 0, 0.0
        self.known = self.compared = delay      # the other's readings: in, and played with
        self.newest_at, self.acked, self.rtt, self.lead = 0.0, delay, 0.0, 0.0
        self.given, self.shown, self.rollbacks, self.again, self.stall = {}, [], 0, 0, 0.0
        self.held = self.lost = self.evened = self.ready = 0

    def poll(self):
        while self.inbox and self.inbox[0][0] <= self.now:
            _, _, known, ack = heapq.heappop(self.inbox)
            if known > self.known:
                self.known, self.newest_at = known, self.now
            if ack > self.acked:
                took = self.now - self.given[ack]
                self.rtt, self.acked = (7 * self.rtt + took) / 8 if self.rtt else took, ack

    def send(self, reading):
        """A packet arrives whole or not at all, in the order sent; it has every reading not acknowledged."""
        lag, jitter, loss = self.line
        self.last_due = max(self.last_due, self.now + lag + self.chance.random() * jitter)
        self.sent += 1
        if self.chance.random() >= loss:
            heapq.heappush(self.other.inbox, (self.last_due, self.sent, reading, self.known))

    def play(self):
        self.now += self.cost * self.chance.gauss(1, 0.12)

    def run(self):
        deadline = 0.0
        for frame in range(1, FRAMES + 1):
            self.given[frame + self.delay] = self.now
            self.poll()
            self.send(frame + self.delay)
            while frame > self.known + WINDOW:
                self.now += 0.5
                yield
                self.poll()
            if self.rtt and self.known > self.delay:
                there = self.known - self.delay + (self.rtt / 2 + self.now - self.newest_at) / FRAME
                self.lead += (frame - there - self.lead) / (32 if self.new else 1)
                if self.lead > 1:
                    deadline, self.lead, self.held = deadline + HOLD, self.lead - HOLD / FRAME, self.held + 1
            if self.new and deadline:                   # pictures on an even beat (kr_pace_even)
                ready = min(max(0, self.now - deadline + FRAME), FRAME)
                self.ready = max(ready, self.ready - EASE)
                self.now, self.evened = self.now + self.ready - ready, self.evened + self.ready - ready
            self.shown.append(self.now)
            self.now += 0.3
            yield
            if deadline:
                self.now = max(self.now, deadline)
                late = self.now - deadline
                if late > (FRAME if self.new else LATE):
                    self.lost, deadline = self.lost + late, self.now + FRAME
                else:
                    deadline += FRAME
            else:
                deadline = self.now + FRAME
            yield
            self.poll()                                 # the safe point: what has come, and the frames since a wrong guess
            began, corrected = self.now, False
            while self.compared < min(self.known, frame) and not (corrected and self.new):
                first, corrected = self.compared + 1, True
                self.compared = min(self.known, frame)
                self.rollbacks, self.again, self.now = self.rollbacks + 1, self.again + frame + 1 - first, self.now + 0.3
                for f in range(first, frame + 1):
                    if f <= self.known:
                        self.compared = max(self.compared, f)       # in by now: played with it, not with a guess
                    self.play()
                    yield
                    self.poll()
            self.stall = max(self.stall, self.now - began)
            self.play()
            self.now += self.draw
            yield


def match(line, delay, frames, draw, new, seed):
    chance = random.Random(seed)
    a, b = (Machine(line, chance, delay, cost, draw, start, new)
            for cost, start in zip(frames, (1000.0, 1000.0 + line[0] + line[1] / 2)))     # the host starts first
    a.other, b.other = b, a
    runs = {a: a.run(), b: b.run()}
    while runs:
        machine = min(runs, key=lambda m: m.now)
        if next(runs[machine], runs) is runs:           # it has played its last frame
            del runs[machine]
    return a, b


def results(line=(60, 10, 0), delay=2, frames=(2.4, 2.4), draw=1.6, new=True, runs=8):
    """What a player sees and what it takes: means by machine, but for the longest of each."""
    machines = [m for seed in range(runs) for m in match(line, delay, frames, draw, new, seed)]
    late = [[b - a - FRAME for a, b in zip(m.shown, m.shown[1:]) if b - a > FRAME + LATE] for m in machines]
    mean = lambda values: sum(values) / len(machines)
    return {"late": mean(map(len, late)), "very_late": mean(sum(by > FRAME / 2 for by in m) for m in late),
            "latest": max(max(m, default=0) for m in late), "evened": mean(m.evened for m in machines) / FRAMES,
            "lost": mean(m.lost for m in machines), "stall": max(m.stall for m in machines),
            "rollbacks": mean(m.rollbacks for m in machines), "again": mean(m.again for m in machines),
            "held": mean(m.held for m in machines)}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--line", default="60:10", help="ms each way and up to how many more, as KR_NET_LAG (default 60:10)")
    parser.add_argument("--loss", type=float, default=0, help="per cent of the packets that never arrive")
    parser.add_argument("--delay", type=int, default=2, help="the input delay in frames (default 2)")
    parser.add_argument("--frame", type=float, default=2.4, help="ms for a frame played again (default 2.4)")
    parser.add_argument("--other", type=float, help="the same on the other machine, if it differs")
    parser.add_argument("--draw", type=float, default=1.6, help="ms more for a frame that is drawn (default 1.6)")
    parser.add_argument("--rules", choices=("now", "before"), help="only these (default: both)")
    args = parser.parse_args(argv)
    lag, _, jitter = args.line.partition(":")
    line = float(lag), float(jitter or 0), args.loss / 100
    for rules in (args.rules,) if args.rules else ("before", "now"):
        r = results(line, args.delay, (args.frame, args.other or args.frame), args.draw, rules == "now")
        print(f"rules {rules}: {r['late']:.1f} of {FRAMES} frames more than 4 ms late, {r['very_late']:.1f} of them by more than "
              f"half a frame, the latest by {r['latest']:.1f} ms, {r['lost']:.0f} ms lost; {r['rollbacks']:.0f} rollbacks, "
              f"{r['again']:.0f} frames played again, the longest stall {r['stall']:.1f} ms; {r['held']:.1f} frames held back; "
              f"a picture waited {r['evened']:.1f} ms")


if __name__ == "__main__":
    main()
