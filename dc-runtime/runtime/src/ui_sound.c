/* Menu sounds (ui_sound.h): requests, the built-in set, the mixer.
 *
 * Threads: ui_sound() (any thread, usually the emulation thread's overlay)
 * only sets a bit in a pending mask; the audio thread takes the mask in
 * ui_sound_output and starts the voices.  When several requests arrive
 * within one output period, one sound plays: the most important (DENY,
 * BACK, SAVED, SELECT, MOVE, TICK), so a click that both moves the selection
 * and acts on a row is one sound, not two.  A repeated MOVE or TICK cuts the
 * previous one short (with a 3 ms fade) so holding a direction never piles
 * sounds up.
 *
 * Level: the sound's own gain, then UIS_LEVEL (6 dB down: "a little below
 * the game"), then the master volume (g_audio_volume_q15, the same factor
 * audio_out_push applies to the game).  Added to the game's frames and
 * saturated at 16 bits.
 *
 * The built-in set (no asset files): short, soft and low, for a dark game.
 * Generated once, deterministic (no random numbers beyond a fixed-seed
 * noise generator).  Plain C, no platform calls. */
#include "ui_sound.h"
#include "hostopt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define UIS_LEVEL 16384      /* q15: -6 dB below the sound's own level */
#define UIS_VOICES 4
#define UIS_CUT 132u         /* 3 ms fade when a voice is cut short */

typedef struct {
    int16_t *pcm;
    uint32_t n;
    int gain_q15;
    int game;                /* installed by ui_sound_set */
} uis_clip;

static uis_clip *volatile g_uis_clip[UI_SND_COUNT];   /* the installed ones (NULL: built-in) */
static uis_clip g_uis_builtin[UI_SND_COUNT];
static volatile int g_uis_builtin_state;               /* 0 not made, 1 being made, 2 ready */
static volatile unsigned g_uis_pending;                /* bit per id */

typedef struct {
    const uis_clip *c;
    uint32_t pos;
    uint32_t cut;            /* frames of fade left once cut short (0: plays to the end) */
    int id;
    uint32_t age;
} uis_voice;
static uis_voice g_uis_v[UIS_VOICES];    /* the audio thread's */
static uint32_t g_uis_age;

/* ---------------------------------------------------------------- built-in */

static double uis_env(double t, double attack, double decay) {
    if (t < 0.0) return 0.0;
    double a = attack > 0.0 ? 1.0 - exp(-t / attack) : 1.0;
    return a * exp(-t / decay);
}
/* a bell-ish tone at f0: inharmonic partials, each its own decay */
static double uis_bell(double t, double f0, double decay) {
    static const double ratio[4] = {1.0, 2.0, 2.76, 5.40}, amp[4] = {1.0, 0.30, 0.22, 0.08}, dk[4] = {1.0, 0.55, 0.32, 0.12};
    double s = 0.0;
    for (int k = 0; k < 4; k++) s += amp[k] * sin(2.0 * M_PI * f0 * ratio[k] * t) * uis_env(t, 0.002, decay * dk[k]);
    return s;
}

