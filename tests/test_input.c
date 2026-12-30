/* Bindings from keys, mouse and gamepads to one controller (runtime/play/kr_input.c). */
#include "kr_input.h"

#include <assert.h>
#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    B = 0x0002, A = 0x0004, START = 0x0008, UP = 0x0010, DOWN = 0x0020, LEFT = 0x0040, RIGHT = 0x0080,
    Y = 0x0200, X = 0x0400
};
enum {                                           /* keyboard usage numbers */
    K_A = 4, K_D = 7, K_E = 8, K_I = 12, K_J = 13, K_K = 14, K_Q = 20, K_S = 22, K_U = 24, K_W = 26,
    K_ENTER = 40, K_TAB = 43, K_SPACE = 44, K_RIGHT = 79, K_LEFT = 80, K_DOWN = 81, K_UP = 82, K_LSHIFT = 225
};

static int rest(kr_input_state s) {
    return s.buttons == 0 && s.x == 128 && s.y == 128 && s.left == 0 && s.right == 0 && s.fast == 0;
}

/* Check padding in the buffer written by the API. The C calling convention
 * need not preserve padding when passing or returning a struct by value. */
static void check_bytes(const kr_input_state *s) {
    kr_input_state zero;
    memset(&zero, 0, sizeof zero);
    zero.x = zero.y = 128;
    assert((memcmp(s, &zero, sizeof zero) == 0) == rest(*s));
}

static kr_input_state frame(void) {
    kr_input_state s;
    memset(&s, 0xA5, sizeof s);
    kr_input_frame(&s);
    check_bytes(&s);
    return s;
}

static char *printed(void) {                     /* the bindings in force, as text; never freed */
    FILE *f = tmpfile();
    assert(f);
    kr_input_print(f);
    long n = ftell(f);
    assert(n > 0 && n < 4096);
    char *out = malloc((size_t)n + 1);
    assert(out);
    rewind(f);
    assert(fread(out, 1, (size_t)n, f) == (size_t)n);
    out[n] = 0;
    fclose(f);
    return out;
}

static void test_keyboard(void) {
    kr_input_reset();
    assert(rest(frame()));
    static const struct { unsigned key; uint16_t mask; } map[] = {
        {K_UP, UP}, {K_W, UP}, {K_DOWN, DOWN}, {K_S, DOWN}, {K_LEFT, LEFT}, {K_A, LEFT},
        {K_RIGHT, RIGHT}, {K_D, RIGHT}, {K_J, A}, {K_SPACE, A}, {K_K, B}, {K_U, X}, {K_I, Y}, {K_ENTER, START},
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        kr_input_key(map[i].key, 1);
        kr_input_state s = frame();
        assert(s.buttons == map[i].mask && s.x == 128 && s.y == 128 && !s.left && !s.right && !s.fast);
        assert(frame().buttons == map[i].mask);              /* held until it is let go */
        kr_input_key(map[i].key, 0);
        assert(rest(frame()));
    }
    kr_input_key(K_W, 1);                                    /* several at once */
    kr_input_key(K_D, 1);
    kr_input_key(K_J, 1);
    assert(frame().buttons == (UP | RIGHT | A));
    kr_input_key(K_SPACE, 1);                                /* two keys on one button: either holds it */
    kr_input_key(K_J, 0);
    assert(frame().buttons == (UP | RIGHT | A));
    kr_input_key(K_SPACE, 0);
    assert(frame().buttons == (UP | RIGHT));
    kr_input_key(K_Q, 1);                                    /* the triggers and fast-forward */
    kr_input_state s = frame();
    assert(s.left == 255 && s.right == 0 && !s.fast);
    kr_input_key(K_E, 1);
    kr_input_key(K_TAB, 1);
    s = frame();
    assert(s.left == 255 && s.right == 255 && s.fast == 1 && s.buttons == (UP | RIGHT));
    kr_input_release_all();                                  /* the window lost the keyboard */
    assert(rest(frame()));
    kr_input_key(300, 1);                                    /* not a key */
    kr_input_key(K_LSHIFT, 1);                               /* bound to nothing */
    assert(rest(frame()));
    kr_input_key(K_LSHIFT, 0);
}

static void test_pads(void) {
    kr_input_reset();
    static const struct { unsigned button; uint16_t mask; } map[] = {
        {KR_PAD_SOUTH, A}, {KR_PAD_EAST, B}, {KR_PAD_WEST, X}, {KR_PAD_NORTH, Y}, {KR_PAD_START, START},
        {KR_PAD_DPAD_UP, UP}, {KR_PAD_DPAD_DOWN, DOWN}, {KR_PAD_DPAD_LEFT, LEFT}, {KR_PAD_DPAD_RIGHT, RIGHT},
        {KR_PAD_BACK, 0}, {KR_PAD_GUIDE, 0}, {KR_PAD_LEFT_SHOULDER, 0}, {KR_PAD_RIGHT_STICK, 0},
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        kr_input_pad_button(0, map[i].button, 1);
        kr_input_state s = frame();
        assert(s.buttons == map[i].mask && s.x == 128 && s.y == 128 && !s.left && !s.right);
        kr_input_pad_button(0, map[i].button, 0);
        assert(rest(frame()));
    }

    /* The stick: a dead zone of 0.15, and the rest of the travel over the whole range. */
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 4900);               /* 0.1495: inside */
    assert(rest(frame()));
    kr_input_pad_axis(0, KR_PAD_LEFT_X, -2000);              /* well inside, as a worn stick rests */
    kr_input_pad_axis(0, KR_PAD_LEFT_Y, 1500);
    assert(rest(frame()));
    kr_input_pad_axis(0, KR_PAD_LEFT_Y, 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 3500);               /* 0.107 and 0.107 make 0.151: outside, barely */
    kr_input_pad_axis(0, KR_PAD_LEFT_Y, 3500);
    assert(rest(frame()));
    kr_input_pad_axis(0, KR_PAD_LEFT_Y, 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 11878);              /* a quarter of the way past the dead zone */
    kr_input_state s = frame();
    assert(s.x == 160 && s.y == 128);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, -11878);
    assert(frame().x == 96);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 32767);
    assert(frame().x == 255);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, -32768);
    assert(frame().x == 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_Y, -32768);             /* up is towards 0 */
    s = frame();
    assert(s.x == 128 && s.y == 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_Y, 32767);
    assert(frame().y == 255);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 32767);              /* a corner is full both ways */
    s = frame();
    assert(s.x == 255 && s.y == 255 && s.buttons == 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_Y, 0);
    kr_input_pad_axis(0, KR_PAD_RIGHT_X, 32767);             /* the right stick is bound to nothing */
    assert(rest(frame()));
    kr_input_pad_axis(0, KR_PAD_RIGHT_X, 0);

    kr_input_pad_axis(0, KR_PAD_LEFT_TRIGGER, 32767);        /* the triggers, as far as they are pulled */
    kr_input_pad_axis(0, KR_PAD_RIGHT_TRIGGER, 16384);
    s = frame();
    assert(s.left == 255 && s.right == 128 && s.buttons == 0);
    kr_input_pad_axis(0, KR_PAD_LEFT_TRIGGER, 0);
    kr_input_pad_axis(0, KR_PAD_RIGHT_TRIGGER, -5);          /* never below released */
    assert(rest(frame()));
    kr_input_pad_axis(0, KR_PAD_RIGHT_TRIGGER, 0);

    /* Every pad drives the one controller: buttons add up, the further stick wins. */
    kr_input_pad_button(0, KR_PAD_SOUTH, 1);
    kr_input_pad_button(3, KR_PAD_EAST, 1);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 11878);
    kr_input_pad_axis(3, KR_PAD_LEFT_X, 32767);
    kr_input_pad_axis(7, KR_PAD_LEFT_Y, -32768);
    kr_input_key(K_W, 1);
    s = frame();
    assert(s.buttons == (A | B | UP) && s.x == 255 && s.y == 0);
    kr_input_pad_removed(3);                                 /* unplugged: what it held is let go */
    s = frame();
    assert(s.buttons == (A | UP) && s.x == 160 && s.y == 0);
    kr_input_release_all();                                  /* the keyboard's focus is not the pads' */
    s = frame();
    assert(s.buttons == A && s.x == 160 && s.y == 0);
    kr_input_pad_removed(0);
    kr_input_pad_removed(7);
    assert(rest(frame()));

    kr_input_pad_button(KR_INPUT_PADS, KR_PAD_SOUTH, 1);     /* reports that name nothing */
    kr_input_pad_button(-1, KR_PAD_SOUTH, 1);
    kr_input_pad_button(0, KR_PAD_BUTTONS, 1);
    kr_input_pad_axis(0, KR_PAD_AXES, 32767);
    kr_input_pad_axis(KR_INPUT_PADS, KR_PAD_LEFT_X, 32767);
    kr_input_pad_removed(KR_INPUT_PADS);
    kr_input_pad_removed(-1);
    assert(rest(frame()));
    kr_input_pad_axis(0, KR_PAD_LEFT_X, 1 << 20);            /* an axis off its scale is at its end */
    assert(frame().x == 255);
    kr_input_pad_axis(0, KR_PAD_LEFT_X, -(1 << 20));
    assert(frame().x == 0);
}

