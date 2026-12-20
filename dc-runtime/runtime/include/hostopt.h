/* Host options, the in-game overlay menu, cheats, free camera and
 * trap-proximity rumble.  Everything here is new code kept out of the
 * device modules; those call the few hooks at the bottom.
 *
 * Settings (settings.c): defaults, then illbleed.ini next to the exe
 * (ILLBLEED_INI=<path> elsewhere, ILLBLEED_INI=none to ignore it), then the
 * environment variables, which always win.  Keys and their variables are
 * listed in settings.c.  Options that change what the guest does (cheats,
 * the free camera, full-tilt run) are "guest-changing" (logged at start-up;
 * Settings says "Assists on" while a cheat is on, and bug reports record
 * it; nothing is drawn over the game for it).  With every
 * option at its default (= the Original preset) nothing here touches guest
 * state.
 *
 * Overlay (overlay.cpp, overlay_vk.cpp, overlay_soft.cpp): Dear ImGui.  F1
 * or the pad's Back (pressed alone, on the press, padcombo.h) opens the
 * Settings screen; with developer mode on (hostopt_developer) Settings has a
 * Developer tab and Shift+F1 opens the developer menu.  While a menu is open
 * the game sees an idle pad and keyboard, and with a window the Settings
 * screen pauses the emulation (pvr_display.c).  The ImGui frame is built on the emulation thread (it
 * owns the window and pumps its messages at vblank) and a copy of its draw
 * data is handed to the Vulkan presenter thread, which draws it over the
 * picture in the swapchain image.  With Direct3D 11 presentation it is
 * rasterised in software into a premultiplied layer the presenter blends
 * over the picture (overlay_layer); with GDI, in software over the window
 * picture.  ILLBLEED_OVERLAY_TEST=<page|all>
 * (headless only) draws the open menu into the frame dumps instead.
 */
#ifndef HOSTOPT_H
#define HOSTOPT_H

#include "sh4.h"
#include "kbm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Dreamcast buttons a pad button can be mapped to (remapping) ---- */
enum {
    DCB_NONE, DCB_A, DCB_B, DCB_X, DCB_Y, DCB_START, DCB_UP, DCB_DOWN, DCB_LEFT, DCB_RIGHT,
    DCB_LTRIG, DCB_RTRIG, DCB_C, DCB_Z, DCB_D, DCB_COUNT
};
/* XInput buttons that can be remapped */
enum { XB_A, XB_B, XB_X, XB_Y, XB_LB, XB_RB, XB_START, XB_LTHUMB, XB_RTHUMB, XB_COUNT };
extern const char *const hostopt_dcb_names[DCB_COUNT];
extern const char *const hostopt_xb_names[XB_COUNT];

enum { TEXF_GAME = 0, TEXF_NEAREST = 1, TEXF_ANISO = 2 };
/* hud_filter: smooth = the game's filtering, as every other draw (Original);
 * sharp = bilinear 2D drawn about 1:1 is sampled as the native picture
 * scaled up (sharp bilinear: texel centres held, only the texel borders
 * blended over one target pixel), so text and the HUD stay crisp at a high
 * internal resolution and no neighbouring texel bleeds in at a tile's edge */
enum { HUDF_SMOOTH = 0, HUDF_SHARP = 1 };
/* save_indicator: a successful quick save / load shows the game's VMU save
 * icon above the Horror Monitor (orange border saved, purple loaded; the text
 * toast when the icon cannot be read from the boot file), the text toast, or
 * nothing.  Failures always show the text toast. */
enum { SAVEIND_ICON = 0, SAVEIND_TEXT = 1, SAVEIND_OFF = 2 };
extern const char *const hostopt_saveind_names[3];   /* "icon", "text", "off" */
/* ff_audio: the sound while a cutscene is fast-forwarded (spg_fast_forward):
 * muted (faded out and back in, aica.h AUDIO_FF_FADE) or on (as the guest
 * plays it, sped up and skipped by the output's catch-up) */
enum { FFAUDIO_MUTED = 0, FFAUDIO_ON = 1 };
extern const char *const hostopt_ffaudio_names[2];   /* "muted", "on" */
enum { FREECAM_RETURN = 0, FREECAM_HOLD = 1 };
enum { PRIORITY_NORMAL = 0, PRIORITY_HIGH = 1 };
enum { SPOT_OFF = 0, SPOT_SUBTLE = 1 };
/* Settings presets (settings.c k_presets): Original = the Dreamcast's
 * behaviour (every preset option at its default), Enhanced = the
 * recommended modern setup; Custom = anything else.  A preset sets only the
 * display (with the HUD filter), loading, camera, movement, spot-hint,
 * quick-save and menu-sound options: volume, rumble strength,
 * button mapping, the assists (cheats) and the developer options are never
 * touched by one. */
