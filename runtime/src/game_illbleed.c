/* Illbleed's descriptor (gamedesc.h): the menus' wordmark, toggles and area
 * names, the shared screens' strings, its hardware model and the hooks that
 * run its own modules (docs/RUNTIME_SPLIT.md). */
#include "gamedesc.h"
#include "hostopt.h"
#include "bugreport.h"   /* stillbleed_version, STILLBLEED_GITHUB_REPO */
#include "sh4rt.h"       /* maple_cond, holly_raise_count */
#include "kbm.h"
#include "mapzoom.h"
#include "menujump.h"
#include "minigame.h"
#include "titlereset.h"

#include <stdio.h>
#include <string.h>

static const game_desc k_desc = {"STILL", "BLEED", 0xECEAE6u, 0xF26522u, stillbleed_version, 0u, 0u};

/* The current area's stage-table name (cheats_area_name: "HZ00A", "HB01A"
 * ...; findings skill illbleed.md, "Park areas" and "Stage table") as words.
 * Only names the findings tie to a stage are used: the park's areas, and the
 * first attraction (HB, "The Homerun of Death"); the other attractions' own
 * names were never decoded, so they are just "Attraction".  Anything else
 * (menus, the finale's stages, no area) gives "": the list then shows only
 * the time. */
static void area_name(sh4_ctx *c, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    const char *n = cheats_area_name(c);
    if (!n || strlen(n) < 4) return;
    static const char *const park[8] = {"Park",          "Photo studio",     "Drug store",     "Visitor Bank",
                                        "Cinema Zone",   "Michael's Museum", "Emergency Room", "Cemetery"};
    const char *w = NULL;
    if (n[0] == 'H' && n[1] == 'Z' && n[2] == '0' && n[3] >= '0' && n[3] <= '7') w = park[n[3] - '0'];
    else if (n[0] == 'H' && n[1] == 'B') w = "The Homerun of Death";
    else if (n[0] == 'H' && (n[1] == 'C' || n[1] == 'S' || n[1] == 'T' || n[1] == 'K' || n[1] == 'M')) w = "Attraction";
    if (w) snprintf(out, cap, "%s", w);
}

static void freecam_changed(void) {
    if (!g_hostopt.freecam) freecam_reset();
}
static const game_toggle k_toggles[] = {
    {"Right-stick camera", &g_hostopt.freecam, 0, freecam_changed},
    {"First-person free look", &g_hostopt.cam1p_freelook, 0, NULL},
    {"Invert camera left / right", &g_hostopt.cam3p_invert_x, 0, NULL},
    {"Invert camera up / down", &g_hostopt.cam3p_invert_y, 0, NULL},
    {"Invert first-person left / right", &g_hostopt.cam1p_invert_x, 0, NULL},
    /* the game's own first-person up/down is inverted: the row shows what the
     * player gets (Settings > Controls does the same) */
    {"Invert first-person up / down", &g_hostopt.cam1p_invert_y, 1, NULL},
    {"Always run on full tilt", &g_hostopt.run_full_tilt, 0, NULL},
};
static int quick_toggles(const game_toggle **out) {
    *out = k_toggles;
    return (int)(sizeof k_toggles / sizeof k_toggles[0]);
}

/* ---- the strings the shared screens show ---- */
static const game_text k_text = {
    "illbleed",
    "STILLBLEED",
    "STILLBLEED",
    "Illbleed",
    "Quit STILLBLEED?",
    "A PC recompilation of Illbleed (Dreamcast, 2001)",
    "STILLBLEED is an unofficial fan project, provided as is, without warranty of any kind. Use it at your own risk. "
    "It is not affiliated with or endorsed by the rights holders of Illbleed. You need your own copy of the game disc.",
    {"As on the Dreamcast: 4:3, the game's own camera, controls and disc loading times, saving only where the game "
     "lets you, no hints.",
     "Widescreen, sharp HUD, fast loading, save states (F5 / F9), right-stick camera, look directions not inverted, "
     "always run on full tilt, subtle spot hints.",
     NULL},
    {"As on the Dreamcast: 4:3, the game's own camera and controls, saving only where the game lets you.",
     "Widescreen fullscreen, sharp HUD, fast loading, save states (F5 / F9), right-stick camera, non-inverted look, "
     "easier running, subtle spot hints."},
    "Illbleed is very dark and was made for CRT televisions: calibrate once for your screen. Above 1.00 brightens the "
    "dark parts of the picture, below darkens them; white and black stay as they are. 1.00 shows the game's picture "
    "unchanged.",
    "Illbleed's in-game mix goes over full scale, and the Dreamcast clips it hard. The limiter turns those peaks down "
    "smoothly instead (1.4 ms ahead).",
    "How a quick save or load says it worked. Icon: the game's own memory card save icon shows for a moment above the "
    "Horror Monitor, with an orange frame when saved and a purple frame when loaded. Text: a short message there "
    "instead (Quick saved 17:06:22). Off: nothing.",
    "Spot hints and loading times.",
    "T46001N",
    "V1.002",
    STILLBLEED_GITHUB_REPO,
    0,
    0,
};