static void uis_make(int id, uis_clip *c) {
    static const double len_s[UI_SND_COUNT] = {0.12, 0.62, 0.30, 0.035, 0.80, 0.26};
    static const double peak[UI_SND_COUNT] = {0.42, 0.46, 0.40, 0.22, 0.44, 0.40};
    uint32_t n = (uint32_t)(len_s[id] * UI_SND_RATE);
    double *buf = (double *)calloc(n, sizeof *buf);
    c->pcm = (int16_t *)calloc(n, sizeof *c->pcm);
    if (!buf || !c->pcm) {
        free(buf);
        free(c->pcm);
        c->pcm = NULL;
        c->n = 0;
        return;
    }
    uint32_t noise = 0x1234567u;
    double ph = 0.0, lp = 0.0;
    for (uint32_t i = 0; i < n; i++) {
        double t = (double)i / UI_SND_RATE, s = 0.0;
        switch (id) {
        case UI_SND_MOVE: {   /* a muted knock: a low tone dropping a little, a short overtone */
            double f = 520.0 * (1.0 + 0.30 * exp(-t / 0.004));
            ph += 2.0 * M_PI * f / UI_SND_RATE;
            s = (0.85 * sin(ph) + 0.25 * sin(2.76 * ph) * exp(-t / 0.008)) * uis_env(t, 0.0006, 0.026);
            break;
        }
        case UI_SND_TICK: {   /* a tiny click: a high blip and a breath of filtered noise */
            noise = noise * 1103515245u + 12345u;
            double w = (double)(int32_t)(noise >> 1 & 0x7FFFFFFF) / 1073741824.0 - 1.0;
            lp += 0.35 * (w - lp);
            s = (0.8 * sin(2.0 * M_PI * 1900.0 * t) + 0.5 * lp) * uis_env(t, 0.0003, 0.005);
            break;
        }
        case UI_SND_SELECT:   /* a low bell (D4) with its fifth just after */
            s = uis_bell(t, 293.66, 0.30) + 0.55 * uis_bell(t - 0.055, 440.0, 0.26);
            break;
        case UI_SND_BACK:     /* down a fourth (G4 to D4), soft */
            s = 0.8 * sin(2.0 * M_PI * 392.0 * t) * uis_env(t, 0.002, 0.045) +
                (t >= 0.07 ? sin(2.0 * M_PI * 293.66 * (t - 0.07)) * uis_env(t - 0.07, 0.003, 0.07) : 0.0);
            break;
        case UI_SND_SAVED:    /* a minor triad rising (D4 F4 A4), bells */
            s = uis_bell(t, 293.66, 0.32) + 0.8 * uis_bell(t - 0.09, 349.23, 0.32) + 0.7 * uis_bell(t - 0.18, 440.0, 0.36);
            break;
        case UI_SND_DENY: {   /* two low dull pulses of a semitone cluster (D3 + D#3) */
            double p = 0.0;
            for (int k = 0; k < 2; k++) {
                double tk = t - 0.12 * k;
                if (tk < 0.0) continue;
                double e = uis_env(tk, 0.003, 0.035);
                for (int h = 1; h <= 3; h += 2)
                    p += e / h * (sin(2.0 * M_PI * 146.83 * h * tk) + sin(2.0 * M_PI * 155.56 * h * tk));
            }
            s = p;
            break;
        }
        }
        buf[i] = s;
    }
    double mx = 0.0;
    for (uint32_t i = 0; i < n; i++) mx = fabs(buf[i]) > mx ? fabs(buf[i]) : mx;
    double k = mx > 0.0 ? peak[id] * 32767.0 / mx : 0.0;
    uint32_t fade = UI_SND_RATE / 200;   /* 5 ms to zero at the end */
    for (uint32_t i = 0; i < n; i++) {
        double g = i + fade >= n ? (double)(n - 1 - i) / (double)fade : 1.0;
        double v = buf[i] * k * g;
        c->pcm[i] = (int16_t)lrint(v < -32768.0 ? -32768.0 : v > 32767.0 ? 32767.0 : v);
    }
    free(buf);
    c->n = n;
    c->gain_q15 = 32768;
    c->game = 0;
}

static void uis_builtin_ready(void) {
    if (__atomic_load_n(&g_uis_builtin_state, __ATOMIC_ACQUIRE) == 2) return;
    int expect = 0;
    if (__atomic_compare_exchange_n(&g_uis_builtin_state, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < UI_SND_COUNT; i++) uis_make(i, &g_uis_builtin[i]);
        __atomic_store_n(&g_uis_builtin_state, 2, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&g_uis_builtin_state, __ATOMIC_ACQUIRE) != 2) { /* another thread is making them (~1 ms) */ }
}

static const uis_clip *uis_clip_of(int id) {
    const uis_clip *c = __atomic_load_n(&g_uis_clip[id], __ATOMIC_ACQUIRE);
    if (c && c->n) return c;
    uis_builtin_ready();
    return &g_uis_builtin[id];
}

