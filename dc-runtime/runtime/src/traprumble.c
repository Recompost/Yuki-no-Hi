/* Spot hints (hostopt.h spot_hints): a heartbeat on the pad's heavy motor
 * near the spots where the Horror Monitor can be used.  Host-side output
 * only: it reads guest RAM and never writes it.
 *
 * Where the spots are (findings skill, illbleed.md "Horror Monitor spots"):
 * the game keeps a per-frame list of the objects near the player, u32 at
 * 0x8C1A45BC -> 0x1C-byte entries {u32 id, u32 object index +4, f32 x y z
 * +8, f32 distance to the player +0x14, s8 type +0x18} ending with id
 * 0xFFFFFFFF.  The monitor view's target search (sub_8C037CD4, called by the
 * first-person handler sub_8C057A8A) walks that list and accepts an entry
 * when its type is not 5 and its "found" flag is clear: bit obj * 2 + base +
 * 1 of the stage flag array 0x8C1A3A48 (base = u32 0x8C1A41F0; bit obj * 2 +
 * base is the "taken/examined" flag).  Using the monitor on it (A while it is
 * inside 10 degrees of the view, in sight, adrenaline paid) sets that found
 * bit, so the spot drops out of the monitor's targets and out of this hint.
 * The examine search (sub_8C054B2C) uses the same list with the flags
 * ignored.
 *
 * Gating: spot_hints != off, the Horror Monitor owned (THE OTHERS index 7,
 * through 0x8C0A9650), the player free (cheats_player_free), not in the
 * first-person / monitor view (player state 7), not while the overlay menu
 * has the pad; the game's own rumble always wins and mutes the hint for
 * HB_MUTE vblanks after it starts.
 *
 * The heartbeat ("subtle"): a soft lub-dub on the heavy (left) motor only;
 * the game's own Jump Pack drives both motors at one level, so the two never
 * feel alike.  Three parts, so that it works as hot/cold even where several
 * spots sit close together (v0.7.8; v0.7.2-v0.7.7 used one linear ramp from
 * 70 to 8 units, which beat at 103-109 bpm all the way through attraction
 * 1's mud cluster without ever saying where a spot was).  d = distance to
 * the nearest unmarked spot; strength is relative to the peak:
 *  - far, 70 -> 36 units (HB_FAR -> HB_WARM), linear: 48 -> 56 bpm, 0.25 ->
 *    0.32, faded in by a smoothstep over 70 -> 61.5 ("something around");
 *  - warm, 36 -> 22 (HB_WARM -> HB_RAMP), linear: 56 -> 68 bpm, 0.32 -> 0.42
 *    (some traps fire from 20-25 units: this is their warning);
 *  - near, 22 -> 8 (HB_RAMP -> HB_NEAR), smoothstep: 68 -> 120 bpm, 0.42 ->
 *    1.0.  d 20: 71 bpm, 0.45; d 13: 105 bpm, 0.83; d 10: 117 bpm, 0.97.
 * Peak = 0.15 + trap_strength / 100 of the motor (0.55 at the default 40; 0
 * = silent).  Each beat is a half-sine of HB_LUB vblanks, then HB_GAP
 * vblanks after its start (15 far, 11 near) a second one of HB_DUB vblanks at
 * 0.6 of it.  Cluster: when 2+ unmarked spots are within HB_CLUSTER (20; it
 * stays on to HB_CLUSTER_OFF, 23), the beat gets a third, softer pulse
 * (lub-dub-dub) HB_TRI vblanks after the dub: "more than one spot here".
 * The pattern is chosen at each lub, never mid-beat.  After any silence (the
 * game's rumble and its mute, not free, a menu) the beat fades back in over
 * HB_RESUME vblanks instead of starting at full. */
#include "hostopt.h"
#include "sh4rt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIST          0x8C1A45BCu   /* u32 -> 0x1C-byte entries */
#define ENTRY_SIZE    0x1Cu
#define STAGE_TABLE   0x8C1A4130u   /* non-zero while a stage is loaded */
#define FLAGS         0x8C1A3A48u   /* stage object flag bits (saved progress struct) */
#define FLAG_BASE     0x8C1A41F0u   /* u32: this stage's first bit */
#define ITEM_COUNTS   0x8C0A9650u   /* u32 per inventory category -> count bytes */
#define MONITOR_CAT   1u            /* THE OTHERS */
#define MONITOR_IDX   7u
#define PLAYER_X      0x8C168208u
#define PLAYER_STATE  0x8C168220u   /* 7 = first-person look / monitor view */
#define TYPE_SKIP     5             /* the game's searches skip this type */

