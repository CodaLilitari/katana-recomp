/* Optional 2D game overlay, modal UI routing, and dynamic online session handoff.
 *
 * Designed for game-specific native enhancements (in-game Online lobbies, expanded roster
 * portraits, HUD badges) without altering deterministic game state or baseline builds.
 * In headless builds, all drawing functions are safe no-ops and classic mode defaults on.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_OVERLAY_H
#define KR_OVERLAY_H

#include <stdint.h>

enum {
    KR_EV_KEY_DOWN = 1,
    KR_EV_TEXT     = 2,     /* a letter that was typed, or a whole line, cut to fit, if Ctrl+V has pasted it */
    KR_EV_MOUSE_DOWN = 3,
    KR_EV_MOUSE_MOVE = 4,
    KR_EV_PAD_BTN  = 5
};

enum {
    KR_OVK_NONE = 0,
    KR_OVK_UP,
    KR_OVK_DOWN,
    KR_OVK_LEFT,
    KR_OVK_RIGHT,
    KR_OVK_CONFIRM,
    KR_OVK_BACK,
    KR_OVK_BACKSPACE,
    KR_OVK_TAB,
    KR_OVK_DELETE,
    KR_OVK_F5,
    KR_OVK_F6
};

typedef struct {
    int type;
    unsigned key;
    char text[32];
    float mouse_x;   /* virtual 640x480 space (may be <0 or >640 in --wide) */
    float mouse_y;
    int mouse_btn;
} kr_overlay_event;

enum {
    KR_ONLINE_HOST  = 1,
    KR_ONLINE_JOIN  = 2,
    KR_ONLINE_RELAY = 3
};

typedef struct {
    int mode;              /* KR_ONLINE_HOST, KR_ONLINE_JOIN, KR_ONLINE_RELAY */
    int relay_host;        /* for KR_ONLINE_RELAY: 1 = P1/host, 0 = P2/guest */
    char addr[256];        /* HOST:PORT for join/relay, or bind addr for host ("" = any) */
    unsigned short port;   /* UDP port for KR_ONLINE_HOST */
    uint32_t room;         /* room code for KR_ONLINE_RELAY */
    unsigned delay;        /* input delay frames (1..30) */
    unsigned rollback;     /* rollback window frames (0..30) */
    unsigned players;      /* for KR_ONLINE_HOST: how many play, 2 to 4 (0: two) */
} kr_online_launch_req;

/* Runtime environment queries. */
int kr_overlay_is_player(void);

/* Optional, read-only JSON object for an isolated --agent-stdio player.
 * Called only while the guest is paused. Returns zero in normal play. */
struct kr_ctx;
typedef void (*kr_agent_observer)(struct kr_ctx *c, char *dst, unsigned capacity);
int kr_overlay_agent_observer(kr_agent_observer observer);
int kr_overlay_classic_mode(void);
int kr_overlay_is_online(void);
unsigned kr_overlay_net_rtt(void);
unsigned kr_overlay_net_port(void);
const char *kr_overlay_net_status(void);
uint64_t kr_overlay_code_identity(void);

/* Register at startup. The revision identifies compatible enhanced game
 * rules, independent of which optional resources are installed. The probe
 * runs once before connecting. The result is fixed for the session. */
void kr_overlay_register_net_features(uint64_t revision, uint8_t (*probe)(void));
uint8_t kr_overlay_net_features(void);

/* Register at startup what the game does with the motors in its controllers: how strongly the one of the controller in
 * PORT, 0 to 3, runs now, 0 to 255. The window asks once for each frame it shows, and has the gamepad shake that this
 * port's player has in hand. The game must not go another way for being asked, or online play would end. */
void kr_overlay_register_rumble(unsigned (*strength)(struct kr_ctx *c, unsigned port));

/* Register at startup what F8 does, for a game that can show what goes on in more than one way. It is called between two
 * frames. What it changes is for this window alone: the game must not go another way for it. F8 stays a key like any other
 * for a player whose bindings use it (docs/input.md), and in a game that registers nothing. */
void kr_overlay_register_view_key(void (*pressed)(void));