/* ---------------------------------------------------------------- the API */

/* ILLBLEED_UI_SOUND_LOG=1: each request and each sound started, on stderr */
static const char *const k_uis_names[UI_SND_COUNT] = {"move", "select", "back", "tick", "saved", "deny"};
static int uis_log(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("ILLBLEED_UI_SOUND_LOG");
        on = e && *e && *e != '0';
    }
    return on;
}

/* a menu is open and has the focus (the overlay says so every vblank):
 * outside one, ui_sound() is ignored, whoever calls it (F5 / F9, toasts,
 * the VMU indicators are in-game and silent) */
static volatile int g_uis_menu;
void ui_sound_menu(int open_and_focused) { g_uis_menu = open_and_focused != 0; }
int ui_sound_menu_open(void) { return g_uis_menu; }

void ui_sound(int id) {
    if (id < 0 || id >= UI_SND_COUNT || !g_hostopt.menu_sounds || !g_uis_menu) return;
    __atomic_fetch_or(&g_uis_pending, 1u << id, __ATOMIC_RELEASE);
    if (uis_log()) fprintf(stderr, "[ui_sound] request %s\n", k_uis_names[id]);
}

/* installed clips are never freed: a voice may still be reading an older
 * one (a handful of small clips per run) */
int ui_sound_set(int id, const int16_t *pcm, uint32_t n, int gain_q15) {
    if (id < 0 || id >= UI_SND_COUNT || !pcm || !n) return -1;
    uis_clip *c = (uis_clip *)calloc(1, sizeof *c);
    if (!c) return -1;
    c->pcm = (int16_t *)malloc(n * sizeof *pcm);
    if (!c->pcm) { free(c); return -1; }
    memcpy(c->pcm, pcm, n * sizeof *pcm);
    c->n = n;
    c->gain_q15 = gain_q15;
    c->game = 1;
    __atomic_store_n(&g_uis_clip[id], c, __ATOMIC_RELEASE);
    return 0;
}

void ui_sound_set_builtin(int id) {
    if (id >= 0 && id < UI_SND_COUNT) __atomic_store_n(&g_uis_clip[id], (uis_clip *)NULL, __ATOMIC_RELEASE);
}

const char *ui_sound_source(int id) {
    if (id < 0 || id >= UI_SND_COUNT) return "";
    const uis_clip *c = __atomic_load_n(&g_uis_clip[id], __ATOMIC_ACQUIRE);
    return c && c->game ? "game" : "built-in";
}

static int uis_gain(const uis_clip *c, int vol_q15) {
    return (int)(((int64_t)c->gain_q15 * UIS_LEVEL >> 15) * vol_q15 >> 15);
}

uint32_t ui_sound_render(int id, int16_t *out, uint32_t cap) {
    if (id < 0 || id >= UI_SND_COUNT || !out) return 0;
    const uis_clip *c = uis_clip_of(id);
    int g = uis_gain(c, 32768);
    uint32_t n = c->n < cap ? c->n : cap;
    for (uint32_t i = 0; i < n; i++) {
        int32_t v = (int32_t)((int64_t)c->pcm[i] * g >> 15);
        out[i] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
    }
    return n;
}

int ui_sound_busy(void) {
    if (__atomic_load_n(&g_uis_pending, __ATOMIC_ACQUIRE)) return 1;
    for (int i = 0; i < UIS_VOICES; i++)
        if (g_uis_v[i].c) return 1;
    return 0;
}

void ui_sound_reset(void) {
    __atomic_store_n(&g_uis_pending, 0u, __ATOMIC_RELEASE);
    memset(g_uis_v, 0, sizeof g_uis_v);
}

/* ---------------------------------------------------------------- mixing */

