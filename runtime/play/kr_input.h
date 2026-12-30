/* Input: what the keyboard, the mouse and the gamepads do, as the state of the controllers
 * in ports A to D.
 *
 * Nothing here knows SDL. A front end reports what happened (a key went down, the mouse
 * moved, a pad's stick is here) and asks once a frame for the controllers the game should
 * see. Which key, mouse button or pad button is which controller button is a table of
 * bindings: built in, or read from a text file (docs/input.md). The same file says how many
 * controllers there are, and which port the keyboard and each gamepad drive.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_INPUT_H
#define KR_INPUT_H

#include <stdint.h>
#include <stdio.h>

typedef struct {
    uint16_t buttons;                 /* Maple mask, active high (docs/maple.md) */
    uint8_t x, y;                     /* the stick, 128 at rest: 0 is full left or full up */
    uint8_t left, right;              /* the triggers, 0 released */
    int fast;                         /* the fast-forward binding is held */
} kr_input_state;

enum { KR_INPUT_PADS = 8 };           /* gamepads taken at once, as slots 0 to 7 */
enum { KR_INPUT_PORTS = 4 };          /* controllers the game can be given: ports A to D, 0 to 3 */

/* Gamepad buttons and axes, numbered as SDL numbers them. */
enum {
    KR_PAD_SOUTH, KR_PAD_EAST, KR_PAD_WEST, KR_PAD_NORTH, KR_PAD_BACK, KR_PAD_GUIDE, KR_PAD_START,
    KR_PAD_LEFT_STICK, KR_PAD_RIGHT_STICK, KR_PAD_LEFT_SHOULDER, KR_PAD_RIGHT_SHOULDER,
    KR_PAD_DPAD_UP, KR_PAD_DPAD_DOWN, KR_PAD_DPAD_LEFT, KR_PAD_DPAD_RIGHT, KR_PAD_BUTTONS
};
enum {
    KR_PAD_LEFT_X, KR_PAD_LEFT_Y, KR_PAD_RIGHT_X, KR_PAD_RIGHT_Y,
    KR_PAD_LEFT_TRIGGER, KR_PAD_RIGHT_TRIGGER, KR_PAD_AXES
};

/* The play window's own keys, as keyboard usage numbers. They cannot be bound. */
enum { KR_KEY_ESCAPE = 41, KR_KEY_F5 = 62, KR_KEY_F9 = 66, KR_KEY_F10 = 67, KR_KEY_F11 = 68, KR_KEY_F12 = 69 };

/* The built-in bindings, with everything released. */
void kr_input_reset(void);

/* A bindings file, or the same text from memory, over the bindings in force. A line that
 * names a button replaces what was bound to it. Returns 0, with a message on stderr that
 * names the line, and changes nothing, when anything in it is wrong. */
int kr_input_load(const char *path);
int kr_input_parse(const char *text, const char *name);

/* While the game runs, after a file has changed: the built-in bindings and these files over them, in place of those in force. How many
 * players there are and who drives which port stays as it was when the game started. Returns 0, and changes nothing, when a file is
 * refused. */
int kr_input_load_again(const char *const *paths, int count);

/* The bindings in force, as a file kr_input_load reads back to the same bindings. */
void kr_input_print(FILE *out);

/* A key's number by the name bindings files use for it, the window's own keys included; -1 if there is none. */
int kr_input_key_named(const char *name);

/* For a program in which players change their controls (docs/input.md#a-window-for-it).
 *
 * kr_input_value: what is after the = in the line NAME of such a file now, "key:W key:Up pad:dpad-up" for "up". NULL if no line has
 * that name. It holds until the next call. */
const char *kr_input_value(const char *name);

/* What a file calls something that was just used, "key:W" or "pad:lstick-left". NULL if it cannot be bound, as the window's own keys.
 * The number is a key's, a mouse button's, 1 or -1 for a wheel turned away or towards, a pad button's, or that of a pad's axis
 * with a direction, KR_PAD_LEFT_X + 1 for right and -(KR_PAD_LEFT_X + 1) for left. */
enum kr_input_kind { KR_IS_KEY, KR_IS_MOUSE_BUTTON, KR_IS_WHEEL, KR_IS_PAD_BUTTON, KR_IS_PAD_AXIS };
const char *kr_input_name(enum kr_input_kind kind, int number);

/* A file's text with VALUE in the line NAME, and everything else as it was, notes too. Without such a line there is one more at the
 * end. The caller frees it. NULL if there is no memory. */
char *kr_input_change(const char *text, const char *name, const char *value);

/* Why the last file or text was refused, "controls.txt:7: no key, mouse button or pad control is called \"key:Foo\"". */
const char *kr_input_problem(void);

/* What happened. A press is held until it is let go, and shows in at least the next frame,
 * so a tap shorter than a frame still counts. A key is its USB keyboard usage number, which
 * is SDL's scancode. A mouse
 * button is 1 left, 2 middle, 3 right, 4 and 5 the side buttons. Mouse movement is in
 * counts, right and down positive; a wheel notch is 1 away from the user, -1 towards.
 * A pad is a slot, 0 to KR_INPUT_PADS - 1; an axis runs -32768 to 32767, a trigger 0 to 32767. */
void kr_input_key(unsigned code, int down);
void kr_input_mouse_button(unsigned button, int down);
void kr_input_mouse_motion(float dx, float dy);
void kr_input_mouse_wheel(float notches);
void kr_input_pad_button(int pad, unsigned button, int down);
void kr_input_pad_axis(int pad, unsigned axis, int value);
void kr_input_pad_removed(int pad);

/* The window lost the keyboard: every key and mouse button is up, and the mouse's steering is at rest. */
void kr_input_release_all(void);

/* The window let go of the pointer: the mouse's buttons are up and its steering is at rest; keys stay as they are. */
void kr_input_release_mouse(void);

/* Once a frame: every port's controller as it is now, out[0] being port A's. A port that
 * nothing drives is at rest. Mouse movement since the last call is used up. A port's fast is
 * set when the keyboard or a gamepad that drives it holds the fast-forward binding. */
void kr_input_ports(kr_input_state out[KR_INPUT_PORTS]);

/* Once a frame, in place of kr_input_ports: port A's controller only. */
void kr_input_frame(kr_input_state *out);

/* How many controllers the bindings give the game, 1 to 4: ports A onwards. */
int kr_input_players(void);

/* The port, 0 to 3, that the keyboard and the mouse drive, and that gamepad slot PAD drives. */
int kr_input_keyboard_port(void);
int kr_input_pad_port(int pad);

/* The gamepad slot that PORT's player has in hand: the one used last on that port, as of the last kr_input_ports. -1 if that
 * was the keyboard or the mouse, or if nothing has been used yet. One that only lies there is not to shake. */
int kr_input_pad_in_hand(int port);

/* How strongly gamepads shake, as a share of what the game asks for: 0 not at all, 1 fully. */
float kr_input_pad_vibration(void);

/* Whether the bindings use the mouse at all, so the window should hold the pointer. */
int kr_input_wants_mouse(void);

/* Whether they use this key */
int kr_input_wants_key(unsigned code);

#endif
