#!/usr/bin/env python3
"""Check the live renderer without a disc: draw the Afterglow test scene on the GPU and
compare it with the CPU preview's image (docs/images/afterglow.png). Check final picture
filters against matching unfiltered frames and state fingerprints. Then check texture
packs: write the scene's texture out, and draw the scene with a pack made from it
(docs/play.md#texture-packs). Then check live input: stage key presses, mouse movement
and a gamepad on SDL's event queue and compare the controller the game would be given,
frame by frame, and that a gamepad shakes as the game says (docs/input.md). Then check save states (docs/state.md): F5 and F9 in one
run, and a state written at one safe point and loaded by another process, with every safe
point's fingerprints the same wherever it comes again. And the page that is there while players
are still to come, with a router that is played here too (docs/online.md#waiting).

Needs SDL3 development files, an OpenGL 3.3 driver and a display. On Linux without a
display it uses Xvfb when that is installed (Mesa's software renderer is enough).
Exit status: 0 the images agree, 1 they differ or the run failed, 77 skipped because
SDL3 or a display is missing.
"""

import argparse
import contextlib
import math
import os
import re
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

import play
import standalone

ROOT = play.ROOT
sys.path.insert(0, str(ROOT / "tests"))
import test_router                  # the routers that are played there
REFERENCE = ROOT / "docs/images/afterglow.png"
TOLERANCE = 8          # per channel, out of 255
REQUIRED = 0.995       # share of pixels within the tolerance
SLOW = 100             # ms lost in a second or two of play

# What is staged (KR_PLAY_INPUT), an optional bindings file, the controller in port A that
# KR_LOG_INPUT must report (frame, buttons, stick X and Y, left and right trigger, fast), and
# what it must report for ports B to D, the port's letter first.
INPUT_RUNS = (
    ("keys and a gamepad on the built-in bindings", None,
     "5:+W,8:-W,10:+J,10:+D,12:-J,12:-D,14:p+,18:b+0,20:b-0,22:a0=32767,24:a0=0,24:a1=-32768,26:a1=0,"
     "26:a5=32767,28:a5=-32768,30:b+11,30:b+6,31:b-11,31:b-6,33:b+1,34:p-,36:+Q,36:+Tab,38:f-,40:+Enter,41:-Enter",
     ((5, 0x0010, 0x80, 0x80, 0, 0, 0), (8, 0, 0x80, 0x80, 0, 0, 0), (10, 0x0084, 0x80, 0x80, 0, 0, 0),
      (12, 0, 0x80, 0x80, 0, 0, 0), (18, 0x0004, 0x80, 0x80, 0, 0, 0), (20, 0, 0x80, 0x80, 0, 0, 0),
      (22, 0, 0xFF, 0x80, 0, 0, 0), (24, 0, 0x80, 0x00, 0, 0, 0), (26, 0, 0x80, 0x80, 0, 0xFF, 0),
      (28, 0, 0x80, 0x80, 0, 0, 0), (30, 0x0018, 0x80, 0x80, 0, 0, 0), (31, 0, 0x80, 0x80, 0, 0, 0),
      (33, 0x0002, 0x80, 0x80, 0, 0, 0), (34, 0, 0x80, 0x80, 0, 0, 0),     # pulled out with a button held
      (36, 0, 0x80, 0x80, 0xFF, 0, 1), (38, 0, 0x80, 0x80, 0, 0, 0),        # the window lost the keyboard
      (40, 0x0008, 0x80, 0x80, 0, 0, 0), (41, 0, 0x80, 0x80, 0, 0, 0)), ()),
    ("the mouse on bindings that use it",
     "right-trigger = mouse:left key:E\nleft-trigger = mouse:right\nb = mouse:wheel-up\ny = mouse:wheel-down\n"
     "a = key:LShift\nmouse-steer = turn\nmouse-turn = 12\n",
     "5:mx6,8:mx-30,14:m+1,16:m-1,18:m+3,18:+LShift,19:m-3,19:-LShift,19:+J,21:w1,30:w-2,"
     "44:+W,45:+F10,46:-W,47:mx6,47:m+1,48:m-1,50:m+1,51:m-1,53:mx12,55:m+1,56:f-,58:mx-12,60:m-1",
     ((5, 0, 0xC0, 0x80, 0, 0, 0), (6, 0, 0x80, 0x80, 0, 0, 0),
      (8, 0, 0x00, 0x80, 0, 0, 0), (10, 0, 0x40, 0x80, 0, 0, 0), (11, 0, 0x80, 0x80, 0, 0, 0),   # owed over three frames
      (14, 0, 0x80, 0x80, 0, 0xFF, 0), (16, 0, 0x80, 0x80, 0, 0, 0),
      (18, 0x0004, 0x80, 0x80, 0xFF, 0, 0), (19, 0, 0x80, 0x80, 0, 0, 0),   # J is no longer A
      (21, 0x0002, 0x80, 0x80, 0, 0, 0), (24, 0, 0x80, 0x80, 0, 0, 0),      # a notch: three frames
      (30, 0x0200, 0x80, 0x80, 0, 0, 0), (33, 0, 0x80, 0x80, 0, 0, 0),
      (35, 0x0200, 0x80, 0x80, 0, 0, 0), (38, 0, 0x80, 0x80, 0, 0, 0),
      (44, 0x0010, 0x80, 0x80, 0, 0, 0), (46, 0, 0x80, 0x80, 0, 0, 0),      # a key held over F10 stays held
      # F10 lets the pointer go: movement is not steering, and the click that takes it back is not a press.
      (50, 0, 0x80, 0x80, 0, 0xFF, 0), (51, 0, 0x80, 0x80, 0, 0, 0),
      (53, 0, 0xFF, 0x80, 0, 0, 0), (54, 0, 0x80, 0x80, 0, 0, 0),
      (55, 0, 0x80, 0x80, 0, 0xFF, 0), (56, 0, 0x80, 0x80, 0, 0, 0),        # the window lost the keyboard
      (58, 0, 0x00, 0x80, 0, 0, 0), (59, 0, 0x80, 0x80, 0, 0, 0)), ()),
    ("two players: the keyboard drives port A and the gamepads B", "players = 2\n",
     "5:+W,7:-W,10:p+,12:b+0,14:b-0,16:a0=32767,18:a0=0,20:2/p+,22:2/b+1,24:2/b-1,26:+J,26:-J,"
     "28:m+1,28:m-1,30:p-,32:2/p-",
     ((5, 0x0010, 0x80, 0x80, 0, 0, 0), (7, 0, 0x80, 0x80, 0, 0, 0),
      (26, 0x0004, 0x80, 0x80, 0, 0, 0), (27, 0, 0x80, 0x80, 0, 0, 0)),     # a tap shorter than a frame
     (("B", 12, 0x0004, 0x80, 0x80, 0, 0, 0), ("B", 14, 0, 0x80, 0x80, 0, 0, 0),
      ("B", 16, 0, 0xFF, 0x80, 0, 0, 0), ("B", 18, 0, 0x80, 0x80, 0, 0, 0),
      ("B", 22, 0x0002, 0x80, 0x80, 0, 0, 0), ("B", 24, 0, 0x80, 0x80, 0, 0, 0))),   # the second pad: B too
    ("two players, a gamepad each", "players = 2\npads = A B\nfast = key:Tab pad:back\n",
     "10:p+,11:2/p+,12:b+0,12:2/b+1,14:b-0,14:2/b-1,16:2/b+4,17:2/b-4,18:p-,20:p+,22:b+3,24:b-3,26:p-,26:2/p-",
     ((12, 0x0004, 0x80, 0x80, 0, 0, 0), (14, 0, 0x80, 0x80, 0, 0, 0),
      (22, 0x0200, 0x80, 0x80, 0, 0, 0), (24, 0, 0x80, 0x80, 0, 0, 0)),     # plugged back in: port A again
     (("B", 12, 0x0002, 0x80, 0x80, 0, 0, 0), ("B", 14, 0, 0x80, 0x80, 0, 0, 0),
      ("B", 16, 0, 0x80, 0x80, 0, 0, 1), ("B", 17, 0, 0x80, 0x80, 0, 0, 0))),
    ("three players, the keyboard on B", "players = 3\nkeyboard = B\n",
     "4:p+,4:2/p+,4:3/p+,6:+Enter,8:-Enter,10:b+0,12:b-0,14:2/a1=-32768,16:2/a1=0,18:3/b+2,20:3/b-2",
     ((10, 0x0004, 0x80, 0x80, 0, 0, 0), (12, 0, 0x80, 0x80, 0, 0, 0)),     # the first gamepad: port A
     (("B", 6, 0x0008, 0x80, 0x80, 0, 0, 0), ("B", 8, 0, 0x80, 0x80, 0, 0, 0),
      ("C", 14, 0, 0x80, 0x00, 0, 0, 0), ("C", 16, 0, 0x80, 0x80, 0, 0, 0),    # the second: C
      ("C", 18, 0x0400, 0x80, 0x80, 0, 0, 0), ("C", 20, 0, 0x80, 0x80, 0, 0, 0))),   # and the third, past them: C
)
INPUT_LINE = re.compile(r"katana-recomp: input: frame (\d+) buttons ([0-9A-F]{4}) stick ([0-9A-F]{2}) ([0-9A-F]{2}) "
                        r"triggers ([0-9A-F]{2}) ([0-9A-F]{2})( fast)?$", re.M)
PORT_LINE = re.compile(r"katana-recomp: input: frame (\d+) port ([B-D]) buttons ([0-9A-F]{4}) stick ([0-9A-F]{2}) "
                       r"([0-9A-F]{2}) triggers ([0-9A-F]{2}) ([0-9A-F]{2})( fast)?$", re.M)


# Runs a command, and meanwhile gives each window of the X display the keyboard and takes it away again.
TAKE_THE_KEYBOARD = """
import ctypes as c, subprocess, sys, time
player, x = subprocess.Popen(sys.argv[1:]), c.CDLL("libX11.so.6")
x.XOpenDisplay.restype, x.XDefaultRootWindow.restype = c.c_void_p, c.c_ulong
display = c.c_void_p(x.XOpenDisplay(None))
root, count, windows = c.c_ulong(x.XDefaultRootWindow(display)), c.c_uint(), c.POINTER(c.c_ulong)()
go_on = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p)(lambda *_: 0)      # some windows cannot have it
x.XSetErrorHandler(go_on)
while player.poll() is None:
    x.XQueryTree(display, root, c.byref(c.c_ulong()), c.byref(c.c_ulong()), c.byref(windows), c.byref(count))
    for some in ([windows[i] for i in range(count.value)], [0]):
        for window in some:
            x.XSetInputFocus(display, c.c_ulong(window), 2, c.c_ulong(0))
        x.XSync(display, 0)
        time.sleep(0.4)
sys.exit(player.returncode)
"""


def check_focus(run, exe, boot, tmp, env):
    """A staged key stays down while the window loses the keyboard; only f- lets go of it. On a display of the test's own (own_display)."""
    if not run:
        return None
    result = subprocess.run([*run, sys.executable, "-c", TAKE_THE_KEYBOARD, exe, boot, "--scale", "1", "--mute", "--frames", "180"],
                            cwd=tmp, env={**env, "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": "5:+W,150:f-"}, capture_output=True, text=True, timeout=120)
    log = result.stdout + result.stderr
    got = [(int(m[1]), int(m[2], 16)) for m in INPUT_LINE.finditer(log)]
    if result.returncode or got != [(5, 0x0010), (150, 0)]:
        return f"a staged key and the window's focus: status {result.returncode}, {got}\n{log}"


