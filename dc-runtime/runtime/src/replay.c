/* Bug-report replay: the tape of host input since a recent save state
 * (runtime/include/replay.h has the design). */
#include "replay.h"
#include "sh4rt.h"
#include "gamedesc.h"
#include "hostopt.h"
#include "savestate.h"
#include "maple_internal.h"
#include "pvr.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static const char *const k_names[RP_COUNT] = {"pad", "capture", "recentre", "key", "mouse", "pan", "wheel", "recentre_key",
                                              "cam_stick", "cam_buttons", "rtc", "vmu_time", "game0", "game1", "game2",
                                              "game3"};

/* ---- recording: a ring of changes ---- */
typedef struct {
    uint64_t val;
    uint32_t n;      /* the channel's call count at the change */
    uint32_t v;      /* guest vblank (low 32 bits) */
    uint8_t ch;
} rp_ent;

static rp_ent *g_ring;            /* RP_RING entries, allocated at the first change */
static uint64_t g_total;          /* entries ever written */
static uint32_t g_cnt[RP_COUNT];  /* calls per channel */
static uint64_t g_cur[RP_COUNT];  /* the value now */
static uint8_t g_have[RP_COUNT];
static uint32_t g_input_vb;   /* vblank of the last input change (replay_input_quiet) */

typedef struct {
    int valid;
    int mem;                      /* a snapshot kept in memory (savestate.c roll_point), not a file */
    char path[1024];
    uint64_t vblank, cycles;
    uint64_t entry;               /* g_total at the base */
    uint32_t cnt[RP_COUNT];
    uint64_t cur[RP_COUNT];
    uint8_t have[RP_COUNT];
    float wide;                   /* the widescreen factor at the base (the tape's aspect) */
    uint32_t wide_changes;        /* g_wide_changes at the base */
    int smooth;                   /* hostopt smooth_slowdowns at the base (the tape's timing) */
    uint32_t card_out[4];         /* per port, the DMAs its memory card was still out at the base (maple.c) */
} rp_base;
/* the bases, oldest first: the states saved or loaded since the last load
 * and the snapshots kept in memory (a load starts the list again) */
#define RP_BASES 6
static rp_base g_bases[RP_BASES];
static int g_nbases;
/* code review D2-3 #4: the aspect is the tape's from its base, so changes
 * after it (a window resized with aspect Auto) are counted, per vblank
 * (replay_poll), and reported with the tape */
static float g_wide_seen;         /* the factor at the last poll, 0 before the first */
static uint32_t g_wide_changes;   /* changes seen */
static uint64_t g_wide_change_v;  /* the vblank of the last one */
#define RP_LEAD 1800u   /* vblanks: a report's replay starts at the newest base at least this long (30 s) before it */

/* ---- playing ---- */
typedef struct { uint32_t n, v; uint64_t val; } rp_pent;
static struct {
    int armed;                    /* tape read, waiting for its state's load */
    int on;
    uint64_t base_v, base_cyc, end_v;
    rp_pent *e[RP_COUNT];
    uint32_t len[RP_COUNT], pos[RP_COUNT], cnt[RP_COUNT];
    uint64_t cur[RP_COUNT];
    uint64_t used, late, entries;
    int exit_at_end;
    char state[1100];
    char aspect[40];              /* the tape's aspect line (replay_aspect_spec), "" without */
    int smooth;                   /* the tape's smooth_slowdowns line (0 without) */
    uint32_t card_out[4];         /* the tape's card_out line (0 without) */
} P;

static uint32_t vb_now(void) { return (uint32_t)holly_raise_count(0, 3); }

int replay_playing(void) { return P.on; }
int replay_loading(void) { return P.armed && !P.on; }

static uint64_t play(int ch) {
    uint32_t k = P.cnt[ch]++;
    while (P.pos[ch] < P.len[ch] && P.e[ch][P.pos[ch]].n <= k) {
        const rp_pent *e = &P.e[ch][P.pos[ch]++];
        P.cur[ch] = e->val;
        P.used++;
        if (e->n == k && e->v != vb_now()) {   /* used at another vblank than recorded: out of step */
            if (!P.late)
                fprintf(stderr, "[replay] out of step: the first change used at another vblank: %s call %u, recorded at "
                                "vblank %u, used at %u\n", k_names[ch], k, e->v, vb_now());
            P.late++;
        }
    }
    return P.cur[ch];
}