static void uis_start(int id) {
    const uis_clip *c = uis_clip_of(id);
    if (!c->n) return;
    if (id == UI_SND_MOVE || id == UI_SND_TICK)   /* a repeat cuts the last one short */
        for (int i = 0; i < UIS_VOICES; i++)
            if (g_uis_v[i].c && g_uis_v[i].id == id && !g_uis_v[i].cut) g_uis_v[i].cut = UIS_CUT;
    int slot = -1;
    for (int i = 0; i < UIS_VOICES && slot < 0; i++)
        if (!g_uis_v[i].c) slot = i;
    if (slot < 0) {   /* all busy: the oldest goes */
        slot = 0;
        for (int i = 1; i < UIS_VOICES; i++)
            if (g_uis_v[i].age < g_uis_v[slot].age) slot = i;
    }
    g_uis_v[slot].c = c;
    g_uis_v[slot].pos = 0;
    g_uis_v[slot].cut = 0;
    g_uis_v[slot].id = id;
    g_uis_v[slot].age = ++g_uis_age;
    if (uis_log()) fprintf(stderr, "[ui_sound] start %s (%u frames, %s)\n", k_uis_names[id], c->n, c->game ? "game" : "built-in");
}

static void uis_take_requests(void) {
    unsigned m = __atomic_exchange_n(&g_uis_pending, 0u, __ATOMIC_ACQUIRE);
    if (!m) return;
    static const int order[UI_SND_COUNT] = {UI_SND_DENY, UI_SND_BACK, UI_SND_SAVED, UI_SND_SELECT, UI_SND_MOVE, UI_SND_TICK};
    for (int k = 0; k < UI_SND_COUNT; k++)
        if (m & (1u << order[k])) {
            uis_start(order[k]);
            return;
        }
}

static inline int16_t uis_sat(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

/* adds the voices into frames[from..to) */
static void uis_mix(uint32_t *frames, uint32_t from, uint32_t to, int vol) {
    for (int k = 0; k < UIS_VOICES; k++) {
        uis_voice *v = &g_uis_v[k];
        if (!v->c) continue;
        int g = uis_gain(v->c, vol);
        for (uint32_t i = from; i < to && v->c; i++) {
            int32_t s = (int32_t)((int64_t)v->c->pcm[v->pos] * g >> 15);
            if (v->cut) {
                s = (int32_t)((int64_t)s * (int32_t)v->cut / (int32_t)UIS_CUT);
                if (--v->cut == 0) v->c = NULL;
            }
            uint32_t f = frames[i];
            int16_t l = (int16_t)(f & 0xFFFFu), r = (int16_t)(f >> 16);
            frames[i] = (uint16_t)uis_sat(l + s) | (uint32_t)(uint16_t)uis_sat(r + s) << 16;
            if (v->c && ++v->pos >= v->c->n) v->c = NULL;
        }
    }
}

uint32_t ui_sound_output(uint32_t *frames, uint32_t n, uint32_t avail, uint32_t pad, int dry) {
    if (!g_hostopt.menu_sounds) {   /* switched off: nothing pending, nothing playing */
        if (g_uis_pending) ui_sound_reset();
        for (int i = 0; i < UIS_VOICES; i++) g_uis_v[i].c = NULL;
        return n;
    }
    uis_take_requests();
    int any = 0;
    for (int i = 0; i < UIS_VOICES; i++) any |= g_uis_v[i].c != NULL;
    if (!any) return n;
    int vol = g_audio_volume_q15;
    uis_mix(frames, 0, n, vol);
    /* the game's queue is dry (paused): keep about UI_SND_LEAD frames queued
     * with the sound on silence, so it plays now and to its end */
    if (dry && n < avail) {
        any = 0;
        for (int i = 0; i < UIS_VOICES; i++) any |= g_uis_v[i].c != NULL;
        uint32_t have = pad + n;
        if (any && have < UI_SND_LEAD) {
            uint32_t add = UI_SND_LEAD - have;
            if (add > avail - n) add = avail - n;
            memset(frames + n, 0, add * sizeof *frames);
            uis_mix(frames, n, n + add, vol);
            n += add;
        }
    }
    return n;
}