static void test_caret_aliases(void) {
    const char *names[] = {"Grave", "^", "Caret", "cArEt"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        char line[48];
        kr_input_reset();
        assert(kr_input_key_named(names[i]) == 53);
        snprintf(line, sizeof line, "a = key:%s\n", names[i]);
        assert(kr_input_parse(line, "alias"));
        kr_input_key(53, 1);
        assert(frame().buttons == A);
        kr_input_key(53, 0);
        assert(rest(frame()));
        kr_input_key(K_LSHIFT, 1);
        kr_input_key(35, 1); /* Shift and the number 6 are separate physical keys. */
        assert(!(frame().buttons & A));
        kr_input_release_all();
    }
}

static void test_files(void) {
    kr_input_reset();
    assert(!kr_input_wants_mouse());
    char *built_in = printed();
    assert(strstr(built_in, "a = key:J key:Space pad:south\n") == built_in);
    assert(strstr(built_in, "\nstick-left = pad:lstick-left\n") && strstr(built_in, "\nfast = key:Tab\n"));
    assert(strstr(built_in, "\nmouse-steer = off\n") && strstr(built_in, "\npad-deadzone = 0.150000006\n"));
    assert(kr_input_parse(built_in, "printed"));             /* what is printed reads back to the same */
    assert(!strcmp(printed(), built_in));

    /* A line replaces what was bound to its button, and only that. */
    assert(kr_input_parse("# a game's own layout\n"
                          "  A = KEY:lshift   Pad:East key:LShift # twice is once\r\n"
                          "\n"
                          "b =\n"
                          "right-trigger = mouse:left key:E\n"
                          "x = pad:left-trigger pad:rstick-up\n"
                          "pad-deadzone=0.5\n", "test"));
    char *changed = printed();
    assert(strstr(changed, "a = key:LShift pad:east\nb =\nx = pad:left-trigger pad:rstick-up\ny = key:I pad:north\n") == changed);
    assert(strstr(changed, "\nright-trigger = mouse:left key:E\n") && strstr(changed, "\npad-deadzone = 0.5\n"));
    assert(kr_input_wants_mouse());                          /* a mouse button is bound */
    kr_input_key(K_J, 1);
    kr_input_key(K_K, 1);
    assert(rest(frame()));                                   /* the old keys are no longer A and B */
    kr_input_key(K_J, 0);
    kr_input_key(K_K, 0);
    kr_input_key(K_LSHIFT, 1);
    kr_input_pad_button(1, KR_PAD_EAST, 1);
    assert(frame().buttons == A);
    kr_input_key(K_LSHIFT, 0);
    assert(frame().buttons == A);
    kr_input_pad_button(1, KR_PAD_EAST, 0);
    kr_input_mouse_button(1, 1);
    kr_input_state s = frame();
    assert(s.buttons == 0 && s.right == 255 && s.left == 0);
    kr_input_release_all();                                  /* the window lost the keyboard with it held */
    assert(rest(frame()));
    kr_input_mouse_button(1, 0);
    kr_input_mouse_button(0, 1);                             /* not buttons */
    kr_input_mouse_button(6, 1);
    assert(rest(frame()));

    /* A trigger or a stick on a button presses it from half way. */
    kr_input_pad_axis(1, KR_PAD_LEFT_TRIGGER, 16000);
    s = frame();
    assert(s.buttons == 0 && s.left == 125);                 /* the trigger is still the trigger */
    kr_input_pad_axis(1, KR_PAD_LEFT_TRIGGER, 16400);
    assert(frame().buttons == X);
    kr_input_pad_axis(1, KR_PAD_LEFT_TRIGGER, 0);
    kr_input_pad_axis(1, KR_PAD_RIGHT_Y, -24000);            /* dead zone 0.5: 0.73 is 0.46 of the rest */
    assert(frame().buttons == 0);
    kr_input_pad_axis(1, KR_PAD_RIGHT_Y, -25000);            /* 0.763 is 0.53 */
    assert(frame().buttons == X);
    kr_input_pad_axis(1, KR_PAD_RIGHT_Y, 25000);             /* the other way is another control */
    assert(frame().buttons == 0);
    kr_input_pad_removed(1);

    /* A file with anything wrong in it changes nothing. */
    static const char *const wrong[] = {
        "a = key:J\nq = key:K\n",                            /* no such button */
        "a = key:J\nb = key:Nope\n",                         /* no such key */
        "a = key:\n", "a = J\n", "a = mouse:wheel\n", "a = pad:lstick\n", "a = stick:left\n",
        "a = key:Escape\n", "fast = key:F10\n", "b = key:f11\n", "b = key:F12\n",   /* the window's own */
        "x = key:F5\n", "y = key:f9\n",
        "a key:J\n", "a\n", "= key:J\n", "a == key:J\n",
        "a = key:1 key:2 key:3 key:4 key:5 key:6 key:7 key:8 key:9\n",
        "mouse-steer = sideways\n", "mouse-steer =\n", "mouse-steer = turn wheel\n",
        "mouse-turn = 0\n", "mouse-turn = fast\n", "mouse-turn = 12x\n", "mouse-turn =\n", "mouse-turn = nan\n",
        "mouse-wheel = 0.5\n", "mouse-bank = 0\n", "mouse-centre = 1.5\n", "mouse-centre = -0.1\n",
        "mouse-ease = 0\n", "mouse-ease = 1.01\n",
        "mouse-power = 0.5\n", "mouse-full = 128\n", "mouse-full = 0\n", "pad-deadzone = 0.95\n",
        "pad-vibration = 1.01\n", "pad-vibration = -0.1\n", "pad-vibration = on\n",
        "mouse-turn = 1e99999999999999999999999999999\n",
    };
    for (size_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        assert(!kr_input_parse(wrong[i], "wrong"));
        assert(!strcmp(printed(), changed));
    }
    assert(kr_input_parse("a = key:1 key:2 key:3 key:4 key:5 key:6 key:7 key:8\n", "eight"));
    assert(kr_input_parse("", "empty") && kr_input_parse("# nothing\n\n   \n", "comments"));
    assert(kr_input_parse("mouse-steer = WHEEL", "no newline at the end"));
    assert(strstr(printed(), "\nmouse-steer = wheel\n"));
    assert(kr_input_parse(printed(), "printed") && kr_input_parse(changed, "back"));
    assert(!strcmp(printed(), changed));

    assert(!kr_input_load("no-such-bindings-file.txt"));
    FILE *f = fopen("bindings-test.txt", "wb");
    assert(f && fputs("start = key:Backspace\nmouse-steer = turn\n", f) >= 0 && !fclose(f));
    assert(kr_input_load("bindings-test.txt"));
    assert(strstr(printed(), "\nstart = key:Backspace\n") && strstr(printed(), "\nmouse-steer = turn\n"));
    f = fopen("bindings-test.txt", "wb");
    assert(f && fwrite("a = key:J\0\n", 1, 11, f) == 11 && !fclose(f));
    assert(!kr_input_load("bindings-test.txt"));             /* not text */
    f = fopen("bindings-test.txt", "wb");
    assert(f);
    for (int i = 0; i < 2000; i++) fputs("# padding\n", f);  /* 20,000 bytes: too large to be one */
    assert(!fclose(f) && !kr_input_load("bindings-test.txt"));
    remove("bindings-test.txt");

    kr_input_reset();                                        /* and back to the built-in ones */
    assert(!strcmp(printed(), built_in) && !kr_input_wants_mouse());
    assert(kr_input_wants_key(K_J) && kr_input_wants_key(K_K) && !kr_input_wants_key(K_LSHIFT) && !kr_input_wants_key(65));
    assert(kr_input_parse("a = key:F8 mouse:left\n", "F8") && kr_input_wants_key(65) && !kr_input_wants_key(K_J));
    assert(!kr_input_wants_key(256 + 65) && !kr_input_wants_key(0));
    kr_input_reset();
}