enum { PRESET_ORIGINAL = 0, PRESET_ENHANCED = 1, PRESET_CUSTOM = 2 };
extern const char *const hostopt_preset_names[3];   /* "original", "enhanced", "custom" */

typedef struct {
    /* display (host only) */
    int aspect;            /* index in hostopt_aspects */
    int scale;             /* Vulkan internal resolution 1..8, 0 = auto (display.h dm_auto_scale) */
    int display_mode;      /* DM_* (display.h): windowed, borderless, exclusive */
    int fullscreen_mode;   /* DM_BORDERLESS / DM_EXCLUSIVE: what Alt+Enter goes to */
    int fullscreen_res;    /* exclusive: width << 16 | height, 0 = the desktop's resolution */
    int fullscreen_refresh;   /* exclusive: Hz, 0 = auto (59.94/60 first) */
    int aa;                /* AA_* (display.h) */
    int vsync;             /* FIFO presentation (else mailbox / immediate) */
    int tex_filter;        /* TEXF_* */
    int hud_filter;        /* HUDF_*: texture filtering of screen-space 2D (HUD, text, menus) */
    int integer_scale;     /* D2, Vulkan: the picture at a whole multiple of 640x480, black around
                              it (display.h dm_present_rect); scale auto renders at that multiple */
    int gamma;             /* display calibration, x100 (60..180, 100 = unchanged): the presented
                              picture only (hostopt_gamma_lut); never guest VRAM, the framebuffer
                              the game reads, frame dumps' native pictures or bug-report
                              screenshots.  Not a preset option: every preset keeps the player's */
    int dither;            /* not Illbleed: the presented picture with the console's 16-bit dither
                              when the game asks for it (pvr.h pvr_present_dither); host only */
    int smooth_tex;        /* smooth distant textures: generated mipmaps + anisotropic for 3D (pvr_vk.c) */
    int oit, modvol;     /* per-pixel translucency sorting, modifier volumes */
    int perf;              /* performance readout */
    int frame_graph;       /* frame-time graph (host only: no MODIFIED) */
    int pace_spin;         /* ms of the pacing wait spent awake (spg.c) */
    int priority;          /* PRIORITY_*: scheduling priority (start-up only, hostopt_priority_init) */
    /* audio (host only) */
    int volume;            /* master volume 0..100 */
    int limiter, dsp;      /* look-ahead limiter, AICA effect DSP (reverb) */
    int menu_sounds;       /* sounds in the host's menus (ui_sound.h); Enhanced on, Original off */
    /* controller (host only) */
    int rumble;            /* Jump Pack strength 0..100 (0 = off) */
    int map[XB_COUNT];     /* DCB_* per XInput button */
    int spot_hints;        /* SPOT_*: off; subtle = the heartbeat near Horror Monitor spots
                              (traprumble.c).  An old "guided" / 2 is read as subtle;
                              the old key trap_rumble = 0/1 is read as off/subtle */
    int trap_strength;     /* 0..100: the hint's strength (0 = silent) */
    int pad_quick_chord;   /* Back + RB quick saves, Back + LB quick loads (padcombo.h padc_quick_chord); 0 = off */
    /* guest-changing */
    int fast_loading;      /* disc reads complete at once (hle.c); 0 = the drive's own timing */
    int run_full_tilt;    /* full tilt always runs, also after starting with a small push */
    int menu_heading_jump; /* L / R in the Items list: previous / next heading (menujump.h; the game's own Left / Right pressed) */
    int map_zoom;          /* L / R (and the wheel) on the in-game map zoom out / in (mapzoom.h; the map's scale literal) */
    int minigame_stick_dpad; /* the left stick (and WASD) also as the D-pad in the bonus minigame (minigame.h) */
    int cheat_invincible;  /* hold life at its maximum */
    int cheat_pulse;       /* pulse never above cheat_pulse_cap */
    int cheat_pulse_cap;
    int cheat_monitor;     /* Horror Monitor always */
    int cheat_adrenaline;  /* hold the second gauge at its maximum */
    int cheat_no_bleed;    /* hold the bleeding gauge at 0 (no life drain from injuries) */
    int cheat_one_hit_kill; /* a hit that lowers the boss's HP (ENEMY bar) drops it to 0; regular enemies at HP 1 */
    int cheat_money;       /* hold the money at the game's own maximum, $99,999,999 */
    int cheat_no_encounters; /* D2: no random encounters outdoors (d2_game.c); the story's fights stay */
    int cheat_infinite_ammo; /* a reload leaves the spare ammo as it is (a game with the assist: D2) */
    int freecam;          /* right-stick free camera */
    int freecam_mode;      /* FREECAM_RETURN: ease back when released; FREECAM_HOLD: keep */
    int stick_cam_sens;    /* right-stick camera sensitivity, 25..300 % (0.25x-3x): the stick's turn and
                              tilt rate (third-person camera, first-person free look); the mouse has
                              its own (mouse_sens).  Host only, not a preset option */
    int freecam_follow_delay;   /* s of right-stick idle before the game's follow resumes (0 = never) */
    int cam3p_invert_x, cam3p_invert_y;   /* free camera: invert the right stick */
    int cam1p_invert_x, cam1p_invert_y;   /* the game's first-person look: invert the analog stick */
    int cam1p_freelook;    /* first-person free look: no yaw limit, pitch to +-75 deg; mouse / right stick look (freecam.c) */
    /* keyboard and mouse (kbm.h; host only) */
    int kb[KA_COUNT];      /* bindings, packed (kbm_bind_*) */
    int mouse_sens;        /* 1..200: mouse_sens * KBM_DEG_PER_COUNT degrees per count */
    int mouse_invert_y;    /* mouse up = look down */
    int combat_mouse_sens; /* the same unit, for the aim of a game that has one (D2's fights) */
    int combat_aim;        /* D2's fights: 0 the game's aim for the pad, 1 modern (the stick moves the sight at a speed) */
    int combat_stick_sens; /* that speed, percent */
    int combat_edge_turn;  /* D2: the mouse pushed past the screen's border in a fight turns to the next target there */
    int key_layout;        /* KBM_LAYOUT_SPACE (kbm.h): an ini without it is from v0.7.31 or older and
                              its bindings go through kbm_migrate_space (settings.c) */
    /* saves (host only) */
    int quick_saves;       /* F5 / F9 / Shift+F9 and the Developer page's slots save and load anywhere;
                              off (Original) = only the game's own saves, as on the Dreamcast
                              (sh4rt_ss_quick_allowed, savestate.c) */
    int save_indicator;    /* SAVEIND_*: how a successful quick save / load shows (overlay.cpp); host only */
    int preset;           /* PRESET_*: the label the Settings screen shows (illbleed.ini `preset`) */
    int bugreport_state;   /* bug reports (bugreport.h): the zip includes the save state (opt-in) */
    int bugreport_strip;   /* bug reports: keep the last ~2 s of shown pictures (picstrip.h; on by default) */
    int developer_menu;    /* developer mode (illbleed.ini / ILLBLEED_DEVELOPER_MENU); in effect: hostopt_developer() */
    /* the menus (host only, not preset options) */
    int start_screen;      /* the start screen before the game (overlay.cpp start_screen_wanted); default on */
    int show_advanced;     /* Settings shows its advanced (technical) options */
    int update_check;      /* updater.h: look for a new release once a day at start-up (off: only on the button) */
    int vmu_cards;         /* memory cards plugged in (vmucards.h): 1 (A1), 2 (+ B1), 4 (+ C1, D1); read at start-up */
    /* the renderer (rendersel.h; read at start-up, not a preset option) */
    int renderer;          /* RENDERER_AUTO / _VULKAN / _SOFTWARE */
    int vulkan_crashed;    /* the crash guard found a Vulkan start that died: auto uses software */
    /* D2 (d2_game.c) */
    int movie_skip;        /* hold Start (or Esc / Enter) to skip a movie; default on */
    int movie_skip_hint;   /* the first-time hint has been shown */
    int cutscene_ff;       /* D2: hold Start 0.4 s (or press R3 / Esc / Enter) to fast-forward an in-engine cutscene; default on */
    int ff_fast_scenes;    /* D2: while that runs in a scene or a sound flashback, its sound (and so its clock) runs 2x (d2_game.c D2_FF_SCENE_RATE);
                            * always on: no option since Yuki no Hi 0.6.1, only ILLBLEED_FF_FAST_SCENES=0 (developers' A/B) turns it off */
    int ff_audio;          /* FFAUDIO_*: the host's output while fast-forwarding (muted by default); host only */
    int first_person_toggle;   /* the first-person look: 0 hold Y (the game's), 1 Y toggles it */
    int look_deadzone;     /* the right stick's radial dead zone, percent (D2's look and camera) */
    int look_curve;        /* the right stick's response exponent x100 (100 linear .. 300) */
    int look_invert_y;     /* D2's first-person look: right stick up looks down */
    int d2_movement;       /* D2 on foot outdoors: 0 tank (the game's), 1 modern (camera-relative; d2_game.c) */
    int d2_move_deadzone;  /* D2 modern movement: the left stick's radial dead zone, percent */
    int cutscene_zoom;     /* D2 in widescreen: in-engine cutscenes zoomed to fill the width (d2_wide.c); default on */
    int map_item_opens_map;   /* D2: the MAP used from the quick item list opens the status screen's map (d2_game.c) */
    int d2_snow_steps;        /* D2: a light pulse on the pad for each of Laura's footsteps in the snow (d2_game.c) */
    int lb_map;            /* D2: the pad's LB opens the status screen's map on foot (riding: its remapping; d2_game.c) */
    int bumper_steps;      /* D2: the pad's LB / RB step the targets in a fight and the item and weapon lists (gamedesc.h pad_shoulder) */
    int outdoor_camera;    /* D2 on foot outdoors: 1 the follow camera where the game has set area views, 0 the game's (d2_game.c) */
    /* guest-changing (timing only): a guest frame about to overrun its vblank budget runs the rest of
     * its work at up to 4x less cost per instruction, so it makes its vblank (framepace.h); 0 = the
     * console's timing everywhere.  Read at each frame start; a game without frame hooks ignores it */
    int smooth_slowdowns;
} hostopt;

