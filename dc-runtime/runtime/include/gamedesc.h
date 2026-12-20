/* What the shared menus need to know about the game: the wordmark and its
 * accent colour, the area a quick save was made in, and the game's own
 * options for the quick menu's small submenu.  The quick menu
 * (overlay_quickmenu.cpp) never names a game: each game has a descriptor
 * (game_illbleed.c, game_d2.c) and gamedesc.c hands out the running game's
 * (game.h g_sh4rt_game), so the menu is reused as it is. */
#ifndef GAMEDESC_H
#define GAMEDESC_H

#include <stddef.h>
#include <stdint.h>

#include "kbm.h"   /* kbm_game */
#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* the wordmark, drawn tracked in two colours (0xRRGGBB): word_a then word_b */
    const char *word_a, *word_b;
    uint32_t col_a, col_b;
    const char *version;   /* under the wordmark ("" when unknown) */
    /* the quick menu's accent (the rail, the triangle, the sliders, the
     * switches) and the triangle's lighter half, 0xRRGGBB; 0: Settings' own
     * (orange, and its light 0xFF8A4C) */
    uint32_t accent, accent_hi;
} game_desc;
const game_desc *game_desc_get(void);

/* the area the player is in, for a quick save's label (the quick menu's Quick
 * load list); "" when unknown, short (a few words).  Called on the emulation
 * thread when a quick save is asked for; must only read guest state. */
void game_area_name(sh4_ctx *c, char *out, size_t cap);

/* the quick menu's "Camera / movement" submenu: options of the game's.
 * value: the option (non-zero on); shown_inverted: the row shows the
 * option's opposite (an option stored as "not flipped"); changed: after the
 * player flipped it (may be NULL).  choices / nchoices (optional): a choice of
 * nchoices named values (*value 0..nchoices-1) in place of On / Off; A and
 * Right step to the next (wrapping).  Returns the count. */
typedef struct {
    const char *label;
    int *value;
    int shown_inverted;
    void (*changed)(void);
    const char *const *choices;
    int nchoices;
} game_toggle;
int game_quick_toggles(const game_toggle **out);

/* Esc belongs to the game right now (D2: a scene's fast-forward, a movie's
 * skip), so the quick menu does not open on it; Back still opens it */
int game_esc_for_game(void);
/* the pad's LB is the game's own button now (game_desc_ops pad_lb_game) */
int game_pad_lb_game(void);
/* what the pad's LB / RB (XB_LB / XB_RB) give now in place of their mapping
 * (a DCB_*), or -1 (game_desc_ops pad_shoulder) */
int game_pad_shoulder(int xb);

/* The game's assists (options that change how the game plays): one table
 * that Settings' Assists page and the quick menu's Assists column both draw,
 * so a new entry shows in both.  label, key (the ini key) and desc are
 * Settings'; line is the quick menu's one-line description under the row.
 * value: the option, non-zero while the assist is active (what bug reports
 * record; any one makes the quick menu's row read "Assists · On");
 * shown_inverted: the switch shows its opposite (Settings' "Random
 * encounters" is on while no_encounters is 0).
 * Returns the count (0: the game has none in the table; the quick menu then
 * has no Assists row). */
typedef struct {
    const char *label, *key, *desc, *line;
    int *value;
    int shown_inverted;
} game_assist;
int game_assists(const game_assist **out);
int game_assists_on(void);   /* how many are active */

/* ---- the hardware model a game runs on (docs/RUNTIME_SPLIT.md) ----
 * The default is the console as the probe discs measured it.  A game that
 * was released on an older model keeps it, so its golden hashes and save
 * states stay as released. */
typedef struct {
    /* STILLBLEED's released model (Illbleed): the nominal 27 MHz VGA field,
     * no console power-on PVR values, TA_NEXT_OPB_INIT as a byte address,
     * render-done after a fixed delay (no render-done tail in save states),
     * GD-ROM commands queued (ReqCmd accepts while busy), the watchdog off by
     * default.  0: the console's (d2.md "Final fix list") */
    unsigned char released_model;
    /* the guest's TA parameter stream depends on the host's aspect (D2: its
     * widescreen culls a wider view): TA_ITP_CURRENT stays at TA_ISP_BASE and
     * the render-done time comes from the tile count alone, so the game
     * cannot see the aspect */
    unsigned char ta_follows_aspect;
    /* a one-shot (LPCTL 0) clears its KYONB when it ends (D2's driver never
     * clears it; MAME's AICA does this; unconfirmed on hardware) */
    unsigned char aica_oneshot_clears_kyonb;
    /* STILLBLEED's released sound CPU and AICA (Illbleed): the "current"
     * ARM7 cost model (about 8x the console's speed), a FIQ at interrupt
     * level 0, the timer registers reading back their count, and the SH-4
     * seeing the AICA in 32-sample batches.  0: the console's (probe disc 10,
     * hardware-probes.md "Probe disc 10 on hardware"): the hardware ARM7 cost
     * model, no FIQ at level 0, timers reading 0, and the AICA brought up to
     * the SH-4's time at each of its register accesses.  ILLBLEED_ARM_COST=
     * current / hw still picks the cost model alone. */
    unsigned char aica_released_model;
} game_hw;

