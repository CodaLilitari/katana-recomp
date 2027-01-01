/* The page that is there while other players are still to come (runtime/play/kr_waiting.c): that every state of it fits, that no address
 * is on it before somebody wants that, and what its buttons do.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#include "../runtime/play/kr_waiting.h"
#include "../runtime/play/kr_way_in.h"
#include "kr/kr_overlay.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); print(); exit(1); } } while (0)

/* What has been drawn: boxes with letters in them, and the frames around panels and the chosen button */
static struct box { float x, y, w, h; char text[96]; } texts[64], frames[16], rects[64];
static unsigned text_count, frame_count, rect_count;

static void print(void) {
    for (unsigned i = 0; i < text_count; i++) fprintf(stderr, "%5.0f %5.0f  %s\n", texts[i].x, texts[i].y, texts[i].text);
}
void kr_overlay_rect(float x, float y, float w, float h, uint32_t rgba) {
    (void)rgba;
    rects[rect_count++] = (struct box){x, y, w, h, ""};
}
void kr_overlay_frame(float x, float y, float w, float h, float thickness, uint32_t rgba) {
    (void)thickness, (void)rgba;
    frames[frame_count++] = (struct box){x, y, w, h, ""};
}
void kr_overlay_text(float x, float y, float scale, uint32_t rgba, const char *text) {
    (void)rgba;
    struct box *b = &texts[text_count++];
    *b = (struct box){x, y, (float)strlen(text) * 6 * scale, 8 * scale, ""};
    snprintf(b->text, sizeof b->text, "%s", text);
}
static void draw(const kr_waiting *w) {
    text_count = frame_count = rect_count = 0;
    kr_waiting_draw(w);
}
static int says(const char *what) {
    for (unsigned i = 0; i < text_count; i++)
        if (strstr(texts[i].text, what)) return 1;
    return 0;
}

static int apart(const struct box *a, const struct box *b) {
    return a->x + a->w <= b->x || b->x + b->w <= a->x || a->y + a->h <= b->y || b->y + b->h <= a->y;
}
static int within(const struct box *a, const struct box *b) {
    return a->x >= b->x && a->y >= b->y && a->x + a->w <= b->x + b->w && a->y + a->h <= b->y + b->h;
}

/* Everything is in the picture, every letter is one that kr_overlay.c has, and nothing stands on anything else. */
static void fits(const kr_waiting *w) {
    static const struct box picture = {0, 0, 640, 480, ""};
    draw(w);
    CHECK(text_count && text_count <= 24);
    for (unsigned i = 0; i < text_count; i++) {
        CHECK(within(&texts[i], &picture) && texts[i].text[0]);
        for (const char *c = texts[i].text; *c; c++) CHECK(isalnum((unsigned char)*c) || strchr(" !\"#%&'()*+,-./:;<=>?@[\\]_|", *c));
        for (unsigned k = 0; k < i; k++) CHECK(apart(&texts[i], &texts[k]));
        for (unsigned k = 0; k < frame_count; k++) CHECK(within(&texts[i], &frames[k]) || apart(&texts[i], &frames[k]));
    }
    CHECK(frame_count >= 1);
    for (unsigned i = 1; i < rect_count; i++) {                         /* after the ground of it all: buttons are apart from each other */
        if (rects[i].h != 30) continue;
        CHECK(within(&rects[i], &picture));
        for (unsigned k = 1; k < i; k++) CHECK(rects[k].h != 30 || apart(&rects[i], &rects[k]));
        for (unsigned k = 0; k < text_count; k++) CHECK(within(&texts[k], &rects[i]) || apart(&texts[k], &rects[i]));
    }
}

static kr_waiting host(void) {
    kr_waiting w = {.hosting = 1, .players = 2, .here = 1, .port = 7845, .leads_back = 1, .ms = 1000, .inside = "192.168.1.23"};
    return w;
}
static void answer(kr_waiting *w, kr_router_result said, const char *outside, const char *how) {
    w->router = KR_WAITING_ANSWERED;
    w->said = said;
    snprintf(w->outside, sizeof w->outside, "%s", outside);
    w->outside_port = outside[0] ? 7845 : 0;
    w->how = how;
}