extern hostopt g_hostopt;
/* the aspect choices as illbleed.ini / ILLBLEED_ASPECT spell them, in index
 * order: "4:3", "16:9", "16:10", "21:9", "32:9", "auto" (the output's own,
 * pvr_wide_auto; the menu shows "Auto") */
enum { ASPECT_4_3 = 0, ASPECT_16_9 = 1, ASPECT_16_10 = 2, ASPECT_21_9 = 3, ASPECT_32_9 = 4, ASPECT_AUTO = 5 };
extern const char *const hostopt_aspects[];
extern const int hostopt_naspects;

void hostopt_init(void);                /* main.c, before the devices: ini + environment */
void hostopt_apply_all(void);           /* push every host option into its module */
int hostopt_save(void);                 /* write illbleed.ini; 0 on success */
/* the crash guard (rendersel.h) at start-up: only the `renderer` and
 * `vulkan_crashed` lines of illbleed.ini are replaced (the rest of the file,
 * and a first launch's question, are left as they are); 0 on success */
int hostopt_save_renderer_state(void);
const char *hostopt_ini_path(void);     /* "" when disabled */
/* the options in effect as `key = value` lines (bug reports); returns the length */
size_t hostopt_format_active(char *out, size_t cap);
int hostopt_guest_modified(void);       /* any guest-changing option on */
void hostopt_vanilla(void);             /* turn every guest-changing option off */
float hostopt_aspect_wide(int idx);     /* widescreen factor of an aspect index (auto: the one in effect) */
/* put an aspect choice into effect (the renderer's factor, or auto with the
 * output's aspect taken at once); the caller sets g_hostopt.aspect */