uint64_t replay_tape(int ch, uint64_t live) {
    if ((unsigned)ch >= RP_COUNT) return live;
    if (P.on) return play(ch);
    uint32_t n = g_cnt[ch]++;
    if (g_have[ch] && g_cur[ch] == live) return live;
    g_cur[ch] = live;
    g_have[ch] = 1;
    if (ch != RP_RTC && ch != RP_VMU_TIME) g_input_vb = vb_now();   /* the player's input changed */
    if (!g_ring) {
        g_ring = (rp_ent *)malloc(sizeof(rp_ent) * RP_RING);
        if (!g_ring) return live;
    }
    rp_ent *e = &g_ring[g_total % RP_RING];
    e->val = live;
    e->n = n;
    e->v = vb_now();
    e->ch = (uint8_t)ch;
    g_total++;
    return live;
}

void replay_tape_f2(int ch, float *a, float *b) {
    uint32_t ua, ub;
    memcpy(&ua, a, 4);
    memcpy(&ub, b, 4);
    uint64_t r = replay_tape(ch, (uint64_t)ua | (uint64_t)ub << 32);
    ua = (uint32_t)r;
    ub = (uint32_t)(r >> 32);
    memcpy(a, &ua, 4);
    memcpy(b, &ub, 4);
}

/* replay.h: no input change for quiet_vb vblanks and the pad, sticks and keys
 * at rest (the clocks change by themselves and do not count) */
int replay_input_quiet(uint32_t quiet_vb) {
    if (P.on || (uint32_t)(vb_now() - g_input_vb) < quiet_vb) return 0;
    if (g_have[RP_PAD]) {
        uint64_t k = g_cur[RP_PAD];
        int jx = (int)((k >> 32) & 0xFF) - 128, jy = (int)((k >> 40) & 0xFF) - 128;
        if ((k & 0xFFFF) != 0xFFFF || ((k >> 16) & 0xFFFF) || jx < -8 || jx > 8 || jy < -8 || jy > 8) return 0;
    }
    static const int sticks[] = {RP_CAM_STICK, RP_GAME1, RP_MOUSE};
    for (size_t i = 0; i < sizeof sticks / sizeof sticks[0]; i++) {
        if (!g_have[sticks[i]]) continue;
        float x, y;
        uint32_t ux = (uint32_t)g_cur[sticks[i]], uy = (uint32_t)(g_cur[sticks[i]] >> 32);
        memcpy(&x, &ux, 4);
        memcpy(&y, &uy, 4);
        if (fabsf(x) > 0.1f || fabsf(y) > 0.1f) return 0;
    }
    static const int buttons[] = {RP_KEY, RP_CAM_BUTTONS, RP_GAME0, RP_GAME2, RP_GAME3, RP_RECENTRE, RP_RECENTRE_KEY, RP_CAPTURE};
    for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; i++)
        if (g_have[buttons[i]] && g_cur[buttons[i]]) return 0;
    return 1;
}

static void mark(const char *path, uint64_t vblank, uint64_t cycles, int mem, int reset) {
    if (reset) g_nbases = 0;
    if (g_nbases == RP_BASES) {
        memmove(&g_bases[0], &g_bases[1], sizeof g_bases[0] * (RP_BASES - 1));
        g_nbases--;
    }
    rp_base *b = &g_bases[g_nbases++];
    b->valid = 1;
    b->mem = mem;
    snprintf(b->path, sizeof b->path, "%s", path ? path : "");
    b->vblank = vblank;
    b->cycles = cycles;
    b->entry = g_total;
    memcpy(b->cnt, g_cnt, sizeof g_cnt);
    memcpy(b->cur, g_cur, sizeof g_cur);
    memcpy(b->have, g_have, sizeof g_have);
    const float w = pvr_wide_factor();
    if (g_wide_seen > 0.f && w != g_wide_seen) {   /* since the last poll: in the earlier bases' stretch */
        g_wide_changes++;
        g_wide_change_v = vblank;
    }
    g_wide_seen = w;
    b->wide = w;
    b->wide_changes = g_wide_changes;
    b->smooth = g_hostopt.smooth_slowdowns != 0;
    for (int p = 0; p < 4; p++) b->card_out[p] = maple_card_out_left(p);
}

