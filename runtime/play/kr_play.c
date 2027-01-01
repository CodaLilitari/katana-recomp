/* Play: a window with live frames, keyboard, mouse and gamepad input, paced to real time.
 *
 *     kr_play [DISC] [--bindings FILE] [--scale N] [--fullscreen]
 *     kr_play 1ST_READ.BIN --disc DISC [options]
 *
 * DISC is a CHD or GDI image, or a folder written by tools/dcdisc.py tracks. Without a boot
 * executable the program is in player mode (below): it takes IP.BIN and the boot file from
 * the disc, after checking the boot file is the one its code was made from, and it can find
 * the disc itself. With one, it runs that executable, as checks do.
 *
 * The recompiled program runs on this thread. The runtime calls back at every vertical
 * blank (read input, show the frame, wait for the next 1/60 s) and at every render
 * request (draw the submitted scene on the GPU). Input reaches the game only through
 * the controller interface, sampled once per vertical blank, so a run is still a pure
 * function of the disc and the per-frame input. Sound is what the runtime's mixer
 * produces on the game's clock, handed to the default playback device.
 *
 *     --cdda DIR             a folder disc's audio tracks, as tools/dcdisc.py audio writes
 *                            them (default: KR_CDDA, then the disc's folder); without them the
 *                            music is silent. An image holds its own.
 *     --ramp MS              level and pan changes on a sounding voice arrive over MS
 *                            milliseconds (0 to 20, default 0: at once, as the game asks)
 *     --hd-audio             enhance low-rate voices and deliver the stereo mix at 48 kHz
 *     --hd-picture           reconstruct the completed picture at the display resolution
 *     --hd-cinematics        reconstruct movie surfaces at 1080 lines (--4k-cinematics for 2160)
 *     --preload-chd          read a compressed image into memory before play
 *     --preload-textures     keep pack images in video memory from the start
 *     --bindings FILE        which key, mouse button and pad control is which controller
 *                            button, over the built-in ones (docs/input.md; repeatable)
 *     --print-bindings       print the bindings in force, in a bindings file's form, and stop
 *     --memory FOLDER        memory units, kept in FOLDER (made if missing): A1.bin in socket 1
 *                            of port A, made if missing, and any of A2.bin to D2.bin there
 *                            (docs/maple.md#memory-units); without it the game finds none
 *     --textures FOLDER      a texture pack: PNG images, in FOLDER or below it, drawn in place
 *                            of the textures their names give (docs/play.md#texture-packs)
 *     --wait-for-textures    read a pack's image when its texture is first drawn, and wait for
 *                            it, as checks need; without it images are read in the background,
 *                            those drawn first and then the rest of the pack while there is room,
 *                            and a texture is drawn as it was until its image is in
 *     --dump-textures FOLDER write each texture the game draws to FOLDER (made if missing) as a
 *                            PNG named for a pack, once; a texture already there is left alone.
 *                            FOLDER/textures.tsv lists how each is drawn, added to on each run
 *
 * Options for tests and measurements:
 *     --no-vsync             do not wait for the display when showing a frame
 *     --mute                 no sound
 *     --unthrottled          run as fast as the host allows
 *     --frames N             stop after N vertical blanks
 *     --shot N=FILE.ppm      save the frame drawn for render request N (repeatable)
 *     --probe X,Y            with --shot: list the polygons covering that pixel
 *     --load-address ADDR    where the boot executable goes (default 0x8C010000)
 *     --rollback-check N     go back N frames after every frame and play them again, as online
 *                            play does over a bad line: that it comes out the same every time,
 *                            and how long it takes here (docs/online.md#is-this-pc-quick-enough)
 * KR_MAPLE_SCRIPT (docs/maple.md) still applies and is combined with live input.
 * The bindings say how many controllers the game is given (players) and which port the
 * keyboard and each gamepad drive.
 * KR_LOG_INPUT prints each controller the game is given whenever it changes, and how strongly
 * gamepads shake. KR_PLAY_INPUT stages key presses, mouse movement and gamepads at given frames
 * (docs/input.md). KR_PLAY_WAITING does so on the page that is there until everybody has come, at
 * given times (docs/online.md#waiting), and KR_ROUTER_AT names a router for tests.
 * KR_LOG_SOUND adds a line a second about the queue to the sound device (docs/play.md).
 * KR_TEXTURE_READ_DELAY=MS makes each background read of a pack image start MS milliseconds
 * late, for tests of a texture drawn before its image is in.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>          /* main() through SDL: on Windows its arguments come as UTF-8 */

#include "kr/kr.h"
#include "kr/kr_backup.h"
#include "kr/kr_disc.h"
#include "kr/kr_files.h"
#include "kr/kr_maple.h"
#include "kr/kr_mixer.h"
#include "kr/kr_overlay.h"
#include "kr/kr_state.h"
#ifdef KR_TRANSLATES
#include "kr_translate.h"
#endif
#include "kr_file.h"
#include "kr_gl.h"
#include "kr_input.h"
#include "kr_net.h"
#include "kr_pace.h"
#include "kr_host.h"
#include "kr_texpack.h"
#include "kr_waiting.h"
#include "kr_way_in.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#include <wchar.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

int kr_overlay_has_callbacks(void);
int kr_overlay_is_modal(void);
int kr_overlay_dispatch_event(const kr_overlay_event *ev);
void kr_overlay_run_draw(void);

void kr_runtime_init(void);
void kr_bios_install(kr_ctx *c);

#define MAX_SHOTS 32

static kr_ctx ctx;
static SDL_Window *window;
static SDL_GLContext context;
static int unthrottled, fullscreen, vsync = 1, mute;
static unsigned ramp_frames;
static int hd_audio;
static int preload_chd;
static int hd_picture, save_present, linear_light;
static unsigned sharpness, surface_filter;
static unsigned cinema_lines;
static const char *ramp_ms, *cd_path;
static SDL_AudioStream *audio;
static struct { unsigned starts, drops; int least, most; float slowest, fastest; } audio_stats =
    {0, 0, 1 << 30, 0, 1.0f, 1.0f};
static uint64_t frame, frame_limit, requests, presented_requests;
static uint64_t second_start, second_frames, second_requests;   /* host nanoseconds */
static kr_pace pace;                         /* holds the run to 60 frames a second */
static int with_display = -1;                /* pictures wait for the display's own beat, too: nothing tears */
static int fast_forward;                     /* somebody holds it (Tab) */
static int sound_settling;                   /* a state was loaded in this frame (loaded, below) */
static uint64_t input_at, input_age_ns;      /* when the controls were read, and how long before the game had them, in all */
static uint64_t last_fps, last_rendered;
static int save_wanted, load_wanted;        /* F5 and F9: done at the next safe point */
static kr_net *net;                          /* playing online (docs/online.md) */
static int classic_mode;                     /* --classic or KR_CLASSIC_MODE=1 */
static int no_port;                          /* --no-port */
static int modal_text_active;                /* SDL_StartTextInput active for modal overlay */
static char saved_exe[2048];                 /* argv[0] for clean online relaunch */
static char saved_disc[2048];                /* active disc path */
static char saved_boot[2048];                /* active boot path (non-player mode) */
static char saved_bindings[2048];            /* active bindings path */
static char saved_textures[2048];            /* active texture pack path */
static unsigned saved_scale = 2, saved_msaa;
static const char *aspect;                   /* --aspect: the shape of the picture. NULL is the console's own */
static int follows_window;                   /* --aspect window: that of the window, whatever that is */
static int from_menu;                        /* --from-menu: the game went online by itself, so whoever leaves goes back into it */
static int online_relaunch_pending;
static kr_online_launch_req online_relaunch_req;
static kr_online_launch_req last_online_req;    /* how the player went online last, handed on from one start to the next. mode 0: never */
static int leave_online_pending;

/* ---- rollback (docs/online.md#rollback) ------------------------------------------------------------
 * With --rollback N a frame waits for no one: a reading of the others that is not in yet is
 * guessed (each player goes on doing what they last did), at most N frames ahead of what is in
 * from everyone, and a rewind checkpoint is taken at every safe point (kr_state.h). When a
 * reading comes in that is not what was guessed, the machine goes back to the checkpoint before
 * that frame and plays the frames since again at once, unseen: nothing drawn but what the game
 * itself can see, no sound handed over, the readings from what is known. A frame is final once
 * every reading for it is in and it was played with them: only then does its fingerprint go to
 * the host, its line to KR_STATE_HASHES and its picture to --shot. */
#define USED 512u                                /* frames whose readings are kept: more than any window, and than a load takes */
static unsigned rollback;                        /* N; 0 plays in lockstep */
static unsigned rollback_check;                  /* --rollback-check N: the same work with nobody else there */
static uint64_t check_from, checks;              /* the first frame it may go back to; fingerprints compared */
static uint64_t head;                            /* the newest frame played */
static int again;                                /* playing frames again, unseen, up to head */
static kr_net_pad used[USED][KR_NET_PORTS];      /* the readings each frame was played with */
static uint64_t compared[KR_NET_PORTS];          /* frames whose readings were compared with what came in */
static uint64_t final_frames;                    /* frames final and handed on */
typedef struct { uint64_t safe_point, cycles, game, host; } frame_print;    /* a frame's fingerprints, until final */
static frame_print tentative[USED];
static int corrected;                            /* it has gone back for this picture already */
static struct {
    uint64_t rollbacks, frames_again, waits, checkpoints, checkpoint_ns, rewind_ns;
    uint64_t at_once, longest;                   /* frames played again for this picture, and for any one at most */
    uint64_t again_since, again_ns, stall_ns;    /* catching up: when it began, in all, and the longest */
} rollback_stats;
static int log_time;                             /* KR_LOG_TIME: the line and how far ahead, every second */
static int log_shown;                            /* KR_LOG_SHOWN: which render's picture is in the window, every frame */
static uint64_t slow_ns;                         /* KR_PLAY_SLOW: what every frame takes longer, played again or not */
static const kr_net_pad neutral_pad = {0, 0x80u, 0x80u, 0, 0};
static struct {
    uint64_t request;
    const char *path;
    uint8_t *rgb;                           /* with --rollback: drawn, kept until its frame is final */
    unsigned width, height, done, presented;
    uint64_t at;                            /* that frame */
} shots[MAX_SHOTS];
static unsigned shot_count, shots_done, manual_shots;
static int probe_x = -1, probe_y = -1;

/* ---- player mode (docs/play.md#player-mode) ------------------------------------------------------------
 * Started without a boot executable, the program is a game to play. It finds the disc: named on the
 * command line (as when an image is dropped on the program), else the one in disc.txt beside the
 * program, chosen before, else the only .chd or .gdi image in the program's folder or the disc folder
 * there, else one picked in a file dialog, then kept in disc.txt. It takes IP.BIN and the boot file
 * from the disc, and plays only if the boot file is the one this build was made from. options.txt
 * beside the program gives options before the command line's, its paths relative to that folder; the
 * log goes to last-run.log there; and what stops the program is shown in a message box as well. */
extern const char kr_play_name[], kr_play_disc[];   /* written by tools/play.py */
static int player_mode, agent_stdio;
static char home[2048];                  /* the program's folder, ending in a separator */
static uint8_t *boot_image;              /* the boot file, from the disc */
static uint32_t boot_size;

/* Say what stops the program: in the log, and in a box when nobody may be reading the log. */
static void show_box(const char *text) {
    if (player_mode && !agent_stdio && !getenv("KR_PLAY_NO_BOXES"))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kr_play_name, text, window);
}
static void tell(const char *format, ...) {
    char text[1600];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    fprintf(stderr, "katana-recomp: %s\n", text);
    show_box(text);
}

/* Options that take a value, for finding the arguments that are not options; and those whose
 * value is a path, which options.txt gives relative to the program's folder. */
static int takes_value(const char *a) {
    static const char *const all[] = {"--bindings", "--disc", "--memory", "--textures", "--dump-textures",
        "--cdda", "--ramp", "--scale", "--msaa", "--surface-filter", "--sharpen", "--aspect", "--frames", "--load-address", "--states", "--host", "--join",
        "--relay", "--room", "--last-online", "--online-players", "--input-delay", "--rollback", "--rollback-check", "--load-state",
        "--save-state", "--probe", "--shot", "--present-shot"};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        if (!strcmp(a, all[i])) return 1;
    return 0;
}

static int takes_path(const char *a) {
    static const char *const all[] = {"--bindings", "--disc", "--memory", "--textures", "--dump-textures",
        "--cdda", "--states", "--load-state"};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        if (!strcmp(a, all[i])) return 1;
    return 0;
}

static int exists(const char *path, SDL_PathType type) {
    SDL_PathInfo info;
    return SDL_GetPathInfo(path, &info) && info.type == type;
}

/* A disc rather than a boot executable: an image, or a folder of tracks. */
static int is_disc(const char *path) {
    size_t n = strlen(path);
    return (n > 4 && (!SDL_strcasecmp(path + n - 4, ".chd") || !SDL_strcasecmp(path + n - 4, ".gdi"))) ||
           exists(path, SDL_PATHTYPE_DIRECTORY);
}

static int is_relative(const char *p) {
    return !(p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':'));
}

/* options.txt: options as on the command line, any number to a line. A # starts a note that runs
 * to the end of its line; quotes keep spaces in a value. */
#define MAX_FILE_OPTIONS 256
static char *file_options[MAX_FILE_OPTIONS];
static int file_option_count;

