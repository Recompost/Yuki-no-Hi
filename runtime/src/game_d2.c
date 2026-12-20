/* D2's descriptor (gamedesc.h): the menus' wordmark, toggles, assists and
 * area name, the shared screens' strings, its hardware model, its preset
 * entries and the hooks into d2_game.c / d2_wide.c (docs/RUNTIME_SPLIT.md).
 *
 * The wordmark is "YUKI NO HI" ("snowy day", after the first game's Japanese
 * title): "YUKI" in the accent, a pale ice blue chosen to read on the shared
 * dark panel, the rest in the panel's off-white, tracked in Bahnschrift as
 * STILLBLEED's.  The accent also colours the quick menu's rail, triangle,
 * sliders and switches; the panels keep the shared dark colours. */
#include "game_names_d2.h"   /* written by CMakeLists.txt */
#include "gamedesc.h"
#include "hostopt.h"
#include "bugreport.h"   /* stillbleed_version: the game's version string */
#include "sh4rt.h"       /* hle_disc_number */
#include "d2_wide.h"     /* d2_esc_for_game, d2_movie_playing, the widescreen state */
#include "ui_sound.h"    /* ui_sound_d2_start */
#include "titlereset.h"  /* Settings' Title screen */

#include <stdio.h>

#define D2_ICE    0x9CD6F2u   /* the accent: pale ice blue */
#define D2_ICE_HI 0xD2EEFBu   /* the triangle's lighter half */
static const game_desc k_d2_desc = {D2N_WORDMARK_A, D2N_WORDMARK_B, D2_ICE, 0xECEAE6u, stillbleed_version, D2_ICE, D2_ICE_HI};

/* A quick save's area: the disc in the drive ("Disc 2").  D2 keeps no area
 * or map id the findings name yet (d2.md), so the label stops at the disc;
 * "" when the tray is open or the disc unknown (the list shows the time). */
static void d2_area_name(sh4_ctx *c, char *out, size_t cap) {
    (void)c;
    if (!cap) return;
    out[0] = 0;
    int d = hle_disc_number();
    if (d >= 1 && d <= 4) snprintf(out, cap, "Disc %d", d);
}

/* Settings > Controls' rows of the same options (overlay.cpp d2_controls) */
static const char *const k_d2_movement[] = {"Tank", "Modern"};
static const game_toggle k_d2_toggles[] = {
    {"Right-stick camera", &g_hostopt.freecam, 0, NULL, NULL, 0},
    {"First-person look", &g_hostopt.cam1p_freelook, 0, NULL, NULL, 0},
    {"Movement", &g_hostopt.d2_movement, 0, NULL, k_d2_movement, 2},
};
static int d2_quick_toggles(const game_toggle **out) {
    *out = k_d2_toggles;
    return (int)(sizeof k_d2_toggles / sizeof k_d2_toggles[0]);
}

/* The assists (Settings' Assists page and the quick menu's column draw this
 * table; d2_game.c acts on the options) */
static const game_assist k_d2_assists[] = {
    {"No random encounters", "cheat_no_encounters",
     "On: walking outdoors no longer starts random fights with the creatures. Fights the story sets up still happen, so "
     "the plot goes on as usual. Side effect: fewer fights give less experience, so Laura levels up more slowly.",
     "On: no random fights. Story fights stay.", &g_hostopt.cheat_no_encounters, 0},
    {"Invincibility", "cheat_invincible",
     "On: the creatures' hits take no life from Laura: they still land, but her life stays where it is.",
     "On: hits take no life.", &g_hostopt.cheat_invincible, 0},
    {"One-hit kills", "cheat_one_hit_kill",
     "On: in a random encounter, any hit Laura lands takes all of a creature's life, so one shot kills it. In the "
     "story's fights (the bosses among them, and a fight loaded from a save state) each hit takes the creature down "
     "one stage, a fifth to a third of its life, so a boss still goes through every stage and dies after about six "
     "hits. Hits the game does not count (a creature already dying, a miss) still do nothing. Damage to Laura is "
     "unchanged.",
     "On: one hit kills a creature (bosses: one stage a hit).", &g_hostopt.cheat_one_hit_kill, 0},
    {"Infinite ammo", "cheat_infinite_ammo",
     "On: Laura never runs out of ammo. Guns still reload: the magazine empties as usual, but reloading uses up none "
     "of the spare ammo, and a weapon found with none left can be reloaded too. It gives no weapon Laura has not found, and turned off again the "
     "counts are what they were.",
     "On: ammo never runs out. Guns still reload.", &g_hostopt.cheat_infinite_ammo, 0},
};
static int d2_assists(const game_assist **out) {
    *out = k_d2_assists;
    return (int)(sizeof k_d2_assists / sizeof k_d2_assists[0]);
}