/* heartbeat parameters (see the comment at the top) */
#define HB_FAR    70.f   /* units: nothing beyond */
#define HB_WARM   36.f   /* units: the warm part starts here */
#define HB_RAMP   22.f   /* units: the near ramp starts here */
#define HB_NEAR   8.f    /* units: full tempo and strength */
#define HB_BPM0   48.f   /* at HB_FAR */
#define HB_BPM_W  56.f   /* at HB_WARM */
#define HB_BPM_R  68.f   /* at HB_RAMP */
#define HB_BPM1   120.f  /* at HB_NEAR */
#define HB_AMP0   0.25f  /* strength at HB_FAR, relative to the peak (before the fade) */
#define HB_AMP_W  0.32f  /* at HB_WARM */
#define HB_AMP_R  0.42f  /* at HB_RAMP (1.0 at HB_NEAR) */
#define HB_LUB    6      /* vblanks */
#define HB_DUB    5
#define HB_GAP    15     /* vblanks from the lub's start to the dub's (shrinks to 11 when fast) */
#define HB_DUB_GAIN 0.6f
#define HB_TRI    8      /* cluster: vblanks from the dub's start to the third pulse's */
#define HB_TRI_LEN 4
#define HB_TRI_GAIN 0.45f
#define HB_CLUSTER 20.f  /* units: 2+ unmarked spots this close = cluster pattern */
#define HB_CLUSTER_OFF 23.f
#define HB_PEAK0  0.15f  /* peak of the heavy motor = HB_PEAK0 + HB_PEAK1 * strength (0..1), max 1 */
#define HB_PEAK1  1.0f
#define HB_MUTE   75     /* vblanks of silence after the game's own rumble starts */
#define HB_RESUME 30     /* vblanks to fade back in after a silence (0.5 s) */
#define HB_LEAD   12     /* ... with the first lub this many vblanks in (at ~0.35 of the level) */

typedef struct {
    uint32_t id, obj;
    float x, y, z, d;
    int type, found, taken;
} spot_entry;

static struct {
    float intensity, dist;
    const char *source;
    int spots, left, right;
    int motors_on;
    int since;            /* vblanks since the current beat started */
    int mute;             /* vblanks of silence left */
    unsigned rumble_seen;
    uint64_t vbl;
    int resume;           /* vblanks since the beat came back after a silence */
    int cluster;          /* 2+ spots near (with hysteresis) */
    int tri;              /* the current beat has the cluster's third pulse */
} T = {0.f, -1.f, "off", 0, 0, 0, 0, -HB_LEAD, 0, 0, 0, 0, 0, 0};

static uint32_t trap_rd32(sh4_ctx *c, uint32_t a) { uint32_t v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }
static float trap_rdf(sh4_ctx *c, uint32_t a) { float v; memcpy(&v, c->ram + SH4_RAM_OFF(a), 4); return v; }

static int flag_bit(sh4_ctx *c, int32_t bit) {
    if (bit < 0 || bit >= 0x4000 * 8) return 0;
    return (c->ram[SH4_RAM_OFF(FLAGS + (uint32_t)(bit >> 3))] >> (bit & 7)) & 1;
}

static int monitor_owned(sh4_ctx *c) {
    uint32_t inv = trap_rd32(c, ITEM_COUNTS + 4u * MONITOR_CAT);
    return SH4_IS_RAM(inv) && c->ram[SH4_RAM_OFF(inv + MONITOR_IDX)] != 0;
}

/* the game's list as it stands; returns the number of entries (max cap) */
static int read_list(sh4_ctx *c, spot_entry *e, int cap) {
    uint32_t list = trap_rd32(c, LIST);
    if (!trap_rd32(c, STAGE_TABLE) || !SH4_IS_RAM(list)) return 0;
    int32_t base = (int32_t)trap_rd32(c, FLAG_BASE);
    int n = 0;
    for (uint32_t i = 0; i < 512 && n < cap; i++) {
        uint32_t a = list + i * ENTRY_SIZE;
        if (!SH4_IS_RAM(a) || !SH4_IS_RAM(a + ENTRY_SIZE - 1)) break;
        uint32_t id = trap_rd32(c, a);
        if (id == 0xFFFFFFFFu) break;
        spot_entry *s = &e[n++];
        s->id = id;
        s->obj = trap_rd32(c, a + 4u);
        s->x = trap_rdf(c, a + 8u);
        s->y = trap_rdf(c, a + 12u);
        s->z = trap_rdf(c, a + 16u);
        s->d = trap_rdf(c, a + 0x14u);
        s->type = (int8_t)c->ram[SH4_RAM_OFF(a + 0x18u)];
        int32_t bit = (int32_t)s->obj * 2 + base;
        s->taken = flag_bit(c, bit);
        s->found = flag_bit(c, bit + 1);
    }
    return n;
}