def check_changed_bindings(run, exe, boot, tmp, env):
    """Bindings that another program changes while the game runs count from when the window gets the keyboard again (f+), but for how
    many players there are. A file with a mistake changes nothing."""
    path, log = tmp / "changing.txt", []
    path.write_text("up = key:T\nb = key:B\n", encoding="ascii")
    staged = "20:+T,30:-T,150:f+,160:+T,170:-T,180:+Z,190:-Z,200:+B,210:-B,320:f+,330:+Z,340:-Z,350:f+,360:+K,370:-K"
    player = subprocess.Popen([*run, exe, boot, "--scale", "1", "--mute", "--frames", "380", "--bindings", path], cwd=tmp, text=True,
                              env={**env, "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": staged}, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    late = threading.Timer(120, player.kill)
    late.start()
    for line in player.stdout:
        log.append(line)
        if "input: frame 30 " in line:
            path.write_text("up = key:Z\nplayers = 3\n", encoding="ascii")    # The B button has its usual key again.
        elif "input: frame 190 " in line:
            path.write_text("up = key:Nothing\n", encoding="ascii")
    late.cancel()
    status, log = player.wait(), "".join(log)
    got = [(int(m[1]), int(m[2], 16)) for m in INPUT_LINE.finditer(log)]
    want = [(20, 0x10), (30, 0), (180, 0x10), (190, 0), (330, 0x10), (340, 0), (360, 2), (370, 0)]
    if (status or got != want or log.count("input: the bindings have changed\n") != 1 or PORT_LINE.search(log)
            or 'changing.txt:1: no key, mouse button or pad control is called "key:Nothing"' not in log):
        return f"bindings that change: status {status}, {got}\n{log}"
    return None


POINTER_LINE = re.compile(r"^pointer: (.*)$", re.M)
# Steering at first, then a menu that one can point at from frame 20 up to 60, with another one of the overlay's over it for a while.
POINTER_RUN = ("2:mp9/9,5:mx6,8:m+1,18:m+3,22:mp100/50.5,24:m+1,26:m-1,28:m+3,28:m-3,30:w2,30:w-1,32:w-1,34:m+2,37:m-2,39:mp-20/470,"
               "40:mp-18/469,41:mp-20/471,41:+Escape,42:-Escape,43:mp-18/472,"                  # It trembles, but for the last time.
               "46:mp300/200,47:m+1,48:m-1,49:+Escape,49:-Escape,58:m+1,62:mx-6,64:m-1,66:m+1,67:m-1,70:+F10,71:-F10,"
               "72:mx6,73:m+1,74:m-1,75:mx6,77:+Escape")
POINTER_SAID = ["frame 22, port 0, at 100.0 50.5, moved, pressed 0, held 0, turned 0", "frame 24, port 0, at 100.0 50.5, pressed 1, held 1, turned 0",
                "frame 25, port 0, at 100.0 50.5, pressed 0, held 1, turned 0", "frame 28, port 0, at 100.0 50.5, pressed 2, held 0, turned 0",
                "frame 30, port 0, at 100.0 50.5, pressed 0, held 0, turned 1", "frame 32, port 0, at 100.0 50.5, pressed 0, held 0, turned -1",
                "frame 34, port 0, at 100.0 50.5, pressed 4, held 4, turned 0", "frame 35, port 0, at 100.0 50.5, pressed 0, held 4, turned 0",
                "frame 36, port 0, at 100.0 50.5, pressed 0, held 4, turned 0", "frame 39, port 0, at -20.0 470.0, moved, pressed 0, held 0, turned 0",
                "frame 43, port 0, at -18.0 472.0, moved, pressed 0, held 0, turned 0",
                "frame 58, port 0, at 300.0 200.0, pressed 1, held 1, turned 0", "frame 59, port 0, at 300.0 200.0, pressed 0, held 1, turned 0"]
POINTER_PADS = [(5, 0, 0xC0, 0, 0), (6, 0, 0x80, 0, 0), (8, 0, 0x80, 0, 0xFF),      # What is held when the menu comes is let go of.
                (18, 0, 0x80, 0xFF, 0xFF), (20, 0, 0x80, 0, 0), (24, 4, 0x80, 0, 0), (25, 0, 0x80, 0, 0), (28, 2, 0x80, 0, 0), (29, 0, 0x80, 0, 0),
                (30, 0x10, 0x80, 0, 0), (31, 0, 0x80, 0, 0), (32, 0x20, 0x80, 0, 0), (33, 0, 0x80, 0, 0), (34, 0x400, 0x80, 0, 0), (37, 0, 0x80, 0, 0),
                (41, 8, 0x80, 0, 0), (43, 0, 0x80, 0, 0), (58, 4, 0x80, 0, 0), (59, 0, 0x80, 0, 0),
                (62, 0, 0x40, 0, 0), (63, 0, 0x80, 0, 0), (66, 0, 0x80, 0, 0xFF), (67, 0, 0x80, 0, 0),
                (75, 0, 0xC0, 0, 0), (76, 0, 0x80, 0, 0)]


def check_pointer(run, exe, boot, tmp, env):
    """Menus that one can point at: who has the mouse when, what the game is told of it, what it presses, and Esc."""
    path = tmp / "pointer.txt"
    path.write_text("right-trigger = mouse:left\nleft-trigger = mouse:right\nmouse-steer = turn\nmouse-turn = 12\n", encoding="ascii")
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "90", "--bindings", path], cwd=tmp,
                            env={**env, "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": POINTER_RUN, "AFTERGLOW_POINTER": "20:60", "AFTERGLOW_MENU": "45:55"},
                            capture_output=True, text=True, timeout=120)
    log = result.stdout + result.stderr
    said, got = POINTER_LINE.findall(log), [(int(m[1]), int(m[2], 16), int(m[3], 16), int(m[5], 16), int(m[6], 16)) for m in INPUT_LINE.finditer(log)]
    if result.returncode or said != POINTER_SAID or got != POINTER_PADS or not re.search(r"\b78 frames", log):
        return f"menus to point at: status {result.returncode},\n" + "\n".join(map(str, [*said, *got])) + f"\n{log}"
    return None


def check_writing(run, exe, boot, tmp, env):
    """A menu that asks for a name from frame 20 up to 40, for the player on port B: letters are letters then, and what else a key does stays."""
    path = tmp / "writing.txt"
    path.write_text("players = 2\nkeyboard = B\n", encoding="ascii")
    staged = ("10:+J,12:-J,18:+D,18:+Space,21:-D,22:+Space,23:+Space,24:-Space,25:+J,26:-J,27:+1,28:-1,29:+Backspace,30:+Backspace,31:-Backspace,"
              "32:+Enter,33:-Enter,34:+Left,35:-Left,36:+F1,36:-F1,37:+W,41:-W,45:+J,47:-J")
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "60", "--bindings", path], cwd=tmp,
                            env={**env, "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": staged, "AFTERGLOW_WRITES": "20:40"}, capture_output=True, text=True, timeout=120)
    log = result.stdout + result.stderr
    said = [(int(f), int(p), int(c)) for f, p, c in re.findall(r"^written: frame (\d+), port (\d+), (\d+)$", log, re.M)]
    got = [(int(m[1]), m[2], int(m[3], 16)) for m in PORT_LINE.finditer(log)]
    # The space at 18 is A, and stays that until it is let go of, however long that takes.
    pads = [(10, "B", 4), (12, "B", 0), (18, "B", 0x84), (21, "B", 4), (24, "B", 0), (32, "B", 8), (33, "B", 0), (34, "B", 0x40), (35, "B", 0),
            (45, "B", 4), (47, "B", 0)]
    if (result.returncode or got != pads or INPUT_LINE.search(log) or
            said != [(frame, 1, ord(c)) for frame, c in ((25, "j"), (27, "1"), (29, "\b"), (30, "\b"), (37, "w"))]):
        return f"a menu to write in: status {result.returncode},\n{said}\n{got}\n{log}"
    return None


def check_input(run, exe, boot, tmp, env):
    """Run the play build with staged input. Returns what is wrong, or None."""
    for name, bindings, staged, expected, expected_ports in INPUT_RUNS:
        command = [*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "70"]
        if bindings:
            (tmp / "bindings.txt").write_text(bindings, encoding="ascii")
            command += ["--bindings", tmp / "bindings.txt"]
        result = subprocess.run(command, cwd=tmp, env={**env, "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": staged},
                                capture_output=True, text=True, timeout=120)
        log = result.stdout + result.stderr
        got = tuple((int(m[1]), int(m[2], 16), int(m[3], 16), int(m[4], 16), int(m[5], 16), int(m[6], 16), int(bool(m[7])))
                    for m in INPUT_LINE.finditer(log))
        got_ports = tuple((m[2], int(m[1]), int(m[3], 16), int(m[4], 16), int(m[5], 16), int(m[6], 16), int(m[7], 16),
                           int(bool(m[8]))) for m in PORT_LINE.finditer(log))
        for which, want, have in (("port A", expected, got), ("ports B to D", expected_ports, got_ports)):
            if result.returncode or have != want or "70 frames" not in log:
                wrong = next((f"report {i + 1}: expected {e}, got {g}" for i, (e, g) in enumerate(zip(want, have)) if e != g),
                             f"{len(have)} reports, expected {len(want)}")
                return f"{name}, {which}: status {result.returncode}, {wrong}\n{log}"
        players = re.search(r"^players = (\d)", bindings or "", re.M)
        if players and f"katana-recomp: {players[1]} controllers, in ports " not in log:
            return f"{name}: the controllers are not announced\n{log}"
    # Only a gamepad is numbered in staged input.
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "20"], cwd=tmp,
                            env={**env, "KR_PLAY_INPUT": "5:2/+J"}, capture_output=True, text=True, timeout=120)
    if result.returncode != 2 or 'KR_PLAY_INPUT: cannot follow "2/+J"' not in result.stdout + result.stderr:
        return f"a numbered key: status {result.returncode}\n{result.stdout}{result.stderr}"
    # --memory makes its folder and a formatted unit in port A; next time it uses that one, and
    # another socket's unit if it is there.
    units = "units \u6620 \U0001F3AE"          # the name must survive the trip from SDL to the file system
    def with_memory():
        result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "5",
                                 "--memory", units], cwd=tmp, env=env, capture_output=True, encoding="utf-8", timeout=120)
        return result.returncode, result.stdout + result.stderr
    status, log = with_memory()
    image = tmp / units / "A1.bin"
    if status or not image.is_file() or image.stat().st_size != 128 * 1024 \
            or f"memory unit in port A, socket 1: {units}/A1.bin (new)" not in log:
        return f"--memory: status {status}\n{log}"
    root = image.read_bytes()[255 * 512:]
    if root[:16] != b"\x55" * 16 or root[0x46:0x48] != bytes([254, 0]):
        return "--memory: the new unit is not formatted"
    (tmp / units / "B1.bin").write_bytes(bytes(128 * 1024))
    status, log = with_memory()
    if status or f"memory unit in port A, socket 1: {units}/A1.bin\n" not in log \
            or f"memory unit in port B, socket 1: {units}/B1.bin\n" not in log:
        return f"--memory again: status {status}\n{log}"
    # A bindings file with something wrong in it is refused before a window opens, and says where.
    (tmp / "bindings.txt").write_text("a = key:J\nb = key:Escape\n", encoding="ascii")
    result = subprocess.run([exe, boot, "--bindings", tmp / "bindings.txt"], cwd=tmp, env=env,
                            capture_output=True, text=True, timeout=60)
    if result.returncode != 2 or "bindings.txt:2: the window keeps this key for itself" not in result.stderr:
        return f"a wrong bindings file: status {result.returncode}\n{result.stderr}"
    # --print-bindings needs no window either, and what it prints reads back to itself.
    (tmp / "bindings.txt").write_text("a = key:LShift\nmouse-steer = wheel\n", encoding="ascii")
    first = subprocess.run([exe, "--bindings", tmp / "bindings.txt", "--print-bindings"], cwd=tmp, env=env,
                           capture_output=True, text=True, timeout=60)
    (tmp / "printed.txt").write_text(first.stdout, encoding="ascii")
    again = subprocess.run([exe, "--bindings", tmp / "printed.txt", "--print-bindings"], cwd=tmp, env=env,
                           capture_output=True, text=True, timeout=60)
    if (first.returncode or again.returncode or first.stdout != again.stdout
            or "a = key:LShift\n" not in first.stdout or "mouse-steer = wheel\n" not in first.stdout):
        return f"--print-bindings: status {first.returncode} and {again.returncode}\n{first.stdout}{first.stderr}"
    return None


SHAKES = re.compile(r"input: frame (\d+) gamepad (\d) shakes ([0-9A-F]{4}) ([0-9A-F]{4})$", re.M)
IS_TOLD = re.compile(r"input: staged gamepad (\d) is told ([0-9A-F]{4}) ([0-9A-F]{4})$", re.M)


def shaken(log, wanted):
    """What is wrong with how gamepads shook, or None: `wanted` is (frame, gamepad, heavy, light)... in the order of frames. SDL
    has to have passed on all of it, and what it stops by itself is not in the first list."""
    got = [(int(frame), int(pad), heavy, light) for frame, pad, heavy, light in SHAKES.findall(log)]
    if got != list(wanted):
        return f"they shook {got}"
    for pad in {pad for _, pad, _, _ in wanted}:
        told = iter((heavy, light) for which, heavy, light in IS_TOLD.findall(log) if int(which) == pad)
        missed = [f"{heavy} {light}" for _, which, heavy, light in wanted if which == pad and (heavy, light) not in told]
        if missed:
            return f"gamepad {pad} was never told {missed}"
    return None