void hostopt_apply_aspect(int idx);
int hostopt_env_set(const char *key);   /* the option is fixed by an environment variable */
int hostopt_opt_unused(const char *key);   /* the running game never reads it (gamedesc.h unused_options) */
/* presets: apply sets every preset option to the preset's value and the label
 * (the caller pushes them into the modules: hostopt_apply_all); match = the
 * preset options all hold that preset's values; touch = after the player
 * changed one option: the label follows (a preset whose values still hold,
 * else Custom) */
void hostopt_preset_apply(int preset);
/* the Settings screen: a preset chosen (its options and the label count as
 * set this session, so hostopt_save writes them even where a variable fixed
 * the same value), and every other change noted as it happens */
void hostopt_preset_choose(int preset);
void hostopt_session_note(void);
/* a change that is taken back (a display change not kept): take the option's
 * "set this session" flag when it starts, and give it back with the old value
 * after the revert, so a reverted option is not saved as the player's choice
 * over the file (review round 3 R3-6).  field = &g_hostopt.<option>; every
 * key stored in it (old names too). */
int hostopt_session_flag(const int *field);
void hostopt_session_restore(const int *field, int set);
int hostopt_preset_match(int preset);
void hostopt_preset_touch(void);
/* the preset's value of an option key (-1 when the key is not a preset option) */
int hostopt_preset_value(int preset, const char *key);
/* first launch: no illbleed.ini (or one with no settings in it) and the file is
 * in use: the Settings screen asks Original or Enhanced once */