void replay_base_saved(const char *path, uint64_t vblank, uint64_t cycles) {
    if (P.on) return;   /* a replay's own saves are not bases of the tape it plays */
    mark(path, vblank, cycles, 0, 0);
}

void replay_base_snapshot(uint64_t vblank, uint64_t cycles) {
    if (P.on) return;
    mark("", vblank, cycles, 1, 0);
}

/* the tape's first call is next: the cards are out as they were there, or in */
static void play_start(void) {
    P.on = 1;
    for (int p = 0; p < 4; p++) maple_card_out(p, P.card_out[p]);
}

void replay_base_loaded(const char *path, uint64_t vblank, uint64_t cycles) {
    if (P.armed && !P.on) {
        P.armed = 0;
        if (vblank != P.base_v || cycles != P.base_cyc) {
            fprintf(stderr, "[replay] the loaded state (vblank %llu, cycle %llu) is not the tape's base (vblank %llu, "
                            "cycle %llu): not replayed\n", (unsigned long long)vblank, (unsigned long long)cycles,
                    (unsigned long long)P.base_v, (unsigned long long)P.base_cyc);
        } else {
            play_start();
            fprintf(stderr, "[replay] playing %llu taped changes from vblank %llu to the report at vblank %llu\n",
                    (unsigned long long)P.entries, (unsigned long long)vblank, (unsigned long long)P.end_v);
            return;
        }
    }
    if (P.on) {   /* a load inside the replay (none on a tape: its base is the newest state) ends it */
        fprintf(stderr, "[replay] a state was loaded during the replay: input back to live\n");
        P.on = 0;
    }
    mark(path, vblank, cycles, 0, 1);
}

void replay_poll(void *c, uint64_t v) {
    if (!P.on) {
        const float w = pvr_wide_factor();
        if (g_wide_seen > 0.f && w != g_wide_seen) {
            g_wide_changes++;
            g_wide_change_v = v;
        }
        g_wide_seen = w;
    }
    if (!P.on || v < P.end_v) return;
    P.on = 0;
    uint64_t unused = 0;
    for (int ch = 0; ch < RP_COUNT; ch++) unused += P.len[ch] - P.pos[ch];
    int ok = !P.late && !unused;
    fprintf(stderr, "[replay] reached the report's vblank %llu: %llu of %llu changes used, %llu at another vblank "
                    "than recorded, %llu never reached: %s\n",
            (unsigned long long)v, (unsigned long long)P.used, (unsigned long long)P.entries,
            (unsigned long long)P.late, (unsigned long long)unused,
            ok ? "in step to the end" : "OUT OF STEP (the game took another path than in the report)");
    sh4rt_state_hash((sh4_ctx *)c, "replay_end", v);
    if (P.exit_at_end) {
        fprintf(stderr, "[replay] exit (%s)\n", ok ? "in step" : "out of step");
        fflush(NULL);
        exit(ok ? 0 : 4);
    }
    fprintf(stderr, "[replay] input back to live\n");
}

/* ---- the picture's aspect (replay.h) ---- */
/* the menu's ratios, as display_modes.c dm_auto_wide and ILLBLEED_ASPECT=W:H
 * compute them (the same float values) */
static const struct { const char *name; float wide; } k_ratios[] = {
    {"4:3", 1.f}, {"16:10", (16.f / 10.f) / (4.f / 3.f)}, {"16:9", (16.f / 9.f) / (4.f / 3.f)},
    {"21:9", (21.f / 9.f) / (4.f / 3.f)}, {"32:9", (32.f / 9.f) / (4.f / 3.f)}};

void replay_aspect_spec(float wide, char *out, size_t cap) {
    for (size_t i = 0; i < sizeof k_ratios / sizeof k_ratios[0]; i++)
        if (wide == k_ratios[i].wide) { snprintf(out, cap, "%s", k_ratios[i].name); return; }
    snprintf(out, cap, "x%.9g", (double)wide);   /* the factor exactly (pvr_rlist.c ILLBLEED_ASPECT=x...) */
}