def check_vibration(run, exe, boot, tmp, env):
    """What the game does with its controllers' motors reaches the gamepads that the players hold (docs/input.md). The scene
    says when each port's motor runs and how strongly (AFTERGLOW_SHAKES). Returns what is wrong, or None."""
    full, some, off = ("FFFF", "FFFF"), ("6699", "0000"), ("0000", "0000")
    runs = (
        # The gamepad lies there until its button is pressed, the keyboard takes over at 40 and gives it back at 60.
        ("one player", None, (), "5:p+,10:b+0,12:b-0,40:+W,42:-W,60:b+0,62:b-0", "0:8:50:255,0:55:70:64",
         ((10, 1, *full), (40, 1, *off), (60, 1, *some), (70, 1, *off))),
        # Going back and on again after every frame shows nobody anything twice.
        ("with frames played again", None, ("--rollback-check", "5"), "5:p+,10:b+0,12:b-0", "0:20:30:255,0:35:50:64",
         ((20, 1, *full), (30, 1, *off), (35, 1, *some), (50, 1, *off))),
        # What lasts for a frame or two is felt for five, and so is the next that comes meanwhile. A long one ends when it ends.
        ("short ones", None, (), "5:p+,10:b+0,12:b-0", "0:20:21:64,0:21:22:30,0:26:27:64,0:29:30:64,0:40:41:64,0:42:43:255,0:50:60:255,0:60:61:64",
         ((20, 1, *some), (25, 1, *off), (26, 1, *some), (34, 1, *off), (40, 1, *some), (42, 1, *full), (47, 1, *off), (50, 1, *full),
          (60, 1, *some), (65, 1, *off))),
        # Each has a gamepad, at half the strength. The first is pulled out as it shakes, and another one has to be used first.
        ("two players", "players = 2\npads = A B\npad-vibration = 0.5\n", (),
         "5:p+,5:2/p+,8:b+0,8:2/b+0,10:b-0,10:2/b-0,30:p-,34:p+,40:b+0,42:b-0", "0:20:50:255,1:25:45:200,1:47:49:127",
         ((20, 1, "7FFF", "7FFF"), (25, 2, "69E9", "48C8"), (40, 1, "7FFF", "7FFF"), (45, 2, *off), (47, 2, "4C99", "0000"),
          (50, 1, *off), (52, 2, *off))),
        ("a setting for none", "pad-vibration = 0\n", (), "5:p+,10:b+0", "0:20:30:255", ()),
        # The run ends as it shakes: SDL stops it.
        ("to the end", None, (), "5:p+,10:b+0", "0:20:90:255", ((20, 1, *full),)),
    )
    for name, bindings, options, staged, shakes, wanted in runs:
        command = [*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "80", *options]
        if bindings:
            (tmp / "bindings.txt").write_text(bindings, encoding="ascii")
            command += ["--bindings", tmp / "bindings.txt"]
        result = subprocess.run(command, cwd=tmp, env={**env, "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": staged, "AFTERGLOW_SHAKES": shakes},
                                capture_output=True, text=True, timeout=120)
        log = result.stdout + result.stderr
        wrong = f"status {result.returncode}" if result.returncode else shaken(log, wanted)
        told = [(heavy, light) for _, heavy, light in IS_TOLD.findall(log)]
        if not wrong and (told[-1:] != [off] if wanted else told):
            wrong = "it goes on when the window is gone" if wanted else f"it is told {told}"
        if wrong:
            return f"vibration, {name}: {wrong}\n{log}"
    # A game that stands still for 400 ms at every frame: each time its gamepad comes to rest, and shakes again as it goes on.
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "14"], cwd=tmp, capture_output=True,
                            env={**env, "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": "3:p+,4:b+0", "KR_PLAY_SLOW": "400",
                                 "AFTERGLOW_SHAKES": "0:6:12:255"}, text=True, timeout=120)
    log = result.stdout + result.stderr
    told = [(heavy, light) for _, heavy, light in IS_TOLD.findall(log)]
    if result.returncode or shaken(log, ((6, 1, *full), (12, 1, *off))) or told[:4] != [full, off, full, off]:
        return f"vibration, a game that stands still: status {result.returncode}, it is told {told}\n{log}"
    return None


def lists_digest(recording):
    """kr_gl.c's digest of a recording's lists, worked out from its definition: 64-bit words multiplied
    and folded in, a single word's bytes one by one. It is part of the fingerprint that online players
    compare, so it has to stay this number, or a player with an older version falls out of step."""
    mask = 0xFFFFFFFFFFFFFFFF
    width, height, segments = recording

    def mixed(h, data):
        for at in range(0, len(data) // 8 * 8, 8):
            h = ((h ^ int.from_bytes(data[at:at + 8], "little")) * 0x9E3779B97F4A7C15) & mask
            h ^= h >> 29
        for byte in data[len(data) // 8 * 8:]:
            h = ((h ^ byte) * 0x100000001B3) & mask
        return h

    h = mixed(0xCBF29CE484222325, struct.pack("<3I", width, height, len(segments)))
    for parameters in segments:
        h = mixed(h, struct.pack("<Q", len(parameters)))
        for words, listed in parameters:
            h = mixed(mixed(h, words), struct.pack("<I", listed))
    return h


def check_kept_frames(state):
    """In a save state, each frame kept for reading back has the digest of the lists it was drawn from."""
    parts, at = {}, 16
    while at < len(state):
        n = state[at]
        name, size = state[at + 1:at + 1 + n].decode("ascii"), struct.unpack_from("<Q", state, at + 2 + n)[0]
        parts[name] = state[at + 10 + n:at + 10 + n + size]
        at += 10 + n + size
    lists, at, digests = parts["renderer-lists"], 0, []
    for _ in range(4):                          # kr_scene.c: a header of 118 words, then the parameters, 18 words each
        words = struct.unpack_from("<118I", lists, at)
        _, count, _, width, height, used = words[:6]
        at += 4 * 118
        parameters = []
        for k in range(count):
            size, listed = struct.unpack_from("<2I", lists, at + 72 * k + 64)
            parameters.append((lists[at + 72 * k:at + 72 * k + 4 * size], listed))
        at += 72 * count
        segments = [parameters[first:first + n] for first, n in zip(words[6:22:2][:used], words[7:23:2][:used])]
        digests.append(lists_digest((width, height, segments)))
    kept, size = parts["renderer-kept-frames"], len(parts["renderer-kept-frames"]) // 4
    drawn = [struct.unpack_from("<2Q", kept, size * i + 24) for i in range(4)]             # each one's age and digest
    if not any(age for age, _ in drawn):
        return "no frame was kept"
    wrong = [f"{digest:016x}" for age, digest in drawn if age and digest not in digests]
    return f"digests {wrong} are of none of the recordings {[f'{d:016x}' for d in digests]}" if wrong else None


STATE_LINE = re.compile(r"^(\d+) (\d+) ([0-9a-f]{16}) ([0-9a-f]{16})$", re.M)


def check_states(run, exe, boot, tmp, env):
    """Save states: returns what is wrong, or None."""
    def play(name, *options, staged=None, **more):
        hashes = tmp / f"{name}-hashes.txt"
        extra = {"KR_STATE_HASHES": str(hashes), **({"KR_PLAY_INPUT": staged} if staged else {}), **more}
        result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "40",
                                 "--states", "states", *options], cwd=tmp, env={**env, **extra},
                                capture_output=True, text=True, timeout=120)
        lines = STATE_LINE.findall(hashes.read_text(encoding="ascii")) if hashes.is_file() else []
        return result.returncode, result.stdout + result.stderr, [(int(n), c, g, h) for n, c, g, h in lines]

    # F9 with nothing saved yet, F5 at frame 20 and F9 at frame 30: back to safe point 21.
    status, log, first = play("first", "--save-state", "10:ten.state", staged="5:+F9,6:-F9,20:+F5,21:-F5,30:+F9,31:-F9")
    numbers = [n for n, *_ in first]
    if status or numbers != [*range(1, 31), *range(21, 40)] or not all(
            text in log for text in ("state: nothing this build can load in states/quick.state at safe point 6",
                                     "state: saved ten.state at safe point 10",
                                     "state: saved states/quick.state at safe point 21",
                                     "state: loaded states/quick.state at safe point 21")):
        return f"F5 and F9: status {status}, safe points {numbers}\n{log}"
    status, log, second = play("second", "--load-state", "ten.state")
    if status or [n for n, *_ in second] != list(range(10, 40)) or "state: loaded ten.state at safe point 10" not in log:
        return f"--load-state: status {status}, safe points {[n for n, *_ in second]}\n{log}"
    wrong = check_kept_frames((tmp / "ten.state").read_bytes())
    if wrong:
        return f"the frames kept in a state: {wrong}"
    seen = {}
    for line in first + second:
        if seen.setdefault(line[0], line) != line:
            return f"safe point {line[0]} came out two ways: {seen[line[0]]} and {line}"
    # Where a routine in C waits as frames go by (the scene's loop written as one) and does not say where it could be saved,
    # it is not, and what was saved elsewhere is loaded over it: the run is then the one it was saved in.
    data = (tmp / "states/quick.state").read_bytes()
    status, log, over = play("in-c", staged="8:+F5,9:-F5,14:+F9,15:-F9", AFTERGLOW_IN_C="1")
    if status or [n for n, *_ in over] != [*range(1, 15), *range(21, 40)] or over[14:] != second[11:] or \
            data != (tmp / "states/quick.state").read_bytes() or "state: saved" in log:
        return f"F5 and F9 while C waits: status {status}, safe points {[n for n, *_ in over]}\n{log}"
    # If it says so, it is saved there, between two safe points, and the generated loop goes on from that.
    status, log, in_c = play("in-c-save", "--save-state", "10:in-c.state", staged="20:+F5,21:-F5", AFTERGLOW_IN_C="2")
    if status or [n for n, *_ in in_c] != list(range(1, 40)) or \
            not all(f"state: saved {text}" in log for text in ("in-c.state at safe point 10", "states/quick.state at safe point 21")):
        return f"saving while C waits: status {status}, safe points {[n for n, *_ in in_c]}\n{log}"
    status, log, after = play("after-c", "--load-state", "in-c.state")
    if status or [n for n, *_ in after] != list(range(10, 40)) or \
            [cycles for _, cycles, *_ in after[1:]] != [cycles for _, cycles, *_ in in_c[10:]]:
        return f"--load-state of what C has saved: status {status}, safe points {[n for n, *_ in after]}\n{log}"
    # A run without sound saves two seconds in, and one with sound (to SDL's dummy device) goes on
    # from there: what the first did not mix is mixed at once and not handed over.
    status, log, _ = play("silent", "--save-state", "120:silent.state", "--frames", "121")
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--load-state", "silent.state", "--frames", "130"], cwd=tmp,
                            env={**env, "SDL_AUDIO_DRIVER": "dummy", "KR_LOG_SOUND": "1"}, capture_output=True, text=True, timeout=120)
    said = result.stdout + result.stderr
    if status or result.returncode or "sound: dummy" not in said or "sound: frame 121 started" not in said or re.search("sound: frame .* dropped", said):
        return f"a state from a run without sound: status {status} and {result.returncode}\n{log}\n{said}"
    # A state cut short is refused, and the run stops.
    data = (tmp / "ten.state").read_bytes()
    (tmp / "short.state").write_bytes(data[:-1])
    status, log, _ = play("short", "--load-state", "short.state")
    if status != 1 or "short.state is not a save state this build can load" not in log:
        return f"a state cut short: status {status}\n{log}"
    return None


def read_back_as_it_should_be():
    """the committed CPU preview in the frame buffer's 0555 format"""
    _, _, rgb = read_png(REFERENCE)
    expected = bytearray()
    for i in range(0, len(rgb), 3):
        v = (rgb[i] >> 3) << 10 | (rgb[i + 1] >> 3) << 5 | rgb[i + 2] >> 3
        expected += bytes((v & 255, v >> 8))
    return bytes(expected)


def check_surfaces(run, exe, boot, tmp, env):
    """The minified stripes should average out only on the eligible, smoothly sampled mip chain."""
    frames = []
    for level in ("0", "16"):
        shot = tmp / f"surfaces-{level}.ppm"
        result = subprocess.run([*run, exe, boot, "--scale", "1", "--mute", "--unthrottled",
                                 "--surface-filter", level, "--shot", f"1={shot}"],
                                cwd=tmp, env={**env, "AFTERGLOW_SURFACES": "1"},
                                capture_output=True, text=True, timeout=60)
        log = result.stdout + result.stderr
        if result.returncode or not shot.is_file():
            return f"surface test at {level}: status {result.returncode}\n{log}"
        if level != "0" and not re.search(r"surface filter: [1-9]\d* original images, [1-9]\d* batches", log):
            return f"did not filter the mipmapped sample\n{log}"
        width, height, data = read_ppm(shot)
        if (width, height) != (800, 448):
            return f"unexpected surface test dimensions {width}x{height}"
        frames.append(bytearray(data))
    # Exclude the edges of the 13x13 sample when measuring the stripe contrast.
    ranges = []
    for image in frames:
        p = (46 * width + 42) * 3
        row = image[p:p+9*3:3]
        ranges.append(max(row) - min(row))
        if len(ranges) == 2 and not 110 <= sum(row) / len(row) <= 145:
            return f"filtered black and white stripes did not average to grey: {list(row)}"
        for y in range(40, 53):
            p = (y * width + 40) * 3
            image[p:p+13*3] = bytes(13*3)
    if ranges[0] < 100 or ranges[1] >= ranges[0] // 2:
        return f"surface filter did not reduce stripe contrast enough: {ranges}"
    if frames[0] != frames[1]:
        return "surface filter affected the non-mipmapped, point-sampled or translucent draws"