/* the key layout changed at load (kbm_migrate_space): the one-line notice
 * for a toast, once (NULL when nothing changed or already taken).  The
 * overlay shows it and saves illbleed.ini (key_layout), so it is said once */
const char *hostopt_take_keys_notice(void);
int hostopt_first_launch(void);
void hostopt_first_launch_done(void);
/* update_check was chosen: illbleed.ini has the key (setup's question, an
 * earlier choice) or ILLBLEED_UPDATE_CHECK sets it; else the first-launch
 * question offers it.  _set: the player chose it now (saved with the ini).
 * The key alone does not end the first launch (setup writes it before the
 * game ever starts). */
int hostopt_update_check_chosen(void);
void hostopt_update_check_set(int on);
/* any assist (cheat) on: shown in Settings and recorded in bug reports
 * (never on the game screen: assists are accessibility options) */
int hostopt_assists_on(void);
/* tests: forget everything and read the ini and the environment again */
void hostopt_reload(void);
/* Developer mode: the Developer tab in Settings and Shift+F1.  Off for
 * players.  In effect: the --dev launch flag (main.c: hostopt_set_dev_flag),
 * else ILLBLEED_DEVELOPER_MENU, else illbleed.ini's developer_menu, else off.
 * The flag and the variable are not written to illbleed.ini; Settings > Help
 * > Advanced > Developer mode (hostopt_developer_set) switches what is in
 * effect and saves it. */
void hostopt_set_dev_flag(int on);
int hostopt_developer(void);
const char *hostopt_developer_source(void);   /* "--dev", "ILLBLEED_DEVELOPER_MENU", "illbleed.ini", "default", "Settings" */
int hostopt_developer_set(int on);            /* Settings; returns the new state; saves the ini */
/* the same without the save, for while a display change waits for Keep (the
 * ini would get the unkept display mode): the overlay saves it on close */
int hostopt_developer_set_unsaved(int on);
/* priority = high: the process ABOVE_NORMAL_PRIORITY_CLASS and the calling
 * (emulation) thread THREAD_PRIORITY_ABOVE_NORMAL; main.c, after hostopt_init */
void hostopt_priority_init(void);
/* the audio output thread: MMCSS "Pro Audio" with priority = high (else
 * nothing); returns a handle for hostopt_audio_thread_end (NULL if none) */
void *hostopt_audio_thread_begin(void);
void hostopt_audio_thread_end(void *h);

/* ---- host pad (maple_input.c) ---- */
typedef struct {
    int connected;
    uint16_t buttons;                   /* XINPUT_GAMEPAD_* */
    uint8_t lt, rt;
    int16_t lx, ly, rx, ry;
} host_pad;
int maple_input_xinput(host_pad *out);  /* the first connected XInput pad */
/* whether the real pad (buttons, sticks, motors) and the keyboard are used:
 * not in headless runs (ILLBLEED_WINDOW=0), so a test never sees the person at
 * the machine; ILLBLEED_HOST_INPUT=0/1 overrides.  The policy is the pure
 * function of those two variables (NULL = unset); the first call logs "off". */
int maple_input_host_enabled(void);
int maple_host_input_policy(const char *window, const char *host_input);
/* Headless: ILLBLEED_WINDOW is "0", spaces around it ignored (cmd.exe's
 * `set ILLBLEED_WINDOW=0 && ...` leaves "0 ").  The one definition every
 * module uses (review round 2 N13: two of them disagreed on "0 ").
 * sh4rt_headless_value tests a given value (unit-tested in test_maple). */
int sh4rt_headless_value(const char *window);
int sh4rt_headless(void);
/* spot-hint motors (0..65535); ignored while the game's own rumble runs */
void maple_input_aux_motors(int left, int right);
/* the game's own Jump Pack rumble: count of starts so far (a hint mutes
 * for a while after each) and whether it is running now */
