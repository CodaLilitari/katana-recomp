/* Frame timing, output to a front end and geometry stream framing shared by
 * the native frame loop and the reference device implementation. Included by
 * one of those two translation units, never both. The scene and the front
 * end see identical picture commands on both paths.
 *
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */

uint64_t kr_cycles;
uint64_t kr_next_event;

#ifdef KR_FRAME_CLOCK
/* The code has gone on for half a second without waiting. Perhaps it does wait, in a way that nobody has recognised: so time
 * goes by from now on as it would without a clock by frames, until something happens. Each such place is told once. */
uint64_t kr_spent;
__attribute__((noinline)) void kr_lost_patience(uint32_t pc);           /* a debugger can stop here and say who waits */
void kr_lost_patience(uint32_t pc) {
    static uint32_t told[64];
    static unsigned count;
    for (unsigned i = 0; i < count; i++)
        if (told[i] == pc) return;
    if (count == sizeof told / sizeof *told) return;
    told[count++] = pc;
    fprintf(stderr, "katana-recomp: impatient at %08x in frame %llu\n", pc, (unsigned long long)(kr_cycles / KR_FRAME_CYCLES));
}
void kr_impatient(kr_ctx *c, unsigned n, uint32_t pc) {
    (void)c;
    if (kr_spent - n <= KR_PATIENCE) kr_lost_patience(pc);
    kr_cycles += n;
}
#endif

/* A front end's hooks (kr_host.h). Unset in headless runs. */
static const kr_host *host;
void kr_host_attach(const kr_host *h) { host = h; }

/* Those that draw, or wait for the system: not on the game's stack */
static void host_vblank(void *c) { host->vblank(c); }
static void host_render(void *in_progress) { host->render(*(const int *)in_progress); }
static void host_frame_read(void *range) { host->frame_read(((const uint32_t *)range)[0], ((const uint32_t *)range)[1]); }

/* Video memory the front end wants to hear about before the game reads it (kr_host.h). */
static struct { uint32_t lo, hi; } watched[4];
static unsigned watch_count;

void kr_host_watch_vram(uint32_t lo, uint32_t hi) {
    if (lo >= hi) return;
    unsigned n = 0;
    for (unsigned i = 0; i < watch_count; i++)
        if (watched[i].hi <= lo || watched[i].lo >= hi) watched[n++] = watched[i];
    if (n == 4) {
        memmove(watched, watched + 1, 3 * sizeof *watched);
        n = 3;
    }
    watched[n].lo = lo;
    watched[n].hi = hi;
    watch_count = n + 1;
}

void kr_host_vram_read(uint32_t offset, uint32_t size) {
    for (unsigned i = 0; i < watch_count;) {
        if (offset >= watched[i].hi || offset + size <= watched[i].lo) { i++; continue; }
        uint32_t lo = watched[i].lo, hi = watched[i].hi;
        memmove(watched + i, watched + i + 1, (watch_count - i - 1) * sizeof *watched);
        watch_count--;
        if (host && host->frame_read) kr_on_host_stack(host_frame_read, (uint32_t[2]){lo, hi});
    }
}

#ifdef KR_TRACE
static uint64_t yuv_textures, ta_blocks, render_requests;
static void trace_ta_summary(void);

void kr_trace_devices(void) {
    fprintf(stderr, "katana-recomp: yuv_textures=%llu ta_blocks=%llu render_requests=%llu\n",
            (unsigned long long)yuv_textures, (unsigned long long)ta_blocks,
            (unsigned long long)render_requests);
    trace_ta_summary();
}
#define COUNT_EVENT(x) ((void)++(x))
#else
#define COUNT_EVENT(x) ((void)0)
#endif

/* storage owned by kr_core.c */
uint8_t *kr_p4_ptr(uint32_t a);
uint32_t *kr_holly_ptr(uint32_t phys);
uint8_t *kr_vram_ptr(void);
uint32_t kr_vram64_to_32(uint32_t off);

#define LINES 525u
#define CYCLES_PER_FRAME KR_FRAME_CYCLES
#define CYCLES_PER_LINE (CYCLES_PER_FRAME / LINES)
#define VBLANK_LINE 480u
#define PVR_TEXT_CONTROL 0x005F80E4u
#define PVR_PAL_RAM_CTRL 0x005F8108u
#define PVR_PALETTE_RAM 0x005F9000u
#define RTC_START 1577836800u             /* 2000-01-01 00:00:00 UTC, seconds since 1950 */

