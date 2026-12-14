/* Play: a window with live frames, keyboard and controller input, paced to real time.
 *
 *     kr_play 1ST_READ.BIN --disc TRACKS [--scale N] [--fullscreen]
 *
 * The recompiled program runs on this thread. The runtime calls back at every vertical
 * blank (read input, show the frame, wait for the next 1/60 s) and at every render
 * request (draw the submitted scene on the GPU). Input reaches the game only through
 * the controller interface, sampled once per vertical blank, so a run is still a pure
 * function of the disc and the per-frame input. There is no sound yet.
 *
 * Options for tests and measurements:
 *     --no-vsync             do not wait for the display when showing a frame
 *     --mute                 no sound
 *     --unthrottled          run as fast as the host allows
 *     --frames N             stop after N vertical blanks
 *     --shot N=FILE.ppm      save the frame drawn for render request N (repeatable)
 *     --probe X,Y            with --shot: list the polygons covering that pixel
 *     --load-address ADDR    where the boot executable goes (default 0x8C010000)
 * KR_MAPLE_SCRIPT (docs/maple.md) still applies and is combined with live input.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#define SDL_MAIN_HANDLED            /* this file has its own main() */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "kr/kr.h"
#include "kr/kr_maple.h"
#include "kr/kr_mixer.h"
#include "kr_gl.h"
#include "kr_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void kr_runtime_init(void);
void kr_bios_install(kr_ctx *c);
int kr_disc_open(const char *dir);
uint32_t kr_disc_read(uint32_t lba, uint32_t count, uint8_t *dst);
void kr_call(kr_ctx *c, uint32_t target);

/* Maple controller buttons, active high (docs/maple.md). */
enum {
    BTN_B = 0x0002, BTN_A = 0x0004, BTN_START = 0x0008, BTN_UP = 0x0010, BTN_DOWN = 0x0020,
    BTN_LEFT = 0x0040, BTN_RIGHT = 0x0080, BTN_Y = 0x0200, BTN_X = 0x0400
};

#define MAX_SHOTS 32

static kr_ctx ctx;
static SDL_Window *window;
static SDL_Gamepad *pad;
static int unthrottled, fullscreen, vsync = 1, mute;
static SDL_AudioStream *audio;
static uint64_t frame, frame_limit, requests, presented_requests;
static uint64_t deadline, second_start, second_frames, second_requests;   /* host nanoseconds */
#define FRAME_NS (UINT64_C(1000000000) / 60u)
static struct { uint64_t request; const char *path; } shots[MAX_SHOTS];
static unsigned shot_count, shots_done, manual_shots;
static int probe_x = -1, probe_y = -1;

static void finish(int status) {
    const kr_gl_stats *s = kr_gl_statistics();
    fprintf(stderr, "katana-recomp: %llu frames, %llu render requests (%llu drawn, %llu without a scene%s%s), "
            "%llu triangles, %llu batches, %llu texture decodes, %llu dropped, %llu unsupported\n",
            (unsigned long long)frame, (unsigned long long)requests, (unsigned long long)s->frames,
            (unsigned long long)s->failed, s->last_error ? ": " : "", s->last_error ? s->last_error : "",
            (unsigned long long)s->triangles, (unsigned long long)s->batches,
            (unsigned long long)s->texture_decodes, (unsigned long long)s->dropped,
            (unsigned long long)s->unsupported);
    if (shots_done < shot_count) {
        fprintf(stderr, "katana-recomp: %u requested frames were never reached\n", shot_count - shots_done);
        if (!status) status = 4;
    }
    SDL_Quit();
    exit(status);
}

static int save_ppm(const char *path) {
    unsigned w, h;
    kr_gl_size(&w, &h);
    uint8_t *rgb = malloc((size_t)w * h * 3u);
    if (!rgb || !kr_gl_read_rgb(rgb)) { free(rgb); return 0; }
    FILE *f = fopen(path, "wb");
    int ok = f && fprintf(f, "P6\n%u %u\n255\n", w, h) > 0 && fwrite(rgb, 3, (size_t)w * h, f) == (size_t)w * h;
    if (f && fclose(f)) ok = 0;
    free(rgb);
    if (!ok) perror(path);
    return ok;
}

/* ---- input -------------------------------------------------------------------------------------------- */