/* a spot where the Horror Monitor can still be used (the monitor's own test) */
static int is_spot(const spot_entry *s) { return s->type != TYPE_SKIP && !s->found; }

static FILE *g_log;
static int g_log_list;
static int g_headless;
static int g_init;

static void init_once(void) {
    if (g_init) return;
    g_init = 1;
    const char *e = getenv("ILLBLEED_SPOT_HINTS_LOG");
    if (!(e && *e)) e = getenv("ILLBLEED_TRAP_RUMBLE_LOG");   /* old name */
    if (e && *e) {
        g_log = fopen(e, "w");
        if (g_log) fprintf(g_log, "# vblank x z state why dist level bpm left right spots entries cluster tri phase\n");
    }
    const char *l = getenv("ILLBLEED_SPOT_HINTS_LIST");
    g_log_list = l && *l && *l != '0';
    /* headless runs log the motor values but never drive a real pad */
    g_headless = sh4rt_headless();
}

static void motors(int left, int right) {
    if (!g_headless && (left || right || T.motors_on)) maple_input_aux_motors(left, right);
    T.motors_on = left || right;
}

static float half_sine(int t, int len) { return t >= 0 && t < len ? sinf(3.14159265f * ((float)t + 0.5f) / (float)len) : 0.f; }
static float trap_clamp01(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }
static float trap_smooth(float v) { v = trap_clamp01(v); return v * v * (3.f - 2.f * v); }