int replay_aspect_from_system(const char *text, char *out, size_t cap) {
    /* system.txt's "Renderer: ... aspect 1.7778" (4 decimals: snapped to the menu's ratios) */
    const char *r = text ? strstr(text, "Renderer:") : NULL;
    const char *eol = r ? strchr(r, '\n') : NULL;
    const char *a = r ? strstr(r, "aspect ") : NULL;
    double x = 0.0;
    if (!a || (eol && a > eol) || sscanf(a + 7, "%lf", &x) != 1 || !(x > 0.0)) return 0;
    const double wide = x / (4.0 / 3.0);
    for (size_t i = 0; i < sizeof k_ratios / sizeof k_ratios[0]; i++)
        if (fabs(wide / k_ratios[i].wide - 1.0) <= 1e-3) { snprintf(out, cap, "%s", k_ratios[i].name); return 1; }
    replay_aspect_spec((float)(wide < 1.0 ? 1.0 : wide), out, cap);
    return 1;
}

const char *replay_tape_aspect(void) { return P.aspect; }

/* ---- the report's text ---- */
static int ch_of(const char *s) {
    for (int i = 0; i < RP_COUNT; i++)
        if (!strcmp(s, k_names[i])) return i;
    return -1;
}

typedef struct { char *p; size_t n, cap; } tbuf;
static void tb_printf(tbuf *b, const char *fmt, ...) {
    va_list ap;
    for (;;) {
        size_t room = b->cap - b->n;
        va_start(ap, fmt);
        int k = b->p ? vsnprintf(b->p + b->n, room, fmt, ap) : 0;
        va_end(ap);
        if (k < 0) return;
        if (b->p && (size_t)k < room) { b->n += (size_t)k; return; }
        size_t nc = b->cap ? b->cap * 2 : 65536;
        while (k >= 0 && nc - b->n <= (size_t)k) nc *= 2;
        char *q = (char *)realloc(b->p, nc);
        if (!q) return;
        b->p = q;
        b->cap = nc;
    }
}

static unsigned replay_minutes(void) {
    const char *e = getenv("ILLBLEED_BUGREPORT_REPLAY_MINUTES");
    int m = e && *e ? atoi(e) : 10;
    return m < 0 ? 0u : (unsigned)m;
}

/* the emulation thread, at the report: a copy of the tape since the base
 * (formatted by the report's worker: replay_snap_text) */
struct replay_snap {
    rp_base base;
    uint64_t now, n;
    float wide;                   /* the widescreen factor at the base (the tape's aspect) */
    float wide_now;               /* ... at the report */
    uint32_t wide_changes;        /* changes of it between the base and the report */
    uint64_t wide_change_v;       /* the vblank of the last */
    rp_ent *e;
    void *lent;                   /* the base's snapshot in memory (savestate.h sh4rt_ss_roll_lend), else NULL */
};