static uint8_t axis_byte(int value) {       /* -32768..32767 to 0..255 with 128 at rest */
    int v = (value + 32768) >> 8;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static void open_pad(void) {
    if (pad) return;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && !pad && i < count; i++) pad = SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
    if (pad) fprintf(stderr, "katana-recomp: controller: %s\n", SDL_GetGamepadName(pad));
}

static void read_input(void) {
    SDL_Event e;
    int fast = 0;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_QUIT:
            finish(0);
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.repeat) break;
            if (e.key.key == SDLK_ESCAPE) finish(0);
            if (e.key.key == SDLK_F11) {
                fullscreen = !fullscreen;
                SDL_SetWindowFullscreen(window, fullscreen);
            }
            if (e.key.key == SDLK_F12) {
                char name[64];
                snprintf(name, sizeof name, "katana-frame-%03u.ppm", ++manual_shots);
                if (save_ppm(name)) fprintf(stderr, "katana-recomp: saved %s\n", name);
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            open_pad();
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (pad && e.gdevice.which == SDL_GetGamepadID(pad)) {
                SDL_CloseGamepad(pad);
                pad = NULL;
                open_pad();
            }
            break;
        }
    }

    /* Keyboard: arrows or WASD steer, J K U I are A B X Y, Q and E the triggers. */
    const bool *key = SDL_GetKeyboardState(NULL);
    unsigned buttons = 0;
    int left = 0, right = 0;
    if (key[SDL_SCANCODE_UP] || key[SDL_SCANCODE_W]) buttons |= BTN_UP;
    if (key[SDL_SCANCODE_DOWN] || key[SDL_SCANCODE_S]) buttons |= BTN_DOWN;
    if (key[SDL_SCANCODE_LEFT] || key[SDL_SCANCODE_A]) buttons |= BTN_LEFT;
    if (key[SDL_SCANCODE_RIGHT] || key[SDL_SCANCODE_D]) buttons |= BTN_RIGHT;
    if (key[SDL_SCANCODE_J] || key[SDL_SCANCODE_SPACE]) buttons |= BTN_A;
    if (key[SDL_SCANCODE_K]) buttons |= BTN_B;
    if (key[SDL_SCANCODE_U]) buttons |= BTN_X;
    if (key[SDL_SCANCODE_I]) buttons |= BTN_Y;
    if (key[SDL_SCANCODE_RETURN]) buttons |= BTN_START;
    if (key[SDL_SCANCODE_Q]) left = 255;
    if (key[SDL_SCANCODE_E]) right = 255;
    if (key[SDL_SCANCODE_TAB]) fast = 1;

    uint8_t x = 128, y = 128;
    if (pad) {
        /* SDL names face buttons by position. The Dreamcast pad has A at the bottom,
         * B on the right, X on the left and Y at the top. */
        static const struct { SDL_GamepadButton from; unsigned to; } map[] = {
            {SDL_GAMEPAD_BUTTON_SOUTH, BTN_A}, {SDL_GAMEPAD_BUTTON_EAST, BTN_B},
            {SDL_GAMEPAD_BUTTON_WEST, BTN_X}, {SDL_GAMEPAD_BUTTON_NORTH, BTN_Y},
            {SDL_GAMEPAD_BUTTON_START, BTN_START},
            {SDL_GAMEPAD_BUTTON_DPAD_UP, BTN_UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, BTN_DOWN},
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT, BTN_LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, BTN_RIGHT},
        };
        for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
            if (SDL_GetGamepadButton(pad, map[i].from)) buttons |= map[i].to;
        int sx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
        int sy = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
        if (sx > -6000 && sx < 6000) sx = 0;          /* dead zone */
        if (sy > -6000 && sy < 6000) sy = 0;
        x = axis_byte(sx);
        y = axis_byte(sy);
        int lt = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >> 7;
        int rt = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >> 7;
        if (lt > left) left = lt > 255 ? 255 : lt;
        if (rt > right) right = rt > 255 ? 255 : rt;
    }
    kr_maple_set_buttons((uint16_t)buttons);
    kr_maple_set_analog(x, y, (uint8_t)left, (uint8_t)right);
    if (fast) deadline = 0;                           /* Tab held: skip the wait this frame */
}

/* ---- sound ------------------------------------------------------------------------------------------ */