static void everything_fits(void) {
    static const char *const wrong[] = {NULL, "the host did not answer for a minute", "the host plays another build",
        "cannot listen on UDP port 65535: Only one usage of each socket address (protocol/network address/port) is normally permitted",
        "all players need the same native game and rollback support", "cannot use UDP port 65535 of 192.168.255.255", "cannot find a-very-long-name-that-goes-on-and-on-and-on.without.an.end.example",
        "x", ""};
    static const char *const how[] = {"PCP", "UPnP", "by hand", "directly", "", NULL};
    unsigned long pages = 0;
    for (int wide = 0; wide < 2; wide++)
        for (unsigned players = 2; players <= 4; players++)
            for (unsigned here = 0; here <= players; here++)
                for (unsigned state = 0; state < 128; state++) {
                    kr_waiting w = {.players = players, .here = here, .port = wide ? 65535 : 1, .outside_port = wide ? 65535 : 1, .ms = 100 + 377u * state,
                                    .leads_back = state & 1, .shows = state >> 1 & 1, .on_windows = state >> 3 & 1, .hosting = 1};
                    snprintf(w.inside, sizeof w.inside, "%s", wide ? "192.168.255.255" : "10.0.0.1");
                    snprintf(w.outside, sizeof w.outside, "%s", wide ? "203.200.255.255" : "1.1.1.1");
                    snprintf(w.address, sizeof w.address, "%s", wide ? "203.200.255.255" : "1.1.1.1");
                    w.copied = state >> 2 & 1 ? w.ms + 1 : 0;
                    for (int router = KR_WAITING_NOT_ASKED; router <= KR_WAITING_ANSWERED; router++)
                        for (int said = KR_ROUTER_OPEN; said <= KR_ROUTER_STOPPED; said++) {
                            w.router = router;
                            w.said = said;
                            w.how = how[state % 6];
                            fits(&w);
                            kr_waiting other = w;
                            other.outside[0] = 0;
                            fits(&other);
                            other = w;
                            other.inside_is_public = 1;
                            fits(&other);
                            pages += 3;
                        }
                    kr_waiting other = w;
                    other.inside[0] = 0;
                    fits(&other);
                    other = w;
                    other.only_here = 1;
                    fits(&other);
                    other = w;
                    other.room = wide ? 4294967295u : 7;
                    fits(&other);
                    for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
                        other = w;
                        other.failed = wrong[i];
                        fits(&other);
                        other.hosting = 0;
                        fits(&other);
                        other.number = i % 5u;
                        fits(&other);
                        other.room = i;
                        fits(&other);
                        pages += 4;
                    }
                    pages += 3;
                }
    printf("%lu pages\n", pages);
}

/* Nobody who looks on learns an address by which somebody's home can be reached, until a button is pressed. */
static void hidden(void) {
    kr_waiting w = host();
    draw(&w);
    CHECK(says("192.168.1.23") && says("PORT 7845") && says("Ask the router"));
    answer(&w, KR_ROUTER_OPEN, "203.0.113.7", "UPnP");
    draw(&w);
    CHECK(!says("203") && says("Address hidden") && says("Show it") && says("192.168.1.23"));
    kr_waiting_key(&w, KR_OVK_RIGHT);
    CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_NOTHING);
    draw(&w);
    CHECK(says("203.0.113.7") && says("Hide it"));
    CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_NOTHING);
    draw(&w);
    CHECK(!says("203"));

    /* A machine without a router has only the one that everybody can reach. */
    w = host();
    snprintf(w.inside, sizeof w.inside, "203.0.113.7");
    w.inside_is_public = 1;
    draw(&w);
    CHECK(!says("203"));
    answer(&w, KR_ROUTER_OPEN, "203.0.113.7", "directly");
    draw(&w);
    CHECK(!says("203") && says("No router"));
    w.shows = 1;
    draw(&w);
    CHECK(says("203.0.113.7"));

    /* A guest has the host's. */
    kr_waiting g = {.port = 7845, .address = "203.0.113.7", .leads_back = 1, .ms = 1000};
    draw(&g);
    CHECK(!says("203") && says("Joining"));
    g.ms = 9000;
    draw(&g);
    CHECK(!says("203") && says("No answer yet") && says("Show the address"));
    kr_waiting_key(&g, KR_OVK_CONFIRM);
    draw(&g);
    CHECK(says("203.0.113.7") && says("PORT 7845"));
    g.shows = 0;
    g.failed = "the host did not answer for a minute";
    draw(&g);
    CHECK(!says("203") && says("the host did not answer for a minute.") && says("Try again"));
}