/* ---- behaviour: the Illbleed modules (cheats.c, freecam.c, traprumble.c,
 * mapzoom.c, menujump.c, minigame.c, titlereset.c, ill_wide.c) read
 * Illbleed's own variables ---- */
/* ill_wide.c: widescreen (Ninja's aspect, the stage draw loop's view-angle cull) */
void ill_wide_vblank(sh4_ctx *c);
int ill_wide_hook(sh4_ctx *c, uint32_t addr);
void ill_wide_state_get(float *applied, int32_t *known, float *written);
void ill_wide_state_loaded(sh4_ctx *c, float applied, int32_t known, float written);
static int hook(sh4_ctx *c, uint32_t addr) {
    if (ill_wide_hook(c, addr)) return 1;
    if (freecam_hook(c, addr)) return 1;
    return cheats_hook(c, addr);
}

static void pad_assists(sh4_ctx *c, int port, void *cond) {
    maple_cond *out = (maple_cond *)cond;
    uint64_t vb = holly_raise_count(0, 3);
    /* the bonus minigame reads only the D-pad: the stick (and WASD) as the
     * D-pad there (minigame_stick_dpad; nothing changed with it off or in any
     * other mode).  Before the recorder, as the heading jump below */
    minigame_dpad_poll(c, port, &out->buttons, out->joyx, out->joyy, vb);
    if (port != 0) return;
    /* L / R in the Items list: the previous / next heading (menu_heading_jump;
     * nothing read or changed with it off).  Before the recorder, so a
     * recording has the Left / Right presses the game got */
    menujump_poll(c, &out->buttons, &out->ltrig, &out->rtrig, out->joyx, out->joyy, vb);
    mapzoom_poll(c, &out->ltrig, &out->rtrig, vb);   /* L / R on the map */
    mappan_poll(c, (uint16_t)~out->buttons, out->joyx, out->joyy, vb);   /* the mouse pans the map; the pad's directions win */
}
/* Settings' Title screen: the soft reset's A+B+X+Y, then Start, in place of
 * the pad while it runs (titlereset.h; nothing at all otherwise) */
static void pad_override(sh4_ctx *c, int port, void *cond) {
    (void)c;
    maple_cond *out = (maple_cond *)cond;
    if (port == 0) titlereset_poll(&out->buttons, &out->ltrig, &out->rtrig, &out->joyx, &out->joyy);
}
static void pad_view(sh4_ctx *c, int port, void *cond) {
    maple_cond *out = (maple_cond *)cond;
    if (port == 0) hostopt_stick_filter(c, &out->joyx, &out->joyy);   /* first-person invert (hostpad.c) */
}

/* After a state load: the jumps, the zoom and a return to the title being
 * pressed belong to the old timeline; then resync the host motors with the
 * loaded game: its rumble pattern player (FUN_8C029636, run each frame;
 * FUN_8C0295DE starts a pattern) keeps {s32 frames left in the current step,
 * s32 step} at the u32 in its literal pool 0x8C029694 and the steps as {u8
 * flags, s8 power, u8 frequency, u8 increment; s32 frames} at the pool word
 * 0x8C0296A0 (the step's vibration first: FUN_8C0295F6 sends table + step * 8
 * through pdVibStart).  Frames left > 0 means the step before the current one
 * is vibrating now; the game sends the next step (or the stop) itself when
 * the count runs out. */
#define VIB_PLAYER_POOL 0x8C029694u
#define VIB_STEPS_POOL  0x8C0296A0u
void maple_input_rumble(int port, int level /*0..7*/, uint32_t ms);   /* maple_internal.h */
static void state_loaded(sh4_ctx *c) {
    menujump_state_loaded();
    mapzoom_state_loaded();
    titlereset_state_loaded();
    if (!c || !c->ram) return;
    uint32_t pl = sh4_read32(c, VIB_PLAYER_POOL), steps = sh4_read32(c, VIB_STEPS_POOL);
    if (!SH4_IS_RAM(pl) || !SH4_IS_RAM(steps)) return;
    int32_t left = (int32_t)sh4_read32(c, pl), step = (int32_t)sh4_read32(c, pl + 4u);
    if (left <= 0 || step < 1 || step > 4096) return;
    uint32_t v = steps + (uint32_t)(step - 1) * 8u;
    if (!SH4_IS_RAM(v + 3u)) return;
    int flags = sh4_read8(c, v), power = (int8_t)sh4_read8(c, v + 1u);
    int level = power < 0 ? -power : power;
    if (level > 7) level = 7;
    if (!level) return;
    uint32_t ms = (flags & 1) ? (uint32_t)(left + 2) * 1000u / 60u : 250u;
    fprintf(stderr, "[maple] state load: the game's rumble resumes (level %d, %d frames left)\n", level, left);
    maple_input_rumble(0, level, ms);
}