static void read_options(void) {
    char *path = NULL, *text;
    if (SDL_asprintf(&path, "%soptions.txt", home) < 0) return;
    text = SDL_LoadFile(path, NULL);
    if (!text) {
        SDL_free(path);
        return;
    }
    fprintf(stderr, "katana-recomp: options from %s\n", path);
    SDL_free(path);
    int path_next = 0;
    for (char *s = text; *s && file_option_count < MAX_FILE_OPTIONS; ) {
        if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') { s++; continue; }
        if (*s == '#') {
            while (*s && *s != '\n') s++;
            continue;
        }
        char token[1024];
        size_t n = 0;
        for (int quoted = 0; *s && (quoted || !(*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')); s++) {
            if (*s == '"') quoted = !quoted;
            else if (n + 1 < sizeof token) token[n++] = *s;
        }
        token[n] = 0;
        char *option = NULL;
        if (path_next && is_relative(token)) SDL_asprintf(&option, "%s%s", home, token);
        else option = SDL_strdup(token);
        if (!option) break;
        file_options[file_option_count++] = option;
        path_next = takes_path(token);
    }
    SDL_free(text);
}

/* The file dialog's answer, which may come on another thread. */
static struct { SDL_AtomicInt done; int failed; char path[2048]; } picked;

static void SDLCALL on_picked(void *user, const char *const *files, int filter) {
    (void)user;
    (void)filter;
    picked.failed = !files;
    if (files && files[0]) SDL_strlcpy(picked.path, files[0], sizeof picked.path);
    SDL_SetAtomicInt(&picked.done, 1);
}

/* The only .chd or .gdi image in a folder, or how many there are. */
static int images_in(const char *dir, char *found, size_t size) {
    static const char *const patterns[] = {"*.chd", "*.gdi"};
    int total = 0;
    for (int p = 0; p < 2; p++) {
        int count = 0;
        char **items = SDL_GlobDirectory(dir, patterns[p], SDL_GLOB_CASEINSENSITIVE, &count);
        if (!items) continue;
        if (count == 1 && !total) SDL_snprintf(found, size, "%s%s", dir, items[0]);
        total += count;
        SDL_free(items);
    }
    return total;
}

/* Where the disc is, in player mode (above). Empty if there is none. */
static void find_disc(char *disc, size_t size) {
    char path[2400];
    disc[0] = 0;
    SDL_snprintf(path, sizeof path, "%sdisc.txt", home);
    char *kept = SDL_LoadFile(path, NULL);
    if (kept) {
        char *end = kept + strlen(kept);
        while (end > kept && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) *--end = 0;
        if (*kept && (exists(kept, SDL_PATHTYPE_FILE) || exists(kept, SDL_PATHTYPE_DIRECTORY))) {
            SDL_strlcpy(disc, kept, size);
            SDL_free(kept);
            return;
        }
        fprintf(stderr, "katana-recomp: the disc chosen before, %s, is not there any more\n", kept);
        SDL_free(kept);
    }
    char beside[2400];
    SDL_snprintf(beside, sizeof beside, "%sdisc%c", home, home[strlen(home) - 1]);
    char one[2400] = "", other[2400] = "";
    int here = images_in(home, one, sizeof one), there = images_in(beside, other, sizeof other);
    if (here + there == 1) {
        SDL_strlcpy(disc, here ? one : other, size);
        return;
    }
    static const SDL_DialogFileFilter filters[] = {{"Dreamcast disc images (CHD, GDI)", "chd;gdi"}};
    SDL_SetAtomicInt(&picked.done, 0);
    picked.failed = 1;
    if (!getenv("KR_PLAY_NO_BOXES")) {                  /* checks: no dialog to wait on */
        SDL_ShowOpenFileDialog(on_picked, NULL, NULL, filters, 1, home, false);
        while (!SDL_GetAtomicInt(&picked.done)) {
            SDL_PumpEvents();
            SDL_Delay(20);
        }
    }
    if (picked.failed) {
        tell("Where is the disc? Put your image of %s (a .chd file, or a .gdi file with its tracks) in "
             "the disc folder beside %s, or drop it on the program.", kr_play_disc, kr_play_name);
        return;
    }
    if (!picked.path[0]) return;                         /* the dialog was closed */
    SDL_strlcpy(disc, picked.path, size);
    if (!SDL_SaveFile(path, disc, strlen(disc)))
        fprintf(stderr, "katana-recomp: cannot keep the disc's place in %s: %s\n", path, SDL_GetError());
}

static void text_field(char *out, const uint8_t *at, size_t n) {
    size_t len = 0;
    for (size_t i = 0; i < n && at[i] >= 0x20 && at[i] < 0x7F; i++) out[len++] = (char)at[i];
    while (len && out[len - 1] == ' ') len--;
    out[len] = 0;
}

/* IP.BIN and the boot file it names, from the open disc; 1 if the boot file is the one this
 * build was made from. */
static int read_boot_file(const char *disc) {
    static uint8_t ip[16 * 2048];
    if (kr_disc_read(45000u, 16u, ip) != 16u || memcmp(ip, "SEGA SEGAKATANA ", 16)) {
        tell("%s is not a Dreamcast disc. %s plays %s.", disc, kr_play_name, kr_play_disc);
        return 0;
    }
    char name[17], product[11], version[7], title[129];
    text_field(name, ip + 0x60, 16);
    text_field(product, ip + 0x40, 10);
    text_field(version, ip + 0x4A, 6);
    text_field(title, ip + 0x80, 128);
    uint32_t lba, size;
    if (!name[0] || !kr_disc_find(name, &lba, &size) || size != kr_boot_bytes) {
        tell("This disc is %s (%s %s), not %s, which %s plays.", title, product, version, kr_play_disc,
             kr_play_name);
        return 0;
    }
    uint32_t sectors = (size + 2047u) / 2048u;
    boot_image = malloc((size_t)sectors * 2048u);
    if (!boot_image || kr_disc_read(lba, sectors, boot_image) != sectors) {
        tell("The disc's %s cannot be read: the image may be damaged.", name);
        return 0;
    }
    uint8_t digest[32];
    kr_sha256(boot_image, size, digest);
    if (memcmp(digest, kr_boot_sha256, sizeof digest)) {
        tell("This disc is %s (%s %s), but not the release %s is made for: %s. Its %s is not the same.",
             title, product, version, kr_play_name, kr_play_disc, name);
        return 0;
    }
    boot_size = size;
    fprintf(stderr, "katana-recomp: %s (%s %s), %s checked: the one this build was made from\n",
            title, product, version, name);
    return 1;
}

/* ---- texture packs ------------------------------------------------------------------------------------ */

#define PACK_IMAGE_MAX 8192u        /* a side; larger images are refused */
#define MAX_READERS 2

static const char *texture_pack, *texture_dumps;
static int wait_for_textures;               /* read an image when it is first drawn, and wait for it */
static int preload_textures;
static unsigned *resident;                  /* immutable GL names in the pack index's order */
static size_t resident_count;
static kr_texpack_index pack;
static kr_texpack_cache pack_images = {.budget = (size_t)512 << 20};
static size_t pack_uploaded;                /* replacement texels moved to the GPU since the last blank */
static struct { uint64_t reads, unreadable, read_ns, ahead, dumped, unwritten; } pack_stats;
static struct { uint64_t *digests; size_t count, capacity; } dumps;    /* an open-addressing set */
static kr_texpack_uses uses;                /* how each texture is drawn: FOLDER/textures.tsv */
static int uses_changed;

/* A pack image as ARGB8888 texels (malloc'd), or NULL if it cannot be used. Any thread. */
static uint32_t *read_image(const char *path, unsigned *width, unsigned *height) {
    SDL_Surface *read = SDL_LoadPNG(path);
    SDL_Surface *argb = read ? SDL_ConvertSurface(read, SDL_PIXELFORMAT_ARGB8888) : NULL;
    uint32_t *texels = NULL;
    *width = *height = 0;
    if (argb && argb->w > 0 && argb->h > 0 && (unsigned)argb->w <= PACK_IMAGE_MAX &&
        (unsigned)argb->h <= PACK_IMAGE_MAX && (texels = malloc((size_t)argb->w * (size_t)argb->h * 4u))) {
        *width = (unsigned)argb->w;
        *height = (unsigned)argb->h;
        for (unsigned y = 0; y < *height; y++)
            memcpy(texels + (size_t)y * *width, (const uint8_t *)argb->pixels + (size_t)y * (size_t)argb->pitch,
                   (size_t)*width * 4u);
    } else {
        fprintf(stderr, "katana-recomp: texture pack: cannot use %s: %s\n", path,
                argb ? "empty, too large (8192 a side at most) or out of memory" : SDL_GetError());
    }
    SDL_DestroySurface(argb);
    SDL_DestroySurface(read);
    if (texels) kr_texpack_filter(path, *width, *height, texels);
    return texels;
}

/* Images are read on threads of their own, so that a texture's first frame never waits for
 * one: those the game draws first, then the rest of the pack, in the order of the index,
 * while the images held stay under nine tenths of the cache's budget. The cache itself
 * belongs to this (the game's) thread: what the readers finish waits in `done` until the next
 * call here or vertical blank takes it in. Per index entry, `state` says: 0 not read, 1 asked
 * for or being read or done, 2 taken in (or could not be read); the cache may have let it go
 * since, and then it is asked for again. */
static struct {
    SDL_Mutex *lock;
    SDL_Condition *work;
    SDL_Thread *threads[MAX_READERS];
    unsigned count;
    int quit;
    uint8_t *state;
    uint64_t *wanted;                       /* digests asked for, first first */
    size_t wanted_head, wanted_count, wanted_capacity;
    size_t ahead;                           /* the next entry to read ahead */
    struct { uint64_t digest; unsigned width, height; uint32_t *argb; int ahead; } *done;
    size_t done_count, done_capacity, done_bytes, held_bytes;
    uint64_t reads, unreadable, read_ns, read_ahead;
    unsigned delay_ms;                      /* KR_TEXTURE_READ_DELAY */
} readers;

static int SDLCALL reader(void *unused) {
    (void)unused;
    SDL_LockMutex(readers.lock);
    while (!readers.quit) {
        size_t at = pack.count;
        int ahead = 0;
        while (readers.wanted_head < readers.wanted_count && at == pack.count) {
            at = kr_texpack_position(&pack, readers.wanted[readers.wanted_head++]);
        }
        if (readers.wanted_head == readers.wanted_count) readers.wanted_head = readers.wanted_count = 0;
        if (at == pack.count && readers.done_bytes + readers.held_bytes < pack_images.budget / 10u * 9u) {
            while (readers.ahead < pack.count &&
                   (readers.state[readers.ahead] || (resident && resident[readers.ahead]))) readers.ahead++;
            if (readers.ahead < pack.count) {
                at = readers.ahead++;
                readers.state[at] = 1;
                ahead = 1;
            }
        }
        if (at == pack.count) {
            SDL_WaitCondition(readers.work, readers.lock);
            continue;
        }
        SDL_UnlockMutex(readers.lock);
        if (readers.delay_ms) SDL_Delay(readers.delay_ms);
        uint64_t start = SDL_GetTicksNS();
        unsigned w, h;
        uint32_t *texels = read_image(pack.entries[at].path, &w, &h);
        uint64_t took = SDL_GetTicksNS() - start;
        SDL_LockMutex(readers.lock);
        if (readers.done_count == readers.done_capacity) {
            size_t capacity = readers.done_capacity ? 2u * readers.done_capacity : 64u;
            void *grown = realloc(readers.done, capacity * sizeof *readers.done);
            if (!grown) {                       /* no memory: dropped, and asked for again when drawn */
                free(texels);
                readers.state[at] = 2;
                continue;
            }
            readers.done = grown;
            readers.done_capacity = capacity;
        }
        readers.done[readers.done_count].digest = pack.entries[at].digest;
        readers.done[readers.done_count].width = w;
        readers.done[readers.done_count].height = h;
        readers.done[readers.done_count].argb = texels;
        readers.done[readers.done_count++].ahead = ahead;
        readers.done_bytes += texels ? (size_t)w * h * 4u : 0;
        readers.reads++;
        readers.unreadable += !texels;
        readers.read_ns += took;
        readers.read_ahead += (uint64_t)ahead;
    }
    SDL_UnlockMutex(readers.lock);
    return 0;
}

/* Take in what the readers finished. Called with the lock held. */
static void take_in(void) {
    for (size_t i = 0; i < readers.done_count; i++) {
        size_t at = kr_texpack_position(&pack, readers.done[i].digest);
        if (at < pack.count) readers.state[at] = 2;
        kr_texpack_keep(&pack_images, readers.done[i].digest, readers.done[i].width, readers.done[i].height,
                        readers.done[i].argb);       /* a failure too: tried once */
    }
    readers.done_count = 0;
    readers.done_bytes = 0;
    readers.held_bytes = pack_images.bytes;
    if (readers.ahead < pack.count) SDL_BroadcastCondition(readers.work);  /* there may be room again */
}

static void readers_take_in(void) {
    if (!readers.count) return;
    SDL_LockMutex(readers.lock);
    take_in();
    SDL_UnlockMutex(readers.lock);
}

/* Two readers can overlap PNG decoding and I/O. Leave time for the game and audio. */
static void start_readers(void) {
    int cores = SDL_GetNumLogicalCPUCores();
    unsigned n = cores > 2 ? (unsigned)(cores - 2) : 1u;
    if (n > MAX_READERS) n = MAX_READERS;
    readers.lock = SDL_CreateMutex();
    readers.work = SDL_CreateCondition();
    readers.state = calloc(pack.count ? pack.count : 1u, 1);
    const char *delay = getenv("KR_TEXTURE_READ_DELAY");
    readers.delay_ms = delay ? (unsigned)strtoul(delay, NULL, 10) : 0u;
    if (!readers.lock || !readers.work || !readers.state) return;      /* then images are read when drawn */
    for (unsigned i = 0; i < n; i++) {
        readers.threads[readers.count] = SDL_CreateThread(reader, "texture pack", NULL);
        if (readers.threads[readers.count]) readers.count++;
    }
}

static void stop_readers(void) {
    if (!readers.count) return;
    SDL_LockMutex(readers.lock);
    readers.quit = 1;
    SDL_BroadcastCondition(readers.work);
    SDL_UnlockMutex(readers.lock);
    for (unsigned i = 0; i < readers.count; i++) SDL_WaitThread(readers.threads[i], NULL);
    readers_take_in();
    pack_stats.reads += readers.reads;
    pack_stats.unreadable += readers.unreadable;
    pack_stats.read_ns += readers.read_ns;
    pack_stats.ahead += readers.read_ahead;
    readers.count = 0;
}

static const uint32_t *pack_replace(void *context, uint64_t digest, unsigned *width, unsigned *height, int *later) {
    (void)context;
    const kr_texpack_image *image;
    if (readers.count) {
        SDL_LockMutex(readers.lock);
        take_in();
        image = kr_texpack_cached(&pack_images, digest);
        size_t at = image ? pack.count : kr_texpack_position(&pack, digest);
        if (at < pack.count) {
            if (readers.state[at] != 1) {           /* not read yet, or let go since: ask for it */
                if (readers.wanted_count == readers.wanted_capacity) {
                    size_t capacity = readers.wanted_capacity ? 2u * readers.wanted_capacity : 256u;
                    uint64_t *grown = realloc(readers.wanted, capacity * sizeof *grown);
                    if (grown) {
                        readers.wanted = grown;
                        readers.wanted_capacity = capacity;
                    }
                }
                if (readers.wanted_count < readers.wanted_capacity) {
                    readers.wanted[readers.wanted_count++] = digest;
                    readers.state[at] = 1;
                    SDL_SignalCondition(readers.work);
                }
            }
            *later = readers.state[at] == 1;
        }
        SDL_UnlockMutex(readers.lock);
        if (!image) return NULL;
    } else {
        image = kr_texpack_cached(&pack_images, digest);
        if (!image) {
            const char *path = kr_texpack_find(&pack, digest);
            if (!path) return NULL;
            uint64_t start = SDL_GetTicksNS();
            unsigned w, h;
            uint32_t *texels = read_image(path, &w, &h);
            pack_stats.reads++;
            pack_stats.unreadable += !texels;
            pack_stats.read_ns += SDL_GetTicksNS() - start;
            image = kr_texpack_keep(&pack_images, digest, w, h, texels);   /* a failure too: tried once */
            if (!image) return NULL;
        }
    }
    if (!image->argb) return NULL;
    /* Newly visible scenery can need dozens of images at once. Reuse
     * the regular pending-image path and keep drawing the original in
     * the meantime. Synchronous capture must still see every image. */
    if (readers.count && !kr_texpack_upload_room(&pack_uploaded, image->width, image->height)) {
        *later = 1;
        return NULL;
    }
    *width = image->width;
    *height = image->height;
    return image->argb;
}

/* Has this digest been written this run? Records it if not. */
static int dumped_before(uint64_t digest) {
    if (2u * (dumps.count + 1u) > dumps.capacity) {
        size_t capacity = dumps.capacity ? 2u * dumps.capacity : 1024u;
        uint64_t *digests = calloc(capacity, sizeof *digests);
        if (!digests) return 1;                     /* out of memory: write nothing more */
        for (size_t i = 0; i < dumps.capacity; i++) {
            uint64_t d = dumps.digests[i];
            if (!d) continue;
            size_t at = (size_t)(d * UINT64_C(0x9E3779B97F4A7C15) >> 20) & (capacity - 1u);
            while (digests[at]) at = (at + 1u) & (capacity - 1u);
            digests[at] = d;
        }
        free(dumps.digests);
        dumps.digests = digests;
        dumps.capacity = capacity;
    }
    uint64_t key = digest ? digest : 1u;            /* zero marks an empty place */
    size_t at = (size_t)(key * UINT64_C(0x9E3779B97F4A7C15) >> 20) & (dumps.capacity - 1u);
    for (; dumps.digests[at]; at = (at + 1u) & (dumps.capacity - 1u))
        if (dumps.digests[at] == key) return 1;
    dumps.digests[at] = key;
    dumps.count++;
    return 0;
}

static void pack_dump(void *context, uint64_t digest, unsigned width, unsigned height, const uint32_t *argb) {
    (void)context;
    if (dumped_before(digest)) return;
    char name[KR_TEXPACK_NAME_MAX], path[4096];
    kr_texpack_name(name, width, height, digest);
    int n = snprintf(path, sizeof path, "%s/%s", texture_dumps, name);
    SDL_PathInfo info;
    if (n < 0 || (size_t)n >= sizeof path || SDL_GetPathInfo(path, &info)) return;    /* there already */
    SDL_Surface *image = SDL_CreateSurfaceFrom((int)width, (int)height, SDL_PIXELFORMAT_ARGB8888, (void *)argb,
                                               (int)(width * 4u));
    if (image && SDL_SavePNG(image, path)) {
        pack_stats.dumped++;
    } else {
        if (!pack_stats.unwritten)
            fprintf(stderr, "katana-recomp: cannot write the texture %s: %s\n", path, SDL_GetError());
        pack_stats.unwritten++;
    }
    SDL_DestroySurface(image);
}

static void pack_use(void *context, const kr_texpack_use *use) {
    (void)context;
    int r = kr_texpack_note(&uses, use);
    if (r > 0) uses_changed = 1;
    else if (r < 0 && uses_changed >= 0) {
        fprintf(stderr, "katana-recomp: out of memory for the list of textures; it is not written\n");
        uses_changed = -1;
    }
}

/* The dump folder's list of how textures are drawn: read what earlier runs wrote, so that
 * this run adds to it. */
static void read_uses(void) {
    char path[4096];
    int n = snprintf(path, sizeof path, "%s/textures.tsv", texture_dumps);
    if (n < 0 || (size_t)n >= sizeof path) return;
    size_t size = 0;
    char *text = SDL_LoadFile(path, &size);
    if (!text) return;                              /* none yet */
    unsigned bad = 0;
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        kr_texpack_use use;
        if (kr_texpack_use_parse(line, &use)) {
            if (kr_texpack_note(&uses, &use) < 0) break;
        } else if (strncmp(line, KR_TEXPACK_LIST_HEADER, strlen(KR_TEXPACK_LIST_HEADER)) && *line != '#' &&
                   *line != '\n' && *line != '\r') {
            bad++;
        }
        line = next ? next + 1 : NULL;
    }
    SDL_free(text);
    if (bad) {
        fprintf(stderr, "katana-recomp: %s: %u lines are not a texture's; they are dropped from it\n", path, bad);
        uses_changed = 1;
    }
}

/* A new file takes the place of the one before. On Windows nobody can replace a file while a program without the right
 * manners looks into it, a virus scanner for one: that gets a second to end. If it fails, SDL_GetError() has the reason. */
static int put_in_place(const char *fresh, const char *path) {
    for (int tries = 0; tries < 21; tries++) {
        if (tries) SDL_Delay(50);
        if (SDL_RenamePath(fresh, path)) return 1;
    }
    return 0;
}

/* Write the list, all of it, in place of the one before. */
static void write_uses(void) {
    if (uses_changed <= 0) return;
    char path[4096], temporary[4096];
    int n = snprintf(path, sizeof path, "%s/textures.tsv", texture_dumps);
    int m = snprintf(temporary, sizeof temporary, "%s/textures.tsv.new", texture_dumps);
    if (n < 0 || (size_t)n >= sizeof path || m < 0 || (size_t)m >= sizeof temporary) return;
    size_t count = 0;
    kr_texpack_use *all = kr_texpack_noted_all(&uses, &count);
    SDL_IOStream *out = all ? SDL_IOFromFile(temporary, "wb") : NULL;
    int ok = out != NULL;
    if (ok)
        ok = SDL_IOprintf(out, "# How the game draws each texture: written by kr_play --dump-textures "
                               "(docs/play.md#texture-packs)\n" KR_TEXPACK_LIST_HEADER "\n") > 0;
    for (size_t i = 0; ok && i < count; i++) {
        char line[KR_TEXPACK_LINE_MAX];
        size_t length = kr_texpack_use_line(line, sizeof line, &all[i]);
        ok = length && SDL_IOprintf(out, "%s\n", line) > 0;
    }
    if (out && !SDL_CloseIO(out)) ok = 0;
    free(all);
    if (!ok || !put_in_place(temporary, path))
        fprintf(stderr, "katana-recomp: cannot write %s: %s\n", path, SDL_GetError());
}

/* Index the pack's images, in its folder and below. */
static int open_pack(void) {
    int count = 0;
    char **items = SDL_GlobDirectory(texture_pack, NULL, 0, &count);
    if (!items) {
        fprintf(stderr, "katana-recomp: cannot read the texture pack %s: %s\n", texture_pack, SDL_GetError());
        return 0;
    }
    for (int i = 0; i < count; i++) {
        char path[4096];
        int n = snprintf(path, sizeof path, "%s/%s", texture_pack, items[i]);
        if (n > 0 && (size_t)n < sizeof path && kr_texpack_add(&pack, path) < 0) {
            fprintf(stderr, "katana-recomp: out of memory for the texture pack\n");
            SDL_free(items);
            return 0;
        }
    }
    SDL_free(items);
    kr_texpack_sort(&pack);
    fprintf(stderr, "katana-recomp: texture pack %s: %llu images", texture_pack, (unsigned long long)pack.count);
    if (pack.duplicates)
        fprintf(stderr, " (%llu more share a texture with one of them and are not used)",
                (unsigned long long)pack.duplicates);
    fprintf(stderr, "\n");
    return 1;
}

static unsigned pack_resident(void *user, uint64_t digest) {
    (void)user;
    size_t at = kr_texpack_position(&pack, digest);
    return at < pack.count ? resident[at] : 0;
}

/* The GL context owns these images until it closes. No second full pack
 * in system RAM. Anything left over can still take the streaming path. */
static int warm_pack(void) {
    const uint64_t budget = UINT64_C(2048) << 20;
    uint64_t bytes = 0, start = SDL_GetTicksNS(), next = start;
    resident = calloc(pack.count, sizeof *resident);
    if (!resident) {
        fprintf(stderr, "katana-recomp: no room for the preload index, streaming textures\n");
        return 1;
    }
    for (size_t i = 0; i < pack.count; i++) {
        uint64_t now = SDL_GetTicksNS();
        if (now >= next) {
            SDL_Event event;
            int skip = 0;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return 0;
                if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) skip = 1;
            }
            if (skip) break;
            char title[256];
            snprintf(title, sizeof title, "%s  |  Loading textures %llu / %llu  |  Esc to skip",
                     kr_play_name, (unsigned long long)i, (unsigned long long)pack.count);
            SDL_SetWindowTitle(window, title);
            int w, h;
            if (SDL_GetWindowSizeInPixels(window, &w, &h)) {
                kr_gl_progress(w, h, (float)i / (float)pack.count);
                SDL_GL_SwapWindow(window);
            }
            next = now + UINT64_C(80000000);
        }
        unsigned w, h;
        uint64_t before = SDL_GetTicksNS();
        uint32_t *texels = read_image(pack.entries[i].path, &w, &h);
        pack_stats.read_ns += SDL_GetTicksNS() - before;
        pack_stats.reads++;
        if (!texels) { pack_stats.unreadable++; continue; }
        size_t size = kr_texpack_mip_bytes(w, h);
        if (size && size <= budget - bytes) resident[i] = kr_gl_preload(texels, w, h);
        free(texels);
        if (!resident[i]) break;
        bytes += size;
        resident_count++;
    }
    kr_gl_finish();
    SDL_SetWindowTitle(window, kr_play_name);
    fprintf(stderr, "katana-recomp: preloaded %llu of %llu textures (%llu MiB with mipmaps) in %llu ms%s\n",
            (unsigned long long)resident_count, (unsigned long long)pack.count, (unsigned long long)(bytes >> 20),
            (unsigned long long)((SDL_GetTicksNS() - start) / 1000000u),
            resident_count == pack.count ? "" : ", remaining images can load during play");
    return 1;
}

/* The drawing asked for, then the context, the window and SDL, in that order. SDL_Quit alone
 * leaves the context to the driver's own end, which can come with drawing still queued: Mesa's
 * llvmpipe then has one thread wait for another that has gone, and the program never ends. */
static void close_window(void) {
    if (window) SDL_HideWindow(window);     /* A router may take a second or two to close a port. Nobody has to look at that. */
    kr_way_in_end();
    stop_readers();     /* also on early exits, before the preload index goes */
    free(resident);
    resident = NULL;
    if (context) {
        kr_gl_finish();
        SDL_GL_DestroyContext(context);
        context = NULL;
    }
    if (window) {
        SDL_DestroyWindow(window);
        window = NULL;
    }
    SDL_Quit();
}