/* ---- the strings the shared screens show ---- */
static const game_text k_d2_text = {
    "d2",
    D2N_NAME,   /* every name here comes from config/d2/package.json (game_names_d2.h) */
    NULL,   /* the window: "<name> <version>" */
    "D2",
    "Quit " D2N_NAME "?",
    "A PC recompilation of D2 (Dreamcast, 2000)",
    D2N_NAME " is an unofficial fan project, provided as is, without warranty of any kind. Use it at your own risk. "
    "It is not affiliated with or endorsed by the rights holders of D2. You need your own copy of the game discs.",
    /* D2's presets have no spot hints or running rule (Illbleed's), and Y toggles the first-person look */
    {"As on the Dreamcast: 4:3, the game's own camera, controls and disc loading times, saving only where the game "
     "lets you.",
     "Widescreen, sharp HUD, fast loading, save states (F5 / F9), right-stick camera and first-person look, Y (or RB) "
     "toggles the first-person view, LB opens the map.",
     NULL},
    {"As on the Dreamcast: 4:3, the game's own camera and controls, saving only where the game lets you.",
     "Widescreen fullscreen, sharp HUD, fast loading, save states (F5 / F9), right-stick camera and first-person "
     "look, Y toggles the first-person view."},
    "Calibrate once for your screen. Above 1.00 brightens the dark parts of the picture, below darkens them; white "
    "and black stay as they are. 1.00 shows the game's picture unchanged.",
    "Where the game's mix goes over full scale, the Dreamcast clips it hard. The limiter turns those peaks down "
    "smoothly instead (1.4 ms ahead).",
    "How a quick save or load says it worked. Icon: the game's own memory card save icon shows for a moment at the "
    "top of the picture, with an orange frame when saved and a purple frame when loaded. Text: a short message "
    "there instead (Quick saved 17:06:22). Off: nothing.",
    "Movies, cutscenes and loading times.",   /* its Gameplay page has no spot hints */
    "MK-51036",
    "V1.000",
    D2N_REPO,   /* the issue form */
    1,      /* the window's icon: D2's VMU save icon, read from the boot file */
    1,
    D2N_STUB_EXE,
    D2N_SETUP_EXE,
    D2N_DATA_NAME,
    D2N_REPO,   /* the in-game updater's */
    /* the brightness calibration screen: plain, no CRTs, no game name (the owner's wording) */
    "Adjust the brightness until the middle symbol is barely visible and the right one cannot be seen.",
    "These options alter the game's original gameplay and balance.",   /* the assists notice */
    D2N_ZIP_PREFIX,
    D2N_DIR,
    D2N_INI_NAME,
    D2N_PIPELINES_NAME,
    D2N_STATE_EXT,
    D2N_DIR,   /* %LOCALAPPDATA%\<it>: setup's cache folder too, whose clean-up knows only setup's own files */
};

/* ---- behaviour: d2_game.c and d2_wide.c ---- */
int d2_hook(sh4_ctx *c, uint32_t addr);
int d2_hook_exit(sh4_ctx *c, uint32_t addr);
void d2_input(sh4_ctx *c, maple_cond *out);   /* the movie skip, the first-person look, movement */
void d2_input_state_loaded(void);
int d2_host_at_rest(sh4_ctx *c);   /* d2_game.c: the assists' host state as a load leaves it */
void d2_title_words(sh4_ctx *c, uint32_t *mode, uint32_t *phase);   /* d2_game.c: Title screen's view of D2 */
int d2_pad_lb_game(void);   /* d2_game.c: LB is the map (lb_map) */
int d2_pad_shoulder(int xb);   /* d2_game.c: LB / RB in a fight and in the lists (bumper_steps) */
static void d2_pad_assists(sh4_ctx *c, int port, void *cond) {
    if (port == 0) d2_input(c, (maple_cond *)cond);
}
static void d2_state_loaded(sh4_ctx *c) {
    (void)c;
    d2_input_state_loaded();   /* a first-person look latched */
    titlereset_state_loaded();   /* a return to the title under way */
}
/* Settings' Title screen: the soft reset's A+B+X+Y, then Start, in place of the pad while it runs */
static void d2_pad_override(sh4_ctx *c, int port, void *cond) {
    (void)c;
    maple_cond *out = (maple_cond *)cond;
    if (port == 0) titlereset_poll(&out->buttons, &out->ltrig, &out->rtrig, &out->joyx, &out->joyy);
}
static void d2_overlay_vblank(sh4_ctx *c) { titlereset_vblank(c); }
static int d2_screen_space(const sh4_ctx *c) {
    (void)c;
    return d2_movie_playing();   /* its Sofdec movies (d2_wide.h) */
}