static void test_wheel(void) {
    kr_input_reset();
    assert(kr_input_parse("b = mouse:wheel-up\ny = mouse:wheel-down\n", "wheel"));
    assert(kr_input_wants_mouse());
    kr_input_mouse_wheel(1.0f);                              /* a notch is a press three frames long */
    for (int i = 0; i < 3; i++) assert(frame().buttons == B);
    for (int i = 0; i < 4; i++) assert(rest(frame()));
    kr_input_mouse_wheel(2.0f);                              /* two notches: two presses, two frames apart */
    kr_input_mouse_wheel(-1.0f);                             /* and the other way at the same time */
    static const uint16_t expect[] = {B | Y, B | Y, B | Y, 0, 0, B, B, B, 0, 0, 0};
    for (size_t i = 0; i < sizeof expect / sizeof expect[0]; i++) assert(frame().buttons == expect[i]);
    for (int i = 0; i < 3; i++) kr_input_mouse_wheel(0.25f); /* fractions of a notch add up to one */
    assert(rest(frame()));
    kr_input_mouse_wheel(0.25f);
    assert(frame().buttons == B);
    for (int i = 0; i < 6; i++) frame();
    kr_input_mouse_wheel(0.5f);                              /* half a notch one way and half back is nothing */
    kr_input_mouse_wheel(-0.5f);
    kr_input_mouse_wheel(NAN);
    kr_input_mouse_wheel(INFINITY);
    assert(rest(frame()));
    kr_input_mouse_wheel(500.0f);                            /* a spun wheel: eight presses wait, no more */
    kr_input_mouse_wheel(500.0f);
    unsigned presses = 0, last = 0;
    for (int i = 0; i < 200; i++) {
        unsigned now = frame().buttons == B;
        presses += now && !last;
        last = now;
    }
    assert(presses == 8 && rest(frame()));
    kr_input_mouse_wheel(3.0f);                              /* losing the keyboard forgets what was waiting */
    assert(frame().buttons == B);
    kr_input_release_all();
    for (int i = 0; i < 12; i++) assert(rest(frame()));
}