static void finish(int status) {
    const kr_gl_stats *s = kr_gl_statistics();
    fprintf(stderr, "katana-recomp: %llu frames, %llu render requests (%llu drawn, %llu without a scene%s%s), "
            "%llu triangles, %llu batches, %llu texture decodes, %llu dropped, %llu unsupported\n",
            (unsigned long long)frame, (unsigned long long)requests, (unsigned long long)s->frames,
            (unsigned long long)s->failed, s->last_error ? ": " : "", s->last_error ? s->last_error : "",
            (unsigned long long)s->triangles, (unsigned long long)s->batches,
            (unsigned long long)s->texture_decodes, (unsigned long long)s->dropped,
            (unsigned long long)s->unsupported);
    if (s->other_pictures || s->missed_pictures)
        fprintf(stderr, "katana-recomp: %llu pictures drawn for this window alone, %llu left as the game has them\n",
                (unsigned long long)s->other_pictures, (unsigned long long)s->missed_pictures);
    if (surface_filter)
        fprintf(stderr, "katana-recomp: surface filter: %llu original images, %llu batches\n",
                (unsigned long long)s->surface_images, (unsigned long long)s->surface_batches);
    if (cinema_lines)
        fprintf(stderr, "katana-recomp: HD cinematics: %llu movie draws, %llu reconstructions at %u lines\n",
                (unsigned long long)s->cinema_draws, (unsigned long long)s->cinema_frames, cinema_lines);
    if (pace.pictures)
        fprintf(stderr, "katana-recomp: held to 60 frames a second: %llu of %llu frames came more than 4 ms late, %llu "
                "of them by more than half a frame, the latest by %.1f ms, %.0f ms lost in all; the controls read %.1f "
                "ms before the game had them\n", (unsigned long long)pace.late, (unsigned long long)pace.pictures,
                (unsigned long long)pace.very_late, pace.latest / 1e6, pace.lost / 1e6, input_age_ns / 1e6 / (double)frame);
    if (s->frames_read_back || s->frames_not_read_back)
        fprintf(stderr, "katana-recomp: %llu frames the game read back, drawn again on the CPU%s\n",
                (unsigned long long)s->frames_read_back,
                s->frames_not_read_back ? " (and some whose lists were gone: left as they were)" : "");
    if (audio && audio_stats.starts)
        fprintf(stderr, "katana-recomp: sound: started %u times, dropped late sound %u times, "
                "%d to %d ms queued at a frame, played at %.4f to %.4f of its speed\n",
                audio_stats.starts, audio_stats.drops,
                audio_stats.least * 1000 / (int)kr_mixer_output_rate(), audio_stats.most * 1000 / (int)kr_mixer_output_rate(),
                (double)audio_stats.slowest, (double)audio_stats.fastest);
    if (texture_pack) {
        unsigned threads = readers.count;
        stop_readers();
        fprintf(stderr, "katana-recomp: texture pack: %llu textures drawn from it", (unsigned long long)s->texture_replacements);
        if (s->texture_waits)
            fprintf(stderr, " (%llu first drawn as they were, until their image was ready)",
                    (unsigned long long)s->texture_waits);
        fprintf(stderr, ", %llu images read (%llu could not be) in %llu ms", (unsigned long long)pack_stats.reads,
                (unsigned long long)pack_stats.unreadable, (unsigned long long)(pack_stats.read_ns / 1000000u));
        if (resident_count && resident_count == pack.count)
            fprintf(stderr, ", ready before play\n");
        else if (threads)
            fprintf(stderr, " on %u threads, %llu of them before they were drawn\n", threads,
                    (unsigned long long)pack_stats.ahead);
        else
            fprintf(stderr, ", waited for\n");
    }
    if (texture_dumps) {
        write_uses();
        fprintf(stderr, "katana-recomp: %llu textures written to %s%s", (unsigned long long)pack_stats.dumped,
                texture_dumps, pack_stats.unwritten ? " (some could not be)" : "");
        if (s->texture_frame_copies)
            fprintf(stderr, "; %llu copies of a frame the game read back left out",
                    (unsigned long long)s->texture_frame_copies);
        fprintf(stderr, "; %llu in its list\n", (unsigned long long)uses.count);
    }
    if (shots_done < shot_count) {
        fprintf(stderr, "katana-recomp: %u requested frames were never reached\n", shot_count - shots_done);
        if (!status) status = 4;
    }
    if (net && rollback) {
        fprintf(stderr, "katana-recomp: online: %llu rollbacks, %llu frames played again (at most %llu at once), "
                "%llu frames waited for the others, %llu frames held back 3 ms to keep time; the line %u ms there "
                "and back\n", (unsigned long long)rollback_stats.rollbacks,
                (unsigned long long)rollback_stats.frames_again, (unsigned long long)rollback_stats.longest,
                (unsigned long long)rollback_stats.waits, (unsigned long long)pace.held, kr_net_rtt(net));
    }
    if (rollback_check)
        fprintf(stderr, "katana-recomp: rollback check: %llu frames played again after %llu rewinds of %u; the "
                "game was as before all %llu times it was compared\n",
                (unsigned long long)rollback_stats.frames_again, (unsigned long long)rollback_stats.rollbacks,
                rollback_check, (unsigned long long)checks);
    if (((net && rollback) || rollback_check) && rollback_stats.checkpoints)
        fprintf(stderr, "katana-recomp: %s: a checkpoint took %.2f ms on average, a rewind %.2f ms, a frame "
                "played again %.2f ms; the longest stall to catch up was %.1f ms\n",
                rollback_check ? "rollback check" : "online",
                rollback_stats.checkpoint_ns / 1e6 / (double)rollback_stats.checkpoints,
                rollback_stats.rollbacks ? rollback_stats.rewind_ns / 1e6 / (double)rollback_stats.rollbacks : 0.0,
                rollback_stats.frames_again ? rollback_stats.again_ns / 1e6 / (double)rollback_stats.frames_again : 0.0,
                rollback_stats.stall_ns / 1e6);
    if (pace.evened && pace.pictures)
        fprintf(stderr, "katana-recomp: %s: a picture waited %.1f ms on average, to come evenly\n",
                rollback_check ? "rollback check" : "online", pace.evened / 1e6 / (double)pace.pictures);
    if (net) {
        if (kr_net_desync(net)) {
            fprintf(stderr, "katana-recomp: online: the games went out of step at frame %llu\n",
                    (unsigned long long)kr_net_desync(net));
            if (!status) status = 5;
        }
        kr_net_close(net);
    }
    close_window();
    exit(status);
}

static int write_ppm(const char *path, const uint8_t *rgb, unsigned w, unsigned h) {
    FILE *f = kr_open_utf8(path, "wb");
    int ok = f && fprintf(f, "P6\n%u %u\n255\n", w, h) > 0 && fwrite(rgb, 3, (size_t)w * h, f) == (size_t)w * h;
    if (f && fclose(f)) ok = 0;
    if (!ok) perror(path);
    return ok;
}

static int save_ppm(const char *path, int shown) {
    unsigned w, h;
    kr_gl_size(&w, &h);
    uint8_t *rgb = malloc((size_t)w * h * 3u);
    if (!rgb || !kr_gl_read_rgb(rgb, shown)) { free(rgb); return 0; }
    int ok = write_ppm(path, rgb, w, h);
    free(rgb);
    return ok;
}

/* The window back buffer after scaling and overlays. The older --shot
 * still reads an internal render request, even during a rollback. */
static int save_presented(const char *path, int width, int height) {
    if (width <= 0 || height <= 0 || (unsigned)width > SIZE_MAX / 4u / (unsigned)height) return 0;
    unsigned w = (unsigned)width, h = (unsigned)height;
    uint8_t *rgb = malloc((size_t)w * h * 3u);
    int ok = rgb && kr_gl_read_presented(rgb, w, h) && write_ppm(path, rgb, w, h);
    free(rgb);
    return ok;
}

/* ---- input -------------------------------------------------------------------------------------------- */

/* kr_input.h numbers keys, pad buttons and pad axes as SDL does, so they pass straight through. */
#define SAME(ours, sdl) ((int)(ours) == (int)(sdl))
_Static_assert(SAME(KR_KEY_ESCAPE, SDL_SCANCODE_ESCAPE) && SAME(KR_KEY_F5, SDL_SCANCODE_F5) &&
               SAME(KR_KEY_F9, SDL_SCANCODE_F9) && SAME(KR_KEY_F10, SDL_SCANCODE_F10) &&
               SAME(KR_KEY_F11, SDL_SCANCODE_F11) && SAME(KR_KEY_F12, SDL_SCANCODE_F12), "key numbers");
_Static_assert(SAME(KR_PAD_SOUTH, SDL_GAMEPAD_BUTTON_SOUTH) && SAME(KR_PAD_NORTH, SDL_GAMEPAD_BUTTON_NORTH) &&
               SAME(KR_PAD_START, SDL_GAMEPAD_BUTTON_START) &&
               SAME(KR_PAD_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) &&
               SAME(KR_PAD_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_UP) &&
               SAME(KR_PAD_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT), "pad button numbers");
_Static_assert(SAME(KR_PAD_LEFT_X, SDL_GAMEPAD_AXIS_LEFTX) && SAME(KR_PAD_RIGHT_Y, SDL_GAMEPAD_AXIS_RIGHTY) &&
               SAME(KR_PAD_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) &&
               SAME(KR_PAD_RIGHT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), "pad axis numbers");
#undef SAME

static SDL_Gamepad *pads[KR_INPUT_PADS];
static unsigned modal_buttons[KR_INPUT_PADS]; /* held when the overlay closed, until released */
static int modal_stick[KR_INPUT_PADS];        /* one menu step per tilt, until centred */
static struct {                               /* how each shakes: */
    uint8_t asked, told;                      /* what the game wants, and what the gamepad was last told, 0 to 255, */
    uint64_t since;                           /* and from which frame on */
} shaking[KR_INPUT_PADS];
static int mouse_held;                      /* the window has the pointer: its movement steers, its buttons press */
static int log_input;
static int players = 1;                     /* ports A onwards with a controller */
static kr_input_state last_input[KR_INPUT_PORTS];

static int same_input(const kr_input_state *a, const kr_input_state *b) {
    return a->buttons == b->buttons && a->x == b->x && a->y == b->y && a->left == b->left &&
           a->right == b->right && a->fast == b->fast;
}

/* A gamepad takes the lowest free slot, and the slot says which port it drives. So a pad
 * pulled out and plugged back in, with the others left as they are, plays for the same port. */
static void add_pad(SDL_JoystickID id) {
    int slot = -1;
    for (int i = KR_INPUT_PADS - 1; i >= 0; i--) {
        if (pads[i] && SDL_GetGamepadID(pads[i]) == id) return;
        if (!pads[i]) slot = i;
    }
    if (slot < 0) return;
    pads[slot] = SDL_OpenGamepad(id);
    if (pads[slot])
        fprintf(stderr, "katana-recomp: gamepad %d, port %c: %s\n", slot + 1, 'A' + kr_input_pad_port(slot),
                SDL_GetGamepadName(pads[slot]));
}

static int pad_slot(SDL_JoystickID id) {
    for (int i = 0; i < KR_INPUT_PADS; i++)
        if (pads[i] && SDL_GetGamepadID(pads[i]) == id) return i;
    return -1;
}

static void remove_pad(SDL_JoystickID id) {
    for (int i = 0; i < KR_INPUT_PADS; i++)
        if (pads[i] && SDL_GetGamepadID(pads[i]) == id) {
            fprintf(stderr, "katana-recomp: gamepad %d removed\n", i + 1);
            SDL_CloseGamepad(pads[i]);
            pads[i] = NULL;
            SDL_zero(shaking[i]);
            modal_buttons[i] = 0;
            modal_stick[i] = 0;
            kr_input_pad_removed(i);
        }
}

static void open_pads(void) {
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count; i++) add_pad(ids[i]);
    SDL_free(ids);
}

/* The menus of a game that can be pointed at (kr_overlay.h) */
static int (*pointer_is_free)(void);
static uint16_t (*pointer_does)(const kr_pointer *p);
static kr_pointer pointer;
static float pointer_turned;                /* of a notch of its wheel */
static int pointer_free;                    /* It is the player's now. */
static int pointer_wanted = 1;              /* The window may hold it else, unless F10 has let it go. */
static Uint64 pointer_moved_at;
static int pointer_comes_back;              /* for so many readings: SDL puts it where it was before the window held it. That is no movement. */
enum { ARROW_STAYS_MS = 3000, COMES_BACK_IN = 3, TREMBLES = 4, STAGED_POINTER = 0x4B52 };

void kr_overlay_register_pointer(int (*is_free)(void), uint16_t (*does)(const kr_pointer *p)) {
    pointer_is_free = is_free;
    pointer_does = does;
}

static int (*escape_does)(uint16_t *buttons);
static struct { uint16_t buttons; int readings; } escape;           /* what it holds, and for how many more */
void kr_overlay_register_escape(int (*does)(uint16_t *buttons)) { escape_does = does; }
static void press_escape(void) {
    escape.buttons = 0;
    if (!escape_does || !escape_does(&escape.buttons)) finish(0);
    escape.readings = 2;
}

static int (*writing_wanted)(unsigned port);
static void (*writing_goes_to)(unsigned port, uint32_t character);
void kr_overlay_register_writing(int (*wants)(unsigned port), void (*written)(unsigned port, uint32_t character)) {
    writing_wanted = wants;
    writing_goes_to = written;
}
/* Returns whether a key was one that writes, and is done with. One that is held writes again and again, but not the one that has opened
 * the menu. */
static int write_with(const SDL_KeyboardEvent *key) {
    static SDL_Scancode writes;
    if (!key->repeat) writes = SDL_SCANCODE_UNKNOWN;
    else if (key->scancode != writes) return 0;
    unsigned port = net ? kr_net_port(net) : (unsigned)kr_input_keyboard_port();
    if (!writing_wanted || !writing_wanted(port)) return 0;
    SDL_Keycode character = SDL_GetKeyFromScancode(key->scancode, SDL_KMOD_NONE, false);
    if (character != SDLK_BACKSPACE && (character < SDLK_SPACE || character >= SDLK_DELETE)) return 0;
    writes = key->scancode;
    writing_goes_to(port, character);
    return 1;
}

/* Take the pointer or let it go. Only bindings that use the mouse take it at all. */
static void hold_mouse(void) {
    int hold = pointer_wanted && !pointer_free && kr_input_wants_mouse();
    if (hold == mouse_held) return;
    mouse_held = hold;
    if (!SDL_SetWindowRelativeMouseMode(window, hold) && hold)
        fprintf(stderr, "katana-recomp: the pointer cannot be held in the window: %s\n", SDL_GetError());
    if (!hold) kr_input_release_mouse();       /* keys held meanwhile stay held */
    pointer_comes_back = hold ? 0 : COMES_BACK_IN;
}
static void want_mouse(int wanted) {
    pointer_wanted = wanted;
    hold_mouse();
}

/* Once for each reading: whose it is now, and whether the arrow is seen. One that does not move is soon in the way. */
static void look_at_pointer(int modal) {
    static int arrow = 1;
    pointer_free = modal || (pointer_is_free && pointer_is_free());
    if (pointer_comes_back) pointer_comes_back--;
    hold_mouse();
    int shown = !mouse_held && pointer_moved_at && SDL_GetTicks() - pointer_moved_at < ARROW_STAYS_MS;
    if (shown != arrow) shown ? SDL_ShowCursor() : SDL_HideCursor();
    arrow = shown;
}

/* Where it is in the game's picture. A script says that itself. Returns whether it has moved. One that only trembles has not, or it would
 * choose something over and over while the player uses the keys. */
static int place_pointer(const SDL_Event *e) {
    static float counted_x, counted_y;
    int width = 0, height = 0;
    SDL_GetWindowSize(window, &width, &height);
    if (e->motion.which == STAGED_POINTER) pointer.x = e->motion.x, pointer.y = e->motion.y;
    else kr_gl_window_to_virtual(width, height, e->motion.x, e->motion.y, &pointer.x, &pointer.y);
    if (pointer_comes_back && e->motion.which != STAGED_POINTER) return 0;
    if (SDL_fabsf(pointer.x - counted_x) + SDL_fabsf(pointer.y - counted_y) < TREMBLES) return 0;
    counted_x = pointer.x, counted_y = pointer.y;
    pointer.moved = 1;
    pointer_moved_at = SDL_GetTicks() | 1u;
    return 1;
}
static void press_pointer(unsigned button, int down) {
    unsigned bit = button == SDL_BUTTON_LEFT ? KR_POINTER_LEFT : button == SDL_BUTTON_RIGHT ? KR_POINTER_RIGHT :
                   button == SDL_BUTTON_MIDDLE ? KR_POINTER_MIDDLE : 0;
    if (down) pointer.pressed |= bit, pointer.held |= bit;
    else pointer.held &= ~bit;
}
static void turn_pointer(float notches) {
    pointer_turned += notches;
    int whole = (int)pointer_turned;
    pointer.notches += whole;
    pointer_turned -= (float)whole;
}

/* The bindings files, each with the time when it was written. A program that changes them may run beside the game, so they are looked at
 * again when the player comes back to the window. */
static struct { const char *path; SDL_Time written; } bindings_files[8];
static int bindings_file_count;

static SDL_Time written_at(const char *path) {
    SDL_PathInfo info;
    return SDL_GetPathInfo(path, &info) ? info.modify_time : 0;             /* It may be about to be replaced. */
}

static int load_bindings(const char *path) {
    if (bindings_file_count == (int)SDL_arraysize(bindings_files)) return 0;
    bindings_files[bindings_file_count].path = path;
    bindings_files[bindings_file_count++].written = written_at(path);
    if (kr_input_load(path)) return 1;                                      /* It has said what is wrong, and where, */
    char text[2400];
    snprintf(text, sizeof text, "%s\n\nCorrect that, or delete the file to have the usual controls again.", kr_input_problem());
    show_box(text);                                                         /* but not everybody sees that. */
    return 0;
}

static void look_at_bindings(void) {
    const char *paths[SDL_arraysize(bindings_files)];
    int changed = 0;
    for (int i = 0; i < bindings_file_count; i++) {
        SDL_Time now = written_at(paths[i] = bindings_files[i].path);
        if (!now) return;
        changed |= now != bindings_files[i].written;
        bindings_files[i].written = now;
    }
    if (!changed || !kr_input_load_again(paths, bindings_file_count)) return;
    fputs("katana-recomp: input: the bindings have changed\n", stderr);
    want_mouse(1);
}

/* KR_PLAY_INPUT: things a person would do, at given frames, put on SDL's own queue so that
 * they take the same way in as the real ones (docs/input.md). FRAME:WHAT, comma-separated,
 * frames not decreasing. A frame is numbered as KR_MAPLE_SCRIPT numbers it, the virtual
 * clock over the frame length, so an event and a script entry with the same number reach
 * the game on the same controller poll. WHAT is +KEY or -KEY (a key by its bindings-file name), m+N or m-N
 * (mouse button N), mxN (the mouse moved N counts right), mpX/Y (the arrow is at X, Y in the
 * game's picture), wN (N wheel notches), f- and f+ (the
 * window lost the keyboard, or got it), p+ or p- (a gamepad plugged in or pulled out), b+N or b-N
 * (its button N) and aN=V (its axis N at V). Up to eight staged gamepads: P/ before p, b
 * or a names gamepad P, 1 to 8 (2/b+0); without it, gamepad 1. */
static const char *staged;                  /* what is left of the script */
static SDL_JoystickID staged_pad[KR_INPUT_PADS];
static SDL_Joystick *staged_joystick[KR_INPUT_PADS];

static void staged_error(const char *what) {
    fprintf(stderr, "katana-recomp: KR_PLAY_INPUT: cannot follow \"%s\"\n", what);
    finish(2);
}

/* The frame the game's next controller poll counts as: the runtime calls the vertical-blank
 * hook at line 480 of a frame, just before that frame's poll. */
static uint64_t virtual_frame(void) {
    return kr_cycles / KR_FRAME_CYCLES;
}

/* What reaches the device */
static bool SDLCALL staged_shakes(void *pad, Uint16 heavy, Uint16 light) {
    if (log_input)
        fprintf(stderr, "katana-recomp: input: staged gamepad %d is told %04X %04X\n", (int)(intptr_t)pad, (unsigned)heavy, (unsigned)light);
    return true;
}

/* One thing of a script happens now. */
static void stage(const char *what) {
    SDL_Event e;
    SDL_zero(e);
    int ok = 1, push = 1;
    const char *op = what;                  /* a gamepad's part, after any P/ */
    unsigned p = 0;
    if (what[0] >= '1' && what[0] <= '0' + KR_INPUT_PADS && what[1] == '/') {
        p = (unsigned)(what[0] - '1');
        op = what + 2;
    }
    SDL_Joystick **joystick = &staged_joystick[p];
    /* Keys and the mouse are matched on the whole of what, which cannot begin with a
     * number, so only a gamepad can be numbered. */
    if ((what[0] == '+' || what[0] == '-') && kr_input_key_named(what + 1) >= 0) {
        static bool is_down[SDL_SCANCODE_COUNT];
        e.type = what[0] == '+' ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        e.key.scancode = (SDL_Scancode)kr_input_key_named(what + 1);
        e.key.down = what[0] == '+';
        e.key.repeat = e.key.down && is_down[e.key.scancode];        /* once more without having been let go, as SDL has it */
        is_down[e.key.scancode] = e.key.down;
        if (is_down[SDL_SCANCODE_LCTRL] || is_down[SDL_SCANCODE_RCTRL]) e.key.mod = SDL_KMOD_CTRL;
    } else if (what[0] == 'm' && (what[1] == '+' || what[1] == '-')) {
        e.type = what[1] == '+' ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.which = STAGED_POINTER;
        e.button.button = (Uint8)atoi(what + 2);
        e.button.down = what[1] == '+';
    } else if (what[0] == 'm' && what[1] == 'x') {
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.xrel = (float)atof(what + 2);
    } else if (what[0] == 'm' && what[1] == 'p' && strchr(what, '/')) {
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.which = STAGED_POINTER;
        e.motion.x = (float)atof(what + 2);
        e.motion.y = (float)atof(strchr(what, '/') + 1);
    } else if (what[0] == 'w') {
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.y = (float)atof(what + 1);
    } else if (!strcmp(what, "f-")) {
        e.type = SDL_EVENT_WINDOW_FOCUS_LOST;
        e.window.data1 = 1;                 /* the script's; the window's own says 0 */
    } else if (!strcmp(what, "f+")) {
        e.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
        e.window.data1 = 1;
    } else if (!strcmp(op, "p+") && !*joystick) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = "katana-recomp staged gamepad";
        desc.userdata = (void *)(intptr_t)(p + 1);
        desc.Rumble = staged_shakes;
        staged_pad[p] = SDL_AttachVirtualJoystick(&desc);
        *joystick = staged_pad[p] ? SDL_OpenJoystick(staged_pad[p]) : NULL;
        /* Triggers rest at the bottom of their axis, as a real pad's do. */
        ok = *joystick &&
             SDL_SetJoystickVirtualAxis(*joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN) &&
             SDL_SetJoystickVirtualAxis(*joystick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
        push = 0;
    } else if (!strcmp(op, "p-") && *joystick) {
        SDL_CloseJoystick(*joystick);
        ok = SDL_DetachVirtualJoystick(staged_pad[p]);
        *joystick = NULL;
        push = 0;
    } else if (op[0] == 'b' && (op[1] == '+' || op[1] == '-') && *joystick) {
        ok = SDL_SetJoystickVirtualButton(*joystick, atoi(op + 2), op[1] == '+');
        push = 0;
    } else if (op[0] == 'a' && strchr(op, '=') && *joystick) {
        ok = SDL_SetJoystickVirtualAxis(*joystick, atoi(op + 1), (Sint16)atoi(strchr(op, '=') + 1));
        push = 0;
    } else {
        ok = 0;
    }
    if (ok && push) {
        e.common.timestamp = SDL_GetTicksNS();
        ok = SDL_PushEvent(&e);
    }
    if (!ok) staged_error(what);
}