/* the Enhanced preset's D2 entries (settings.c hostopt_preset_*) */
static const game_preset k_d2_presets[] = {
    {"first_person_toggle", 1},   /* Y toggles the first-person look */
    {"movement", 1},              /* modern (camera-relative) movement on foot outdoors */
    {"map_lb", DCB_LTRIG},        /* LB's remapping as Original's (lb_map takes LB; Y until 0.5.6) */
    {"map_rb", DCB_Y},            /* RB is a first-person look button (Y); LB was until 0.5.6 */
    {"lb_map", 1},                /* LB opens the map on foot (riding the snowmobile it is L: 0.6.1) */
    {"bumper_steps", 1},          /* LB / RB: the next target left / right in a fight, a step in the item and weapon lists */
    {"map_item_opens_map", 1},    /* the MAP from the quick item list opens the status screen's map */
    {"outdoor_camera", 1},        /* the follow camera instead of the game's set area views outdoors */
    {"snow_steps", 1, 1, 0},      /* a light pulse for each footstep in the snow (as spot hints in STILLBLEED);
                                   * on by default since 0.5.7, Original still off */
    {"combat_aiming", 1},         /* the stick moves a fight's sight at a speed and it stays (0.6.3) */
    {"smooth_slowdowns", 1},      /* a frame about to miss its vblank lightened (framepace.h; 0.6.0) */
    {"movie_skip", 1, 1, 0},      /* held Start / Esc skips a movie; Original off as on the Dreamcast (0.6.1;
                                   * on in both before, the option's default, kept for a Custom ini without it) */
    {"cutscene_fast_forward", 1, 1, 0},   /* the cutscene fast-forward (its scene sound 2x): the same */
};
/* Old preset values in an ini saved as Enhanced (a player who picked another
 * value was saved as Custom: hostopt_save writes the label
 * hostopt_preset_touch gives, and a stored Enhanced whose values do not all
 * hold loads as Custom), so they take the new ones and the ini stays
 * Enhanced.  Likewise Original's movie skip and cutscene fast-forward, on
 * until 0.6.1 (the options' default; Original is off now, as the Dreamcast
 * was): an ini saved as Original with them on takes off and stays Original.
 * (Modern turning's Quick, Enhanced's from 0.4.2 to 0.5.3, needs
 * nothing now: the option itself is gone since 0.6.1, its ini line ignored.)
 * The shoulder buttons (0.5.7): Enhanced had LB as Y (map_lb)
 * and RB as R (the default) until 0.5.6; it is now LB the map (lb_map) and RB
 * as Y, so an Enhanced ini's map_lb = Y and map_rb = R are those old preset
 * values and take the new ones (lb_map, missing from such an ini, is
 * Enhanced's by the preset). */