static void test_mouse_turn(void) {
    kr_input_reset();
    kr_input_mouse_motion(500.0f, 0.0f);                     /* the built-in bindings ignore the mouse */
    assert(rest(frame()));
    assert(kr_input_parse("mouse-steer = turn\nmouse-turn = 12\nmouse-bank = 4\n", "turn"));
    assert(kr_input_wants_mouse());
    assert(rest(frame()));                                   /* nothing carried over from before */

    kr_input_mouse_motion(6.0f, 0.0f);                       /* half a frame of full turning */
    assert(frame().x == 192);
    assert(rest(frame()));                                   /* given, and over */
    static const int modes[] = {FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD};
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        assert(!fesetround(modes[i]));                       /* however the game left the processor's rounding */
        kr_input_mouse_motion(6.0f, 0.0f);
        assert(frame().x == 192);
        kr_input_mouse_motion(-6.0f, 0.0f);
        assert(frame().x == 64);
        assert(fegetround() == modes[i]);                    /* and it is left as it was found */
    }
    assert(!fesetround(FE_TONEAREST));
    kr_input_mouse_motion(-3.0f, 99.0f);                     /* up and down do not steer */
    kr_input_state s = frame();
    assert(s.x == 96 && s.y == 128);
    kr_input_mouse_motion(2.0f, 0.0f);                       /* several reports in a frame add up */
    kr_input_mouse_motion(2.0f, 0.0f);
    kr_input_mouse_motion(-1.0f, 0.0f);
    assert(frame().x == 160);

    kr_input_mouse_motion(30.0f, 0.0f);                      /* two and a half frames' worth: owed to the next ones */
    assert(frame().x == 255);
    assert(frame().x == 255);
    assert(frame().x == 192);
    assert(rest(frame()));
    kr_input_mouse_motion(-30.0f, 0.0f);
    assert(frame().x == 0);
    kr_input_mouse_motion(18.0f, 0.0f);                      /* turning back takes from what is owed */
    assert(rest(frame()));                                   /* -2.5 + 1 left -1.5, +1.5 is none */
    kr_input_mouse_motion(1000.0f, 0.0f);                    /* no more than mouse-bank frames are owed */
    for (int i = 0; i < 4; i++) assert(frame().x == 255);
    assert(rest(frame()));
    kr_input_mouse_motion(1000.0f, 0.0f);
    assert(frame().x == 255);
    kr_input_release_all();                                  /* the window lost the keyboard */
    assert(rest(frame()));
    kr_input_key(K_W, 1);                                    /* letting go of the pointer keeps the keys */
    kr_input_mouse_motion(1000.0f, 0.0f);
    s = frame();
    assert(s.buttons == UP && s.x == 255);
    kr_input_release_mouse();
    s = frame();
    assert(s.buttons == UP && s.x == 128);
    kr_input_key(K_W, 0);
    assert(rest(frame()));
    kr_input_mouse_motion(NAN, 0.0f);
    kr_input_mouse_motion(INFINITY, 0.0f);
    assert(rest(frame()));
    kr_input_mouse_motion(6.0f, 0.0f);                       /* and steering goes on after such a report */
    assert(frame().x == 192);

    /* Given over several frames: half of what is owed each frame, and never more than full. */
    assert(kr_input_parse("mouse-ease = 0.5\nmouse-bank = 20\n", "ease"));
    kr_input_mouse_motion(12.0f, 0.0f);                      /* one frame's worth */
    static const uint8_t eased[] = {192, 160, 144, 136, 132, 130, 129, 128};
    for (size_t i = 0; i < sizeof eased; i++) assert(frame().x == eased[i]);
    kr_input_release_all();
    kr_input_mouse_motion(-60.0f, 0.0f);                     /* five frames' worth: full while half of it is one or more */
    static const uint8_t held_over[] = {0, 0, 0, 0, 64, 96, 112, 120, 124, 126, 127, 128};
    for (size_t i = 0; i < sizeof held_over; i++) assert(frame().x == held_over[i]);
    kr_input_release_all();
    assert(kr_input_parse("mouse-ease = 1\nmouse-bank = 4\n", "at once"));

    /* A game that turns as the cube of the stick, fastest from 88: the stick that turns as asked. */
    assert(kr_input_parse("mouse-power = 3\nmouse-full = 88\n", "curve"));
    kr_input_mouse_motion(12.0f, 0.0f);                      /* a whole frame: 88 */
    assert(frame().x == 128 + 88);
    kr_input_mouse_motion(-12.0f, 0.0f);
    assert(frame().x == 128 - 88);
    kr_input_mouse_motion(1.5f, 0.0f);                       /* an eighth: half of 88 */
    assert(frame().x == 128 + 44);
    kr_input_mouse_motion(-1.5f, 0.0f);
    assert(frame().x == 128 - 44);
    for (int stick = 8; stick <= 88; stick += 8) {           /* and the game's cube of it is what was asked */
        float asked = powf((float)stick / 88.0f, 3.0f);
        kr_input_mouse_motion(asked * 12.0f, 0.0f);
        int got = frame().x - 128;
        assert(abs(got - stick) <= 1);
    }

    /* The stick and the mouse add up, and stop at the stick's end. */
    assert(kr_input_parse("mouse-power = 1\nmouse-full = 127\nstick-left = key:A\nstick-right = key:D\nleft =\nright =\n", "keys"));
    kr_input_key(K_D, 1);
    assert(frame().x == 255);
    kr_input_mouse_motion(6.0f, 0.0f);
    assert(frame().x == 255);
    kr_input_mouse_motion(-6.0f, 0.0f);
    assert(frame().x == 192);
    kr_input_key(K_A, 1);                                    /* both ways at once is neither */
    assert(rest(frame()));
    kr_input_mouse_motion(-6.0f, 0.0f);
    assert(frame().x == 64);
    kr_input_key(K_D, 0);
    assert(frame().x == 0);
    kr_input_key(K_A, 0);
}

static void test_mouse_wheel_steering(void) {
    kr_input_reset();
    assert(kr_input_parse("mouse-steer = wheel\nmouse-wheel = 300\nmouse-centre = 0\n", "wheel"));
    kr_input_mouse_motion(150.0f, 0.0f);                     /* half way over, and it stays there */
    for (int i = 0; i < 5; i++) assert(frame().x == 192);
    kr_input_mouse_motion(-75.0f, 0.0f);
    assert(frame().x == 160);
    kr_input_mouse_motion(-75.0f, 0.0f);
    assert(rest(frame()));
    kr_input_mouse_motion(-5000.0f, 0.0f);                   /* full lock is as far as it goes */
    assert(frame().x == 0);
    kr_input_mouse_motion(150.0f, 0.0f);                     /* so coming back starts at once */
    assert(frame().x == 64);
    kr_input_release_all();
    assert(rest(frame()));
    kr_input_mouse_motion(150.0f, 0.0f);                     /* new bindings start with the wheel centred */
    assert(frame().x == 192);
    assert(kr_input_parse("mouse-steer = turn\n", "another way to steer"));
    assert(rest(frame()));
    assert(kr_input_parse("mouse-steer = wheel\n", "and back"));

    assert(kr_input_parse("mouse-centre = 0.5\n", "spring"));        /* a wheel that comes back by itself */
    kr_input_mouse_motion(300.0f, 0.0f);
    static const uint8_t expect[] = {255, 192, 160, 144, 136, 132, 130, 129};
    for (size_t i = 0; i < sizeof expect; i++) assert(frame().x == expect[i]);

    assert(kr_input_parse("mouse-steer = off\n", "off"));    /* turned off: at rest at once */
    assert(rest(frame()) && !kr_input_wants_mouse());
    kr_input_mouse_motion(300.0f, 0.0f);
    assert(rest(frame()));
    assert(kr_input_parse("mouse-steer = wheel\n", "on again"));     /* and nothing saved up meanwhile */
    assert(rest(frame()));
}