static void play_staged(void) {
    while (staged && *staged) {
        char *end;
        unsigned long long at = strtoull(staged, &end, 10);
        if (end == staged || *end != ':') staged_error(staged);
        if (at > virtual_frame()) return;
        char what[40];
        size_t n = strcspn(end + 1, ",");
        if (!n || n >= sizeof what) staged_error(staged);
        memcpy(what, end + 1, n);
        what[n] = 0;
        staged = end + 1 + n + (end[1 + n] == ',');
        stage(what);
    }
}

/* ---- vibration: what the game does with its controllers' motors, for the gamepads in the players' hands ---- */

enum {
    SHAKES_MS = 250,                          /* what one word from here lasts: it ends by itself if the game stands still */
    /* A game often asks for a single frame, 17 ms, and a weight on a motor takes longer to get going: a click of a small one
     * took 50 ms (Texas Instruments, SLOA194). So whatever is asked for lasts for so many frames at least, unless something
     * stronger comes. */
    SHAKES_FRAMES = 5
};
static unsigned (*strength_of)(kr_ctx *c, unsigned port);

void kr_overlay_register_rumble(unsigned (*strength)(kr_ctx *c, unsigned port)) { strength_of = strength; }
static void (*view_key)(void);
void kr_overlay_register_view_key(void (*pressed)(void)) { view_key = pressed; }

/* Once for each frame that is shown. Most gamepads have a heavy motor and a light one. The heavy one does it, from a fifth of
 * its strength on, as less hardly turns it (a guess: no gamepad has been measured), and in the upper half the light one joins
 * in. SDL passes on only what changes. */
static void shake_pads(kr_ctx *c) {
    unsigned wanted[KR_INPUT_PADS] = {0};
    float share = kr_input_pad_vibration();
    for (int port = 0; strength_of && share > 0.0f && port < players; port++) {
        int pad = kr_input_pad_in_hand(port);
        if (pad < 0 || !pads[pad]) continue;
        unsigned strength = strength_of(c, net ? kr_net_port(net) : (unsigned)port);   /* online there is one player here */
        wanted[pad] = strength < 255u ? strength : 255u;
    }
    for (int i = 0; i < KR_INPUT_PADS; i++) {
        unsigned now = wanted[i], was = shaking[i].told;
        if (!pads[i] || (!now && !was)) continue;
        if (now > was || (now == was && now > shaking[i].asked)) shaking[i].since = frame;      /* a new one */
        else if (frame - shaking[i].since < SHAKES_FRAMES) now = was;
        else if (now < was) shaking[i].since = frame;
        shaking[i].asked = (uint8_t)wanted[i];
        shaking[i].told = (uint8_t)now;
        Uint16 heavy = (Uint16)(share * (float)(now ? 13107u + now * 52428u / 255u : 0u));
        Uint16 light = (Uint16)(share * (float)(now > 127u ? (2u * now - 255u) * 257u : 0u));
        if (log_input && now != was)
            fprintf(stderr, "katana-recomp: input: frame %llu gamepad %d shakes %04X %04X\n",
                    (unsigned long long)virtual_frame(), i + 1, (unsigned)heavy, (unsigned)light);
        SDL_RumbleGamepad(pads[i], heavy, light, now ? SHAKES_MS : 0);
    }
}

static void pace_audio(int fast);
static void set_title(void);
static void notice_for(const char *what, unsigned seconds);

/* ---- online play (docs/online.md) -------------------------------------------------------------------
 * This machine's controller reading for frame F + delay is taken at frame F and sent; frame F
 * starts only once every player's reading for it is in, and every machine gives the game the
 * same readings at the same frames. */
static int online_waiting;
static kr_net_pad last_online[KR_NET_PORTS];


static void log_port(unsigned port, uint16_t buttons, uint8_t x, uint8_t y, uint8_t left, uint8_t right) {
    char which[8] = "";
    if (port) snprintf(which, sizeof which, " port %c", 'A' + port);
    fprintf(stderr, "katana-recomp: input: frame %llu%s buttons %04X stick %02X %02X triggers %02X %02X\n",
            (unsigned long long)virtual_frame(), which, (unsigned)buttons, (unsigned)x, (unsigned)y,
            (unsigned)left, (unsigned)right);
}

static void online_input(const kr_input_state *mine) {
    kr_net_pad pad = {mine->buttons, mine->x, mine->y, mine->left, mine->right}, pads[KR_NET_PORTS];
    kr_net_local(net, frame + kr_net_delay(net), &pad);
    kr_net_poll(net, 0);                              /* on its way at once */
    uint64_t since = SDL_GetTicksNS();
    while (!kr_net_frame(net, frame, pads)) {
        if (!kr_net_poll(net, 2)) {
            tell("online: %s", kr_net_status(net));
            finish(3);
        }
        SDL_PumpEvents();
        if (SDL_HasEvent(SDL_EVENT_QUIT) || SDL_GetKeyboardState(NULL)[SDL_SCANCODE_ESCAPE]) finish(0);
        if (!online_waiting && SDL_GetTicksNS() - since > UINT64_C(500000000)) {
            online_waiting = 1;
            notice_for("waiting for the others", 600);
        }
    }
    if (online_waiting) {
        online_waiting = 0;
        set_title();
    }
    for (unsigned port = 0; port < kr_net_players(net); port++) {
        const kr_net_pad *r = &pads[port];
        kr_maple_set_port(port, r->buttons, r->x, r->y, r->left, r->right);
        if (log_input && memcmp(r, &last_online[port], sizeof *r))
            log_port(port, r->buttons, r->x, r->y, r->left, r->right);
        last_online[port] = *r;
    }
    pace_audio(0);
}

/* Offline: a controller's reading for this frame, kept for --rollback-check to give again. */
static void give(int port, const kr_net_pad *reading) {
    const kr_net_pad r = *reading;
    used[frame % USED][port] = r;
    kr_maple_set_port((unsigned)port, r.buttons, r.x, r.y, r.left, r.right);
}

static uint64_t known_by_all(void) {
    uint64_t k = UINT64_MAX;
    for (unsigned p = 0; p < kr_net_players(net); p++)
        if (kr_net_known(net, p) < k) k = kr_net_known(net, p);
    return k;
}

/* Give the game this frame's readings: each player's if it is in, else the last of theirs in. */
static void rollback_readings(void) {
    for (unsigned port = 0; port < kr_net_players(net); port++) {
        kr_net_pad r;
        if (!kr_net_reading(net, port, frame, &r) && !kr_net_reading(net, port, kr_net_known(net, port), &r))
            r = neutral_pad;
        used[frame % USED][port] = r;
        kr_maple_set_port(port, r.buttons, r.x, r.y, r.left, r.right);
        if (log_input && !again && memcmp(&r, &last_online[port], sizeof r))
            log_port(port, r.buttons, r.x, r.y, r.left, r.right);
        if (!again) last_online[port] = r;
    }
}

/* A new frame: this machine's reading goes out, and the frame goes ahead on what is known,
 * unless it would be more than N frames past what is in from everyone. */
static void rollback_input(const kr_input_state *mine) {
    kr_net_pad pad = {mine->buttons, mine->x, mine->y, mine->left, mine->right};
    kr_net_local(net, frame + kr_net_delay(net), &pad);
    kr_net_poll(net, 0);
    uint64_t since = SDL_GetTicksNS();
    int waited = 0;
    while (frame > known_by_all() + rollback) {
        waited = 1;
        if (!kr_net_poll(net, 2)) {
            tell("online: %s", kr_net_status(net));
            finish(3);
        }
        SDL_PumpEvents();
        if (SDL_HasEvent(SDL_EVENT_QUIT) || SDL_GetKeyboardState(NULL)[SDL_SCANCODE_ESCAPE]) finish(0);
        if (!online_waiting && SDL_GetTicksNS() - since > UINT64_C(500000000)) {
            online_waiting = 1;
            notice_for("waiting for the others", 600);
        }
    }
    if (waited) rollback_stats.waits++;
    if (online_waiting) {
        online_waiting = 0;
        set_title();
    }
    /* Keeping time: a machine ahead of another plays more guesses, and more of them wrong (one
     * that started first, as the host does, by half the line). More than a frame ahead, this
     * frame lasts 3 ms longer, until the others have caught up. */
    if (!unthrottled) kr_pace_with(&pace, kr_net_ahead(net, frame));
    if (log_time && frame % 60u == 0)
        fprintf(stderr, "katana-recomp: online: frame %llu, %.1f frames ahead, line %u ms there and back\n",
                (unsigned long long)frame, pace.lead, kr_net_rtt(net));
    head = frame;
    corrected = 0;
    rollback_stats.at_once = 0;
    rollback_readings();
    pace_audio(0);
}

/* The first frame played with a guess that the readings since in show was wrong, or 0. */
static uint64_t first_wrong(void) {
    uint64_t wrong = 0;
    for (unsigned port = 0; port < kr_net_players(net); port++) {
        if (port == kr_net_port(net)) continue;                 /* this machine's own are never guessed */
        uint64_t last = kr_net_known(net, port);
        if (last > frame) last = frame;                         /* frames played so far on this course */
        for (uint64_t f = compared[port] + 1; f <= last; f++) {
            kr_net_pad r;
            const kr_net_pad *u = &used[f % USED][port];
            if (!kr_net_reading(net, port, f, &r)) break;
            if (r.buttons != u->buttons || r.x != u->x || r.y != u->y || r.left != u->left || r.right != u->right) {
                if (!wrong || f < wrong) wrong = f;
                last = f - 1;
                break;
            }
        }
        if (last > compared[port]) compared[port] = last;
    }
    return wrong;
}

static void execute_relaunch(const kr_online_launch_req *req) {
    char *argv_new[60];
    char sharp_buf[8], filter_buf[8];
    int n = 0;
    char port_buf[16], room_buf[16], players_buf[16], delay_buf[16], rb_buf[16], scale_buf[16], msaa_buf[16], last_buf[400];
    argv_new[n++] = saved_exe;
    if (saved_boot[0]) {
        argv_new[n++] = saved_boot;
        if (saved_disc[0]) { argv_new[n++] = "--disc"; argv_new[n++] = saved_disc; }
    } else if (saved_disc[0]) {
        argv_new[n++] = saved_disc;
    }
    if (saved_bindings[0]) { argv_new[n++] = "--bindings"; argv_new[n++] = saved_bindings; }
    if (saved_textures[0]) { argv_new[n++] = "--textures"; argv_new[n++] = saved_textures; }
    else argv_new[n++] = "--no-textures";
    /* A relaunch reads options.txt again. Preserve explicit overrides either way. */
    argv_new[n++] = hd_audio ? "--hd-audio" : "--no-hd-audio";
    argv_new[n++] = hd_picture ? "--hd-picture" : "--no-hd-picture";
    argv_new[n++] = linear_light ? "--linear-light" : "--no-linear-light";
    snprintf(sharp_buf, sizeof sharp_buf, "%u", sharpness);
    argv_new[n++] = "--sharpen"; argv_new[n++] = sharp_buf;
    snprintf(filter_buf, sizeof filter_buf, "%u", surface_filter);
    argv_new[n++] = "--surface-filter"; argv_new[n++] = filter_buf;
    argv_new[n++] = cinema_lines == 2160 ? "--4k-cinematics" :
                    cinema_lines == 1080 ? "--hd-cinematics" : "--no-hd-cinematics";
    argv_new[n++] = preload_chd ? "--preload-chd" : "--no-preload-chd";
    argv_new[n++] = preload_textures ? "--preload-textures" : "--no-preload-textures";
    if (ramp_ms) { argv_new[n++] = "--ramp"; argv_new[n++] = (char *)ramp_ms; }
    if (cd_path) { argv_new[n++] = "--cdda"; argv_new[n++] = (char *)cd_path; }
    snprintf(scale_buf, sizeof scale_buf, "%u", saved_scale ? saved_scale : 2u);
    argv_new[n++] = "--scale"; argv_new[n++] = scale_buf;
    snprintf(msaa_buf, sizeof msaa_buf, "%u", saved_msaa);
    argv_new[n++] = "--msaa"; argv_new[n++] = msaa_buf;
    if (aspect) { argv_new[n++] = "--aspect"; argv_new[n++] = (char *)aspect; }
    if (fullscreen) argv_new[n++] = "--fullscreen";
    if (!vsync) argv_new[n++] = "--no-vsync";
    if (mute) argv_new[n++] = "--mute";
    if (classic_mode) argv_new[n++] = "--classic";
    if (no_port) argv_new[n++] = "--no-port";
    if (req) {
        argv_new[n++] = "--from-menu";
        if (req->mode == KR_ONLINE_HOST) {
            snprintf(port_buf, sizeof port_buf, "%u", (unsigned)(req->port ? req->port : KR_NET_DEFAULT_PORT));
            argv_new[n++] = "--host"; argv_new[n++] = port_buf;
            if (req->players > 2 && req->players <= KR_NET_PORTS) {
                snprintf(players_buf, sizeof players_buf, "%u", req->players);
                argv_new[n++] = "--online-players"; argv_new[n++] = players_buf;
            }
            snprintf(delay_buf, sizeof delay_buf, "%u", req->delay ? req->delay : 2u);
            argv_new[n++] = "--input-delay"; argv_new[n++] = delay_buf;
        } else if (req->mode == KR_ONLINE_JOIN) {
            argv_new[n++] = "--join"; argv_new[n++] = (char *)req->addr;
        } else if (req->mode == KR_ONLINE_RELAY) {
            argv_new[n++] = "--relay"; argv_new[n++] = (char *)req->addr;
            snprintf(room_buf, sizeof room_buf, "%u", (unsigned)req->room);
            argv_new[n++] = "--room"; argv_new[n++] = room_buf;
            if (req->relay_host) {
                argv_new[n++] = "--relay-host";
                snprintf(delay_buf, sizeof delay_buf, "%u", req->delay ? req->delay : 2u);
                argv_new[n++] = "--input-delay"; argv_new[n++] = delay_buf;
            }
        }
        if (req->rollback) {
            snprintf(rb_buf, sizeof rb_buf, "%u", req->rollback);
            argv_new[n++] = "--rollback"; argv_new[n++] = rb_buf;
        }
    } else if (last_online_req.mode) {
        const kr_online_launch_req *l = &last_online_req;
        snprintf(last_buf, sizeof last_buf, "%d,%d,%u,%u,%u,%u,%u,%s", l->mode, l->relay_host, (unsigned)l->port, (unsigned)l->room,
                 l->delay, l->rollback, l->players, l->addr);
        argv_new[n++] = "--last-online"; argv_new[n++] = last_buf;
    }
    argv_new[n] = NULL;
    kr_way_in_end();                            /* before the next one may ask for the same port */
#ifdef _WIN32
    /* SDL accepts our UTF-8 argv and quotes each argument for the Windows command line.
     * Leave the current game open if the replacement process cannot be started. */
    SDL_Process *child = SDL_CreateProcess((const char *const *)argv_new, false);
    if (!child) {
        tell("cannot restart %s: %s", saved_exe, SDL_GetError());
        return;
    }
    SDL_DestroyProcess(child);
#endif
    if (net) { kr_net_close(net); net = NULL; }
    if (audio) { SDL_DestroyAudioStream(audio); audio = NULL; }
    close_window();
#ifdef _WIN32
    _exit(0);
#else
    execvp(saved_exe, argv_new);
    perror("execvp");
    _exit(1);
#endif
}

static unsigned map_overlay_key(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_UP: return KR_OVK_UP;
    case SDL_SCANCODE_DOWN: return KR_OVK_DOWN;
    case SDL_SCANCODE_LEFT: return KR_OVK_LEFT;
    case SDL_SCANCODE_RIGHT: return KR_OVK_RIGHT;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER: return KR_OVK_CONFIRM;
    case SDL_SCANCODE_ESCAPE: return KR_OVK_BACK;
    case SDL_SCANCODE_BACKSPACE: return KR_OVK_BACKSPACE;
    case SDL_SCANCODE_TAB: return KR_OVK_TAB;
    case SDL_SCANCODE_DELETE: return KR_OVK_DELETE;
    case SDL_SCANCODE_F5: return KR_OVK_F5;
    case SDL_SCANCODE_F6: return KR_OVK_F6;
    default: return KR_OVK_NONE;
    }
}

/* Whether a key, along with Ctrl or Cmd, is this letter, wherever the keyboard's layout has it */
static int is_shortcut(const SDL_KeyboardEvent *key, SDL_Keycode letter) {
    return key->mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI) && !(key->mod & SDL_KMOD_ALT) &&
           SDL_GetKeyFromScancode(key->scancode, SDL_KMOD_NONE, false) == letter;
}

/* What was copied elsewhere goes into a menu of the game as if it had been typed at once: its first line, without the room around it. */
static void paste_into_overlay(void) {
    kr_overlay_event ev = {.type = KR_EV_TEXT};
    char *copied = SDL_GetClipboardText();
    if (!copied) return;
    const char *from = copied + strspn(copied, " \t\r\n");
    size_t n = strcspn(from, "\r\n");
    while (n && (from[n - 1] == ' ' || from[n - 1] == '\t')) n--;
    if (n > sizeof ev.text - 1) n = sizeof ev.text - 1;
    memcpy(ev.text, from, n);
    if (n) kr_overlay_dispatch_event(&ev);
    SDL_free(copied);
}

static unsigned map_overlay_pad(unsigned button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return KR_OVK_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return KR_OVK_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return KR_OVK_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return KR_OVK_RIGHT;
    case SDL_GAMEPAD_BUTTON_SOUTH:
    case SDL_GAMEPAD_BUTTON_START: return KR_OVK_CONFIRM;
    case SDL_GAMEPAD_BUTTON_EAST:
    case SDL_GAMEPAD_BUTTON_BACK: return KR_OVK_BACK;
    default: return KR_OVK_NONE;
    }
}

static void poll_pad(int i, int modal, int entering) {
    for (int b = 0; b < KR_PAD_BUTTONS; b++) {
        int down = SDL_GetGamepadButton(pads[i], (SDL_GamepadButton)b);
        unsigned bit = 1u << b;
        if (!down) modal_buttons[i] &= ~bit;
        else if (modal) modal_buttons[i] |= bit;
        kr_input_pad_button(i, (unsigned)b, down && !(modal_buttons[i] & bit));
    }

    int x = SDL_GetGamepadAxis(pads[i], SDL_GAMEPAD_AXIS_LEFTX);
    int y = SDL_GetGamepadAxis(pads[i], SDL_GAMEPAD_AXIS_LEFTY);
    /* Use the stronger axis for diagonals. Trigger at half travel and rearm at a
     * quarter, so a held stick cannot scroll or move the menu behind the overlay. */
    if (abs(x) <= 8192 && abs(y) <= 8192) modal_stick[i] = 0;
    else if (modal && !modal_stick[i] && (abs(x) >= 16384 || abs(y) >= 16384)) {
        modal_stick[i] = 1;
        if (!entering && kr_overlay_is_modal()) {
            unsigned k = abs(x) > abs(y) ? (x < 0 ? KR_OVK_LEFT : KR_OVK_RIGHT)
                                         : (y < 0 ? KR_OVK_UP : KR_OVK_DOWN);
            kr_overlay_event ev = {.type = KR_EV_PAD_BTN, .key = k};
            kr_overlay_dispatch_event(&ev);
        }
    }
    kr_input_pad_axis(i, KR_PAD_LEFT_X, modal_stick[i] ? 0 : x);
    kr_input_pad_axis(i, KR_PAD_LEFT_Y, modal_stick[i] ? 0 : y);
    for (int a = KR_PAD_RIGHT_X; a < KR_PAD_AXES; a++)
        kr_input_pad_axis(i, (unsigned)a, SDL_GetGamepadAxis(pads[i], (SDL_GamepadAxis)a));
}

/* Whether pictures wait for the display. One with fewer than 60 a second would slow the game down
 * with it, as a 4K screen does over a cable that only carries 30. Most say how many they show.
 * Where that does not help, frames last too long, one after the other (`slow`). */