static int d2_ini_migrate(int file_preset, const int *field, int value) {
    if (file_preset == PRESET_ORIGINAL && value == 1 && (field == &g_hostopt.movie_skip || field == &g_hostopt.cutscene_ff)) {
        fprintf(stderr, "[settings] Original: %s on in the ini is the old preset value: off\n",
                field == &g_hostopt.movie_skip ? "movie_skip" : "cutscene_fast_forward");
        return 1;
    }
    if (file_preset == PRESET_ENHANCED && field == &g_hostopt.map[XB_LB] && value == DCB_Y) {
        fprintf(stderr, "[settings] Enhanced: LB as Y in the ini is the old preset value: LB opens the map, RB is Y\n");
        return 1;
    }
    if (file_preset == PRESET_ENHANCED && field == &g_hostopt.map[XB_RB] && value == DCB_RTRIG) return 1;
    /* A Custom ini with lb_map on and LB as Y (0.5.6's Enhanced layout kept
     * through a Custom save): with lb_map on LB was the map and never its
     * remapping (riding the snowmobile it is since 0.6.1), so that Y was lost.  It takes 0.5.7's layout: LB as L, RB as
     * Y (the first-person look).  Custom applies no preset, so every value
     * here is the default or the file's: map_lb = Y seen with lb_map already
     * on, or lb_map = 1 seen with map_lb already Y (the order hostopt_save
     * writes: map_lb, map_rb, ..., lb_map), is that pair in the file.
     * RB takes the look only while it holds R, its old default (map_rb absent,
     * not read yet, or R in the file): an RB the player mapped to anything
     * else stays theirs (code review D2-2 N9). */
    if (file_preset == PRESET_CUSTOM &&
        ((field == &g_hostopt.map[XB_LB] && value == DCB_Y && g_hostopt.lb_map) ||
         (field == &g_hostopt.lb_map && value && g_hostopt.map[XB_LB] == DCB_Y))) {
        const int rb = g_hostopt.map[XB_RB] == DCB_RTRIG;
        fprintf(stderr, "[settings] Custom: LB as Y with LB opening the map in the ini (0.5.6's layout): LB as L%s\n",
                rb ? ", RB is Y" : "; RB keeps its own mapping");
        g_hostopt.map[XB_LB] = DCB_LTRIG;
        if (rb) g_hostopt.map[XB_RB] = DCB_Y;
        return field == &g_hostopt.map[XB_LB];   /* lb_map itself is still the file's */
    }
    /* map_rb = R after that migration in the file (a hand-edited order: lb_map,
     * map_lb, then map_rb): R is the old default, so RB keeps the look.  RB
     * holds Y here only from the migration above (R is its default; a file's
     * own Y for RB read earlier with LB as Y would also have migrated) */
    if (file_preset == PRESET_CUSTOM && field == &g_hostopt.map[XB_RB] && value == DCB_RTRIG && g_hostopt.lb_map &&
        g_hostopt.map[XB_LB] == DCB_LTRIG && g_hostopt.map[XB_RB] == DCB_Y)
        return 1;
    return 0;
}

/* the shared options D2 never reads (settings.c leaves them out of D2's ini,
 * presets and bug reports): STILLBLEED's spot hints (and their old name
 * trap_rumble), full-tilt running, item list and map shortcuts, the bonus
 * minigame's stick and its assists (cheats.c, traprumble.c, menujump.c,
 * mapzoom.c, minigame.c: all run from game_illbleed.c's hooks only) */
static const char *const k_d2_unused[] = {
    "spot_hints", "trap_strength", "run_full_tilt", "menu_heading_jump", "map_zoom", "minigame_stick_dpad",
    "cheat_pulse", "cheat_pulse_cap", "cheat_monitor", "cheat_adrenaline", "cheat_no_bleed", "cheat_money",
    NULL,
};

extern const kbm_game d2_kbm;   /* d2_keys.c: the keyboard and mouse layout */

const game_desc_ops game_ops_d2 = {
    .desc = &k_d2_desc,
    .area_name = d2_area_name,
    .quick_toggles = d2_quick_toggles,
    .esc_for_game = d2_esc_for_game,
    .assists = d2_assists,
    .text = &k_d2_text,
    /* the console's model (its sound CPU and AICA too); its TA stream follows the aspect; one-shots clear KYONB at their end */
    .hw = {.released_model = 0, .ta_follows_aspect = 1, .aica_oneshot_clears_kyonb = 1, .aica_released_model = 0},
    .hook = d2_hook,
    .hook_exit = d2_hook_exit,
    .pad_assists = d2_pad_assists,
    .state_loaded = d2_state_loaded,
    .host_at_rest = d2_host_at_rest,
    .screen_space = d2_screen_space,
    .wide_state_get = d2_wide_state_get,
    .wide_state_loaded = d2_wide_state_loaded,
    .render_zoom = d2_wide_render_zoom,
    .pillar = d2_wide_pillar,
    .ui_sound_start = ui_sound_d2_start,
    .presets = k_d2_presets,
    .npresets = (int)(sizeof k_d2_presets / sizeof k_d2_presets[0]),
    .ini_migrate = d2_ini_migrate,
    .title_reset = 1,   /* titlereset.c through d2_title_words: D2's own soft reset */
    .title_words = d2_title_words,
    .pad_override = d2_pad_override,
    .overlay_vblank = d2_overlay_vblank,
    .pad_lb_game = d2_pad_lb_game,
    .pad_shoulder = d2_pad_shoulder,
    .cutscene_ff = 1,   /* d2_game.c's cutscene fast-forward: Settings > Audio "Sound while fast-forwarding" */
    .unused_options = k_d2_unused,
    .kbm = &d2_kbm,
};