/* Strings the shared screens show (Settings, the start screen, the first
 * launch, bug reports, the window); NULL where noted means the shared text */
typedef struct {
    const char *id;            /* "illbleed", "d2", "other": overlay_game.cpp's page sets, logs */
    const char *product;       /* the build's name: "STILLBLEED" (reports, Settings' About) */
    const char *window_title;  /* NULL: "<product> <version>" */
    const char *game_name;     /* the game: "Illbleed", "D2" ("game's" when unknown) */
    const char *quit_question; /* "Quit STILLBLEED?" */
    const char *about;         /* the start screen's line under the wordmark */
    const char *notice;        /* Settings > Help > About's disclaimer */
    const char *mode_lines[3]; /* Settings' Original / Enhanced / Custom lines (NULL: the shared ones) */
    const char *prompt_lines[2];   /* the first launch's Original / Enhanced lines */
    const char *calibrate_desc;    /* Settings > Display > brightness */
    const char *limiter_desc;      /* Settings > Audio > Look-ahead limiter */
    const char *indicator_desc;    /* Settings > Saves > Quick save / load indicator */
    const char *gameplay_desc;     /* the Gameplay tab's one-line description (NULL: the shared one) */
    const char *disc_product, *disc_version;   /* IP.BIN of the game's disc ("" when unknown) */
    const char *issue_repo;    /* GitHub owner/repo for the bug report's issue form; NULL: none */
    unsigned char window_icon_from_save;   /* the window's icon is the VMU save icon read from the boot file */
    unsigned char save_icon_vms;           /* that icon is found by its VMS header (saveicon.c), not setup's locator */
    /* the release's file names, as its installer writes them (tools/setup
     * product.h; a game's config/<game>/package.json); NULL: STILLBLEED's
     * (code review D2-2 N12).  stub_exe: the release's top-level exe
     * ("STILLBLEED.exe"); setup_exe: the builder in setup\
     * ("stillbleed-setup.exe"); data_name: disc 1's
     * installed game data in game\data ("illbleed.sbd", "d2-disc1.sbd") */
    const char *stub_exe, *setup_exe, *data_name;
    /* the in-game updater's GitHub owner/repo: NULL STILLBLEED's
     * (STILLBLEED_GITHUB_REPO); "": the game is not updated from inside (the
     * updater treats every copy as one to update by hand) */
    const char *update_repo;
    /* the brightness calibration screen's line under its title; NULL:
     * STILLBLEED's ("Illbleed is a very dark game made for CRT televisions ...") */
    const char *calibrate_screen;
    /* the assists notice's first sentence (before "Switched on now: ...");
     * NULL: STILLBLEED's ("These options alter Illbleed's original gameplay
     * and balance.") */
    const char *assists_notice;
    /* the release zip, for the in-game updater: its name is
     * "<zip_prefix>-v<version>-Windows-x64.zip" and everything in it is under
     * the folder zip_dir (the package descriptor's zip_prefix and dir);
     * NULL: "STILLBLEED" for both */
    const char *zip_prefix, *zip_dir;
    /* the files the game writes (no colon or other character Windows refuses
     * in them); NULL: the runtime's first names, STILLBLEED's: illbleed.ini,
     * illbleed_pipelines.bin, .ilbstate, %LOCALAPPDATA%\\illbleed-recomp.  A game
     * with names of its own still finds files with the first names
     * (oldnames.c: copied to the new name, the old file stays).
     * local_dir: the folder under %LOCALAPPDATA% for what the game cannot
     * write beside itself.  Bug reports are <zip_prefix>-report-<time> */
    const char *ini_name, *pipelines_name, *state_ext, *local_dir;
} game_text;
/* the running game's game_text names with STILLBLEED's for NULL (never NULL) */
const char *game_stub_exe(void);
const char *game_setup_exe(void);
const char *game_data_name(void);
const char *game_update_repo(void);   /* "": none */
const char *game_product(void);       /* game_text product */
const char *game_zip_prefix(void);
const char *game_zip_dir(void);
const char *game_ini_name(void);        /* "illbleed.ini" */
const char *game_pipelines_name(void);  /* "illbleed_pipelines.bin" */
const char *game_state_ext(void);       /* ".ilbstate" */
const char *game_local_dir(void);       /* "illbleed-recomp" */
#define GAME_FIRST_INI "illbleed.ini"
#define GAME_FIRST_PIPELINES "illbleed_pipelines.bin"
#define GAME_FIRST_STATE_EXT ".ilbstate"
#define GAME_FIRST_LOCAL_DIR "illbleed-recomp"
/* oldnames.c: files with the first names, for a game with names of its own.
 * Each copy is written beside the new name and then renamed to it, never over
 * an existing file; the old file is never changed.
 * dst missing and src there: a copy (1), else 0 */