replay_snap *replay_snap_take(uint64_t now, char *why, size_t why_cap) {
    uint64_t maxv = (uint64_t)replay_minutes() * 3600u;
    if (P.on) { snprintf(why, why_cap, "this session is itself a replay"); return NULL; }
    if (!g_nbases) { snprintf(why, why_cap, "no save state was saved or loaded in this session"); return NULL; }
    /* the base: the newest at least RP_LEAD before the report (a replay with
     * some time before the problem), else the oldest usable one */
    const rp_base *pick = NULL;
    for (int i = g_nbases - 1; i >= 0; i--) {
        const rp_base *b = &g_bases[i];
        if (!b->valid || now < b->vblank || now - b->vblank > maxv || g_total - b->entry > RP_RING) continue;
        if (b->mem && !sh4rt_ss_roll_has(b->vblank, b->cycles)) continue;   /* overwritten since */
        int later = 0;   /* a file saved over since (the same quick-save slot): it holds the later state now */
        for (int k = i + 1; k < g_nbases && !b->mem && !later; k++)
            later = !g_bases[k].mem && strcmp(g_bases[k].path, b->path) == 0;
        if (later) continue;
        pick = b;
        if (now - b->vblank >= RP_LEAD) break;
    }
    if (!pick) {
        const rp_base *nb = &g_bases[g_nbases - 1];
        if (now < nb->vblank) snprintf(why, why_cap, "the last state is from another timeline");
        else if (now - nb->vblank > maxv)
            snprintf(why, why_cap, "the last state saved or loaded is %.1f minutes before the report (more than %u: "
                                   "ILLBLEED_BUGREPORT_REPLAY_MINUTES)", (now - nb->vblank) / 3596.4, replay_minutes());
        else if (g_total - nb->entry > RP_RING)
            snprintf(why, why_cap, "more input since the last state than the tape holds (%u changes)", RP_RING);
        else snprintf(why, why_cap, "the last state is no longer kept");
        return NULL;
    }
    replay_snap *s = (replay_snap *)calloc(1, sizeof *s);
    uint64_t n = g_total - pick->entry;
    if (s && n) s->e = (rp_ent *)malloc(sizeof(rp_ent) * (size_t)n);
    if (!s || (n && !s->e)) {
        free(s);
        snprintf(why, why_cap, "out of memory");
        return NULL;
    }
    s->base = *pick;
    if (pick->mem && !(s->lent = sh4rt_ss_roll_lend(pick->vblank, pick->cycles))) {   /* kept for the report's worker */
        free(s->e);
        free(s);
        snprintf(why, why_cap, "the snapshot in memory is no longer kept");
        return NULL;
    }
    s->now = now;
    s->n = n;
    /* code review D2-3 #4: the aspect from the base on (the replay starts
     * there); a change in the stretch is not on the tape (as for the other
     * settings): counted, logged and said in the tape's header */
    s->wide = pick->wide;
    s->wide_now = pvr_wide_factor();
    s->wide_changes = g_wide_changes - pick->wide_changes + (g_wide_seen > 0.f && s->wide_now != g_wide_seen);
    s->wide_change_v = s->wide_now != g_wide_seen ? now : g_wide_change_v;
    if (s->wide_changes) {
        char a0[40], a1[40];
        replay_aspect_spec(s->wide, a0, sizeof a0);
        replay_aspect_spec(s->wide_now, a1, sizeof a1);
        fprintf(stderr, "[replay] warning: the aspect changed %u time(s) after the tape's base (%s there, %s at the "
                        "report; the last change at vblank %llu): the tape has the base's, and its replay may go out of "
                        "step after the change\n", s->wide_changes, a0, a1, (unsigned long long)s->wide_change_v);
    }
    for (uint64_t i = 0; i < n;) {   /* at most two runs of the ring */
        uint64_t at = (pick->entry + i) % RP_RING, run = RP_RING - at;
        if (run > n - i) run = n - i;
        memcpy(s->e + i, g_ring + at, sizeof(rp_ent) * (size_t)run);
        i += run;
    }
    if (why_cap) why[0] = 0;
    return s;
}

const char *replay_snap_base(const replay_snap *s, uint64_t *vblank, uint64_t *cycles) {
    *vblank = s->base.vblank;
    *cycles = s->base.cycles;
    return s->base.path;
}

uint64_t replay_snap_changes(const replay_snap *s) { return s->n; }

void *replay_snap_snapshot(const replay_snap *s) { return s->lent; }

char *replay_snap_text(const replay_snap *s, const char *product) {
    tbuf b = {0, 0, 0};
    tb_printf(&b,
        "# %s bug report: replay tape (runtime/include/replay.h, format 1).  The host input the game was\n"
        "# given from the state in replay-base%s (saved, loaded or kept in memory at vblank %llu) up to the report\n"
        "# (vblank %llu).  To play it, set ILLBLEED_REPLAY=<this folder> and start the game: a headless\n"
        "# run (ILLBLEED_WINDOW=0) exits at the report's vblank; with a window your input takes over there.\n"
        "# Lines: <channel> <call number from the base> <vblank> <value, hex>, one per change.\n"
        "# Not on the tape: settings changed in this stretch (the replay uses settings.txt throughout),\n"
        "# Settings-screen actions that change the game at once (cheats, disc change, soft reset), host-side\n"
        "# assist state at the base (a fast-forward or a first-person toggle running), and an input\n"
        "# script's pokes.  The aspect line is the picture's aspect at the base (widescreen\n"
        "# changes what the game computes), played back whatever the display (ILLBLEED_ASPECT overrides).\n"
        "# smooth_slowdowns is that option at the base (it changes the game's timing; a tape without the\n"
        "# line is played with it off; ILLBLEED_SMOOTH_SLOWDOWNS overrides).\n",
        product, game_state_ext(), (unsigned long long)s->base.vblank, (unsigned long long)s->now);
    char asp[40];
    if (s->wide_changes) {
        char a1[40];
        replay_aspect_spec(s->wide, asp, sizeof asp);
        replay_aspect_spec(s->wide_now, a1, sizeof a1);
        tb_printf(&b, "# warning: the aspect changed %u time(s) in this stretch (%s at the base, %s at the report; the\n"
                      "# last change at vblank %llu): not on the tape, so the replay may go out of step after it.\n",
                  s->wide_changes, asp, a1, (unsigned long long)s->wide_change_v);
    }
    replay_aspect_spec(s->wide, asp, sizeof asp);
    tb_printf(&b, "version 1\nbase %llu %llu\nend %llu\naspect %s\nsmooth_slowdowns %d\n", (unsigned long long)s->base.vblank,
              (unsigned long long)s->base.cycles, (unsigned long long)s->now, asp, s->base.smooth);
    const uint32_t *co = s->base.card_out;
    if (co[0] | co[1] | co[2] | co[3])   /* a comment to a build from before this line, which refuses a line it does not know */
        tb_printf(&b, "# card_out %u %u %u %u\n", co[0], co[1], co[2], co[3]);
    for (int ch = 0; ch < RP_COUNT; ch++)
        if (s->base.have[ch]) tb_printf(&b, "init %s %llx\n", k_names[ch], (unsigned long long)s->base.cur[ch]);
    for (uint64_t i = 0; i < s->n; i++) {
        const rp_ent *e = &s->e[i];
        tb_printf(&b, "%s %u %u %llx\n", k_names[e->ch], e->n - s->base.cnt[e->ch], e->v, (unsigned long long)e->val);
    }
    tb_printf(&b, "# %llu changes\n", (unsigned long long)s->n);
    return b.p;
}