static void ill_overlay_vblank(sh4_ctx *c) {
    freecam_vblank(c);
    traprumble_vblank(c);
    titlereset_vblank(c);   /* Settings' Title screen: the reset presses, their outcome */
}

/* Illbleed's in-game map (Y) is drawn in screen space, not through Ninja's
 * projection: its explored-area pieces come out at the same 640x480
 * positions at any aspect, each piece one 1/w off the priority grid
 * (0.223..0.234) beside exact 0.2222 ones, so the 1/w test split them into 3D
 * (stretched by `wide`) and 2D, and at widescreen the pieces slid apart as
 * the map scrolled (v0.7.18 play-test).  The map screen: event lock
 * 0x8C1A41E8 == 3 (also VISITOR STATUS) and 0x8C1A41EC == 6 (5 for the same
 * map opened from VISITOR STATUS > MAP, 4 on VISITOR STATUS, 0 in play;
 * mapzoom.h), read at the render's start (pvr.h "Widescreen",
 * pvr_set_screen_frame).  The state turns to 6 while the world is still
 * fading out (~20 renders); pvr_rlist_build keeps those renders' 3D (they
 * have perspective, the map never does).  The bonus minigame (main game mode
 * 7, program 0; minigame.h) is a 2D game drawn in screen space too: its
 * menu's background (a shaded gradient and rows of birds) has 1/w off the
 * priority grid, so the test called it 3D and stretched it `wide` times
 * (2.67x at 32:9) behind the 4:3 menu panel; the play field itself was 2D.
 * Every strip of its renders is 2D (with the same perspective guard as the
 * map's), so the whole screen keeps its 4:3 shape. */
static uint32_t ill_ram32(const uint8_t *ram, uint32_t a) {
    uint32_t v;
    memcpy(&v, ram + SH4_RAM_OFF(a), 4);
    return v;
}
static int screen_space(const sh4_ctx *c) {
    if (!c || !c->ram) return 0;
    /* 6: Y in play; 5: VISITOR STATUS > MAP (v0.7.22) */
    return mapzoom_is_map(ill_ram32(c->ram, KBM_EVENT_LOCK), ill_ram32(c->ram, KBM_PAUSE_SCREEN)) || minigame_running(c->ram);
}

/* the keyboard: the map (the mouse pans it) and the context binding's fight
 * (kbm_combat_from: the game mode word and the event lock) */
static int kbm_on_map(const uint8_t *ram) { return mapzoom_is_map(ill_ram32(ram, KBM_EVENT_LOCK), ill_ram32(ram, KBM_PAUSE_SCREEN)); }
static int kbm_combat(const uint8_t *ram) { return kbm_combat_from(ill_ram32(ram, KBM_GAME_MODE), ill_ram32(ram, KBM_EVENT_LOCK)); }
static uint32_t kbm_event_lock(const uint8_t *ram) { return ill_ram32(ram, KBM_EVENT_LOCK); }
/* a bug report's "Where:" (bugreport.c; the text as before it moved here) */
static void report_where(sh4_ctx *c, char *out, size_t cap) {
    game_stats s;
    cheats_read(c, &s);
    const char *area = cheats_area_name(c);
    if (area && area[0] && strcmp(area, "-"))
        snprintf(out, cap, "area %.31s (stage 0x%X), position %.1f %.1f %.1f, %s, camera mode %d", area, s.stage_id, s.px,
                 s.py, s.pz, s.in_scene ? "in a scene" : "in play", s.cam_mode);
    else
        snprintf(out, cap, "no stage loaded (title, menus or loading)");
}
static int kbm_title(const uint8_t *ram) {
    uint16_t mode;
    memcpy(&mode, ram + SH4_RAM_OFF(TR_MODE), 2);
    return title_screen_from(mode, ill_ram32(ram, TR_PHASE));
}

const game_desc_ops game_ops_illbleed = {
    .desc = &k_desc,
    .area_name = area_name,
    .quick_toggles = quick_toggles,
    .text = &k_text,
    /* STILLBLEED's released hardware model (golden hashes and states as released), its sound CPU and AICA too */
    .hw = {.released_model = 1, .ta_follows_aspect = 0, .aica_oneshot_clears_kyonb = 0, .aica_released_model = 1},
    .hook = hook,
    .pad_assists = pad_assists,
    .pad_override = pad_override,
    .pad_view = pad_view,
    .state_loaded = state_loaded,
    .safe_point = cheats_safe_point,
    .overlay_vblank = ill_overlay_vblank,
    .screen_space = screen_space,
    .wide_state_get = ill_wide_state_get,
    .wide_state_loaded = ill_wide_state_loaded,
    .wide_vblank = ill_wide_vblank,
    .kbm_on_map = kbm_on_map,
    .kbm_combat = kbm_combat,
    .kbm_event_lock = kbm_event_lock,
    .kbm_title = kbm_title,
    .report_where = report_where,
    .title_reset = 1,   /* titlereset.c: Illbleed's own soft reset */
};