def check_presentation(run, exe, boot, tmp, env):
    """The presentation pass must change only the displayed pixels, never readback or game state."""
    for flag, invalid in (("--sharpen", ("-1", "101", "20px", "1.0")),
                          ("--surface-filter", ("1", "3", "17", "16x"))):
        for value in invalid:
            result = subprocess.run([*run, exe, boot, flag, value, "--frames", "1"],
                                    cwd=tmp, env=env, capture_output=True, text=True, timeout=30)
            if result.returncode != 2:
                return f"invalid {flag} value {value!r} accepted (status {result.returncode})"

    # A 4x source exceeds even the largest initial window (2x), so downsampling is exercised.
    original = None
    presented = {}
    for name, options in (("standard", ()), ("hd", ("--hd-picture",)), ("light", ("--linear-light",)),
                          ("both", ("--linear-light", "--sharpen", "60")),
                          ("neutral", ("--hd-picture", "--linear-light", "--sharpen", "100",
                                       "--no-linear-light", "--sharpen", "0")),
                          ("surface", ("--surface-filter", "16")),
                          ("reset", ("--linear-light", "--sharpen", "20", "--no-hd-picture",
                                     "--surface-filter", "16", "--surface-filter", "0"))):
        internal, window, states = (tmp / f"presentation-{name}.{suffix}" for suffix in ("ppm", "window.ppm", "txt"))
        result = subprocess.run([*run, exe, boot, "--scale", "4", "--mute", "--unthrottled", "--frames", "5",
                                 "--shot", f"1={internal}", "--present-shot", f"4={window}", *options],
                                cwd=tmp, env={**env, "KR_STATE_HASHES": str(states)},
                                capture_output=True, text=True, timeout=60)
        log = result.stdout + result.stderr
        if result.returncode or not all(f.is_file() and f.stat().st_size for f in (internal, window, states)):
            return f"presentation {name}: status {result.returncode}\n{log}"
        if ("HD picture enabled" in log) != (name not in ("standard", "reset", "surface")):
            return f"wrong presentation mode for {name}\n{log}"
        # This test scene has no eligible surfaces. Enabling filtering must leave it alone.
        if name == "surface" and "surface filter: 0 original images, 0 batches" not in log:
            return f"unexpected original surface filtering in the test scene\n{log}"
        if name == "reset" and "surface filter:" in log:
            return "disabling surface filtering had no effect"
        game = internal.read_bytes(), states.read_bytes()
        if original is None:
            original = game
        elif original != game:
            return f"presentation {name} changed the game's image or frame fingerprints"
        presented[name] = read_ppm(window)
        internal.unlink()
        window.unlink()

    if not (presented["standard"] == presented["reset"] == presented["surface"] and
            presented["hd"] == presented["neutral"]):
        return "disabling the new filters did not restore the original output"
    if presented["hd"] == presented["light"] or presented["light"] == presented["both"]:
        return "linear-light downsampling or sharpening had no effect on the window"


def check_read_back(run, exe, boot, tmp, env):
    """A frame the game reads back is drawn again by the CPU's reference renderer: exactly the
    committed CPU preview, in the frame buffer's 0555 format, whatever the scale. Returns what
    is wrong, or None."""
    width, height, _ = read_png(REFERENCE)
    expected = read_back_as_it_should_be()
    for scale in ("1", "3"):
        out = tmp / f"read-back-{scale}.bin"
        result = subprocess.run([*run, exe, boot, "--scale", scale, "--unthrottled", "--mute", "--frames", "4"],
                                cwd=tmp, env={**env, "AFTERGLOW_READ_BACK": str(out)}, capture_output=True,
                                text=True, timeout=120)
        log = result.stdout + result.stderr
        if result.returncode or not out.is_file() or "1 frames the game read back, drawn again on the CPU" not in log:
            return f"read back at scale {scale}: status {result.returncode}\n{log}"
        got = out.read_bytes()
        if got != expected:
            wrong = sum(1 for i in range(0, len(got), 2) if got[i:i + 2] != expected[i:i + 2])
            return f"read back at scale {scale}: {wrong} of {width * height} pixels differ from the CPU preview"
    return None


def same_part(one, other, smooth):
    """On Windows a four-sample resolve may round a few channels to the adjacent value.
    Keep exact checks elsewhere, and reject larger differences or more than one pixel in 2,000."""
    if not smooth or sys.platform != "win32" or len(one) != len(other) or one == other:
        return near(one, other)
    changed = set()
    for i, (a, b) in enumerate(zip(one, other)):
        if a == b:
            continue
        if abs(a - b) > 1:
            return False
        changed.add(i // 3)
        if 2000 * len(changed) > len(one) // 3:
            return False
    print(f"MSAA parts: {len(changed)} of {len(one) // 3} pixels rounded by one step", file=sys.stderr)
    return True


def check_parts(run, exe, boot, tmp, env, whole):
    """A picture that comes in two parts (AFTERGLOW_PARTS): once the second is there it is the scene's, at every scale and with
    anti-aliasing, no half one gets into the window, and read back it is whole. Returns what is wrong, or None."""
    parts = {**env, "AFTERGLOW_PARTS": "1"}

    def play(name, *options, wanted=(), **more):
        shots = {n: tmp / f"{name}-{n}.ppm" for n in wanted}
        result = subprocess.run([*run, exe, boot, "--unthrottled", "--mute", "--frames", "12", *options,
                                 *(a for n, path in shots.items() for a in ("--shot", f"{n}={path}"))],
                                cwd=tmp, env={**parts, "KR_LOG_SHOWN": "1", **more}, capture_output=True, text=True, timeout=120)
        return result.returncode, result.stdout + result.stderr, {n: read_ppm(path) for n, path in shots.items() if path.is_file()}

    for name, options in (("parts", ("--scale", "1")), ("parts-large", ("--scale", "3")), ("parts-smooth", ("--scale", "1", "--msaa", "4"))):
        want = whole
        if name != "parts":
            path = tmp / f"{name}-whole.ppm"
            subprocess.run([*run, exe, boot, "--unthrottled", "--mute", "--shot", f"1={path}", *options], cwd=tmp, env=env,
                           capture_output=True, text=True, timeout=120)
            want = path
        want = read_ppm(want)
        status, log, got = play(name, *options, wanted=(1, 2, 6))
        if status or len(got) != 3:
            return f"a picture in parts ({name}): status {status}\n{log}"
        half = len(want[2]) // 2
        seam = 3 * want[0] if name == "parts-smooth" else 0     # Mesa's software renderer lets half of the next row's samples through.
        if any(image[:2] != want[:2] or len(image[2]) != len(want[2]) for image in got.values()):
            return f"a picture in parts ({name}) has different dimensions from the whole"
        smooth = name == "parts-smooth"
        if not same_part(got[1][2][:half], want[2][:half], smooth) or any(got[1][2][half + seam:]):
            return f"the first part of a picture ({name}) is not the upper half alone"
        if any(not same_part(got[n][2], want[2], smooth) for n in (2, 6)):
            return f"a picture in parts ({name}) is not the one drawn at once"
        # Every second render completes a picture. The first time nobody can know that more is to come.
        shown = [int(n) for n in re.findall(r"^katana-recomp: shown: frame \d+ render (\d+)$", log, re.M)]
        if len(shown) != 12 or any(n % 2 for n in shown[3:]) or shown[-1] < 18:
            return f"in the window ({name}) are the pictures of renders {shown}"
    # Read back by the game from the first of its two buffers, after another picture has gone into the second.
    out = tmp / "parts-read-back.bin"
    status, log, _ = play("parts-read", "--scale", "1", AFTERGLOW_READ_BACK=str(out))
    if status or not out.is_file() or out.read_bytes() != read_back_as_it_should_be():
        return f"a picture in parts, read back: status {status}\n{log}"
    # And a state, which has both parts in it
    lines = {}
    for name, options in (("parts-saved", ("--save-state", "7:parts.state")), ("parts-loaded", ("--load-state", "parts.state"))):
        path = tmp / f"{name}.txt"
        status, log, _ = play(name, "--scale", "1", *options, KR_STATE_HASHES=str(path))
        lines[name] = STATE_LINE.findall(path.read_text(encoding="ascii")) if path.is_file() else []
        if status or not lines[name]:
            return f"{name}: status {status}\n{log}"
    if lines["parts-loaded"] != lines["parts-saved"][6:]:
        return f"a state with a picture in parts goes on another way: {lines}"
    return None


def check_pace(run, exe, boot, tmp, env):
    """Without --unthrottled a run is held to 60 frames a second and says how many came late, and
    how old the controls' reading was when the game had it. Returns what is wrong, or None."""
    began = time.monotonic()
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--mute", "--frames", "60"], cwd=tmp, env=env,
                            capture_output=True, text=True, timeout=120)
    log = result.stdout + result.stderr
    said = re.search(r"held to 60 frames a second: (\d+) of (\d+) frames came more than 4 ms late, (\d+) of them by more "
                     r"than half a frame, the latest by ([\d.]+) ms, (\d+) ms lost in all; the controls read ([\d.]+) ms "
                     r"before the game had them", log)
    if result.returncode or not said:
        return f"pace: status {result.returncode}\n{log}"
    late, frames, very_late, latest, lost = int(said[1]), int(said[2]), int(said[3]), float(said[4]), int(said[5])
    if (frames != 59 or not very_late <= late <= frames or time.monotonic() - began < 59 / 60 or
            (late > 0) != (latest > 3.9) or (latest < 8.3 if very_late else latest > 8.4)):     # to a tenth
        return f"pace: {said[0]}, in {time.monotonic() - began:.2f} s"
    # A machine that is too slow for 60 frames a second, as a busy one that draws in software, has nothing to wait for.
    if float(said[6]) > 1 and lost < SLOW:          # alone they are read after the wait, not before it
        return f"pace: {said[0]}"
    # With frames played again its pictures wait for an even beat, unless they are late as it is; alone, never.
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--mute", "--frames", "90", "--rollback-check", "2"], cwd=tmp,
                            env=env, capture_output=True, text=True, timeout=120)
    checked = result.stdout + result.stderr
    said = re.search(r"held to 60 frames a second: .*, (\d+) ms lost in all", checked)
    waited = re.search(r"rollback check: a picture waited ([\d.]+) ms on average, to come evenly", checked)
    if result.returncode or not said or "a picture waited" in log or not waited and int(said[1]) < SLOW:
        return f"an even beat: status {result.returncode}\n{log}\n{checked}"
    return None


def check_rollback_check(run, exe, boot, tmp, env):
    """--rollback-check goes back after every frame and plays the last few again: what is seen, heard
    of the controllers and fingerprinted stays as in a run without it, and a game that keeps something
    outside its state is caught. Returns what is wrong, or None."""
    def play(name, *options, **extra):
        prints, picture = tmp / f"{name}.txt", tmp / f"{name}.ppm"
        result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "70", "--states",
                                 "check-states", "--shot", f"50={picture}", *options], cwd=tmp, capture_output=True, text=True,
                                env={**env, "KR_STATE_HASHES": str(prints), "KR_LOG_INPUT": "1", **extra}, timeout=120)
        log = result.stdout + result.stderr
        return (result.returncode, log, prints.read_text(encoding="ascii") if prints.is_file() else "",
                re.findall(r"input: frame .*", log), picture.read_bytes() if picture.is_file() else None)

    # Presses, one of them held at frame 30, which is compared; and a state saved at frame 20 and loaded
    # at frame 40: the checkpoints start again there; and frames that end in the middle of a routine in C.
    presses = "10:+J,12:-J,28:+K,35:-K"
    for name, staged, extra in (("plain", presses, {}), ("in-c", presses, {"AFTERGLOW_IN_C": "1"}),
                                ("loads", "10:+J,12:-J,20:+F5,21:-F5,40:+F9,41:-F9,50:+K,52:-K", {})):
        want = play(f"{name}-without", KR_PLAY_INPUT=staged, **extra)
        got = play(f"{name}-check", "--rollback-check", "5", KR_PLAY_INPUT=staged, **extra)
        if want[0] or not want[4] or got[0] or got[2:4] != want[2:4] or not near(got[4] or b"", want[4]):
            return (f"--rollback-check, {name}: status {want[0]} and {got[0]}; the same fingerprints: {got[2] == want[2]}, "
                    f"readings: {got[3] == want[3]}, picture: {got[4] == want[4]}\n{got[1]}")
        said = re.search(r"rollback check: (\d+) frames played again after (\d+) rewinds of 5; the game was as before all "
                         r"(\d+) times it was compared\n.*rollback check: a checkpoint took [\d.]+ ms on average, a rewind "
                         r"[\d.]+ ms, a frame played again [\d.]+ ms", got[1])
        # Each stretch of frames, from the first that has a safe point: the first five of it have
        # nothing yet to go back five frames to. Frame 70 ends the run before its own.
        frames = sum(last - first - 4 for first, last in ([(1, 40), (21, 69)] if name == "loads" else [(1, 69)]))
        if not said or int(said[2]) != frames or int(said[1]) != 5 * frames or int(said[3]) < 2:
            return f"--rollback-check, {name}: {said and said[0]}, expected {frames} rewinds\n{got[1]}"
    status, log, *_ = play("forgets", "--rollback-check", "5", AFTERGLOW_FORGETS="1")
    if status != 5 or "rollback check: frame 30 came out different when it was played again" not in log:
        return f"--rollback-check, a game that forgets: status {status}\n{log}"
    for options, reason in ((("--host", "0"), "is for playing alone"), (("--rollback", "3", "--join", "127.0.0.1:1"), "is for playing alone"),
                            (("--memory", "units"), "takes no memory units")):
        result = subprocess.run([exe, boot, "--rollback-check", "5", *options], cwd=tmp, env=env, capture_output=True,
                                text=True, timeout=60)
        if result.returncode != 2 or reason not in result.stderr:
            return f"--rollback-check with {options[0]}: status {result.returncode}\n{result.stderr}"
    return None