static void ports(kr_input_state out[KR_INPUT_PORTS]) {
    memset(out, 0xA5, KR_INPUT_PORTS * sizeof *out);
    kr_input_ports(out);
    for (unsigned i = 0; i < KR_INPUT_PORTS; ++i) check_bytes(&out[i]);
}

static void test_players(void) {
    kr_input_reset();
    kr_input_state s[KR_INPUT_PORTS];
    assert(kr_input_players() == 1 && kr_input_keyboard_port() == 0);
    for (int pad = 0; pad < KR_INPUT_PADS; pad++) assert(kr_input_pad_port(pad) == 0);
    assert(kr_input_pad_port(-1) == -1 && kr_input_pad_port(KR_INPUT_PADS) == -1);
    char *built_in = printed();
    assert(strstr(built_in, "\npad-deadzone = 0.150000006\npad-vibration = 1\nplayers = 1\nkeyboard = A\npads = auto\n"));
    ports(s);
    for (int p = 0; p < KR_INPUT_PORTS; p++) assert(rest(s[p]));

    /* One player: the keyboard and every pad drive port A, and B to D are at rest. */
    kr_input_key(K_J, 1);
    kr_input_pad_button(3, KR_PAD_EAST, 1);
    kr_input_pad_axis(7, KR_PAD_LEFT_Y, -32768);
    ports(s);
    assert(s[0].buttons == (A | B) && s[0].x == 128 && s[0].y == 0 && !s[0].fast);
    for (int p = 1; p < KR_INPUT_PORTS; p++) assert(rest(s[p]));
    kr_input_state a;
    memset(&a, 0x5A, sizeof a);
    kr_input_frame(&a);                                      /* port A's, as kr_input_ports gives it */
    assert(!memcmp(&a, &s[0], sizeof a));
    kr_input_key(K_J, 0);
    kr_input_pad_removed(3);
    kr_input_pad_removed(7);

    /* Two: the keyboard drives A and the pads B, every one of them. */
    assert(kr_input_parse("players = 2\n", "two"));
    assert(kr_input_players() == 2 && kr_input_keyboard_port() == 0);
    assert(kr_input_pad_port(0) == 1 && kr_input_pad_port(1) == 1 && kr_input_pad_port(7) == 1);
    assert(strstr(printed(), "\nplayers = 2\nkeyboard = A\npads = auto\n"));
    kr_input_key(K_W, 1);
    kr_input_pad_button(0, KR_PAD_SOUTH, 1);
    kr_input_pad_axis(1, KR_PAD_LEFT_X, 32767);
    kr_input_pad_axis(1, KR_PAD_RIGHT_TRIGGER, 32767);
    ports(s);
    assert(s[0].buttons == UP && s[0].x == 128 && s[0].right == 0);
    assert(s[1].buttons == A && s[1].x == 255 && s[1].y == 128 && s[1].right == 255 && s[1].left == 0);
    assert(rest(s[2]) && rest(s[3]));
    kr_input_frame(&a);
    assert(a.buttons == UP && a.x == 128 && a.right == 0);

    /* Pads listed: one each, and a pad past the list drives the last port listed. */
    assert(kr_input_parse("pads = A b\n", "listed"));
    assert(kr_input_pad_port(0) == 0 && kr_input_pad_port(1) == 1 && kr_input_pad_port(5) == 1);
    assert(strstr(printed(), "\nplayers = 2\nkeyboard = A\npads = A B\n"));
    kr_input_pad_button(5, KR_PAD_NORTH, 1);
    ports(s);
    assert(s[0].buttons == (UP | A) && s[0].x == 128 && s[0].right == 0);
    assert(s[1].buttons == Y && s[1].x == 255 && s[1].right == 255);
    assert(rest(s[2]) && rest(s[3]));
    kr_input_pad_removed(5);

    /* Three, the keyboard on B: the pads take A, then C. */
    assert(kr_input_parse("PLAYERS = 3\nKeyboard = b\npads = auto\n", "three"));
    assert(kr_input_players() == 3 && kr_input_keyboard_port() == 1);
    assert(kr_input_pad_port(0) == 0 && kr_input_pad_port(1) == 2 && kr_input_pad_port(2) == 2);
    assert(strstr(printed(), "\nplayers = 3\nkeyboard = B\npads = auto\n"));
    ports(s);
    assert(s[0].buttons == A && s[0].x == 128);
    assert(s[1].buttons == UP && s[1].x == 128 && s[1].right == 0);
    assert(s[2].buttons == 0 && s[2].x == 255 && s[2].right == 255);
    assert(rest(s[3]));
    kr_input_frame(&a);
    assert(a.buttons == A && a.x == 128 && a.right == 0);

    /* The mouse goes with the keyboard: its buttons, its wheel and its steering. */
    assert(kr_input_parse("mouse-steer = turn\na = key:J mouse:left pad:south\nx = mouse:wheel-up\n"
                          "fast = key:Tab pad:back\n", "mouse"));
    kr_input_mouse_motion(12.0f, 0.0f);                      /* one frame of full turning */
    kr_input_mouse_button(1, 1);
    kr_input_mouse_wheel(1.0f);
    ports(s);
    assert(s[1].buttons == (UP | A | X) && s[1].x == 255);
    assert(s[0].buttons == A && s[0].x == 128 && s[2].x == 255 && s[2].buttons == 0 && rest(s[3]));
    kr_input_mouse_button(1, 0);
    ports(s);
    assert(s[1].buttons == (UP | X) && s[1].x == 128);       /* nothing more owed; the notch still pressed */
    ports(s);
    ports(s);
    assert(s[1].buttons == UP && s[0].buttons == A);

    /* Fast-forward from whoever holds it. */
    kr_input_pad_button(1, KR_PAD_BACK, 1);
    ports(s);
    assert(s[2].fast && !s[0].fast && !s[1].fast && !s[3].fast);
    kr_input_key(K_TAB, 1);
    ports(s);
    assert(s[2].fast && s[1].fast && !s[0].fast);
    kr_input_frame(&a);
    assert(!a.fast);
    kr_input_key(K_TAB, 0);
    kr_input_pad_button(1, KR_PAD_BACK, 0);

    /* Four, the keyboard on D. */
    assert(kr_input_parse("players = 4\nkeyboard = D\n", "four"));
    assert(kr_input_pad_port(0) == 0 && kr_input_pad_port(1) == 1 && kr_input_pad_port(2) == 2 &&
           kr_input_pad_port(7) == 2);
    ports(s);
    assert(s[3].buttons == UP && s[0].buttons == A && s[1].x == 255 && s[1].right == 255 && rest(s[2]));
    assert(kr_input_parse("pads = D C B A\n", "backwards"));
    assert(kr_input_pad_port(0) == 3 && kr_input_pad_port(3) == 0 && kr_input_pad_port(4) == 0);
    ports(s);
    assert(s[3].buttons == (UP | A) && s[2].x == 255 && rest(s[0]) && rest(s[1]));

    /* A pad pulled out leaves its port at rest; the keyboard losing focus leaves the pads alone. */
    kr_input_release_all();
    ports(s);
    assert(s[3].buttons == A && s[3].x == 128 && s[2].x == 255);
    kr_input_pad_removed(0);
    kr_input_pad_removed(1);
    ports(s);
    for (int p = 0; p < KR_INPUT_PORTS; p++) assert(rest(s[p]));

    /* Wrong lines, and ports without a controller, change nothing. */
    assert(kr_input_parse("players = 2\nkeyboard = A\npads = auto\n", "back to two"));
    char *two = printed();
    static const char *const wrong[] = {
        "players = 0\n", "players = 5\n", "players = two\n", "players =\n", "players = 2 3\n", "players = 02\n",
        "keyboard = E\n", "keyboard = AB\n", "keyboard =\n", "keyboard = 1\n", "keyboard = A B\n",
        "pads = A E\n", "pads =\n", "pads = A B A B A B A B A\n", "pads = auto A\n", "pads = AB\n", "pads = A,B\n",
        "keyboard = C\n", "pads = A C\n", "pads = B D\n", "players = 1\npads = A B\n", "pads = B\nplayers = 1\n",
        "keyboard = B\nplayers = 1\n", "players = 3\nkeyboard = D\n",
    };
    for (size_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        assert(!kr_input_parse(wrong[i], "wrong"));
        assert(!strcmp(printed(), two) && kr_input_players() == 2);
    }
    /* What is checked is where a file ends up, whatever order it says it in. */
    assert(kr_input_parse("pads = A B C\nkeyboard = C\nplayers = 3\n", "in any order"));
    assert(kr_input_parse("players = 1\nkeyboard = A\npads = A\n", "one, listed"));
    assert(kr_input_pad_port(0) == 0 && kr_input_pad_port(7) == 0);
    assert(kr_input_parse("pads = A A A A A A A A\n", "eight") && strstr(printed(), "\npads = A A A A A A A A\n"));
    assert(kr_input_parse("players = 3\npads = c b a\n", "printed back"));
    char *listed = printed();
    assert(kr_input_parse(built_in, "built-in") && kr_input_players() == 1);
    assert(kr_input_parse(listed, "listed") && !strcmp(printed(), listed));

    kr_input_reset();
    assert(kr_input_players() == 1 && kr_input_pad_port(1) == 0 && !strcmp(printed(), built_in));
}

