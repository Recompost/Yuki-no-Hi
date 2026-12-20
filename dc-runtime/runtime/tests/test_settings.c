/* Settings presets and illbleed.ini (settings.c): Original / Enhanced /
 * Custom, the migration of an ini written before presets existed, the
 * first-launch state, the trap_rumble -> spot_hints alias and save/reload;
 * the display gamma's curve (hostopt_gamma_lut) and the gamma and
 * stick_camera_sensitivity keys (freecam_speed read as the old name).
 * Uses scratch ini files in the working directory. */
#include "gamedesc.h"
#include "game.h"   /* g_sh4rt_game: D2's preset values */
#include "hostopt.h"
#include "rendersel.h"
#include "pvr.h"    /* pvr_wide_factor: what "apply all" set */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)
#define CHECK_EQ(a, b) do { \
    long long a_ = (long long)(a), b_ = (long long)(b); \
    if (a_ == b_) g_pass++; \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } \
} while (0)

static void env(const char *k, const char *v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1);
    else unsetenv(k);
#endif
}

static const char *INI = "test_settings.ini";

static void write_ini(const char *text) {
    FILE *f = fopen(INI, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", INI); exit(2); }
    fputs(text, f);
    fclose(f);
}

static void load_ini(const char *text) {
    if (text) write_ini(text);
    else remove(INI);
    env("ILLBLEED_INI", INI);
    hostopt_reload();
}

static int file_has(const char *needle) {
    FILE *f = fopen(INI, "r");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof line, f))
        if (strstr(line, needle)) found = 1;
    fclose(f);
    return found;
}

/* the ini without the line of one key */
static void drop_key(const char *key) {
    static char buf[1 << 16];
    size_t n = 0, kl = strlen(key);
    char line[512];
    FILE *f = fopen(INI, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, key, kl) && (line[kl] == ' ' || line[kl] == '=')) continue;
        size_t l = strlen(line);
        if (n + l < sizeof buf) { memcpy(buf + n, line, l); n += l; }
    }
    fclose(f);
    buf[n] = 0;
    write_ini(buf);
}

/* the user's ini style: written by v0.5/v0.6 (no preset key), cheats and the free camera on */
static const char *OLD_INI =
    "# illbleed-recomp settings (written by the overlay menu, F1).\n"
    "aspect = 16:9\nscale = 3\ntexture_filter = game\noit = 1\nmodvol = 1\nperf = 0\npriority = high\n"
    "volume = 80\naudio_limiter = 0\ndsp = 1\nrumble = 100\ntrap_rumble = 1\ntrap_strength = 40\n"
    "map_a = A\nmap_b = B\nrun_full_tilt = 1\ncheat_invincible = 1\ncheat_pulse = 1\ncheat_pulse_cap = 40\n"
    "cheat_monitor = 1\ncheat_adrenaline = 1\nfreecam = 1\nfreecam_mode = return\nfreecam_speed = 100\n"
    "freecam_follow_delay = 0\ncam3p_invert_x = 0\ncam3p_invert_y = 0\ncam1p_invert_x = 0\ncam1p_invert_y = 0\n";