# Runs a command, and gives its window another size.
RESIZE = """
import ctypes as c, subprocess, sys, time
player, x = subprocess.Popen(sys.argv[3:]), c.CDLL("libX11.so.6")
x.XOpenDisplay.restype, x.XDefaultRootWindow.restype = c.c_void_p, c.c_ulong
display = c.c_void_p(x.XOpenDisplay(None))
root, count, windows = c.c_ulong(x.XDefaultRootWindow(display)), c.c_uint(), c.POINTER(c.c_ulong)()
go_on = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p)(lambda *_: 0)
x.XSetErrorHandler(go_on)
while player.poll() is None:
    x.XQueryTree(display, root, c.byref(c.c_ulong()), c.byref(c.c_ulong()), c.byref(windows), c.byref(count))
    for i in range(count.value):
        x.XResizeWindow(display, c.c_ulong(windows[i]), int(sys.argv[1]), int(sys.argv[2]))
    x.XSync(display, 0)
    time.sleep(0.1)
sys.exit(player.returncode)
"""


def bars_pixel(kind, wide, x, y):
    """What tests/wide_demo.c shows there: red bars of the game's own, or green ones that were drawn aside. A kind that has a number
    behind it is one of those whose bars depend on that."""
    kind, _, number = kind.partition(" ")
    if kind == "grey":
        return 128, 128, 128
    if kind == "unfit" and wide and not 0 <= x < 640:
        return 0, 0, 0
    if kind in ("one", "one-kept"):                                # in place of two halves (BARS_IN_ONE)
        colour = (0, 90, 240) if 340 <= y < 360 else (0, 200, 40 + (x // 32 + 20 + 2 * (int(number) & 1)) * 29 % 200)
        return tuple(v * 127 // 255 for v in colour) if kind == "one-kept" else colour
    halves, number = kind in ("halves", "kept"), int(number or 0)
    if halves and 340 <= y < 360:                                  # a strip whose colour is in the game's own palette
        return tuple(v * 127 // 255 for v in (240, 90, 0)) if kind == "kept" else (240, 90, 0)
    level = 40 + (x // 32 + 20 + (halves and y >= 240) + (2 * (number & 1) if halves else number & 3)) * 29 % 200
    if kind in ("menu", "unfit") or not wide:
        shadows = kind == "menu" and (300 <= y < 340 and 0 <= x < 600 or 370 <= y < 390 and (wide or x != 639))
        colour, dark = (level, 0, 60), not halves and (y >= 400 or shadows)
    else:
        colour, dark = (0, 200, level), kind == "match" and y >= 400 and 0 <= x < 640
    dark = dark or kind == "kept"
    return tuple(v * 127 // 255 for v in colour) if dark else colour


def bars_wrong(picture, kind, wide, beside, scale=1, seen=None, softly=False):
    """What is wrong with a picture that has so much beside the console's: None if nothing is. `seen`: only so far out, and black
    behind that. `softly`: looks only where all around has the same colour."""
    width, height, rgb = picture
    if (width, height) != ((640 + 2 * beside) * scale, 480 * scale):
        return f"it is {width} x {height}"
    cut = kind.startswith(("match", "unfit")) and not wide          # its last column and row are what was there before
    for y in (0, 100, *([] if softly else [239, 240]), 320, 350, 380, 440, *([] if cut else [479])):
        for x in range(-beside, 640 + beside - cut):
            if softly and x % 32 not in (15, 16):
                continue
            at = 3 * ((y * scale + scale // 2) * width + (x + beside) * scale + scale // 2)
            want = (0, 0, 0) if seen is not None and not -seen <= x < 640 + seen else bars_pixel(kind, wide, x, y)
            if any(abs(a - b) > (TOLERANCE if softly else 2) for a, b in zip(rgb[at:at + 3], want)):
                return f"at {x}, {y} it is {tuple(rgb[at:at + 3])}, not {want}"
    return None


def check_shapes(run, exe, boot, disc, tmp, env):
    """A native game (tests/wide_demo.c) in windows of all shapes: what is beside its pictures, those that it draws aside in place of
    its own, the one that it keeps, and that it never finds out. Returns what is wrong, or None."""
    def play(name, *options, wanted=(), presented=(), wrapper=(), frames="80", **more):
        prints = tmp / f"{name}.txt"
        shots = {n: (kind, tmp / f"{name}-{kind[2:]}-{n}.ppm") for kind, some in (("--shot", wanted), ("--present-shot", presented)) for n in some}
        result = subprocess.run([*run, *wrapper, exe, boot, "--disc", disc, "--unthrottled", "--mute", "--frames", frames, *options,
                                 *(a for n, (kind, path) in shots.items() for a in (kind, f"{n}={path}"))], cwd=tmp,
                                env={**env, "KR_STATE_HASHES": str(prints), **more}, capture_output=True, text=True, timeout=120)
        return (result.returncode, result.stdout + result.stderr, prints.read_text(encoding="ascii") if prints.is_file() else "",
                {n: read_ppm(path) for n, (_, path) in shots.items() if path.is_file()})

    KINDS = {5: "menu", 12: "match 12", 15: "match 15", 17: "match 17", 19: "unfit 19", 21: "halves 20", 39: "halves 29", 40: "kept 29",
             45: "kept 29", 50: "menu", 52: "menu"}
    prints = None
    for name, options, beside, scale in (
            ("as-it-is", (), 0, 1), ("4-3", ("--aspect", "4:3"), 0, 1), ("narrow", ("--aspect", "1:1"), 0, 1), ("wide", ("--wide",), 107, 1),
            ("very-wide", ("--aspect", "64:27"), 249, 1), ("too-wide", ("--aspect", "9:1"), 640, 1), ("window", ("--aspect", "window"), 107, 1),
            ("large", ("--aspect", "16:9"), 107, 2), ("smooth", ("--aspect", "16:10", "--msaa", "4"), 64, 1),
            ("back", ("--aspect", "16:9", "--rollback-check", "5"), 107, 1)):
        status, log, lines, got = play(name, "--scale", str(scale), *options, wanted=KINDS)
        if status or len(got) != len(KINDS):
            return f"{name}: status {status}\n{log}"
        for n, kind in KINDS.items():
            wrong = bars_wrong(got[n], kind, beside > 0, beside, scale, softly=40 <= n < 50)
            if wrong:
                return f"{name}, picture {n}: {wrong}\n{log}"
        # All that are drawn aside, but for the one that does not fit. As long as a shot is waited for, those of a frame that is played
        # again count again.
        said = re.search(r"(\d+) pictures drawn for this window alone, (\d+) left as the game has them", log)
        counted = (int(said[1]), int(said[2])) if said else (0, 0)
        if counted != ((39, 1) if beside else (10, 0)) and not (name == "back" and counted[0] >= 39 and 1 <= counted[1] <= 6):
            return f"{name}: {said and said[0]}\n{log}"
        prints = prints or lines
        if not lines or lines != prints:
            return f"{name}: the game does not go the same way"
    # In place of two halves one picture that is something else, in a window of any shape
    KINDS_IN_ONE = {17: "match 17", 20: "one 20", 21: "one 20", 22: "one 21", 38: "one 29", 39: "one 29", 40: "one-kept 29", 45: "one-kept 29", 50: "menu"}
    for name, options, beside, drawn in (("one", (), 0, 20), ("one-wide", ("--aspect", "16:9"), 107, 29), ("one-back", ("--rollback-check", "5"), 0, 20)):
        status, log, lines, got = play(name, "--scale", "1", *options, wanted=KINDS_IN_ONE, BARS_IN_ONE="1")
        wrong = next((f"picture {n}: {said}" for n, kind in KINDS_IN_ONE.items() if n in got and
                      (said := bars_wrong(got[n], kind, beside > 0, beside, softly=40 <= n < 50))), None)
        said = re.search(r"(\d+) pictures drawn for this window alone", log)
        if status or len(got) != len(KINDS_IN_ONE) or wrong or lines != prints or not said or int(said[1]) < drawn:
            return f"{name}: status {status}, {wrong}, {said and said[0]}, the game goes {'the same' if lines == prints else 'another'} way\n{log}"
    # The same from F8 on, and back again
    status, log, lines, got = play("one-key", "--scale", "1", wanted={21: 0, 31: 0, 39: 0}, KR_PLAY_INPUT="24:+F8,25:-F8,27:+F8,28:-F8")
    wrong = [(n, said) for n, kind in ((21, "halves 20"), (31, "one 25"), (39, "halves 29")) if n not in got or
             (said := bars_wrong(got[n], kind, False, 0, softly=True))]
    if status or wrong or lines != prints:
        return f"F8: status {status}, {wrong}, the game goes {'the same' if lines == prints else 'another'} way\n{log}"
    if play("bad", "--aspect", "16")[0] != 2 or play("bad", "--aspect", "0:9")[0] != 2 or play("bad", "--aspect", "16:0")[0] != 2:
        return "--aspect takes what is no shape"
    # Without one nobody sees the frames that are played again. No picture is missing because it was sent in one of those.
    status, log, lines, _ = play("back-unseen", "--aspect", "16:9", "--scale", "1", "--rollback-check", "5")
    if status or lines != prints or "39 pictures drawn for this window alone, 1 left as the game has them" not in log:
        return f"frames that are played again, unseen: status {status}\n{log}"

    # A state goes on in a window of another shape. The pictures that are begun there have that at once.
    # If the next one was begun before it was saved, nobody has drawn anything aside for it here. So it waits for a moment whether
    # another one comes, and until then the one that the window had when it was saved is in the middle.
    # And what was kept is gone.
    for name, at, then in (("match", 13, {14: "match 14", 26: "halves 25"}), ("late", 42, {43: None, 46: None, 58: "menu"}), ("kept", 34, {35: "grey"})):
        status, log, *_ = play(f"{name}-saved", "--aspect", "16:9", "--scale", "1", "--save-state", f"{at}:{name}.state")
        if status or f"state: saved {name}.state at safe point {min(then) - 1}" not in log:
            return f"{name}: status {status}\n{log}"
        for shape, beside in (("64:27", 249), ("4:3", 0)):
            status, log, _, got = play(f"{name}-loaded", "--aspect", shape, "--scale", "1", "--load-state", f"{name}.state", presented=then)
            if status or len(got) != len(then):
                return f"{name} in {shape}: status {status}\n{log}"
            for n, kind in then.items():
                if kind is None and not beside:
                    kind = "menu"                           # Nothing is beside it, so there is nothing to wait for.
                wrong = bars_wrong(got[n], kind, beside > 0, beside) if kind else bars_wrong(got[n], "kept 29", True, beside, seen=min(beside, 107), softly=True)
                if wrong:
                    return f"{name}, loaded in {shape}, frame {n}: {wrong}\n{log}"

    # The same if it is loaded where it was saved
    status, log, _, got = play("kept-again", "--aspect", "16:9", "--scale", "1", presented=(40,), KR_PLAY_INPUT="35:+F5,36:-F5,38:+F9,39:-F9")
    if status or "state: loaded" not in log or 40 not in got or bars_wrong(got[40], "grey", True, 107):
        return f"a picture that was kept, after F9: status {status}, {40 in got and bars_wrong(got[40], 'grey', True, 107)}\n{log}"

    # The window becomes three times as wide as high. (Only on a display of the test's own: own_display)
    if run:
        status, log, lines, got = play("resized", "--aspect", "window", "--scale", "1", wrapper=(sys.executable, "-c", RESIZE, "900", "300"),
                                       presented=(3000,), frames="3001")
        if status or 3000 not in got or not lines.startswith(prints):
            return f"a window of another size: status {status}\n{log}"
        width, height, rgb = got[3000]
        for x in range(900):
            want, at = bars_pixel("menu", True, int((x + 0.5) * 1.6) - 400, 100), 3 * (62 * width + x)
            if (width, height) != (900, 300) or abs(int((x + 0.5) * 1.6) % 32 - 16) < 12 and any(
                    abs(a - b) > TOLERANCE for a, b in zip(rgb[at:at + 3], want)):
                return f"a window of another size: {width} x {height}, at {x} it is {tuple(rgb[at:at + 3])}, not {want}\n{log}"
    return None


def check_online(run, exe, boot, tmp, env):
    """Two processes play online on this machine (docs/online.md): each one's presses reach both
    games after the delay, the two give the same fingerprints at every frame, a machine whose game
    differs is caught, and a stranger with another build is refused. With rollback, over a line made
    long and uneven, the two end with the same game as in lockstep. Returns what is wrong, or None."""
    common = [exe, boot, "--scale", "1", "--unthrottled", "--mute", "--frames", "60"]

    def session(name, host_env, guest_env, extra=()):
        log = tmp / f"{name}-host.log"
        with open(log, "w", encoding="utf-8") as out:
            host = subprocess.Popen([*run, *common, "--host", "127.0.0.1:0", "--input-delay", "3", *extra], cwd=tmp,
                                    stdout=out, stderr=subprocess.STDOUT, env={**env, **host_env})
            try:
                port, deadline = None, time.time() + 60
                while port is None and time.time() < deadline and host.poll() is None:
                    found = re.search(r"hosting 2 players on UDP port (\d+)", log.read_text(encoding="utf-8"))
                    port = found and int(found[1])
                    time.sleep(0.05)
                if port is None:
                    return None, f"{name}: the host did not say its port\n{log.read_text(encoding='utf-8')}"
                if name == "inputs":                      # a stranger with another build first
                    stranger = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                    stranger.settimeout(5)
                    stranger.sendto(struct.pack("<IBBBBQ", 0x504E524B, 1, 1, 0, 0, 0x1234), ("127.0.0.1", port))
                    try:
                        answer = stranger.recv(64)
                    except OSError:
                        answer = b""
                    stranger.close()
                    if answer[:8] != struct.pack("<IBBBB", 0x504E524B, 1, 6, 0, 0):
                        return None, f"another build was not refused: {answer!r}"
                guest = subprocess.run([*run, *common, "--join", f"127.0.0.1:{port}", *extra], cwd=tmp,
                                       capture_output=True, text=True, env={**env, **guest_env}, timeout=120)
                host.wait(timeout=60)
            finally:
                if host.poll() is None:
                    host.kill()
        return (host.returncode, log.read_text(encoding="utf-8"), guest.returncode, guest.stdout + guest.stderr), None

    hashes = {side: tmp / f"online-{side}.txt" for side in ("host", "guest")}
    began = time.monotonic()
    result, wrong = session("inputs", {"KR_STATE_HASHES": str(hashes["host"]), "KR_LOG_INPUT": "1",
                                       "KR_PLAY_INPUT": "10:+J,12:-J"},
                            {"KR_STATE_HASHES": str(hashes["guest"]), "KR_LOG_INPUT": "1", "KR_PLAY_INPUT": "20:+K,22:-K"})
    if wrong:
        return wrong
    host_status, host_log, guest_status, guest_log = result
    want = ["frame 0 buttons 0000", "frame 0 port B buttons 0000", "frame 13 buttons 0004", "frame 15 buttons 0000",
            "frame 23 port B buttons 0002", "frame 25 port B buttons 0000"]
    for side, status, log in (("host", host_status, host_log), ("guest", guest_status, guest_log)):
        got = re.findall(r"input: (frame \d+(?: port .)? buttons [0-9A-F]{4})", log)
        if status or got != want or "60 frames" not in log:
            return f"online, {side}: status {status}, inputs {got}\n{log}"
    first, second = (hashes[s].read_text(encoding="ascii") for s in ("host", "guest"))
    if first != second or len(first.splitlines()) < 50:
        return f"online: the two machines' fingerprints differ ({len(first.splitlines())} and {len(second.splitlines())} lines)"
    # Rollback over a line of 120 to 140 ms each way (KR_NET_LAG): guesses go wrong where a player
    # presses, the frames since are played again, and each frame ends as lockstep played it. The
    # line is longer than the delay of three frames, also on a machine that takes long to draw one.
    frame_ms = 1000 * (time.monotonic() - began - 1.5) / 60          # without what it takes to begin, about
    line_ms = min(2000, max(120, round(4 * frame_ms)))
    lag, long_lag = f"{line_ms}:20", f"{max(200, line_ms)}:40"
    rolled = {side: tmp / f"rollback-{side}.txt" for side in ("host", "guest")}
    result, wrong = session("rollback", {"KR_STATE_HASHES": str(rolled["host"]), "KR_NET_LAG": lag,
                                         "KR_PLAY_INPUT": "10:+J,12:-J"},
                            {"KR_STATE_HASHES": str(rolled["guest"]), "KR_NET_LAG": lag,
                             "KR_PLAY_INPUT": "20:+K,22:-K"}, ("--rollback", "8"))
    if wrong:
        return wrong
    host_status, host_log, guest_status, guest_log = result
    again = [int(n) for log in (host_log, guest_log) for n in re.findall(r"online: (\d+) rollbacks", log)]
    lockstep = first.splitlines()
    for side, status, log in (("host", host_status, host_log), ("guest", guest_status, guest_log)):
        lines = rolled[side].read_text(encoding="ascii").splitlines()
        if status or lines[:len(lockstep)] != lockstep or len(lines) != len(lockstep) + 1:
            return f"rollback, {side}: status {status}, {len(lines)} lines against lockstep's {len(lockstep)}\n{log}"
    if len(again) != 2 or not sum(again):
        return f"rollback: no frame was played again ({again})\n{host_log}\n{guest_log}"
    for side, count, log in zip(("host", "guest"), again, (host_log, guest_log)):
        took = re.search(r"a frame played again ([\d.]+) ms; the longest stall to catch up was ([\d.]+) ms", log)
        if not took or (float(took[1]) > 0) != (count > 0) or float(took[2]) + 0.1 < float(took[1]):
            return f"rollback, {side}: {count} rollbacks, but the time to catch up reads {took and took[0]}\n{log}"
    # The same with the scene's loop as a routine in C: every frame ends in the middle of it, and is gone back to there.
    ended = {}
    for name, extra, line in (("in-c", (), {}), ("in-c-rollback", ("--rollback", "8"), {"KR_NET_LAG": lag})):
        kept = {side: tmp / f"{name}-{side}.txt" for side in ("host", "guest")}
        result, wrong = session(name, *({"KR_STATE_HASHES": str(kept[side]), "KR_PLAY_INPUT": keys, "AFTERGLOW_IN_C": "1", **line}
                                        for side, keys in (("host", "10:+J,12:-J"), ("guest", "20:+K,22:-K"))), extra)
        if wrong:
            return wrong
        host_status, host_log, guest_status, guest_log = result
        for side, status, log in (("host", host_status, host_log), ("guest", guest_status, guest_log)):
            ended[name, side] = kept[side].read_text(encoding="ascii").splitlines()[:58]
            if status or len(ended[name, side]) < 58 or ended[name, side] != ended["in-c", "host"]:
                return f"{name}, {side}: status {status}, {len(ended[name, side])} lines, not lockstep's\n{log}"
    said = [int(n) for log in (host_log, guest_log) for n in re.findall(r"online: \d+ rollbacks, \d+ frames played again \(at most (\d+) at once", log)]
    if len(said) != 2 or not 1 <= max(said) <= 9 or ended["in-c", "host"] == lockstep[:58]:
        return f"in-c-rollback: at most {said} frames played again at once\n{host_log}\n{guest_log}"
    # Frames without a safe point, as when native code waits for the game all through them: there is nothing to go
    # back to in there. A guess that was wrong is found behind them, and they are all played again. The guest presses
    # in the middle. Every frame that has a safe point is as in lockstep. The wait ends within a frame, so that one's
    # safe point comes later than in lockstep.
    waited = {side: tmp / f"waits-{side}.txt" for side in ("host", "guest")}
    result, wrong = session("waits", *({"KR_STATE_HASHES": str(waited[side]), "KR_NET_LAG": lag, "KR_PLAY_INPUT": keys,
                                        "AFTERGLOW_WAITS": "15:30"} for side, keys in (("host", "10:+J,12:-J"), ("guest", "20:+K,22:-K"))),
                            ("--rollback", "8"))
    if wrong:
        return wrong
    host_status, host_log, guest_status, guest_log = result
    def without_number(line):                                   # of the safe point, nor the player's own part, which has it too
        return line.split(" ")[1:3]
    for side, status, log in (("host", host_status, host_log), ("guest", guest_status, guest_log)):
        lines = [without_number(line) for line in waited[side].read_text(encoding="ascii").splitlines()]
        known = [without_number(line) for line in lockstep]
        missing = [i for i, line in enumerate(known) if line not in lines]
        others = [line for line in lines[:-1] if line not in known]
        if status or len(lines) < 30 or len(others) > 1 or len(missing) < 14:
            return (f"frames without a safe point, {side}: status {status}, {len(lines)} lines, {len(others)} unlike lockstep's, "
                    f"{len(missing)} of those not there\n{log}")
    if waited["host"].read_bytes() != waited["guest"].read_bytes():
        return f"frames without a safe point: the two machines' fingerprints differ\n{host_log}\n{guest_log}"
    at_once = re.search(r"online: \d+ rollbacks, \d+ frames played again \(at most (\d+) at once\)", host_log)
    if not at_once or int(at_once[1]) < 10:
        return f"frames without a safe point: at most {at_once and at_once[1]} frames played again at once\n{host_log}"
    # Both steer: a stick that moves at every frame, so that nearly every guess is wrong, on machines
    # that take 4 ms more for a frame (KR_PLAY_SLOW). While frames are played again the next reading
    # comes, and shows one of them wrong again; they are played again once for each picture all the
    # same, no further back than the window and the frame itself. The game ends as in lockstep.
    steering = [",".join(["2:p+", *(f"{f}:a0={(f * step) % 24000 + 8000}" for f in range(6, 56))]) for step in (7919, 6067)]
    prints = {}
    for name, extra, line in (("steer", (), {}), ("steer-rollback", ("--rollback", "8"), {"KR_NET_LAG": long_lag, "KR_PLAY_SLOW": "4"})):
        kept = {side: tmp / f"{name}-{side}.txt" for side in ("host", "guest")}
        # Meanwhile the motors of both controllers run, and each player's gamepad shakes as that player's.
        result, wrong = session(name, *({"KR_STATE_HASHES": str(kept[side]), "KR_PLAY_INPUT": staged, "KR_LOG_INPUT": "1",
                                         "AFTERGLOW_SHAKES": "0:20:40:255,1:25:45:64", **line}
                                        for side, staged in zip(("host", "guest"), steering)), extra)
        if wrong:
            return wrong
        host_status, host_log, guest_status, guest_log = result
        for side, status, log in (("host", host_status, host_log), ("guest", guest_status, guest_log)):
            prints[name, side] = kept[side].read_text(encoding="ascii").splitlines()[:58]
            if status or len(prints[name, side]) < 58 or prints[name, side] != prints["steer", "host"]:
                return f"{name}, {side}: status {status}, {len(prints[name, side])} lines, not lockstep's\n{log}"
            wrong = shaken(log, {"host": ((20, 1, "FFFF", "FFFF"), (40, 1, "0000", "0000")),
                                 "guest": ((25, 1, "6699", "0000"), (45, 1, "0000", "0000"))}[side])
            if wrong:
                return f"{name}, {side}, vibration: {wrong}\n{log}"
            said = re.search(r"online: (\d+) rollbacks, (\d+) frames played again \(at most (\d+) at once\)", log)
            if extra and not (said and 5 <= int(said[1]) <= 60 and 1 <= int(said[3]) <= 9):
                return f"{name}, {side}: {said and said[0]}: more than one for a picture, or hardly any\n{log}"
    # A menu open on one machine (kr_overlay.h) from frame 20 up to 30: that player's controller is
    # let go for as long, the game goes on for both, and what the player presses after it arrives.
    for name, extra, line in (("menu", (), {}), ("menu-rollback", ("--rollback", "8"), {"KR_NET_LAG": lag})):
        kept = {side: tmp / f"{name}-{side}.txt" for side in ("host", "guest")}
        result, wrong = session(name, {"KR_STATE_HASHES": str(kept["host"]), "KR_LOG_INPUT": "1", **line},
                                {"KR_STATE_HASHES": str(kept["guest"]), "KR_LOG_INPUT": "1", "AFTERGLOW_MENU": "20:30",
                                 "KR_PLAY_INPUT": "10:+K,40:-K,44:+K,46:-K", **line}, extra)
        if wrong:
            return wrong
        host_status, host_log, guest_status, guest_log = result
        want = ["frame 13 port B buttons 0002", "frame 23 port B buttons 0000", "frame 47 port B buttons 0002",
                "frame 49 port B buttons 0000"]
        for side, status, log in (("host", host_status, host_log), ("guest", guest_status, guest_log)):
            got = [i for i in re.findall(r"input: (frame \d+ port B buttons [0-9A-F]{4})", log) if "frame 0 " not in i]
            if status or "60 frames" not in log or (not extra and got != want):
                return f"{name}, {side}: status {status}, inputs {got}\n{log}"
        first, second = (kept[s].read_text(encoding="ascii") for s in ("host", "guest"))
        if first != second or len(first.splitlines()) < 50:
            return (f"{name}: the two machines' fingerprints differ ({len(first.splitlines())} and "
                    f"{len(second.splitlines())} lines)")
    # The guest's game differs from frame 6: caught at the next fingerprint, on both sides.
    result, wrong = session("differ", {}, {"AFTERGLOW_DIFFER": "1"})
    if wrong:
        return wrong
    host_status, host_log, guest_status, guest_log = result
    for side, status, log in (("host", host_status, host_log), ("guest", guest_status, guest_log)):
        if status != 5 or "the games went out of step at frame 30" not in log:
            return f"online, a game that differs, {side}: status {status}\n{log}"
    # Online play takes no memory units.
    result = subprocess.run([*common, "--host", "0", "--memory", "units"], cwd=tmp, capture_output=True, text=True,
                            env=env, timeout=60)
    if result.returncode != 2 or "online play takes no memory units" not in result.stderr:
        return f"--host with --memory: status {result.returncode}\n{result.stderr}"
    return None


def check_waiting(run, exe, boot, tmp, env, original):
    """The page that is there while players are still to come (docs/online.md#waiting): what is pressed there, a router that is played here
    (tests/test_router.py), and that the game afterwards is the same as without it. `original`: a picture of it."""
    common = [exe, boot, "--scale", "1", "--unthrottled", "--mute"]

    def play(name, *options, wrapper=(), **more):
        log = tmp / f"{name}.log"
        with open(log, "w", encoding="utf-8") as out:
            return subprocess.Popen([*run, *common, *options], cwd=tmp, stdout=out, stderr=subprocess.STDOUT, env={**env, **more}), log

    def said(log):
        return log.read_text(encoding="utf-8", errors="replace")

    def until(log, what, process, seconds=60):
        """What `what` finds in the log, or whether it is a file that is there, as soon as that is so"""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            found = what.is_file() if isinstance(what, Path) else re.search(what, said(log))
            if found or process.poll() is not None:
                return found
            time.sleep(0.05)
        return None

    # The host asks the router with Enter, copies the address with a gamepad, and shows it with the mouse, where the button is.
    # Then somebody joins, and pastes it into a menu of the game.
    shots = {name: tmp / f"waiting-{name}.ppm" for name in ("before", "open", "shown")}
    hashes = {side: tmp / f"waiting-{side}.txt" for side in ("host", "guest")}
    script = (f"800:shot={shots['before'].name},900:+Enter,950:-Enter,2300:p+,2500:shot={shots['open'].name},2550:a0=32767,2600:a0=0,"
              f"2650:a0=-32768,2700:a0=0,2750:b+0,2800:b-0,2850:mp360/370,2900:m+1,2950:m-1,3000:shot={shots['shown'].name},3050:shot=waiting-end.ppm")
    with test_router.Router(pcp={"port": 40123}) as router:
        picture = tmp / "after-waiting.ppm"
        begins = {name: tmp / f"{name}-begins.ppm" for name in ("waiting", "alone")}
        alone, _ = play("alone", "--frames", "3", "--present-shot", f"1={begins['alone']}")
        alone.wait(timeout=120)
        host, host_log = play("waiting-host", "--frames", "60", "--host", "0", "--input-delay", "3", "--shot", f"1={picture}",
                              "--present-shot", f"1={begins['waiting']}", KR_ROUTER_AT=router.at,
                              KR_PLAY_WAITING=script, KR_STATE_HASHES=str(hashes["host"]), KR_PLAY_INPUT="10:+J,12:-J")
        guest = None
        try:
            port = until(host_log, r"hosting 2 players on UDP port (\d+)", host)
            if not port or not until(host_log, tmp / "waiting-end.ppm", host):
                return f"waiting: the host's page did not come: {host.poll()}\n{said(host_log)}"
            opened = dict(router.ports)
            guest, guest_log = play("waiting-guest", "--frames", "60", "--join", f"127.0.0.1:{port[1]}", KR_STATE_HASHES=str(hashes["guest"]),
                                    AFTERGLOW_MENU="24:40", KR_PLAY_INPUT="20:+K,22:-K,26:+LCtrl,27:+V,28:-V,29:-LCtrl")
            status = [guest.wait(timeout=120), host.wait(timeout=60)]
        finally:
            for one in (host, guest):
                if one and one.poll() is None:
                    one.kill()
        log = said(host_log) + said(guest_log)
        if status != [0, 0] or [(place, inside[:2]) for place, inside in opened.items()] != [(40123, ("127.0.0.1", int(port[1])))]:
            return f"waiting: status {status}, the router had {opened} open\n{log}"
        if router.ports or f"the way in: open: UDP port 40123 for our {port[1]} (PCP)" not in log or "the way in: closed again" not in log:
            return f"waiting: afterwards the router has {router.ports} open\n{log}"
    if test_router.OUTSIDE in said(host_log):
        return f"waiting: the router's address is in the log\n{log}"
    if "typed: 203.0.113.7:40123" not in log and "cannot be copied" not in log:
        return f"waiting: the address was not pasted\n{log}"
    # Three different pages, and the last two only where the address and the buttons are
    before, opened, shown = (read_ppm(shots[name]) for name in ("before", "open", "shown"))
    width, height, _ = before
    changed = [y for y in range(height) if opened[2][3 * width * y:3 * width * (y + 1)] != shown[2][3 * width * y:3 * width * (y + 1)]]
    if (width, height) != (640, 480) or before[2] == opened[2] or not changed or any(not (y < 30 or 240 <= y < 408) for y in changed):
        return f"waiting: the pages are not as they should be: {width} x {height}, what changes are the lines {changed}\n{log}"
    if picture.read_bytes() != original.read_bytes() or begins["waiting"].read_bytes() != begins["alone"].read_bytes():
        return "waiting: the game does not begin with the same picture after the page"
    lockstep = (tmp / "online-host.txt").read_text(encoding="ascii")
    if any(hashes[side].read_text(encoding="ascii") != lockstep for side in hashes):
        return f"waiting: the game goes another way after the page\n{log}"

    # From a menu: whoever leaves is back in the game, which knows with what it was online. Without one the program ends.
    # On Windows the game that comes back is another process, which writes to the same log. The port that was hosted on is free again
    # while it runs.
    leave = {"KR_PLAY_WAITING": "800:+Escape", "KR_PLAY_INPUT": "120:+Escape", "AFTERGLOW_MENU": "130:140"}
    for options, last in ((("--host", "0", "--online-players", "3", "--input-delay", "5", "--rollback", "7"), '1, "", port 0, 3 players, delay 5, rollback 7'),
                          (("--join", "127.0.0.1:9"), '2, "127.0.0.1:9", port 7845, 2 players, delay 3, rollback 0')):
        process, log = play("waiting-back", *options, "--from-menu", **leave)
        free, end = "never tried", time.monotonic() + 120
        while time.monotonic() < end and not re.search(r"\d+ frames, ", said(log)):
            port = re.search(r"hosting 3 players on UDP port (\d+)", said(log))
            if free == "never tried" and port and "last online" in said(log):
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as again:
                    try:
                        again.bind(("", int(port[1])))
                        free = ""
                    except OSError as error:
                        free = str(error)
            time.sleep(0.02)
        if process.wait(timeout=60) or f"last online: {last}\n" not in said(log) or not re.search(r"\b(119|120|121) frames", said(log)):
            return f"waiting: {options}, and back: status {process.returncode}\n{said(log)}"
        if "--host" in options and free:
            return f"waiting: the game is back, but the port that it was hosted on: {free}\n{said(log)}"
    # What went wrong is told on the page, and in the log. Then one can go back.
    process, log = play("waiting-wrong", "--join", "127.0.0.1:0", "--from-menu", KR_PLAY_WAITING="800:+Enter,900:-Enter,1200:+Escape", KR_PLAY_INPUT="40:+Escape")
    end = time.monotonic() + 120
    while time.monotonic() < end and not re.search(r"\d+ frames, ", said(log)):
        time.sleep(0.05)
    if process.wait(timeout=60) or said(log).count("online: the address leads nowhere\n") != 2:
        return f"waiting: a wrong address, twice: status {process.returncode}\n{said(log)}"
    # Nothing is said to a router that nobody has asked for. --open-port does, and gives the port back.
    for options, asks in (((), False), (("--open-port",), True), (("--join", "127.0.0.1:9", "--open-port"), False)):
        with test_router.Router(pcp={}, pmp={}, upnp={}) as router:
            process, log = play("waiting-left", *(() if "--join" in options else ("--host", "0")), *options, KR_ROUTER_AT=router.at, **leave)
            if process.wait(timeout=120) or "last online" in said(log) or "frames, " in said(log):
                return f"waiting: Esc on the page: status {process.returncode}\n{said(log)}"
            if bool(router.asked) != asks or router.ports or ("the way in: closed again" in said(log)) != asks:
                return f"waiting: {options}: the router was asked {router.asked}, and has {router.ports} open\n{said(log)}"
    return None


def decode_png(path):
    """Decode an 8-bit RGB or RGBA, non-interlaced PNG with the standard library: (width,
    height, channels, pixels)."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG")
    pos, idat, width, height, channels = 8, b"", 0, 0, 3
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if depth != 8 or colour not in (2, 6) or interlace:
                raise ValueError("expected an 8-bit RGB or RGBA, non-interlaced PNG")
            channels = 4 if colour == 6 else 3
        elif kind == b"IDAT":
            idat += body
    raw, stride, n = zlib.decompress(idat), width * channels, channels
    out, prev = bytearray(), bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - n] if i >= n else 0
            b, c = prev[i], prev[i - n] if i >= n else 0
            if kind == 1:
                line[i] = (line[i] + a) & 255
            elif kind == 2:
                line[i] = (line[i] + b) & 255
            elif kind == 3:
                line[i] = (line[i] + ((a + b) >> 1)) & 255
            elif kind == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += line
        prev = line
    return width, height, channels, bytes(out)


def read_png(path):
    """Decode an 8-bit RGB, non-interlaced PNG: (width, height, pixels)."""
    width, height, channels, pixels = decode_png(path)
    if channels != 3:
        raise ValueError(f"{path} is not an RGB PNG")
    return width, height, pixels


def write_png(path, width, height, rgba):
    """Write 8-bit RGBA pixels as a PNG."""
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    rows = b"".join(b"\0" + rgba[y * width * 4:(y + 1) * width * 4] for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def texture_digest(width, height, argb):
    """A texture pack's digest of a decoded texture: 64-bit FNV-1a over the width, the height and
    the texels, little-endian (docs/play.md#texture-packs)."""
    h = 0xCBF29CE484222325
    for byte in struct.pack(f"<II{len(argb)}I", width, height, *argb):
        h = ((h ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def check_textures(run, exe, boot, tmp, env, original):
    """Write the scene's texture out, then draw the scene with packs made from it. Returns what is
    wrong, or None."""
    def draw(*options, shot):
        result = subprocess.run([*run, exe, boot, "--scale", "1", "--unthrottled", "--mute", *options,
                                 "--shot", f"1={shot}"], cwd=tmp, env=env, capture_output=True, text=True, timeout=120)
        return result.returncode, result.stdout + result.stderr

    # The scene has one texture: a 64 x 64 lens, white, its alpha a ramp (tests/preview_demo.c).
    lens = []
    for y in range(64):
        for x in range(64):
            r = max(0.0, 1 - math.sqrt((2 * x - 63) ** 2 + (2 * y - 63) ** 2) / 64)
            lens.append(int(255 * r * r * r + 0.5) << 24 | 0xFFFFFF)
    digest = texture_digest(64, 64, lens)
    status, log = draw("--dump-textures", "dumps", shot=tmp / "dumped.ppm")
    written = sorted((tmp / "dumps").glob("*.png"))
    if status or [f.name for f in written] != [f"64x64-{digest:016x}.png"] or "1 textures written to dumps" not in log:
        return f"--dump-textures: status {status}, wrote {[f.name for f in written]}\n{log}"
    width, height, channels, pixels = decode_png(written[0])
    rgba = b"".join(struct.pack("4B", t >> 16 & 255, t >> 8 & 255, t & 255, t >> 24) for t in lens)
    if (width, height, channels) != (64, 64, 4) or pixels != rgba:
        return "--dump-textures: the image written is not the scene's texture"
    if not near(read_ppm(original)[2], read_ppm(tmp / "dumped.ppm")[2]):
        share, worst = compare(read_ppm(original), read_ppm(tmp / "dumped.ppm"))
        return f"--dump-textures changed what was drawn: {share:.4%} of pixels within {TOLERANCE}/255 (worst {worst})"
    # The list of how it is drawn: clamped both ways, filtered, on the translucent list,
    # blended by its alpha (SRC_ALPHA, ONE), from an 8-bit palette of ARGB8888 entries.
    listing = tmp / "dumps" / "textures.tsv"
    lines = listing.read_text(encoding="ascii").splitlines() if listing.exists() else []
    lens_line = f"64x64-{digest:016x}.png\t64\t64\tpal8-8888\tclamp\tclamp\ttranslucent\tseen\tbilinear"
    header = "name\twidth\theight\tformat\twrap_u\twrap_v\tlists\talpha\tfilter"
    if len(lines) != 3 or not lines[0].startswith("# ") or lines[1:] != [header, lens_line] \
            or "; 1 in its list" not in log:
        return f"--dump-textures: textures.tsv is {lines}\n{log}"
    before = listing.read_bytes()
    status, log = draw("--dump-textures", "dumps", shot=tmp / "dumped.ppm")
    if status or "0 textures written to dumps" not in log:            # it is there already
        return f"--dump-textures again: status {status}\n{log}"
    if listing.read_bytes() != before:
        return "--dump-textures again changed textures.tsv"

    # The same image at twice the size, in a pack's subfolder: the scene looks the same.
    pack = tmp / "pack"
    (pack / "lights").mkdir(parents=True)
    (pack / "notes.txt").write_text("not an image", encoding="ascii")
    write_png(pack / "lights" / f"lens-{digest:016x}.png", 128, 128,
              b"".join(rgba[(y // 2 * 64 + x // 2) * 4:(y // 2 * 64 + x // 2) * 4 + 4] for y in range(128) for x in range(128)))
    status, log = draw("--textures", "pack", "--wait-for-textures", shot=tmp / "packed.ppm")
    if status or "texture pack pack: 1 images\n" not in log or \
            "texture pack: 1 textures drawn from it, 1 images read (0 could not be)" not in log:
        return f"--textures: status {status}\n{log}"
    share, worst = compare(read_png(REFERENCE), read_ppm(tmp / "packed.ppm"))
    if share < REQUIRED:
        return f"--textures with the lens at twice the size: {share:.4%} of pixels within {TOLERANCE}/255 (worst {worst})"

    # Read in the background, as when playing: the first frame draws the lens as it was, and a
    # later one draws the pack's (paced to real time, so the reader has had time).
    result = subprocess.run([*run, exe, boot, "--scale", "1", "--no-vsync", "--mute", "--textures", "pack",
                             "--shot", f"40={tmp / 'later.ppm'}"], cwd=tmp, env=dict(env, KR_TEXTURE_READ_DELAY="200"),
                            capture_output=True, text=True, timeout=120)
    log = result.stdout + result.stderr
    waited = re.search(r"texture pack: (\d+) textures drawn from it \(1 first drawn as they were, until their image "
                       r"was ready\), 1 images read \(0 could not be\) in \d+ ms on \d+ threads", log)
    lost = re.search(r"(\d+) ms lost in all", log)
    if lost and int(lost[1]) > 10 * SLOW:           # The image was there before such a machine had drawn anything.
        waited = waited or re.search(r"texture pack: (\d+) textures drawn from it, 1 images read \(0 could not be\)", log)
    if result.returncode or not waited or int(waited.group(1)) < 1:
        return f"--textures read in the background: status {result.returncode}\n{log}"
    share, worst = compare(read_png(REFERENCE), read_ppm(tmp / "later.ppm"))
    if share < REQUIRED:
        return f"--textures read in the background: {share:.4%} of pixels within {TOLERANCE}/255 (worst {worst})"

    # A clear image instead: the lights the lens drew are gone, and nothing else changes.
    write_png(pack / "lights" / f"lens-{digest:016x}.png", 128, 128, bytes(128 * 128 * 4))
    status, log = draw("--textures", "pack", "--wait-for-textures", shot=tmp / "cleared.ppm")
    before, after = read_ppm(original)[2], read_ppm(tmp / "cleared.ppm")[2]
    darker = sum(after[i] + TOLERANCE < before[i] for i in range(0, len(before), 3))
    brighter = sum(after[i] > before[i] + TOLERANCE for i in range(len(before)))
    if status or darker < len(before) // 3 // 50 or brighter:
        return f"--textures with a clear lens: status {status}, {darker} pixels darker, {brighter} channels brighter\n{log}"

    status, log = draw("--textures", "no-such-pack", shot=tmp / "none.ppm")
    if status != 1 or "cannot read the texture pack no-such-pack" not in log:
        return f"--textures with no pack: status {status}\n{log}"
    return None


def read_ppm(path):
    magic, size, _, pixels = path.read_bytes().split(b"\n", 3)
    if magic != b"P6":
        raise ValueError(f"{path} is not a binary PPM")
    width, height = map(int, size.split())
    return width, height, pixels


def near(one, other):
    """Whether two runs drew the same. On a Mac a colour can be a step or two off from one run to the next, so there it is
    as with the reference: nearly all of them within the tolerance."""
    if one == other or sys.platform != "darwin" or len(one) != len(other):
        return one == other
    apart = [abs(a - b) for a, b in zip(one, other)]
    far = sum(d > TOLERANCE for d in apart)
    print(f"two pictures of the same: {sum(map(bool, apart)):,} of {len(apart):,} colours differ, {far:,} by more than {TOLERANCE}, "
          f"at most {max(apart)}", file=sys.stderr)
    return far <= (1 - REQUIRED) * len(apart)


def compare(expected, actual):
    """Share of pixels whose channels all lie within TOLERANCE, and the largest difference."""
    if expected[:2] != actual[:2]:
        raise ValueError(f"image sizes differ: {expected[:2]} and {actual[:2]}")
    a, b = expected[2], actual[2]
    close = worst = 0
    for i in range(0, len(a), 3):
        d = max(abs(a[i] - b[i]), abs(a[i + 1] - b[i + 1]), abs(a[i + 2] - b[i + 2]))
        close += d <= TOLERANCE
        worst = max(worst, d)
    return close / (len(a) // 3), worst


@contextlib.contextmanager
def own_display():
    """An X display without a screen for all of the tests: its number. (xvfb-run would start one for each, and now and then
    fails to clean up after it.)"""
    read, write = os.pipe()
    server = subprocess.Popen(["Xvfb", "-displayfd", str(write), "-screen", "0", "1280x960x24", "-noreset", "-nolisten", "tcp"],
                              pass_fds=(write,), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    os.close(write)
    try:
        with os.fdopen(read) as said:
            yield said.readline().strip()
    finally:
        server.terminate()
        server.wait(timeout=20)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"))
    parser.add_argument("--sdl", type=Path,
                        help="an unpacked SDL3 development archive (VC or mingw) or an SDL3 install prefix")
    parser.add_argument("--pkg-config", default="pkg-config")
    parser.add_argument("--sdl-cflags")
    parser.add_argument("--sdl-libs")
    parser.add_argument("--keep", type=Path, help="existing folder outside the checkout for the GPU frame (frame.ppm)")
    args = parser.parse_args(argv)

    cc = shutil.which(args.cc)
    if not cc:
        parser.error(f"compiler not found: {args.cc!r}")
    try:
        cflags, libs, dll = play.sdl_flags(args, os.name == "nt")
    except ValueError as exc:
        print(f"skipped: {exc}")
        return 77
    wrapper, display = [], contextlib.nullcontext()
    if os.name != "nt" and sys.platform != "darwin" and not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        if not shutil.which("Xvfb"):
            print("skipped: no display and no Xvfb")
            return 77
        display = own_display()

    with display as number, tempfile.TemporaryDirectory(prefix="kr-play-test-") as tmp:
        if number:
            wrapper = ["env", f"DISPLAY=:{number}"]
        tmp = Path(tmp).resolve()
        names = tmp / "play_names.c"                      # as tools/play.py writes it
        names.write_text('const char kr_play_name[] = "katana-recomp";\n'
                         'const char kr_play_disc[] = "the Afterglow scene";\n', encoding="utf-8")

        def build(name, scene, runtime, *flags):
            exe = tmp / (name + (".exe" if os.name == "nt" else ""))
            sources = [ROOT / scene, names, *[p for p in runtime if p.name != "kr_headless.c"], *sorted((ROOT / "runtime/lib").glob("*.c")),
                       *sorted((ROOT / "runtime/play").glob("*.c"))]
            subprocess.run([cc, "-std=c11", "-O1", *flags, "-ffp-contract=off", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Werror",
                            "-I", ROOT / "runtime/include", "-I", ROOT / "runtime/src", "-I", ROOT / "runtime/play", *cflags,
                            "-D_CRT_SECURE_NO_WARNINGS" if os.name == "nt" else "-D_DEFAULT_SOURCE", *sources, *libs,
                            *(["-lws2_32"] if os.name == "nt" else ["-lm"]), "-o", exe], check=True, cwd=tmp, timeout=300)
            return exe

        exe = build("afterglow_play", "tests/preview_demo.c", sorted((ROOT / "runtime/src").glob("*.c")), "-DAFTERGLOW_AGAIN")
        table, disc = tmp / "bars.csv", tmp / "bars.gdi"
        table.write_text("address,function\n8c010000,port_8c010000\n", encoding="ascii")
        native = argparse.Namespace(binary=None, waits=[], native=[ROOT / "tests/wide_demo.c"], overrides=[table])
        bars = build("bars_play", "tests/wide_demo.c", standalone.runtime(ROOT), *standalone.prepare(native, tmp))
        (tmp / "bars.iso").write_bytes(bytes(16 * 2048))
        disc.write_text("1\n3 45000 4 2048 bars.iso 0\n", encoding="ascii")
        if dll and dll.is_file():
            shutil.copy2(dll, tmp / dll.name)
        boot = tmp / "empty-test.bin"
        boot.write_bytes(bytes(2))
        frame = tmp / "frame.ppm"
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith("KR_")}
        result = subprocess.run([*wrapper, exe, boot, "--scale", "1", "--unthrottled", "--shot", f"1={frame}"],
                                cwd=tmp, env=env, capture_output=True, text=True, timeout=120)
        if result.returncode or not frame.is_file():
            print(result.stdout + result.stderr, file=sys.stderr)
            print(f"the play build exited with status {result.returncode}", file=sys.stderr)
            return 1
        share, worst = compare(read_png(REFERENCE), read_ppm(frame))
        if args.keep:
            shutil.copy2(frame, args.keep / "frame.ppm")
        wrong_textures = check_textures(wrapper, exe, boot, tmp, env, frame)
        wrong_input = (check_input(wrapper, exe, boot, tmp, env) or check_changed_bindings(wrapper, exe, boot, tmp, env)
                       or check_pointer(wrapper, exe, boot, tmp, env) or check_writing(wrapper, exe, boot, tmp, env)
                       or check_focus(wrapper, exe, boot, tmp, env))
        wrong_vibration = check_vibration(wrapper, exe, boot, tmp, env)
        wrong_states = check_states(wrapper, exe, boot, tmp, env)
        wrong_surfaces = check_surfaces(wrapper, exe, boot, tmp, env)
        wrong_presentation = check_presentation(wrapper, exe, boot, tmp, env)
        wrong_read_back = check_read_back(wrapper, exe, boot, tmp, env)
        wrong_parts = check_parts(wrapper, exe, boot, tmp, env, frame)
        wrong_shapes = check_shapes(wrapper, bars, boot, disc, tmp, env)
        wrong_pace = check_pace(wrapper, exe, boot, tmp, env)
        wrong_check = check_rollback_check(wrapper, exe, boot, tmp, env)
        wrong_online = check_online(wrapper, exe, boot, tmp, env)
        wrong_waiting = None if wrong_online else check_waiting(wrapper, exe, boot, tmp, env, frame)
    print(f"{share:.4%} of pixels within {TOLERANCE}/255 of the CPU preview (largest difference {worst})")
    if share < REQUIRED:
        print(result.stdout + result.stderr, file=sys.stderr)
        print(f"expected at least {REQUIRED:.1%}", file=sys.stderr)
        return 1
    print("Live renderer test passed")
    if wrong_textures:
        print(wrong_textures, file=sys.stderr)
        return 1
    print("Texture pack test passed")
    if wrong_input:
        print(wrong_input, file=sys.stderr)
        return 1
    print(f"Live input test passed ({len(INPUT_RUNS)} staged runs)")
    if wrong_vibration:
        print(wrong_vibration, file=sys.stderr)
        return 1
    print("Vibration test passed")
    if wrong_states:
        print(wrong_states, file=sys.stderr)
        return 1
    print("Save state test passed")
    if wrong_surfaces:
        print(wrong_surfaces, file=sys.stderr)
        return 1
    print("Surface filtering test passed")
    if wrong_presentation:
        print(wrong_presentation, file=sys.stderr)
        return 1
    print("Final picture test passed")
    if wrong_read_back:
        print(wrong_read_back, file=sys.stderr)
        return 1
    print("Frame read-back test passed")
    if wrong_parts:
        print(wrong_parts, file=sys.stderr)
        return 1
    print("Test of a picture in parts passed")
    if wrong_shapes:
        print(wrong_shapes, file=sys.stderr)
        return 1
    print("Window shape test passed")
    if wrong_pace:
        print(wrong_pace, file=sys.stderr)
        return 1
    print("Pace test passed")
    if wrong_check:
        print(wrong_check, file=sys.stderr)
        return 1
    print("Rollback check test passed")
    if wrong_online:
        print(wrong_online, file=sys.stderr)
        return 1
    print("Online play test passed")
    if wrong_waiting:
        print(wrong_waiting, file=sys.stderr)
        return 1
    print("Test of the waiting page passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