/* Register at startup how a mouse is used in the menus of a game, as people expect it on a PC: with an arrow that points at things.
 *
 * `is_free` says whether the arrow is the player's now. If not, the window holds it as long as the bindings use the mouse, for steering
 * and firing. `does` is asked for each reading of the controls while it is free, with what the mouse has done since the last one. It
 * returns the buttons of a controller that this stands for, as in kr_input.h, and they are held for this reading along with whatever
 * else the player holds. So it is the same as if the player had pressed them, online and in a rollback as well, and neither
 * function may change anything in the game. What has been drawn where is best noted while the game draws. */
typedef struct {
    float x, y;                      /* in the game's picture, 640 by 480. A wide window has more at both sides. */
    unsigned port;                   /* whose controller it is, 0 to 3 */
    int moved;                       /* since the last time, by more than a mouse may tremble */
    unsigned pressed, held;          /* 1 the left button, 2 the right one, 4 the middle one: since the last time, and now */
    int notches;                     /* how far the wheel was turned since then, above 0 away from the player */
} kr_pointer;
enum { KR_POINTER_LEFT = 1, KR_POINTER_RIGHT = 2, KR_POINTER_MIDDLE = 4 };
void kr_overlay_register_pointer(int (*is_free)(void), uint16_t (*does)(const kr_pointer *p));

/* Register at startup what Esc does if it shall not quit wherever one is. `does` is asked when it is pressed. It returns 0 if the program
 * shall end now. Else it puts the buttons of a controller into `buttons`, and they are held for two readings: the one that pauses, say,
 * or the one that goes back. An overlay that has the keyboard gets Esc itself (KR_OVK_BACK). */
void kr_overlay_register_escape(int (*does)(uint16_t *buttons));

/* Register at startup that a player can write a name with the keyboard in a menu that was made for a pad. While `wants` says so, for the
 * player with the keyboard (0 to 3), a key that writes something is not what it is bound to. `written` gets it instead: a letter in lower
 * case, a digit, a sign or a space, as the keyboard's layout has it, or 8 for Backspace. Enter, Esc, the arrows and all others stay what
 * they are. This does not go the way of the controllers, so nobody else online would know of it: want nothing there. */
void kr_overlay_register_writing(int (*wants)(unsigned port), void (*written)(unsigned port, uint32_t character));

/* Register game overlay callbacks (drawn after kr_gl_render into the internal FBO). */
void kr_overlay_register(void (*on_draw)(void),
                         int (*on_event)(const kr_overlay_event *ev),
                         int (*is_modal)(void));

/* 2D drawing primitives in virtual 640x480 coordinates (centred automatically in --wide).
 * Colours are 0xRRGGBBAA (big-endian red/green/blue/alpha). */
void kr_overlay_repack_vertical(float split_src_y, float top_dst_h, float bot_dst_y);
void kr_overlay_repack_bands(float top_src_y0, float top_src_y1, float top_dst_y0, float top_dst_y1,
                             float bot_src_y0, float bot_src_y1, float bot_dst_y0, float bot_dst_y1);
void kr_overlay_rect(float x, float y, float w, float h, uint32_t rgba);
void kr_overlay_frame(float x, float y, float w, float h, float thickness, uint32_t rgba);
void kr_overlay_text(float x, float y, float scale, uint32_t rgba, const char *text);
void kr_overlay_text_centered(float cx, float y, float scale, uint32_t rgba, const char *text);
unsigned kr_overlay_create_texture(unsigned w, unsigned h, const uint32_t *rgba);
void kr_overlay_blit(unsigned tex_id, float x, float y, float w, float h, uint32_t tint_rgba);
void kr_overlay_blit_uv(unsigned tex_id, float x, float y, float w, float h,
                        float u0, float v0, float u1, float v1, uint32_t tint_rgba);

/* Relaunch into a clean, bit-identical deterministic online rollback session. While players are still to come, a page of the
 * window's own says so (docs/online.md#waiting). Whoever leaves that comes back into the game. */
void kr_overlay_launch_online(const kr_online_launch_req *req);

/* With what the player has gone online last since the game was started: 1 and that, or 0. A menu can begin with it. */
int kr_overlay_last_online(kr_online_launch_req *req);

/* Return to offline play if currently online (relaunch without --host/--join/--relay). */
void kr_overlay_leave_online(void);

#endif
