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

static kr_input_state frame(void) {
    kr_input_state s;
    memset(&s, 0xA5, sizeof s);
    kr_input_frame(&s);
    return s;
}

static int rest(kr_input_state s) {
    kr_input_state zero;
    memset(&zero, 0, sizeof zero);
    zero.x = zero.y = 128;
    assert(!memcmp(&s, &zero, sizeof s) == (s.buttons == 0 && s.x == 128 && s.y == 128 && !s.left && !s.right && !s.fast));
    return s.buttons == 0 && s.x == 128 && s.y == 128 && s.left == 0 && s.right == 0 && s.fast == 0;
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
        "a key:J\n", "a\n", "= key:J\n", "a == key:J\n",
        "a = key:1 key:2 key:3 key:4 key:5 key:6 key:7 key:8 key:9\n",
        "mouse-steer = sideways\n", "mouse-steer =\n", "mouse-steer = turn wheel\n",
        "mouse-turn = 0\n", "mouse-turn = fast\n", "mouse-turn = 12x\n", "mouse-turn =\n", "mouse-turn = nan\n",
        "mouse-wheel = 0.5\n", "mouse-bank = 0\n", "mouse-centre = 1.5\n", "mouse-centre = -0.1\n",
        "mouse-ease = 0\n", "mouse-ease = 1.01\n",
        "mouse-power = 0.5\n", "mouse-full = 128\n", "mouse-full = 0\n", "pad-deadzone = 0.95\n",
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

int main(void) {
    kr_input_state first;                                    /* usable without a reset: the built-in bindings */
    kr_input_key(K_J, 1);
    kr_input_frame(&first);
    assert(first.buttons == A && first.x == 128);
    test_keyboard();
    test_pads();
    test_files();
    test_wheel();
    test_mouse_turn();
    test_mouse_wheel_steering();
    puts("input binding tests passed");
    return 0;
}