static void follow_display(int slow) {
    const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    double rate = mode ? (double)mode->refresh_rate : 0.0;      /* 0 if it does not say */
    int wanted = vsync && !unthrottled, follow = wanted && !slow && !(rate > 0.0 && rate < 59.0);
    static double told;
    if (slow && wanted && with_display) fputs("katana-recomp: the game no longer waits for the display: frames took too long\n", stderr);
    if (!slow && rate != told) {                                /* as the window opens, and when that changes */
        fprintf(stderr, "katana-recomp: the display shows %.0f pictures a second%s\n", rate,
                wanted && !follow ? ", so the game does not wait for it" : "");
        told = rate;
    }
    with_display = follow;
    SDL_GL_SetSwapInterval(follow);
    pace.slow = 0;
}

static void read_input(void) {
    SDL_Event e;
    input_at = SDL_GetTicksNS();
    int modal = kr_overlay_is_modal();
    int entering = modal && !modal_text_active;
    if (modal && !modal_text_active && window) {
        SDL_StartTextInput(window);
        modal_text_active = 1;
        kr_input_release_all();
    } else if (!modal && modal_text_active && window) {
        SDL_StopTextInput(window);
        modal_text_active = 0;
    }
    look_at_pointer(modal);
    play_staged();
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED) {
            follow_display(0);
            continue;
        }
        if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
            if (!staged || e.window.data1) look_at_bindings();
            continue;
        }
        if (modal) {
            if (e.type == SDL_EVENT_QUIT) { finish(0); break; }
            if (e.type == SDL_EVENT_KEY_DOWN) {
                if (is_shortcut(&e.key, SDLK_V)) {
                    paste_into_overlay();
                    continue;
                }
                if (e.key.scancode == SDL_SCANCODE_F11) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(window, fullscreen);
                    continue;
                }
                if (e.key.scancode == SDL_SCANCODE_F12) {
                    char name[64];
                    snprintf(name, sizeof name, "katana-frame-%03u.ppm", ++manual_shots);
                    if (save_ppm(name, 1)) fprintf(stderr, "katana-recomp: saved %s\n", name);
                    continue;
                }
                unsigned k = map_overlay_key(e.key.scancode);
                if (k != KR_OVK_NONE) {
                    kr_overlay_event ev = {.type = KR_EV_KEY_DOWN, .key = k};
                    kr_overlay_dispatch_event(&ev);
                }
            } else if (e.type == SDL_EVENT_TEXT_INPUT) {
                kr_overlay_event ev = {.type = KR_EV_TEXT};
                SDL_strlcpy(ev.text, e.text.text, sizeof ev.text);
                kr_overlay_dispatch_event(&ev);
            } else if (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                if (e.type == SDL_EVENT_MOUSE_MOTION && !place_pointer(&e)) continue;
                kr_overlay_event ev = {
                    .type = e.type == SDL_EVENT_MOUSE_MOTION ? KR_EV_MOUSE_MOVE : KR_EV_MOUSE_DOWN,
                    .mouse_x = pointer.x, .mouse_y = pointer.y,
                    .mouse_btn = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? (int)e.button.button : 0
                };
                kr_overlay_dispatch_event(&ev);
            } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && pad_slot(e.gbutton.which) >= 0) {
                unsigned k = map_overlay_pad(e.gbutton.button);
                if (k != KR_OVK_NONE) {
                    kr_overlay_event ev = {.type = KR_EV_PAD_BTN, .key = k};
                    kr_overlay_dispatch_event(&ev);
                }
            } else if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
                add_pad(e.gdevice.which);
            } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
                remove_pad(e.gdevice.which);
            }
            continue;
        }
        switch (e.type) {
        case SDL_EVENT_QUIT:
            finish(0);
            break;
        case SDL_EVENT_KEY_DOWN:
            if (write_with(&e.key) || e.key.repeat) break;
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                press_escape();
            } else if (e.key.scancode == SDL_SCANCODE_F5) {
                save_wanted = 1;                      /* at the next safe point */
            } else if (e.key.scancode == SDL_SCANCODE_F8 && view_key && !kr_input_wants_key(SDL_SCANCODE_F8)) {
                view_key();
            } else if (e.key.scancode == SDL_SCANCODE_F9) {
                load_wanted = !net;                   /* online, every machine would have to load it */
            } else if (e.key.scancode == SDL_SCANCODE_F10) {
                want_mouse(!pointer_wanted);
            } else if (e.key.scancode == SDL_SCANCODE_F11) {
                fullscreen = !fullscreen;
                SDL_SetWindowFullscreen(window, fullscreen);
            } else if (e.key.scancode == SDL_SCANCODE_F12) {
                if (hd_picture) { save_present = 1; break; }
                char name[64];
                snprintf(name, sizeof name, "katana-frame-%03u.ppm", ++manual_shots);
                if (save_ppm(name, 1)) fprintf(stderr, "katana-recomp: saved %s\n", name);
            } else {
                kr_input_key((unsigned)e.key.scancode, 1);
            }
            break;
        case SDL_EVENT_KEY_UP:
            kr_input_key((unsigned)e.key.scancode, 0);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (mouse_held) kr_input_mouse_motion(e.motion.xrel, e.motion.yrel);
            else place_pointer(&e);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            /* A click on a window that let the pointer go takes it back, and is not a press, but in a menu that can be pointed at. */
            if (mouse_held) kr_input_mouse_button(e.button.button, 1);
            else if (pointer_free) press_pointer(e.button.button, 1);
            else want_mouse(1);
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            kr_input_mouse_button(e.button.button, 0);
            press_pointer(e.button.button, 0);
            break;
        case SDL_EVENT_MOUSE_WHEEL: {
            float notches = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y;
            if (mouse_held) kr_input_mouse_wheel(notches);
            else if (pointer_free) turn_pointer(notches);
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            /* No key-up comes for a key let go elsewhere. A staged run loses the keyboard only
             * where its script says so, whatever somebody does with the windows meanwhile. */
            if (!staged || e.window.data1) {
                kr_input_release_all();
                pointer.held = 0;
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            add_pad(e.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            remove_pad(e.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            /* Polling below sees only where a button is now; the event keeps a press that
             * was already over. A fresh press also ends any hold carried out of a menu. */
            int slot = pad_slot(e.gbutton.which);
            if (slot >= 0 && e.gbutton.button < KR_PAD_BUTTONS) {
                modal_buttons[slot] &= ~(1u << e.gbutton.button);
                kr_input_pad_button(slot, e.gbutton.button, 1);
            }
            break;
        }
        }
    }

    for (int i = 0; i < KR_INPUT_PADS; i++)
        if (pads[i]) poll_pad(i, modal, entering);

    kr_input_state now[KR_INPUT_PORTS];
    kr_input_ports(now);
    if (pointer_free && pointer_does && !modal) {
        int whose = kr_input_keyboard_port();                /* Online it is A here, whoever the player is. */
        pointer.port = net ? kr_net_port(net) : (unsigned)whose;
        now[whose].buttons |= pointer_does(&pointer);
    }
    pointer.moved = pointer.notches = 0;
    pointer.pressed = 0;
    if (escape.readings) {
        now[kr_input_keyboard_port()].buttons |= escape.buttons;
        escape.readings--;
    }
    if (modal && !net) {
        /* While modal overlay is open, keep game pads neutral so the menu behind stays still. */
        for (int port = 0; port < players; port++)
            give(port, &neutral_pad);
        fast_forward = 0;
        return;
    }
    /* Online the game goes on behind the menu, on every machine: this player's controller reads
     * as let go, and is sent as any reading is. A frame without one would leave a gap that no
     * later reading fills, and the others waiting for good. */
    if (modal) now[0] = (kr_input_state){0, 128, 128, 0, 0, 0};
    if (net) {
        if (rollback) rollback_input(&now[0]);
        else online_input(&now[0]);
        return;
    }
    int fast = 0;
    for (int port = 0; port < players; port++) {
        const kr_input_state *s = &now[port];
        give(port, &(kr_net_pad){s->buttons, s->x, s->y, s->left, s->right});
        if (log_input && !same_input(s, &last_input[port])) {
            char which[8] = "";                       /* port A's lines read as they always have */
            if (port) snprintf(which, sizeof which, " port %c", 'A' + port);
            fprintf(stderr, "katana-recomp: input: frame %llu%s buttons %04X stick %02X %02X triggers %02X %02X%s\n",
                    (unsigned long long)virtual_frame(), which, (unsigned)s->buttons, (unsigned)s->x, (unsigned)s->y,
                    (unsigned)s->left, (unsigned)s->right, s->fast ? " fast" : "");
        }
        last_input[port] = *s;
        fast |= s->fast;                              /* anyone may fast-forward */
    }
    if (fast) pace.deadline = 0;                      /* fast-forward held: the next frame does not wait */
    fast_forward = fast;
}

/* ---- sound ------------------------------------------------------------------------------------------ */

#define AUDIO_LIMIT_MS 300                /* more than this queued is sound that would play late */

static int audio_skip;                   /* fast-forward has nothing to listen to */
static int audio_log;                    /* KR_LOG_SOUND: a line a second, and one per start or drop */
static int audio_target;                 /* frames kept between the game and the device */
static double audio_fill;                /* frames in the queue, smoothed over half a second */

/* The mixer hands over a frame's worth of samples in pieces, on the game's clock, and the
 * device takes them in pieces of its own on another clock, so a cushion is kept between
 * the two. Two things can go wrong, both audible and both counted for the line printed
 * at exit. The stream runs dry (the first sound, or the game stalled): it starts again
 * behind a cushion of silence. Or far too much piles up: the pile is dropped. */
static void on_audio(const int16_t *frames, unsigned count, void *user) {
    static const int16_t silence[2u * 1024u];
    (void)user;
    /* Fast-forward, frames played again after a rollback, or what a loaded state had to make up for. */
    if (audio_skip || again || sound_settling) return;
    int queued = SDL_GetAudioStreamQueued(audio) / 4;
    if (queued > AUDIO_LIMIT_MS * (int)kr_mixer_output_rate() / 1000) {
        SDL_ClearAudioStream(audio);
        audio_stats.drops++;
        if (audio_log) fprintf(stderr, "sound: frame %llu dropped %d ms\n", (unsigned long long)frame,
                               queued * 1000 / (int)kr_mixer_output_rate());
    }
    /* "Nothing to hand over" is the test, not "nothing queued": a stream that is changing
     * the sample rate keeps a few of the last samples back until more arrive. */
    if (SDL_GetAudioStreamAvailable(audio) <= 0) {
        for (int left = audio_target; left > 0; left -= 1024)
            SDL_PutAudioStreamData(audio, silence, (left < 1024 ? left : 1024) * 4);
        audio_fill = audio_target;
        audio_stats.starts++;
        if (audio_log) fprintf(stderr, "sound: frame %llu started\n", (unsigned long long)frame);
    }
    SDL_PutAudioStreamData(audio, frames, (int)(count * 4u));
}

/* Once a frame. The game's 60 Hz and the sound device's sample clock never agree exactly,
 * so the queue would creep up or down until it overflowed or ran dry. Playing a little
 * fast or slow, in proportion to how far the smoothed queue is from its target and never
 * by more than one percent, holds it there. */
static void pace_audio(int fast) {
    if (!audio) return;
    if (fast != audio_skip) {
        audio_skip = fast;
        if (fast) SDL_ClearAudioStream(audio);
    }
    if (fast || !audio_stats.starts) return;
    int queued = SDL_GetAudioStreamQueued(audio) / 4;
    if (queued < audio_stats.least) audio_stats.least = queued;
    if (queued > audio_stats.most) audio_stats.most = queued;
    audio_fill += (queued - audio_fill) / 32.0;
    double ratio = 1.0 + (audio_fill - audio_target) / (4.0 * kr_mixer_output_rate());
    float speed = (float)(ratio < 0.99 ? 0.99 : ratio > 1.01 ? 1.01 : ratio);
    SDL_SetAudioStreamFrequencyRatio(audio, speed);
    if (speed < audio_stats.slowest) audio_stats.slowest = speed;
    if (speed > audio_stats.fastest) audio_stats.fastest = speed;
    if (audio_log && frame % 60u == 0)
        fprintf(stderr, "sound: frame %llu queue %d ms (smoothed %d) speed %.4f\n", (unsigned long long)frame,
                queued * 1000 / (int)kr_mixer_output_rate(), (int)(audio_fill * 1000.0 / kr_mixer_output_rate()), (double)speed);
}

static void open_audio(void) {
    const SDL_AudioSpec spec = {SDL_AUDIO_S16LE, 2, (int)kr_mixer_output_rate()};
    if (mute || unthrottled) return;             /* faster than real time has nothing to listen to */
    if (SDL_InitSubSystem(SDL_INIT_AUDIO))
        audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!audio || !SDL_ResumeAudioStreamDevice(audio)) {
        fprintf(stderr, "katana-recomp: no sound: %s\n", SDL_GetError());
        audio = NULL;
        return;
    }
    /* The cushion has to outlast one video frame and one piece of the device's size with
     * room to spare: 40 ms plus the device's piece, and never under 60 ms. */
    SDL_AudioSpec device = {0};
    int piece = 0, piece_ms = 0;
    if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(audio), &device, &piece) && device.freq > 0)
        piece_ms = piece * 1000 / device.freq;
    int target_ms = 40 + piece_ms < 60 ? 60 : 40 + piece_ms > 200 ? 200 : 40 + piece_ms;
    /* Keep the ordinary response time unless the user chose HD sound
     * with preloading. Two more blanks cover short bursts of work as
     * scenery changes. Longer host stalls still show up in the counts. */
    if (hd_audio && (preload_chd || resident_count)) target_ms = target_ms < 167 ? target_ms + 33 : 200;
    audio_target = target_ms * spec.freq / 1000;
    if (hd_audio) fprintf(stderr, "katana-recomp: HD audio at %d Hz\n", spec.freq);
    audio_log = getenv("KR_LOG_SOUND") != NULL;
    fprintf(stderr, "katana-recomp: sound: %s, %d Hz in pieces of %d ms, %d ms kept queued\n",
            SDL_GetCurrentAudioDriver(), device.freq, piece_ms, target_ms);
    if (ramp_frames)
        fprintf(stderr, "katana-recomp: sound: level and pan changes ramp over %u samples\n", ramp_frames);
    kr_mixer_set_ramp(ramp_frames);
    kr_mixer_set_sink(on_audio, NULL);
}

/* ---- save states ------------------------------------------------------------------------------------
 * F5 saves the machine in FOLDER/quick.state (--states, default "states") and F9 loads it back,
 * each at the next safe point (docs/state.md), which comes after every vertical blank.
 * --load-state FILE starts from a snapshot and --save-state N:FILE writes one at safe point N,
 * for checks; KR_STATE_HASHES=FILE writes each safe point's fingerprints, as the headless
 * runner does. */
static const char *state_folder = "states";
static const char *start_state, *save_path;
static uint64_t save_at;
static uint64_t safe_points;                /* in the state, as the host's: the numbers go on after a load */
static FILE *state_hashes;
static char notice[48];
static uint64_t notice_until;               /* host nanoseconds */

static void set_title(void) {
    char title[256];
    int n = snprintf(title, sizeof title, "%s  |  %llu fps, %llu rendered", kr_play_name, (unsigned long long)last_fps,
                     (unsigned long long)last_rendered);
    if (net && n > 0 && (size_t)n < sizeof title)
        n += snprintf(title + n, sizeof title - (size_t)n, "  |  online: %s", kr_net_status(net));
    if (notice[0] && SDL_GetTicksNS() < notice_until && n > 0 && (size_t)n < sizeof title)
        snprintf(title + n, sizeof title - (size_t)n, "  |  %s", notice);
    SDL_SetWindowTitle(window, title);
}

static void notice_for(const char *what, unsigned seconds) {
    snprintf(notice, sizeof notice, "%s", what);
    notice_until = SDL_GetTicksNS() + (uint64_t)seconds * UINT64_C(1000000000);
    set_title();
}

static void say(const char *what, const char *path) {
    fprintf(stderr, "katana-recomp: state: %s %s at safe point %llu\n", what, path, (unsigned long long)safe_points);
    notice_for(what, 3);
}

/* A state file is replaced whole or not at all. */
static int write_state(kr_ctx *c, const char *path) {
    size_t size = kr_state_size();
    uint8_t *buffer = malloc(size);
    char temp[1100];
    snprintf(temp, sizeof temp, "%s.new", path);
    SDL_ClearError();
    int ok = buffer && kr_state_save(c, buffer, size) == size;
    SDL_IOStream *out = ok ? SDL_IOFromFile(temp, "wb") : NULL;
    ok = out && SDL_WriteIO(out, buffer, size) == size;
    if (out && !SDL_CloseIO(out)) ok = 0;
    free(buffer);
    if (ok) ok = put_in_place(temp, path);
    if (!ok && *SDL_GetError()) fprintf(stderr, "katana-recomp: state: %s\n", SDL_GetError());
    if (!ok && out) SDL_RemovePath(temp);
    return ok;
}

static int read_state(kr_ctx *c, const char *path) {
    size_t size = 0;
    void *data = SDL_LoadFile(path, &size);
    int ok = data && kr_state_load(c, data, size);
    SDL_free(data);
    return ok;
}

/* As soon as there can be a snapshot: not while the game loads, if a port's C does that (kr_state_save_soon) */
static void save_as_told(kr_ctx *c) {
    if (!write_state(c, save_path)) {
        fprintf(stderr, "katana-recomp: state: could not write %s\n", save_path);
        finish(1);
    }
    say("saved", save_path);
    save_path = NULL;
}
#ifdef KR_STANDALONE
#define QUICK_STATE "quick-native.state"
#else
#define QUICK_STATE "quick.state"
#endif
static char quick_state[1024];
static void save_quickly(kr_ctx *c) {
    save_wanted = 0;
    SDL_CreateDirectory(state_folder);
    say(write_state(c, quick_state) ? "saved" : "could not save", quick_state);
}

/* After a load: the sound queued is from the run left behind, and the pace starts again. A run
 * without sound (--mute, --unthrottled) mixes none, and a state it saved says so: with sound,
 * the mixer now makes up for all of it at once, which puts every voice where it should be and
 * is not to be heard. */
static void loaded(void) {
    sound_settling = 1;                          /* until the next frame */
    check_from = 0;                              /* the rewind checkpoints start again too */
    if (audio) SDL_ClearAudioStream(audio);
    pace.deadline = 0;
    second_frames = 0;
    second_requests = presented_requests = requests;
}

static int write_ppm(const char *path, const uint8_t *rgb, unsigned w, unsigned h);

/* Frames up to `sure` are final: hand on their fingerprints, lines and pictures. */
static void hand_on(uint64_t sure) {
    for (uint64_t f = final_frames + 1; f <= sure; f++) {
        const frame_print *t = &tentative[f % USED];
        if (!t->safe_point) continue;               /* It had no safe point. */
        if (f % 30u == 0) kr_net_fingerprint(net, f, t->game);
        if (state_hashes) {
            fprintf(state_hashes, "%llu %llu %016llx %016llx\n", (unsigned long long)t->safe_point,
                    (unsigned long long)t->cycles, (unsigned long long)t->game, (unsigned long long)t->host);
            fflush(state_hashes);
        }
    }
    if (sure > final_frames) final_frames = sure;
    for (unsigned i = 0; i < shot_count; i++) {
        if (shots[i].done || !shots[i].rgb || shots[i].at > final_frames) continue;
        if (!write_ppm(shots[i].path, shots[i].rgb, shots[i].width, shots[i].height)) finish(1);
        free(shots[i].rgb);
        shots[i].rgb = NULL;
        shots[i].done = 1;
        shots_done++;
    }
}

/* Caught up after going back: what comes next is seen and heard. */
static void caught_up(void) {
    uint64_t stall = SDL_GetTicksNS() - rollback_stats.again_since;
    again = 0;
    rollback_stats.again_ns += stall;
    if (stall > rollback_stats.stall_ns) rollback_stats.stall_ns = stall;
}

static void take_checkpoint(kr_ctx *c) {
    uint64_t took = SDL_GetTicksNS();
    if (!kr_state_checkpoint(c, frame)) {
        fprintf(stderr, "katana-recomp: no rollback checkpoint at frame %llu\n", (unsigned long long)frame);
        finish(1);
    }
    rollback_stats.checkpoint_ns += SDL_GetTicksNS() - took;
    rollback_stats.checkpoints++;
}

/* Back to the end of frame `to`: the frames since are played again, unseen, up to head. A frame has no safe point if a
 * port's C waited for something all through it (docs/port.md). Then it goes back to the last one before. */