static uint64_t next_vblank_in = CYCLES_PER_LINE * VBLANK_LINE;
static uint64_t next_vblank_out = CYCLES_PER_FRAME;
static uint64_t render_done_at;          /* 0: none pending */
static int in_irq;

#if !defined(KR_STANDALONE) || defined(KR_TRACE)
static uint32_t reg(uint32_t p) { return *kr_holly_ptr(p); }
#endif
static void set_reg(uint32_t p, uint32_t v) { *kr_holly_ptr(p) = v; }

/* What native code is told instead (kr/kr_console.h) */
int kr_events_off;
static void (*native)(kr_ctx *c, unsigned what);
static uint32_t native_stack, to_tell;
void kr_events_to(void (*routine)(kr_ctx *c, unsigned what), uint32_t stack) {
    native = routine;
    native_stack = stack;
}
#ifndef KR_STANDALONE
static int is_native(void) { return native && !kr_port_off && !kr_events_off; }
#endif

static void tell_native(kr_ctx *c) {
    kr_ctx before = *c;
    uint32_t what = to_tell;
    to_tell = 0;
    if (native_stack) c->r[15] = native_stack;
    in_irq++;
    kr_safe_point_held++;
    native(c, what);
    kr_safe_point_held--;
    in_irq--;
    *c = before;
}

enum { GRAPHICS_LEVEL = 6 };                        /* the highest level at which that chip interrupts anybody */

/* ---- the tile accelerator's input ------------------------------------------------------------
 * The FIFO takes 32-byte blocks: global parameters (polygon, sprite, modifier volume), vertex
 * parameters, and control parameters (end of list, user tile clip, object list set). Vertex
 * parameters are 32 or 64 bytes depending on the polygon header in force; a 64-byte one
 * arrives as two blocks. This tracker follows that framing and the list types, enough to
 * raise the list-end interrupts; the translator parses the same stream for drawing. */

static struct {
    int open;            /* a list is open and its type latched */
    uint32_t list;       /* 0 opaque, 1 opaque modifier, 2 translucent, 3 translucent modifier, 4 punch-through */
    uint32_t vsize;      /* vertex parameter size for the global parameter in force */
    int skip;            /* blocks still to come of a 64-byte parameter */
} ta;

/* The parameter being assembled, kept only while something records scenes. */
static uint32_t packet[16];
static unsigned packet_words;

#ifdef KR_TRACE
/* Use the same parameter boundaries as the interrupt tracker. Keep only
 * the last two polygon positions and the current first block's position
 * while assembling a strip. The trace emits aggregate counts only. */
static struct {
    uint64_t polygons, sprites, modifiers, textured, vertices, lists[5];
    uint64_t orphans, invalid, partial, reserved, nonfinite, strips, short_strips;
    uint64_t polygon_vertices, short_one, interrupted, dropped, triangles, nonfinite_triangles, zero_area, repeated;
    uint32_t first_word, tsp[2], tcw[2];
    int has_vertices, polygon;
} stats;

static struct {
    uint64_t length, nonfinite, zero_area, repeated;
    struct { double x, y; int bad_xyz; } a, b, current;
} strip;

/* System Architecture pp. 184-185 and 212-213. The raw base field has
 * 21 bits in units of eight bytes. Count distinct field values without
 * aliasing the upper half onto the retail 8 MiB of texture memory. */
static struct {
    uint64_t slots, secondary, high, linear, stride, mip, vq, formats[8], invalid_dual;
    uint32_t bases;
    uint8_t seen[1u << 18];
} textures;

/* A probe is a read of existing storage at header completion. It cannot
 * establish what the hardware would sample at render time. No texel
 * values, addresses or hashes are emitted. */
static struct {
    int enabled;
    uint64_t sampled, differing, unsupported, unavailable;
} probe;

void kr_trace_probe_textures(int enable) { probe.enabled = enable; }

