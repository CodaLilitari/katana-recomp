/* Input: bindings from keys, mouse and gamepads to the controllers in ports A to D
 * (kr_input.h, docs/input.md).
 *
 * Every source has a value from 0 to 1 each frame: a key or button is 0 or 1, half a stick
 * axis or a trigger is how far it is pushed. The keyboard and the mouse give their values
 * to one port, and each gamepad to the port it drives. A controller button or half-axis
 * takes the largest value among the sources bound to it on that port, so two things bound
 * to one button never cancel, and any number of gamepads on one port add up to one
 * controller. One table of bindings serves every port.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_input.h"
#include "../src/kr_file.h"

#include <ctype.h>
#include <errno.h>
#include <fenv.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---- what can be bound ---------------------------------------------------------------------------------- */

enum {                                  /* sources, one number each */
    SRC_KEY = 0,                        /* + keyboard usage number */
    SRC_MOUSE = 256,                    /* + 0..4 the buttons, 5 wheel up, 6 wheel down */
    SRC_PAD_BUTTON = SRC_MOUSE + 7,     /* + KR_PAD_SOUTH.. */
    SRC_PAD_HALF = SRC_PAD_BUTTON + KR_PAD_BUTTONS,   /* + half-axes, in the order of pad_half[] */
    SRC_COUNT = SRC_PAD_HALF + 10
};

enum {                                  /* targets: what the controller has, and fast-forward */
    T_A, T_B, T_X, T_Y, T_START, T_UP, T_DOWN, T_LEFT, T_RIGHT,
    T_STICK_LEFT, T_STICK_RIGHT, T_STICK_UP, T_STICK_DOWN, T_LEFT_TRIGGER, T_RIGHT_TRIGGER, T_FAST,
    T_COUNT
};

static const struct { const char *name; uint16_t mask; } targets[T_COUNT] = {
    {"a", 0x0004}, {"b", 0x0002}, {"x", 0x0400}, {"y", 0x0200}, {"start", 0x0008},
    {"up", 0x0010}, {"down", 0x0020}, {"left", 0x0040}, {"right", 0x0080},
    {"stick-left", 0}, {"stick-right", 0}, {"stick-up", 0}, {"stick-down", 0},
    {"left-trigger", 0}, {"right-trigger", 0}, {"fast", 0},
};

static const struct { const char *name; uint8_t code; } keys[] = {
    {"A", 4}, {"B", 5}, {"C", 6}, {"D", 7}, {"E", 8}, {"F", 9}, {"G", 10}, {"H", 11}, {"I", 12},
    {"J", 13}, {"K", 14}, {"L", 15}, {"M", 16}, {"N", 17}, {"O", 18}, {"P", 19}, {"Q", 20}, {"R", 21},
    {"S", 22}, {"T", 23}, {"U", 24}, {"V", 25}, {"W", 26}, {"X", 27}, {"Y", 28}, {"Z", 29},
    {"1", 30}, {"2", 31}, {"3", 32}, {"4", 33}, {"5", 34}, {"6", 35}, {"7", 36}, {"8", 37}, {"9", 38}, {"0", 39},
    {"Enter", 40}, {"Escape", KR_KEY_ESCAPE}, {"Backspace", 42}, {"Tab", 43}, {"Space", 44},
    {"Minus", 45}, {"Equals", 46}, {"LeftBracket", 47}, {"RightBracket", 48}, {"Backslash", 49},
    {"Semicolon", 51}, {"Apostrophe", 52}, {"Grave", 53}, {"Comma", 54}, {"Period", 55}, {"Slash", 56},
    {"^", 53}, {"Caret", 53}, /* alternate legends for the physical Grave key */
    {"CapsLock", 57},
    {"F1", 58}, {"F2", 59}, {"F3", 60}, {"F4", 61}, {"F5", KR_KEY_F5}, {"F6", 63}, {"F7", 64}, {"F8", 65},
    {"F9", KR_KEY_F9},
    {"F10", KR_KEY_F10}, {"F11", KR_KEY_F11}, {"F12", KR_KEY_F12},
    {"Insert", 73}, {"Home", 74}, {"PageUp", 75}, {"Delete", 76}, {"End", 77}, {"PageDown", 78},
    {"Right", 79}, {"Left", 80}, {"Down", 81}, {"Up", 82},
    {"KP-Divide", 84}, {"KP-Multiply", 85}, {"KP-Minus", 86}, {"KP-Plus", 87}, {"KP-Enter", 88},
    {"KP-1", 89}, {"KP-2", 90}, {"KP-3", 91}, {"KP-4", 92}, {"KP-5", 93}, {"KP-6", 94}, {"KP-7", 95},
    {"KP-8", 96}, {"KP-9", 97}, {"KP-0", 98}, {"KP-Period", 99},
    {"LCtrl", 224}, {"LShift", 225}, {"LAlt", 226}, {"RCtrl", 228}, {"RShift", 229}, {"RAlt", 230},
};

static const char *const mouse_names[7] = {"left", "middle", "right", "x1", "x2", "wheel-up", "wheel-down"};