unsigned maple_input_game_rumble_starts(void);
int maple_input_game_rumbling(void);
/* XInput buttons -> Dreamcast buttons: the D-pad, and the rest per the
 * remapping (hostpad.c); L (LT, LB) withheld while Back is held
 * (hostopt_l_blocked, padcombo.h); buttons and triggers held as a menu
 * closed withheld until released */
uint32_t hostopt_map_buttons(uint16_t xi, int *lt, int *rt);
/* a menu (or the first-launch prompt) just closed with this pad state held:
 * those buttons and triggers reach the game only after release (overlay.cpp) */
void hostopt_menu_closed(uint16_t xi, int lt, int rt);
int hostopt_l_blocked(uint16_t xi, int lt);
/* RB (whatever it is mapped to) never reaches the game while Back is held,
 * nor afterwards until it is let go: Back + RB is a shortcut (the quick save
 * chord), not the game's button too.  Its trigger RT is not withheld */
int hostopt_r_blocked(uint16_t xi);
/* the pad's LB held for the game's own use at the last read (gamedesc.h
 * pad_lb_game; D2: the map): withheld as L is (Back, a menu) and then not
 * its remapping */
int hostopt_lb_game_held(void);
/* the input script's LB / RB / Back (xi bits 0x0100 / 0x0200 / 0x0020)
 * through the same filters and remapping as the pad's (hostopt_map_buttons):
 * the Dreamcast buttons they press; L / R to *lt / *rt.  Without LB / RB
 * the script's pad is unchanged */
uint32_t hostopt_map_script_shoulders(uint16_t xi, int *lt, int *rt);
/* R3's re-centre (freecam.c, third person): the game's L held for the
 * vblanks [v, v + n), exactly as a short L press of the pad (hostpad.c).
 * hostopt_recentre_inject (maple_input.c, port A, every condition read): 1
 * while that L is due, so the reading's L trigger is pulled fully; never while
 * a menu is open or L is withheld (Back held: hostopt_l_blocked), and either
 * ends the press.  With no pulse started the pad data is unchanged. */
void hostopt_recentre_pulse(uint64_t v, unsigned n);
int hostopt_recentre_inject(uint64_t v);
/* the input script's pad as XInput buttons (BACK, RS, A/B/X/Y, Start, D-pad) and
 * raw triggers, for the overlay's Back shortcuts in headless tests; 0 when no
 * script drives the pad */
int maple_input_script_hostpad(host_pad *out);
void maple_input_motors_off(void);      /* both motors off (the emulation pauses) */
/* port A analog stick as the game will read it (0..255, 0x80 centre): flipped per
 * cam1p_invert_x/y while the game's first-person look is active (hostpad.c) */
void hostopt_stick_filter(sh4_ctx *c, uint8_t *joyx, uint8_t *joyy);
extern volatile int g_hostopt_capture;  /* overlay open: the game sees an idle pad and keyboard */
/* g_hostopt_capture for code that changes the guest: through the bug
 * report's replay tape (replay.h), so a replay sees the menu as it was */
int hostopt_capture_game(void);
extern host_pad g_host_pad;             /* read once per vblank by the overlay */

/* ---- display calibration (settings.c) ----
 * The presenter's curve: out = in^(1 / g), g = gamma_x100 / 100, on the 8-bit
 * stored (display-encoded) values, R, G and B alike: lut[k] =
 * round(255 * (k / 255)^(100 / gamma_x100)).  0 and 255 stay where they are
 * (no clipped highlights, black stays black), it is monotonic, and g > 1
 * lifts the dark end most (the shadow detail a CRT showed).  100 = identity,
 * and every user of it skips the pass then (bit-identical to no curve).
 * gamma_x100 outside 60..180 is clamped. */
enum { GAMMA_MIN = 60, GAMMA_MAX = 180, GAMMA_DEFAULT = 100 };
void hostopt_gamma_lut(int gamma_x100, uint8_t lut[256]);
/* the gamma the presenter applies now (x100): g_hostopt.gamma, or the value
 * the calibration screen is trying; read by the presenter thread (pvr_vk.c)
 * and the GDI paint (pvr_display.c) */
extern volatile int g_present_gamma;

