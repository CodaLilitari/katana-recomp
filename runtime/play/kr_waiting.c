/* What is in the window while other players are still to come (kr_waiting.h).
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "kr_waiting.h"

#include "kr/kr_overlay.h"

#include <stdio.h>
#include <string.h>

/* 0xRRGGBBAA, as in the bar that kr_gl_progress shows */
#define NIGHT 0x060A12FFu
#define PANEL 0x111923FFu
#define EDGE  0x242E38FFu
#define GOLD  0xFFBD42FFu
#define LIGHT 0xE8EDF2FFu
#define DIM   0x93A0ADFFu

enum { LEFT = 24, WIDTH = 592, INSET = 12, LETTER = 6, ROW = 20, BUTTON = 30, COLUMNS = 47,     /* of letters twice their size, in a panel */
       PRESSES_FROM = 700,          /* ms: a key pressed before the page was there was not meant for it */
       SILENT_FROM = 8000 };        /* ms without an answer, after which it says what may be wrong */

typedef struct {
    struct { float x, y, scale; uint32_t color; char text[64]; } lines[16];
    struct { kr_waiting_act act; float x, y, w; const char *text; } buttons[4];
    struct { float y, h; } panels[2];
    unsigned line_count, button_count, panel_count;
    float y;                        /* where the next line goes */
} page;

static void put(page *p, float x, float y, float scale, uint32_t color, const char *text) {
    if (p->line_count == sizeof p->lines / sizeof p->lines[0]) return;
    unsigned i = p->line_count++;
    p->lines[i].x = x;
    p->lines[i].y = y;
    p->lines[i].scale = scale;
    p->lines[i].color = color;
    snprintf(p->lines[i].text, sizeof p->lines[i].text, "%s", text);
}

static void put_centred(page *p, float y, float scale, uint32_t color, const char *text) {
    put(p, 320.0f - (float)strlen(text) * LETTER * scale / 2.0f, y, scale, color, text);
}

/* The next lines in a panel. What is too long for one goes on in another. */
static void write_lines(page *p, uint32_t color, const char *text) {
    while (*text) {
        size_t n = strcspn(text, "\n");
        if (n > COLUMNS)
            for (n = COLUMNS; n && text[n] != ' ';) n--;
        if (!n) n = strcspn(text, "\n") < COLUMNS ? strcspn(text, "\n") : COLUMNS;
        char one[COLUMNS + 1];
        snprintf(one, sizeof one, "%.*s", (int)n, text);
        put(p, LEFT + INSET, p->y, 2, color, one);
        p->y += ROW;
        text += n;
        if (*text == ' ' || *text == '\n') text++;
    }
}

static void begin_panel(page *p, float y, float h, const char *title) {
    p->panels[p->panel_count].y = y;
    p->panels[p->panel_count++].h = h;
    put(p, LEFT + INSET, y + 12, 2, GOLD, title);
    p->y = y + 40;
}

/* An address and a port, larger, as somebody has to type them */
static void write_address(page *p, const char *address, unsigned port) {
    char text[32];
    float x = LEFT + INSET;
    put(p, x, p->y, 3, address ? LIGHT : DIM, address ? address : "Address hidden");
    x += (float)strlen(address ? address : "Address hidden") * LETTER * 3 + 24;
    snprintf(text, sizeof text, "PORT %u", port);
    put(p, x, p->y, 3, LIGHT, text);
    p->y += 34;
}

static void add_button(page *p, kr_waiting_act act, const char *text) {
    unsigned i = p->button_count++;
    p->buttons[i].act = act;
    p->buttons[i].text = text;
    p->buttons[i].w = (float)strlen(text) * LETTER * 2 + 24;
}

static const char *dots(const kr_waiting *w) {
    static const char *const some[] = {"", ".", "..", "..."};
    return some[w->ms / 400u % 4u];
}

static int is_known(const kr_waiting *w) { return w->outside[0] && w->outside_port; }