static const char *const pad_buttons[KR_PAD_BUTTONS] = {
    "south", "east", "west", "north", "back", "guide", "start", "left-stick", "right-stick",
    "left-shoulder", "right-shoulder", "dpad-up", "dpad-down", "dpad-left", "dpad-right",
};

/* Half-axes: which axis, and which way. The two sticks come first, four directions each. */
static const struct { const char *name; uint8_t axis; int8_t sign; } pad_half[10] = {
    {"lstick-left", KR_PAD_LEFT_X, -1}, {"lstick-right", KR_PAD_LEFT_X, 1},
    {"lstick-up", KR_PAD_LEFT_Y, -1}, {"lstick-down", KR_PAD_LEFT_Y, 1},
    {"rstick-left", KR_PAD_RIGHT_X, -1}, {"rstick-right", KR_PAD_RIGHT_X, 1},
    {"rstick-up", KR_PAD_RIGHT_Y, -1}, {"rstick-down", KR_PAD_RIGHT_Y, 1},
    {"left-trigger", KR_PAD_LEFT_TRIGGER, 1}, {"right-trigger", KR_PAD_RIGHT_TRIGGER, 1},
};

/* ---- the bindings ------------------------------------------------------------------------------------- */

enum { MAX_SOURCES = 8 };               /* bound to one target */
enum { STEER_OFF, STEER_TURN, STEER_WHEEL };
static const char *const steer_names[3] = {"off", "turn", "wheel"};

typedef struct {
    uint16_t source[T_COUNT][MAX_SOURCES];
    uint8_t count[T_COUNT];
    int steer;                          /* mouse-steer */
    float turn;                         /* mouse-turn: counts that ask for one frame of full turning */
    float wheel;                        /* mouse-wheel: counts from centre to full lock */
    float bank;                         /* mouse-bank: frames of full turning the mouse can be owed */
    float ease;                         /* mouse-ease: the share of what is owed that a frame gives, 0.01 to 1 */
    float centre;                       /* mouse-centre: how far the wheel comes back each frame, 0 to 1 */
    float power;                        /* mouse-power: the game turns as the stick to this power */
    float full;                         /* mouse-full: the stick position, 1 to 127, where the game turns its fastest */
    float deadzone;                     /* pad-deadzone: of a stick's travel, 0 to 0.9 */
    float vibration;                    /* pad-vibration: how strongly a gamepad shakes, 0 to 1 */
    uint8_t players;                    /* players: ports A onwards have a controller, 1 to 4 */
    uint8_t keyboard;                   /* keyboard: the port the keyboard and the mouse drive */
    uint8_t pad_count;                  /* pads: how many ports are listed; 0 is auto */
    uint8_t pad_port[KR_INPUT_PADS];    /* the port each gamepad slot drives; past the list, the last */
} bindings;

static const struct { const char *name; size_t at; float low, high; } settings[] = {
    {"mouse-turn", offsetof(bindings, turn), 0.01f, 10000.0f},
    {"mouse-wheel", offsetof(bindings, wheel), 1.0f, 100000.0f},
    {"mouse-bank", offsetof(bindings, bank), 1.0f, 600.0f},
    {"mouse-ease", offsetof(bindings, ease), 0.01f, 1.0f},
    {"mouse-centre", offsetof(bindings, centre), 0.0f, 1.0f},
    {"mouse-power", offsetof(bindings, power), 1.0f, 8.0f},
    {"mouse-full", offsetof(bindings, full), 1.0f, 127.0f},
    {"pad-deadzone", offsetof(bindings, deadzone), 0.0f, 0.9f},
    {"pad-vibration", offsetof(bindings, vibration), 0.0f, 1.0f},
};
#define SETTINGS (sizeof settings / sizeof settings[0])

/* A gamepad as it was before: arrows or WASD the direction pad, J K U I the face buttons
 * (Space is A as well), Enter Start, Q and E the triggers, Tab fast-forward; a pad's face
 * buttons by position, its left stick the stick. The mouse does nothing. */
static const char defaults[] =
    "a = key:J key:Space pad:south\n"
    "b = key:K pad:east\n"
    "x = key:U pad:west\n"
    "y = key:I pad:north\n"
    "start = key:Enter pad:start\n"
    "up = key:Up key:W pad:dpad-up\n"
    "down = key:Down key:S pad:dpad-down\n"
    "left = key:Left key:A pad:dpad-left\n"
    "right = key:Right key:D pad:dpad-right\n"
    "stick-left = pad:lstick-left\n"
    "stick-right = pad:lstick-right\n"
    "stick-up = pad:lstick-up\n"
    "stick-down = pad:lstick-down\n"
    "left-trigger = key:Q pad:left-trigger\n"
    "right-trigger = key:E pad:right-trigger\n"
    "fast = key:Tab\n"
    "mouse-steer = off\n"
    "mouse-turn = 12\n"
    "mouse-wheel = 300\n"
    "mouse-bank = 20\n"
    "mouse-ease = 1\n"
    "mouse-centre = 0.05\n"
    "mouse-power = 1\n"
    "mouse-full = 127\n"
    "pad-deadzone = 0.15\n"
    "pad-vibration = 1\n"
    "players = 1\n"
    "keyboard = A\n"
    "pads = auto\n";