/* A press shorter than a frame still shows, for one frame, on the port its device drives. */
static void test_taps(void) {
    kr_input_reset();
    kr_input_key(K_J, 1);
    kr_input_key(K_J, 0);
    assert(frame().buttons == A);
    assert(rest(frame()));
    kr_input_key(K_J, 1);                                    /* held over a frame, then let go: up at the next */
    assert(frame().buttons == A);
    kr_input_key(K_J, 0);
    assert(rest(frame()));
    kr_input_key(K_K, 1);                                    /* two taps between frames are one press */
    kr_input_key(K_K, 0);
    kr_input_key(K_K, 1);
    kr_input_key(K_K, 0);
    assert(frame().buttons == B);
    assert(rest(frame()));
    kr_input_key(K_J, 0);                                    /* a let-go without a press is nothing */
    assert(rest(frame()));

    assert(kr_input_parse("right-trigger = mouse:left\n", "mouse"));
    kr_input_mouse_button(1, 1);
    kr_input_mouse_button(1, 0);
    kr_input_state s = frame();
    assert(s.right == 255 && s.buttons == 0);
    assert(rest(frame()));
    kr_input_pad_button(2, KR_PAD_START, 1);
    kr_input_pad_button(2, KR_PAD_START, 0);
    assert(frame().buttons == START);
    assert(rest(frame()));

    assert(kr_input_parse("players = 2\n", "two"));
    kr_input_state all[KR_INPUT_PORTS];
    kr_input_pad_button(0, KR_PAD_SOUTH, 1);
    kr_input_pad_button(0, KR_PAD_SOUTH, 0);
    kr_input_key(K_ENTER, 1);
    kr_input_key(K_ENTER, 0);
    ports(all);
    assert(all[0].buttons == START && all[1].buttons == A && rest(all[2]) && rest(all[3]));
    ports(all);
    assert(rest(all[0]) && rest(all[1]));

    /* Losing the keyboard, letting go of the pointer, or pulling a pad out forgets a tap not yet shown. */
    kr_input_key(K_J, 1);
    kr_input_key(K_J, 0);
    kr_input_release_all();
    ports(all);
    assert(rest(all[0]));
    kr_input_mouse_button(1, 1);
    kr_input_mouse_button(1, 0);
    kr_input_release_mouse();
    ports(all);
    assert(rest(all[0]));
    kr_input_key(K_ENTER, 1);
    kr_input_key(K_ENTER, 0);
    kr_input_release_mouse();                                /* but a key tapped meanwhile still counts */
    ports(all);
    assert(all[0].buttons == START);
    kr_input_pad_button(0, KR_PAD_SOUTH, 1);
    kr_input_pad_button(0, KR_PAD_SOUTH, 0);
    kr_input_pad_removed(0);
    ports(all);
    assert(rest(all[0]) && rest(all[1]));
    kr_input_reset();
}