static void presses(void) {
    kr_waiting w = host();
    w.ms = 300;                                             /* Enter still down from the menu before */
    CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_NOTHING && w.router == KR_WAITING_NOT_ASKED);
    CHECK(kr_waiting_key(&w, KR_OVK_BACK) == KR_WAITING_LEAVE);
    w.ms = 1000;
    CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_ASK);
    w.router = KR_WAITING_ASKING;                           /* Pressed twice, it must not leave. */
    CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_NOTHING);
    answer(&w, KR_ROUTER_OPEN, "203.0.113.7", "PCP");
    CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_COPY);
    char text[32];
    kr_waiting_address(&w, text);
    CHECK(!strcmp(text, "203.0.113.7:7845"));
    draw(&w);
    CHECK(says("Copied"));
    kr_waiting_copy_failed(&w);
    draw(&w);
    CHECK(!w.shows && !says("203.0.113.7") && !says("Copied") && says("Copy failed"));
    CHECK(kr_waiting_copy(&w) == KR_WAITING_COPY);
    draw(&w);
    CHECK(says("Copied") && !says("Copy failed"));
    w.ms += 5000;
    draw(&w);
    CHECK(!says("Copied") && says("Copy the address"));
    w.outside_port = 7846;                                  /* the one that the friends have to type */
    draw(&w);
    CHECK(says("PORT 7846") && says("PORT 7845"));
    kr_waiting_address(&w, text);
    CHECK(!strcmp(text, "203.0.113.7:7846"));
    CHECK(kr_waiting_copy(&w) == KR_WAITING_COPY && w.copied > w.ms);

    /* The router may grant a different port but leave the public address for the player to find. */
    kr_waiting port_only = w;
    port_only.outside[0] = 0;
    draw(&port_only);
    CHECK(says("PORT 7846") && says("PORT 7845") && !says("Copy the address"));
    CHECK(kr_waiting_copy(&port_only) == KR_WAITING_NOTHING);
    fits(&port_only);

    /* All the way round, both ways: copy, show, leave */
    w.chosen = KR_WAITING_NOTHING;
    CHECK(kr_waiting_key(&w, KR_OVK_LEFT) == KR_WAITING_NOTHING && w.chosen == KR_WAITING_LEAVE);
    CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_LEAVE);
    kr_waiting_key(&w, KR_OVK_TAB);
    CHECK(w.chosen == KR_WAITING_COPY);
    kr_waiting_key(&w, KR_OVK_DOWN);
    CHECK(w.chosen == KR_WAITING_SHOW);
    kr_waiting_key(&w, KR_OVK_UP);
    CHECK(w.chosen == KR_WAITING_COPY);
    CHECK(kr_waiting_key(&w, KR_OVK_F5) == KR_WAITING_NOTHING && w.chosen == KR_WAITING_COPY);

    static const kr_router_result again[] = {KR_ROUTER_REFUSED, KR_ROUTER_OFF, KR_ROUTER_SILENT, KR_ROUTER_BEHIND, KR_ROUTER_OFFLINE};
    for (unsigned i = 0; i < 4; i++) {
        w = host();
        answer(&w, again[i], "", "");
        CHECK(kr_waiting_key(&w, KR_OVK_CONFIRM) == KR_WAITING_ASK);
        kr_waiting_address(&w, text);
        CHECK(!text[0]);
    }
    /* A guest has nothing to press until something is wrong, and never leaves by accident. */
    kr_waiting g = {.port = 7845, .address = "203.0.113.7", .ms = 1000};
    CHECK(kr_waiting_key(&g, KR_OVK_CONFIRM) == KR_WAITING_NOTHING && !g.shows);
    CHECK(kr_waiting_copy(&g) == KR_WAITING_NOTHING);
    g.failed = "the host left";
    CHECK(kr_waiting_key(&g, KR_OVK_CONFIRM) == KR_WAITING_RETRY);
    draw(&g);
    CHECK(says("Quit"));
}

static void arrow(void) {
    kr_waiting w = host();
    draw(&w);
    for (unsigned i = 0; i < text_count; i++) {
        if (strcmp(texts[i].text, "Back to the game") && strcmp(texts[i].text, "Ask the router")) continue;
        kr_waiting_act wanted = texts[i].text[0] == 'B' ? KR_WAITING_LEAVE : KR_WAITING_ASK;
        float x = texts[i].x + texts[i].w / 2, y = texts[i].y + 5;
        kr_waiting m = w;
        CHECK(kr_waiting_mouse(&m, x, y, 0) == KR_WAITING_NOTHING && m.chosen == wanted);
        CHECK(kr_waiting_mouse(&m, x, y, 1) == wanted);
        CHECK(kr_waiting_mouse(&m, x, y - 60, 1) == KR_WAITING_NOTHING && m.chosen == wanted);
        m.ms = 300;
        CHECK(kr_waiting_mouse(&m, x, y, 1) == KR_WAITING_NOTHING);
    }
}

static void counts(void) {
    kr_waiting w = host();
    draw(&w);
    CHECK(says("Waiting for player 2"));
    w.players = 4;
    draw(&w);
    CHECK(says("Waiting for 3 more players"));
    w.here = 3;
    draw(&w);
    CHECK(says("Waiting for 1 more player") && !says("players"));
    w.here = 4;
    draw(&w);
    CHECK(says("Everyone is here"));
    kr_waiting g = {.players = 3, .here = 2, .number = 2, .port = 7845, .ms = 1000};
    draw(&g);
    CHECK(says("Waiting for 1 more player") && says("You are in, as player 2."));
}

int main(void) {
    CHECK(kr_way_in_renew_ms(0) == -1);
    CHECK(kr_way_in_renew_ms(1) == 500);
    CHECK(kr_way_in_renew_ms(4) == 2000);
    CHECK(kr_way_in_renew_ms(3600) == 1800000);
    CHECK(kr_way_in_renew_ms(UINT32_MAX) == 43200000);
    everything_fits();
    hidden();
    presses();
    arrow();
    counts();
    puts("waiting tests passed");
    return 0;
}