int oldname_copy(const char *dst, const char *src);
/* every quick save and slot in dir (*.ilbstate and its .thumb), once: a note
 * beside them then says so.  The count copied */
int oldname_states(const char *dir);

/* An Enhanced-preset entry of a game's own (settings.c): key as in the ini,
 * enhanced the value Enhanced gives it (Original: the option's default, or
 * `original` when has_original is set: an option on by default that Original
 * still turns off, as D2's snow_steps since 0.5.7; a start without an ini
 * takes Original's values, so only an ini without the key gets the default) */
typedef struct {
    const char *key;
    int enhanced;
    int has_original, original;
} game_preset;

/* ---- the descriptors (gamedesc.c picks the running game's) ----
 * Every game-specific behaviour the shared runtime needs goes through one of
 * these; shared files never compare game ids (tools/check_game_split.py). */
struct ss_io;   /* savestate.h */
typedef struct {
    const game_desc *desc;
    void (*area_name)(sh4_ctx *c, char *out, size_t cap);
    int (*quick_toggles)(const game_toggle **out);
    int (*esc_for_game)(void);   /* NULL: never */
    int (*assists)(const game_assist **out);   /* NULL: none in the table */
    const game_text *text;
    game_hw hw;
    /* entry hooks (config/<game>/hooks.txt -> sh4rt_hook): 1 when handled */
    int (*hook)(sh4_ctx *c, uint32_t addr);
    int (*hook_exit)(sh4_ctx *c, uint32_t addr);
    /* the controller on its way to the game (maple_input.c), port A..D:
     * pad_assists before an open menu idles it, pad_override after that and
     * before the recorder (recordings and bug reports hold its presses),
     * pad_view last (what the game sees, not recorded); cond is the port's
     * maple_cond (sh4rt.h) */
    void (*pad_assists)(sh4_ctx *c, int port, void *cond);
    void (*pad_override)(sh4_ctx *c, int port, void *cond);
    void (*pad_view)(sh4_ctx *c, int port, void *cond);
    void (*state_loaded)(sh4_ctx *c);   /* after a save state load (maple_input_state_loaded) */
    void (*safe_point)(sh4_ctx *c);     /* the safe point's entry, every frame (savestate.c) */
    /* the host-side assists at rest (their state as a load leaves it: no
     * camera offset, no look, no fast-forward), so a replay snapshot taken now
     * plays back as recorded (savestate.c roll_point); NULL: always */
    int (*host_at_rest)(sh4_ctx *c);
    void (*overlay_vblank)(sh4_ctx *c); /* once a vblank from the overlay (assists that act on the picture) */
    /* this render is all screen space (a 2D screen: kept 4:3 in widescreen) */
    int (*screen_space)(const sh4_ctx *c);
    /* the game's widescreen patch in pvr_display.c's save-state fields
     * (factor, known flag, written value; the same layout for every game);
     * get may leave *applied at the running factor.  NULL: zeros, nothing */
    void (*wide_state_get)(float *applied, int32_t *known, float *written);
    void (*wide_state_loaded)(sh4_ctx *c, float applied, int32_t known, float written);
    void (*wide_vblank)(sh4_ctx *c);   /* every vblank (pvr_vblank): the game's widescreen patch */
    /* a framebuffer render's zoom (NULL: 1) and whether the sides beside the
     * 4:3 centre are black (NULL: never); D2's cutscene zoom and scope */
    float (*render_zoom)(void);
    int (*pillar)(void);
    void (*ui_sound_start)(void);       /* the menu sounds' own source (NULL: ui_sound_game.c's) */
    /* the keyboard: the game's map is on screen (the mouse pans it); the
     * context binding is the fight's button now (1) or the explore button (0) */
    int (*kbm_on_map)(const uint8_t *ram);
    int (*kbm_combat)(const uint8_t *ram);
    /* the game's event lock (kbm.h KBM_LOCK_PAUSE: its pause screens; the
     * cursor capture) and its title screen now (titlereset.h TITLE_*: the
     * title's Start keys); NULL: 0 and TITLE_NONE */
    uint32_t (*kbm_event_lock)(const uint8_t *ram);
    int (*kbm_title)(const uint8_t *ram);
    /* the keyboard's own defaults, Settings labels and per-place layouts
     * (kbm.h kbm_game); NULL: STILLBLEED's */
    const kbm_game *kbm;
    /* a bug report's "Where:" line (after "Where: "): area, position and so
     * on; NULL: the area name (game_area_name) alone */
    void (*report_where)(sh4_ctx *c, char *out, size_t cap);
    /* settings.c: the game's own Enhanced entries, and an old ini value to
     * drop (1) when the file says Enhanced (the preset's value then stands) */
    const game_preset *presets;
    int npresets;
    int (*ini_migrate)(int file_preset, const int *field, int value);
    /* the game's soft reset to its title screen drives "Title screen"
     * (titlereset.c: Settings, the quick menu, T); 0: no such row (titlereset.c
     * reads Illbleed's mode words: in another game the row did nothing, then
     * said "Already going back" for ever: code review D-3) */
    unsigned char title_reset;
    /* the game's state for it as Illbleed's two words (titlereset.h TR_MODE /
     * TR_PHASE): mode 0 boot or title (phase 3 PRESS START, 4 its menu), 2 the
     * reset may be pressed, anything else not now; NULL: Illbleed's own words */
    void (*title_words)(sh4_ctx *c, uint32_t *mode, uint32_t *phase);
    /* 1: the pad's LB is the game's own button now, not its remapping (D2: the
     * map on foot, lb_map; riding the snowmobile 0, LB is L again); its presses
     * are read with hostopt_lb_game_held (hostopt.h).  It can change from poll
     * to poll.  Any thread; NULL: never */
    int (*pad_lb_game)(void);
    /* the DCB_* the shoulder button xb (XB_LB / XB_RB) gives now, ahead of
     * pad_lb_game and its mapping; -1: those (D2: the next target in a fight,
     * a step in the item and weapon lists).  It can change from poll to poll;
     * a button held across a change gives nothing until let go (hostpad.c).
     * Any thread; NULL: never */
    int (*pad_shoulder)(int xb);
    /* the game fast-forwards its cutscenes (spg_set_fast_forward; D2):
     * Settings > Audio shows "Sound while fast-forwarding" (hostopt ff_audio) */
    unsigned char cutscene_ff;
    /* settings.c: the shared options this game never reads (another game's:
     * D2 has no spot hints, no full-tilt running, no Illbleed assists ...),
     * ini keys, NULL-terminated; an old name of a listed option goes with it.
     * For this game they are not written to the ini nor a bug report's
     * settings.txt, not part of Original / Enhanced (matching ignores them),
     * and an ini or variable that has one is read and ignored: the option
     * keeps its default.  NULL: every option is the game's */
    const char *const *unused_options;
} game_desc_ops;
extern const game_desc_ops game_ops_illbleed;   /* game_illbleed.c */
extern const game_desc_ops game_ops_d2;         /* game_d2.c */
extern const game_desc_ops game_ops_other;      /* gamedesc.c: an unknown boot file (the probe discs) */
const game_desc_ops *game_ops(void);            /* the running game's */
const game_text *game_text_get(void);
const int *game_kbm_defaults(void);        /* the running game's default key bindings (KA_COUNT, packed) */
const char *game_kbm_label(int action);    /* ... and its name for an action in Settings */
int game_kbm_layout_version(void);         /* ... and the key_layout its ini writes */
/* the GDROM save-state section's automatic-swap fields, the same bytes for
 * every game (hle.c; d2_game.c keeps the swap) */
void game_disc_swap_state_io(struct ss_io *io);

#ifdef __cplusplus
}
#endif
#endif