#define AUDIO_CUSHION (KR_MIXER_RATE / 20u)      /* 50 ms of silence ahead of the game's sound */
#define AUDIO_LIMIT   (KR_MIXER_RATE)            /* bytes: a quarter of a second in the queue */

/* The mixer produces a frame's worth of samples at a time, on the game's clock. A short
 * cushion keeps the device fed between frames. After fast-forward or a stall, what has
 * piled up is dropped instead of being played late. */
static void on_audio(const int16_t *frames, unsigned count, void *user) {
    static const int16_t silence[2u * AUDIO_CUSHION];
    (void)user;
    int queued = SDL_GetAudioStreamQueued(audio);
    if (queued > (int)AUDIO_LIMIT) {
        SDL_ClearAudioStream(audio);
        queued = 0;
    }
    if (queued <= 0) SDL_PutAudioStreamData(audio, silence, (int)sizeof silence);
    SDL_PutAudioStreamData(audio, frames, (int)(count * 4u));
}

static void open_audio(void) {
    const SDL_AudioSpec spec = {SDL_AUDIO_S16LE, 2, (int)KR_MIXER_RATE};
    if (mute || unthrottled) return;             /* faster than real time has nothing to listen to */
    if (SDL_InitSubSystem(SDL_INIT_AUDIO))
        audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!audio || !SDL_ResumeAudioStreamDevice(audio)) {
        fprintf(stderr, "katana-recomp: no sound: %s\n", SDL_GetError());
        audio = NULL;
        return;
    }
    kr_mixer_set_sink(on_audio, NULL);
}

/* ---- host hooks ------------------------------------------------------------------------------------- */

static void on_vblank(kr_ctx *c) {
    (void)c;
    frame++;
    read_input();

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    kr_gl_present(w, h);
    SDL_GL_SwapWindow(window);
    presented_requests = requests;

    /* Hold the virtual 60 Hz against the host clock. Late by more than a quarter of a
     * second (a long load, a dragged window): start again from now instead of racing. */
    uint64_t now = SDL_GetTicksNS();
    if (!unthrottled && deadline) {
        if (now < deadline) {
            SDL_DelayPrecise(deadline - now);
            now = SDL_GetTicksNS();
        }
        deadline = now - deadline > UINT64_C(250000000) ? now + FRAME_NS : deadline + FRAME_NS;
    } else {
        deadline = now + FRAME_NS;
    }

    second_frames++;
    if (now - second_start >= UINT64_C(1000000000)) {
        char title[128];
        snprintf(title, sizeof title, "katana-recomp  |  %llu fps, %llu rendered",
                 (unsigned long long)second_frames, (unsigned long long)(requests - second_requests));
        SDL_SetWindowTitle(window, title);
        second_start = now;
        second_frames = 0;
        second_requests = requests;
    }
    if (frame_limit && frame >= frame_limit) finish(0);
}

static void on_render(int incomplete) {
    requests++;
    /* --probe lists the polygons under one pixel for the frames being saved. */
    int probing = 0;
    for (unsigned i = 0; i < shot_count; i++)
        if (probe_x >= 0 && shots[i].request == requests) probing = 1;
    kr_gl_probe(probing ? probe_x : -1, probe_y);
    kr_gl_render(incomplete);
    for (unsigned i = 0; i < shot_count; i++)
        if (shots[i].request == requests) {
            if (!save_ppm(shots[i].path)) finish(1);
            shots_done++;
        }
    if (shot_count && shots_done == shot_count && !frame_limit) finish(0);
}

static const kr_host host = {on_vblank, on_render, kr_gl_pvr_write, kr_gl_ta_begin, kr_gl_ta_parameter};

static void *load_gl(const char *name) {
    return (void *)SDL_GL_GetProcAddress(name);
}

/* ---- start-up ----------------------------------------------------------------------------------------- */

static int usage(const char *program) {
    fprintf(stderr,
            "usage: %s 1ST_READ.BIN --disc TRACKS [--scale N] [--fullscreen] [--no-vsync] [--mute]\n"
            "       [--unthrottled] [--frames N] [--shot REQUEST=FILE.ppm] [--probe X,Y]\n"
            "       [--load-address ADDR]\n"
            "TRACKS is a directory written by tools/dcdisc.py tracks (default: KR_DISC).\n"
            "Keys: arrows or WASD steer, J K U I = A B X Y, Q E = triggers, Enter = Start,\n"
            "      Tab = fast forward, F11 = full screen, F12 = save the frame, Esc = quit.\n",
            program);
    return 2;
}