static void go_back(kr_ctx *c, uint64_t to) {
    uint64_t took = SDL_GetTicksNS();
    for (unsigned i = kr_state_kept(); i--;) {
        if (kr_state_kept_id(i) > to) continue;
        to = kr_state_kept_id(i);
        break;
    }
    if (!kr_state_rewind(c, to)) {
        fprintf(stderr, "katana-recomp: frame %llu is no longer kept to go back to\n", (unsigned long long)to);
        finish(1);
    }
    /* A corrected run can reach a render request later, or never reach it at all. Do not
     * hand on the picture from the prediction just discarded. The request count rewinds too. */
    for (unsigned i = 0; i < shot_count; i++) {
        if (!shots[i].rgb || shots[i].request <= requests) continue;
        free(shots[i].rgb);
        shots[i].rgb = NULL;
    }
    rollback_stats.rewind_ns += SDL_GetTicksNS() - took;
    if (!again) rollback_stats.again_since = took;      /* else further back, still catching up */
    again = 1;
    rollback_stats.rollbacks++;
    rollback_stats.frames_again += head - to;
    rollback_stats.at_once += head - to;
    if (rollback_stats.at_once > rollback_stats.longest) rollback_stats.longest = rollback_stats.at_once;
}

/* --rollback-check N: what the worst line would ask of this machine, with nobody else there. After
 * every frame it goes back N frames and plays them again with the readings they had. Every half
 * second the game has to be as it was before, by the fingerprint that online players compare. */
static void check_safe_point(kr_ctx *c) {
    static uint64_t print;
    static int compare;
    if (again) {
        if (frame >= head) {
            caught_up();
            if (compare && kr_state_hash(c, KR_STATE_GAME) != print) {
                tell("rollback check: frame %llu came out different when it was played again",
                     (unsigned long long)frame);
                finish(5);
            }
            checks += (unsigned)compare;
        }
        take_checkpoint(c);
        return;
    }
    take_checkpoint(c);
    if (!check_from) check_from = frame;
    if (frame < check_from + rollback_check) return;
    head = frame;
    rollback_stats.at_once = 0;
    compare = frame % 30u == 0;
    if (compare) print = kr_state_hash(c, KR_STATE_GAME);
    go_back(c, frame - rollback_check);
}

static void rollback_safe_point(kr_ctx *c) {
    kr_net_poll(net, 0);
    if (again && frame >= head) caught_up();
    tentative[frame % USED].safe_point = safe_points;
    tentative[frame % USED].cycles = kr_cycles;
    if (frame % 30u == 0 || state_hashes) tentative[frame % USED].game = kr_state_hash(c, KR_STATE_GAME);
    if (state_hashes) tentative[frame % USED].host = kr_state_hash(c, KR_STATE_HOST);
    take_checkpoint(c);
    /* The last frame of a run (--frames) waits for everyone's readings, so that it ends final. */
    int last = frame_limit && frame >= frame_limit && !again;
    while (last && known_by_all() < frame && kr_net_poll(net, 2)) SDL_PumpEvents();
    uint64_t wrong = first_wrong(), sure = known_by_all();
    if (sure > frame) sure = frame;
    if (wrong && sure >= wrong) sure = wrong - 1;
    hand_on(sure);
    /* Once for each picture. While frames are played again the next reading may come, and show
     * the guess in one of them to be wrong too: when the others steer, nearly every time. Going
     * back for it at once would play the frames since a third time before anything is shown,
     * and while that goes on the reading after it comes. The next picture is soon enough. (The
     * frames not reached yet are played with what has come as it is.) */
    if (wrong && (!corrected || last)) {
        corrected = 1;
        go_back(c, wrong - 1);
        for (unsigned port = 0; port < KR_NET_PORTS; port++)
            if (compared[port] > wrong - 1) compared[port] = wrong - 1;
        return;
    }
    if (last) finish(0);
}

static void on_safe_point(kr_ctx *c, void *user) {
    (void)user;
    snprintf(quick_state, sizeof quick_state, "%s/" QUICK_STATE, state_folder);
    safe_points++;
    if (slow_ns) SDL_DelayPrecise(slow_ns);
    if (start_state) {
        if (!read_state(c, start_state)) {
            fprintf(stderr, "katana-recomp: state: %s is not a save state this build can load\n", start_state);
            finish(1);
        }
        loaded();
        say("loaded", start_state);
        start_state = NULL;
    }
    if (save_path && safe_points >= save_at) kr_state_save_soon(c, save_as_told);
    else if (save_wanted && !kr_state_save_soon(c, save_quickly) && save_wanted++ == 30) notice_for("saves as soon as it can", 3);
    if (load_wanted) {
        load_wanted = save_wanted = 0;               /* A save that waits was of what is left behind now. */
        kr_port_saver = NULL;
        if (read_state(c, quick_state)) {
            loaded();
            say("loaded", quick_state);
        } else {
            say("nothing this build can load in", quick_state);
        }
    }
    if (net && rollback) rollback_safe_point(c);
    if (net) {
        if (!rollback && frame % 30u == 0) kr_net_fingerprint(net, frame, kr_state_hash(c, KR_STATE_GAME));
        static uint64_t told;
        if (kr_net_desync(net) && kr_net_desync(net) != told) {
            told = kr_net_desync(net);
            fprintf(stderr, "katana-recomp: online: the games went out of step at frame %llu\n", (unsigned long long)told);
            notice_for("out of step with the others", 30);
        }
    }
    if (state_hashes && !(net && rollback) && !again) {     /* rollback: a frame's line once it is final */
        fprintf(state_hashes, "%llu %llu %016llx %016llx\n", (unsigned long long)safe_points,
                (unsigned long long)kr_cycles, (unsigned long long)kr_state_hash(c, KR_STATE_GAME),
                (unsigned long long)kr_state_hash(c, KR_STATE_HOST));
        fflush(state_hashes);
    }
    if (rollback_check) check_safe_point(c);         /* last: it may go back */
}

/* ---- the picture's shape ------------------------------------------------------------------------------ */

/* --aspect: 16:9, 64:27 and so on, or the window's */
static int read_aspect(void) {
    unsigned width, height;
    char more;
    follows_window = !strcmp(aspect, "window");
    if (follows_window) return 1;
    if (sscanf(aspect, "%5u:%5u%c", &width, &height, &more) != 2 || !width || !height) return 0;
    kr_gl_shape(width, height);
    return 1;
}

static void follow_window(void) {
    int w, h;
    if (follows_window && SDL_GetWindowSizeInPixels(window, &w, &h) && w > 0 && h > 0) kr_gl_shape((unsigned)w, (unsigned)h);
}

/* As large as the picture is at this scale, if there is room for that. A window that decides about the picture is 16:9 at first. */
static void first_size(unsigned scale, int *width, int *height) {
    if (follows_window) kr_gl_shape(16, 9);
    unsigned w = (640u + 2u * kr_gl_beside(640, 480)) * scale, h = 480u * scale;
    SDL_Rect room;
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &room) && room.w > 0 && w > (unsigned)room.w) {
        h = h * (unsigned)room.w / w;
        w = (unsigned)room.w;
    }
    *width = (int)w;
    *height = (int)h;
}

/* ---- host hooks ------------------------------------------------------------------------------------- */

/* Optional local test driver. Commands use only stdin and stdout from the
 * parent process, never a socket or a user's active game. Pause before Maple
 * sampling. A step of N frames returns at the next input boundary after N
 * readings. Screenshots are the last completed render, not a desktop grab. */
static kr_agent_observer agent_observe;

int kr_overlay_agent_observer(kr_agent_observer observer) {
    if (agent_stdio) agent_observe = observer;
    return agent_stdio;
}

static void agent_report(kr_ctx *c) {
    char game[1024] = "{}";
    if (agent_observe) agent_observe(c, game, sizeof game);
    printf("{\"frame\":%llu,\"renders\":%llu,\"game\":%s}\n",
           (unsigned long long)frame, (unsigned long long)requests, game);
    fflush(stdout);
}

static void agent_input(kr_ctx *c) {
    static unsigned remaining, buttons[2];
    if (frame > 1 && !remaining) agent_report(c);
    while (!remaining) {
        char line[96], extra;
        if (!fgets(line, sizeof line, stdin)) finish(0);
        if (!strchr(line, '\n')) finish(2);
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "quit")) finish(0);
        if (!strcmp(line, "state")) {
            agent_report(c);
            continue;
        }
        if (!strcmp(line, "shot")) {
            if (save_ppm("frame.ppm", 1)) agent_report(c);
            else puts("{\"error\":\"frame unavailable\"}");
        } else {
            unsigned count;
            if (sscanf(line, "step %6u %6u %6u %c", &count, &buttons[0], &buttons[1], &extra) == 3 &&
                count && count <= 7200 && buttons[0] <= 0x3ffffu && buttons[1] <= 0x3ffffu) {
                remaining = count;
                break;
            }
            puts("{\"error\":\"expected state, shot, step FRAMES P1 P2 or quit\"}");
        }
        fflush(stdout);
    }
    --remaining;
    SDL_PumpEvents();
    for (unsigned p = 0; p < 2; ++p) {
        unsigned b = buttons[p];
        kr_maple_set_port(p, (uint16_t)b, 128, 128, (b & 65536) ? 255 : 0, (b & 131072) ? 255 : 0);
    }
}

static void wait_for(uint64_t ns) {
    if (ns) SDL_DelayPrecise(ns);
}

static void on_vblank(kr_ctx *c) {
    frame++;
    tentative[frame % USED].safe_point = 0;     /* not yet */
    if (again && frame > head) caught_up();     /* with no safe point at head to say so */
    if (again) {                                /* after a rollback: the readings known, nothing shown */
        if (net) rollback_readings();
        else
            for (int port = 0; port < players; port++) give(port, &used[frame % USED][port]);
        return;
    }
    sound_settling = 0;
    /* Online a reading goes out at once, while this machine still waits for the frame's time: it
     * has a line to travel. Alone it is taken after the wait, below. */
    if (agent_stdio) agent_input(c);
    else if (net) read_input();
    else pace_audio(fast_forward);
    if (online_relaunch_pending) {
        online_relaunch_pending = 0;
        execute_relaunch(&online_relaunch_req);
    }
    if (leave_online_pending) {
        leave_online_pending = 0;
        execute_relaunch(NULL);
    }
    readers_take_in();                          /* images read in the background */
    pack_uploaded = 0;

    if (kr_overlay_has_callbacks() && kr_overlay_is_modal()) {
        kr_gl_overlay_restore();
        kr_overlay_run_draw();
    }

    /* Hold the virtual 60 Hz against the host clock, and with rollback the pictures to an even
     * beat (kr_pace.h). */
    int plays_again = (net && rollback) || rollback_check;
    if (unthrottled) pace.deadline = 0;
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    follow_window();
    kr_gl_present(w, h);
    if (save_present) {
        char name[64];
        snprintf(name, sizeof name, "katana-frame-%03u.ppm", ++manual_shots);
        if (save_presented(name, w, h)) fprintf(stderr, "katana-recomp: saved %s\n", name);
        save_present = 0;
    }
    for (unsigned i = 0; i < shot_count; i++) {
        if (!shots[i].presented || shots[i].done || shots[i].request != frame) continue;
        if (!save_presented(shots[i].path, w, h)) finish(1);
        fprintf(stderr, "katana-recomp: presented frame %llu render %llu, %d x %d\n",
                (unsigned long long)frame, (unsigned long long)kr_gl_shown(), w, h);
        shots[i].done = 1;
        shots_done++;
    }
    if (shot_count && shots_done == shot_count && !frame_limit) finish(0);
    if (log_shown)
        fprintf(stderr, "katana-recomp: shown: frame %llu render %llu\n", (unsigned long long)frame, (unsigned long long)kr_gl_shown());
    if (plays_again) wait_for(kr_pace_even(&pace, SDL_GetTicksNS()));
    kr_pace_shown(&pace, SDL_GetTicksNS());
    SDL_GL_SwapWindow(window);
    presented_requests = requests;
    wait_for(kr_pace_wait(&pace, SDL_GetTicksNS()));
    uint64_t now = SDL_GetTicksNS();
    kr_pace_go(&pace, now, plays_again ? KR_PACE_FRAME : KR_PACE_LATE);
    if (with_display && kr_pace_too_slow(&pace)) follow_display(1);
    /* Right before the game goes on and asks for it. A quick machine waits most of a frame, and
     * what the player does in that time still counts. */
    if (!agent_stdio && !net) read_input();
    if (input_at) input_age_ns += SDL_GetTicksNS() - input_at;
    shake_pads(c);

    second_frames++;
    if (now - second_start >= UINT64_C(1000000000)) {
        last_fps = second_frames;
        last_rendered = requests - second_requests;
        set_title();
        second_start = now;
        second_frames = 0;
        second_requests = requests;
    }
    if (frame_limit && frame >= frame_limit && !rollback) finish(0);   /* rollback: at its safe point, once final */
}

/* Nobody sees the pictures of frames that are played again, but the last of them may still be on their way when that is over. */
#define ON_THEIR_WAY 3u
static int on_picture_aside(int begins) {
    return kr_gl_picture_aside(begins, !again || frame + ON_THEIR_WAY > head || shots_done < shot_count);
}
static void on_picture_keep(uint32_t to) { kr_gl_picture_keep(to, !again); }     /* It has it since the first time. */

static void on_render(int incomplete) {
    requests++;
    int shooting = 0;
    for (unsigned i = 0; i < shot_count; i++)
        if (!shots[i].presented && shots[i].request == requests && !shots[i].done) shooting = 1;
    if (again && !shooting) {
        /* A capture can depend on earlier draws to the same buffer, for example the upper
         * half of a split screen. Rebuild it on the GPU while a capture is outstanding.
         * Ordinary rollback only needs the part of a render that the game can read back. */
        if (shots_done < shot_count) {
            kr_gl_probe(-1, -1);
            kr_gl_render(incomplete);
        } else kr_gl_render_quietly(incomplete);
        return;
    }
    /* --probe lists the polygons under one pixel for the frames being saved. */
    kr_gl_probe(shooting && probe_x >= 0 ? probe_x : -1, probe_y);
    kr_gl_render(incomplete);
    if (kr_overlay_has_callbacks()) {
        kr_gl_overlay_snapshot();
        kr_overlay_run_draw();
    }
    for (unsigned i = 0; i < shot_count; i++) {
        if (shots[i].presented || shots[i].request != requests || shots[i].done) continue;
        if (rollback) {                         /* kept until its frame is final, drawn again if it is played again */
            kr_gl_size(&shots[i].width, &shots[i].height);
            free(shots[i].rgb);
            shots[i].rgb = malloc((size_t)shots[i].width * shots[i].height * 3u);
            if (!shots[i].rgb || !kr_gl_read_rgb(shots[i].rgb, 0)) finish(1);
            shots[i].at = frame;
            continue;
        }
        if (!save_ppm(shots[i].path, 0)) finish(1);
        shots[i].done = 1;
        shots_done++;
    }
    if (shot_count && shots_done == shot_count && !frame_limit) finish(0);
}

static const kr_host host = {on_vblank, on_render, kr_gl_pvr_write, kr_gl_ta_begin, kr_gl_picture_pass, kr_gl_ta_parameter,
                             kr_gl_frame_read, kr_gl_beside, on_picture_aside, kr_gl_picture_differs, kr_gl_picture_leave_out,
                             on_picture_keep, kr_gl_picture_is_kept};

static void *load_gl(const char *name) {
    return (void *)SDL_GL_GetProcAddress(name);
}

/* ---- start-up ----------------------------------------------------------------------------------------- */

static int usage(const char *program) {
    fprintf(stderr,
            "usage: %s [DISC | 1ST_READ.BIN --disc DISC] [--cdda AUDIO] [--ramp MS] [--hd-audio] [--bindings FILE]\n"
            "       [--memory FOLDER] [--textures FOLDER [--preload-textures] [--wait-for-textures]]\n"
            "       [--dump-textures FOLDER] [--preload-chd]\n"
            "       [--scale N] [--msaa 0|2|4|8] [--hd-picture] [--aspect W:H|window | --wide] [--fullscreen] [--no-vsync]\n"
            "       [--mute] [--unthrottled]\n"
            "       [--linear-light | --no-linear-light] [--sharpen 0..100] [--surface-filter 0|2|4|8|16]\n"
            "       [--hd-cinematics | --4k-cinematics | --no-hd-cinematics]\n"
            "       [--agent-stdio]  (isolated offline driver, explicit disc required)\n"
            "       [--frames N] [--shot REQUEST=FILE.ppm] [--present-shot FRAME=FILE.ppm] [--probe X,Y] [--load-address ADDR]\n"
            "       [--states FOLDER] [--load-state FILE] [--save-state N:FILE]\n"
            "       [--host [ADDRESS:]PORT [--open-port] [--online-players N] [--input-delay FRAMES] | --join HOST[:PORT]]\n"
            "       [--rollback FRAMES] [--rollback-check FRAMES]"
#ifndef KR_STANDALONE
            " [--no-port]"
#endif
            "\n"
            "       %s [--bindings FILE] --print-bindings\n"
            "DISC is a .chd or .gdi image, or a folder written by tools/dcdisc.py tracks (default:\n"
            "KR_DISC). Without a boot executable the program takes IP.BIN and the boot file from the\n"
            "disc, after checking the boot file is the one it was made from; it reads options.txt\n"
            "beside it first, logs to last-run.log there, and without a DISC finds one: the one in\n"
            "disc.txt there, the only image in its folder or its disc folder, or one picked in a dialog.\n"
            "AUDIO holds a folder disc's music as written by tools/dcdisc.py audio (default: KR_CDDA,\n"
            "then DISC); an image holds its own. --ramp softens level and pan changes\n"
            "on a sounding voice over MS milliseconds (0 to 20; default 0, as the game asks).\n"
            "--hd-audio enhances low-rate voices and outputs the complete mix at 48 kHz with linked peak protection.\n"
            "--preload-chd reads the compressed CHD before play (up to 1 GiB and one eighth of system RAM).\n"
            "--preload-textures uploads up to 2 GiB of pack images before play. Esc skips the rest.\n"
            "--no-hd-audio, --no-hd-picture and --no-textures turn off those options from options.txt.\n"
            "--memory keeps the memory units in FOLDER, so the game can save: A1.bin is the one\n"
            "in port A, made if missing; A2.bin to D2.bin are used if they are there.\n"
            "--textures draws a texture pack's PNG images in place of the game's textures;\n"
            "--hd-picture filters the completed picture as it fits the window.\n"
            "--linear-light averages light when shrinking. --sharpen adds detail (0 disables it).\n"
            "Either effect enables HD presentation. --no-hd-picture resets both.\n"
            "--surface-filter sets anisotropy on opaque mipmapped originals (0 disables it).\n"
            "--aspect 16:9 shows more at the left and the right than a console would, for that shape or any\n"
            "other up to 4:1, and --aspect window for the window's own; --wide is --aspect 16:9;\n"
            "--hd-cinematics or --4k-cinematics filters movie surfaces at 1080 or 2160 lines before drawing;\n"
            "--no-hd-cinematics disables either movie option from options.txt.\n"
            "--present-shot captures that window before swap, by video frame instead of render request;\n"
            "--dump-textures writes the game's textures as PNG images named for a pack;\n"
            "--wait-for-textures reads each pack image when first drawn, and waits for it.\n"
            "Without --bindings: arrows or WASD are the direction pad, J K U I = A B X Y,\n"
            "Q E = triggers, Enter = Start, Tab = fast forward, and every gamepad plays. A FILE\n"
            "changes that, can give the mouse a part and players 2 to 4 their own controllers;\n"
            "--print-bindings shows its form.\n"
            "Always: F5 = save the game's state, F9 = load it back, F10 = let go of or take the\n"
            "mouse, F11 = full screen, F12 = save the frame, Esc = quit. A state is kept in\n"
            "FOLDER/" QUICK_STATE " (--states, default states); --load-state starts from one, and\n"
            "--save-state writes one at the Nth frame's safe point.\n"
            "Online (docs/online.md): --host PORT hosts on that UDP port (7845 is the usual one, 0\n"
            "picks a free one; ADDRESS: listens on that address only, 127.0.0.1 for this machine)\n"
            "for --online-players N (2 to 4, default 2) with --input-delay FRAMES (1 to 30, default\n"
            "3); --open-port has the router asked to let the others in for as long as that takes;\n"
            "--join HOST[:PORT] plays with a host, on port B, C or D. Every player needs the\n"
            "same build and disc, and no memory units. --rollback FRAMES (1 to 30) waits for no one:\n"
            "the others' readings not in yet are guessed, up to that many frames ahead, and when a\n"
            "guess was wrong the frames since are played again at once, unseen. --rollback-check FRAMES\n"
            "tries this machine alone: after every frame it goes back that many and plays them again.\n"
#ifdef KR_STANDALONE
            "Native build. Online play requires matching native versions.\n",
#else
            "--no-port runs the recompiled routines where the game has its own code rewritten in C.\n",
#endif
            program, program);
    return 2;
}

/* What two machines must share to play together: the code, as the dispatch tables give it. */
static uint64_t net_revision;
static uint8_t (*net_probe)(void);

void kr_overlay_register_net_features(uint64_t revision, uint8_t (*probe)(void)) {
    net_revision = revision;
    net_probe = probe;
}

uint8_t kr_overlay_net_features(void) { return net ? kr_net_features(net) : 0; }