int main(void) {
    static const char *const clear[] = {"ILLBLEED_PRESET", "ILLBLEED_ASPECT", "ILLBLEED_SCALE", "ILLBLEED_FREECAM",
                                        "ILLBLEED_TRAP_RUMBLE", "ILLBLEED_SPOT_HINTS", "ILLBLEED_RUN_FULL_TILT",
                                        "ILLBLEED_CAM1P_INVERT_Y", "ILLBLEED_FREECAM_FOLLOW_DELAY", "ILLBLEED_VOLUME",
                                        "ILLBLEED_FAST_LOADING", "ILLBLEED_HUD_FILTER", "ILLBLEED_DEVELOPER_MENU",
                                        "ILLBLEED_QUICK_SAVES", "ILLBLEED_CHEAT_MONEY", "ILLBLEED_MENU_SOUNDS"};
    for (size_t i = 0; i < sizeof clear / sizeof clear[0]; i++) env(clear[i], NULL);
    hostopt *o = &g_hostopt;

    /* one-hit kills: which HP readings start a life to arm (cheats.c) */
    CHECK(cheats_enemy_new_life(-1, 30, 30));   /* first seen */
    CHECK(cheats_enemy_new_life(-1, 12, 30));
    CHECK(cheats_enemy_new_life(0, 30, 30));    /* seen dead, then a new enemy in the slot */
    CHECK(cheats_enemy_new_life(1, 30, 30));    /* armed, then back at full HP: a respawn */
    CHECK(cheats_enemy_new_life(20, 30, 30));
    CHECK(!cheats_enemy_new_life(1, 1, 30));    /* armed and unchanged */
    CHECK(!cheats_enemy_new_life(1, 12, 30));   /* raised, not to full: left alone */
    CHECK(!cheats_enemy_new_life(30, 30, 30));  /* full and unchanged */
    CHECK(!cheats_enemy_new_life(30, 20, 30));  /* a hit (handled as a hit, not a new life) */
    /* ... which object the boss rule takes, so the enemy rule leaves it alone */
    CHECK(cheats_boss_rule_owns(0x8CD25448u, 641, 0x8CD25448u, 641));    /* the Queen Worm: one object */
    CHECK(cheats_boss_rule_owns(0x8CD25848u, 241, 0x8CD25848u, 241));    /* Killerman */
    CHECK(!cheats_boss_rule_owns(0x8CD25848u, 22, 0x8CD25848u, 180));    /* a Toy Hunter ring: bar = sum of 8 */
    CHECK(!cheats_boss_rule_owns(0x8CD25A48u, 22, 0x8CD25848u, 180));    /* another ring */
    CHECK(!cheats_boss_rule_owns(0x8CD25848u, 30, 0x8CD25848u, -1));     /* no boss (bar -1) */
    CHECK(!cheats_boss_rule_owns(0x8CD25848u, 30, 0u, -1));
    /* ... and the armour bit (3) of +0x24 at the hit update's entry */
    CHECK(cheats_enemy_hit_flags(0x18, 1, 1, 1) == 0x10);   /* armed, alive at HP 1: cleared */
    CHECK(cheats_enemy_hit_flags(0x10, 1, 1, 1) == 0x10);   /* not armoured: unchanged */
    CHECK(cheats_enemy_hit_flags(0x18, 0, 1, 1) == 0x18);   /* not armed by the assist */
    CHECK(cheats_enemy_hit_flags(0x18, 1, 1, 0) == 0x18);   /* HP 0: dying, the game's own course */
    CHECK(cheats_enemy_hit_flags(0x18, 1, 1, 5) == 0x18);   /* above 1 (raised by the game) */
    CHECK(cheats_enemy_hit_flags(0x18, 1, 0, 1) == 0x18);   /* dead */
    /* ... and the doll's wake-up hit (+0xA1 at its on-hit handler, HP already lowered) */
    CHECK(cheats_doll_wake(1, 1, 0, 0));     /* armed, the hit took it 1 -> 0, not awake: the hit kills */
    CHECK(!cheats_doll_wake(1, 1, 0, 1));    /* already awake: the game kills it itself */
    CHECK(!cheats_doll_wake(0, 1, 0, 0));    /* not armed by the assist (assist off: never called) */
    CHECK(!cheats_doll_wake(1, 1, 1, 0));    /* no damage reached HP (cannot happen here; left alone) */
    CHECK(!cheats_doll_wake(1, 0, 0, 0));    /* dead */

    /* first launch: no file */
    load_ini(NULL);
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK(hostopt_first_launch());
    CHECK(hostopt_preset_match(PRESET_ORIGINAL));
    CHECK(!hostopt_preset_match(PRESET_ENHANCED));
    CHECK_EQ(o->freecam, 0);
    CHECK_EQ(o->aspect, 0);
    CHECK_EQ(o->spot_hints, SPOT_OFF);
    CHECK_EQ(o->quick_saves, 0);        /* Original: saves only where the game lets you */
    CHECK(!hostopt_guest_modified());   /* defaults change nothing in the game */
    /* a file with nothing in it is a first launch too */
    load_ini("# nothing here\n\n[section]\n");
    CHECK(hostopt_first_launch());
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    /* the renderer keys (rendersel.h): read, and not "settings" (still a first launch) */
    load_ini("renderer = software\nvulkan_crashed = 1\n");
    CHECK(hostopt_first_launch());
    CHECK_EQ(o->renderer, RENDERER_SOFTWARE);
    CHECK_EQ(o->vulkan_crashed, 1);
    load_ini("renderer = soft\n");       /* the old ILLBLEED_RENDERER spelling */
    CHECK_EQ(o->renderer, RENDERER_SOFTWARE);
    load_ini("renderer = bogus\n");
    CHECK_EQ(o->renderer, RENDERER_AUTO);
    CHECK_EQ(o->vulkan_crashed, 0);
    /* inline comments end the value: a bug report's settings.txt
     * (hostopt_format_active) writes "key = value    # default x", and
     * ILLBLEED_REPLAY uses that file as the ini (0.5.4: map_lb, freecam_mode,
     * aspect ... were ignored and fell back to their defaults) */
    load_ini("preset = custom\naspect = 16:9    # default 4:3\nfreecam_mode = hold\t# default return\n"
             "map_lb = X # set by ILLBLEED_MAP_LB\nscale = 3#no space\nfreecam = 1   \n# a whole-line comment\n");
    CHECK_EQ(o->aspect, ASPECT_16_9);
    CHECK_EQ(o->freecam_mode, FREECAM_HOLD);
    CHECK_EQ(o->map[XB_LB], DCB_X);
    CHECK_EQ(o->scale, 3);
    CHECK_EQ(o->freecam, 1);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    {   /* settings.txt round trip: the options in effect, written and read back, are the same */
        static char a[1 << 15], b[1 << 15];
        o->freecam_mode = FREECAM_HOLD;
        o->map[XB_LB] = DCB_Y;
        o->volume = 55;
        CHECK(hostopt_format_active(a, sizeof a) > 0);
        CHECK(strstr(a, "# default") != NULL);   /* the case this is about */
        load_ini(a);
        CHECK_EQ(o->freecam_mode, FREECAM_HOLD);
        CHECK_EQ(o->map[XB_LB], DCB_Y);
        CHECK_EQ(o->volume, 55);
        CHECK(hostopt_format_active(b, sizeof b) > 0);
        CHECK(!strcmp(a, b));
    }
    /* the crash guard's record at start-up: only those two lines change */
    load_ini("update_check = 1\nrenderer = vulkan\n# keep me\n");
    o->renderer = RENDERER_AUTO;
    o->vulkan_crashed = 1;
    CHECK_EQ(hostopt_save_renderer_state(), 0);
    CHECK(file_has("update_check = 1"));
    CHECK(file_has("# keep me"));
    CHECK(file_has("renderer = auto"));
    CHECK(!file_has("renderer = vulkan"));
    CHECK(file_has("vulkan_crashed = 1"));
    hostopt_reload();
    CHECK(hostopt_first_launch());      /* still asks Original / Enhanced */
    CHECK_EQ(o->vulkan_crashed, 1);
    CHECK_EQ(o->renderer, RENDERER_AUTO);
    load_ini(NULL);
    /* ILLBLEED_INI=none: never asks (tests, repros) */
    env("ILLBLEED_INI", "none");
    hostopt_reload();
    CHECK(!hostopt_first_launch());
    CHECK_EQ(o->preset, PRESET_ORIGINAL);

    /* migration: settings but no preset key -> Custom, every value kept */
    load_ini(OLD_INI);
    CHECK(!hostopt_first_launch());
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->aspect, 1);
    CHECK_EQ(o->scale, 3);
    CHECK_EQ(o->volume, 80);
    CHECK_EQ(o->freecam, 1);
    CHECK_EQ(o->freecam_follow_delay, 0);
    CHECK_EQ(o->run_full_tilt, 1);
    CHECK_EQ(o->cheat_invincible, 1);
    CHECK_EQ(o->cheat_pulse_cap, 40);
    CHECK_EQ(o->cheat_monitor, 1);
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);   /* trap_rumble = 1 */
    CHECK_EQ(o->quick_saves, 1);   /* no key in an ini from before the option: F5 / F9 stay on */
    /* saved: preset key, spot_hints, no trap_rumble; reload gives the same */
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("preset = custom"));
    CHECK(file_has("quick_saves = 1"));
    CHECK(file_has("spot_hints = subtle"));
    CHECK(!file_has("trap_rumble"));
    hostopt_reload();
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    CHECK_EQ(o->cheat_adrenaline, 1);
    CHECK_EQ(o->scale, 3);

    /* Enhanced: preset options set, everything else kept (assists, volume, scale on this build) */
    hostopt_preset_apply(PRESET_ENHANCED);
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    CHECK(hostopt_preset_match(PRESET_ENHANCED));
    CHECK_EQ(o->aspect, ASPECT_AUTO);   /* Enhanced: the screen's own aspect */
    CHECK_EQ(o->freecam, 1);
    CHECK_EQ(o->freecam_follow_delay, 0);
    CHECK_EQ(o->cam3p_invert_x, 0);
    CHECK_EQ(o->cam3p_invert_y, 0);
    CHECK_EQ(o->cam1p_invert_x, 0);
    CHECK_EQ(o->cam1p_invert_y, 1);
    CHECK_EQ(o->run_full_tilt, 1);
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    CHECK_EQ(o->cheat_invincible, 1);
    CHECK_EQ(o->volume, 80);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "cam1p_invert_y"), 1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "freecam_follow_delay"), 2);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "volume"), -1);   /* not a preset option */
    /* fast loading and the sharp HUD filter: Enhanced on, Original off (the drive's timing, the game's filter) */
    CHECK_EQ(o->fast_loading, 1);
    CHECK_EQ(o->hud_filter, HUDF_SHARP);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "fast_loading"), 0);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "hud_filter"), HUDF_SMOOTH);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "smooth_textures"), 0);   /* the game's textures as sent */
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "smooth_textures"), 1);
    /* quick saves (F5 / F9 anywhere): a preset option, Enhanced on, Original off, host only */
    CHECK_EQ(o->quick_saves, 1);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "quick_saves"), 1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "quick_saves"), 0);
    {
        int g = hostopt_guest_modified();
        o->quick_saves = 0;
        CHECK_EQ(hostopt_guest_modified(), g);   /* not guest-changing */
        hostopt_preset_touch();
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        o->quick_saves = 1;
        hostopt_preset_touch();
        CHECK_EQ(o->preset, PRESET_ENHANCED);
    }
    /* one change -> Custom; undone -> Enhanced again; an assist or the volume changes nothing */
    o->cam3p_invert_x = 1;
    hostopt_preset_touch();
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    o->cam3p_invert_x = 0;
    hostopt_preset_touch();
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    o->cheat_invincible = 0;
    o->volume = 50;
    hostopt_preset_touch();
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    /* No bleeding: an assist ("Assists on" in Settings and bug reports, guest-changing), off by default, never set by a preset */
    CHECK_EQ(o->cheat_no_bleed, 0);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "cheat_no_bleed"), -1);
    o->cheat_no_bleed = 1;
    hostopt_preset_touch();
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    CHECK(hostopt_assists_on());
    CHECK(hostopt_guest_modified());
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("cheat_no_bleed = 1"));
    CHECK(file_has("hud_filter = sharp"));
    CHECK(file_has("fast_loading = 1"));
    hostopt_reload();
    CHECK_EQ(o->hud_filter, HUDF_SHARP);
    CHECK_EQ(o->fast_loading, 1);
    CHECK_EQ(o->cheat_no_bleed, 1);
    hostopt_vanilla();
    CHECK_EQ(o->cheat_no_bleed, 0);
    /* One-hit kills: the same kind of assist */
    CHECK_EQ(o->cheat_one_hit_kill, 0);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "cheat_one_hit_kill"), -1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "cheat_one_hit_kill"), -1);
    CHECK(!hostopt_assists_on());
    o->cheat_one_hit_kill = 1;
    CHECK(hostopt_assists_on());
    CHECK(hostopt_guest_modified());
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("cheat_one_hit_kill = 1"));
    hostopt_reload();
    CHECK_EQ(o->cheat_one_hit_kill, 1);
    hostopt_vanilla();
    CHECK_EQ(o->cheat_one_hit_kill, 0);
    /* Infinite ammo: saved, reported as guest-changing, off in every preset
     * (hostopt_assists_on counts it through the table of the game that has it) */
    CHECK_EQ(o->cheat_infinite_ammo, 0);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "cheat_infinite_ammo"), -1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "cheat_infinite_ammo"), -1);
    CHECK(!hostopt_guest_modified());
    o->cheat_infinite_ammo = 1;
    CHECK(hostopt_guest_modified());
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("cheat_infinite_ammo = 1"));
    hostopt_reload();
    CHECK_EQ(o->cheat_infinite_ammo, 1);
    hostopt_vanilla();
    CHECK_EQ(o->cheat_infinite_ammo, 0);
    hostopt_preset_apply(PRESET_ENHANCED);
    o->cheat_invincible = 0;
    o->volume = 50;
    o->spot_hints = SPOT_OFF;
    hostopt_preset_touch();
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    /* Original: back to the Dreamcast's behaviour, assists untouched */
    o->cheat_monitor = 1;
    hostopt_preset_apply(PRESET_ORIGINAL);
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK(hostopt_preset_match(PRESET_ORIGINAL));
    CHECK_EQ(o->aspect, 0);
    CHECK_EQ(o->freecam, 0);
    CHECK_EQ(o->freecam_follow_delay, 2);
    CHECK_EQ(o->cam1p_invert_y, 0);
    CHECK_EQ(o->run_full_tilt, 0);
    CHECK_EQ(o->spot_hints, SPOT_OFF);
    CHECK_EQ(o->cheat_monitor, 1);
    /* scale is a preset option only with the display update (Original = 2, Enhanced = auto) */
    if (hostopt_preset_value(PRESET_ORIGINAL, "scale") < 0) CHECK_EQ(o->scale, 3);
    else {
        CHECK_EQ(o->scale, 2);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "scale"), 0);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "display_mode"), 1);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "aa"), 2);
    }
    /* Custom is not something to apply */
    hostopt_preset_apply(PRESET_CUSTOM);
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("preset = original"));
    hostopt_reload();
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK(!hostopt_first_launch());

    /* a hand-written file: preset = enhanced alone gives Enhanced's values */
    load_ini("preset = enhanced\n");
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    CHECK(!hostopt_first_launch());
    CHECK_EQ(o->freecam, 1);
    CHECK_EQ(o->cam1p_invert_y, 1);
    CHECK_EQ(o->aspect, ASPECT_AUTO);
    /* the startup variable the aspect module reads was set from the preset ... */
    CHECK(getenv("ILLBLEED_ASPECT") && !strcmp(getenv("ILLBLEED_ASPECT"), "auto"));
    /* an Enhanced ini saved before Enhanced became Auto holds aspect = 16:9:
     * the old preset value, so Auto, still Enhanced; another aspect is the player's */
    load_ini("preset = enhanced\naspect = 16:9\n");
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    CHECK_EQ(o->aspect, ASPECT_AUTO);
    load_ini("preset = enhanced\naspect = 21:9\n");
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->aspect, ASPECT_21_9);
    /* the right-stick camera keeps its angle when let go in Enhanced (after
     * dc-runtime 0.4.0, every game); Original is the option's default, ease
     * back.  An Enhanced ini with return holds the old preset value: hold,
     * still Enhanced; Custom keeps its return */
    {
        int game = g_sh4rt_game;
        for (int gi = 0; gi < 2; gi++) {
            g_sh4rt_game = gi ? SH4RT_GAME_D2 : SH4RT_GAME_ILLBLEED;
            CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "freecam_mode"), FREECAM_HOLD);
            CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "freecam_mode"), FREECAM_RETURN);
            load_ini("preset = enhanced\n");
            CHECK_EQ(o->freecam_mode, FREECAM_HOLD);
            load_ini("preset = enhanced\nfreecam_mode = return\n");   /* 0.4.0's Enhanced */
            CHECK_EQ(o->preset, PRESET_ENHANCED);
            CHECK_EQ(o->freecam_mode, FREECAM_HOLD);
            load_ini("preset = original\n");
            CHECK_EQ(o->freecam_mode, FREECAM_RETURN);
            load_ini("preset = custom\nfreecam_mode = return\n");
            CHECK_EQ(o->freecam_mode, FREECAM_RETURN);
        }
        g_sh4rt_game = game;
    }
    /* a game's unused options (gamedesc.h unused_options; D2: STILLBLEED's
     * spot hints, full-tilt running, shortcuts and assists): no preset value,
     * not written to the ini nor settings.txt, read and ignored (an old ini
     * or a variable), so an Enhanced ini without them is still Enhanced.
     * STILLBLEED has every option */
    {
        int game = g_sh4rt_game;
        static char rep[1 << 15];
        g_sh4rt_game = SH4RT_GAME_D2;
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "spot_hints"), -1);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "run_full_tilt"), -1);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "map_zoom"), -1);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "menu_heading_jump"), -1);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "minigame_stick_dpad"), -1);
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "run_full_tilt"), -1);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "quick_saves"), 1);   /* a shared one D2 has */
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->run_full_tilt, 0);
        CHECK_EQ(o->spot_hints, SPOT_OFF);
        CHECK(hostopt_preset_match(PRESET_ENHANCED));
        /* an old D2 ini (0.6.0 wrote them all): Enhanced, the values ignored */
        load_ini("preset = enhanced\nrun_full_tilt = 1\nspot_hints = subtle\ntrap_rumble = 1\ntrap_strength = 70\n"
                 "menu_heading_jump = 1\nmap_zoom = 1\nminigame_stick_dpad = 1\ncheat_pulse = 1\ncheat_pulse_cap = 90\n"
                 "cheat_monitor = 1\ncheat_adrenaline = 1\ncheat_no_bleed = 1\ncheat_money = 1\nvolume = 60\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->volume, 60);
        CHECK_EQ(o->run_full_tilt, 0);
        CHECK_EQ(o->spot_hints, SPOT_OFF);
        CHECK_EQ(o->trap_strength, 40);
        CHECK_EQ(o->menu_heading_jump, 0);
        CHECK_EQ(o->map_zoom, 0);
        CHECK_EQ(o->minigame_stick_dpad, 0);
        CHECK_EQ(o->cheat_pulse, 0);
        CHECK_EQ(o->cheat_pulse_cap, 50);
        CHECK_EQ(o->cheat_monitor, 0);
        CHECK_EQ(o->cheat_adrenaline, 0);
        CHECK_EQ(o->cheat_no_bleed, 0);
        CHECK_EQ(o->cheat_money, 0);
        CHECK(!hostopt_assists_on());
        CHECK_EQ(hostopt_save(), 0);
        CHECK(file_has("preset = enhanced"));
        CHECK(file_has("cheat_invincible = 0"));   /* the shared assist D2 has */
        CHECK(file_has("snow_steps = 1"));
        static const char *const gone[] = {"spot_hints", "trap_rumble", "trap_strength", "run_full_tilt",
                                           "menu_heading_jump", "map_zoom", "minigame_stick_dpad", "cheat_pulse",
                                           "cheat_monitor", "cheat_adrenaline", "cheat_no_bleed", "cheat_money"};
        for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++) CHECK(!file_has(gone[i]));
        CHECK(hostopt_format_active(rep, sizeof rep) > 0);   /* a bug report's settings.txt */
        for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++) CHECK(!strstr(rep, gone[i]));
        CHECK(strstr(rep, "cheat_invincible = 0") != NULL);
        hostopt_reload();
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        /* a Custom ini without minigame_stick_dpad: no Enhanced value for an option D2 lacks */
        load_ini("preset = custom\nvolume = 50\n");
        CHECK_EQ(o->minigame_stick_dpad, 0);
        CHECK(!hostopt_guest_modified());
        /* their variables are ignored too */
        env("ILLBLEED_RUN_FULL_TILT", "1");
        env("ILLBLEED_CHEAT_MONEY", "1");
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->run_full_tilt, 0);
        CHECK_EQ(o->cheat_money, 0);
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        env("ILLBLEED_RUN_FULL_TILT", NULL);
        env("ILLBLEED_CHEAT_MONEY", NULL);
        /* STILLBLEED: all of them, as before */
        g_sh4rt_game = SH4RT_GAME_ILLBLEED;
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "spot_hints"), SPOT_SUBTLE);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "run_full_tilt"), 1);
        load_ini("preset = enhanced\ncheat_money = 1\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->run_full_tilt, 1);
        CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
        CHECK_EQ(o->cheat_money, 1);
        CHECK_EQ(hostopt_save(), 0);
        CHECK(file_has("run_full_tilt = 1"));
        CHECK(file_has("spot_hints = subtle"));
        CHECK(file_has("cheat_money = 1"));
        CHECK(file_has("trap_strength = 40"));
        o->cheat_money = 0;
        g_sh4rt_game = game;
    }
    /* the movie skip's "hint shown" flag is not a setting: alone it is still the first launch */
    load_ini("movie_skip_hint = 1\n");
    CHECK(hostopt_first_launch());
    CHECK_EQ(o->movie_skip_hint, 1);
    /* D2: Enhanced is Modern movement (0.5.4); a new install: Original's
     * values until the first-launch question, whose preselected answer,
     * Enhanced, gives Modern.  Modern turning (movement_turning: Normal, Fast,
     * Quick) is gone since 0.6.1: an old ini's line, any value, is ignored
     * (Normal is all there is) and an Enhanced ini with it stays Enhanced;
     * Original stays the console's tank; Custom keeps its values */
    {
        int game = g_sh4rt_game;
        g_sh4rt_game = SH4RT_GAME_D2;
        load_ini(NULL);   /* a new install: no ini */
        CHECK(hostopt_first_launch());
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        CHECK_EQ(o->d2_movement, 0);
        /* snow_steps (0.5.7): on by default, Original off (game_d2.c names
         * Original's value): a start without an ini is Original's, off, and
         * still matches Original; a Custom ini without the key takes the
         * default, on; Enhanced on; an Original ini off */
        CHECK_EQ(o->d2_snow_steps, 0);
        CHECK(hostopt_preset_match(PRESET_ORIGINAL));
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "snow_steps"), 0);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "snow_steps"), 1);
        /* the pad's aim in a fight (0.6.3): modern in Enhanced, also for an
         * Enhanced ini from before it; the game's own in Original and by default */
        CHECK_EQ(o->combat_aim, 0);
        CHECK_EQ(o->combat_stick_sens, 100);
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "combat_aiming"), 0);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "combat_aiming"), 1);
        load_ini("preset = enhanced\nmovement = 1\ncombat_stick_sensitivity = 150\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->combat_aim, 1);
        CHECK_EQ(o->combat_stick_sens, 150);
        load_ini("preset = original\n");
        CHECK_EQ(o->combat_aim, 0);
        load_ini("preset = custom\nmovement = 1\n");
        CHECK_EQ(o->d2_snow_steps, 1);
        CHECK_EQ(o->combat_aim, 0);
        load_ini("movement = 1\n");   /* no preset key: Custom */
        CHECK_EQ(o->d2_snow_steps, 1);
        load_ini("preset = custom\nsnow_steps = 0\n");
        CHECK_EQ(o->d2_snow_steps, 0);
        load_ini("preset = original\n");
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        CHECK_EQ(o->d2_snow_steps, 0);
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->d2_snow_steps, 1);
        hostopt_preset_choose(PRESET_ORIGINAL);
        CHECK_EQ(o->d2_snow_steps, 0);
        CHECK_EQ(hostopt_save(), 0);
        CHECK(file_has("snow_steps = 0"));   /* not the default: written */
        hostopt_reload();
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        CHECK_EQ(o->d2_snow_steps, 0);
        load_ini(NULL);
        CHECK(hostopt_first_launch());
        hostopt_preset_choose(PRESET_ENHANCED);   /* the first-launch question's preselected answer */
        CHECK_EQ(o->d2_snow_steps, 1);
        load_ini(NULL);
        hostopt_preset_choose(PRESET_ENHANCED);   /* the first-launch question's preselected answer */
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->d2_movement, 1);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "movement_turning"), -1);   /* no such option */
        CHECK_EQ(hostopt_save(), 0);
        CHECK(file_has("preset = enhanced"));
        CHECK(file_has("movement = 1"));
        CHECK(!file_has("movement_turning"));
        hostopt_reload();
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->d2_movement, 1);
        /* old inis: the turning line ignored, whatever its value */
        static const char *const old_turn[] = {
            "preset = enhanced\nmovement = 1\nmovement_turning = 2\nmovement_deadzone = 10\n",   /* 0.5.3's */
            "preset = enhanced\nmovement_turning = 0\n", "preset = enhanced\nmovement_turning = 1\n"};
        for (size_t i = 0; i < sizeof old_turn / sizeof old_turn[0]; i++) {
            load_ini(old_turn[i]);
            CHECK_EQ(o->preset, PRESET_ENHANCED);
            CHECK_EQ(o->d2_movement, 1);
            CHECK(!hostopt_first_launch());
        }
        CHECK_EQ(hostopt_save(), 0);   /* saved again: the line is gone */
        CHECK(file_has("preset = enhanced"));
        CHECK(!file_has("movement_turning"));
        env("ILLBLEED_MOVEMENT_TURNING", "2");   /* an old variable: ignored too */
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        env("ILLBLEED_MOVEMENT_TURNING", NULL);
        load_ini("preset = original\n");
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        CHECK_EQ(o->d2_movement, 0);
        load_ini("preset = original\nmovement = 0\nmovement_turning = 2\n");   /* Original as it was */
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        /* Custom keeps every value it still has */
        load_ini("preset = custom\nmovement = 1\nmovement_turning = 2\n");
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        CHECK_EQ(o->d2_movement, 1);
        load_ini("preset = custom\nmovement = 0\nmovement_turning = 0\nmovement_deadzone = 10\n");   /* the owner's 0.5.3 lines */
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        CHECK_EQ(o->d2_movement, 0);
        CHECK_EQ(o->d2_move_deadzone, 10);
        g_sh4rt_game = game;
    }
    /* D2 (0.6.1): the movie skip and the cutscene fast-forward are preset
     * entries, Enhanced on, Original off (the Dreamcast had neither; on in
     * both before).  An Original ini with them on (the old preset value)
     * takes off and stays Original; Custom keeps its own, and a Custom ini
     * without them the default (on).  ff_fast_scenes (the fast-forward's 2x
     * scene sound) is no option: always on, an ini line ignored and never
     * written, only ILLBLEED_FF_FAST_SCENES=0 turns it off.  STILLBLEED has
     * no such entries */
    {
        int game = g_sh4rt_game;
        g_sh4rt_game = SH4RT_GAME_ILLBLEED;
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "movie_skip"), -1);
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "cutscene_fast_forward"), -1);
        g_sh4rt_game = SH4RT_GAME_D2;
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "movie_skip"), 1);
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "movie_skip"), 0);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "cutscene_fast_forward"), 1);
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "cutscene_fast_forward"), 0);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "ff_fast_scenes"), -1);   /* no such option */
        load_ini(NULL);   /* the first launch: Original's */
        CHECK_EQ(o->movie_skip, 0);
        CHECK_EQ(o->cutscene_ff, 0);
        CHECK_EQ(o->ff_fast_scenes, 1);
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->movie_skip, 1);
        CHECK_EQ(o->cutscene_ff, 1);
        load_ini("preset = original\n");
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        CHECK_EQ(o->movie_skip, 0);
        CHECK_EQ(o->cutscene_ff, 0);
        load_ini("preset = original\nmovie_skip = 1\ncutscene_fast_forward = 1\n");   /* saved by 0.6.0 */
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        CHECK_EQ(o->movie_skip, 0);
        CHECK_EQ(o->cutscene_ff, 0);
        load_ini("preset = enhanced\nmovie_skip = 1\ncutscene_fast_forward = 1\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        load_ini("preset = custom\nmovie_skip = 1\ncutscene_fast_forward = 0\n");
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        CHECK_EQ(o->movie_skip, 1);
        CHECK_EQ(o->cutscene_ff, 0);
        load_ini("preset = custom\nmovement = 0\n");   /* a Custom ini from before: the default */
        CHECK_EQ(o->movie_skip, 1);
        CHECK_EQ(o->cutscene_ff, 1);
        /* the merged faster scenes: an old line, either value, ignored */
        load_ini("preset = enhanced\nff_fast_scenes = 0\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->ff_fast_scenes, 1);
        CHECK(!hostopt_first_launch());
        CHECK_EQ(hostopt_save(), 0);
        CHECK(!file_has("ff_fast_scenes"));
        load_ini("preset = original\nff_fast_scenes = 1\n");
        CHECK_EQ(o->preset, PRESET_ORIGINAL);
        CHECK_EQ(o->ff_fast_scenes, 1);
        env("ILLBLEED_FF_FAST_SCENES", "0");   /* developers' A/B: the variable alone */
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->ff_fast_scenes, 0);
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(hostopt_save(), 0);
        CHECK(!file_has("ff_fast_scenes"));
        env("ILLBLEED_FF_FAST_SCENES", NULL);
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->ff_fast_scenes, 1);
        g_sh4rt_game = game;
    }
    /* the ini's header names the build (game_text product): D2's says
     * Yuki no Hi, STILLBLEED's stays word for word */
    {
        int game = g_sh4rt_game;
        for (int d2 = 0; d2 < 2; d2++) {
            g_sh4rt_game = d2 ? SH4RT_GAME_D2 : SH4RT_GAME_ILLBLEED;
            load_ini("preset = enhanced\n");
            CHECK_EQ(hostopt_save(), 0);
            char first[256] = "";
            FILE *f = fopen(INI, "r");
            if (f) {
                if (!fgets(first, sizeof first, f)) first[0] = 0;
                fclose(f);
            }
            if (d2) {
                char want[96];
                snprintf(want, sizeof want, "# %s settings (", game_product());
                CHECK(strncmp(first, want, strlen(want)) == 0);
                CHECK(!file_has("STILLBLEED"));
            } else {
                CHECK(strcmp(first, "# STILLBLEED settings (written by Settings: F1, or the quick menu on Back / Esc).\n") == 0);
            }
        }
        g_sh4rt_game = game;
    }
    /* D2 (0.5.7): Enhanced's shoulder buttons are LB the map (lb_map) and RB
     * as Y (the first-person look); until 0.5.6 LB was Y and RB R.  Original
     * has neither.  An Enhanced ini saved by 0.5.6 (map_lb = Y, map_rb = R,
     * no lb_map) takes the new ones and stays Enhanced; Custom keeps its own;
     * Illbleed has no such migration */
    {
        int game = g_sh4rt_game;
        g_sh4rt_game = SH4RT_GAME_D2;
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "lb_map"), 1);
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "lb_map"), 0);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "bumper_steps"), 1);   /* 0.6.3 */
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "bumper_steps"), 0);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "map_rb"), DCB_Y);
        CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "map_rb"), DCB_RTRIG);
        CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "map_lb"), DCB_LTRIG);
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->lb_map, 1);
        CHECK_EQ(o->map[XB_RB], DCB_Y);
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        load_ini("preset = enhanced\nmap_lb = Y\nmap_rb = R\n");   /* 0.5.6's */
        CHECK_EQ(o->preset, PRESET_ENHANCED);
        CHECK_EQ(o->lb_map, 1);
        CHECK_EQ(o->map[XB_RB], DCB_Y);
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        CHECK_EQ(hostopt_save(), 0);
        CHECK(file_has("preset = enhanced"));
        CHECK(file_has("lb_map = 1"));
        hostopt_preset_choose(PRESET_ORIGINAL);
        CHECK_EQ(o->lb_map, 0);
        CHECK_EQ(o->map[XB_RB], DCB_RTRIG);
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        load_ini("preset = custom\nlb_map = 0\nmap_lb = Y\nmap_rb = R\n");   /* Custom: as written */
        CHECK_EQ(o->lb_map, 0);
        CHECK_EQ(o->map[XB_LB], DCB_Y);
        CHECK_EQ(o->map[XB_RB], DCB_RTRIG);
        /* D2 0.5.8: Custom with lb_map on and LB as Y (0.5.6's layout kept
         * through a Custom save; with lb_map on that Y was lost) takes LB as
         * L and RB as Y, in either order in the file; other remappings stay */
        load_ini("preset = custom\nmap_lb = Y\nmap_rb = R\nlb_map = 1\n");
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        CHECK_EQ(o->lb_map, 1);
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        CHECK_EQ(o->map[XB_RB], DCB_Y);
        load_ini("preset = custom\nlb_map = 1\nmap_lb = Y\n");
        CHECK_EQ(o->lb_map, 1);
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        CHECK_EQ(o->map[XB_RB], DCB_Y);
        load_ini("preset = custom\nlb_map = 1\nmap_lb = X\nmap_rb = B\n");
        CHECK_EQ(o->map[XB_LB], DCB_X);
        CHECK_EQ(o->map[XB_RB], DCB_B);
        /* code review D2-2 N9: RB takes the look only while it holds R (its
         * old default, or no map_rb); an RB the player mapped stays, in
         * either order in the file */
        load_ini("preset = custom\nmap_lb = Y\nmap_rb = X\nlb_map = 1\n");   /* hostopt_save's order */
        CHECK_EQ(o->lb_map, 1);
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        CHECK_EQ(o->map[XB_RB], DCB_X);
        load_ini("preset = custom\nlb_map = 1\nmap_lb = Y\nmap_rb = X\n");   /* hand-edited: map_rb after */
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        CHECK_EQ(o->map[XB_RB], DCB_X);
        load_ini("preset = custom\nlb_map = 1\nmap_lb = Y\nmap_rb = R\n");   /* R after: the old default, the look */
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        CHECK_EQ(o->map[XB_RB], DCB_Y);
        load_ini("preset = custom\nlb_map = 1\nmap_lb = L\nmap_rb = R\n");   /* no 0.5.6 layout: as written */
        CHECK_EQ(o->map[XB_LB], DCB_LTRIG);
        CHECK_EQ(o->map[XB_RB], DCB_RTRIG);
        load_ini("preset = custom\nmap_lb = L\nmap_rb = R\nlb_map = 1\n");
        CHECK_EQ(o->map[XB_RB], DCB_RTRIG);
        env("ILLBLEED_LB_MAP", "0");
        load_ini("preset = enhanced\n");
        CHECK_EQ(o->lb_map, 0);
        env("ILLBLEED_LB_MAP", NULL);
        g_sh4rt_game = SH4RT_GAME_ILLBLEED;
        load_ini("preset = enhanced\nmap_lb = Y\n");   /* no D2 migration: the file's value */
        CHECK_EQ(o->map[XB_LB], DCB_Y);
        g_sh4rt_game = game;
    }
    /* ... the file's own keys win and make it Custom */
    load_ini("freecam_follow_delay = 5\npreset = enhanced\n");
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->freecam_follow_delay, 5);
    CHECK_EQ(o->freecam, 1);
    load_ini("preset = original\naspect = 16:9\n");
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->aspect, 1);
    /* ... and a reload takes the variable back */
    load_ini("preset = original\n");
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK_EQ(o->aspect, 0);
    CHECK(!getenv("ILLBLEED_ASPECT") || !*getenv("ILLBLEED_ASPECT"));
    /* aspect values: the old names keep their meaning, 32:9 and auto are new */
    load_ini("preset = custom\naspect = 21:9\n");
    CHECK_EQ(o->aspect, ASPECT_21_9);
    load_ini("preset = custom\naspect = 16:10\n");
    CHECK_EQ(o->aspect, ASPECT_16_10);
    load_ini("preset = custom\naspect = 32:9\n");
    CHECK_EQ(o->aspect, ASPECT_32_9);
    CHECK(getenv("ILLBLEED_ASPECT") && !strcmp(getenv("ILLBLEED_ASPECT"), "32:9"));
    load_ini("preset = custom\naspect = Auto\n");
    CHECK_EQ(o->aspect, ASPECT_AUTO);
    CHECK(getenv("ILLBLEED_ASPECT") && !strcmp(getenv("ILLBLEED_ASPECT"), "auto"));   /* pvr_wide_factor reads it */
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("aspect = auto"));
    hostopt_reload();
    CHECK_EQ(o->aspect, ASPECT_AUTO);
    load_ini("preset = custom\naspect = 2:1\n");   /* not a choice: ignored, the default */
    CHECK_EQ(o->aspect, ASPECT_4_3);
    /* the variable: auto is auto (not the nearest number to atof("auto") = 0,
     * 4:3); a number picks the nearest choice for the menu */
    load_ini(NULL);
    env("ILLBLEED_ASPECT", "auto");
    hostopt_reload();
    CHECK_EQ(o->aspect, ASPECT_AUTO);
    CHECK(hostopt_env_set("aspect"));
    env("ILLBLEED_ASPECT", "3.5556");
    hostopt_reload();
    CHECK_EQ(o->aspect, ASPECT_32_9);
    env("ILLBLEED_ASPECT", "2.3889");   /* 3440x1440 */
    hostopt_reload();
    CHECK_EQ(o->aspect, ASPECT_21_9);
    /* code review D2-3 #5: x<factor> (a replay's tape) is the factor itself:
     * the nearest entry for the menu (16:10 for x1.19, not 4:3 from atof("x")),
     * and "apply all" keeps that exact factor while the menu shows it */
    env("ILLBLEED_ASPECT", "x1.19373655");
    hostopt_reload();
    CHECK_EQ(o->aspect, ASPECT_16_10);
    CHECK(hostopt_env_set("aspect"));
    hostopt_apply_all();
    CHECK(pvr_wide_factor() > 1.1937f && pvr_wide_factor() < 1.1938f);
    o->aspect = ASPECT_16_9;   /* another entry chosen: that one */
    hostopt_apply_all();
    CHECK(pvr_wide_factor() > 1.3333f && pvr_wide_factor() < 1.3334f);
    env("ILLBLEED_ASPECT", "X2.5");
    hostopt_reload();
    CHECK_EQ(o->aspect, ASPECT_32_9);
    env("ILLBLEED_ASPECT", NULL);
    hostopt_reload();
    o->aspect = ASPECT_4_3;
    hostopt_apply_all();
    CHECK(hostopt_aspect_wide(ASPECT_32_9) > 2.6666f && hostopt_aspect_wide(ASPECT_32_9) < 2.6667f);
    /* spot_hints values; a stored custom stays custom even when it matches */
    load_ini("preset = custom\nspot_hints = subtle\n");
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    load_ini("spot_hints = 0\n");
    CHECK_EQ(o->spot_hints, SPOT_OFF);
    load_ini("spot_hints = 1\n");
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    /* "guided" (an unbuilt placeholder, dropped before 1.0) or 2 from an old
     * ini: loads as subtle and is written back as subtle, never as guided */
    load_ini("preset = custom\nspot_hints = guided\n");
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("spot_hints = subtle"));
    CHECK(!file_has("guided"));
    load_ini("spot_hints = GUIDED\n");
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    load_ini("spot_hints = 2\n");
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    o->volume = 55;   /* any change: the file is written */
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("spot_hints = subtle"));
    CHECK(!file_has("spot_hints = 2"));
    load_ini("spot_hints = 3\n");   /* not a value: the default */
    CHECK_EQ(o->spot_hints, SPOT_OFF);
    /* ... and from the variable */
    env("ILLBLEED_SPOT_HINTS", "guided");
    load_ini("preset = original\nspot_hints = off\n");
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(!file_has("guided"));
    env("ILLBLEED_SPOT_HINTS", "2");
    hostopt_reload();
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    env("ILLBLEED_SPOT_HINTS", NULL);
    load_ini("spot_hints = off\ntrap_rumble = 1\n");   /* the later line wins */
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    CHECK_EQ(o->preset, PRESET_CUSTOM);

    /* environment: the old variable, and ILLBLEED_PRESET */
    env("ILLBLEED_INI", "none");
    env("ILLBLEED_TRAP_RUMBLE", "1");
    hostopt_reload();
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    env("ILLBLEED_TRAP_RUMBLE", NULL);
    env("ILLBLEED_PRESET", "enhanced");
    hostopt_reload();
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    CHECK_EQ(o->freecam, 1);
    env("ILLBLEED_CAM1P_INVERT_Y", "0");
    hostopt_reload();
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(o->cam1p_invert_y, 0);
    env("ILLBLEED_CAM1P_INVERT_Y", NULL);
    env("ILLBLEED_PRESET", NULL);

    /* a variable fixes an option for one run: saving for another change
     * writes the file's value, not the variable's (review M6) */
    load_ini("preset = original\nvolume = 80\n");
    env("ILLBLEED_CHEAT_INVINCIBLE", "1");
    env("ILLBLEED_FREECAM", "1");
    env("ILLBLEED_VOLUME", "30");
    hostopt_reload();
    CHECK_EQ(o->cheat_invincible, 1);
    CHECK_EQ(o->freecam, 1);
    CHECK_EQ(o->volume, 30);
    CHECK_EQ(o->preset, PRESET_CUSTOM);   /* in effect: freecam on */
    o->volume = 60;                       /* changed in the session: written */
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("cheat_invincible = 0"));
    CHECK(file_has("freecam = 0"));
    CHECK(file_has("volume = 60"));
    CHECK(file_has("preset = original"));   /* the label of what was written */
    CHECK_EQ(o->cheat_invincible, 1);       /* this run keeps what the variables say */
    CHECK_EQ(o->freecam, 1);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    env("ILLBLEED_CHEAT_INVINCIBLE", NULL);
    env("ILLBLEED_FREECAM", NULL);
    env("ILLBLEED_VOLUME", NULL);
    hostopt_reload();
    CHECK_EQ(o->cheat_invincible, 0);
    CHECK_EQ(o->freecam, 0);
    CHECK_EQ(o->volume, 60);
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    /* ILLBLEED_PRESET likewise: the file's preset and its values stay */
    env("ILLBLEED_PRESET", "enhanced");
    hostopt_reload();
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    o->volume = 70;
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("preset = original"));
    CHECK(file_has("freecam = 0"));
    CHECK(file_has("volume = 70"));
    env("ILLBLEED_PRESET", NULL);
    /* the old name's variable (ILLBLEED_TRAP_RUMBLE) is not written either */
    env("ILLBLEED_TRAP_RUMBLE", "1");
    hostopt_reload();
    CHECK_EQ(o->spot_hints, SPOT_SUBTLE);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("spot_hints = off"));
    env("ILLBLEED_TRAP_RUMBLE", NULL);
    /* changed to something else in the session: the new value is written */
    env("ILLBLEED_FREECAM", "1");
    hostopt_reload();
    o->stick_cam_sens = 150;
    o->freecam = 0;   /* off again: the same as the file, so written as 0 either way */
    o->cheat_invincible = 1;
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("cheat_invincible = 1"));
    CHECK(file_has("freecam = 0"));
    CHECK(file_has("stick_camera_sensitivity = 1.50"));
    CHECK(!file_has("freecam_speed"));   /* the old name is read, never written */
    env("ILLBLEED_FREECAM", NULL);
    /* review round 2 N7: a deliberate choice equal to the variable's value is
     * the player's.  An Enhanced ini, ILLBLEED_FREECAM=0, Original picked in
     * Settings: the file gets Original (free camera off), not Custom with the
     * file's free camera on. */
    load_ini("preset = enhanced\n");
    env("ILLBLEED_FREECAM", "0");
    hostopt_reload();
    CHECK_EQ(o->freecam, 0);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    hostopt_preset_choose(PRESET_ORIGINAL);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("preset = original"));
    CHECK(file_has("freecam = 0"));
    env("ILLBLEED_FREECAM", NULL);
    hostopt_reload();
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK_EQ(o->freecam, 0);
    /* a single option set back to the variable's value after a change: also the player's */
    load_ini("preset = enhanced\n");
    env("ILLBLEED_FREECAM", "0");
    hostopt_reload();
    o->freecam = 1;
    hostopt_session_note();   /* the Settings screen notes each change */
    o->freecam = 0;
    hostopt_session_note();
    o->volume = 55;
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("freecam = 0"));
    /* not touched in the session: the file's value stays */
    hostopt_reload();
    o->volume = 45;
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("freecam = 0"));   /* the file now has 0 (written above) */
    env("ILLBLEED_FREECAM", NULL);
    load_ini("preset = enhanced\n");
    env("ILLBLEED_FREECAM", "0");
    hostopt_reload();
    o->volume = 45;
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("freecam = 1"));   /* untouched: the Enhanced file's free camera stays on */
    env("ILLBLEED_FREECAM", NULL);
    /* review round 3 R3-6: a display change that is reverted is not a choice.
     * The ini has 1920x1080, ILLBLEED_FULLSCREEN_RESOLUTION=1280x720 for one
     * launch; 3840x2160 picked, not kept (the overlay's revert, as
     * overlay.cpp does it: flag taken as the change starts, value and flag
     * back after), Settings closed: the file keeps 1920x1080. */
    load_ini("preset = custom\nfullscreen_resolution = 1920x1080\n");
    env("ILLBLEED_FULLSCREEN_RESOLUTION", "1280x720");
    hostopt_reload();
    CHECK_EQ(o->fullscreen_res, 1280 << 16 | 720);
    {
        int flag = hostopt_session_flag(&o->fullscreen_res);
        CHECK_EQ(flag, 0);
        o->fullscreen_res = 3840 << 16 | 2160;
        hostopt_session_note();                    /* changed() */
        CHECK_EQ(hostopt_session_flag(&o->fullscreen_res), 1);
        o->fullscreen_res = 1280 << 16 | 720;      /* reverted (timer, Revert, or exit before Keep) */
        hostopt_session_restore(&o->fullscreen_res, flag);
        hostopt_session_note();                    /* changed() after the revert sees nothing new */
        CHECK_EQ(hostopt_session_flag(&o->fullscreen_res), 0);
    }
    o->volume = 35;
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("fullscreen_resolution = 1920x1080"));
    CHECK(!file_has("1280x720"));
    CHECK_EQ(o->fullscreen_res, 1280 << 16 | 720);   /* this run keeps the variable's value */
    /* the same without the restore (v0.7.17): the variable's value was written */
    hostopt_reload();
    o->fullscreen_res = 3840 << 16 | 2160;
    hostopt_session_note();
    o->fullscreen_res = 1280 << 16 | 720;
    hostopt_session_note();
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("fullscreen_resolution = 1280x720"));
    /* a flag that was set before the change stays set after its revert */
    load_ini("preset = custom\nfullscreen_resolution = 1920x1080\n");
    hostopt_reload();
    o->fullscreen_res = 2560 << 16 | 1440;  /* the player's own choice, kept ... */
    hostopt_session_note();
    o->fullscreen_res = 1280 << 16 | 720;   /* ... then back to the variable's value (N7) */
    hostopt_session_note();
    {
        int flag = hostopt_session_flag(&o->fullscreen_res);
        CHECK_EQ(flag, 1);
        o->fullscreen_res = 3840 << 16 | 2160;
        hostopt_session_note();
        o->fullscreen_res = 1280 << 16 | 720;
        hostopt_session_restore(&o->fullscreen_res, flag);
    }
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("fullscreen_resolution = 1280x720"));
    env("ILLBLEED_FULLSCREEN_RESOLUTION", NULL);

    /* reserved keys (F1, F5, F9, F12) are never bound from the file, as in the menu */
    load_ini("preset = original\nkey_action = F9, E\nkey_map = F5\n");
    CHECK(!kbm_bind_has(o->kb[KA_ACTION], 0x78));
    CHECK(kbm_bind_has(o->kb[KA_ACTION], 'E'));
    CHECK_EQ(o->kb[KA_MAP], kbm_default_bind[KA_MAP]);   /* only reserved keys: the line is ignored */
    for (int a = 0; a < KA_COUNT; a++)
        for (int s = 0; s < KBM_SLOTS; s++) CHECK(!kbm_key_reserved(kbm_bind_get(o->kb[a], s)));

    /* developer mode: off by default; --dev > ILLBLEED_DEVELOPER_MENU > the ini > default */
    load_ini("preset = original\n");
    CHECK(!hostopt_developer());
    CHECK(!strcmp(hostopt_developer_source(), "default"));
    load_ini("preset = original\ndeveloper_menu = 1\n");
    CHECK(hostopt_developer());
    CHECK(!strcmp(hostopt_developer_source(), "illbleed.ini"));
    CHECK_EQ(o->preset, PRESET_ORIGINAL);   /* not a preset option */
    env("ILLBLEED_DEVELOPER_MENU", "0");    /* the variable wins over the file ... */
    hostopt_reload();
    CHECK(!hostopt_developer());
    CHECK(!strcmp(hostopt_developer_source(), "ILLBLEED_DEVELOPER_MENU"));
    hostopt_set_dev_flag(1);                /* ... and --dev over both */
    CHECK(hostopt_developer());
    CHECK(!strcmp(hostopt_developer_source(), "--dev"));
    hostopt_reload();                       /* the flag outlives a reload */
    CHECK(hostopt_developer());
    /* saving keeps the file's own value: neither the flag nor the variable is written */
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("developer_menu = 1"));
    hostopt_set_dev_flag(0);
    env("ILLBLEED_DEVELOPER_MENU", "1");
    load_ini("preset = original\n");
    CHECK(hostopt_developer());
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("developer_menu = 0"));
    {   /* bug reports: the line says what is in effect and why */
        static char buf[16384];
        hostopt_format_active(buf, sizeof buf);
        CHECK(strstr(buf, "developer_menu = 1    # developer mode on (ILLBLEED_DEVELOPER_MENU)") != NULL);
    }
    /* the Settings switch (Help > Advanced): sets what is in effect, saves
     * it, off even from --dev */
    CHECK_EQ(hostopt_developer_set(0), 0);
    CHECK(!hostopt_developer());
    CHECK(file_has("developer_menu = 0"));
    CHECK(!strcmp(hostopt_developer_source(), "Settings"));
    env("ILLBLEED_DEVELOPER_MENU", NULL);
    CHECK_EQ(hostopt_developer_set(1), 1);
    CHECK(file_has("developer_menu = 1"));
    hostopt_reload();
    CHECK(hostopt_developer());
    CHECK(!strcmp(hostopt_developer_source(), "illbleed.ini"));
    CHECK_EQ(hostopt_developer_set(0), 0);
    CHECK(!hostopt_developer());
    CHECK(file_has("developer_menu = 0"));
    CHECK(!strcmp(hostopt_developer_source(), "Settings"));
    hostopt_set_dev_flag(1);
    CHECK_EQ(hostopt_developer_set(0), 0);
    CHECK(!hostopt_developer());
    CHECK_EQ(hostopt_developer_set(1), 1);
    CHECK(file_has("developer_menu = 1"));
    hostopt_reload();
    CHECK(hostopt_developer());
    CHECK(!strcmp(hostopt_developer_source(), "illbleed.ini"));
    /* review round 5: while a display change waits for Keep the switch is
     * not saved at once (the overlay saves it on close) */
    CHECK_EQ(hostopt_developer_set_unsaved(0), 0);
    CHECK(!hostopt_developer());
    CHECK(file_has("developer_menu = 1"));   /* the file as it was */
    CHECK_EQ(hostopt_save(), 0);             /* Settings closed */
    CHECK(file_has("developer_menu = 0"));
    load_ini("preset = original\n");
    CHECK(!hostopt_developer());

    /* quick saves (F5 / F9): Original off, Enhanced on; a player's custom ini
     * from before the option (no quick_saves key) keeps them on */
    load_ini("preset = original\n");
    CHECK_EQ(o->quick_saves, 0);
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    load_ini("preset = enhanced\n");
    CHECK_EQ(o->quick_saves, 1);
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    load_ini("preset = custom\naspect = 16:9\nfreecam = 1\n");   /* the owner's kind of ini */
    CHECK_EQ(o->quick_saves, 1);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("quick_saves = 1"));
    load_ini("preset = custom\naspect = 16:9\nquick_saves = 0\n");   /* chosen off: kept off */
    CHECK_EQ(o->quick_saves, 0);
    CHECK_EQ(hostopt_save(), 0);
    hostopt_reload();
    CHECK_EQ(o->quick_saves, 0);
    CHECK(file_has("quick_saves = 0"));
    load_ini("preset = original\nquick_saves = 1\n");   /* Original with them on: Custom */
    CHECK_EQ(o->quick_saves, 1);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    env("ILLBLEED_QUICK_SAVES", "0");   /* the variable wins, and is not written */
    load_ini("preset = custom\naspect = 16:9\n");
    CHECK_EQ(o->quick_saves, 0);
    CHECK(hostopt_env_set("quick_saves"));
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("quick_saves = 1"));
    env("ILLBLEED_QUICK_SAVES", "1");
    load_ini(NULL);   /* first launch (Original values) with the variable: on */
    CHECK_EQ(o->quick_saves, 1);
    env("ILLBLEED_QUICK_SAVES", NULL);
    env("ILLBLEED_INI", "none");   /* tests and repros: Original, off */
    hostopt_reload();
    CHECK_EQ(o->quick_saves, 0);

    /* menu sounds (ui_sound.h): Enhanced on, Original off; a custom ini from
     * before the option (no key) keeps them off; ILLBLEED_MENU_SOUNDS wins */
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "menu_sounds"), 1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "menu_sounds"), 0);
    load_ini("preset = enhanced\n");
    CHECK_EQ(o->menu_sounds, 1);
    load_ini("preset = original\n");
    CHECK_EQ(o->menu_sounds, 0);
    load_ini("preset = custom\naspect = 16:9\nfreecam = 1\n");
    CHECK_EQ(o->menu_sounds, 0);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    load_ini("preset = custom\naspect = 16:9\nmenu_sounds = 1\n");
    CHECK_EQ(o->menu_sounds, 1);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("menu_sounds = 1"));
    hostopt_reload();
    CHECK_EQ(o->menu_sounds, 1);
    load_ini("preset = original\nmenu_sounds = 1\n");   /* Original with them on: Custom */
    CHECK_EQ(o->menu_sounds, 1);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    load_ini("preset = enhanced\nmenu_sounds = 0\n");   /* Enhanced with them off: Custom */
    CHECK_EQ(o->menu_sounds, 0);
    CHECK_EQ(o->preset, PRESET_CUSTOM);
    hostopt_preset_choose(PRESET_ENHANCED);
    CHECK_EQ(o->menu_sounds, 1);
    hostopt_preset_choose(PRESET_ORIGINAL);
    CHECK_EQ(o->menu_sounds, 0);
    env("ILLBLEED_MENU_SOUNDS", "1");
    load_ini("preset = original\n");
    CHECK_EQ(o->menu_sounds, 1);
    env("ILLBLEED_MENU_SOUNDS", NULL);

    /* Max money: an assist, off in both presets and in a custom ini without
     * the key, guest-changing, listed in bug reports (hostopt_assists_on,
     * settings.txt); ILLBLEED_CHEAT_MONEY overrides the file and is not written */
    CHECK_EQ(o->cheat_money, 0);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "cheat_money"), -1);
    CHECK_EQ(hostopt_preset_value(PRESET_ORIGINAL, "cheat_money"), -1);
    load_ini("preset = enhanced\n");
    CHECK_EQ(o->cheat_money, 0);
    load_ini("preset = original\n");
    CHECK_EQ(o->cheat_money, 0);
    load_ini("preset = custom\naspect = 16:9\nfreecam = 1\n");
    CHECK_EQ(o->cheat_money, 0);
    CHECK(!hostopt_assists_on());
    o->cheat_money = 1;
    hostopt_preset_touch();
    CHECK_EQ(o->preset, PRESET_CUSTOM);   /* an assist never changes the mode */
    CHECK(hostopt_assists_on());
    CHECK(hostopt_guest_modified());
    {
        char buf[16384];
        hostopt_format_active(buf, sizeof buf);
        CHECK(strstr(buf, "cheat_money = 1") != NULL);
    }
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("cheat_money = 1"));
    hostopt_reload();
    CHECK_EQ(o->cheat_money, 1);
    hostopt_preset_apply(PRESET_ENHANCED);   /* presets leave assists as they are */
    CHECK_EQ(o->cheat_money, 1);
    hostopt_preset_apply(PRESET_ORIGINAL);
    CHECK_EQ(o->cheat_money, 1);
    hostopt_vanilla();
    CHECK_EQ(o->cheat_money, 0);
    env("ILLBLEED_CHEAT_MONEY", "1");   /* the variable wins over the file ... */
    load_ini("preset = original\ncheat_money = 0\n");
    CHECK_EQ(o->cheat_money, 1);
    CHECK(hostopt_env_set("cheat_money"));
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("cheat_money = 0"));   /* ... and is not written */
    env("ILLBLEED_CHEAT_MONEY", "0");
    load_ini("preset = custom\ncheat_money = 1\n");
    CHECK_EQ(o->cheat_money, 0);
    env("ILLBLEED_CHEAT_MONEY", NULL);
    env("ILLBLEED_INI", "none");   /* tests and repros: off */
    hostopt_reload();
    CHECK_EQ(o->cheat_money, 0);
    /* the value held: the game's own maximum, only while a stage is loaded and
     * the money is one the game could hold (sub_8C055D08 clamps to 0..99,999,999) */
    CHECK_EQ(cheats_money_target(391320, 1), 99999999);
    CHECK_EQ(cheats_money_target(0, 1), 99999999);
    CHECK_EQ(cheats_money_target(99999649, 1), 99999999);   /* after a purchase */
    CHECK_EQ(cheats_money_target(99999999, 1), 99999999);   /* already there: no write */
    CHECK_EQ(cheats_money_target(391320, 0), 391320);       /* no stage loaded (title, menus) */
    CHECK_EQ(cheats_money_target(-5, 1), -5);               /* not a value the game holds */
    CHECK_EQ(cheats_money_target(100000000, 1), 100000000);

    /* ---- Horror Monitor assist: what turning it off takes back ---- */
    {
        int owned = 0;
        /* on, a stage loaded, no monitor: the assist gives it and owns it */
        CHECK_EQ(cheats_monitor_count(1, 1, 0, 0, &owned), 1);
        CHECK_EQ(owned, 1);
        CHECK_EQ(cheats_monitor_count(1, 1, 1, 0, &owned), 1);   /* held: no write */
        CHECK_EQ(owned, 1);
        /* off in the monitor view: waits; then taken back */
        CHECK_EQ(cheats_monitor_count(0, 1, 1, 1, &owned), 1);
        CHECK_EQ(owned, 1);
        CHECK_EQ(cheats_monitor_count(0, 1, 1, 0, &owned), 0);
        CHECK_EQ(owned, 0);
        CHECK_EQ(cheats_monitor_count(0, 1, 0, 0, &owned), 0);   /* off afterwards: nothing */
        /* the game's own pick-up with the assist on (count 1 -> 2 under the raised
         * maximum): found, so turning off keeps it */
        owned = 0;
        CHECK_EQ(cheats_monitor_count(1, 1, 0, 0, &owned), 1);
        CHECK_EQ(cheats_monitor_count(1, 1, 2, 0, &owned), 1);
        CHECK_EQ(owned, 0);
        CHECK_EQ(cheats_monitor_count(0, 1, 1, 0, &owned), 1);
        /* found before the assist was switched on (count already 1): kept */
        owned = 0;
        CHECK_EQ(cheats_monitor_count(1, 1, 1, 0, &owned), 1);
        CHECK_EQ(cheats_monitor_count(0, 1, 1, 0, &owned), 1);
        /* the game took it (attraction start, soft reset, new game): forgotten;
         * no stage loaded (title): nothing written */
        owned = 0;
        CHECK_EQ(cheats_monitor_count(1, 1, 0, 0, &owned), 1);
        CHECK_EQ(cheats_monitor_count(1, 0, 0, 0, &owned), 0);
        CHECK_EQ(owned, 0);
        CHECK_EQ(cheats_monitor_count(1, 0, 1, 0, &owned), 1);
        /* given again in the next stage, then off at the title: taken back */
        CHECK_EQ(cheats_monitor_count(1, 1, 0, 0, &owned), 1);
        CHECK_EQ(cheats_monitor_count(0, 0, 1, 0, &owned), 0);
        /* off with a count the game changed (not 1): forgotten, never written */
        owned = 1;
        CHECK_EQ(cheats_monitor_count(0, 1, 2, 0, &owned), 2);
        CHECK_EQ(owned, 0);
    }

    /* ---- display gamma (calibration): the curve ---- */
    {
        uint8_t lut[256], prev[256];
        hostopt_gamma_lut(GAMMA_DEFAULT, lut);
        int ident = 1;
        for (int k = 0; k < 256; k++) ident &= lut[k] == k;
        CHECK(ident);                                  /* 1.00: the identity */
        int mono = 1, ends = 1, order = 1, bright = 1, dark = 1;
        for (int g = GAMMA_MIN; g <= GAMMA_MAX; g++) {
            hostopt_gamma_lut(g, lut);
            ends &= lut[0] == 0 && lut[255] == 255;   /* black stays black, nothing clips */
            for (int k = 1; k < 256; k++) mono &= lut[k] >= lut[k - 1];
            if (g > GAMMA_DEFAULT)
                for (int k = 0; k < 256; k++) bright &= lut[k] >= k;
            if (g < GAMMA_DEFAULT)
                for (int k = 0; k < 256; k++) dark &= lut[k] <= k;
            if (g > GAMMA_MIN)
                for (int k = 0; k < 256; k++) order &= lut[k] >= prev[k];   /* more gamma: never darker */
            memcpy(prev, lut, sizeof lut);
        }
        CHECK(mono);
        CHECK(ends);
        CHECK(bright);
        CHECK(dark);
        CHECK(order);
        hostopt_gamma_lut(150, lut);                   /* out = 255 * (in / 255)^(1 / 1.5) */
        CHECK_EQ(lut[12], 33);                         /* 255 * (12/255)^(2/3) = 33.2 */
        CHECK_EQ(lut[128], 161);                       /* 161.06 */
        hostopt_gamma_lut(70, lut);
        CHECK_EQ(lut[128], 95);                        /* 255 * (128/255)^(1/0.7) = 95.3 */
        uint8_t a[256], b[256];
        hostopt_gamma_lut(10, a);                      /* out of range: clamped */
        hostopt_gamma_lut(GAMMA_MIN, b);
        CHECK(!memcmp(a, b, 256));
        hostopt_gamma_lut(999, a);
        hostopt_gamma_lut(GAMMA_MAX, b);
        CHECK(!memcmp(a, b, 256));
    }
    /* ---- gamma and stick_camera_sensitivity: keys, defaults, presets ---- */
    env("ILLBLEED_GAMMA", NULL);
    env("ILLBLEED_STICK_CAMERA_SENSITIVITY", NULL);
    env("ILLBLEED_FREECAM_SPEED", NULL);
    load_ini(NULL);                                    /* first launch */
    CHECK_EQ(o->gamma, 100);
    CHECK_EQ(g_present_gamma, 100);
    CHECK_EQ(o->stick_cam_sens, 100);
    load_ini("preset = enhanced\n");
    CHECK_EQ(o->gamma, 100);
    CHECK_EQ(o->stick_cam_sens, 100);
    load_ini("preset = original\n");
    CHECK_EQ(o->gamma, 100);
    load_ini("preset = custom\nvolume = 50\n");        /* a Custom ini without the keys */
    CHECK_EQ(o->gamma, 100);
    CHECK_EQ(o->stick_cam_sens, 100);
    load_ini("volume = 50\n");                         /* no preset key (an older build's) */
    CHECK_EQ(o->gamma, 100);
    /* the fight aim's mouse speed and edge turn: their own keys, clamped, not preset options */
    env("ILLBLEED_COMBAT_MOUSE_SENS", NULL);
    env("ILLBLEED_COMBAT_EDGE_TURN", NULL);
    load_ini("mouse_sensitivity = 70\n");
    CHECK_EQ(o->combat_mouse_sens, 20);
    CHECK_EQ(o->combat_edge_turn, 1);
    load_ini("preset = original\ncombat_mouse_sensitivity = 90\ncombat_edge_turn = 0\n");
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK_EQ(o->mouse_sens, 40);
    CHECK_EQ(o->combat_mouse_sens, 90);
    CHECK_EQ(o->combat_edge_turn, 0);
    CHECK(hostopt_preset_match(PRESET_ORIGINAL));
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("combat_mouse_sensitivity = 90"));
    CHECK(file_has("combat_edge_turn = 0"));
    load_ini("combat_mouse_sensitivity = 900\n");
    CHECK_EQ(o->combat_mouse_sens, 200);
    /* not preset options: a calibrated gamma or a sensitivity keeps Original / Enhanced */
    load_ini("preset = original\ngamma = 1.35\nstick_camera_sensitivity = 2.5\n");
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK_EQ(o->gamma, 135);
    CHECK_EQ(g_present_gamma, 135);
    CHECK_EQ(o->stick_cam_sens, 250);
    CHECK(!hostopt_guest_modified());                  /* neither changes the guest */
    hostopt_preset_choose(PRESET_ENHANCED);
    CHECK_EQ(o->gamma, 135);                           /* presets leave them as they are */
    CHECK_EQ(o->stick_cam_sens, 250);
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    CHECK(hostopt_preset_match(PRESET_ENHANCED));
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "gamma"), -1);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "stick_camera_sensitivity"), -1);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "freecam_speed"), -1);
    hostopt_preset_choose(PRESET_ORIGINAL);
    CHECK_EQ(o->gamma, 135);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("gamma = 1.35"));
    CHECK(file_has("stick_camera_sensitivity = 2.50"));
    CHECK(file_has("preset = original"));
    hostopt_reload();
    CHECK_EQ(o->gamma, 135);
    CHECK_EQ(o->stick_cam_sens, 250);
    /* parsing and the ranges */
    load_ini("gamma = 0.6\nstick_camera_sensitivity = 0.25\n");
    CHECK_EQ(o->gamma, 60);
    CHECK_EQ(o->stick_cam_sens, 25);
    load_ini("gamma = 9\nstick_camera_sensitivity = 0.1\n");   /* clamped */
    CHECK_EQ(o->gamma, 180);
    CHECK_EQ(o->stick_cam_sens, 25);
    load_ini("gamma = 0.1\nstick_camera_sensitivity = 7\n");
    CHECK_EQ(o->gamma, 60);
    CHECK_EQ(o->stick_cam_sens, 300);
    load_ini("gamma = 1.15\n");                        /* 1.15 * 100 = 114.99...: rounded */
    CHECK_EQ(o->gamma, 115);
    load_ini("gamma = bright\n");                      /* not a number: ignored, the default */
    CHECK_EQ(o->gamma, 100);
    /* the old key freecam_speed (percent) is still read, clamped to 0.25x */
    load_ini("freecam_speed = 150\n");
    CHECK_EQ(o->stick_cam_sens, 150);
    load_ini("freecam_speed = 10\n");
    CHECK_EQ(o->stick_cam_sens, 25);
    load_ini("freecam_speed = 150\nstick_camera_sensitivity = 0.5\n");   /* the later line wins */
    CHECK_EQ(o->stick_cam_sens, 50);
    load_ini("preset = enhanced\nfreecam_speed = 200\n");   /* no longer a preset option: stays Enhanced */
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    CHECK_EQ(o->stick_cam_sens, 200);
    /* the variables */
    env("ILLBLEED_GAMMA", "1.5");
    env("ILLBLEED_STICK_CAMERA_SENSITIVITY", "0.75");
    load_ini("preset = original\ngamma = 1.2\n");
    CHECK_EQ(o->gamma, 150);
    CHECK_EQ(g_present_gamma, 150);
    CHECK_EQ(o->stick_cam_sens, 75);
    CHECK_EQ(o->preset, PRESET_ORIGINAL);
    CHECK(hostopt_env_set("gamma"));
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("gamma = 1.20"));                   /* the variable is not written */
    {
        char buf[8192];
        hostopt_format_active(buf, sizeof buf);
        CHECK(strstr(buf, "gamma = 1.50    # set by ILLBLEED_GAMMA") != NULL);
    }
    env("ILLBLEED_GAMMA", NULL);
    env("ILLBLEED_STICK_CAMERA_SENSITIVITY", NULL);
    env("ILLBLEED_FREECAM_SPEED", "250");              /* the old variable too */
    load_ini("preset = original\n");
    CHECK_EQ(o->stick_cam_sens, 250);
    env("ILLBLEED_FREECAM_SPEED", NULL);
    env("ILLBLEED_INI", "none");
    hostopt_reload();
    CHECK_EQ(o->gamma, 100);
    CHECK_EQ(g_present_gamma, 100);

    /* the whole file replaced at once (Yuki no Hi 0.4.0): no .tmp left after a
     * save; a save that cannot write (no such folder) returns -1 and leaves
     * nothing; the crash guard's rewrite keeps the other lines */
    {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "%s.tmp", INI);
        load_ini("preset = enhanced\n");
        o->gamma = 130;
        hostopt_session_note();
        CHECK_EQ(hostopt_save(), 0);
        CHECK(file_has("gamma = 1.30"));
        FILE *t = fopen(tmp, "r");
        CHECK(t == NULL);
        if (t) fclose(t);
        CHECK_EQ(hostopt_save_renderer_state(), 0);
        CHECK(file_has("gamma = 1.30"));
        CHECK(file_has("vulkan_crashed = 0"));
        t = fopen(tmp, "r");
        CHECK(t == NULL);
        if (t) fclose(t);
        env("ILLBLEED_INI", "no_such_folder_test_settings/illbleed.ini");
        hostopt_reload();
        CHECK(hostopt_first_launch());
        CHECK_EQ(hostopt_save(), -1);
        CHECK_EQ(hostopt_save_renderer_state(), -1);
        t = fopen("no_such_folder_test_settings/illbleed.ini.tmp", "r");
        CHECK(t == NULL);
        if (t) fclose(t);
        env("ILLBLEED_INI", "none");
        hostopt_reload();
    }
    /* pad_quick_chord (Back + RB / LB quick save / load): off by default, in
     * no preset, kept through a preset change, read from the file and the
     * variable, written back */
    load_ini(NULL);
    CHECK_EQ(o->pad_quick_chord, 0);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "pad_quick_chord"), -1);
    load_ini("preset = enhanced\npad_quick_chord = 1\n");
    CHECK_EQ(o->pad_quick_chord, 1);
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    hostopt_preset_choose(PRESET_ORIGINAL);
    CHECK_EQ(o->pad_quick_chord, 1);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("pad_quick_chord = 1"));
    load_ini("pad_quick_chord = 0\n");
    CHECK_EQ(o->pad_quick_chord, 0);
    env("ILLBLEED_PAD_QUICK_CHORD", "1");
    hostopt_reload();
    CHECK_EQ(o->pad_quick_chord, 1);
    CHECK(hostopt_env_set("pad_quick_chord"));
    env("ILLBLEED_PAD_QUICK_CHORD", NULL);
    load_ini("pad_quick_chord = 7\n");   /* out of range: clamped to on */
    CHECK_EQ(o->pad_quick_chord, 1);

    /* ff_audio (Sound while fast-forwarding): muted by default, in no
     * preset, kept through a preset change, read as muted / on (or 0 / 1)
     * from the file and the variable, written back by name */
    load_ini(NULL);
    CHECK_EQ(o->ff_audio, FFAUDIO_MUTED);
    CHECK_EQ(hostopt_preset_value(PRESET_ENHANCED, "ff_audio"), -1);
    load_ini("preset = enhanced\nff_audio = on\n");
    CHECK_EQ(o->ff_audio, FFAUDIO_ON);
    CHECK_EQ(o->preset, PRESET_ENHANCED);
    hostopt_preset_choose(PRESET_ORIGINAL);
    CHECK_EQ(o->ff_audio, FFAUDIO_ON);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("ff_audio = on"));
    load_ini("ff_audio = muted\n");
    CHECK_EQ(o->ff_audio, FFAUDIO_MUTED);
    load_ini("ff_audio = 1\n");
    CHECK_EQ(o->ff_audio, FFAUDIO_ON);
    load_ini("ff_audio = loud\n");   /* not a name: the default */
    CHECK_EQ(o->ff_audio, FFAUDIO_MUTED);
    env("ILLBLEED_FF_AUDIO", "on");
    hostopt_reload();
    CHECK_EQ(o->ff_audio, FFAUDIO_ON);
    CHECK(hostopt_env_set("ff_audio"));
    env("ILLBLEED_FF_AUDIO", NULL);
    load_ini(NULL);
    CHECK_EQ(hostopt_save(), 0);
    CHECK(file_has("ff_audio = muted"));

    /* a custom ini without a preset option newer than it: Enhanced's value
     * when the ini is mostly Enhanced (it has at least half of the preset
     * options where the presets differ, more of those at Enhanced's value
     * than at Original's), else the default; a key the ini has never changes.
     * D2's presets (the owner's: a saved Enhanced with a few changes). */
    {
        int game = g_sh4rt_game;
        g_sh4rt_game = SH4RT_GAME_D2;
        load_ini("preset = enhanced\nfast_loading = 0\n");   /* custom: one option at Original's (run_full_tilt until D2 dropped it) */
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        CHECK_EQ(hostopt_save(), 0);
        CHECK(file_has("preset = custom"));
        CHECK(file_has("menu_sounds = 1"));
        drop_key("menu_sounds");          /* as if this build had added them */
        drop_key("map_item_opens_map");
        CHECK(!file_has("menu_sounds"));
        hostopt_reload();
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        CHECK_EQ(o->menu_sounds, 1);          /* Enhanced's */
        CHECK_EQ(o->map_item_opens_map, 1);   /* Enhanced's (D2's own) */
        CHECK_EQ(o->fast_loading, 0);         /* the ini's own, kept */
        CHECK_EQ(o->d2_movement, 1);
        /* mostly Original: the default */
        load_ini("preset = original\nfreecam = 1\n");
        CHECK_EQ(o->preset, PRESET_CUSTOM);
        CHECK_EQ(hostopt_save(), 0);
        drop_key("menu_sounds");
        hostopt_reload();
        CHECK_EQ(o->menu_sounds, 0);
        CHECK_EQ(o->freecam, 1);
        /* a sparse ini (fewer than half of them): the default, as before */
        load_ini("preset = custom\naspect = 16:9\nfreecam = 1\nmovement = 1\n");
        CHECK_EQ(o->menu_sounds, 0);
        /* the variable still wins */
        load_ini("preset = enhanced\nfast_loading = 0\n");
        CHECK_EQ(hostopt_save(), 0);
        drop_key("menu_sounds");
        env("ILLBLEED_MENU_SOUNDS", "0");
        hostopt_reload();
        CHECK_EQ(o->menu_sounds, 0);
        env("ILLBLEED_MENU_SOUNDS", NULL);
        g_sh4rt_game = game;
    }

    remove(INI);
    printf("test_settings: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