static void probe_texture(uint32_t tsp, uint32_t tcw) {
    kr_texture_source source = {
        .vram = kr_vram_ptr(), .vram_size = 8u << 20,
        .palette = kr_holly_ptr(PVR_PALETTE_RAM), .palette_entries = 1024,
        .text_control = reg(PVR_TEXT_CONTROL), .pal_ram_ctrl = reg(PVR_PAL_RAM_CTRL)
    };
    unsigned w, h;
    if (!kr_texture_extent(tsp, tcw, source.text_control, &w, &h)) {
        probe.unsupported++;
        return;
    }
    uint32_t a, b, c;
    if (!kr_texture_argb(&source, tsp, tcw, 0, 0, &a) ||
        !kr_texture_argb(&source, tsp, tcw, w / 2, h / 2, &b) ||
        !kr_texture_argb(&source, tsp, tcw, w - 1, h - 1, &c)) {
        probe.unavailable++;
        return;
    }
    probe.sampled++;
    if (a != b || a != c) probe.differing++;
}

static void trace_texture(uint32_t tsp, uint32_t tcw) {
    if (probe.enabled) probe_texture(tsp, tcw);
    uint32_t base = tcw & 0x1FFFFFu;
    uint8_t *byte = &textures.seen[base >> 3];
    uint8_t mask = (uint8_t)(1u << (base & 7u));
    if (!(*byte & mask)) {
        *byte |= mask;
        textures.bases++;
    }
    if (base >= 0x100000u) textures.high++;

    unsigned format = (tcw >> 27) & 7u;
    textures.slots++;
    textures.formats[format]++;
    if (tcw & (1u << 30)) textures.vq++;
    /* Palette selectors occupy the scan order and stride bits. Mip is
     * ignored for linear textures. Count flags, without sampling VRAM. */
    if (format != 5 && format != 6 && (tcw & (1u << 26))) {
        textures.linear++;
        if (tcw & (1u << 25)) textures.stride++;
    } else if (tcw & (1u << 31)) {
        textures.mip++;
    }
}

static void trace_ta_summary(void) {
    fprintf(stderr, "katana-recomp: ta polygons=%llu sprites=%llu modifiers=%llu textured=%llu "
            "vertices=%llu strips=%llu lists=%llu,%llu,%llu,%llu,%llu\n",
            (unsigned long long)stats.polygons, (unsigned long long)stats.sprites,
            (unsigned long long)stats.modifiers, (unsigned long long)stats.textured,
            (unsigned long long)stats.vertices, (unsigned long long)stats.strips,
            (unsigned long long)stats.lists[0], (unsigned long long)stats.lists[1],
            (unsigned long long)stats.lists[2], (unsigned long long)stats.lists[3],
            (unsigned long long)stats.lists[4]);
    fprintf(stderr, "katana-recomp: ta orphans=%llu invalid_lists=%llu partial=%llu "
            "reserved=%llu nonfinite_xyz=%llu short_strips=%llu pending=%d\n",
            (unsigned long long)stats.orphans, (unsigned long long)stats.invalid,
            (unsigned long long)stats.partial, (unsigned long long)stats.reserved,
            (unsigned long long)stats.nonfinite, (unsigned long long)stats.short_strips, ta.skip);
    fprintf(stderr, "katana-recomp: ta geometry complete_strips=%llu short_one=%llu short_two=%llu "
            "interrupted_strips=%llu dropped_vertices=%llu open_vertices=%llu "
            "triangle_candidates=%llu nonfinite_triangles=%llu zero_area_xy=%llu polygon_vertices=%llu repeated_xy=%llu\n",
            (unsigned long long)(stats.strips - stats.short_strips), (unsigned long long)stats.short_one,
            (unsigned long long)(stats.short_strips - stats.short_one), (unsigned long long)stats.interrupted,
            (unsigned long long)stats.dropped, (unsigned long long)strip.length,
            (unsigned long long)stats.triangles, (unsigned long long)stats.nonfinite_triangles,
            (unsigned long long)stats.zero_area, (unsigned long long)stats.polygon_vertices,
            (unsigned long long)stats.repeated);
    fprintf(stderr, "katana-recomp: ta textures slots=%llu secondary=%llu bases=%u high=%llu "
            "linear=%llu stride=%llu mip=%llu vq=%llu invalid_dual=%llu formats=",
            (unsigned long long)textures.slots, (unsigned long long)textures.secondary, textures.bases,
            (unsigned long long)textures.high, (unsigned long long)textures.linear,
            (unsigned long long)textures.stride, (unsigned long long)textures.mip,
            (unsigned long long)textures.vq, (unsigned long long)textures.invalid_dual);
    for (unsigned i = 0; i < 8; i++)
        fprintf(stderr, "%s%llu", i ? "," : "", (unsigned long long)textures.formats[i]);
    fputc('\n', stderr);
    if (probe.enabled)
        fprintf(stderr, "katana-recomp: ta probe sampled=%llu differing=%llu unsupported=%llu unavailable=%llu\n",
                (unsigned long long)probe.sampled, (unsigned long long)probe.differing,
                (unsigned long long)probe.unsupported, (unsigned long long)probe.unavailable);
}