/* ---- Vulkan extras (pvr_vk.c) ---- */
typedef struct {
    void *instance, *phys, *device;     /* VkInstance, VkPhysicalDevice, VkDevice */
    uint32_t family;
    void *queue;                        /* emulation-thread queue */
    void *pqueue;                       /* presenter queue (== queue when shared) */
    void *(*get_instance_proc)(void *instance, const char *name);
    void (*qlock)(void), (*qunlock)(void);
} pvr_vk_handles;
int pvr_vk_get_handles(pvr_vk_handles *h);   /* 0 without a Vulkan device */
void pvr_vk_set_tex_filter(int mode);        /* TEXF_* */

/* ---- audio extras ---- */
void aica_set_limiter(int on);               /* aica.c */
extern int g_dsp_on;                         /* aica.c: effect DSP */
extern volatile int g_audio_volume_q15;      /* audio_out.c applies it; 32768 = unity */

/* ---- hooks called by the device modules ---- */
/* pvr_display.c: once per vblank (window may be NULL: headless); vk_present
 * 1 when the Vulkan swapchain presents, 2 Direct3D 11, 0 GDI, -1 not yet known */
void overlay_vblank(sh4_ctx *c, void *hwnd, int vk_present);
/* pvr_display.c: the Settings screen is open in a window: the emulation
 * pauses, calling overlay_paused_frame about once a field until this is 0
 * (the menu closed, or a save state or bug report waits for the game) */
int overlay_pauses(void);
void overlay_paused_frame(sh4_ctx *c, void *hwnd, int vk_present);
/* pvr_display.c wndproc: returns 1 when the message was consumed */
int overlay_wndproc(void *hwnd, unsigned msg, uintptr_t wp, intptr_t lp);
/* pvr_display.c wndproc: Alt+Enter is about to switch the display mode */
void overlay_display_toggling(void);
/* the game exits (window closed, console closed): unsaved Settings changes
 * are written, a display change waiting for Keep excepted (pvr_display.c) */
void overlay_save_if_dirty(void);
/* pvr_display.c GDI paint: draw the overlay over the window (dc of cw x ch) */
void overlay_gdi_paint(void *dc, int cw, int ch);
/* pvr_d3d11.c: the overlay as a premultiplied-alpha 0xAARRGGBB layer of the
 * client area's size (w x h), rasterised in software from the latest frame.
 * Returns 0 when nothing is to be drawn; else *px is the layer and dirty
 * (x0, y0, x1, y1) the part that changed since the last call (empty: none;
 * the whole layer after a size change) */
int overlay_layer(int w, int h, const uint32_t **px, int dirty[4]);
/* pvr_display.c after each frame dump: test mode writes the menu screenshots */
void overlay_dump(const char *dir, uint64_t vblank, int slot, const uint32_t *scan, int sw, int sh);
void overlay_note_render(double ms);         /* pvr_display.c: per render */
/* pvr_vk.c presenter thread: draw the overlay into the swapchain image
 * (in TRANSFER_DST_OPTIMAL layout before and after) */
void overlay_vk_present(void *cmd, void *image, uint32_t w, uint32_t h, int format);
void overlay_vk_swapchain_reset(void);       /* the swapchain images are about to go */
/* savestate.c safe point (entry of the per-frame function): cheats and run_full_tilt */
void cheats_safe_point(sh4_ctx *c);
/* one-hit kills: does an enemy entry (last HP seen prev, -1 none) at HP hp of
 * max start a new life to arm?  (unit-tested in test_settings) */
int cheats_enemy_new_life(int prev, int hp, int max);
/* one-hit kills: is enemy obj (maximum max) left to the boss rule?  Only the
 * object the ENEMY bar points at (bar_obj, bar maximum bar_max) with the bar's
 * own maximum: a part of a multi-part boss is not (test_settings) */
int cheats_boss_rule_owns(uint32_t obj, int max, uint32_t bar_obj, int32_t bar_max);
/* one-hit kills: an enemy's +0x24 flags at its hit update's entry (bit 3, the
 * animation's armour, cleared for an armed enemy alive at HP 1; test_settings) */
uint32_t cheats_enemy_hit_flags(uint32_t flags, int armed, int alive, int hp);
/* one-hit kills: at the doll's on-hit handler (HP already lowered), set its
 * awake byte +0xA1 so the hit kills?  (armed, alive at HP 0, not yet awake;
 * test_settings) */
int cheats_doll_wake(int armed, int alive, int hp, int awake);
/* max money: the value the money (s32 0x8C1A3964) is set to at the safe point,
 * the game's own maximum 99,999,999 while a stage is loaded and the value is
 * one the game could hold (0..maximum), else unchanged (test_settings) */
