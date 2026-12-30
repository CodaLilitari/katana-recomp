# Keyboard, mouse and gamepads

The [play build](play.md) gives the game up to four Dreamcast controllers, one per player. What drives them is a table of bindings: which key, mouse button or gamepad control is which controller button, and which player the keyboard and each gamepad play for. A built-in table works with no setup, and a game project supplies its own as a text file. The code is [`runtime/play/kr_input.c`](../runtime/play/kr_input.c), which knows nothing about SDL and is tested on its own.

## What works without a file

| Input | Controller |
| --- | --- |
| Arrow keys or W A S D | Direction pad |
| J (or Space), K, U, I | A, B, X, Y |
| Q, E | Left and right triggers |
| Enter | Start |
| A gamepad | Face buttons by position (bottom is A), direction pad, left stick, triggers, Start |
| Tab (hold) | Fast forward |

**Every gamepad connected plays the one controller.** Pads can be plugged in and pulled out while the game runs, up to eight at once. Buttons held on any of them are held, and the stick pushed furthest wins. The mouse does nothing until a bindings file gives it a part, and a file can [give players 2 to 4 their own controllers](#two-to-four-players).

The window keeps six keys for itself, and they cannot be bound: Esc quits, or does [what a game wants there](#menus-that-can-be-pointed-at), F5 saves the game's state and F9 loads it back ([save states](state.md)), F10 lets go of the mouse or takes it again, F11 switches full screen, and F12 saves the frame. In a game that has more than one view F8 changes it, unless the bindings use that key.

## A bindings file

```sh
kr_play 1ST_READ.BIN --disc TRACKS --bindings controls.txt
kr_play --print-bindings > controls.txt        # the built-in table, as a file to start from
kr_play --bindings controls.txt --print-bindings   # check a file: prints what it results in, or what is wrong
python -B tools/bindings.py controls.txt       # the same check without a play build: needs only a C compiler
```

A file changes the built-in table line by line, and `--bindings` can be given more than once. **A line for a button replaces everything that was bound to that button**; a line with nothing after the `=` leaves it unbound. Names ignore case and `#` starts a comment. A file with anything wrong in it is refused whole, with the line number, before a window opens. A player who started the program without a terminal gets that in a message box.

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
| `key:` | `A` to `Z`, `0` to `9`, `F1` to `F4`, `F6` to `F8`, `Enter` `Space` `Tab` `Backspace` `CapsLock`, `Up` `Down` `Left` `Right`, `Insert` `Delete` `Home` `End` `PageUp` `PageDown`, `LShift` `RShift` `LCtrl` `RCtrl` `LAlt` `RAlt`, `Minus` `Equals` `LeftBracket` `RightBracket` `Backslash` `Semicolon` `Apostrophe` `Grave` `Comma` `Period` `Slash`, and the keypad: `KP-0` to `KP-9`, `KP-Enter` `KP-Plus` `KP-Minus` `KP-Multiply` `KP-Divide` `KP-Period` |
| `mouse:` | `left` `middle` `right` `x1` `x2` (the side buttons), `wheel-up` `wheel-down` |
| `pad:` buttons | `south` `east` `west` `north` (the face buttons by position), `start` `back` `guide`, `left-shoulder` `right-shoulder`, `left-stick` `right-stick` (pressing a stick in), `dpad-up` `dpad-down` `dpad-left` `dpad-right` |
| `pad:` sticks and triggers | `lstick-left` `lstick-right` `lstick-up` `lstick-down`, the same for `rstick-`, `left-trigger` `right-trigger` |

Keys are named by where they are on a US keyboard, so `key:W` is the same physical key on any layout. For the key immediately left of the number row’s `1`, `key:^` and `key:Caret` are aliases for `key:Grave` (scancode 53). Printed bindings always use `key:Grave`. Shift+6 uses two separate keys.

- **Anything can go on anything.** A key on a stick direction or a trigger pushes it all the way. A pad's stick or trigger on a button presses it from half way.
- **A pad's stick has a round dead zone**, `pad-deadzone` of its travel (0.15 unless set), and the rest of the travel is stretched over the whole range. So a worn stick rests at rest and full push is still full.
- **A wheel notch is a press three frames long**, with two frames up before the next, so a game sees each notch as its own press. At most eight wait their turn.
- **A press shorter than a frame still counts.** The game reads its controller once a frame. A key, mouse button or gamepad button that went down and came up again between two readings shows as pressed for one frame instead of not at all.
- **Read at the last moment.** Alone, the controls are read after the frame's wait, right before the game asks for them. Until 22 December 2026 they were read before it, and on a quick PC, which waits most of a frame, that made every press some 14 ms older than it had to be. Online they are still read before the wait and sent at once, because the reading has a line to travel. Every run says at its end [how old they were](play.md#how-a-run-went).
- **Losing the keyboard lets go of everything.** When the window stops being the one typed into, every key and mouse button counts as released, because no key-up arrives for a key let go somewhere else.

### Changing them while the game runs

**A file that has changed is read again when the window gets the keyboard back.** So controls can be tried at once: change them in an editor or in [a window made for it](#a-window-for-it), click on the game, and they count. The built-in table and all files that were given are read anew, as at the start. How many players there are and who drives which port stays as it was when the game started, because the controllers are plugged in then. A file with a mistake changes nothing, and stderr says what is wrong with it.

### A window for it

[`kr_input.c`](../runtime/play/kr_input.c) needs nothing else of Katana, so a start window or a settings program can be linked with it and lets players choose their controls without editing a file. [OpenDemolition's start window](https://github.com/CodaLilitari/OpenDemolition/blob/main/launcher/start.c) does that. Four functions in [`kr_input.h`](../runtime/play/kr_input.h) are there for it:

| Function | What it does |
| --- | --- |
| `kr_input_value("up")` | what stands after the `=` in the line `up` now: `key:W key:Up pad:dpad-up`. For every line that `--print-bindings` prints |
| `kr_input_name(KR_IS_KEY, code)` | what a file calls something that was just pressed, turned or pushed, or NULL if it cannot be bound. Keys, buttons and axes have SDL's numbers |
| `kr_input_change(text, "up", "key:T")` | the text of a file with another value in that line, and everything else as it was, the player's own notes too |
| `kr_input_problem()` | why the last file or text was refused, with its line number |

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

### Menus that can be pointed at

A console's menus are made for a pad. A game can have the mouse in them all the same, with an arrow and clicks, as people expect it on a PC. `kr_overlay_register_pointer` ([`kr_overlay.h`](../runtime/include/kr/kr_overlay.h)) takes two functions for that:

- **`is_free`** says whether the arrow is the player's now. While it is, the window lets go of the mouse whatever the bindings say, and nothing that it does steers or fires. When it is not, a menu that has closed for a match, the window takes it again. What was held at that moment is let go of, so the click that begins a match is no shot, and the last shot no click.
- **`does`** is asked for each reading of the controls while the arrow is free. It is told where that is in the game's picture, what is pressed and how far the wheel was turned, and returns the controller's buttons that this stands for. They reach the game as if the player had pressed them on a pad. So nothing of it has to be known to the other players online, and the game's own menus stay as they are.

Neither may change anything in the game. How a game knows what is where is its own affair. OpenDemolition's port notes it as it draws ([`port/pointer.h`](https://github.com/CodaLilitari/OpenDemolition/blob/main/port/pointer.h)): the place of each line, and how many presses away from the chosen one it is.

An arrow that has not moved for three seconds is hidden, in every game, until it moves again. A mouse that only trembles, by less than four pixels of the game's picture, has not moved.

**Esc** quits, which on a PC is rarely what somebody wants who is in the middle of a match. With `kr_overlay_register_escape` a game has it press a button there, Start or B say, and quit only from its first page.

**Names.** On a console one goes through the alphabet for each letter. While a game that has called `kr_overlay_register_writing` asks for a name, the keys that write something do not do what they are bound to, and the game gets the characters. Enter, Esc and the arrows stay as they are. This is for menus that nobody else has part in: the characters do not go through a controller, so online nobody else would know of them.

## Vibration

A game that says how strongly the motors in its controllers run has the player's gamepad shake. Its C registers a function for that when it starts, `kr_overlay_register_rumble` ([`kr_overlay.h`](../runtime/include/kr/kr_overlay.h)). The window asks it once for each frame it shows, for each port: 0 to 255. The game does not notice, so its state and [online play](online.md) stay as they are. Frames that are only [played again](online.md#rollback) shake nothing.

- **The gamepad in the player's hands shakes**, which is the one used last on that port. A button on it counts as use, and a stick or trigger pushed at least half way, which a worn stick at rest is not. Once a key, a mouse button or the mouse does something for that port, no gamepad shakes there until one is used again. So nothing rattles on the table while its owner types. Online only the gamepad of the player at this computer shakes.
- **`pad-vibration`** in a bindings file is how strongly: 1 unless set, 0.5 for half, 0 for not at all.
- **Whatever a game asks for lasts for five frames at least**, 83 ms, unless something stronger comes. Games ask for a single frame now and then, and a weight on a motor takes longer than that to get going: a click of the small one that [Texas Instruments measured](https://ti.com/lit/SLOA194) took 50 ms.
- **Most gamepads have two motors, a heavy and a light one.** The heavy one does it, from a fifth of its strength on, as less hardly turns it, and in the upper half the light one joins in. Both are guesses. **Nobody has held a gamepad while this ran**, and nothing has been measured on one.
- **It ends by itself** after a quarter of a second in which the window shows nothing new, as while it waits for another player.

A game that is recompiled with its console's libraries has no motors: the [controller bus](maple.md) has no vibration pack to find.

## Two to four players

Three lines in a bindings file say how many controllers the game has and who plays which:

| Line | Means | Unless set |
| --- | --- | --- |
| `players = N` | the game has controllers in ports A onwards: 1 to 4 of them | `1` |
| `keyboard = P` | the port the keyboard and the mouse play, `A` to `D` | `A` |
| `pads = P P …` | the port each gamepad plays, in the order the gamepads are numbered. A gamepad past the list plays the last port listed. `auto`: with one player every gamepad plays port A, as the keyboard does; with more, the gamepads take the ports the keyboard does not, in order | `auto` |

```text
players = 2        # the keyboard and mouse are player 1, and every gamepad player 2
```

```text
players = 2
pads = A B         # a gamepad each; the keyboard plays alongside the first
```

- **Gamepads are numbered as they are found**, from 1, and each takes the lowest number free. The window says as it finds one: `katana-recomp: gamepad 2, port B: Xbox Wireless Controller`. A gamepad pulled out and plugged back in, with the others left alone, gets its number back and plays for the same player.
- **One table of bindings serves every port.** `a = key:J pad:south` makes J the A button of the keyboard's port, and a gamepad's south button the A button of whichever port that gamepad plays. Two people on one keyboard, each with their own keys, cannot be set up yet.
- **The keyboard and the gamepads must play ports the game has.** A file that sends either past `players` is refused, saying which: `keyboard names port C, but players = 2 gives controllers to ports A and B only`.
- **Any player can fast-forward**, with whatever `fast` is bound to on their keyboard or gamepad.
- **Set it before the game starts.** A game offers a mode for two only when it finds a second controller, and the controllers are plugged in as the window opens. In Demolition, 2 PLAYER GAMES does nothing without one.

## How it is checked

- **[`tests/test_input.c`](../tests/test_input.c)** runs with the other suites in `tools/test_runtime.py`. It covers every built-in binding, the dead zone, several pads at once and a pad pulled out, the file format with 40 wrong files that must change nothing, the wheel's presses, both ways of steering with exact stick positions, one to four players with the keyboard and the pads on every kind of port (24 more wrong files), presses shorter than a frame, and which gamepad each player has in hand, and what a window for the bindings needs: a value for every line, a name for all that can be bound and read back, and 18 files with one line changed. 136 deliberate faults in `kr_input.c` each make it fail.
- **[`tools/test_play.py`](../tools/test_play.py)** then checks the path through SDL. It builds the play program around the test scene and stages input on SDL's own event queue: key presses, mouse movement, buttons and wheel, losing the keyboard, and SDL virtual gamepads that are plugged in, used and pulled out, up to three at once for three players. It compares each controller the game would be given, frame by frame, with what is expected, also after it has changed the bindings file while the program ran. Then the scene pretends to have a menu that can be pointed at, for a while, and the test looks at what it is told of the mouse, what that presses, who has the mouse before and after, and what Esc does. 20 deliberate faults in that each make it fail. In another it asks for a name, with 9 faults more. 19 deliberate faults in the window's side of this each make it fail, among them counting frames by the window's own calls, every port reporting as B, and a gamepad taking the highest free number. It also has the scene run its controllers' motors, for a moment and for long, for one player and for two, with frames played again, in a game that stands still, and online, and compares what each virtual gamepad is told and when. 17 deliberate faults in that each make it fail.
- **[`tools/bindings.py`](../tools/bindings.py)**, the checker that needs no play build, is tested by `tests/test_bindings.py` with the other Python tests.
- **Stick positions do not depend on the game.** A recompiled program sets the processor's rounding as its own arithmetic needs, often towards zero, and that reaches host code called from it. `kr_input_frame` puts rounding to nearest for itself and restores what it found.

Both ran on Linux with GCC 13 on 15 December 2026, the second under Xvfb with SDL 3.4.

**On Windows**, the same day, OpenDemolition's build with these bindings ran on an NVIDIA GeForce RTX 5070 Ti under Windows 11, driven by Claude through computer use: keys and mouse movement went in through Windows' own input path and took the game from its intro to a battle on Hoth, where W drove, D turned and moving the mouse turned the car. That run found the short-press fault: the tool taps a key for less than a frame, and before the fix those taps never reached the game. **No person has played on this code yet, and no physical gamepad has been tried.** Nor has a gamepad tap shorter than a frame: SDL's button events carry it, and SDL's virtual gamepads cannot produce one.

### Staging input yourself

Two variables make a run reproducible without a person:

```sh
KR_LOG_INPUT=1 KR_PLAY_INPUT="60:+Enter,66:-Enter,120:mx40,130:m+1,140:m-1" kr_play 1ST_READ.BIN --disc TRACKS --bindings controls.txt
```

`KR_LOG_INPUT` prints the controller whenever it changes: `katana-recomp: input: frame 60 buttons 0008 stick 80 80 triggers 00 00`. It also says how strongly gamepads shake, the heavy motor and then the light one, up to FFFF: `katana-recomp: input: frame 412 gamepad 1 shakes 69E9 0000`. A staged gamepad has a line more for what reaches it from SDL: `staged gamepad 1 is told 69E9 0000`. `KR_PLAY_INPUT` is a comma-separated list of `FRAME:WHAT`, frames not decreasing. Both number frames as [controller scripts](maple.md#headless-input) do, by the virtual clock, so an event staged at frame 90 and a script entry at frame 90 reach the game on the same controller poll. (The runtime calls the window at line 480 of each frame, just before that frame's poll; counting those calls instead would put every event a frame early. In OpenDemolition that made the whole game run a frame ahead of its script, so every numbered render request showed another moment.)

| `WHAT` | Stages |
| --- | --- |
| `+KEY`, `-KEY` | a key going down or up, by its bindings-file name (the window's own keys too). `+KEY` for one that is still down is a repetition |
| `m+N`, `m-N` | mouse button N going down or up (1 left, 2 middle, 3 right) |
| `mxN` | the mouse moving N counts to the right (negative: left) |
| `mpX/Y` | the arrow being at X, Y in the game's picture, for [menus that can be pointed at](#menus-that-can-be-pointed-at) |
| `wN` | N wheel notches away from you (negative: towards you) |
| `f-`, `f+` | the window losing the keyboard, or getting it back |
| `p+`, `p-` | a gamepad plugged in or pulled out |
| `b+N`, `b-N` | that gamepad's button N, in [SDL's numbering](https://wiki.libsdl.org/SDL3/SDL_GamepadButton) |
| `aN=V` | its axis N at V, −32768 to 32767 |

Up to eight gamepads can be staged: `P/` before `p`, `b` or `a` names gamepad P, 1 to 8 (`2/p+`, `2/b+0`), and without it the gamepad is the first. Only gamepads are numbered: `2/+J` is refused.

These go through `SDL_PushEvent` and SDL's virtual joystick, so they take the same way in as real ones from the event queue on. The operating system's part, from the device to SDL, is the one thing they do not exercise.

With `KR_PLAY_INPUT` set, gamepads count while the window is not in front. SDL otherwise drops a gamepad's moves away from where it first saw each stick while the window does not have the keyboard, and takes the first value it sees for that centre, so a pad plugged in and pushed in the same frame keeps the push as its centre. On Windows on 15 December 2026, a run started by a script behind another window took a staged stick to the right and never brought it back; a window on Linux under Xvfb had the keyboard and showed nothing wrong. Without staged input SDL's rule stands, as a player expects: a gamepad steers nothing while the window is in the background, except back to the centre.

Nor does a staged key come up because the window really loses the keyboard; only `f-` does that. Otherwise the player lets go of every key then, since no key-up comes for one let go elsewhere. On 22 December 2026 a key that a script held in a menu came up two frames early on a PC somebody was using, most likely for that reason, and 373 frames differed from the same run on Linux. With the key let go two frames early there too, all of them were the same.

## Not done yet

- **Two people on one keyboard.** The keyboard plays one port; giving some of its keys to another player needs bindings per port.
- **Vibration in somebody's hands.** What a gamepad is told is tested, and what it feels like is not.
- **Analog face buttons, a second stick and the controller's other buttons** (C, Z, D) are not modelled. No standard Dreamcast pad has them.
