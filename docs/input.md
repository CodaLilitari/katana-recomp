# Keyboard, mouse and gamepads

The [play build](play.md) gives the game one Dreamcast controller. What drives it is a table of bindings: which key, mouse button or gamepad control is which controller button. A built-in table works with no setup, and a game project supplies its own as a text file. The code is [`runtime/play/kr_input.c`](../runtime/play/kr_input.c), which knows nothing about SDL and is tested on its own.

## What works without a file

| Input | Controller |
| --- | --- |
| Arrow keys or W A S D | Direction pad |
| J (or Space), K, U, I | A, B, X, Y |
| Q, E | Left and right triggers |
| Enter | Start |
| A gamepad | Face buttons by position (bottom is A), direction pad, left stick, triggers, Start |
| Tab (hold) | Fast forward |

**Every gamepad connected plays the one controller.** Pads can be plugged in and pulled out while the game runs, up to eight at once. Buttons held on any of them are held, and the stick pushed furthest wins. The mouse does nothing until a bindings file gives it a part.

The window keeps four keys for itself, and they cannot be bound: Esc quits, F10 lets go of the mouse or takes it again, F11 switches full screen, and F12 saves the frame.

## A bindings file

```sh
kr_play 1ST_READ.BIN --disc TRACKS --bindings controls.txt
kr_play --print-bindings > controls.txt        # the built-in table, as a file to start from
kr_play --bindings controls.txt --print-bindings   # check a file: prints what it results in, or what is wrong
python -B tools/bindings.py controls.txt       # the same check without a play build: needs only a C compiler
```

A file changes the built-in table line by line, and `--bindings` can be given more than once. **A line for a button replaces everything that was bound to that button**; a line with nothing after the `=` leaves it unbound. Names ignore case and `#` starts a comment. A file with anything wrong in it is refused whole, with the line number, before a window opens.

```text
# fire with the mouse, and look behind with R
right-trigger = mouse:left key:LCtrl pad:right-trigger
left-trigger  = mouse:right pad:left-trigger
y             = key:R pad:north
b             = mouse:wheel-up mouse:wheel-down pad:east
mouse-steer   = turn
```

**What can be bound to (the left side):** `a` `b` `x` `y` `start`, the direction pad `up` `down` `left` `right`, the stick `stick-left` `stick-right` `stick-up` `stick-down`, the triggers `left-trigger` `right-trigger`, and `fast` for fast forward. Up to eight things can be bound to each.

**What can be bound (the right side):**

| Kind | Names |
| --- | --- |
| `key:` | `A` to `Z`, `0` to `9`, `F1` to `F9`, `Enter` `Space` `Tab` `Backspace` `CapsLock`, `Up` `Down` `Left` `Right`, `Insert` `Delete` `Home` `End` `PageUp` `PageDown`, `LShift` `RShift` `LCtrl` `RCtrl` `LAlt` `RAlt`, `Minus` `Equals` `LeftBracket` `RightBracket` `Backslash` `Semicolon` `Apostrophe` `Grave` `Comma` `Period` `Slash`, and the keypad: `KP-0` to `KP-9`, `KP-Enter` `KP-Plus` `KP-Minus` `KP-Multiply` `KP-Divide` `KP-Period` |
| `mouse:` | `left` `middle` `right` `x1` `x2` (the side buttons), `wheel-up` `wheel-down` |
| `pad:` buttons | `south` `east` `west` `north` (the face buttons by position), `start` `back` `guide`, `left-shoulder` `right-shoulder`, `left-stick` `right-stick` (pressing a stick in), `dpad-up` `dpad-down` `dpad-left` `dpad-right` |
| `pad:` sticks and triggers | `lstick-left` `lstick-right` `lstick-up` `lstick-down`, the same for `rstick-`, `left-trigger` `right-trigger` |

Keys are named by where they are on a US keyboard, so `key:W` is the same physical key on any layout.

- **Anything can go on anything.** A key on a stick direction or a trigger pushes it all the way. A pad's stick or trigger on a button presses it from half way.
- **A pad's stick has a round dead zone**, `pad-deadzone` of its travel (0.15 unless set), and the rest of the travel is stretched over the whole range. So a worn stick rests at rest and full push is still full.
- **A wheel notch is a press three frames long**, with two frames up before the next, so a game sees each notch as its own press. At most eight wait their turn.
- **Losing the keyboard lets go of everything.** When the window stops being the one typed into, every key and mouse button counts as released, because no key-up arrives for a key let go somewhere else.

## The mouse

A file that binds a mouse button or sets `mouse-steer` makes the window hold the pointer: it is hidden, and its movement goes to the game instead of leaving the window. F10 lets it go, and F10 or a click in the window takes it again. That click is not passed on as a press. Letting go of the pointer releases the mouse's buttons and stops its steering; keys held meanwhile stay held.

`mouse-steer` chooses what sideways movement does to the stick:

| `mouse-steer` | The mouse is | Settings |
| --- | --- | --- |
| `off` | not used for steering | |
| `turn` | an amount of turning: moving it further turns further, and it stops when the mouse stops | `mouse-turn`, `mouse-ease`, `mouse-bank` |
| `wheel` | a steering wheel: where it is is how far the stick is over | `mouse-wheel`, `mouse-centre` |