int main(int argc, char **argv) {
    const char *boot = NULL, *disc = getenv("KR_DISC");
    uint32_t base = 0x8C010000u;
    unsigned scale = 2;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--fullscreen")) fullscreen = 1;
        else if (!strcmp(a, "--unthrottled")) unthrottled = 1;
        else if (!strcmp(a, "--no-vsync")) vsync = 0;
        else if (!strcmp(a, "--mute")) mute = 1;
        else if (!strcmp(a, "--disc") && value) { disc = value; i++; }
        else if (!strcmp(a, "--scale") && value) { scale = (unsigned)strtoul(value, NULL, 10); i++; }
        else if (!strcmp(a, "--frames") && value) { frame_limit = strtoull(value, NULL, 10); i++; }
        else if (!strcmp(a, "--load-address") && value) { base = (uint32_t)strtoul(value, NULL, 0); i++; }
        else if (!strcmp(a, "--probe") && value) {
            if (sscanf(value, "%d,%d", &probe_x, &probe_y) != 2 || probe_x < 0 || probe_y < 0) return usage(argv[0]);
            i++;
        }
        else if (!strcmp(a, "--shot") && value) {
            char *end;
            uint64_t request = strtoull(value, &end, 10);
            if (!request || *end != '=' || !end[1] || shot_count == MAX_SHOTS) return usage(argv[0]);
            shots[shot_count].request = request;
            shots[shot_count++].path = end + 1;
            i++;
        }
        else if (a[0] == '-' || boot) return usage(argv[0]);
        else boot = a;
    }
    if (!boot || scale < 1 || scale > 8) return usage(argv[0]);

    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "katana-recomp: SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
    window = SDL_CreateWindow("katana-recomp", (int)(640u * (scale > 2 ? 2 : scale)),
                              (int)(480u * (scale > 2 ? 2 : scale)), flags);
    SDL_GLContext gl = window ? SDL_GL_CreateContext(window) : NULL;
    if (!gl) {
        fprintf(stderr, "katana-recomp: cannot create an OpenGL 3.3 window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    /* Pacing follows the virtual clock. Waiting for the display as well only removes
     * tearing; the deadline below already accounts for the time a swap takes. */
    SDL_GL_SetSwapInterval(vsync && !unthrottled ? 1 : 0);
    if (!kr_gl_init(load_gl, scale)) {
        SDL_Quit();
        return 1;
    }
    open_pad();

    kr_runtime_init();
    FILE *f = fopen(boot, "rb");
    if (!f) { perror(boot); SDL_Quit(); return 1; }
    size_t n = fread(kr_ram + (base & 0x00FFFFFFu), 1, (16u << 20) - (base & 0x00FFFFFFu), f);
    int bad_image = !n || fgetc(f) != EOF || ferror(f);
    fclose(f);
    if (bad_image) {
        fprintf(stderr, "katana-recomp: empty, unreadable or oversized boot executable\n");
        SDL_Quit();
        return 1;
    }

    kr_ctx *c = &ctx;
    c->r[15] = 0x8D000000u;          /* the same entry state as the headless runner */
    c->vbr = 0x8C00F400u;
    c->sr = KR_SR_MD | KR_SR_BL | KR_SR_IMASK;
    kr_set_fpscr(c, 0x00040001u);
    c->pr = 0xDEADBEEFu;
    kr_bios_install(c);
    if (!disc) fprintf(stderr, "katana-recomp: no disc given (--disc or KR_DISC)\n");
    if (disc && (!kr_disc_open(disc) || kr_disc_read(45000u, 16u, kr_ram + 0x8000u) != 16u)) {
        fprintf(stderr, "katana-recomp: could not open the disc or read IP.BIN\n");
        SDL_Quit();
        return 1;
    }
    kr_host_attach(&host);
    open_audio();
    second_start = SDL_GetTicksNS();
    kr_call(c, base);
    fprintf(stderr, "katana-recomp: entry point returned\n");
    finish(0);
    return 0;
}