/* Friends elsewhere, while hosting */
static void write_way_in(page *p, const kr_waiting *w) {
    char text[256];
    int open = w->router == KR_WAITING_ANSWERED && w->said == KR_ROUTER_OPEN;
    if (w->router == KR_WAITING_ASKING) {
        snprintf(text, sizeof text, "Asking the router to let them in%s", dots(w));
        write_lines(p, LIGHT, text);
        return;
    }
    if (w->router == KR_WAITING_NOT_ASKED) {
        snprintf(text, sizeof text, "Your router keeps them out until somebody tells it to let them in on UDP port %u. The game can ask it to "
                 "do that for as long as you play.", w->port);
        write_lines(p, LIGHT, text);
        add_button(p, KR_WAITING_ASK, "Ask the router");
        return;
    }
    if (open) {
        const char *how = w->how ? w->how : "";
        write_lines(p, LIGHT, !strcmp(how, "directly") ? "No router is in their way. A firewall may be." :
                    !strcmp(how, "by hand") ? "The port is open in your router already." : "The router lets them in while you play.");
    } else if (w->said == KR_ROUTER_BEHIND) {
        write_lines(p, LIGHT, "The router does it, but there is another one behind it, a second one of yours or your provider's. They cannot "
                    "get in like this. One of them could host.");
    } else if (w->said == KR_ROUTER_REFUSED || w->said == KR_ROUTER_OFF || w->said == KR_ROUTER_SILENT) {
        snprintf(text, sizeof text, "%s in its settings and ask again, or forward UDP port %u to %s there yourself. Or one of them could host.",
                 w->said == KR_ROUTER_REFUSED ? "The router says no. Turn on UPnP" :
                 w->said == KR_ROUTER_OFF ? "The router has UPnP turned off, or lacks it. Turn it on" : "The router does not answer. Turn on UPnP",
                 w->port, w->inside);
        write_lines(p, LIGHT, text);
    }
    if (!open) {
        add_button(p, KR_WAITING_ASK, "Ask again");
        if (w->said == KR_ROUTER_BEHIND || !is_known(w)) return;
    } else if (!is_known(w)) {
        write_lines(p, LIGHT, "It does not say its address. Search the web for \"what is my IP\" and send them that.");
        if (w->outside_port) {
            snprintf(text, sizeof text, "Send them PORT %u with it.", w->outside_port);
            write_lines(p, LIGHT, text);
        }
        return;
    } else {
        p->y += 10;
        write_address(p, w->shows ? w->outside : NULL, w->outside_port);
    }
    add_button(p, KR_WAITING_COPY, w->ms < w->copy_failed ? "Copy failed. Retry" :
               w->ms < w->copied ? "Copied. Send it to them" : "Copy the address");
    if (open) add_button(p, KR_WAITING_SHOW, w->shows ? "Hide it" : "Show it");
}