- **`turn`.** `mouse-turn` is how many counts of movement ask for one frame of turning at the game's fastest (12 unless set). What is asked is owed to the stick, and each frame gives the share `mouse-ease` of what is owed (1 unless set: all of it), never more than full lock. The rest stays owed, up to `mouse-bank` frames of full turning (20 unless set). A small `mouse-ease` turns a flick of the mouse into a longer, gentler push on the stick that adds up to the same amount. Games that smooth their steering need that: see the measurements a game project makes, for example [OpenDemolition's](https://github.com/CodaLilitari/demolition-dc-recomp/blob/main/docs/controls.md).
- **`wheel`.** `mouse-wheel` is the counts from centre to full lock (300 unless set). Movement past full lock is not saved up, so coming back starts at once. Each frame the wheel comes back towards the centre by the share `mouse-centre` of where it is (0.05 unless set; 0 is a wheel that stays where it is put).
- **Undoing a game's steering curve.** Many games do not turn in proportion to the stick. `mouse-power` and `mouse-full` describe a game that turns as (stick ÷ `mouse-full`) to the power `mouse-power`, and fastest from `mouse-full` on (out of 127). The mouse's steering is then handed over as the stick position that turns as much as was asked. Unless set they are 1 and 127: no curve. These two only shape the mouse; a pad's stick reaches the game as it is.

Keys or a pad's stick and the mouse add up, and stop at the stick's end. Only sideways movement steers.

## How it is checked

- **[`tests/test_input.c`](../tests/test_input.c)** runs with the other suites in `tools/test_runtime.py`. It covers every built-in binding, the dead zone, several pads at once and a pad pulled out, the file format with 35 wrong files that must change nothing, the wheel's presses, and both ways of steering with exact stick positions. 54 deliberate faults in `kr_input.c` each make it fail.
- **[`tools/test_play.py`](../tools/test_play.py)** then checks the path through SDL. It builds the play program around the test scene and stages input on SDL's own event queue: key presses, mouse movement, buttons and wheel, losing the keyboard, and an SDL virtual gamepad that is plugged in, used and pulled out. It compares the controller the game would be given, frame by frame, with what is expected. Twelve deliberate faults in the window's side of this each make it fail, among them counting frames by the window's own calls.
- **[`tools/bindings.py`](../tools/bindings.py)**, the checker that needs no play build, is tested by `tests/test_bindings.py` with the other Python tests.
- **Stick positions do not depend on the game.** A recompiled program sets the processor's rounding as its own arithmetic needs, often towards zero, and that reaches host code called from it. `kr_input_frame` puts rounding to nearest for itself and restores what it found.

Both ran on Linux with GCC 13 on 15 December 2026, the second under Xvfb with SDL 3.4. **Nobody has yet pressed a real key, moved a real mouse or held a real gamepad on this code**, and it has not run on Windows.

### Staging input yourself

Two variables make a run reproducible without a person:

```sh
KR_LOG_INPUT=1 KR_PLAY_INPUT="60:+Enter,66:-Enter,120:mx40,130:m+1,140:m-1" kr_play 1ST_READ.BIN --disc TRACKS --bindings controls.txt
```

`KR_LOG_INPUT` prints the controller whenever it changes: `katana-recomp: input: frame 60 buttons 0008 stick 80 80 triggers 00 00`. `KR_PLAY_INPUT` is a comma-separated list of `FRAME:WHAT`, frames not decreasing. Both number frames as [controller scripts](maple.md#headless-input) do, by the virtual clock, so an event staged at frame 90 and a script entry at frame 90 reach the game on the same controller poll. (The runtime calls the window at line 480 of each frame, just before that frame's poll; counting those calls instead would put every event a frame early. In OpenDemolition that made the whole game run a frame ahead of its script, so every numbered render request showed another moment.)

| `WHAT` | Stages |
| --- | --- |
| `+KEY`, `-KEY` | a key going down or up, by its bindings-file name (the window's own keys too) |
| `m+N`, `m-N` | mouse button N going down or up (1 left, 2 middle, 3 right) |
| `mxN` | the mouse moving N counts to the right (negative: left) |
| `wN` | N wheel notches away from you (negative: towards you) |
| `f-` | the window losing the keyboard |
| `p+`, `p-` | a gamepad plugged in or pulled out |
| `b+N`, `b-N` | that gamepad's button N, in [SDL's numbering](https://wiki.libsdl.org/SDL3/SDL_GamepadButton) |
| `aN=V` | its axis N at V, −32768 to 32767 |

These go through `SDL_PushEvent` and SDL's virtual joystick, so they take the same way in as real ones from the event queue on. The operating system's part, from the device to SDL, is the one thing they do not exercise.

## Not done yet

- **One controller.** The [controller model](maple.md) answers on port A only. A second player needs it to answer on more ports, and then a way to say which pad is whose.
- **No vibration.** The model has no vibration pack, so a gamepad's rumble is never driven.
- **Analog face buttons, a second stick and the controller's other buttons** (C, Z, D) are not modelled. No standard Dreamcast pad has them.
- **Changing bindings while the game runs.** A file is read at start-up only.