void replay_snap_free(replay_snap *s) {
    if (!s) return;
    sh4rt_ss_roll_return(s->lent);
    free(s->e);
    free(s);
}

/* ---- reading a tape ---- */
static void play_free(void) {
    for (int ch = 0; ch < RP_COUNT; ch++) {
        free(P.e[ch]);
        P.e[ch] = NULL;
        P.len[ch] = 0;
    }
}

static int load_text(const char *text, char *err, size_t cap) {
    play_free();
    memset(P.pos, 0, sizeof P.pos);
    memset(P.cnt, 0, sizeof P.cnt);
    memset(P.cur, 0, sizeof P.cur);
    P.used = P.late = P.entries = 0;
    P.aspect[0] = 0;
    P.smooth = 0;
    memset(P.card_out, 0, sizeof P.card_out);
    uint32_t capn[RP_COUNT] = {0};
    int have_base = 0, have_end = 0, line = 0;
    const char *s = text;
    while (s && *s) {
        const char *nl = strchr(s, '\n');
        size_t n = nl ? (size_t)(nl - s) : strlen(s);
        char l[256];
        snprintf(l, sizeof l, "%.*s", (int)(n < sizeof l ? n : sizeof l - 1), s);
        s = nl ? nl + 1 : NULL;
        line++;
        if (!strncmp(l, "# card_out ", 11)) {
            uint32_t co[4];
            if (sscanf(l + 11, "%u %u %u %u", &co[0], &co[1], &co[2], &co[3]) == 4)   /* else a comment like any other */
                for (int p = 0; p < 4; p++)   /* never longer than a load pulls one out */
                    P.card_out[p] = co[p] > MAPLE_CARD_OUT ? MAPLE_CARD_OUT : co[p];
            continue;
        }
        if (!l[0] || l[0] == '#' || l[0] == '\r') continue;
        char a[32];
        unsigned long long x = 0, y = 0, z = 0;
        if (sscanf(l, "%31s", a) != 1) continue;
        if (!strcmp(a, "version")) {
            if (sscanf(l, "%*s %llu", &x) != 1 || x != 1) { snprintf(err, cap, "line %d: not tape format 1", line); return -1; }
        } else if (!strcmp(a, "base")) {
            if (sscanf(l, "%*s %llu %llu", &x, &y) != 2) { snprintf(err, cap, "line %d: bad base", line); return -1; }
            P.base_v = x;
            P.base_cyc = y;
            have_base = 1;
        } else if (!strcmp(a, "end")) {
            if (sscanf(l, "%*s %llu", &x) != 1) { snprintf(err, cap, "line %d: bad end", line); return -1; }
            P.end_v = x;
            have_end = 1;
        } else if (!strcmp(a, "aspect")) {   /* since Yuki no Hi 0.5.9 (older tapes: system.txt) */
            char v[40];
            if (sscanf(l, "%*s %39s", v) != 1) { snprintf(err, cap, "line %d: bad aspect", line); return -1; }
            snprintf(P.aspect, sizeof P.aspect, "%s", v);
        } else if (!strcmp(a, "smooth_slowdowns")) {   /* since Yuki no Hi 0.6.0 (older tapes: off) */
            if (sscanf(l, "%*s %llu", &x) != 1 || x > 1) { snprintf(err, cap, "line %d: bad smooth_slowdowns", line); return -1; }
            P.smooth = (int)x;
        } else if (!strcmp(a, "init")) {
            char c[32];
            int ch;
            if (sscanf(l, "%*s %31s %llx", c, &x) != 2 || (ch = ch_of(c)) < 0) {
                snprintf(err, cap, "line %d: bad init", line);
                return -1;
            }
            P.cur[ch] = x;
        } else {
            int ch = ch_of(a);
            if (ch < 0 || sscanf(l, "%*s %llu %llu %llx", &x, &y, &z) != 3) {
                snprintf(err, cap, "line %d: not a tape line: %s", line, l);
                return -1;
            }
            if (P.len[ch] == capn[ch]) {
                uint32_t nc = capn[ch] ? capn[ch] * 2 : 256;
                rp_pent *q = (rp_pent *)realloc(P.e[ch], sizeof(rp_pent) * nc);
                if (!q) { snprintf(err, cap, "out of memory"); return -1; }
                P.e[ch] = q;
                capn[ch] = nc;
            }
            if (P.len[ch] && P.e[ch][P.len[ch] - 1].n >= (uint32_t)x) {
                snprintf(err, cap, "line %d: call numbers not increasing", line);
                return -1;
            }
            P.e[ch][P.len[ch]].n = (uint32_t)x;
            P.e[ch][P.len[ch]].v = (uint32_t)y;
            P.e[ch][P.len[ch]].val = z;
            P.len[ch]++;
            P.entries++;
        }
    }
    if (!have_base || !have_end) { snprintf(err, cap, "no base or end line"); return -1; }
    return 0;
}