static void lay_out(page *p, const kr_waiting *w) {
    char text[256];
    memset(p, 0, sizeof *p);
    unsigned missing = w->players > w->here ? w->players - w->here : 0;
    if (w->failed) snprintf(text, sizeof text, w->hosting ? "Nobody can join" : "Not joined");
    else if (!w->hosting && !w->number) snprintf(text, sizeof text, "Joining");
    else if (!missing) snprintf(text, sizeof text, "Everyone is here");
    else if (w->players == 2) snprintf(text, sizeof text, "Waiting for player %u", w->hosting ? 2u : 1u);
    else snprintf(text, sizeof text, "Waiting for %u more player%s", missing, missing == 1 ? "" : "s");
    put_centred(p, 34, 3, GOLD, text);
    if (!w->failed && missing && (w->hosting || w->number)) put_centred(p, 68, 2, DIM, "The game starts when everyone is here.");

    if (w->failed) {
        begin_panel(p, 140, 200, w->hosting ? "What went wrong" : "The host");
        snprintf(text, sizeof text, "%s.", w->failed);
        write_lines(p, LIGHT, text);
        if (strstr(w->failed, "another build")) write_lines(p, LIGHT, "Everyone needs the same version of the game.");
        if (w->hosting && strstr(w->failed, "cannot use UDP port"))
            write_lines(p, LIGHT, "Another program has it, maybe this game a second time. Or take another port.");
        if (strstr(w->failed, "did not answer"))
            write_lines(p, LIGHT, "Are they on the waiting page, and are address and port right? If they are not on your network, their "
                        "router has to let you in.");
        if (!w->hosting && w->address[0] && w->shows) {
            p->y += 6;
            write_address(p, w->address, w->port);
        }
        add_button(p, KR_WAITING_RETRY, "Try again");
        if (!w->hosting && w->address[0] && !w->room) add_button(p, KR_WAITING_SHOW, w->shows ? "Hide the address" : "Show the address");
    } else if (w->room) {
        begin_panel(p, 140, 120, "A server in between");
        snprintf(text, sizeof text, "You meet in room %04u. The other player needs the same number%s", w->room, dots(w));
        write_lines(p, LIGHT, text);
    } else if (!w->hosting) {
        begin_panel(p, 140, 200, "The host");
        if (w->number) {
            snprintf(text, sizeof text, "You are in, as player %u.", w->number);
            write_lines(p, LIGHT, text);
        } else if (w->ms < SILENT_FROM) {
            snprintf(text, sizeof text, "Asking to let you in%s", dots(w));
            write_lines(p, LIGHT, text);
        } else {
            snprintf(text, sizeof text, "No answer yet%s", dots(w));
            write_lines(p, LIGHT, text);
            write_lines(p, LIGHT, "Are they on the waiting page, and are address and port right? If they are not on your network, their "
                        "router has to let you in.");
            if (w->shows) {
                p->y += 6;
                write_address(p, w->address, w->port);
            }
            add_button(p, KR_WAITING_SHOW, w->shows ? "Hide the address" : "Show the address");
        }
    } else if (w->only_here) {
        begin_panel(p, 140, 120, "This computer alone");
        snprintf(text, sizeof text, "Only programs on this computer can join, on UDP port %u.", w->port);
        write_lines(p, LIGHT, text);
    } else {
        if (!w->inside_is_public) {
            begin_panel(p, 96, 100, "Friends on your own network join at");
            if (w->inside[0]) write_address(p, w->inside, w->port);
            else write_lines(p, LIGHT, "This computer is not on a network.");
            if (w->inside[0] && w->on_windows) put(p, LEFT + INSET, 172, 2, DIM, "If Windows asks, let the game use the network.");
        }
        if (w->inside[0]) {
            begin_panel(p, w->inside_is_public ? 140 : 208, 196, "Friends elsewhere");
            write_way_in(p, w);
        }
    }

    /* The buttons of the last panel side by side at its lower end, and the one that leaves below everything */
    float x = LEFT + INSET, y = p->panel_count ? p->panels[p->panel_count - 1].y + p->panels[p->panel_count - 1].h - 42 : 0;
    for (unsigned i = 0; i < p->button_count; i++) {
        p->buttons[i].x = x;
        p->buttons[i].y = y;
        x += p->buttons[i].w + 12;
    }
    add_button(p, KR_WAITING_LEAVE, w->leads_back ? "Back to the game" : "Quit");
    p->buttons[p->button_count - 1].x = 320.0f - p->buttons[p->button_count - 1].w / 2.0f;
    p->buttons[p->button_count - 1].y = 424;
}

/* Which button is chosen: the one that was, as long as it is there, else the first. Never the one that leaves without having been
 * chosen, or a press that comes when the others have just gone would end everything. */
static int chosen(const page *p, const kr_waiting *w) {
    for (unsigned i = 0; i < p->button_count; i++)
        if (p->buttons[i].act == w->chosen) return (int)i;
    return p->buttons[0].act == KR_WAITING_LEAVE ? -1 : 0;
}