int32_t cheats_money_target(int32_t money, int stage_loaded);
/* Horror Monitor assist: the count byte to store at the safe point (on: held
 * at 1 while a stage is loaded; off: a count of 1 the assist gave goes back
 * to 0 unless busy, the first-person view); *owned tracks whether the count
 * is the assist's (cheats.c; test_settings) */
int cheats_monitor_count(int on, int stage_loaded, int count, int busy, int *owned);
/* oracle.c sh4rt_hook: the free camera's entry hooks; 1 if addr is one */
int freecam_hook(sh4_ctx *c, uint32_t addr);
/* per vblank, after the pad was read (overlay_vblank) */
void freecam_vblank(sh4_ctx *c);
/* R3 clicked (overlay.cpp, padc_r3_step): re-centre at the next
 * freecam_vblank.  Third person, the player in control (camera modes 0-3, no
 * event): the game's own L re-centre (hostopt_recentre_pulse) and the
 * right-stick camera's offsets cleared, as L does; first person with the free
 * look on: the look back to where the view opened; elsewhere nothing */
void freecam_recentre_request(void);
void traprumble_vblank(sh4_ctx *c);

/* ---- guest state (cheats.c; addresses in the findings skill, illbleed.md) ---- */
enum { GAME_NCHARS = 5 };
typedef struct {
    uint32_t flags;
    float life, life_max, gauge, gauge_max, pulse;
    float bleed;                        /* bleeding, cc/min (0 = not bleeding) */
} char_stats;
typedef struct {
    uint32_t stage_id;
    int cam_mode, character, in_scene, control;
    float px, py, pz;
    int monitor;                        /* Horror Monitor owned in this stage (-1 unknown) */
    char_stats ch[GAME_NCHARS];
} game_stats;
void cheats_read(sh4_ctx *c, game_stats *s);
/* the player walks freely: host play options (free camera, full-tilt run,
 * spot hints, first-person invert) may act: the game ran the player task
 * this frame or the last and its event lock 0x8C1A41E8 is 0 (the game's own
 * test before it runs the player's state handler); off in cutscenes, menus,
 * the intro and loading */
int cheats_player_free(sh4_ctx *c);
/* oracle.c sh4rt_hook: the player task's per-frame entry; 1 if addr is it */
int cheats_hook(sh4_ctx *c, uint32_t addr);
/* savestate.c after a state load: reset host-side state that belongs to the
 * old timeline (player-free tracking, spot-hint phase, rumble) */
void cheats_state_loaded(void);
void traprumble_state_loaded(void);
void maple_input_state_loaded(sh4_ctx *c);
const char *cheats_area_name(sh4_ctx *c);   /* current area, e.g. "HB00A" (static buffer) */
extern int g_cheats_monitor_known;      /* the Horror Monitor flag is mapped (cheat available) */
extern int g_cheats_adrenaline_known;   /* the adrenaline gauge is identified */

/* ---- state shown by the menu ---- */
typedef struct {
    float yaw, pitch, dist;             /* current offsets (radians, scale) */
    int active;                         /* applied this frame */
    const char *why_off;                /* reason it is inactive, or NULL */
    int fl_active;                      /* first-person free look ran at the last camera hook */
    unsigned fl_rebased;                /* times a look offset went into the base (beyond the game's limits) */
} freecam_status;
void freecam_get_status(freecam_status *s);
void freecam_reset(void);
/* after a state load (via cheats_state_loaded): the offsets and the camera
 * hook's bookkeeping go (freecam.c) */
void freecam_state_loaded(void);
typedef struct {
    float intensity;                    /* 0..1 */
    float dist;                         /* nearest Horror Monitor spot, world units (-1 none) */
    const char *source;                 /* what it is computed from, or why it is quiet */
    int spots;                          /* monitor spots (not yet found) in range */
    int left, right;                    /* motor values sent this vblank (0..65535) */
} traprumble_status;
void traprumble_get_status(traprumble_status *s);

/* ---- statuslog.c: ILLBLEED_STATUS_LOG (tests), called by pvr_display.c ---- */
int statuslog_on(void);
/* show: 'S' GPU picture, 'N' native scan-out, 'B' video off */
void statuslog_vblank(sh4_ctx *c, uint64_t vblank, uint64_t renders, char show);

#ifdef __cplusplus
}
#endif
#endif