/* See System Architecture sections 3.7.4.3 and 3.7.6.1. Only an explicit
 * end-of-strip commits candidates. A completed non-vertex parameter or
 * a list reset discards an unfinished strip. */
static void finish_strip(int eos) {
    if (eos) {
        stats.strips++;
        if (strip.length < 3) {
            stats.short_strips++;
            if (strip.length == 1) stats.short_one++;
        } else {
            stats.triangles += strip.length - 2;
            stats.nonfinite_triangles += strip.nonfinite;
            stats.zero_area += strip.zero_area;
            stats.repeated += strip.repeated;
        }
    } else if (strip.length) {
        stats.interrupted++;
        stats.dropped += strip.length;
    }
    memset(&strip, 0, sizeof strip);
}

static void trace_polygon_vertex(uint32_t pcw) {
    stats.polygon_vertices++;
    if (strip.current.bad_xyz) stats.nonfinite++;
    if (++strip.length >= 3) {
        /* Test only finite triangles. Winding does not affect zero area.
         * Double precision keeps products of finite binary32 inputs in range. */
        if (strip.a.bad_xyz || strip.b.bad_xyz || strip.current.bad_xyz) {
            strip.nonfinite++;
        } else if ((strip.b.x - strip.a.x) * (strip.current.y - strip.a.y) ==
                   (strip.b.y - strip.a.y) * (strip.current.x - strip.a.x)) {
            strip.zero_area++;
            /* Count a triangle at most once, including when all three
             * projected positions coincide. Signed zero compares equal. */
            if ((strip.a.x == strip.b.x && strip.a.y == strip.b.y) ||
                (strip.a.x == strip.current.x && strip.a.y == strip.current.y) ||
                (strip.b.x == strip.current.x && strip.b.y == strip.current.y))
                strip.repeated++;
        }
    }
    strip.a = strip.b;
    strip.b = strip.current;
    if (pcw & (1u << 28)) finish_strip(1);
}

/* What a parameter's first block says that is needed at its end */
static void trace_block(const uint32_t d[8]) {
    uint32_t pcw = d[0];
    stats.first_word = pcw;
    if ((pcw >> 29 == 4 || pcw >> 29 == 5) && (pcw & 8u)) {
        stats.tsp[0] = d[2];
        stats.tcw[0] = d[3];
        stats.tsp[1] = d[4];
        stats.tcw[1] = d[5];
    }
    if (pcw >> 29 == 7 && stats.polygon) {
        /* Reject NaNs and infinities before evaluating any guest floats. */
        strip.current.bad_xyz = 0;
        for (unsigned i = 1; i <= 3; i++)
            if ((d[i] & 0x7F800000u) == 0x7F800000u) strip.current.bad_xyz = 1;
        if (!strip.current.bad_xyz) {
            strip.current.x = kr_bits_f(d[1]);
            strip.current.y = kr_bits_f(d[2]);
        }
    }
}

/* Record from the same boundaries as the interrupt and counter logic.
 * With no preview requested the tracker still retains no block payloads. */