void traprumble_vblank(sh4_ctx *c) {
    init_once();
    T.vbl++;
    T.left = T.right = 0;
    if (g_hostopt.spot_hints == SPOT_OFF || !c || !c->ram) {
        if (T.motors_on) motors(0, 0);
        T.intensity = 0.f;
        T.dist = -1.f;
        T.spots = 0;
        T.source = "off";
        return;
    }
    /* the list pointer is stale (points at garbage) before a stage is up:
     * read it only while the player walks a loaded stage */
    static spot_entry e[512];
    int free_now = trap_rd32(c, STAGE_TABLE) && cheats_player_free(c);
    int n = free_now ? read_list(c, e, 512) : 0;
    float best = -1.f;
    int spots = 0, close_on = 0, close_off = 0;
    for (int i = 0; i < n; i++) {
        if (!is_spot(&e[i])) continue;
        float d = e[i].d;
        if (!(d == d) || d < 0.f || d > 100000.f) continue;
        if (d < HB_FAR) spots++;
        if (d < HB_CLUSTER) close_on++;
        if (d < HB_CLUSTER_OFF) close_off++;
        if (best < 0.f || d < best) best = d;
    }
    T.cluster = T.cluster ? close_off >= 2 : close_on >= 2;
    /* the game's own rumble first: quiet while it runs and for a while after */
    unsigned rs = maple_input_game_rumble_starts();
    if (rs != T.rumble_seen || maple_input_game_rumbling()) {
        T.rumble_seen = rs;
        T.mute = HB_MUTE;
    }
    const char *why = NULL;
    int state = c->ram[SH4_RAM_OFF(PLAYER_STATE)];
    if (!trap_rd32(c, STAGE_TABLE)) why = "no stage";
    else if (!free_now) why = "player not free";
    else if (!monitor_owned(c)) why = "no Horror Monitor yet";
    else if (g_hostopt_capture) why = "menu open";
    else if (state == 7) why = "first-person view";
    else if (T.mute > 0) why = "game rumble";
    else if (best < 0.f) why = "no monitor spot in the list";
    else if (best >= HB_FAR) why = "spots out of range";

    int left = 0, right = 0;   /* the heartbeat uses the heavy (left) motor only */
    float x = 0.f, bpm = 0.f, level = 0.f;
    if (!why) {
        float xf = trap_clamp01((HB_FAR - best) / (HB_FAR - HB_WARM));    /* far */
        float xw = trap_clamp01((HB_WARM - best) / (HB_WARM - HB_RAMP));  /* warm */
        x = trap_smooth((HB_RAMP - best) / (HB_RAMP - HB_NEAR));          /* near ramp */
        float fade = trap_smooth(xf / 0.25f);   /* fade in over the outer quarter of the far part */
        float back = trap_smooth((float)T.resume / (float)HB_RESUME);    /* after a silence */
        float s = (float)g_hostopt.trap_strength / 100.f;
        float peak = s > 0.f ? HB_PEAK0 + HB_PEAK1 * s : 0.f;   /* default 40: 0.55 of the motor; 0 = silent */
        if (peak > 1.f) peak = 1.f;
        level = (HB_AMP0 + (HB_AMP_W - HB_AMP0) * xf + (HB_AMP_R - HB_AMP_W) * xw + (1.f - HB_AMP_R) * x) * fade * back;
        float amp = 65535.f * peak * level;
        bpm = HB_BPM0 + (HB_BPM_W - HB_BPM0) * xf + (HB_BPM_R - HB_BPM_W) * xw + (HB_BPM1 - HB_BPM_R) * x;
        int period = (int)(3600.f / bpm + 0.5f);
        int gap = HB_GAP - (int)(4.f * x + 0.5f);
        if (T.since >= period) T.since = 0;
        if (T.since == 0) T.tri = T.cluster;   /* the pattern is fixed for the whole beat */
        float v = half_sine(T.since, HB_LUB) + HB_DUB_GAIN * half_sine(T.since - gap, HB_DUB);
        if (T.tri) v += HB_TRI_GAIN * half_sine(T.since - gap - HB_TRI, HB_TRI_LEN);
        left = (int)(amp * v + 0.5f);
        T.since++;
        if (T.resume < HB_RESUME) T.resume++;
    } else {
        T.since = -HB_LEAD;  /* when the hint comes back: the first lub HB_LEAD vblanks in, */
        T.resume = 0;        /* fading in over HB_RESUME */
    }
    if (T.mute > 0) T.mute--;
    T.intensity = why ? 0.f : level;
    T.dist = best;
    T.spots = spots;
    T.source = why ? why : "Horror Monitor spot near";
    T.left = left;
    T.right = right;
    if (g_log) {
        fprintf(g_log, "%llu %.2f %.2f %d %s %.2f %.3f %.0f %d %d %d %d %d %d %d\n", (unsigned long long)holly_raise_count(0, 3),
                trap_rdf(c, PLAYER_X), trap_rdf(c, PLAYER_X + 8u), state, why ? why : "beat", best, why ? 0.f : level, bpm, left, right,
                spots, n, T.cluster, why ? 0 : T.tri, why ? -1 : T.since - 1);
        if (g_log_list) {
            static uint64_t sig_prev;
            uint64_t sig = 1469598103934665603ull;
            for (int i = 0; i < n; i++) {
                sig = (sig ^ e[i].id ^ ((uint64_t)e[i].obj << 32)) * 1099511628211ull;
                sig = (sig ^ (uint64_t)(e[i].type & 0xFF) ^ ((uint64_t)e[i].found << 8) ^ ((uint64_t)e[i].taken << 9)) * 1099511628211ull;
            }
            if (sig != sig_prev) {
                sig_prev = sig;
                for (int i = 0; i < n; i++)
                    fprintf(g_log, "#L %llu id=%08X obj=%u type=%d taken=%d found=%d pos=(%.1f %.1f %.1f) d=%.1f\n",
                            (unsigned long long)holly_raise_count(0, 3), e[i].id, e[i].obj, e[i].type, e[i].taken, e[i].found,
                            e[i].x, e[i].y, e[i].z, e[i].d);
            }
        }
    }
    motors(left, right);
}

/* after a state load (savestate.c, before maple_input_state_loaded resyncs
 * the game's rumble): the heartbeat starts over, no mute left over from the
 * old timeline, motors off (maple_input_state_loaded stops them on the pad) */
void traprumble_state_loaded(void) {
    T.since = -HB_LEAD;
    T.mute = 0;
    T.resume = 0;
    T.cluster = T.tri = 0;
    T.rumble_seen = 0;   /* maple_input_state_loaded sets the start count back to 0 */
    T.motors_on = 0;
    T.intensity = 0.f;
    T.left = T.right = 0;
}

void traprumble_get_status(traprumble_status *s) {
    s->intensity = T.intensity;
    s->dist = T.dist;
    s->source = T.source;
    s->spots = T.spots;
    s->left = T.left;
    s->right = T.right;
}