#ifdef _WIN32
static void rp_set_env(const char *k, const char *v) { _putenv_s(k, v); }
#else
static void rp_set_env(const char *k, const char *v) { setenv(k, v, 1); }
#endif
static int rp_env_set(const char *k) {
    const char *e = getenv(k);
    return e && *e;
}

static char *rp_read_text(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *t = NULL;
    if (!fseek(f, 0, SEEK_END)) {
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len >= 0 && (t = (char *)malloc((size_t)len + 1)) != NULL) {
            size_t n = fread(t, 1, (size_t)len, f);
            t[n] = 0;
        }
    }
    fclose(f);
    return t;
}

void replay_init(void) {
    const char *dir = getenv("ILLBLEED_REPLAY");
    if (!dir || !*dir) return;
    char path[1100], err[256];
    snprintf(path, sizeof path, "%s/replay.txt", dir);
    char *t = rp_read_text(path);
    if (!t) { fprintf(stderr, "[replay] cannot read %s: no replay\n", path); return; }
    int r = load_text(t, err, sizeof err);
    free(t);
    if (r) { fprintf(stderr, "[replay] %s: %s: no replay\n", path, err); play_free(); return; }
    /* a scratch folder for what the replay writes: never the player's saves */
    char tmp[900] = ".";
#ifdef _WIN32
    char tp[MAX_PATH];
    DWORD n = GetTempPathA((DWORD)sizeof tp, tp);
    if (n && n < sizeof tp) snprintf(tmp, sizeof tmp, "%s%s-replay", tp, game_zip_prefix());
    CreateDirectoryA(tmp, NULL);
#endif
    char p[1100];
    if (!rp_env_set("ILLBLEED_LOADSTATE")) {
        snprintf(p, sizeof p, "%s/replay-base%s", dir, game_state_ext());
        FILE *bf = fopen(p, "rb");
        if (bf) fclose(bf);
        else snprintf(p, sizeof p, "%s/replay-base" GAME_FIRST_STATE_EXT, dir);   /* a report from before the game had its name */
        rp_set_env("ILLBLEED_LOADSTATE", p);
    }
    snprintf(P.state, sizeof P.state, "%s", getenv("ILLBLEED_LOADSTATE"));
    const char *ini = getenv("ILLBLEED_REPLAY_INI");
    if (ini && *ini) {
        rp_set_env("ILLBLEED_INI", ini);
    } else {   /* the report's settings, as illbleed.ini in the scratch folder (the game may write it) */
        snprintf(p, sizeof p, "%s/settings.txt", dir);
        char *s = rp_read_text(p);
        snprintf(p, sizeof p, "%s/%s", tmp, game_ini_name());
        FILE *f = s ? fopen(p, "wb") : NULL;
        if (f) {
            fputs(s, f);
            fclose(f);
            rp_set_env("ILLBLEED_INI", p);
        } else {
            fprintf(stderr, "[replay] no settings.txt in the report: the settings are this game's own\n");
        }
        free(s);
    }
    /* the picture's aspect at the report, not this display's: widescreen changes what the game
     * computes, and with aspect "auto" a headless replay took the primary display's mode (a remote
     * session's 1512x950 went out of step where the desktop's 640x480 had not, report 100613) */
    if (!rp_env_set("ILLBLEED_ASPECT")) {
        char asp[40] = "";
        const char *from = "the tape";
        if (P.aspect[0]) snprintf(asp, sizeof asp, "%s", P.aspect);
        else {
            snprintf(p, sizeof p, "%s/system.txt", dir);
            char *sys = rp_read_text(p);
            from = "system.txt";
            if (!replay_aspect_from_system(sys, asp, sizeof asp)) asp[0] = 0;
            free(sys);
        }
        if (asp[0]) {
            rp_set_env("ILLBLEED_ASPECT", asp);
            fprintf(stderr, "[replay] aspect %s, the report's (%s; ILLBLEED_ASPECT overrides)\n", asp, from);
        } else {
            fprintf(stderr, "[replay] the report's aspect is unknown: the settings' (an aspect \"auto\" follows this display)\n");
        }
    }
    /* the tape's timing: smooth_slowdowns changes when frames end, so it is the
     * tape's, not settings.txt's (a report from before 0.6.0 has neither the
     * line nor the key, and a Custom settings.txt could take Enhanced's value) */
    if (!rp_env_set("ILLBLEED_SMOOTH_SLOWDOWNS")) {
        rp_set_env("ILLBLEED_SMOOTH_SLOWDOWNS", P.smooth ? "1" : "0");
        fprintf(stderr, "[replay] smooth_slowdowns %d, the tape's (ILLBLEED_SMOOTH_SLOWDOWNS overrides)\n", P.smooth);
    }
    static const char *const scratch[][2] = {{"ILLBLEED_VMU", "vmu.bin"}, {"ILLBLEED_SAVESTATE_DIR", ""},
                                             {"ILLBLEED_BUGREPORT_DIR", "reports"}};
    for (size_t i = 0; i < sizeof scratch / sizeof scratch[0]; i++)
        if (!rp_env_set(scratch[i][0])) {
            snprintf(p, sizeof p, "%s%s%s", tmp, scratch[i][1][0] ? "/" : "", scratch[i][1]);
            rp_set_env(scratch[i][0], p);
        }
    const char *ex = getenv("ILLBLEED_REPLAY_EXIT");
    P.exit_at_end = ex && *ex ? ex[0] == '1' : sh4rt_headless();
    P.armed = 1;
    fprintf(stderr, "[replay] %s: %llu changes from vblank %llu to %llu; state %s, settings %s, scratch folder %s\n",
            path, (unsigned long long)P.entries, (unsigned long long)P.base_v, (unsigned long long)P.end_v, P.state,
            getenv("ILLBLEED_INI") ? getenv("ILLBLEED_INI") : "(own)", tmp);
}

/* ---- tests ---- */
void replay_test_reset(void) {
    memset(&P, 0, sizeof P);
    memset(g_bases, 0, sizeof g_bases);
    g_nbases = 0;
    g_input_vb = 0;
    g_total = 0;
    memset(g_cnt, 0, sizeof g_cnt);
    memset(g_cur, 0, sizeof g_cur);
    memset(g_have, 0, sizeof g_have);
    g_wide_seen = 0.f;
    g_wide_changes = 0;
    g_wide_change_v = 0;
}

int replay_test_load(const char *text, char *err, size_t cap) {
    if (load_text(text, err, cap)) return -1;
    play_start();
    return 0;
}