static void trace_parameter(void) {
    if (kr_capture) kr_scene_submit(kr_capture, packet, packet_words, ta.open ? ta.list : 0);
    uint32_t pcw = stats.first_word;
    if (pcw >> 29 != 7 && strip.length) finish_strip(0);
    switch (pcw >> 29) {
    case 0:
        if (ta.open && ta.list < 5 && stats.has_vertices) stats.lists[ta.list]++;
        stats.has_vertices = stats.polygon = 0;
        break;
    case 4: case 5:
        stats.polygon = 0;
        if (ta.list >= 5) { stats.invalid++; break; }
        if (pcw >> 29 == 5) stats.sprites++;
        else if (ta.list == 1 || ta.list == 3) { stats.modifiers++; break; }
        else { stats.polygons++; stats.polygon = 1; }
        if (pcw & 8u) {
            stats.textured++;
            trace_texture(stats.tsp[0], stats.tcw[0]);
            /* Sprites have an offset color in the second slot. For
             * polygons, two-volume mode needs shadow and excludes
             * floating-point color. Do not guess a second TCW there. */
            if (stats.polygon && (pcw & 0x40u)) {
                if (!(pcw & 0x80u) || ((pcw >> 4) & 3u) == 1) {
                    textures.invalid_dual++;
                } else {
                    textures.secondary++;
                    trace_texture(stats.tsp[1], stats.tcw[1]);
                }
            }
        }
        break;
    case 7:
        if (!ta.open) { stats.orphans++; break; }
        if (ta.list >= 5) break;
        stats.vertices++;
        stats.has_vertices = 1;
        if (stats.polygon) trace_polygon_vertex(pcw);
        break;
    case 3: case 6:
        stats.reserved++;
        break;
    }
}
#else
#define trace_parameter() ((void)0)
#endif

/* What is counted and drawn without a window is the game's own, not what is done aside (kr_state.h). */
#ifdef KR_TRACE
static int is_traced(void) { return kr_capture && !kr_aside; }
#endif

/* A complete parameter: 8 words, or 16 once the second block has arrived. */
static void complete_parameter(void) {
    if (host && host->ta_parameter) host->ta_parameter(packet, packet_words, ta.open ? ta.list : 0);
    if (!kr_aside) trace_parameter();
}

void kr_ta_reset(void) {
    if (host && host->ta_parameter && (ta.skip || ta.open)) host->ta_parameter(NULL, 0, 0);
#ifdef KR_TRACE
    if (is_traced() && (ta.skip || ta.open)) kr_scene_submit(kr_capture, NULL, 0, 0);
    if (!kr_aside) {
        if (ta.skip) stats.partial++;
        stats.has_vertices = stats.polygon = 0;
        finish_strip(0);
    }
#endif
    memset(&ta, 0, sizeof ta);
}

void kr_ta_track(kr_ctx *c, const uint32_t d[8]) {
    (void)c;
    int recording = host && host->ta_parameter;
#ifdef KR_TRACE
    if (is_traced()) recording = 1;
#endif
    if (recording) {
        memcpy(packet + (ta.skip ? 8 : 0), d, 8 * sizeof *d);
        packet_words = ta.skip ? 16 : 8;
    }
    if (ta.skip) {
        ta.skip = 0;
        complete_parameter();
        return;
    }
    uint32_t pcw = d[0];
#ifdef KR_TRACE
    if (!kr_aside) trace_block(d);
#endif
    switch (pcw >> 29) {
    case 0: {                                        /* end of list */
        complete_parameter();
#ifndef KR_STANDALONE
        static const int bit[5] = {IST_TA_OPAQUE, IST_TA_OPAQUE_MOD, IST_TA_TRANS, IST_TA_TRANS_MOD, IST_TA_PUNCH};
        if (ta.open && ta.list < 5) kr_holly_raise((uint32_t)bit[ta.list]);
#endif
        ta.open = 0;
        ta.vsize = 0;
        return;
    }
    case 4: {                                        /* polygon or modifier volume */
        if (!ta.open) { ta.list = (pcw >> 24) & 7u; ta.open = 1; }
        if (ta.list == 1 || ta.list == 3) { ta.vsize = 64; break; }
        uint32_t col = (pcw >> 4) & 3u, tex = (pcw >> 3) & 1u, off = (pcw >> 2) & 1u, vol = (pcw >> 6) & 1u;
        if (col == 2 && (vol || (off && tex))) ta.skip = 1;   /* intensity mode 1 with offset or two volumes: 64 bytes */
        ta.vsize = vol ? (tex ? 64u : 32u) : ((tex && col == 1) ? 64u : 32u);
        break;
    }
    case 5:                                          /* sprite */
        if (!ta.open) { ta.list = (pcw >> 24) & 7u; ta.open = 1; }
        ta.vsize = 64;
        break;
    case 7:                                          /* vertex */
        if (ta.vsize == 64) ta.skip = 1;
        break;
    default:                                         /* user tile clip, object list set */
        break;
    }
    if (!ta.skip) complete_parameter();
}