static uint64_t code_identity(void) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    for (uint32_t i = 0; i < kr_fn_count; i++) h = (h ^ kr_fn_table[i].addr) * UINT64_C(0x100000001B3);
#ifdef KR_STANDALONE
    /* No shared fallback. A different native game revision is a different session. */
    h = (h ^ UINT64_C(0x4e41544956450001)) * UINT64_C(0x100000001B3);
    h = (h ^ KR_NATIVE_REVISION) * UINT64_C(0x100000001B3);
    h = (h ^ kr_port_revision()) * UINT64_C(0x100000001B3);
    for (unsigned i = 0; i < sizeof kr_boot_sha256; i++)
        h = (h ^ kr_boot_sha256[i]) * UINT64_C(0x100000001B3);
#else
    for (uint32_t i = 0; i < kr_continuation_count; i++)
        h = (h ^ kr_continuation_table[i].addr) * UINT64_C(0x100000001B3);
#endif
    if (classic_mode) h ^= UINT64_C(0x434C415353494301);
    else h ^= net_revision;
#ifdef KR_FRAME_CLOCK
    /* Two players can agree on an older machine, but the other clock cannot be selected at run time.
     * A distinct identity makes even an old host refuse this build before the game starts. */
    h = (h ^ UINT64_C(0x4652414D45000001)) * UINT64_C(0x100000001B3);
    h = (h ^ KR_PATIENCE) * UINT64_C(0x100000001B3);
#ifdef KR_WAIT_REVISION
    h = (h ^ KR_WAIT_REVISION) * UINT64_C(0x100000001B3);
#endif
#endif
    return h;
}

int kr_overlay_is_player(void) { return 1; }
int kr_overlay_classic_mode(void) { return classic_mode; }
int kr_overlay_is_online(void) { return net != NULL; }
unsigned kr_overlay_net_rtt(void) { return net ? kr_net_rtt(net) : 0; }
unsigned kr_overlay_net_port(void) { return net ? kr_net_port(net) : 0; }
const char *kr_overlay_net_status(void) { return net ? kr_net_status(net) : ""; }
uint64_t kr_overlay_code_identity(void) { return code_identity(); }
void kr_overlay_launch_online(const kr_online_launch_req *req) {
    if (!req || agent_stdio) return;
    online_relaunch_req = *req;
    online_relaunch_pending = 1;
}
int kr_overlay_last_online(kr_online_launch_req *req) {
    *req = last_online_req;
    return last_online_req.mode != 0;
}
void kr_overlay_leave_online(void) {
    leave_online_pending = 1;
}

static int own_stack;                       /* the game has one (kr_stack.c) */

/* ---- while players are still to come (kr_waiting.h, docs/online.md#waiting) ----------------------------- */

/* With whom to play, as the options say */
typedef struct {
    int hosting, relay_host;
    unsigned port, players, delay;
    const char *address, *relay;            /* the host's own, or whose game to join; or where both meet */
    uint32_t room;
} meeting;

static int open_port;                       /* --open-port: the router is asked at once */

/* KR_PLAY_WAITING=MS:WHAT,... stages input on that page as KR_PLAY_INPUT does in the game, and shot=FILE.ppm saves the window */
static const char *waiting_script;
static char waiting_shot[1024];
static void play_waiting_script(uint64_t ms) {              /* One thing at a time, however long a picture takes to draw */
    if (!waiting_script || !*waiting_script || waiting_shot[0]) return;
    char *end, what[1024];
    unsigned long at = strtoul(waiting_script, &end, 10);
    if (ms < at) return;
    size_t n = *end == ':' ? strcspn(end + 1, ",") : 0;
    if (!n || n >= sizeof what) {
        fprintf(stderr, "katana-recomp: KR_PLAY_WAITING: not MS:WHAT at %s\n", waiting_script);
        waiting_script = NULL;
        return;
    }
    memcpy(what, end + 1, n);
    what[n] = 0;
    waiting_script = end + 1 + n + (end[1 + n] == ',');
    if (!strncmp(what, "shot=", 5)) SDL_strlcpy(waiting_shot, what + 5, sizeof waiting_shot);
    else stage(what);
}

static void show_waiting(const kr_waiting *w) {
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    follow_window();
    kr_waiting_draw(w);
    kr_gl_present(width, height);
    if (waiting_shot[0]) {
        save_presented(waiting_shot, width, height);
        waiting_shot[0] = 0;
    }
    SDL_GL_SwapWindow(window);
}

static kr_waiting_act waiting_event(kr_waiting *w, const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        if (e->key.repeat) break;
        if (e->key.scancode == SDL_SCANCODE_F11) {
            fullscreen = !fullscreen;
            SDL_SetWindowFullscreen(window, fullscreen);
            break;
        }
        if (is_shortcut(&e->key, SDLK_C)) return kr_waiting_copy(w);
        return kr_waiting_key(w, map_overlay_key(e->key.scancode));
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (pad_slot(e->gbutton.which) >= 0) return kr_waiting_key(w, map_overlay_pad(e->gbutton.button));
        break;
    case SDL_EVENT_MOUSE_MOTION:
        return place_pointer(e) ? kr_waiting_mouse(w, pointer.x, pointer.y, 0) : KR_WAITING_NOTHING;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {                     /* A finger on a screen has not moved there before. */
        int width = 0, height = 0;
        SDL_GetWindowSize(window, &width, &height);
        if (e->button.which != STAGED_POINTER) kr_gl_window_to_virtual(width, height, e->button.x, e->button.y, &pointer.x, &pointer.y);
        return kr_waiting_mouse(w, pointer.x, pointer.y, e->button.button == SDL_BUTTON_LEFT);
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {                   /* one step for each push of the left stick */
        static int pushed[2];
        if (e->gaxis.axis > SDL_GAMEPAD_AXIS_LEFTY || pad_slot(e->gaxis.which) < 0) break;
        int *is = &pushed[e->gaxis.axis], was = *is, far_out = e->gaxis.value < -16000 || e->gaxis.value > 16000;
        if (far_out || (e->gaxis.value > -8000 && e->gaxis.value < 8000)) *is = far_out;
        if (!was && *is) return kr_waiting_key(w, e->gaxis.value < 0 ? KR_OVK_LEFT : KR_OVK_RIGHT);
        break;
    }
    case SDL_EVENT_GAMEPAD_ADDED: add_pad(e->gdevice.which); break;
    case SDL_EVENT_GAMEPAD_REMOVED: remove_pad(e->gdevice.which); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: look_at_bindings(); break;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED: follow_display(0); break;
    }
    return KR_WAITING_NOTHING;
}

static uint8_t features;                    /* what net_probe has found, once */
static int probed;

/* Begin a session. 0 if that is not possible, and why. */
static int meet(const meeting *m, char *error, size_t size) {
    if (m->relay)
        net = kr_net_relay(m->relay, m->room, m->relay_host, m->delay, code_identity(), error, size);
    else
        net = m->hosting ? kr_net_host(m->address, (unsigned short)m->port, m->players, m->delay, code_identity(), error, size)
                         : kr_net_join(m->address, code_identity(), error, size);
    if (!net) return 0;
    if (!classic_mode && net_probe && !probed) features = net_probe();
    probed = 1;
    kr_net_offer(net, features);
    /* Without a stack of the game's own a frame that ends in C has its safe point later than the others have it. */
    kr_net_offer_port(net, kr_port_off || !own_stack || !kr_port_revision() ? 0 : kr_port_revision() + KR_SAFE_POINT_RULES);
    if (m->hosting)
        fprintf(stderr, "katana-recomp: online: hosting %u players on UDP port %u\n", m->players, (unsigned)kr_net_listening(net));
    return 1;
}

/* Everybody is there, but can they play together? NULL if so. */
static const char *do_not_match(void) {
#ifdef KR_STANDALONE
    if (!kr_net_same_port(net)) return "all players need the same native game and rollback support";
#endif
    return NULL;
}

/* What the page needs to know before anybody has come */
static kr_waiting first_look(const meeting *m) {
    kr_waiting w = {.hosting = m->hosting || m->relay_host, .players = m->hosting || m->relay ? m->players : 0, .here = 1, .port = m->port,
                    .room = m->relay ? m->room : 0, .leads_back = from_menu};
    if (m->hosting && m->address) {
        w.only_here = !strncmp(m->address, "127.", 4) || !strcmp(m->address, "localhost");
        SDL_strlcpy(w.inside, m->address, sizeof w.inside);
    } else if (m->hosting) {
        w.inside_is_public = kr_router_inside(w.inside);
#ifdef _WIN32
        w.on_windows = 1;
#endif
    } else if (m->address) {
        const char *colon = strrchr(m->address, ':');
        snprintf(w.address, sizeof w.address, "%.*s", colon ? (int)(colon - m->address) : (int)strlen(m->address), m->address);
        w.port = colon ? (unsigned)strtoul(colon + 1, NULL, 10) : KR_NET_DEFAULT_PORT;
    }
    return w;
}

/* Wait until every player is there: 1. It has come to nothing: 0. The player does not want to wait: -1. Whoever has come from a menu of
 * the game is told on the page what went wrong, and can try again. Else nobody may be there to read it, and the program ends. */
static int wait_for_players(const meeting *m) {
    static char reason[160];
    kr_waiting w = first_look(m);
    uint64_t began = SDL_GetTicks(), drawn = 0;
    int over = 0;
    waiting_script = getenv("KR_PLAY_WAITING");
    pointer_free = 1;                           /* The arrow is the player's here. */
    hold_mouse();
    while (!over) {
        kr_waiting before = w;
        w.ms = SDL_GetTicks() - began;
        if (!net && !w.failed) {
            if (!meet(m, reason, sizeof reason)) w.failed = w.address[0] && strstr(reason, w.address) ? "the address leads nowhere" : reason;
            else if (m->hosting) w.port = kr_net_listening(net);
            if (net && m->hosting && open_port && !w.only_here) kr_way_in_ask((unsigned short)w.port, m->address, kr_play_name);
            open_port = 0;
        }
        if (net && !kr_net_poll(net, 10)) {
            snprintf(reason, sizeof reason, "%s", kr_net_status(net));
            /* Whoever is there before the host stays, and is let in when that one has come. */
            if (!from_menu || !strstr(reason, "did not answer")) w.failed = reason;
            kr_net_close(net);
            net = NULL;
        } else if (net) {
            kr_net_who(net, &w.here, &w.players);
            w.number = !w.hosting && w.here ? kr_net_port(net) + 1u : 0;
            over = kr_net_ready(net);
            if (over && (w.failed = do_not_match()) != NULL) {
                kr_net_close(net);
                net = NULL;
                over = 0;
            }
        } else {
            SDL_Delay(10);
        }
        if (w.failed && !from_menu) {
            tell("online: %s", w.failed);
            break;
        }
        if (w.failed && !before.failed) fprintf(stderr, "katana-recomp: online: %s\n", w.failed);

        kr_router how;
        int state = kr_way_in_state(&w.said, &how);
        w.router = state == 2 ? KR_WAITING_ANSWERED : state ? KR_WAITING_ASKING : KR_WAITING_NOT_ASKED;
        if (state == 2) {
            SDL_strlcpy(w.outside, how.outside, sizeof w.outside);
            w.outside_port = how.outside_port;
            w.how = how.how;
        }

        if (pointer_comes_back) pointer_comes_back--;
        play_waiting_script(w.ms);
        kr_waiting_act act = KR_WAITING_NOTHING;
        for (SDL_Event e; !over && act == KR_WAITING_NOTHING && SDL_PollEvent(&e);) {
            if (e.type == SDL_EVENT_QUIT) {
                from_menu = 0;                  /* The window was closed. That is not the way back. */
                act = KR_WAITING_LEAVE;
            } else {
                act = waiting_event(&w, &e);
            }
        }
        if (act == KR_WAITING_LEAVE) over = -1;
        else if (act == KR_WAITING_RETRY) w.failed = NULL, w.number = 0;
        else if (act == KR_WAITING_ASK && net) kr_way_in_ask((unsigned short)w.port, m->address, kr_play_name);
        else if (act == KR_WAITING_COPY) {
            char address[32];
            kr_waiting_address(&w, address);
            if (!SDL_SetClipboardText(address)) {
                fprintf(stderr, "katana-recomp: the address cannot be copied: %s\n", SDL_GetError());
                kr_waiting_copy_failed(&w);
            }
        }
        before.ms = w.ms;
        if (over || waiting_shot[0] || !drawn || SDL_GetTicks() - drawn >= 100u || memcmp(&before, &w, sizeof w)) {
            show_waiting(&w);
            drawn = SDL_GetTicks();
        }
    }
    kr_overlay_rect(-2000, 0, 4640, 480, 0x000000FFu);      /* The game begins with a dark picture. */
    pointer_free = 0;
    hold_mouse();
    return over;
}

/* 1 once everybody is there, 0 if nothing comes of it, -1 if the player has left. */
static int go_online(const meeting *m) {
    int met = wait_for_players(m);
    if (met <= 0) return met;
    fprintf(stderr, "katana-recomp: online: %s\n", kr_net_status(net));
    if (!classic_mode && net_probe)
        fprintf(stderr, "katana-recomp: online: features local=%02x shared=%02x\n",
                (unsigned)features, (unsigned)kr_net_features(net));
#ifndef KR_STANDALONE
    /* A port without a number cannot be compared with anybody's, so it stays off too. */
    kr_port_off |= !kr_net_same_port(net);
#endif
    if (kr_port_revision()) {
        int two = kr_net_players(net) == 2;
        fprintf(stderr, "katana-recomp: online: port %08x: %s\n", (unsigned)kr_port_revision(), no_port ? "switched off" : kr_port_off ?
                two ? "not used: the other side does not have it" : "not used: not everyone has it" : two ? "both have it" : "everyone has it");
    }
    set_title();
    return 1;
}

/* Full speed, whether this window is in front or not. Windows may run a program behind another
 * one more slowly, on a processor with two kinds of core on the slower ones, and let its waits
 * grow to 15.6 ms; but a match goes on behind another window, and the others wait for it
 * (docs/speed.md#two-kinds-of-core). A Windows too old for this says no, and nothing is lost. */
static void full_speed(void) {
#ifdef _WIN32
    typedef void *(__stdcall *this_process)(void);
    typedef int(__stdcall *set_information)(void *process, int which, void *state, unsigned long size);
    SDL_SharedObject *kernel = SDL_LoadObject("kernel32.dll");
    this_process self = kernel ? (this_process)SDL_LoadFunction(kernel, "GetCurrentProcess") : NULL;
    set_information set = kernel ? (set_information)SDL_LoadFunction(kernel, "SetProcessInformation") : NULL;
    /* ProcessPowerThrottling: version 1, about the speed (1) and the timers (4), both never held back */
    unsigned long state[3] = {1, 1 | 4, 0};
    if (self && set) set(self(), 4, state, sizeof state);
#endif
}