/* Which gamepad is to shake: the one that its port's player has used last, and none that only lies there. */
static void test_hands(void) {
    kr_input_reset();
    assert(kr_input_pad_vibration() == 1.0f);
    assert(kr_input_parse("pad-vibration = 0.25\n", "less") && kr_input_pad_vibration() == 0.25f);
    assert(kr_input_parse("pad-vibration = 0\n", "none") && kr_input_pad_vibration() == 0.0f);
    assert(kr_input_pad_in_hand(-1) == -1 && kr_input_pad_in_hand(KR_INPUT_PORTS) == -1);
    frame();
    for (int port = 0; port < KR_INPUT_PORTS; port++) assert(kr_input_pad_in_hand(port) == -1);

    kr_input_pad_axis(1, KR_PAD_LEFT_X, 17000);              /* plugged in, and a worn stick rests far off: 0.43 of the way */
    frame();
    assert(kr_input_pad_in_hand(0) == -1);
    kr_input_pad_axis(1, KR_PAD_LEFT_X, 20000);              /* 0.54 */
    frame();
    assert(kr_input_pad_in_hand(0) == 1 && kr_input_pad_in_hand(1) == -1);
    kr_input_pad_axis(1, KR_PAD_LEFT_X, 0);
    frame();
    assert(kr_input_pad_in_hand(0) == 1);                    /* still, while nothing is pressed */
    kr_input_key(K_LSHIFT, 1);                               /* a key that does nothing */
    frame();
    assert(kr_input_pad_in_hand(0) == 1);
    kr_input_key(K_W, 1);
    frame();
    assert(kr_input_pad_in_hand(0) == -1);
    kr_input_pad_button(1, KR_PAD_GUIDE, 1);                 /* W is still held: the keyboard keeps it */
    frame();
    assert(kr_input_pad_in_hand(0) == -1);
    kr_input_key(K_W, 0);
    frame();
    assert(kr_input_pad_in_hand(0) == 1);                    /* a button bound to nothing is a hand on it, too */
    kr_input_pad_button(0, KR_PAD_SOUTH, 1);
    frame();
    assert(kr_input_pad_in_hand(0) == 1);
    kr_input_pad_button(1, KR_PAD_GUIDE, 0);
    frame();
    assert(kr_input_pad_in_hand(0) == 0);
    kr_input_pad_button(0, KR_PAD_SOUTH, 0);
    kr_input_key(K_W, 1);
    kr_input_pad_axis(1, KR_PAD_RIGHT_TRIGGER, 32767);
    frame();
    assert(kr_input_pad_in_hand(0) == 1);                    /* both at once: the gamepad */
    kr_input_key(K_W, 0);
    kr_input_pad_removed(0);
    assert(kr_input_pad_in_hand(0) == 1);
    kr_input_pad_removed(1);
    assert(kr_input_pad_in_hand(0) == -1);
    frame();
    assert(kr_input_pad_in_hand(0) == -1);
    kr_input_pad_button(3, KR_PAD_SOUTH, 1);                 /* two in the same frame: the first */
    kr_input_pad_button(4, KR_PAD_SOUTH, 1);
    frame();
    assert(kr_input_pad_in_hand(0) == 3);
    kr_input_pad_removed(3);
    kr_input_pad_removed(4);

    kr_input_pad_button(2, KR_PAD_START, 1);                 /* a press shorter than a frame */
    kr_input_pad_button(2, KR_PAD_START, 0);
    frame();
    assert(kr_input_pad_in_hand(0) == 2);
    assert(kr_input_parse("mouse-steer = turn\n", "the mouse steers"));
    kr_input_mouse_motion(40.0f, 0.0f);
    frame();
    assert(kr_input_pad_in_hand(0) == -1);
    kr_input_mouse_button(1, 1);                             /* a mouse button that does nothing */
    kr_input_pad_button(2, KR_PAD_START, 1);
    for (int i = 0; i < 8; i++) frame();
    assert(kr_input_pad_in_hand(0) == 2);
    kr_input_mouse_button(1, 0);
    kr_input_pad_button(2, KR_PAD_START, 0);

    assert(kr_input_parse("players = 2\n", "two players"));  /* the keyboard is A now, and every gamepad B */
    assert(kr_input_pad_in_hand(0) == -1 && kr_input_pad_in_hand(1) == -1);
    kr_input_pad_button(0, KR_PAD_SOUTH, 1);
    kr_input_key(K_W, 1);
    frame();
    assert(kr_input_pad_in_hand(0) == -1 && kr_input_pad_in_hand(1) == 0);
    kr_input_pad_button(0, KR_PAD_SOUTH, 0);
    frame();
    assert(kr_input_pad_in_hand(1) == 0);                    /* the other player's keys change nothing here */
    assert(kr_input_parse("pads = A B\n", "a gamepad each"));
    kr_input_key(K_W, 0);
    kr_input_pad_button(0, KR_PAD_SOUTH, 1);
    kr_input_pad_button(1, KR_PAD_SOUTH, 1);
    frame();
    assert(kr_input_pad_in_hand(0) == 0 && kr_input_pad_in_hand(1) == 1);
    kr_input_reset();
    assert(kr_input_pad_in_hand(0) == -1 && kr_input_pad_in_hand(1) == -1);
}

/* What a program with a window for the bindings needs: what a line has, what something is called, and another value in a file. */
static void test_values_and_names(void) {
    kr_input_reset();
    assert(kr_input_parse("up = key:T mouse:x1 pad:rstick-up\nfast =\nplayers = 3\npads = B A C\nmouse-steer = wheel\n"
                          "mouse-turn = 7.25\n", "values"));
    assert(!strcmp(kr_input_value("up"), "key:T mouse:x1 pad:rstick-up") && !strcmp(kr_input_value("UP"), kr_input_value("up")));
    assert(!strcmp(kr_input_value("fast"), "") && !strcmp(kr_input_value("players"), "3") && !strcmp(kr_input_value("keyboard"), "A"));
    assert(!strcmp(kr_input_value("pads"), "B A C") && !strcmp(kr_input_value("mouse-steer"), "wheel"));
    assert(!strcmp(kr_input_value("mouse-turn"), "7.25"));
    assert(!kr_input_value("") && !kr_input_value("u") && !kr_input_value("upper") && !kr_input_value("stick") && !kr_input_value("mouse"));
    char *all = printed();
    int lines = 0;
    for (char *line = all, *end; (end = strchr(line, '\n')) != NULL; line = end + 1, lines++) {
        char *equals = strstr(line, " =");
        assert(equals && equals < end);
        *equals = *end = 0;
        assert(!strcmp(kr_input_value(line), equals[2] ? equals + 3 : ""));
    }
    assert(lines == 16 + 1 + 9 + 3);
    free(all);

    static const struct { enum kr_input_kind kind; int number; const char *name; } known[] = {
        {KR_IS_KEY, K_W, "key:W"}, {KR_IS_KEY, K_ENTER, "key:Enter"}, {KR_IS_KEY, 53, "key:Grave"}, {KR_IS_KEY, 65, "key:F8"},
        {KR_IS_KEY, KR_KEY_ESCAPE, NULL}, {KR_IS_KEY, KR_KEY_F5, NULL}, {KR_IS_KEY, KR_KEY_F12, NULL}, {KR_IS_KEY, 0, NULL},
        {KR_IS_KEY, 50, NULL}, {KR_IS_KEY, 256, NULL}, {KR_IS_KEY, -1, NULL},
        {KR_IS_MOUSE_BUTTON, 1, "mouse:left"}, {KR_IS_MOUSE_BUTTON, 2, "mouse:middle"}, {KR_IS_MOUSE_BUTTON, 3, "mouse:right"},
        {KR_IS_MOUSE_BUTTON, 5, "mouse:x2"}, {KR_IS_MOUSE_BUTTON, 0, NULL}, {KR_IS_MOUSE_BUTTON, 6, NULL},
        {KR_IS_WHEEL, 1, "mouse:wheel-up"}, {KR_IS_WHEEL, -1, "mouse:wheel-down"}, {KR_IS_WHEEL, 0, NULL},
        {KR_IS_PAD_BUTTON, KR_PAD_SOUTH, "pad:south"}, {KR_IS_PAD_BUTTON, KR_PAD_DPAD_RIGHT, "pad:dpad-right"},
        {KR_IS_PAD_BUTTON, -1, NULL}, {KR_IS_PAD_BUTTON, KR_PAD_BUTTONS, NULL},
        {KR_IS_PAD_AXIS, KR_PAD_LEFT_X + 1, "pad:lstick-right"}, {KR_IS_PAD_AXIS, -(KR_PAD_LEFT_X + 1), "pad:lstick-left"},
        {KR_IS_PAD_AXIS, -(KR_PAD_RIGHT_Y + 1), "pad:rstick-up"}, {KR_IS_PAD_AXIS, KR_PAD_RIGHT_TRIGGER + 1, "pad:right-trigger"},
        {KR_IS_PAD_AXIS, -(KR_PAD_RIGHT_TRIGGER + 1), NULL}, {KR_IS_PAD_AXIS, 0, NULL}, {KR_IS_PAD_AXIS, KR_PAD_AXES + 1, NULL},
    };
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) {
        const char *name = kr_input_name(known[i].kind, known[i].number);
        assert(known[i].name ? name && !strcmp(name, known[i].name) : !name);
    }
    int named = 0;
    for (int kind = KR_IS_KEY; kind <= KR_IS_PAD_AXIS; kind++)
        for (int number = -300; number <= 300; number++) {   /* Whatever has a name can be bound by it. */
            if (kind == KR_IS_WHEEL && abs(number) > 1) continue;
            const char *name = kr_input_name((enum kr_input_kind)kind, number);
            char line[80], is[40];
            if (!name) continue;
            named++;
            snprintf(is, sizeof is, "%s", name);
            snprintf(line, sizeof line, "fast = %s", is);
            assert(kr_input_parse(line, "a name") && !strcmp(kr_input_value("fast"), is));
        }
    assert(named == 91 + 5 + 2 + KR_PAD_BUTTONS + 10);
    kr_input_reset();
}