static bindings bound;
static int ready;

/* ---- what is happening ---------------------------------------------------------------------------------- */

static uint8_t key_down[256], mouse_down[5];
static uint8_t key_tapped[256], mouse_tapped[5];  /* went down since the last frame: a tap shorter than a frame still shows */
static float moved;                     /* mouse counts to the right since the last frame */
static float owed;                      /* turn: frames of full turning still to give; wheel: where the wheel is */
static float turned;                    /* of a wheel notch, since the last whole one */
static unsigned notches[2];             /* wheel notches not yet shown to the game: up, down */
static unsigned notch_phase[2];         /* 5 4 3: pressed; 2 1: released, so the next notch is a new press */
static struct {
    uint8_t present, button[KR_PAD_BUTTONS], tapped[KR_PAD_BUTTONS];
    int16_t axis[KR_PAD_AXES];
} pads[KR_INPUT_PADS];
static int in_hand[KR_INPUT_PORTS];     /* what each port's player used last: a gamepad's slot + 1, 0 the keyboard or the mouse */

/* ---- reading bindings ----------------------------------------------------------------------------------- */

static int same(const char *a, const char *b, size_t n) {       /* a[0..n) is b, whatever the case */
    for (size_t i = 0; i < n; i++)
        if (!b[i] || tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return !b[n];
}

/* A source by its name, or -1; -2 for one of the window's own keys. */
static int source_named(const char *s, size_t n) {
    if (n > 4 && same(s, "key:", 4)) {
        for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
            if (same(s + 4, keys[i].name, n - 4)) {
                unsigned code = keys[i].code;
                if (code == KR_KEY_ESCAPE || code == KR_KEY_F5 || code == KR_KEY_F9 || code == KR_KEY_F10 ||
                        code == KR_KEY_F11 || code == KR_KEY_F12)
                    return -2;
                return SRC_KEY + (int)code;
            }
    } else if (n > 6 && same(s, "mouse:", 6)) {
        for (int i = 0; i < 7; i++)
            if (same(s + 6, mouse_names[i], n - 6)) return SRC_MOUSE + i;
    } else if (n > 4 && same(s, "pad:", 4)) {
        for (int i = 0; i < KR_PAD_BUTTONS; i++)
            if (same(s + 4, pad_buttons[i], n - 4)) return SRC_PAD_BUTTON + i;
        for (int i = 0; i < 10; i++)
            if (same(s + 4, pad_half[i].name, n - 4)) return SRC_PAD_HALF + i;
    }
    return -1;
}

int kr_input_key_named(const char *name) {
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (same(name, keys[i].name, strlen(name))) return keys[i].code;
    return -1;
}

static void source_name(unsigned source, char *out, size_t size) {
    if (source >= SRC_PAD_HALF) snprintf(out, size, "pad:%s", pad_half[source - SRC_PAD_HALF].name);
    else if (source >= SRC_PAD_BUTTON) snprintf(out, size, "pad:%s", pad_buttons[source - SRC_PAD_BUTTON]);
    else if (source >= SRC_MOUSE) snprintf(out, size, "mouse:%s", mouse_names[source - SRC_MOUSE]);
    else {
        const char *name = "?";
        for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
            if (keys[i].code == source) {
                name = keys[i].name;
                break; /* Print the first (canonical) name for aliases. */
            }
        snprintf(out, size, "key:%s", name);
    }
}

static char problem[300];

/* Says why it is refused, there and to whoever asks later. Returns 0. */
#ifdef __GNUC__
__attribute__((format(printf, 1, 2)))
#endif
static int refuse(const char *what, ...) {
    va_list values;
    va_start(values, what);
    vsnprintf(problem, sizeof problem, what, values);
    va_end(values);
    fprintf(stderr, "katana-recomp: %s\n", problem);
    return 0;
}
const char *kr_input_problem(void) { return problem; }

static int complain(const char *name, unsigned line, const char *what, const char *at, size_t n) {
    return at ? refuse("%s:%u: %s \"%.*s\"", name, line, what, (int)n, at) : refuse("%s:%u: %s", name, line, what);
}

static int blank(char ch) { return ch == ' ' || ch == '\t' || ch == '\r'; }

static int port_named(const char *s, size_t n) {            /* A to D, either case, as 0 to 3; -1 otherwise */
    int ch = n == 1 ? toupper((unsigned char)*s) : 0;
    return ch >= 'A' && ch <= 'D' ? ch - 'A' : -1;
}

/* Who drives which port: players, keyboard and pads. Returns 1 with the line taken, 0 with a
 * message when it is wrong, -1 when the line is not one of these. */
static int parse_ports(bindings *b, const char *s, size_t key, size_t v, size_t n, const char *name, unsigned line) {
    while (v < n && blank(s[v])) v++;
    if (same(s, "players", key)) {
        if (n - v != 1 || s[v] < '1' || s[v] > '4')
            return complain(name, line, "players is 1, 2, 3 or 4, not", s + v, n - v);
        b->players = (uint8_t)(s[v] - '0');
        return 1;
    }
    if (same(s, "keyboard", key)) {
        if (port_named(s + v, n - v) < 0) return complain(name, line, "keyboard is a port, A to D, not", s + v, n - v);
        b->keyboard = (uint8_t)port_named(s + v, n - v);
        return 1;
    }
    if (!same(s, "pads", key)) return -1;
    if (same(s + v, "auto", n - v)) {
        b->pad_count = 0;
        return 1;
    }
    uint8_t list[KR_INPUT_PADS];
    unsigned count = 0;
    while (v < n) {
        size_t end = v;
        while (end < n && !blank(s[end])) end++;
        if (port_named(s + v, end - v) < 0) return complain(name, line, "pads is auto, or ports A to D, not", s + v, end - v);
        if (count == KR_INPUT_PADS) return complain(name, line, "more than eight gamepads in", s, key);
        list[count++] = (uint8_t)port_named(s + v, end - v);
        v = end;
        while (v < n && blank(s[v])) v++;
    }
    if (!count) return complain(name, line, "expected auto or ports for", s, key);
    memcpy(b->pad_port, list, count);
    b->pad_count = (uint8_t)count;
    return 1;
}

/* Every port the keyboard or a gamepad is sent to has a controller. 0, with a message, if not. */
static int check_ports(const bindings *b, const char *name) {
    static const char *const have[KR_INPUT_PORTS] = {"port A", "ports A and B", "ports A, B and C", "ports A to D"};
    const char *who = NULL;
    unsigned port = 0;
    if (b->keyboard >= b->players) who = "keyboard", port = b->keyboard;
    for (unsigned i = 0; !who && i < b->pad_count; i++)
        if (b->pad_port[i] >= b->players) who = "pads", port = b->pad_port[i];
    if (!who) return 1;
    return refuse("%s: %s names port %c, but players = %u gives controllers to %s only", name, who, 'A' + port, (unsigned)b->players,
                  have[b->players - 1]);
}

/* One line into b. Returns 0 with a message when it is wrong. */
static int parse_line(bindings *b, const char *s, size_t n, const char *name, unsigned line) {
    for (size_t i = 0; i < n; i++)
        if (s[i] == '#') n = i;                              /* the rest is a comment */
    while (n && blank(s[n - 1])) n--;
    while (n && blank(*s)) s++, n--;
    if (!n) return 1;

    size_t key = 0;
    while (key < n && s[key] != '=' && !blank(s[key])) key++;
    size_t v = key;
    while (v < n && blank(s[v])) v++;
    if (v == n || s[v] != '=') return complain(name, line, "expected NAME = VALUE", NULL, 0);
    v++;

    int ports = parse_ports(b, s, key, v, n, name, line);
    if (ports >= 0) return ports;
    if (same(s, "mouse-steer", key)) {
        while (v < n && blank(s[v])) v++;
        for (int i = 0; i < 3; i++)
            if (same(s + v, steer_names[i], n - v)) { b->steer = i; return 1; }
        return complain(name, line, "mouse-steer is off, turn or wheel, not", s + v, n - v);
    }
    for (size_t i = 0; i < SETTINGS; i++)
        if (same(s, settings[i].name, key)) {
            char text[32], *end;
            while (v < n && blank(s[v])) v++;
            if (n - v == 0 || n - v >= sizeof text) return complain(name, line, "expected a number for", s, key);
            memcpy(text, s + v, n - v);
            text[n - v] = 0;
            double value = strtod(text, &end);
            if (*end || !(value >= (double)settings[i].low && value <= (double)settings[i].high))
                return refuse("%s:%u: %s is a number from %g to %g, not \"%s\"", name, line, settings[i].name,
                              (double)settings[i].low, (double)settings[i].high, text);
            *(float *)(void *)((char *)b + settings[i].at) = (float)value;
            return 1;
        }

    int target = -1;
    for (int i = 0; i < T_COUNT; i++)
        if (same(s, targets[i].name, key)) target = i;
    if (target < 0) return complain(name, line, "nothing is called", s, key);

    b->count[target] = 0;                                    /* the line replaces what was bound */
    while (v < n) {
        while (v < n && blank(s[v])) v++;
        size_t end = v;
        while (end < n && !blank(s[end])) end++;
        if (end == v) break;
        int source = source_named(s + v, end - v);
        if (source == -2) return complain(name, line, "the window keeps this key for itself:", s + v, end - v);
        if (source < 0) return complain(name, line, "no key, mouse button or pad control is called", s + v, end - v);
        int have = 0;
        for (unsigned i = 0; i < b->count[target]; i++)
            if (b->source[target][i] == source) have = 1;
        if (!have) {
            if (b->count[target] == MAX_SOURCES)
                return complain(name, line, "more than eight things bound to", s, key);
            b->source[target][b->count[target]++] = (uint16_t)source;
        }
        v = end;
    }
    return 1;
}

static int parse_into(bindings *b, const char *text, const char *name) {
    unsigned line = 1;
    for (const char *s = text; *s; line++) {
        const char *end = strchr(s, '\n');
        size_t n = end ? (size_t)(end - s) : strlen(s);
        if (!parse_line(b, s, n, name, line)) return 0;
        s += n + (end != NULL);
    }
    return 1;
}

static void release_mouse(void) {
    memset(mouse_down, 0, sizeof mouse_down);
    memset(mouse_tapped, 0, sizeof mouse_tapped);
    memset(notches, 0, sizeof notches);
    memset(notch_phase, 0, sizeof notch_phase);
    moved = owed = turned = 0.0f;
}

static void release(void) {
    memset(key_down, 0, sizeof key_down);
    memset(key_tapped, 0, sizeof key_tapped);
    release_mouse();
}

static void ensure(void) {                                   /* the built-in bindings, before the first use */
    if (ready) return;
    memset(&bound, 0, sizeof bound);
    if (!parse_into(&bound, defaults, "built-in bindings") || !check_ports(&bound, "built-in bindings")) abort();
    ready = 1;
}

void kr_input_reset(void) {
    ready = 0;
    ensure();
    memset(pads, 0, sizeof pads);
    memset(in_hand, 0, sizeof in_hand);
    release();
}

int kr_input_parse(const char *text, const char *name) {
    ensure();
    bindings next = bound;
    if (!parse_into(&next, text, name) || !check_ports(&next, name)) return 0;
    bound = next;
    owed = 0.0f;                                             /* the mouse's steering may mean something else now */
    return 1;
}

int kr_input_load(const char *path) {
#if defined(_WIN32) && defined(KR_INPUT_MAIN)
    FILE *f = fopen(path, "rb");          /* the command-line checker gets argv in the local code page */
#else
    FILE *f = kr_open_utf8(path, "rb");
#endif
    if (!f) return refuse("%s: %s", path, strerror(errno));
    static char text[16384];
    size_t n = fread(text, 1, sizeof text, f);
    int bad = ferror(f) || n == sizeof text;
    fclose(f);
    if (bad) return refuse("%s: unreadable, or larger than a bindings file can be", path);
    if (memchr(text, 0, n)) return refuse("%s: not a text file", path);
    text[n] = 0;
    return kr_input_parse(text, path);
}

int kr_input_load_again(const char *const *paths, int count) {
    ensure();
    bindings before = bound;
    memset(&bound, 0, sizeof bound);
    int fine = parse_into(&bound, defaults, "built-in bindings");
    for (int i = 0; fine && i < count; i++) fine = kr_input_load(paths[i]);
    if (!fine) {
        bound = before;
        return 0;
    }
    bound.players = before.players;
    bound.keyboard = before.keyboard;
    bound.pad_count = before.pad_count;
    memcpy(bound.pad_port, before.pad_port, sizeof bound.pad_port);
    return 1;
}

/* ---- writing bindings ------------------------------------------------------------------------------------- */

static char value[MAX_SOURCES * 24];                         /* what stands after an =. The longest name has 20 letters. */

/* One more word of it */
static void add(const char *word) {
    size_t have = strlen(value);
    snprintf(value + have, sizeof value - have, "%s%s", have ? " " : "", word);
}

const char *kr_input_value(const char *name) {
    size_t n = strlen(name);
    char word[40];
    ensure();
    value[0] = 0;
    for (int t = 0; t < T_COUNT; t++) {
        if (!same(name, targets[t].name, n)) continue;
        for (unsigned i = 0; i < bound.count[t]; i++) {
            source_name(bound.source[t][i], word, sizeof word);
            add(word);
        }
        return value;
    }
    for (size_t i = 0; i < SETTINGS; i++) {
        if (!same(name, settings[i].name, n)) continue;
        snprintf(value, sizeof value, "%.9g", (double)*(const float *)(const void *)((const char *)&bound + settings[i].at));
        return value;
    }
    if (same(name, "mouse-steer", n)) add(steer_names[bound.steer]);
    else if (same(name, "players", n)) snprintf(value, sizeof value, "%u", (unsigned)bound.players);
    else if (same(name, "keyboard", n)) snprintf(value, sizeof value, "%c", 'A' + bound.keyboard);
    else if (same(name, "pads", n)) {
        if (!bound.pad_count) add("auto");
        for (unsigned i = 0; i < bound.pad_count; i++) add((char[]){(char)('A' + bound.pad_port[i]), 0});
    } else return NULL;
    return value;
}

void kr_input_print(FILE *out) {
    static const char *const last[] = {"players", "keyboard", "pads"};
    for (int t = 0; t < T_COUNT; t++) {
        const char *v = kr_input_value(targets[t].name);
        fprintf(out, "%s =%s%s\n", targets[t].name, *v ? " " : "", v);
    }
    fprintf(out, "mouse-steer = %s\n", kr_input_value("mouse-steer"));
    for (size_t i = 0; i < SETTINGS; i++) fprintf(out, "%s = %s\n", settings[i].name, kr_input_value(settings[i].name));
    for (size_t i = 0; i < 3; i++) fprintf(out, "%s = %s\n", last[i], kr_input_value(last[i]));
}

const char *kr_input_name(enum kr_input_kind kind, int number) {
    static char name[40];
    int source = -1;
    if (kind == KR_IS_KEY && number > 0 && number < SRC_MOUSE) source = SRC_KEY + number;
    if (kind == KR_IS_MOUSE_BUTTON && number >= 1 && number <= 5) source = SRC_MOUSE + number - 1;
    if (kind == KR_IS_WHEEL && number) source = SRC_MOUSE + (number > 0 ? 5 : 6);
    if (kind == KR_IS_PAD_BUTTON && number >= 0 && number < KR_PAD_BUTTONS) source = SRC_PAD_BUTTON + number;
    for (int i = 0; kind == KR_IS_PAD_AXIS && i < 10; i++)
        if (number == (pad_half[i].axis + 1) * pad_half[i].sign) source = SRC_PAD_HALF + i;
    if (source < 0) return NULL;
    source_name((unsigned)source, name, sizeof name);
    return source_named(name, strlen(name)) == source ? name : NULL;        /* not the window's own keys, nor those without a name */
}

/* The line NAME of a text, where it is, from its beginning to where a note or the line ends; 0 if this is another one. */
static size_t is_line(const char *s, size_t n, const char *name) {
    size_t begin = 0, key, end = 0;
    while (end < n && s[end] != '#') end++;
    while (begin < end && blank(s[begin])) begin++;
    for (key = begin; key < end && s[key] != '=' && !blank(s[key]); key++) {}
    if (key == begin || !same(s + begin, name, key - begin)) return 0;
    while (key < end && blank(s[key])) key++;
    return key < end && s[key] == '=' ? end : 0;
}

char *kr_input_change(const char *text, const char *name, const char *to) {
    size_t length = strlen(text), at = length, until = length;                      /* what is replaced: the last such line */
    for (size_t i = 0; i < length;) {
        size_t n = strcspn(text + i, "\n"), end = is_line(text + i, n, name);
        if (end) at = i, until = i + end;
        i += n + 1;
    }
    int is_new = at == length, returns = strstr(text, "\r\n") != NULL;
    size_t space = length + strlen(name) + strlen(to) + 16;
    char *out = malloc(space);
    if (!out) return NULL;
    memcpy(out, text, at);
    size_t have = at;
    if (is_new) {
        if (length && text[length - 1] != '\n') have += (size_t)snprintf(out + have, space - have, "%s", returns ? "\r\n" : "\n");
        snprintf(out + have, space - have, "%s =%s%s%s", name, *to ? " " : "", to, returns ? "\r\n" : "\n");
        return out;
    }
    size_t equals = at + strcspn(text + at, "=") + 1, note = until;
    while (note > equals && blank(text[note - 1])) note--;                          /* the space before a note, or the end of the line */
    memcpy(out + have, text + at, equals - at);
    have += equals - at;
    have += (size_t)snprintf(out + have, space - have, "%s%s", *to ? " " : "", to);
    snprintf(out + have, space - have, "%s", text + note);
    return out;
}

/* ---- reports from the front end ------------------------------------------------------------------------- */

static float clamp(float v, float low, float high) {
    return v < low ? low : v > high ? high : v;
}

/* A press is held until it is let go, and shows for at least the next frame: a key that went
 * down and up again between two frames was still pressed. */
void kr_input_key(unsigned code, int down) {
    if (code >= 256) return;
    key_down[code] = down != 0;
    if (down) key_tapped[code] = 1;
}

void kr_input_mouse_button(unsigned button, int down) {
    if (button < 1 || button > 5) return;
    mouse_down[button - 1] = down != 0;
    if (down) mouse_tapped[button - 1] = 1;
}

void kr_input_mouse_motion(float dx, float dy) {
    (void)dy;                                                /* only sideways movement steers */
    if (isfinite(dx)) moved += dx;
}

void kr_input_mouse_wheel(float amount) {
    if (!isfinite(amount)) return;
    /* A wheel that reports fractions of a notch adds up to whole ones. A spun wheel is not
     * minutes of presses: at most eight wait their turn. */
    turned = clamp(turned + amount, -8.0f, 8.0f);
    while (fabsf(turned) >= 1.0f) {
        unsigned way = turned < 0.0f;
        if (notches[way] < 8u) notches[way]++;
        turned += way ? 1.0f : -1.0f;
    }
}

void kr_input_pad_button(int pad, unsigned button, int down) {
    if (pad < 0 || pad >= KR_INPUT_PADS || button >= KR_PAD_BUTTONS) return;
    pads[pad].present = 1;
    pads[pad].button[button] = down != 0;
    if (down) pads[pad].tapped[button] = 1;
}

void kr_input_pad_axis(int pad, unsigned axis, int value) {
    if (pad < 0 || pad >= KR_INPUT_PADS || axis >= KR_PAD_AXES) return;
    pads[pad].present = 1;
    pads[pad].axis[axis] = (int16_t)(value < -32768 ? -32768 : value > 32767 ? 32767 : value);
}

void kr_input_pad_removed(int pad) {
    if (pad < 0 || pad >= KR_INPUT_PADS) return;
    memset(&pads[pad], 0, sizeof pads[pad]);
    for (unsigned port = 0; port < KR_INPUT_PORTS; port++)
        if (in_hand[port] == pad + 1) in_hand[port] = 0;
}

void kr_input_release_all(void) {
    release();
}

void kr_input_release_mouse(void) {
    release_mouse();
}

int kr_input_players(void) {
    ensure();
    return bound.players;
}

int kr_input_keyboard_port(void) {
    ensure();
    return bound.keyboard;
}

/* pads = auto: with one player every gamepad drives port A with the keyboard; with more,
 * they drive the ports the keyboard does not, in order. Past the list, the last port listed. */
static unsigned pad_port(unsigned pad) {
    if (bound.pad_count) return bound.pad_port[pad < bound.pad_count ? pad : bound.pad_count - 1u];
    if (bound.players == 1) return bound.keyboard;
    unsigned rest[KR_INPUT_PORTS], n = 0;
    for (unsigned port = 0; port < bound.players; port++)
        if (port != bound.keyboard) rest[n++] = port;
    return rest[pad < n ? pad : n - 1u];
}

int kr_input_pad_port(int pad) {
    ensure();
    return pad >= 0 && pad < KR_INPUT_PADS ? (int)pad_port((unsigned)pad) : -1;
}

int kr_input_pad_in_hand(int port) {
    ensure();
    if (port < 0 || port >= KR_INPUT_PORTS) return -1;
    int pad = in_hand[port] - 1;
    return pad >= 0 && pad_port((unsigned)pad) == (unsigned)port ? pad : -1;     /* other bindings may be in force since */
}

float kr_input_pad_vibration(void) {
    ensure();
    return bound.vibration;
}

int kr_input_wants_mouse(void) {
    ensure();
    if (bound.steer != STEER_OFF) return 1;
    for (int t = 0; t < T_COUNT; t++)
        for (unsigned i = 0; i < bound.count[t]; i++)
            if (bound.source[t][i] >= SRC_MOUSE && bound.source[t][i] < SRC_PAD_BUTTON) return 1;
    return 0;
}

int kr_input_wants_key(unsigned code) {
    ensure();
    for (int t = 0; t < T_COUNT; t++)
        for (unsigned i = 0; i < bound.count[t]; i++)
            if (bound.source[t][i] == SRC_KEY + code && code < SRC_MOUSE - SRC_KEY) return 1;
    return 0;
}

/* ---- once a frame --------------------------------------------------------------------------------------- */

/* The mouse's share of the stick, -1 to 1, for this frame. */
static float mouse_steering(void) {
    float t = 0.0f;
    if (bound.steer == STEER_TURN) {
        /* The mouse asks for an amount of turning. Each frame gives a share of what is owed
         * (mouse-ease; all of it at 1), at most one frame of full turning, and the rest is
         * owed to the next frames, up to mouse-bank. A small share turns a flick of the
         * mouse into a longer, gentler push on the stick that adds up to the same. */
        owed = clamp(owed + moved / bound.turn, -bound.bank, bound.bank);
        t = clamp(owed * bound.ease, -1.0f, 1.0f);
        owed -= t;
    } else if (bound.steer == STEER_WHEEL) {
        /* The mouse is a wheel: where it is is how far the stick is over. */
        owed = clamp(owed + moved / bound.wheel, -1.0f, 1.0f);
        t = owed;
        owed -= owed * bound.centre;
    }
    moved = 0.0f;
    if (t == 0.0f) return 0.0f;
    /* The game turns as (stick / full) ^ power. Hand it the stick that turns as asked. */
    float stick = powf(fabsf(t), 1.0f / bound.power) * bound.full / 127.0f;
    return t < 0.0f ? -stick : stick;
}

/* -1..1 to 0..255 with 128 at rest. The same distance either side of rest is the same push;
 * only all the way left, or up, is the one position further that the byte has on that side. */
static uint8_t stick_byte(float v) {
    if (v <= -1.0f) return 0;
    return (uint8_t)(128 + (int)lrintf(clamp(v, -1.0f, 1.0f) * 127.0f));
}

/* Who has what in hand, from what is in use in this frame: a gamepad's button, or a stick or trigger pushed half way, which a
 * worn stick at rest is not. What is in use stays in hand, so with two at once the first one keeps it. */
static void note_hands(const uint8_t used[KR_INPUT_PADS], int typed) {
    for (unsigned port = 0; port < KR_INPUT_PORTS; port++) {
        int types = typed && port == bound.keyboard, now = in_hand[port];
        if (now ? used[now - 1] && pad_port((unsigned)now - 1u) == port : types) continue;
        if (types) in_hand[port] = 0;
        for (unsigned p = 0; p < KR_INPUT_PADS; p++)
            if (used[p] && pad_port(p) == port) {
                in_hand[port] = (int)p + 1;
                break;
            }
    }
}

void kr_input_ports(kr_input_state out[KR_INPUT_PORTS]) {
    ensure();
    memset(out, 0, KR_INPUT_PORTS * sizeof *out);           /* padding too, so states compare as bytes */
    /* A recompiled program sets the processor's rounding as its own code needs it, often
     * towards zero. What a stick position rounds to must not depend on that. */
    int rounding = fegetround();
    fesetround(FE_TONEAREST);
    float value[KR_INPUT_PORTS][SRC_COUNT];
    memset(value, 0, sizeof value);
    float *mine = value[bound.keyboard];                     /* the keyboard's and the mouse's port */

    for (unsigned i = 0; i < 256; i++) mine[SRC_KEY + i] = key_down[i] | key_tapped[i];
    for (unsigned i = 0; i < 5; i++) mine[SRC_MOUSE + i] = mouse_down[i] | mouse_tapped[i];
    memset(key_tapped, 0, sizeof key_tapped);
    memset(mouse_tapped, 0, sizeof mouse_tapped);
    /* A wheel notch is a press three frames long, with two frames up before the next. */
    for (unsigned way = 0; way < 2; way++) {
        if (!notch_phase[way] && notches[way]) {
            notches[way]--;
            notch_phase[way] = 5;
        }
        if (notch_phase[way]) mine[SRC_MOUSE + 5 + way] = notch_phase[way]-- > 2;
    }

    uint8_t used[KR_INPUT_PADS] = {0};
    for (unsigned p = 0; p < KR_INPUT_PADS; p++) {
        if (!pads[p].present) continue;
        float *v = value[pad_port(p)];
        for (unsigned i = 0; i < KR_PAD_BUTTONS; i++)
            if (pads[p].button[i] | pads[p].tapped[i]) v[SRC_PAD_BUTTON + i] = 1.0f, used[p] = 1;
        memset(pads[p].tapped, 0, sizeof pads[p].tapped);
        float push[10];
        for (unsigned stick = 0; stick < 2; stick++) {
            /* A round dead zone, and the rest of the travel stretched over the whole range. */
            float x = (float)pads[p].axis[2 * stick] / 32767.0f, y = (float)pads[p].axis[2 * stick + 1] / 32767.0f;
            float length = sqrtf(x * x + y * y);
            float scale = length > bound.deadzone
                ? (length - bound.deadzone) / (1.0f - bound.deadzone) / length : 0.0f;
            x = clamp(x * scale, -1.0f, 1.0f);
            y = clamp(y * scale, -1.0f, 1.0f);
            push[4 * stick + 0] = x < 0.0f ? -x : 0.0f;
            push[4 * stick + 1] = x > 0.0f ? x : 0.0f;
            push[4 * stick + 2] = y < 0.0f ? -y : 0.0f;
            push[4 * stick + 3] = y > 0.0f ? y : 0.0f;
        }
        push[8] = clamp((float)pads[p].axis[KR_PAD_LEFT_TRIGGER] / 32767.0f, 0.0f, 1.0f);
        push[9] = clamp((float)pads[p].axis[KR_PAD_RIGHT_TRIGGER] / 32767.0f, 0.0f, 1.0f);
        for (unsigned i = 0; i < 10; i++) {
            if (push[i] > v[SRC_PAD_HALF + i]) v[SRC_PAD_HALF + i] = push[i];
            if (push[i] >= 0.5f) used[p] = 1;
        }
    }

    float steering = mouse_steering();                       /* once a frame, whatever the ports */
    int typed = steering != 0.0f;                            /* or a key or mouse button that does something */
    for (int t = 0; t < T_COUNT; t++)
        for (unsigned i = 0; i < bound.count[t]; i++)
            typed |= bound.source[t][i] < SRC_PAD_BUTTON && mine[bound.source[t][i]] > 0.0f;
    note_hands(used, typed);
    for (unsigned port = 0; port < KR_INPUT_PORTS; port++) {
        float held[T_COUNT];
        for (int t = 0; t < T_COUNT; t++) {
            held[t] = 0.0f;
            for (unsigned i = 0; i < bound.count[t]; i++)
                if (value[port][bound.source[t][i]] > held[t]) held[t] = value[port][bound.source[t][i]];
        }
        kr_input_state *o = &out[port];
        for (int t = 0; t < T_COUNT; t++)
            if (targets[t].mask && held[t] >= 0.5f) o->buttons |= targets[t].mask;   /* a stick or trigger: half way */
        o->x = stick_byte(held[T_STICK_RIGHT] - held[T_STICK_LEFT] + (port == bound.keyboard ? steering : 0.0f));
        o->y = stick_byte(held[T_STICK_DOWN] - held[T_STICK_UP]);
        o->left = (uint8_t)lrintf(held[T_LEFT_TRIGGER] * 255.0f);
        o->right = (uint8_t)lrintf(held[T_RIGHT_TRIGGER] * 255.0f);
        o->fast = held[T_FAST] >= 0.5f;
    }
    fesetround(rounding);
}

void kr_input_frame(kr_input_state *out) {
    kr_input_state all[KR_INPUT_PORTS];
    kr_input_ports(all);
    memcpy(out, &all[0], sizeof *out);                       /* the bytes, padding and all */
}

/* ---- on its own: check bindings files ------------------------------------------------------------------- */

#ifdef KR_INPUT_MAIN
/* kr_bindings [FILE...]: read the files in order over the built-in bindings and print what results. */
int main(int argc, char **argv) {
    kr_input_reset();
    for (int i = 1; i < argc; i++)
        if (!kr_input_load(argv[i])) return 1;
    kr_input_print(stdout);
    return 0;
}
#endif