/* stderr to a file, in player mode, where the program may have no console. */
static void log_to(const char *path) {
    SDL_IOStream *probe = SDL_IOFromFile(path, "w");     /* if it cannot be written, keep stderr */
    if (!probe) return;
    SDL_CloseIO(probe);
    fprintf(stderr, "katana-recomp: the log is %s\n", path);
#ifdef _WIN32
    wchar_t *wide = (wchar_t *)SDL_iconv_string("UTF-16LE", "UTF-8", path, strlen(path) + 1);
    if (wide && _wfreopen(wide, L"w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
    SDL_free(wide);
#else
    if (freopen(path, "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
#endif
}

/* Some of the compiled game runs for the first time deep into a level.
 * On a busy volume even one demand read there can outlast the audio
 * queue. With preloading requested, bring our own read-only image pages
 * in before starting the clocks. Do not lock them or touch other modules. */
static void warm_player(void) {
#ifdef _WIN32
    if (!preload_chd && !resident_count) return;
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    void *base = GetModuleHandleW(NULL);
    MEMORY_BASIC_INFORMATION region;
    size_t read = 0, limit = (size_t)64 << 20;
    uint64_t start = SDL_GetTicksNS();
    for (uintptr_t p = (uintptr_t)base; p && VirtualQuery((void *)p, &region, sizeof region)
             && region.AllocationBase == base && region.RegionSize && region.RegionSize <= UINTPTR_MAX - p;
             p += region.RegionSize) {
        if (region.State != MEM_COMMIT || (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(region.Protect & (PAGE_READONLY | PAGE_EXECUTE_READ | PAGE_EXECUTE_WRITECOPY))) continue;
        if (region.RegionSize > limit - read) break;
        const volatile unsigned char *bytes = (const volatile unsigned char *)p;
        for (size_t i = 0; i < region.RegionSize; i += info.dwPageSize) (void)bytes[i];
        read += region.RegionSize;
    }
    fprintf(stderr, "katana-recomp: brought in %llu KiB of the player in %llu ms\n",
            (unsigned long long)(read >> 10), (unsigned long long)((SDL_GetTicksNS() - start) / 1000000u));
#endif
}

static void cache_disc(void) {
    if (!preload_chd) return;
    int ram = SDL_GetSystemRAM();
    uint64_t max_mib = ram < 0 ? 0u : ram > 8192 ? 1024u : (unsigned)ram / 8u;
    uint64_t bytes = kr_disc_preload_chd(max_mib << 20);
    if (bytes) fprintf(stderr, "katana-recomp: preloaded CHD (%llu bytes)\n", (unsigned long long)bytes);
    else fprintf(stderr, "katana-recomp: no eligible CHD or could not cache it, reading on demand\n");
}

int main(int argc, char **argv) {
    const char *boot = NULL, *disc = getenv("KR_DISC"), *memory = NULL, *join = NULL, *relay = NULL;
    int hosting = 0, relay_host = 0, memory_from_file = 0, base_given = 0;
    const char *host_address = NULL;
    unsigned host_port = KR_NET_DEFAULT_PORT, online_players = 2, input_delay = 3;
    uint32_t relay_room = 1000u;
    uint32_t base = 0x8C010000u;
    unsigned scale = 2, msaa = 0;
    int print_bindings = 0;
    const char *classic_env = getenv("KR_CLASSIC_MODE");
    if (classic_env && classic_env[0] && classic_env[0] != '0') classic_mode = 1;
    if (argc > 0 && argv[0]) SDL_strlcpy(saved_exe, argv[0], sizeof saved_exe);
    /* Player mode when no argument is a boot executable: options.txt first, then the command line. */
    player_mode = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--agent-stdio")) agent_stdio = 1;
        if (argv[i][0] == '-') i += takes_value(argv[i]);
        else if (!is_disc(argv[i])) player_mode = 0;
    }
    char **args = argv;
    int count = argc, from_file = 0;
    if (player_mode) {
        const char *base_path = SDL_GetBasePath();
        SDL_strlcpy(home, base_path ? base_path : "", sizeof home);
        if (!agent_stdio) read_options();
        from_file = file_option_count;
        args = malloc(((size_t)argc + (size_t)file_option_count + 1u) * sizeof *args);
        if (!args) return 1;
        args[0] = argv[0];
        memcpy(args + 1, file_options, (size_t)file_option_count * sizeof *args);
        memcpy(args + 1 + file_option_count, argv + 1, (size_t)argc * sizeof *args);   /* and its NULL */
        count = argc + file_option_count;
    }
    for (int i = 1; i < count; i++) {
        const char *a = args[i], *value = i + 1 < count ? args[i + 1] : NULL;
        int in_file = i <= from_file;
        /* options.txt may name a bindings file or a texture pack that is not there yet: no matter */
        if (in_file && value && ((!strcmp(a, "--bindings") && !exists(value, SDL_PATHTYPE_FILE)) ||
                                 (!strcmp(a, "--textures") && !exists(value, SDL_PATHTYPE_DIRECTORY)))) {
            fprintf(stderr, "katana-recomp: options.txt: %s %s is not there; going on without it\n", a, value);
            i++;
            continue;
        }
        if (agent_stdio && a[0] == '-' && strcmp(a, "--agent-stdio") &&
            strcmp(a, "--mute") && strcmp(a, "--unthrottled") && strcmp(a, "--no-vsync") &&
            strcmp(a, "--scale") && strcmp(a, "--wide") && strcmp(a, "--aspect")) return usage(argv[0]);
        if (!strcmp(a, "--agent-stdio") && !in_file) continue;
        if (!strcmp(a, "--fullscreen")) fullscreen = 1;
        else if (!strcmp(a, "--wide")) aspect = "16:9";
        else if (!strcmp(a, "--aspect") && value) { aspect = value; i++; }
        else if (!strcmp(a, "--classic")) classic_mode = 1;
        else if (!strcmp(a, "--no-port")) {
#ifdef KR_STANDALONE
            fprintf(stderr, "native: --no-port needs the separate recompiled player\n");
            return 2;
#else
            kr_port_off = no_port = 1;
#endif
        }
        else if (!strcmp(a, "--relay-host")) relay_host = 1;
        else if (!strcmp(a, "--open-port")) open_port = 1;
        else if (!strcmp(a, "--from-menu")) from_menu = 1;
        else if (!strcmp(a, "--unthrottled")) unthrottled = 1;
        else if (!strcmp(a, "--no-vsync")) vsync = 0;
        else if (!strcmp(a, "--mute")) mute = 1;
        else if (!strcmp(a, "--hd-audio")) hd_audio = 1;
        else if (!strcmp(a, "--no-hd-audio")) hd_audio = 0;
        else if (!strcmp(a, "--preload-chd")) preload_chd = 1;
        else if (!strcmp(a, "--no-preload-chd")) preload_chd = 0;
        else if (!strcmp(a, "--preload-textures")) preload_textures = 1;
        else if (!strcmp(a, "--no-preload-textures")) preload_textures = 0;
        else if (!strcmp(a, "--hd-picture")) hd_picture = 1;
        else if (!strcmp(a, "--no-hd-picture")) { hd_picture = linear_light = 0; sharpness = 0; }
        else if (!strcmp(a, "--linear-light")) linear_light = 1;
        else if (!strcmp(a, "--no-linear-light")) linear_light = 0;
        else if ((!strcmp(a, "--sharpen") || !strcmp(a, "--surface-filter")) && value) {
            char *end;
            unsigned long amount = strtoul(value, &end, 10);
            if (*value < '0' || *value > '9' || *end || amount > 100) return usage(argv[0]);
            if (!strcmp(a, "--sharpen")) sharpness = (unsigned)amount;
            else {
                if (amount && amount != 2 && amount != 4 && amount != 8 && amount != 16) return usage(argv[0]);
                surface_filter = (unsigned)amount;
            }
            i++;
        }
        else if (!strcmp(a, "--hd-cinematics")) cinema_lines = 1080;
        else if (!strcmp(a, "--4k-cinematics")) cinema_lines = 2160;
        else if (!strcmp(a, "--no-hd-cinematics")) cinema_lines = 0;
        else if (!strcmp(a, "--no-textures")) { texture_pack = NULL; saved_textures[0] = 0; }
        else if (!strcmp(a, "--print-bindings")) print_bindings = 1;
        else if (!strcmp(a, "--bindings") && value) {
            if (!load_bindings(value)) return 2;
            SDL_strlcpy(saved_bindings, value, sizeof saved_bindings);
            i++;
        }
        else if (!strcmp(a, "--disc") && value) { disc = value; i++; }
        else if (!strcmp(a, "--memory") && value) { memory = value; memory_from_file = in_file; i++; }
        else if (!strcmp(a, "--textures") && value) {
            texture_pack = value;
            SDL_strlcpy(saved_textures, value, sizeof saved_textures);
            i++;
        }
        else if (!strcmp(a, "--dump-textures") && value) { texture_dumps = value; i++; }
        else if (!strcmp(a, "--wait-for-textures")) wait_for_textures = 1;
        else if (!strcmp(a, "--cdda") && value) { cd_path = value; kr_disc_cdda(value); i++; }
        else if (!strcmp(a, "--ramp") && value) {
            char *end;
            double ms = strtod(value, &end);
            if (!*value || *end || !(ms >= 0.0 && ms <= 20.0)) return usage(argv[0]);
            ramp_frames = (unsigned)(ms * KR_MIXER_RATE / 1000.0 + 0.5);
            ramp_ms = value;
            i++;
        }
        else if (!strcmp(a, "--scale") && value) { scale = (unsigned)strtoul(value, NULL, 10); i++; }
        else if (!strcmp(a, "--msaa") && value) {
            char *end;
            unsigned long s = strtoul(value, &end, 10);
            if (!*value || *end || (s != 0 && s != 2 && s != 4 && s != 8)) return usage(argv[0]);
            msaa = (unsigned)s;
            i++;
        }
        else if (!strcmp(a, "--frames") && value) { frame_limit = strtoull(value, NULL, 10); i++; }
        else if (!strcmp(a, "--load-address") && value) { base = (uint32_t)strtoul(value, NULL, 0); base_given = 1; i++; }
        else if (!strcmp(a, "--states") && value) { state_folder = value; i++; }
        else if (!strcmp(a, "--host") && value) {      /* [ADDRESS:]PORT */
            static char where[256];
            const char *colon = strrchr(value, ':'), *digits = colon ? colon + 1 : value;
            char *end;
            unsigned long port = strtoul(digits, &end, 10);
            if (!*digits || *end || port > 65535 || (colon && ((size_t)(colon - value) >= sizeof where || colon == value)))
                return usage(argv[0]);
            if (colon) {
                memcpy(where, value, (size_t)(colon - value));
                where[colon - value] = 0;
                host_address = where;
            }
            hosting = 1;
            host_port = (unsigned)port;
            i++;
        }
        else if (!strcmp(a, "--join") && value) { join = value; i++; }
        else if (!strcmp(a, "--relay") && value) { relay = value; i++; }
        else if (!strcmp(a, "--room") && value) { relay_room = (uint32_t)strtoul(value, NULL, 10); i++; }
        else if (!strcmp(a, "--last-online") && value) {        /* only from execute_relaunch */
            kr_online_launch_req l = {0};
            unsigned number[6] = {0};
            int from = 0;
            if (sscanf(value, "%d,%u,%u,%u,%u,%u,%u,%n", &l.mode, &number[0], &number[1], &number[2], &number[3], &number[4], &number[5],
                       &from) != 7 || !from) return usage(argv[0]);
            l.relay_host = (int)number[0], l.port = (unsigned short)number[1], l.room = number[2];
            l.delay = number[3], l.rollback = number[4], l.players = number[5];
            SDL_strlcpy(l.addr, value + from, sizeof l.addr);
            last_online_req = l;
            i++;
        }
        else if (!strcmp(a, "--online-players") && value) {
            online_players = (unsigned)strtoul(value, NULL, 10);
            if (online_players < 2 || online_players > KR_NET_PORTS) return usage(argv[0]);
            i++;
        }
        else if (!strcmp(a, "--input-delay") && value) {
            input_delay = (unsigned)strtoul(value, NULL, 10);
            if (input_delay < 1 || input_delay > 30) return usage(argv[0]);
            i++;
        }
        else if (!strcmp(a, "--rollback") && value) {
            rollback = (unsigned)strtoul(value, NULL, 10);
            if (rollback < 1 || rollback > 30) return usage(argv[0]);
            i++;
        }
        else if (!strcmp(a, "--rollback-check") && value) {
            rollback_check = (unsigned)strtoul(value, NULL, 10);
            if (rollback_check < 1 || rollback_check > 30) return usage(argv[0]);
            i++;
        }
        else if (!strcmp(a, "--load-state") && value) { start_state = value; i++; }
        else if (!strcmp(a, "--save-state") && value) {
            char *end;
            save_at = strtoull(value, &end, 10);
            if (!save_at || *end != ':' || !end[1]) return usage(argv[0]);
            save_path = end + 1;
            i++;
        }
        else if (!strcmp(a, "--probe") && value) {
            if (sscanf(value, "%d,%d", &probe_x, &probe_y) != 2 || probe_x < 0 || probe_y < 0) return usage(argv[0]);
            i++;
        }
        else if ((!strcmp(a, "--shot") || !strcmp(a, "--present-shot")) && value) {
            char *end;
            uint64_t request = strtoull(value, &end, 10);
            if (!request || *end != '=' || !end[1] || shot_count == MAX_SHOTS) return usage(argv[0]);
            shots[shot_count].request = request;
            shots[shot_count].presented = !strcmp(a, "--present-shot");
            shots[shot_count++].path = end + 1;
            i++;
        }
        else if (a[0] == '-') return usage(argv[0]);
        else if (is_disc(a)) disc = a;
        else if (boot) return usage(argv[0]);
        else boot = a;
    }
#ifdef KR_STANDALONE
    if (base_given && base != kr_boot_base) return usage(argv[0]);
    if (boot && (!disc || !*disc) && !print_bindings) {
        fprintf(stderr, "native: supply the game disc with --disc or KR_DISC\n");
        return 2;
    }
#endif
    /* Every peer sends only its local port A. Preserve action bindings, but do
     * not strand a keyboard or pad on port B after a local multiplayer game. */
    if ((hosting || join || relay) &&
        !kr_input_parse("players = 1\nkeyboard = A\npads = auto\n", "online ports")) return 2;
    if (print_bindings) {
        kr_input_print(stdout);
        return 0;
    }
    if (scale < 1 || scale > 8 || (hosting && join) || (relay && (hosting || join))) return usage(argv[0]);
    if (aspect && !read_aspect()) return usage(argv[0]);
    if (rollback_check && (hosting || join || relay || rollback || agent_stdio)) {
        fprintf(stderr, "katana-recomp: --rollback-check is for playing alone, without --host or --join\n");
        return 2;
    }
    saved_scale = scale;
    saved_msaa = msaa;
    if (hosting || join || relay) {
        last_online_req = (kr_online_launch_req){.mode = hosting ? KR_ONLINE_HOST : join ? KR_ONLINE_JOIN : KR_ONLINE_RELAY,
            .relay_host = relay_host, .port = (unsigned short)host_port, .room = relay_room, .delay = input_delay, .rollback = rollback,
            .players = online_players};
        SDL_strlcpy(last_online_req.addr, join ? join : relay ? relay : "", sizeof last_online_req.addr);
    }
    /* A memory unit is outside what a checkpoint holds: frames played again would write to it again. */
    if ((hosting || join || relay || rollback_check) && memory_from_file) {
        fprintf(stderr, "katana-recomp: %s: no memory units, whatever options.txt says\n",
                rollback_check ? "rollback check" : "online");
        memory = NULL;
    }
    if (rollback_check && memory) {
        fprintf(stderr, "katana-recomp: --rollback-check takes no memory units, as online play does not\n");
        return 2;
    }
    if ((hosting || join || relay) && (memory || start_state)) {
        fprintf(stderr, "katana-recomp: online play takes no memory units and no state to start from: every "
                        "machine has to start the same\n");
        return 2;
    }
    if (agent_stdio && (!disc || !player_mode || net || hosting || join || relay)) return usage(argv[0]);
    if (agent_stdio) mute = 1;
    if (player_mode && !agent_stdio) {
        char *log = NULL;
        if (SDL_asprintf(&log, "%slast-run.log", home) > 0) log_to(log);
        SDL_free(log);
    }
#ifdef KR_STANDALONE
    fprintf(stderr, "%s: native C, %u callbacks, no recompiled fallback (program %016llx)\n",
            kr_play_name, kr_fn_count, (unsigned long long)KR_NATIVE_REVISION);
#endif
    log_input = getenv("KR_LOG_INPUT") != NULL;
    log_time = getenv("KR_LOG_TIME") != NULL;
    log_shown = getenv("KR_LOG_SHOWN") != NULL;
    double slow = getenv("KR_PLAY_SLOW") ? SDL_atof(getenv("KR_PLAY_SLOW")) : 0;
    if (slow > 0 && slow <= 1000) slow_ns = (uint64_t)(slow * 1e6);
    staged = getenv("KR_PLAY_INPUT");
    /* While the window is not in front, SDL drops a gamepad's moves away from where it first saw
     * each stick, and a window started by a script may not be in front. A staged pad plugged in
     * and pushed in the same frame would keep its first push as the centre and could never come
     * back: staged input has to arrive the same way wherever the window is. */
    if (staged || getenv("KR_PLAY_WAITING")) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    players = agent_stdio ? 2 : kr_input_players();
    for (int port = 0; port < KR_INPUT_PORTS; port++)
        last_input[port] = (kr_input_state){0, 128, 128, 0, 0, 0};

    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        tell("SDL cannot start: %s", SDL_GetError());
        return 1;
    }
    full_speed();
    if (player_mode) {                   /* the disc and its boot file first: nothing to show without them */
        static char found[2400];
        if (!disc || !*disc) {
            find_disc(found, sizeof found);
            if (!found[0]) {
                SDL_Quit();
                return 1;
            }
            disc = found;
        }
        if (!kr_disc_open(disc)) {
            tell("%s cannot be read as a disc. The log, last-run.log beside %s, says why.", disc, kr_play_name);
            SDL_Quit();
            return 1;
        }
        if (!read_boot_file(disc)) {
            SDL_Quit();
            return 1;
        }
        cache_disc();     /* before opening the window or starting the sound clock */
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (agent_stdio) flags |= SDL_WINDOW_HIDDEN;
    if (fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
    int width, height;
    first_size(scale > 2 ? 2 : scale, &width, &height);
    window = SDL_CreateWindow(kr_play_name, width, height, flags);
    context = window ? SDL_GL_CreateContext(window) : NULL;
    if (!context) {
        tell("cannot create an OpenGL 3.3 window: %s", SDL_GetError());
        close_window();
        return 1;
    }
    /* Pacing follows the virtual clock. Waiting for the display as well only removes
     * tearing; the deadline below already accounts for the time a swap takes. */
    follow_display(0);
    kr_gl_configure(msaa);
    follow_window();
    kr_gl_surface_filter(surface_filter);
    if (!kr_gl_init(load_gl, scale)) {
        show_box("Could not start the OpenGL renderer. See last-run.log for details.\n"
                 "If graphics memory ran out, close other graphics applications or lower the render scale.");
        close_window();
        return 1;
    }
    if (texture_pack && !open_pack()) {
        close_window();
        return 1;
    }
    if (hd_picture || linear_light || sharpness) {
        hd_picture = kr_gl_hd_picture();
        if (hd_picture) {
            kr_gl_picture_quality(linear_light, sharpness);
            fprintf(stderr, "katana-recomp: HD picture enabled (linear light %s, sharpening %u)\n",
                    linear_light ? "on" : "off", sharpness);
        } else {
            linear_light = 0;
            sharpness = 0;
            fprintf(stderr, "katana-recomp: HD picture unavailable, using linear scaling\n");
        }
    }
    if (cinema_lines) {
        if (kr_gl_hd_cinematics(cinema_lines)) {
            fprintf(stderr, "katana-recomp: HD cinematics enabled at %u lines\n", cinema_lines);
        } else {
            fprintf(stderr, "katana-recomp: HD cinematics unavailable, using standard textures\n");
            cinema_lines = 0;
        }
    }
    if (texture_dumps && !SDL_CreateDirectory(texture_dumps)) {
        fprintf(stderr, "katana-recomp: cannot make %s for textures: %s\n", texture_dumps, SDL_GetError());
        close_window();
        return 1;
    }
    if (texture_dumps) read_uses();
    if (texture_pack) {
        if (preload_textures && pack.count && !warm_pack()) {
            close_window();
            return 0;
        }
        if (!wait_for_textures && pack.count > resident_count) {
            /* Only a subset of a large pack is visible at a time. Leave
             * space for the disc cache and the GPU's copies of the images. */
            pack_images.budget = (size_t)320 << 20;
            start_readers();
        } else {
            int ram = SDL_GetSystemRAM();
            size_t budget = (size_t)(ram > 0 ? ram : 4096) / 8u;
            pack_images.budget = (budget < 512u ? 512u : budget > 2048u ? 2048u : budget) << 20;
        }
    }
    if (texture_pack || texture_dumps)
        kr_gl_texture_hooks_set(&(kr_gl_texture_hooks){texture_pack ? pack_replace : NULL,
                                                       texture_dumps ? pack_dump : NULL, NULL,
                                                       texture_dumps ? pack_use : NULL,
                                                       resident_count ? pack_resident : NULL});
    if (!agent_stdio) {
        open_pads();
        hold_mouse();
    }

    kr_mixer_set_hd(hd_audio && !mute && !unthrottled);
    kr_runtime_init();
    kr_files_register_state();
    kr_backup_register_state();
    own_stack = kr_stack_register_state();
    uint32_t executable = kr_boot_bytes;                    /* how long it is */
    if (player_mode) {
        if (!base_given) base = kr_boot_base;
        if ((base & 0x00FFFFFFu) + (uint64_t)boot_size > (16u << 20)) {
            tell("the boot file does not fit in memory at %08x", (unsigned)base);
            close_window();
            return 1;
        }
        memcpy(kr_ram + (base & 0x00FFFFFFu), boot_image, boot_size);
        free(boot_image);
        boot_image = NULL;
    } else {
        FILE *f = kr_open_utf8(boot, "rb");
        if (!f) { perror(boot); close_window(); return 1; }
        size_t n = fread(kr_ram + (base & 0x00FFFFFFu), 1, (16u << 20) - (base & 0x00FFFFFFu), f);
        int bad_image = !n || fgetc(f) != EOF || ferror(f);
        fclose(f);
        if (bad_image) {
            fprintf(stderr, "katana-recomp: empty, unreadable or oversized boot executable\n");
            close_window();
            return 1;
        }
        uint8_t digest[32];
        kr_sha256(kr_ram + (base & 0x00FFFFFFu), n, digest);
        if (n != kr_boot_bytes || memcmp(digest, kr_boot_sha256, sizeof digest)) {
#ifdef KR_STANDALONE
            fprintf(stderr, "native: %s does not match the required game data\n", boot);
            close_window();
            return 1;
#else
            fprintf(stderr, "katana-recomp: warning: %s is not the executable this build was made from\n", boot);
#endif
        }
        executable = (uint32_t)n;
    }
    (void)executable;
#ifdef KR_TRANSLATES
    /* The tables of this say which code two players have, so it comes before they meet. */
    uint64_t began = SDL_GetTicksNS();
    if (!kr_translate(kr_ram + (base & 0x00FFFFFFu), executable, base, kr_replaced, kr_replaced_count)) {
        tell("The game could not be translated for this computer: %s.", kr_translate_error());
        close_window();
        return 1;
    }
    fprintf(stderr, "katana-recomp: %u functions translated in %.0f ms\n", kr_fn_count, (double)(SDL_GetTicksNS() - began) / 1e6);
#endif
    kr_state_block("play-frames", &frame, sizeof frame, KR_STATE_HOST);
    kr_state_block("play-requests", &requests, sizeof requests, KR_STATE_HOST);
    kr_state_block("play-safe-points", &safe_points, sizeof safe_points, KR_STATE_HOST);
    const char *hashes = getenv("KR_STATE_HASHES");
    if (hashes && !(state_hashes = fopen(hashes, "w"))) {
        fprintf(stderr, "katana-recomp: cannot write %s for KR_STATE_HASHES\n", hashes);
        close_window();
        return 1;
    }
    if (disc) SDL_strlcpy(saved_disc, disc, sizeof saved_disc);
    if (boot) SDL_strlcpy(saved_boot, boot, sizeof saved_boot);
    kr_safe_points(on_safe_point, NULL);
    if (hosting || join || relay) {
        int met = go_online(&(meeting){hosting, relay_host, host_port, online_players, input_delay, hosting ? host_address : join, relay,
                                       relay_room});
        if (met < 0 && from_menu) execute_relaunch(NULL);
        if (met <= 0) {
            if (net) kr_net_close(net);
            net = NULL;
            close_window();
            return met ? 0 : 3;
        }
    }
    if (rollback && !net) {
        fprintf(stderr, "katana-recomp: --rollback goes with --host or --join\n");
        close_window();
        return 2;
    }
    /* After every part is registered: registering one drops what the ring holds. */
    if ((rollback || rollback_check) && !kr_state_ring((rollback ? rollback : rollback_check) + 4u)) {
        fprintf(stderr, "katana-recomp: out of memory for rollback checkpoints\n");
        close_window();
        return 1;
    }
    unsigned connected = net ? kr_net_players(net) : (unsigned)players;   /* online: one controller each */
#ifndef KR_STANDALONE
    if (net && kr_net_machine(net) < 2) {                       /* The other one has a build from before that (kr_net.h). */
        kr_dev_set_bus_revision(0);
        kr_gl_keep_parts(0);
    }
#endif
    for (unsigned port = 1; port < connected; port++) kr_maple_connect(port, 1);
    if (memory) {
        SDL_CreateDirectory(memory);            /* if it is not there yet */
        if (kr_maple_memory_folder(memory) < 0)
            fprintf(stderr, "katana-recomp: playing without a memory unit: %s cannot be used\n", memory);
    }
    if (!net && players > 1) {
        static const char *const ports[] = {"", "A and B", "A, B and C", "A to D"};
        fprintf(stderr, "katana-recomp: %d controllers, in ports %s; the keyboard and mouse drive port %c\n",
                players, ports[players - 1], 'A' + kr_input_keyboard_port());
    }
    kr_ctx *c = &ctx;
    c->r[15] = 0x8D000000u;          /* the same entry state as the headless runner */
    c->vbr = 0x8C00F400u;
    c->sr = KR_SR_MD | KR_SR_BL | KR_SR_IMASK;
    kr_set_fpscr(c, 0x00040001u);
    c->pr = 0xDEADBEEFu;
#ifndef KR_STANDALONE
    kr_bios_install(c);
#endif
    if (!disc) fprintf(stderr, "katana-recomp: no disc given (--disc or KR_DISC)\n");
    if (disc && ((!player_mode && !kr_disc_open(disc)) || kr_disc_read(45000u, 16u, kr_ram + 0x8000u) != 16u)) {
        fprintf(stderr, "katana-recomp: could not open the disc or read IP.BIN\n");
        close_window();
        return 1;
    }
    if (disc && !player_mode) cache_disc();
    kr_host_attach(&host);
    warm_player();
    open_audio();
    second_start = SDL_GetTicksNS();
    kr_run(c, base);
    fprintf(stderr, "katana-recomp: entry point returned\n");
    finish(0);
    return 0;
}