static void test_changing(void) {
    static const struct { const char *text, *name, *value, *then; } files[] = {
        {"a = key:J\nup = key:W  # mine\nb = key:K\n", "up", "key:T", "a = key:J\nup = key:T  # mine\nb = key:K\n"},
        {"a = key:J\nup = key:W", "up", "key:T key:Z", "a = key:J\nup = key:T key:Z"},
        {"a = key:J\nup = key:W\n", "up", "", "a = key:J\nup =\n"},
        {"up =\na = key:J\n", "up", "key:T", "up = key:T\na = key:J\n"},
        {"up = # nothing\n", "up", "key:T", "up = key:T # nothing\n"},
        {"up = key:W# mine\n", "up", "key:T", "up = key:T# mine\n"},
        {"\t UP=key:W key:Up \t \n", "up", "key:T", "\t UP= key:T \t \n"},
        {"", "up", "key:T", "up = key:T\n"},
        {"a = key:J", "up", "key:T", "a = key:J\nup = key:T\n"},
        {"# up = key:W\n", "up", "key:T", "# up = key:W\nup = key:T\n"},
        {"a = key:J # up = key:W\n", "up", "", "a = key:J # up = key:W\nup =\n"},
        {"up = key:W\nup = key:Up\n", "up", "key:T", "up = key:W\nup = key:T\n"},                /* The last one counts. */
        {"left = key:A\nleft-trigger = key:Q\nstick-left =\n", "left", "key:T", "left = key:T\nleft-trigger = key:Q\nstick-left =\n"},
        {"a = key:J\r\nup = key:W # mine\r\nb = key:K\r\n", "up", "key:T", "a = key:J\r\nup = key:T # mine\r\nb = key:K\r\n"},
        {"up = key:W\r\n", "up", "key:T", "up = key:T\r\n"},
        {"a = key:J\r\nb = key:K", "up", "key:T", "a = key:J\r\nb = key:K\r\nup = key:T\r\n"},
        {"# one line\n\n\nplayers = 1", "players", "4", "# one line\n\n\nplayers = 4"},
        {"mouse-steer = turn\nmouse-turn = 30\n", "mouse-turn", "12.5", "mouse-steer = turn\nmouse-turn = 12.5\n"},
    };
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        char *now = kr_input_change(files[i].text, files[i].name, files[i].value);
        assert(now && !strcmp(now, files[i].then));
        kr_input_reset();
        assert(kr_input_parse(now, "a changed file") && !strcmp(kr_input_value(files[i].name), files[i].value));
        free(now);
    }
    char *wrong = kr_input_change("up key:W\nb = key:K\n", "up", "key:T");                       /* a file with a mistake in that line */
    assert(wrong && !strcmp(wrong, "up key:W\nb = key:K\nup = key:T\n"));
    free(wrong);

    kr_input_reset();                                        /* every line of a whole file, one after the other */
    char *text = printed();
    static const char *const buttons[] = {"a", "b", "x", "y", "start", "up", "down", "left", "right", "stick-left", "stick-right", "stick-up",
                                          "stick-down", "left-trigger", "right-trigger", "fast"};
    for (int i = 0; i < 16; i++) {
        char value[40];
        snprintf(value, sizeof value, "key:%c pad:rstick-up", 'A' + i);
        char *next = kr_input_change(text, buttons[i], value);
        assert(next);
        free(text);
        text = next;
    }
    assert(kr_input_parse(text, "all of them"));
    for (int i = 0; i < 16; i++) {
        char value[40];
        snprintf(value, sizeof value, "key:%c pad:rstick-up", 'A' + i);
        assert(!strcmp(kr_input_value(buttons[i]), value));
    }
    assert(!strcmp(kr_input_value("pad-deadzone"), "0.150000006"));
    free(text);

    kr_input_reset();
    puts("two refusals:");
    assert(!kr_input_parse("a = key:J\nup = key:Foo\n", "mine.txt"));
    assert(!strcmp(kr_input_problem(), "mine.txt:2: no key, mouse button or pad control is called \"key:Foo\""));
    assert(!kr_input_parse("players = 2\npads = A C\n", "mine.txt"));
    assert(strstr(kr_input_problem(), "mine.txt: pads names port C, but players = 2"));
    kr_input_reset();
}

int main(void) {
    kr_input_state first;                                    /* usable without a reset: the built-in bindings */
    kr_input_key(K_J, 1);
    kr_input_frame(&first);
    assert(first.buttons == A && first.x == 128);
    test_keyboard();
    test_pads();
    test_caret_aliases();
    test_files();
    test_wheel();
    test_mouse_turn();
    test_mouse_wheel_steering();
    test_players();
    test_taps();
    test_hands();
    test_values_and_names();
    test_changing();
    puts("input binding tests passed");
    return 0;
}