uint32_t kr_clock(void) { return RTC_START + (uint32_t)(kr_cycles / KR_CPU_HZ); }

/* Two settings that a renderer keeps for itself, since they are not 0 until somebody says so */
static void tell_renderers(uint32_t p, uint32_t v) {
    if (host && host->pvr_write) host->pvr_write(p, v);
#ifdef KR_TRACE
    if (kr_capture) kr_capture_write(p, v);
#endif
}

void kr_dev_render(void) {
    if (!kr_aside) {
        COUNT_EVENT(render_requests);
#ifdef KR_TRACE
        if (kr_capture) kr_capture_render(render_requests, ta.skip || ta.open);
#endif
        if (host && host->render) kr_on_host_stack(host_render, &(int){ta.skip || ta.open});
    }
    render_done_at = kr_cycles + CYCLES_PER_FRAME / 4;
    if (render_done_at < kr_next_event) kr_next_event = render_done_at;
}

/* ---- pictures without the chip (kr_picture.c) -------------------------------------------------------- */

void kr_dev_picture_pass(int continuation, uint32_t key, unsigned columns, unsigned rows, int presorted) {
    kr_ta_reset();
#ifdef KR_TRACE
    if (is_traced()) kr_scene_pass(kr_capture, continuation, key, columns, rows, presorted);
#endif
    if (host && host->picture_pass) host->picture_pass(continuation, key, columns, rows, presorted);
}

unsigned kr_dev_picture_beside(unsigned width, unsigned height) {
    return host && host->beside ? host->beside(width, height) : 0;
}
int kr_dev_picture_aside(int begins) { return host && host->picture_aside && host->picture_aside(begins); }
void kr_dev_picture_differs(const uint32_t *palette, unsigned left, unsigned top, unsigned right, unsigned bottom) {
    if (host && host->picture_differs) host->picture_differs(palette, left, top, right, bottom);
}
void kr_dev_picture_leave_out(void) {
    if (host && host->picture_leave_out) host->picture_leave_out();
}

static void host_picture_keep(void *to) { host->picture_keep(*(uint32_t *)to); }
void kr_dev_picture_keep(uint32_t to) {
    if (host && host->picture_keep) kr_on_host_stack(host_picture_keep, &to);
}
int kr_dev_picture_is_kept(void) { return host && host->picture_is_kept && host->picture_is_kept(); }

void kr_dev_picture_set(uint32_t offset, uint32_t value) {
    uint32_t p = 0x005F8000u + offset;
    set_reg(p, value);
    if (p == 0x005F811Cu || p == 0x005F8080u) tell_renderers(p, value);
}

static void register_clock(void) {
    kr_state_block("clock", &kr_cycles, sizeof kr_cycles, KR_STATE_GAME);
    kr_state_block("next-event", &kr_next_event, sizeof kr_next_event, KR_STATE_GAME);
#ifdef KR_FRAME_CLOCK
    kr_state_block("spent", &kr_spent, sizeof kr_spent, KR_STATE_HOST);
#endif
    kr_state_block("vblank-in", &next_vblank_in, sizeof next_vblank_in, KR_STATE_GAME);
    kr_state_block("vblank-out", &next_vblank_out, sizeof next_vblank_out, KR_STATE_GAME);
    kr_state_block("render-done", &render_done_at, sizeof render_done_at, KR_STATE_GAME);
    if (native) kr_state_block("native-events", &to_tell, sizeof to_tell, KR_STATE_GAME);
}

static void register_presentation(void) {
    /* For a front end: the parameter it is being sent, which goes into the lists it may draw a
     * frame the game reads back from, and the video memory it watches for that. Both decide
     * what the game sees, with the front end's own record of those frames. */
    kr_state_block("ta-packet", packet, sizeof packet, KR_STATE_GAME);
    kr_state_block("ta-packet-words", &packet_words, sizeof packet_words, KR_STATE_GAME);
    kr_state_block("vram-watch", watched, sizeof watched, KR_STATE_GAME);
    kr_state_block("vram-watch-count", &watch_count, sizeof watch_count, KR_STATE_GAME);
}