void kr_waiting_draw(const kr_waiting *w) {
    page p;
    lay_out(&p, w);
    kr_overlay_rect(-2000, 0, 4640, 480, NIGHT);
    if (!w->failed)                                                     /* It is alive: one of three lights after the other. */
        for (unsigned i = 0; i < 3; i++)
            kr_overlay_rect(298.0f + 18.0f * (float)i, 16, 8, 8, w->ms / 400u % 3u == i ? GOLD : EDGE);
    for (unsigned i = 0; i < p.panel_count; i++) {
        kr_overlay_rect(LEFT, p.panels[i].y, WIDTH, p.panels[i].h, PANEL);
        kr_overlay_frame(LEFT, p.panels[i].y, WIDTH, p.panels[i].h, 1, EDGE);
    }
    int now = chosen(&p, w);
    for (unsigned i = 0; i < p.button_count; i++) {
        int is = (int)i == now;
        kr_overlay_rect(p.buttons[i].x, p.buttons[i].y, p.buttons[i].w, BUTTON, EDGE);
        if (is) kr_overlay_frame(p.buttons[i].x, p.buttons[i].y, p.buttons[i].w, BUTTON, 2, GOLD);
        kr_overlay_text(p.buttons[i].x + 12, p.buttons[i].y + 8, 2, is ? GOLD : LIGHT, p.buttons[i].text);
    }
    for (unsigned i = 0; i < p.line_count; i++)
        kr_overlay_text(p.lines[i].x, p.lines[i].y, p.lines[i].scale, p.lines[i].color, p.lines[i].text);
}

static kr_waiting_act press(kr_waiting *w, kr_waiting_act act) {
    if (w->ms < PRESSES_FROM) return KR_WAITING_NOTHING;
    if (act == KR_WAITING_SHOW) {
        w->shows = !w->shows;
        return KR_WAITING_NOTHING;
    }
    if (act == KR_WAITING_COPY) {
        w->copy_failed = 0;
        w->copied = w->ms + 4000u;
    }
    return act;
}

kr_waiting_act kr_waiting_key(kr_waiting *w, unsigned key) {
    page p;
    lay_out(&p, w);
    int count = (int)p.button_count, now = chosen(&p, w);
    if (key == KR_OVK_BACK) return KR_WAITING_LEAVE;
    if (key == KR_OVK_CONFIRM) return now < 0 ? KR_WAITING_NOTHING : press(w, p.buttons[now].act);
    if (key == KR_OVK_LEFT || key == KR_OVK_UP) now = now <= 0 ? count - 1 : now - 1;
    else if (key == KR_OVK_RIGHT || key == KR_OVK_DOWN || key == KR_OVK_TAB) now = (now + 1) % count;
    else return KR_WAITING_NOTHING;
    w->chosen = p.buttons[now].act;
    return KR_WAITING_NOTHING;
}

kr_waiting_act kr_waiting_mouse(kr_waiting *w, float x, float y, int clicked) {
    page p;
    lay_out(&p, w);
    for (unsigned i = 0; i < p.button_count; i++)
        if (x >= p.buttons[i].x && x < p.buttons[i].x + p.buttons[i].w && y >= p.buttons[i].y && y < p.buttons[i].y + BUTTON) {
            w->chosen = p.buttons[i].act;
            return clicked ? press(w, w->chosen) : KR_WAITING_NOTHING;
        }
    return KR_WAITING_NOTHING;
}

kr_waiting_act kr_waiting_copy(kr_waiting *w) {
    page p;
    lay_out(&p, w);
    for (unsigned i = 0; i < p.button_count; i++)
        if (p.buttons[i].act == KR_WAITING_COPY) return press(w, KR_WAITING_COPY);
    return KR_WAITING_NOTHING;
}

void kr_waiting_copy_failed(kr_waiting *w) {
    w->copied = 0;
    w->copy_failed = w->ms + 4000u;
}

void kr_waiting_address(const kr_waiting *w, char out[32]) {
    out[0] = 0;
    if (is_known(w)) snprintf(out, 32, "%s:%u", w->outside, w->outside_port);
}
