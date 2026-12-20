/* Host options (hostopt.h): defaults, illbleed.ini, environment variables.
 *
 * illbleed.ini sits next to illbleed.exe (ILLBLEED_INI=<path> to use another
 * file, ILLBLEED_INI=none to ignore it).  It is plain `key = value` lines;
 * `#` / `;` start comments and [sections] are ignored.  An environment
 * variable always wins over the file.  The overlay menu writes the file about
 * a second after a change, when it is closed, and at exit (overlay.cpp
 * autosave_tick); every write replaces the file whole (ini_commit).
 *
 *   key               variable                      values (default)
 *   preset            ILLBLEED_PRESET               original enhanced custom (original): the
 *                     Settings screen's mode.  original / enhanced in a file set that preset's
 *                     values first (the file's own keys then win); a file with settings but no
 *                     preset key (older builds) is custom and keeps every value; no file (or
 *                     an empty one) = first launch: the Settings screen asks once.  Preset
 *                     values: k_presets below.  A custom file without a preset option (one
 *                     newer than the file) gives it Enhanced's value when the file has at least
 *                     half of the preset options where the presets differ and more of those
 *                     are at Enhanced's value than at Original's (load); else the default.  A
 *                     key the file has is never changed
 *   aspect            ILLBLEED_ASPECT               4:3 16:9 16:10 21:9 32:9 auto (4:3); auto = the
 *                     display's own aspect within 4:3..32:9 (the window's client area, in
 *                     fullscreen the monitor's mode; display.h dm_auto_wide), followed live
 *   scale             ILLBLEED_SCALE                auto 1..8 (2), Vulkan internal resolution (640x480
 *                     times N); auto = the smallest N whose picture is at least as tall (and,
 *                     wider than 4:3, as wide) as the output's letterboxed picture: 1080p 3x,
 *                     1440p 3x, 4K 5x (2400 lines, filtered down to 2160)
 *   aa                ILLBLEED_AA                   off msaa2 msaa4 msaa8 ssaa2 (off) anti-aliasing:
 *                     MSAA (punch-through edges sample-shaded, per-pixel translucency and
 *                     shadows per sample) or SSAA 2x (renders at twice the scale, up to the
 *                     device's image size limit); clamped to what the GPU supports
 *   display_mode      ILLBLEED_DISPLAY_MODE         windowed borderless exclusive (windowed)
 *                     borderless = a borderless window over the whole monitor at its
 *                     desktop resolution; exclusive = the monitor switched to
 *                     fullscreen_resolution / fullscreen_refresh (any mode the driver lists,
 *                     including DSR/VSR resolutions above the panel's) with the window over it.
 *                     Alt+Enter toggles windowed <-> fullscreen_mode and saves the choice
 *   fullscreen_mode   ILLBLEED_FULLSCREEN_MODE      borderless exclusive (borderless) Alt+Enter target
 *   fullscreen_resolution ILLBLEED_FULLSCREEN_RESOLUTION  desktop or WxH, e.g. 3840x2160 (desktop)
 *   fullscreen_refresh ILLBLEED_FULLSCREEN_REFRESH  0 = auto, or Hz (0); auto takes 59 Hz (=59.94,
 *                     the game's rate), then 60, 120, ..., then the desktop's rate
 *   vsync             ILLBLEED_VSYNC                0/1 (0) FIFO presentation (waits for the display;
 *                     the choice with G-SYNC / FreeSync); 0 = mailbox, never waits
 *   texture_filter    ILLBLEED_TEXFILTER            game nearest anisotropic (game)
 *   hud_filter        ILLBLEED_HUD_FILTER           smooth sharp (smooth): screen-space 2D (HUD, text,
 *                     menus) drawn about 1:1 with bilinear filtering; sharp samples it as the
 *                     native picture scaled up (pvr_gpu.frag sharpTexture), smooth = the game's
 *                     bilinear like every other draw.  Vulkan above 1x only
 *   integer_scale     ILLBLEED_INTEGER_SCALE        0/1 (0) D2 only, Vulkan: the picture at the largest
 *                     whole multiple of 640x480 that fits (1080p: 1280x960), black around it, and
 *                     scale auto at that multiple: each native pixel an exact square
 *   gamma             ILLBLEED_GAMMA                0.60..1.80 (1.00) display calibration of the
 *                     presented picture: out = in^(1 / gamma) on the 8-bit values (hostopt.h
 *                     hostopt_gamma_lut), above 1 brighter in the dark end; 1.00 = the picture
 *                     unchanged (the pass is skipped).  Not a preset option (every preset keeps
 *                     it), host only; Settings > Display > Calibrate brightness sets it
 *   dither            ILLBLEED_DITHER               0/1 (0) not Illbleed: the presented picture with the
 *                     console's dither of a 16-bit framebuffer, when the game turns it on (D2
 *                     does): each native pixel's colour as the console's 555 / 565 output shows
 *                     it, the 4 x 4 pattern included.  Host only: VRAM, what the game reads, is the same
 *   smooth_textures   ILLBLEED_SMOOTH_TEXTURES      0/1 (0) smooth distant textures: textures the game
 *                     sends without mipmaps get generated ones, and 3D draws the game filters
 *                     bilinearly sample them trilinear + anisotropic 16x (less shimmer on
 *                     floors and stairs at a distance); 2D never.  Vulkan only
 *   oit               ILLBLEED_OIT                  0/1 (1) per-pixel translucency
 *   modvol            ILLBLEED_MODVOL               0/1 (1) modifier volumes (shadows)
 *   perf              ILLBLEED_PERF                 0/1 (0) performance readout
 *   frame_graph       ILLBLEED_FRAME_GRAPH          0/1 (0) frame-time graph: per-vblank SH-4 /
 *                     render / AICA / other / pacing wait, the field budget, underruns
 *   pace_spin         ILLBLEED_PACE_SPIN_MS         0..16 (4) ms at the end of each pacing wait
 *                     spent awake (yielding) instead of in a timer wait: a core left idle
 *                     most of the field clocked down, and a few frames a second ran 2-3x
 *                     slower on a quiet machine
 *   priority          ILLBLEED_PRIORITY             normal high (high): high = the process at
 *                     above-normal priority, the emulation thread one step higher and the
 *                     audio output thread registered with MMCSS ("Pro Audio"), so other
 *                     busy processes (a parallel build) do not slow the game down
 *   volume            ILLBLEED_VOLUME               0..100 (100) master volume
 *   audio_limiter     ILLBLEED_AUDIO_LIMITER        0/1 (0)
 *   dsp               ILLBLEED_AICA_DSP             0/1 (1) AICA effect DSP (reverb)
 *   menu_sounds       ILLBLEED_MENU_SOUNDS          0/1 (0)  host only: sounds in Settings, the start
 *                     screen and the quick menu (ui_sound.h: the game's own, read from its disc,
 *                     else built-in ones), mixed after the game's audio; Enhanced on, Original off.
 *                     A custom ini without the key keeps them off
 *   rumble            ILLBLEED_RUMBLE               0..100 (100), 0 = off
 *   spot_hints        ILLBLEED_SPOT_HINTS           off subtle (off): subtle = a heartbeat
 *                     on the heavy motor near spots where the Horror Monitor can still be used
 *                     (traprumble.c).  An old "guided" / 2 (an unbuilt mode, dropped before
 *                     1.0) is read as subtle and written back as subtle.  The old key
 *                     trap_rumble / ILLBLEED_TRAP_RUMBLE = 0/1 is still read as off / subtle
 *                     (not written any more)
 *   trap_strength     ILLBLEED_TRAP_STRENGTH        0..100 (40) the hint's strength (0 = silent)
 *   map_<button>      ILLBLEED_MAP_<BUTTON>         Dreamcast button for an XInput button
 *                     (a b x y lb rb start ls rs)   A B X Y Start Up Down Left Right L R C Z D none
 *   cutscene_fast_forward ILLBLEED_CUTSCENE_FAST_FORWARD 0/1 (1)  D2: hold Start for 1 s (or tap Esc /
 *                     Enter) in an in-engine cutscene to run it at top speed until it ends
 *                     (d2_game.c; the game runs every frame of it: the same state as watching); in a
 *                     scene or a sound flashback its sound plays 2x and the scene's clock, which
 *                     follows it, with it (less time, the story at control the same; d2_game.c
 *                     D2_FF_SCENE_RATE, aica_voice.h aica_rate_mul).  Its sound: ff_audio.  D2's
 *                     preset entry (game_d2.c): Enhanced on, Original off (the Dreamcast had none;
 *                     until Yuki no Hi 0.6.1 on in both).  ff_fast_scenes, its own option until
 *                     Yuki no Hi 0.6.1, is no option now (an ini line is ignored); the variable
 *                     ILLBLEED_FF_FAST_SCENES=0 (developers' A/B runs only) still gives the
 *                     fast-forward without the 2x sound, as before 0.5.7
 *   ff_audio          ILLBLEED_FF_AUDIO             muted on (muted)  host only, not a preset option, for a
 *                     game with a cutscene fast-forward (game_desc_ops cutscene_ff; Settings > Audio
 *                     "Sound while fast-forwarding"): muted = the host's output fades out over ~20 ms
 *                     when the fast-forward starts and back in when it ends (audio_out.c; the AICA
 *                     and the guest are untouched); on = the sound as it plays, sped up
 *   movie_skip        ILLBLEED_MOVIE_SKIP           0/1 (1)  D2: hold Start for 1 s (or tap Esc / Enter)
 *                     during a movie to skip it (d2_game.c); D2's preset entry: Enhanced on,
 *                     Original off (until Yuki no Hi 0.6.1 on in both); movie_skip_hint 0/1: its
 *                     first-time hint was shown
 *   first_person_toggle ILLBLEED_FIRST_PERSON_TOGGLE 0/1 (0)  D2: Y (and LB in Enhanced) enters the
 *                     first-person look and the next press leaves it (0: hold Y, as on the
 *                     Dreamcast), in the cabin and outdoors; dropped whenever the game leaves
 *                     the look (d2_game.c)
 *   look_deadzone     ILLBLEED_LOOK_DEADZONE        0..50 (15) D2: the right stick's radial dead zone, %
 *                     (the first-person look and the right-stick camera)
 *   look_curve        ILLBLEED_LOOK_CURVE           1.00..3.00 (1.50) D2: the right stick's response
 *                     exponent (1 = linear; higher = finer near the centre)
 *   look_invert_y     ILLBLEED_LOOK_INVERT_Y        0/1 (0)  D2: right stick up looks down in the
 *                     first-person look.  D2's two right-stick options, one per view (Settings:
 *                     "First-person look (right stick)" = cam1p_freelook, in the cabin's and the
 *                     outdoor first person and the camera's photo viewfinder; "Right-stick
 *                     camera (third person)" = freecam, with
 *                     freecam_mode, cam3p_invert_x / _y, on foot in free roam while the game runs
 *                     its follow camera); stick_camera_sensitivity is the speed of both
 *                     (d2_game.c).  Original turns both off.
 *   movement          ILLBLEED_MOVEMENT             0/1 (0)  D2 on foot outdoors: 1 modern (the left
 *                     stick walks where it points, from the camera's view), 0 tank (the game's).
 *                     Enhanced: 1; Original: 0, the console's own controls
 *                     Modern turns her at the game's own speed.  (movement_turning /
 *                     ILLBLEED_MOVEMENT_TURNING, D2's Fast and Quick turning, was dropped in
 *                     Yuki no Hi 0.6.1: an old ini line or variable is ignored)
 *   movement_deadzone ILLBLEED_MOVEMENT_DEADZONE    0..40 (10) D2 modern movement: the left stick's
 *                     radial dead zone, %; past it she walks at once
 *   cutscene_zoom     ILLBLEED_CUTSCENE_ZOOM        0/1 (1)  D2 wider than 4:3: in-engine cutscenes (drawn
 *                     letterboxed, about 1.82:1) zoomed so the picture fills the width, cropping a
 *                     sliver at the sides (d2_wide.c); 0: as rendered, the 3D widened
 *   map_item_opens_map ILLBLEED_MAP_ITEM_OPENS_MAP 0/1 (0)  D2: using the MAP from the quick item
 *                     list (L) opens the status screen on its map (d2_game.c); Enhanced: on
 *   snow_steps        ILLBLEED_SNOW_STEPS           0/1 (1)  D2: a light pulse through the Jump Pack
 *                     path for each footstep the game sounds on snow, stronger and shorter when
 *                     running (d2_game.c step_sound); on by default since 0.5.7 (a Custom ini
 *                     without the key too), Enhanced on, Original off (game_d2.c's preset entry
 *                     names Original's value; a start without an ini is Original's)
 *   bumper_steps      ILLBLEED_BUMPER_STEPS         0/1 (0)  guest-changing (input only), D2: the pad's
 *                     LB / RB turn to the next target on the left / right in a fight (X / B) and
 *                     step the item and weapon lists (the D-pad's Left / Right); elsewhere their
 *                     own (gamedesc.h pad_shoulder).  Enhanced: on
 *   lb_map            ILLBLEED_LB_MAP               0/1 (0)  guest-changing, D2: the pad's LB opens the
 *                     status screen's map (the game's own Start, MAP shelf and A, played) on foot,
 *                     where the game's Start would open the screen (d2_game.c "The map from LB");
 *                     LB is then not its remapping (map_lb).  Riding the snowmobile LB is its
 *                     remapping (L, the brake; the map there went in Yuki no Hi 0.6.1).  Back + LB
 *                     stays the quick load only.  Enhanced: on, with
 *                     map_rb = Y (RB the first-person look; LB was until 0.5.6: an ini saved as
 *                     Enhanced with map_lb = Y or map_rb = R, those old preset values, takes the
 *                     new ones and stays Enhanced, game_d2.c d2_ini_migrate)
 *   outdoor_camera    ILLBLEED_OUTDOOR_CAMERA       0/1 (0)  guest-changing, D2 on foot outdoors with the
 *                     right-stick camera on: 1 follow (the game's camera zones that would cut to a set
 *                     area view, as round the crashed plane, keep the follow camera; d2_game.c
 *                     fc_zone), 0 the game's angles.  Events, cutscenes and rooms keep theirs.
 *                     Enhanced: 1
 *   smooth_slowdowns  ILLBLEED_SMOOTH_SLOWDOWNS     0/1 (0)  guest-changing (timing only): "Smooth out
 *                     the original's slowdowns".  A guest frame about to overrun its vblank budget
 *                     runs the rest of its work at up to 4x less cost per instruction, so it makes
 *                     its vblank; every other frame keeps the console's timing (framepace.h; only a
 *                     game whose descriptor reports its frame wait: D2).  Deterministic (guest
 *                     cycles only).  Enhanced on, Original off (game_d2.c's preset entry); a
 *                     replay takes its tape's value (a tape without it: off, replay.c)
 *   quick_saves       ILLBLEED_QUICK_SAVES        0/1 (0)  host only: F5 / F9 / Shift+F9, the input
 *                     script's `savestate quick` / `loadstate quick` / `quick-backup` and the
 *                     Developer page's slots save and load anywhere; off = they only say so
 *                     (savestate.c sh4rt_ss_quick_allowed).  ILLBLEED_SAVESTATE / LOADSTATE,
 *                     script items with a file and bug reports are never affected.  Enhanced on,
 *                     Original off; a custom ini without the key (or one without a preset key,
 *                     written before the option existed) loads it on, as those builds had it
 *   pad_quick_chord   ILLBLEED_PAD_QUICK_CHORD      0/1 (0)  host only, not a preset option: on the pad,
 *                     Back + RB quick saves and Back + LB quick loads (Back first, then the
 *                     shoulder; padcombo.h padc_quick_chord), as F5 / F9 do, quick_saves
 *                     permitting.  Off: those are chords like any other (Steam Input's own)
 *   save_indicator    ILLBLEED_SAVE_INDICATOR       icon text off (icon)  host only, not a preset option: a
 *                     successful quick save / load shows the game's VMU save icon above the Horror
 *                     Monitor (orange border saved, purple loaded; read from the boot file at start-up,
 *                     saveicon.h; without it the text), the text toast, or nothing; failures always
 *                     show the text
 *   fast_loading      ILLBLEED_FAST_LOADING         0/1 (0)  guest-changing (timing only): DMA disc
 *                     reads complete ~0.1 ms after the request instead of at the drive's ~2 MB/s
 *                     (hle.c); the game's own code, callbacks and order are unchanged
 *   run_full_tilt     ILLBLEED_RUN_FULL_TILT        0/1 (0)  guest-changing: full tilt always runs
 *   menu_heading_jump ILLBLEED_MENU_HEADING_JUMP    0/1 (0)  guest-changing (input only): L / R in the
 *                     Items list jump to the previous / next heading (menujump.h)
 *   map_zoom          ILLBLEED_MAP_ZOOM             0/1 (0)  guest-changing: L / R (and the mouse wheel)
 *                     on the in-game map zoom out / in through the map's own scale, one code
 *                     literal set while the map is up (mapzoom.h)
 *   minigame_stick_dpad ILLBLEED_MINIGAME_STICK_DPAD 0/1 (0)  guest-changing (input only): in the
 *                     bonus minigame (game mode 7), which reads only the D-pad, the left stick
 *                     (and WASD) past a dead zone also press the D-pad, 8-way (minigame.h)
 *   cheat_invincible  ILLBLEED_CHEAT_INVINCIBLE     0/1 (0)  guest-changing
 *   cheat_pulse       ILLBLEED_CHEAT_PULSE          0/1 (0)  guest-changing
 *   cheat_pulse_cap   ILLBLEED_CHEAT_PULSE_CAP      40..200 (50)
 *   cheat_monitor     ILLBLEED_CHEAT_MONITOR        0/1 (0)  guest-changing
 *   cheat_adrenaline  ILLBLEED_CHEAT_ADRENALINE     0/1 (0)  guest-changing
 *   cheat_no_bleed    ILLBLEED_CHEAT_NO_BLEED       0/1 (0)  guest-changing: injuries never bleed
 *   cheat_one_hit_kill ILLBLEED_CHEAT_ONE_HIT_KILL 0/1 (0)  guest-changing: a hit on a boss kills it; regular enemies' HP set to 1
 *   cheat_money       ILLBLEED_CHEAT_MONEY          0/1 (0)  guest-changing: money held at the game's own
 *                     maximum, $99,999,999 (cheats.c); never set by a preset
 *   cheat_no_encounters ILLBLEED_CHEAT_NO_ENCOUNTERS 0/1 (0)  guest-changing, D2 only: no random
 *                     encounters outdoors (Settings > Assists "Random encounters: Off"; d2_game.c);
 *                     the story's own fights still start.  Never set by a preset
 *   cheat_infinite_ammo ILLBLEED_CHEAT_INFINITE_AMMO 0/1 (0)  guest-changing, a game whose weapons
 *                     reload from spare ammo (D2): a reload leaves the spare count as it is; the
 *                     magazine still empties.  Never set by a preset
 *   freecam           ILLBLEED_FREECAM             0/1 (0)  guest-changing while it moves the camera
 *   freecam_mode      ILLBLEED_FREECAM_MODE         return hold (return): when the right stick is let
 *                     go, the camera eases back behind the player or keeps its angle.  Enhanced:
 *                     hold after dc-runtime 0.4.0 (Yuki no Hi 0.6.1); return until then, and an ini saved
 *                     as Enhanced with return, that old preset value, takes hold and stays Enhanced
 *   stick_camera_sensitivity ILLBLEED_STICK_CAMERA_SENSITIVITY 0.25..3.00 (1.00) the right stick's
 *                     turn and tilt rate (right-stick camera, first-person free look; the mouse has
 *                     mouse_sensitivity).  Host only, not a preset option.  The old key
 *                     freecam_speed / ILLBLEED_FREECAM_SPEED (percent, 10..300) is still read,
 *                     clamped to 25..300, and not written any more
 *   combat_mouse_sensitivity ILLBLEED_COMBAT_MOUSE_SENS 1..200 (20)  the same unit, for a fight's
 *                     sight (a game with an aim of its own: D2).  Host only, not a preset option
 *   combat_aiming     ILLBLEED_COMBAT_AIMING       0/1 (0)  guest-changing.  D2: the pad's aim in a
 *                     fight: the game's, or the stick moves the sight at a speed and it stays
 *   combat_stick_sensitivity ILLBLEED_COMBAT_STICK_SENS 25..300 (100)  that speed, percent.  Not a
 *                     preset option
 *   combat_edge_turn  ILLBLEED_COMBAT_EDGE_TURN     0/1 (1)  D2: the mouse pushed past the border in
 *                     a fight turns to the next target there.  Not a preset option
 *   freecam_follow_delay ILLBLEED_FREECAM_FOLLOW_DELAY 0..10 (2) s of right-stick idle before the
 *                     game's camera follow resumes (0 = never; LT resumes at once)
 *   cam3p_invert_x    ILLBLEED_CAM3P_INVERT_X       0/1 (0)  free camera (right stick)
 *   cam3p_invert_y    ILLBLEED_CAM3P_INVERT_Y       0/1 (0)
 *   cam1p_invert_x    ILLBLEED_CAM1P_INVERT_X       0/1 (0)  the game's first-person look
 *   cam1p_invert_y    ILLBLEED_CAM1P_INVERT_Y       0/1 (0)  (analog stick flipped only in that view)
 *   developer_menu    ILLBLEED_DEVELOPER_MENU       0/1 (0)  developer mode: the Developer tab in
 *                     Settings and Shift+F1.  The launch flag --dev wins over both; the variable
 *                     and the flag are never written to the file (it keeps its own value), the
 *                     switch in Settings > Help (advanced options) sets it and saves it
 *   start_screen      ILLBLEED_START_SCREEN         0/1 (1)  the start screen with a window (overlay.cpp:
 *                     held at the first vblank until Start; never in deterministic runs)
 *   show_advanced     ILLBLEED_SHOW_ADVANCED        0/1 (0)  Settings shows its advanced options
 *   update_check      ILLBLEED_UPDATE_CHECK         0/1 (0)  host only, not a preset option: look for a
 *                     new release once a day at start-up (updater.h); off = only Settings > Help
 *                     "Check for updates".  Setup writes it (its "Automatically check for updates"
 *                     box); a file with only this key is still a first launch, and without the key
 *                     the first-launch question offers it
 *   renderer          ILLBLEED_RENDERER             auto vulkan software (auto)  host only, not a preset
 *                     option, read at start-up (Settings > Display > Renderer says it applies at the
 *                     next start): auto = Vulkan unless a Vulkan start crashed before (vulkan_crashed),
 *                     vulkan = always try it, software = never (the old ILLBLEED_RENDERER=soft is read
 *                     as software).  Without a usable Vulkan 1.3 device the software renderer is used
 *                     anyway.  rendersel.h has the crash guard
 *   vulkan_crashed    ILLBLEED_VULKAN_CRASHED       0/1 (0)  written by the game: the crash guard found
 *                     that a Vulkan start died (rendersel.h); with renderer = auto the software renderer
 *                     is used until Settings tries Vulkan again.  Neither key alone makes the file a
 *                     player's settings (the first launch still asks)
 *   vmu_cards         ILLBLEED_VMU_CARDS            1..4 (1)  memory cards plugged in: A1, then B1, C1,
 *                     D1, each its own file (vmucards.h); host only, not a preset option; read
 *                     once at start-up (Settings > Saves says it applies at the next start)
 *   key_layout        ILLBLEED_KEY_LAYOUT           0..2 (2)  written by the game: the key layout the
 *                     bindings belong to.  An ini without it (v0.7.31 or older) is read with that
 *                     build's action / attack defaults and goes through kbm_migrate_space (kbm.h:
 *                     Space jumps / attacks, E / Enter examine, F unbound); every save writes 2, so
 *                     it runs once
 *
 * A game's unused options (gamedesc.h game_desc_ops.unused_options; D2: the
 * spot hints, run_full_tilt, menu_heading_jump, map_zoom, minigame_stick_dpad
 * and STILLBLEED's assists but invincibility and one-hit kills) are not
 * written, not in its presets nor a bug report's settings.txt, and an ini line
 * or a variable for one is read and ignored (the default stands).
 *
 * The options that existing modules read from their variables at start-up
 * (aspect, scale, oit, modvol, audio_limiter, dsp, vsync) are passed to them by
 * setting the variable from the file when it is unset.
 */
#include "hostopt.h"
#include "gamedesc.h"
#include "display.h"
#include "pvr.h"
#include "rendersel.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* the defaults, also for test programs that never call hostopt_init */
hostopt g_hostopt = {.scale = 2, .fullscreen_mode = DM_BORDERLESS, .gamma = GAMMA_DEFAULT, .pace_spin = 4, .oit = 1, .modvol = 1, .priority = PRIORITY_HIGH, .volume = 100, .dsp = 1, .rumble = 100,
                     .map = {DCB_A, DCB_B, DCB_X, DCB_Y, DCB_LTRIG, DCB_RTRIG, DCB_START, DCB_NONE, DCB_NONE},
                     .trap_strength = 40, .cheat_pulse_cap = 50, .stick_cam_sens = 100, .freecam_follow_delay = 2,
                     .kb = KBM_DEFAULTS_INIT, .mouse_sens = 40, .combat_mouse_sens = 20, .combat_edge_turn = 1, .combat_stick_sens = 100, .key_layout = KBM_LAYOUT_SPACE, .start_screen = 1, .vmu_cards = 1,
                     .look_deadzone = 15, .look_curve = 150, .cutscene_zoom = 1, .d2_move_deadzone = 10, .d2_snow_steps = 1,
                     .ff_fast_scenes = 1};
volatile int g_audio_volume_q15 = 32768;
volatile int g_present_gamma = GAMMA_DEFAULT;

/* hostopt.h: out = in^(1 / g) on the stored 8-bit values.  A pure power
 * keeps both ends (0 -> 0, 255 -> 255: nothing clips, black stays black) and
 * is monotonic; g > 1 lifts the dark end most, where Illbleed's detail sits
 * (it was made for CRT televisions, which showed more of it than a modern
 * display's sRGB curve does).  A separate brightness lift (black raised) is
 * left out on purpose: it greys the blacks, and the power curve already
 * brings up shadow detail.  Computed in double and rounded, so every caller
 * (the GPU pass through its table, the GDI picture, the calibration symbol)
 * gets the same 256 values. */
void hostopt_gamma_lut(int gamma_x100, uint8_t lut[256]) {
    if (gamma_x100 < GAMMA_MIN) gamma_x100 = GAMMA_MIN;
    if (gamma_x100 > GAMMA_MAX) gamma_x100 = GAMMA_MAX;
    const double e = 100.0 / (double)gamma_x100;
    for (int k = 0; k < 256; k++) {
        double v = gamma_x100 == GAMMA_DEFAULT ? (double)k : 255.0 * pow((double)k / 255.0, e);
        int r = (int)floor(v + 0.5);
        lut[k] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
    }
}

/* new choices go at the end: the click test's aspect=<n> and older tests use
 * the indices (illbleed.ini stores the names) */
const char *const hostopt_aspects[] = {"4:3", "16:9", "16:10", "21:9", "32:9", "auto"};
const int hostopt_naspects = 6;
/* the same float expressions as dm_auto_wide (display_modes.c), so Auto on a
 * 16:9 screen is exactly 16:9; auto's own entry is unused (hostopt_aspect_wide) */
static const float k_aspect_wide[] = {1.f, (16.f / 9.f) / (4.f / 3.f), (16.f / 10.f) / (4.f / 3.f), (21.f / 9.f) / (4.f / 3.f),
                                      (32.f / 9.f) / (4.f / 3.f), 0.f};

const char *const hostopt_dcb_names[DCB_COUNT] = {"none", "A", "B", "X", "Y", "Start", "Up", "Down",
                                                  "Left", "Right", "L", "R", "C", "Z", "D"};
const char *const hostopt_xb_names[XB_COUNT] = {"A", "B", "X", "Y", "LB", "RB", "Start", "LS", "RS"};

/* T_X100: a decimal kept in hundredths ("1.25" = 125; lo / hi in hundredths) */
enum { T_INT, T_ASPECT, T_TEXF, T_DCB, T_FCMODE, T_PRIO, T_SCALE, T_AA, T_DMODE, T_FSMODE, T_RES, T_PRESET, T_SPOT, T_KEYS, T_HUDF, T_X100, T_SAVEIND, T_RENDERER, T_FFAUDIO };
typedef struct {
    const char *key, *env;
    int *field;
    int type, lo, hi, def;
    int guest;
    int alias;             /* an old key read into another option's field; never written */
} opt_def;

const char *const hostopt_preset_names[3] = {"original", "enhanced", "custom"};
static const char *const k_spot_names[2] = {"off", "subtle"};
const char *const hostopt_saveind_names[3] = {"icon", "text", "off"};
const char *const hostopt_ffaudio_names[2] = {"muted", "on"};

#define O(f) &g_hostopt.f
static opt_def k_opts[] = {
    {"preset", "ILLBLEED_PRESET", O(preset), T_PRESET, 0, 2, PRESET_ORIGINAL, 0},
    {"aspect", "ILLBLEED_ASPECT", O(aspect), T_ASPECT, 0, ASPECT_AUTO, 0, 0},
    {"scale", "ILLBLEED_SCALE", O(scale), T_SCALE, 0, 8, 2, 0},
    {"aa", "ILLBLEED_AA", O(aa), T_AA, 0, AA_COUNT - 1, AA_OFF, 0},
    {"display_mode", "ILLBLEED_DISPLAY_MODE", O(display_mode), T_DMODE, 0, 2, DM_WINDOWED, 0},
    {"fullscreen_mode", "ILLBLEED_FULLSCREEN_MODE", O(fullscreen_mode), T_FSMODE, 1, 2, DM_BORDERLESS, 0},
    {"fullscreen_resolution", "ILLBLEED_FULLSCREEN_RESOLUTION", O(fullscreen_res), T_RES, 0, 0x7FFFFFFF, 0, 0},
    {"fullscreen_refresh", "ILLBLEED_FULLSCREEN_REFRESH", O(fullscreen_refresh), T_INT, 0, 1000, 0, 0},
    {"vsync", "ILLBLEED_VSYNC", O(vsync), T_INT, 0, 1, 0, 0},
    {"texture_filter", "ILLBLEED_TEXFILTER", O(tex_filter), T_TEXF, 0, 2, TEXF_GAME, 0},
    {"hud_filter", "ILLBLEED_HUD_FILTER", O(hud_filter), T_HUDF, 0, 1, HUDF_SMOOTH, 0},
    {"integer_scale", "ILLBLEED_INTEGER_SCALE", O(integer_scale), T_INT, 0, 1, 0, 0},
    {"gamma", "ILLBLEED_GAMMA", O(gamma), T_X100, GAMMA_MIN, GAMMA_MAX, GAMMA_DEFAULT, 0},
    {"dither", "ILLBLEED_DITHER", O(dither), T_INT, 0, 1, 0, 0},
    {"smooth_textures", "ILLBLEED_SMOOTH_TEXTURES", O(smooth_tex), T_INT, 0, 1, 0, 0},
    {"oit", "ILLBLEED_OIT", O(oit), T_INT, 0, 1, 1, 0},
    {"modvol", "ILLBLEED_MODVOL", O(modvol), T_INT, 0, 1, 1, 0},
    {"perf", "ILLBLEED_PERF", O(perf), T_INT, 0, 1, 0, 0},
    {"frame_graph", "ILLBLEED_FRAME_GRAPH", O(frame_graph), T_INT, 0, 1, 0, 0},
    {"pace_spin", "ILLBLEED_PACE_SPIN_MS", O(pace_spin), T_INT, 0, 16, 4, 0},
    {"priority", "ILLBLEED_PRIORITY", O(priority), T_PRIO, 0, 1, PRIORITY_HIGH, 0},
    {"volume", "ILLBLEED_VOLUME", O(volume), T_INT, 0, 100, 100, 0},
    {"audio_limiter", "ILLBLEED_AUDIO_LIMITER", O(limiter), T_INT, 0, 1, 0, 0},
    {"dsp", "ILLBLEED_AICA_DSP", O(dsp), T_INT, 0, 1, 1, 0},
    {"menu_sounds", "ILLBLEED_MENU_SOUNDS", O(menu_sounds), T_INT, 0, 1, 0, 0},
    {"rumble", "ILLBLEED_RUMBLE", O(rumble), T_INT, 0, 100, 100, 0},
    {"trap_rumble", "ILLBLEED_TRAP_RUMBLE", O(spot_hints), T_INT, 0, 1, SPOT_OFF, 0, 1},   /* old name */
    {"spot_hints", "ILLBLEED_SPOT_HINTS", O(spot_hints), T_SPOT, 0, 1, SPOT_OFF, 0},
    {"trap_strength", "ILLBLEED_TRAP_STRENGTH", O(trap_strength), T_INT, 0, 100, 40, 0},
    {"map_a", "ILLBLEED_MAP_A", O(map[XB_A]), T_DCB, 0, DCB_COUNT - 1, DCB_A, 0},
    {"map_b", "ILLBLEED_MAP_B", O(map[XB_B]), T_DCB, 0, DCB_COUNT - 1, DCB_B, 0},
    {"map_x", "ILLBLEED_MAP_X", O(map[XB_X]), T_DCB, 0, DCB_COUNT - 1, DCB_X, 0},
    {"map_y", "ILLBLEED_MAP_Y", O(map[XB_Y]), T_DCB, 0, DCB_COUNT - 1, DCB_Y, 0},
    {"map_lb", "ILLBLEED_MAP_LB", O(map[XB_LB]), T_DCB, 0, DCB_COUNT - 1, DCB_LTRIG, 0},
    {"map_rb", "ILLBLEED_MAP_RB", O(map[XB_RB]), T_DCB, 0, DCB_COUNT - 1, DCB_RTRIG, 0},
    {"map_start", "ILLBLEED_MAP_START", O(map[XB_START]), T_DCB, 0, DCB_COUNT - 1, DCB_START, 0},
    {"map_ls", "ILLBLEED_MAP_LS", O(map[XB_LTHUMB]), T_DCB, 0, DCB_COUNT - 1, DCB_NONE, 0},
    {"map_rs", "ILLBLEED_MAP_RS", O(map[XB_RTHUMB]), T_DCB, 0, DCB_COUNT - 1, DCB_NONE, 0},
    {"quick_saves", "ILLBLEED_QUICK_SAVES", O(quick_saves), T_INT, 0, 1, 0, 0},
    {"movie_skip", "ILLBLEED_MOVIE_SKIP", O(movie_skip), T_INT, 0, 1, 1, 0},
    {"movie_skip_hint", "ILLBLEED_MOVIE_SKIP_HINT", O(movie_skip_hint), T_INT, 0, 1, 0, 0},
    {"cutscene_fast_forward", "ILLBLEED_CUTSCENE_FAST_FORWARD", O(cutscene_ff), T_INT, 0, 1, 1, 0},
    {"ff_audio", "ILLBLEED_FF_AUDIO", O(ff_audio), T_FFAUDIO, 0, 1, FFAUDIO_MUTED, 0},
    {"first_person_toggle", "ILLBLEED_FIRST_PERSON_TOGGLE", O(first_person_toggle), T_INT, 0, 1, 0, 0},
    {"look_deadzone", "ILLBLEED_LOOK_DEADZONE", O(look_deadzone), T_INT, 0, 50, 15, 0},
    {"look_curve", "ILLBLEED_LOOK_CURVE", O(look_curve), T_X100, 100, 300, 150, 0},
    {"look_invert_y", "ILLBLEED_LOOK_INVERT_Y", O(look_invert_y), T_INT, 0, 1, 0, 0},
    {"movement", "ILLBLEED_MOVEMENT", O(d2_movement), T_INT, 0, 1, 0, 1},
    {"movement_deadzone", "ILLBLEED_MOVEMENT_DEADZONE", O(d2_move_deadzone), T_INT, 0, 40, 10, 0},   /* guest through movement */
    {"cutscene_zoom", "ILLBLEED_CUTSCENE_ZOOM", O(cutscene_zoom), T_INT, 0, 1, 1, 0},
    {"map_item_opens_map", "ILLBLEED_MAP_ITEM_OPENS_MAP", O(map_item_opens_map), T_INT, 0, 1, 0, 0},
    {"snow_steps", "ILLBLEED_SNOW_STEPS", O(d2_snow_steps), T_INT, 0, 1, 1, 0},
    {"lb_map", "ILLBLEED_LB_MAP", O(lb_map), T_INT, 0, 1, 0, 1},
    {"bumper_steps", "ILLBLEED_BUMPER_STEPS", O(bumper_steps), T_INT, 0, 1, 0, 1},
    {"outdoor_camera", "ILLBLEED_OUTDOOR_CAMERA", O(outdoor_camera), T_INT, 0, 1, 0, 1},
    {"smooth_slowdowns", "ILLBLEED_SMOOTH_SLOWDOWNS", O(smooth_slowdowns), T_INT, 0, 1, 0, 1},
    {"pad_quick_chord", "ILLBLEED_PAD_QUICK_CHORD", O(pad_quick_chord), T_INT, 0, 1, 0, 0},
    {"save_indicator", "ILLBLEED_SAVE_INDICATOR", O(save_indicator), T_SAVEIND, 0, 2, SAVEIND_ICON, 0},
    {"fast_loading", "ILLBLEED_FAST_LOADING", O(fast_loading), T_INT, 0, 1, 0, 1},
    {"run_full_tilt", "ILLBLEED_RUN_FULL_TILT", O(run_full_tilt), T_INT, 0, 1, 0, 1},
    {"menu_heading_jump", "ILLBLEED_MENU_HEADING_JUMP", O(menu_heading_jump), T_INT, 0, 1, 0, 1},
    {"map_zoom", "ILLBLEED_MAP_ZOOM", O(map_zoom), T_INT, 0, 1, 0, 1},
    {"minigame_stick_dpad", "ILLBLEED_MINIGAME_STICK_DPAD", O(minigame_stick_dpad), T_INT, 0, 1, 0, 1},
    {"cheat_invincible", "ILLBLEED_CHEAT_INVINCIBLE", O(cheat_invincible), T_INT, 0, 1, 0, 1},
    {"cheat_pulse", "ILLBLEED_CHEAT_PULSE", O(cheat_pulse), T_INT, 0, 1, 0, 1},
    {"cheat_pulse_cap", "ILLBLEED_CHEAT_PULSE_CAP", O(cheat_pulse_cap), T_INT, 40, 200, 50, 0},
    {"cheat_monitor", "ILLBLEED_CHEAT_MONITOR", O(cheat_monitor), T_INT, 0, 1, 0, 1},
    {"cheat_adrenaline", "ILLBLEED_CHEAT_ADRENALINE", O(cheat_adrenaline), T_INT, 0, 1, 0, 1},
    {"cheat_no_bleed", "ILLBLEED_CHEAT_NO_BLEED", O(cheat_no_bleed), T_INT, 0, 1, 0, 1},
    {"cheat_one_hit_kill", "ILLBLEED_CHEAT_ONE_HIT_KILL", O(cheat_one_hit_kill), T_INT, 0, 1, 0, 1},
    {"cheat_money", "ILLBLEED_CHEAT_MONEY", O(cheat_money), T_INT, 0, 1, 0, 1},
    {"cheat_no_encounters", "ILLBLEED_CHEAT_NO_ENCOUNTERS", O(cheat_no_encounters), T_INT, 0, 1, 0, 1},
    {"cheat_infinite_ammo", "ILLBLEED_CHEAT_INFINITE_AMMO", O(cheat_infinite_ammo), T_INT, 0, 1, 0, 1},
    {"freecam", "ILLBLEED_FREECAM", O(freecam), T_INT, 0, 1, 0, 1},
    {"freecam_mode", "ILLBLEED_FREECAM_MODE", O(freecam_mode), T_FCMODE, 0, 1, FREECAM_RETURN, 0},
    {"freecam_speed", "ILLBLEED_FREECAM_SPEED", O(stick_cam_sens), T_INT, 25, 300, 100, 0, 1},   /* old name, percent */
    {"stick_camera_sensitivity", "ILLBLEED_STICK_CAMERA_SENSITIVITY", O(stick_cam_sens), T_X100, 25, 300, 100, 0},
    {"freecam_follow_delay", "ILLBLEED_FREECAM_FOLLOW_DELAY", O(freecam_follow_delay), T_INT, 0, 10, 2, 0},
    {"cam3p_invert_x", "ILLBLEED_CAM3P_INVERT_X", O(cam3p_invert_x), T_INT, 0, 1, 0, 0},
    {"cam3p_invert_y", "ILLBLEED_CAM3P_INVERT_Y", O(cam3p_invert_y), T_INT, 0, 1, 0, 0},
    {"cam1p_invert_x", "ILLBLEED_CAM1P_INVERT_X", O(cam1p_invert_x), T_INT, 0, 1, 0, 0},
    {"cam1p_invert_y", "ILLBLEED_CAM1P_INVERT_Y", O(cam1p_invert_y), T_INT, 0, 1, 0, 0},
    {"cam1p_freelook", "ILLBLEED_CAM1P_FREELOOK", O(cam1p_freelook), T_INT, 0, 1, 0, 1},
    {"mouse_sensitivity", "ILLBLEED_MOUSE_SENS", O(mouse_sens), T_INT, 1, 200, 40, 0},
    {"combat_mouse_sensitivity", "ILLBLEED_COMBAT_MOUSE_SENS", O(combat_mouse_sens), T_INT, 1, 200, 20, 0},
    {"combat_aiming", "ILLBLEED_COMBAT_AIMING", O(combat_aim), T_INT, 0, 1, 0, 1},
    {"combat_stick_sensitivity", "ILLBLEED_COMBAT_STICK_SENS", O(combat_stick_sens), T_INT, 25, 300, 100, 0},   /* guest through combat_aiming */
    {"combat_edge_turn", "ILLBLEED_COMBAT_EDGE_TURN", O(combat_edge_turn), T_INT, 0, 1, 1, 0},
    {"mouse_invert_y", "ILLBLEED_MOUSE_INVERT_Y", O(mouse_invert_y), T_INT, 0, 1, 0, 0},
#define K(a, name, env) {"key_" name, "ILLBLEED_KEY_" env, O(kb[a]), T_KEYS, 0, 0x7FFFFFFF, 0, 0}
    K(KA_FORWARD, "forward", "FORWARD"), K(KA_BACK, "back", "BACK"), K(KA_LEFT, "left", "LEFT"),
    K(KA_RIGHT, "right", "RIGHT"), K(KA_WALK, "walk", "WALK"), K(KA_ACTION, "action", "ACTION"),
    K(KA_CANCEL, "cancel", "CANCEL"), K(KA_ATTACK, "attack", "ATTACK"), K(KA_CONTEXT, "context", "CONTEXT"),
    K(KA_MAP, "map", "MAP"),
    K(KA_START, "start", "START"), K(KA_RECENTRE, "recentre", "RECENTRE"),
    K(KA_FIRST, "first_person", "FIRST_PERSON"), K(KA_DUP, "dpad_up", "DPAD_UP"),
    K(KA_DDOWN, "dpad_down", "DPAD_DOWN"), K(KA_DLEFT, "dpad_left", "DPAD_LEFT"),
    K(KA_DRIGHT, "dpad_right", "DPAD_RIGHT"),
#undef K
    {"key_layout", "ILLBLEED_KEY_LAYOUT", O(key_layout), T_INT, 0, KBM_LAYOUT_MAX, KBM_LAYOUT_SPACE, 0},
    {"bugreport_savestate", "ILLBLEED_BUGREPORT_SAVESTATE", O(bugreport_state), T_INT, 0, 1, 0, 0},
    {"bugreport_strip", "ILLBLEED_BUGREPORT_STRIP", O(bugreport_strip), T_INT, 0, 1, 1, 0},
    {"developer_menu", "ILLBLEED_DEVELOPER_MENU", O(developer_menu), T_INT, 0, 1, 0, 0},
    {"start_screen", "ILLBLEED_START_SCREEN", O(start_screen), T_INT, 0, 1, 1, 0},
    {"show_advanced", "ILLBLEED_SHOW_ADVANCED", O(show_advanced), T_INT, 0, 1, 0, 0},
    {"update_check", "ILLBLEED_UPDATE_CHECK", O(update_check), T_INT, 0, 1, 0, 0},
    {"vmu_cards", "ILLBLEED_VMU_CARDS", O(vmu_cards), T_INT, 1, 4, 1, 0},
    {"renderer", "ILLBLEED_RENDERER", O(renderer), T_RENDERER, 0, 2, RENDERER_AUTO, 0},
    {"vulkan_crashed", "ILLBLEED_VULKAN_CRASHED", O(vulkan_crashed), T_INT, 0, 1, 0, 0},
};
#undef O
#define NOPTS ((int)(sizeof k_opts / sizeof k_opts[0]))

static char g_ini[1024];

/* key bindings: the defaults are kbm.h's or the game's own (gamedesc.h
 * kbm; packed, not in the table), and so is the layout number written */
static int opt_default(const opt_def *o) {
    if (o->type == T_KEYS) return game_kbm_defaults()[o->field - g_hostopt.kb];
    if (o->field == &g_hostopt.key_layout) return game_kbm_layout_version();
    return o->def;
}

float hostopt_aspect_wide(int idx) {
    if (idx == ASPECT_AUTO) return pvr_wide_auto() ? pvr_wide_factor() : 1.f;
    return idx >= 0 && idx < hostopt_naspects ? k_aspect_wide[idx] : 1.f;
}

void hostopt_apply_aspect(int idx) {
    pvr_set_wide_auto(idx == ASPECT_AUTO);
    if (idx == ASPECT_AUTO) display_aspect_auto_now();
    else pvr_set_wide_factor(hostopt_aspect_wide(idx));
}

static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

/* value text -> int; returns 0 if it does not parse */
static int parse(const opt_def *o, const char *v, int *out) {
    int x = 0, lo = o->lo;
    switch (o->type) {
    case T_ASPECT:
        for (int i = 0; i < hostopt_naspects; i++)
            if (!strcmp(v, hostopt_aspects[i]) || (i == ASPECT_AUTO && ieq(v, "auto"))) { *out = i; return 1; }
        return 0;
    case T_TEXF:
        if (ieq(v, "game") || ieq(v, "bilinear") || !strcmp(v, "0")) x = TEXF_GAME;
        else if (ieq(v, "nearest") || ieq(v, "point") || !strcmp(v, "1")) x = TEXF_NEAREST;
        else if (ieq(v, "anisotropic") || ieq(v, "aniso") || !strcmp(v, "2")) x = TEXF_ANISO;
        else return 0;
        *out = x;
        return 1;
    case T_DCB:
        for (int i = 0; i < DCB_COUNT; i++)
            if (ieq(v, hostopt_dcb_names[i])) { *out = i; return 1; }
        return 0;
    case T_HUDF:
        if (ieq(v, "smooth") || ieq(v, "game") || !strcmp(v, "0")) *out = HUDF_SMOOTH;
        else if (ieq(v, "sharp") || !strcmp(v, "1")) *out = HUDF_SHARP;
        else return 0;
        return 1;
    case T_SAVEIND:
        for (int i = 0; i < 3; i++)
            if (ieq(v, hostopt_saveind_names[i]) || (v[0] == '0' + i && !v[1])) { *out = i; return 1; }
        return 0;
    case T_FFAUDIO:
        for (int i = 0; i < 2; i++)
            if (ieq(v, hostopt_ffaudio_names[i]) || (v[0] == '0' + i && !v[1])) { *out = i; return 1; }
        return 0;
    case T_FCMODE:
        if (ieq(v, "return") || !strcmp(v, "0")) *out = FREECAM_RETURN;
        else if (ieq(v, "hold") || !strcmp(v, "1")) *out = FREECAM_HOLD;
        else return 0;
        return 1;
    case T_PRIO:
        if (ieq(v, "normal") || !strcmp(v, "0")) *out = PRIORITY_NORMAL;
        else if (ieq(v, "high") || !strcmp(v, "1")) *out = PRIORITY_HIGH;
        else return 0;
        return 1;
    case T_SCALE:
        if (ieq(v, "auto") || !strcmp(v, "0")) { *out = 0; return 1; }
        lo = 1;   /* a number: 1..8 */
        break;
    case T_AA:
        for (int i = 0; i < AA_COUNT; i++)
            if (ieq(v, dm_aa_names[i])) { *out = i; return 1; }
        if (!strcmp(v, "0")) { *out = AA_OFF; return 1; }
        return 0;
    case T_DMODE:
        for (int i = 0; i < 3; i++)
            if (ieq(v, dm_mode_names[i]) || (v[0] == '0' + i && !v[1])) { *out = i; return 1; }
        if (ieq(v, "fullscreen")) { *out = DM_BORDERLESS; return 1; }
        return 0;
    case T_FSMODE:
        if (ieq(v, "borderless") || !strcmp(v, "1")) *out = DM_BORDERLESS;
        else if (ieq(v, "exclusive") || !strcmp(v, "2")) *out = DM_EXCLUSIVE;
        else return 0;
        return 1;
    case T_RES: {
        int w, h;
        if (!dm_parse_res(v, &w, &h)) return 0;
        *out = w << 16 | h;
        return 1;
    }
    case T_KEYS: {   /* "E, Space, Enter" / "none" (kbm.h names) */
        /* F1, F5, F9 and F12 are the window's own (Settings, save states, bug
         * report): dropped as the menu refuses them (key_action = F9 both
         * loaded a state and pressed A); a list of only those is ignored */
        int p;
        if (!kbm_bind_parse(v, &p)) return 0;
        int kept = p;
        for (int s = 0; s < KBM_SLOTS; s++) {
            int vk = kbm_bind_get(p, s);
            if (vk && kbm_key_reserved(vk)) kept = kbm_bind_remove(kept, vk);
        }
        if (kept != p) fprintf(stderr, "[settings] %s: reserved key(s) not bound (F1, F5, F9, F12)\n", o->key);
        if (p && !kept) return 0;
        *out = kept;
        return 1;
    }
    case T_X100: {   /* "1.25", "1", "0.6" */
        char *end;
        double d = strtod(v, &end);
        if (end == v || d != d) return 0;
        while (isspace((unsigned char)*end)) end++;
        if (*end) return 0;
        d = floor(d * 100.0 + 0.5);
        x = d < (double)lo ? lo : d > (double)o->hi ? o->hi : (int)d;
        *out = x;
        return 1;
    }
    case T_PRESET:
        for (int i = 0; i < 3; i++)
            if (ieq(v, hostopt_preset_names[i]) || (v[0] == '0' + i && !v[1])) { *out = i; return 1; }
        return 0;
    case T_RENDERER:
        return rsel_parse_renderer(v, out);
    case T_SPOT:
        for (int i = 0; i < 2; i++)
            if (ieq(v, k_spot_names[i]) || (v[0] == '0' + i && !v[1])) { *out = i; return 1; }
        /* "guided" / 2: an unbuilt placeholder mode, dropped before 1.0; an
         * old ini or variable with it loads as subtle (and is saved as subtle) */
        if (ieq(v, "guided") || !strcmp(v, "2")) { *out = SPOT_SUBTLE; return 1; }
        return 0;
    default: break;
    }
    char *end;
    long l = strtol(v, &end, 10);
    if (end == v) return 0;
    x = (int)l;
    if (x < lo) x = lo;
    if (x > o->hi) x = o->hi;
    *out = x;
    return 1;
}

static void format(const opt_def *o, int v, char *buf, size_t cap) {
    switch (o->type) {
    case T_ASPECT: snprintf(buf, cap, "%s", hostopt_aspects[v >= 0 && v < hostopt_naspects ? v : 0]); break;
    case T_TEXF: snprintf(buf, cap, "%s", v == TEXF_NEAREST ? "nearest" : v == TEXF_ANISO ? "anisotropic" : "game"); break;
    case T_DCB: snprintf(buf, cap, "%s", hostopt_dcb_names[v >= 0 && v < DCB_COUNT ? v : 0]); break;
    case T_FCMODE: snprintf(buf, cap, "%s", v == FREECAM_HOLD ? "hold" : "return"); break;
    case T_HUDF: snprintf(buf, cap, "%s", v == HUDF_SHARP ? "sharp" : "smooth"); break;
    case T_SAVEIND: snprintf(buf, cap, "%s", hostopt_saveind_names[v >= 0 && v < 3 ? v : 0]); break;
    case T_FFAUDIO: snprintf(buf, cap, "%s", hostopt_ffaudio_names[v == FFAUDIO_ON ? FFAUDIO_ON : FFAUDIO_MUTED]); break;
    case T_PRIO: snprintf(buf, cap, "%s", v == PRIORITY_NORMAL ? "normal" : "high"); break;
    case T_SCALE:
        if (v <= 0) snprintf(buf, cap, "auto");
        else snprintf(buf, cap, "%d", v);
        break;
    case T_AA: snprintf(buf, cap, "%s", dm_aa_names[v >= 0 && v < AA_COUNT ? v : 0]); break;
    case T_DMODE: snprintf(buf, cap, "%s", dm_mode_names[v >= 0 && v < 3 ? v : 0]); break;
    case T_FSMODE: snprintf(buf, cap, "%s", v == DM_EXCLUSIVE ? "exclusive" : "borderless"); break;
    case T_RES:
        if (v <= 0) snprintf(buf, cap, "desktop");
        else snprintf(buf, cap, "%dx%d", (v >> 16) & 0x7FFF, v & 0xFFFF);
        break;
    case T_PRESET: snprintf(buf, cap, "%s", hostopt_preset_names[v >= 0 && v < 3 ? v : PRESET_CUSTOM]); break;
    case T_SPOT: snprintf(buf, cap, "%s", k_spot_names[v == SPOT_OFF ? SPOT_OFF : SPOT_SUBTLE]); break;
    case T_KEYS: kbm_bind_format(v, buf, cap); break;
    case T_RENDERER: snprintf(buf, cap, "%s", rsel_renderer_names[v >= 0 && v < 3 ? v : 0]); break;
    case T_X100: snprintf(buf, cap, "%d.%02d", v / 100, v % 100); break;   /* lo >= 0 */
    default: snprintf(buf, cap, "%d", v); break;
    }
}

static const opt_def *find(const char *key) {
    for (int i = 0; i < NOPTS; i++)
        if (ieq(key, k_opts[i].key)) return &k_opts[i];
    return NULL;
}

/* an option the running game never reads (gamedesc.h unused_options; its old
 * names with it, by field): not written, not a preset option, read and
 * ignored */
static int opt_unused(const opt_def *o) {
    const char *const *u = game_ops()->unused_options;
    if (!u || !o) return 0;
    for (; *u; u++) {
        const opt_def *x = find(*u);
        if (x && x->field == o->field) return 1;
    }
    return 0;
}

static char g_env_ours[NOPTS];   /* load() set this variable (a reload takes it back) */
/* An ILLBLEED_* variable fixes an option for one run; it must not end up in
 * illbleed.ini when the file is saved for another change (a volume change
 * after a launch with ILLBLEED_CHEAT_INVINCIBLE=1 wrote cheat_invincible = 1
 * for every later launch).  So load() keeps each option's value from the file
 * (or the defaults and the file's preset) and the value after the variables,
 * and hostopt_save writes the file's value for an option a variable fixed
 * that the session has not changed since. */
static int g_file_val[NOPTS];    /* as illbleed.ini had it */
static int g_load_val[NOPTS];    /* after the environment */
static char g_env_fixed[NOPTS];  /* a player's variable set it (ILLBLEED_PRESET: every preset option) */
static float g_aspect_env_x;     /* ILLBLEED_ASPECT=x<factor>: the factor (else 0) */
static int g_aspect_env_idx;     /* ... and the menu entry shown for it (the nearest ratio) */
/* Set this session: changed since load (seen by hostopt_session_note, which
 * the Settings screen calls at every change, and hostopt_save), or a preset
 * chosen in the UI (every preset option and the label, hostopt_preset_choose).
 * A deliberate choice equal to the variable's value is the player's and is
 * written; value equality with g_load_val could not tell (review round 2 N7:
 * Original picked under ILLBLEED_FREECAM=0 with an Enhanced ini kept the
 * file's free camera on). */
static char g_session_set[NOPTS];
static int g_session_snap[NOPTS];
void hostopt_session_note(void) {
    for (int i = 0; i < NOPTS; i++) {
        if (*k_opts[i].field != g_session_snap[i]) g_session_set[i] = 1;
        g_session_snap[i] = *k_opts[i].field;
    }
}
int hostopt_session_flag(const int *field) {
    for (int i = 0; i < NOPTS; i++)
        if (k_opts[i].field == field && g_session_set[i]) return 1;
    return 0;
}
/* after the revert put the value back: the revert itself is not a choice */
void hostopt_session_restore(const int *field, int set) {
    hostopt_session_note();   /* the value going back is seen here, not at the next change */
    for (int i = 0; i < NOPTS; i++)
        if (k_opts[i].field == field) g_session_set[i] = (char)(set != 0);
}

/* the running game never reads this option (gamedesc.h unused_options) */
int hostopt_opt_unused(const char *key) { return opt_unused(find(key)); }

/* fixed by the player's environment (not a variable load() set for a module) */
int hostopt_env_set(const char *key) {
    const opt_def *o = find(key);
    if (o && g_env_ours[o - k_opts]) return 0;
    const char *e = o ? getenv(o->env) : NULL;
    return e && *e;
}

static void ini_path_init(void) {
    const char *e = getenv("ILLBLEED_INI");
    if (e && *e) {
        if (ieq(e, "none") || !strcmp(e, "0")) g_ini[0] = 0;
        else snprintf(g_ini, sizeof g_ini, "%s", e);
        return;
    }
#ifdef _WIN32
    char d[1024];
    DWORD n = GetModuleFileNameA(NULL, d, (DWORD)sizeof d);
    if (n == 0 || n >= sizeof d) { snprintf(g_ini, sizeof g_ini, "%s", game_ini_name()); return; }
    char *s = strrchr(d, '\\');
    if (s) s[1] = 0;
    else d[0] = 0;
    snprintf(g_ini, sizeof g_ini, "%s%s", d, game_ini_name());
    if (strcmp(game_ini_name(), GAME_FIRST_INI)) {   /* settings from before the game had its name (oldnames.c) */
        char old[sizeof d + 32];
        snprintf(old, sizeof old, "%s" GAME_FIRST_INI, d);
        oldname_copy(g_ini, old);
    }
#else
    snprintf(g_ini, sizeof g_ini, "%s", game_ini_name());
#endif
}

const char *hostopt_ini_path(void) { return g_ini; }

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

/* An inline comment ends the line: "map_lb = 1   # default 0" (a bug
 * report's settings.txt, hostopt_format_active) is "map_lb = 1".  A '#' inside
 * double quotes is kept (no option's value has one today: key names, numbers
 * and words only).  Trailing white space goes with it (trim). */
static void strip_inline_comment(char *s) {
    int quoted = 0;
    for (char *p = s; *p; p++) {
        if (*p == '"') quoted = !quoted;
        else if (*p == '#' && !quoted) { *p = 0; break; }
    }
}

static void set_env(const char *name, const char *v) {
#ifdef _WIN32
    _putenv_s(name, v);
#else
    setenv(name, v, 1);
#endif
}

/* ---- presets ----
 * Original = every preset option at its default (k_opts), so a fresh start
 * without illbleed.ini is exactly Original and runs the game as the
 * Dreamcast does.  Enhanced values below.  Keys of options this build does
 * not have are skipped (the display options arrive with display.h). */
#if defined(__has_include)
#if __has_include("display.h")
#define HAVE_DISPLAY_MODES 1
#endif
#endif
/* the presets every game has; a game adds its own entries in its descriptor
 * (gamedesc.h game_desc_ops.presets: D2's in game_d2.c), after these */
static const game_preset k_presets[] = {
    {"aspect", ASPECT_AUTO},          /* the screen's own (16:9 on a 16:9 screen); was 16:9 before v0.7.27 */
#ifdef HAVE_DISPLAY_MODES
    {"display_mode", 1},              /* borderless fullscreen */
    {"fullscreen_mode", 1},           /* Alt+Enter goes to borderless */
    {"scale", 0},                     /* auto */
    {"aa", 2},                        /* msaa4 */
#endif
    {"texture_filter", TEXF_GAME},
    {"hud_filter", HUDF_SHARP},       /* crisp HUD, text and menus at a high internal resolution */
    {"smooth_textures", 1},          /* generated mipmaps + anisotropic: no shimmer at a distance */
    {"fast_loading", 1},              /* disc reads at once; Original keeps the drive's timing */
    {"freecam", 1},                 /* right-stick camera */
    /* the right-stick camera keeps the angle you set when the stick is let go
     * (the owner, 0.6.1); it was return (ease back) until then, and an ini
     * saved as Enhanced with return holds that old preset value (load) */
    {"freecam_mode", FREECAM_HOLD},
    /* stick_camera_sensitivity (was freecam_speed) is not one: a personal
     * setting like the mouse's, 1.00 until the player changes it */
    {"freecam_follow_delay", 0},      /* never re-centres by itself (L does, as in the game) */
    {"cam3p_invert_x", 0},            /* right = turn right */
    {"cam3p_invert_y", 0},            /* up = look up */
    /* the game's own first-person look: x right = turn right, y pushed up =
     * look down (flight style).  Enhanced flips Y only, so up = look up. */
    {"cam1p_invert_x", 0},
    {"cam1p_invert_y", 1},
    {"cam1p_freelook", 1},            /* first person: look all round (mouse / right stick too) */
    {"run_full_tilt", 1},
    {"menu_heading_jump", 1},         /* L / R in the Items list: previous / next heading */
    {"map_zoom", 1},                  /* L / R or the wheel on the in-game map: zoom out / in */
    {"minigame_stick_dpad", 1},       /* the stick as the D-pad in the bonus minigame */
    {"spot_hints", SPOT_SUBTLE},
    {"quick_saves", 1},               /* F5 / F9 anywhere; Original saves only where the game lets you */
    {"menu_sounds", 1},               /* sounds in Settings, the start screen and the quick menu (ui_sound.h) */
};
#define NSHARED_PRESET ((int)(sizeof k_presets / sizeof k_presets[0]))
/* this game's preset entries: the shared ones, then the game's */
static int preset_n(void) { return NSHARED_PRESET + game_ops()->npresets; }
static const game_preset *preset_at(int i) { return i < NSHARED_PRESET ? &k_presets[i] : &game_ops()->presets[i - NSHARED_PRESET]; }
#define NPRESET preset_n()
/* Original's value of preset entry i (option o): the option's default, unless
 * the game's entry names its own (gamedesc.h game_preset.has_original) */
static int preset_orig(int i, const opt_def *o) { return preset_at(i)->has_original ? preset_at(i)->original : o->def; }
/* preset entry i's option; NULL when this build lacks it or the game never
 * reads it (gamedesc.h unused_options: then no preset sets or matches it) */
static const opt_def *preset_opt(int i) {
    const opt_def *o = find(preset_at(i)->key);
    return o && !opt_unused(o) ? o : NULL;
}

int hostopt_preset_value(int preset, const char *key) {
    for (int i = 0; i < NPRESET; i++) {
        if (!ieq(key, preset_at(i)->key)) continue;
        const opt_def *o = preset_opt(i);
        if (!o) return -1;
        return preset == PRESET_ENHANCED ? preset_at(i)->enhanced : preset_orig(i, o);
    }
    return -1;
}

void hostopt_preset_apply(int preset) {
    if (preset != PRESET_ORIGINAL && preset != PRESET_ENHANCED) return;
    for (int i = 0; i < NPRESET; i++) {
        const opt_def *o = preset_opt(i);
        if (o) *o->field = preset == PRESET_ENHANCED ? preset_at(i)->enhanced : preset_orig(i, o);
    }
    g_hostopt.preset = preset;
}

/* a preset chosen in the UI: its options and the label are the player's */
void hostopt_preset_choose(int preset) {
    hostopt_session_note();   /* anything changed before it is seen first */
    hostopt_preset_apply(preset);
    for (int i = 0; i < NPRESET; i++) {
        const opt_def *o = preset_opt(i);
        if (!o) continue;
        for (int j = 0; j < NOPTS; j++)   /* the aliases of the same field too */
            if (k_opts[j].field == o->field) g_session_set[j] = 1;
    }
    for (int j = 0; j < NOPTS; j++)
        if (k_opts[j].field == &g_hostopt.preset) g_session_set[j] = 1;
    hostopt_session_note();
}

int hostopt_preset_match(int preset) {
    if (preset != PRESET_ORIGINAL && preset != PRESET_ENHANCED) return 0;
    for (int i = 0; i < NPRESET; i++) {
        const opt_def *o = preset_opt(i);
        if (o && *o->field != (preset == PRESET_ENHANCED ? preset_at(i)->enhanced : preset_orig(i, o))) return 0;
    }
    return 1;
}

void hostopt_preset_touch(void) {
    if (hostopt_preset_match(g_hostopt.preset)) return;
    g_hostopt.preset = hostopt_preset_match(PRESET_ORIGINAL)   ? PRESET_ORIGINAL
                       : hostopt_preset_match(PRESET_ENHANCED) ? PRESET_ENHANCED
                                                               : PRESET_CUSTOM;
}

/* ---- developer mode (hostopt.h) ---- */
static int g_dev_flag;   /* --dev */
static int g_dev_file;   /* developer_menu as illbleed.ini has it (written back as is) */
static const char *g_dev_how;   /* switched this session: "Settings" (Help > Advanced) */

void hostopt_set_dev_flag(int on) { g_dev_flag = on != 0; }
int hostopt_developer(void) { return g_dev_flag || g_hostopt.developer_menu; }

const char *hostopt_developer_source(void) {
    if (g_dev_flag) return "--dev";
    if (g_dev_how) return g_dev_how;
    if (hostopt_env_set("developer_menu")) return "ILLBLEED_DEVELOPER_MENU";
    return g_dev_file ? game_ini_name() : "default";
}

/* switch what is in effect (also off from --dev, for this session) and save
 * it, unless save is 0 (the caller saves later) */
static int dev_set(int on, const char *how, const char *log, int save) {
    g_dev_flag = 0;
    g_hostopt.developer_menu = on;
    g_dev_file = on;
    g_dev_how = how;
    if (save) hostopt_save();
    fprintf(stderr, "[settings] developer mode %s (%s)%s\n", on ? "on" : "off", log, save ? "" : ", saved later");
    return on;
}
int hostopt_developer_set(int on) { return dev_set(on != 0, "Settings", "Settings", 1); }
int hostopt_developer_set_unsaved(int on) { return dev_set(on != 0, "Settings", "Settings", 0); }

/* the Space layout migration at the last load (KBM_MIGRATED_*, 0 = none) */
static int g_keys_migrated;
const char *hostopt_take_keys_notice(void) {
    int m = g_keys_migrated;
    g_keys_migrated = 0;
    if (m == KBM_MIGRATED_SWAP) return "Space now jumps (and attacks in a fight); E examines";
    if (m == KBM_MIGRATED_ADDED) return "Space now also jumps (and attacks in a fight)";
    return NULL;
}

static int g_first_launch;
int hostopt_first_launch(void) { return g_first_launch; }
void hostopt_first_launch_done(void) { g_first_launch = 0; }

static int g_update_chosen;   /* illbleed.ini has update_check (or the player chose it now) */
int hostopt_update_check_chosen(void) { return g_update_chosen || hostopt_env_set("update_check"); }
void hostopt_update_check_set(int on) {
    g_hostopt.update_check = on != 0;
    g_update_chosen = 1;
    hostopt_session_note();
}

/* the modules that read their variable at start-up get the value */
static int startup_var(const opt_def *o) {
    return o->field == &g_hostopt.aspect || o->field == &g_hostopt.scale || o->field == &g_hostopt.oit ||
           o->field == &g_hostopt.modvol || o->field == &g_hostopt.limiter || o->field == &g_hostopt.dsp ||
           o->field == &g_hostopt.vsync;
}

/* Load order: defaults; the file's `preset` (original / enhanced: its values
 * first); the file's other keys; ILLBLEED_PRESET; the other variables.  The
 * label: a file with settings but no `preset` key (written before presets
 * existed) is Custom and keeps every value; a stored preset whose values no
 * longer all hold is Custom; no file, or one with nothing in it, is the
 * first launch (Original values until the player picks). */
static void load(void) {
    for (int i = 0; i < NOPTS; i++) {
        *k_opts[i].field = opt_default(&k_opts[i]);
        if (g_env_ours[i]) { set_env(k_opts[i].env, ""); g_env_ours[i] = 0; }
    }
    g_first_launch = 0;
    g_update_chosen = 0;
    ini_path_init();
    int from_file = 0, file_preset = -1;
    static struct { const opt_def *o; int x; } ent[256];
    int nent = 0;
    FILE *f = g_ini[0] ? fopen(g_ini, "r") : NULL;
    if (f) {
        char line[512];
        int lineno = 0;
        while (fgets(line, sizeof line, f)) {
            lineno++;
            char *s = trim(line);
            if (!*s || *s == '#' || *s == ';' || *s == '[') continue;
            strip_inline_comment(s);
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = 0;
            char *k = trim(s), *v = trim(eq + 1);
            const opt_def *o = find(k);
            int x;
            if (!o || !parse(o, v, &x)) {
                fprintf(stderr, "[settings] %s:%d: ignored '%s'\n", g_ini, lineno, k);
                continue;
            }
            /* another game's option (an ini shared with, or older than, the
             * split): read and ignored, the option keeps its default, and the
             * next save leaves it out */
            if (opt_unused(o)) {
                fprintf(stderr, "[settings] %s:%d: '%s' is not a %s option: ignored\n", g_ini, lineno, k,
                        game_text_get()->game_name);
                continue;
            }
            if (o->field == &g_hostopt.preset) { file_preset = x; continue; }
            if (nent < (int)(sizeof ent / sizeof ent[0])) { ent[nent].o = o; ent[nent].x = x; nent++; }
            /* setup writes update_check before the game's first start: that
             * key alone is not "settings" (the first launch still asks) */
            if (o->field == &g_hostopt.update_check) { g_update_chosen = 1; continue; }
            /* the renderer and the crash guard's record (rendersel.h) are
             * written at start-up when a Vulkan start died: not settings either */
            if (o->field == &g_hostopt.renderer || o->field == &g_hostopt.vulkan_crashed) continue;
            /* nor the movie skip's "hint shown" flag (not a setting: the game writes it) */
            if (o->field == &g_hostopt.movie_skip_hint) continue;
            from_file++;
        }
        fclose(f);
    }
    /* original / enhanced; custom: nothing.  No settings in the file (the
     * first launch): Original's values, which differ from the defaults only
     * where a game's entry names its own (gamedesc.h game_preset.original) */
    hostopt_preset_apply(file_preset < 0 && !from_file ? PRESET_ORIGINAL : file_preset);
    for (int i = 0; i < nent; i++) {
        /* Enhanced's aspect was 16:9 until it became Auto: an ini saved as
         * Enhanced with 16:9 holds the old preset value, so it takes the new
         * one (the same picture on a 16:9 screen) and stays Enhanced */
        if (file_preset == PRESET_ENHANCED && ent[i].o->field == &g_hostopt.aspect && ent[i].x == ASPECT_16_9) {
            fprintf(stderr, "[settings] Enhanced: aspect 16:9 in the ini is the old preset value: Auto\n");
            continue;
        }
        /* likewise the right-stick camera's return (ease back), Enhanced's
         * until dc-runtime 0.4.0: it keeps the angle now */
        if (file_preset == PRESET_ENHANCED && ent[i].o->field == &g_hostopt.freecam_mode && ent[i].x == FREECAM_RETURN) {
            fprintf(stderr, "[settings] Enhanced: freecam_mode return in the ini is the old preset value: hold\n");
            continue;
        }
        /* the game's own old preset values (gamedesc.h ini_migrate; D2: the shoulder buttons of 0.5.6) */
        if (game_ops()->ini_migrate && game_ops()->ini_migrate(file_preset, ent[i].o->field, ent[i].x)) continue;
        *ent[i].o->field = ent[i].x;
    }
    g_keys_migrated = 0;
    if (from_file) {
        int had_context = 0, had_action = 0, had_attack = 0, file_layout = 0;
        uint8_t had_key[KA_COUNT] = {0};
        for (int i = 0; i < nent; i++) {
            had_context |= ent[i].o->field == &g_hostopt.kb[KA_CONTEXT];
            had_action |= ent[i].o->field == &g_hostopt.kb[KA_ACTION];
            had_attack |= ent[i].o->field == &g_hostopt.kb[KA_ATTACK];
            if (ent[i].o->field == &g_hostopt.key_layout) file_layout = ent[i].x;
            if (ent[i].o->type == T_KEYS) had_key[ent[i].o->field - g_hostopt.kb] = 1;
        }
        /* an ini from v0.7.31 or older: a missing action / attack line meant
         * that build's default, not this one's (kbm_migrate_space) */
        if (file_layout < KBM_LAYOUT_SPACE) {
            if (!had_action) g_hostopt.kb[KA_ACTION] = KBM_V0731_ACTION_DEFAULT;
            if (!had_attack) g_hostopt.kb[KA_ATTACK] = KBM_V0731_ATTACK_DEFAULT;
        }
        /* v0.7.15: Mouse1 moved from attack to context (kbm.h) */
        if (kbm_migrate_context(g_hostopt.kb, had_context))
            fprintf(stderr, "[settings] key bindings: an ini from before the context binding (action or attack): "
                            "attack %s, context %s\n",
                    kbm_bind_has(g_hostopt.kb[KA_ATTACK], KBM_VK_LBUTTON) ? "keeps Mouse1" : "without Mouse1",
                    kbm_bind_has(g_hostopt.kb[KA_CONTEXT], KBM_VK_LBUTTON) ? "Mouse1" : "without Mouse1");
        /* v0.7.32: Space jumps / attacks (X), E / Enter examine (A), F unbound */
        if (file_layout < KBM_LAYOUT_SPACE) {
            char ab[48], xb[48];
            g_keys_migrated = kbm_migrate_space(g_hostopt.kb);
            kbm_bind_format(g_hostopt.kb[KA_ACTION], ab, sizeof ab);
            kbm_bind_format(g_hostopt.kb[KA_ATTACK], xb, sizeof xb);
            fprintf(stderr, "[settings] key bindings: an ini from before the Space layout: %s (action %s, attack %s)\n",
                    g_keys_migrated == KBM_MIGRATED_SWAP    ? "Space moved to attack, F unbound"
                    : g_keys_migrated == KBM_MIGRATED_ADDED ? "Space added to attack"
                                                            : "the player's own, kept",
                    ab, xb);
        }
        /* a game with its own keys whose defaults have changed since the file
         * (kbm.h kbm_game; D2 0.6.2: the triggers' keys).  Its own notice is
         * the changelog: nothing on screen */
        const kbm_game *gk = game_ops()->kbm;
        if (gk) {
            if (file_layout < gk->layout_version) {
                int moved = kbm_migrate_defaults(g_hostopt.kb, had_key, gk->old_defaults, gk->defaults);
                fprintf(stderr, "[settings] key bindings: an ini from before key layout %d: %s\n", gk->layout_version,
                        moved ? "the old defaults, moved to the new ones" : "the player's own, kept");
            }
            g_keys_migrated = 0;
        }
        g_hostopt.key_layout = game_kbm_layout_version();   /* migrated (or kept): the next save says so */
    }
    /* quick saves: every build before the option had F5 / F9 on.  A custom
     * ini without the key, or one without a preset key (always custom), is
     * such a player's own mix: it keeps them on.  original / enhanced files
     * take the preset's value above. */
    if (file_preset == PRESET_CUSTOM || (file_preset < 0 && from_file)) {
        int had_quick = 0;
        for (int i = 0; i < nent; i++) had_quick |= ent[i].o->field == &g_hostopt.quick_saves;
        if (!had_quick) g_hostopt.quick_saves = 1;
        /* v0.7.26's minigame_stick_dpad: a custom ini from before it takes
         * the Enhanced value (on), not the default.  A file without the key
         * can't mean the player chose off: the key didn't exist (owner,
         * v0.7.26 walk-through: Custom players mostly started from Enhanced) */
        int had_mg = 0;
        for (int i = 0; i < nent; i++) had_mg |= ent[i].o->field == &g_hostopt.minigame_stick_dpad;
        if (!had_mg && !opt_unused(find("minigame_stick_dpad"))) g_hostopt.minigame_stick_dpad = 1;
        /* A preset option the custom ini does not have (new in this build)
         * takes Enhanced's value when the ini is mostly Enhanced: of the
         * preset options where the two presets differ, the ini has at least
         * half, and more of those are at Enhanced's value than at Original's.
         * Otherwise it keeps the default (Original's).  An option the ini has
         * is never changed. */
        int as_enh = 0, as_orig = 0, ndiff = 0, seen = 0;
        for (int i = 0; i < NPRESET; i++) {
            const opt_def *o = preset_opt(i);
            if (!o || preset_at(i)->enhanced == preset_orig(i, o)) continue;
            ndiff++;
            for (int j = 0; j < nent; j++) {
                if (ent[j].o->field != o->field) continue;
                seen++;
                as_enh += ent[j].x == preset_at(i)->enhanced;
                as_orig += ent[j].x == preset_orig(i, o);
                break;
            }
        }
        if (2 * seen >= ndiff && as_enh > as_orig)
            for (int i = 0; i < NPRESET; i++) {
                const opt_def *o = preset_opt(i);
                if (!o || o->field == &g_hostopt.quick_saves || o->field == &g_hostopt.minigame_stick_dpad) continue;
                int had = 0;
                for (int j = 0; j < nent && !had; j++) had = ent[j].o->field == o->field;
                const char *ev = getenv(o->env);   /* the variable sets it below */
                if (had || *o->field == preset_at(i)->enhanced || (ev && *ev)) continue;
                *o->field = preset_at(i)->enhanced;
                fprintf(stderr, "[settings] new option %s: Enhanced's value, since your settings are custom (%d of %d "
                                "preset options as Enhanced has them)\n",
                        o->key, as_enh, as_enh + as_orig);
            }
    }
    g_dev_file = g_hostopt.developer_menu;   /* what the file says (the variable may override it below) */
    g_dev_how = NULL;
    if (file_preset < 0) {
        g_hostopt.preset = from_file ? PRESET_CUSTOM : PRESET_ORIGINAL;
        g_first_launch = g_ini[0] && !from_file;
    } else {
        g_hostopt.preset = file_preset;
        if (file_preset != PRESET_CUSTOM && !hostopt_preset_match(file_preset)) g_hostopt.preset = PRESET_CUSTOM;
    }
    for (int i = 0; i < NOPTS; i++) {
        g_file_val[i] = *k_opts[i].field;
        g_env_fixed[i] = 0;
    }
    int from_env = 0, x;
    const char *pe = getenv("ILLBLEED_PRESET");
    if (pe && *pe && parse(&k_opts[0], pe, &x)) {
        hostopt_preset_apply(x);
        from_env++;
        if (x == PRESET_ORIGINAL || x == PRESET_ENHANCED)
            for (int i = 0; i < NPRESET; i++) {
                const opt_def *o = preset_opt(i);
                if (o) g_env_fixed[o - k_opts] = 1;
            }
    }
    for (int i = 0; i < NOPTS; i++) {
        if (k_opts[i].field == &g_hostopt.preset || opt_unused(&k_opts[i])) continue;   /* another game's: ignored */
        const char *e = getenv(k_opts[i].env);
        if (e && *e && parse(&k_opts[i], e, &x)) { *k_opts[i].field = x; from_env++; g_env_fixed[i] = 1; }
    }
    if (from_env) hostopt_preset_touch();
    /* ILLBLEED_FF_FAST_SCENES=0: the cutscene fast-forward without its 2x
     * scene sound (developers' A/B runs; no option, no ini line since Yuki no Hi
     * 0.6.1: hostopt.h ff_fast_scenes) */
    {
        const char *ff = getenv("ILLBLEED_FF_FAST_SCENES");
        g_hostopt.ff_fast_scenes = !(ff && *ff) || atoi(ff) != 0;
    }
    /* modules that read their variable at start-up get the file's (or the
     * preset's) value when the variable is unset and the value is not the default */
    for (int i = 0; i < NOPTS; i++) {
        const opt_def *o = &k_opts[i];
        const char *e = getenv(o->env);
        if (o->alias || !startup_var(o) || (e && *e)) continue;
        int in_file = 0;
        for (int j = 0; j < nent; j++) in_file |= ent[j].o == o;
        if (!in_file && *o->field == o->def) continue;
        char buf[64];
        format(o, *o->field, buf, sizeof buf);
        set_env(o->env, buf);
        g_env_ours[i] = 1;
    }
    /* ILLBLEED_ASPECT may also be a number, or x<factor> (the widescreen
     * factor itself: a replay's tape, pvr_rlist.c): keep the nearest preset
     * for the menu.  x<factor> (code review D2-3 #5: it read as 4:3) is kept
     * exactly by hostopt_apply_all while the menu still shows that entry */
    const char *a = getenv("ILLBLEED_ASPECT");
    g_aspect_env_x = 0.f;
    if (a && *a && !strchr(a, ':') && !ieq(a, "auto")) {
        const int xf = a[0] == 'x' || a[0] == 'X';
        float w = xf ? (float)atof(a + 1) : (float)atof(a) / (4.f / 3.f);
        if (xf && w > 0.f) g_aspect_env_x = w;
        int best = 0;
        for (int i = 1; i < hostopt_naspects; i++)
            if (i != ASPECT_AUTO && fabsf(k_aspect_wide[i] - w) < fabsf(k_aspect_wide[best] - w)) best = i;
        g_hostopt.aspect = best;
        g_aspect_env_idx = best;
        for (int i = 0; i < NOPTS; i++)
            if (k_opts[i].field == &g_hostopt.aspect) g_env_fixed[i] = 1;
    }
    for (int i = 0; i < NOPTS; i++) {   /* an old name's variable fixes the option it reads into */
        if (!g_env_fixed[i]) continue;
        for (int j = 0; j < NOPTS; j++)
            if (k_opts[j].field == k_opts[i].field) g_env_fixed[j] = 1;
    }
    for (int i = 0; i < NOPTS; i++) {
        g_load_val[i] = g_session_snap[i] = *k_opts[i].field;
        g_session_set[i] = 0;
    }
    if (from_file || from_env)
        fprintf(stderr, "[settings] %d option(s) from %s, %d from the environment%s\n", from_file,
                g_ini[0] ? g_ini : "(no ini)", from_env, hostopt_guest_modified() ? " - guest-changing options ON" : "");
    fprintf(stderr, "[settings] preset %s%s\n", hostopt_preset_names[g_hostopt.preset],
            g_first_launch ? " (first launch: the Settings screen asks)" : file_preset < 0 && from_file ? " (no preset key: kept as custom)" : "");
    g_audio_volume_q15 = g_hostopt.volume * 32768 / 100;
    g_present_gamma = g_hostopt.gamma;
    if (g_hostopt.gamma != GAMMA_DEFAULT) fprintf(stderr, "[settings] display gamma %.2f (the presented picture only)\n", g_hostopt.gamma / 100.0);
    pvr_vk_set_tex_filter(g_hostopt.tex_filter);
    pvr_vk_set_aa(g_hostopt.aa);
}

void hostopt_init(void) {
    static int done;
    if (done) return;
    done = 1;
    load();
}

void hostopt_reload(void) { load(); }

/* illbleed.ini is written whole to <ini>.tmp and then moved over the old
 * file, so a crash, a kill or a full disk part-way leaves the old file:
 * truncated in place, an empty file reads back as the first launch and a
 * half-written one loses the rest of the player's settings (Yuki no Hi 0.4.0).
 * The move is retried for a moment while another program (a virus scanner,
 * a sync or backup tool) holds the file.  A failure is logged with its
 * reason; the caller gets -1. */
static FILE *ini_begin(char *tmp, size_t cap) {
    snprintf(tmp, cap, "%s.tmp", g_ini);
    FILE *f = fopen(tmp, "w");
    if (!f) fprintf(stderr, "[settings] CANNOT WRITE %s: %s (%s)\n", g_ini, strerror(errno), tmp);
    return f;
}
static int ini_commit(FILE *f, const char *tmp) {
    int ok = !ferror(f);
    if (fflush(f) != 0) ok = 0;
    int err = errno;
    if (fclose(f) != 0) ok = 0, err = errno;
    if (!ok) {
        fprintf(stderr, "[settings] CANNOT WRITE %s: %s (the old file is kept)\n", g_ini, strerror(err));
        remove(tmp);
        return -1;
    }
#ifdef _WIN32
    for (int attempt = 0;; attempt++) {
        if (MoveFileExA(tmp, g_ini, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 0;
        DWORD e = GetLastError();
        if (attempt >= 5 || (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED && e != ERROR_LOCK_VIOLATION)) {
            fprintf(stderr, "[settings] CANNOT WRITE %s: moving %s over it failed (error %lu; the old file is kept)\n",
                    g_ini, tmp, (unsigned long)e);
            remove(tmp);
            return -1;
        }
        Sleep(40);
    }
#else
    if (rename(tmp, g_ini) == 0) return 0;
    fprintf(stderr, "[settings] CANNOT WRITE %s: %s (the old file is kept)\n", g_ini, strerror(errno));
    remove(tmp);
    return -1;
#endif
}

int hostopt_save(void) {
    if (!g_ini[0]) return -1;
    char tmp[sizeof g_ini + 8];
    FILE *f = ini_begin(tmp, sizeof tmp);
    if (!f) return -1;
    fprintf(f,"# %s settings (written by Settings: F1, or the quick menu on Back / Esc).\n"
               "# preset = original | enhanced | custom; the values below are what is used.\n",
               game_text_get()->product);   /* "STILLBLEED" */
    g_first_launch = 0;
    /* the values to write: an option a variable fixed, unchanged since, keeps
     * the file's value (see g_env_fixed); the preset label then follows what
     * is written (the file's label while its values all hold) */
    int wv[NOPTS], ip = 0, subst = 0;
    hostopt_session_note();
    for (int i = 0; i < NOPTS; i++) {
        wv[i] = *k_opts[i].field;
        if (k_opts[i].field == &g_hostopt.preset) { ip = i; continue; }
        if (g_env_fixed[i] && !g_session_set[i] && wv[i] != g_file_val[i]) {
            wv[i] = g_file_val[i];
            subst = 1;
        }
    }
    if (subst) {
        int cur[NOPTS];
        for (int i = 0; i < NOPTS; i++) {
            cur[i] = *k_opts[i].field;
            if (i != ip && !k_opts[i].alias) *k_opts[i].field = wv[i];
        }
        if (!g_session_set[ip]) {   /* the label was not chosen this session */
            g_hostopt.preset = g_file_val[ip];
            if (g_hostopt.preset != PRESET_CUSTOM) hostopt_preset_touch();
        } else {
            hostopt_preset_touch();
        }
        wv[ip] = g_hostopt.preset;
        for (int i = 0; i < NOPTS; i++) *k_opts[i].field = cur[i];
    }
    for (int i = 0; i < NOPTS; i++) {
        char buf[64];
        if (k_opts[i].alias || opt_unused(&k_opts[i])) continue;   /* another game's option: left out */
        /* developer mode: the file's own value (--dev and the variable are not saved) */
        int v = k_opts[i].field == &g_hostopt.developer_menu ? g_dev_file : wv[i];
        format(&k_opts[i], v, buf, sizeof buf);
        fprintf(f, "%s = %s\n", k_opts[i].key, buf);
    }
    if (ini_commit(f, tmp) != 0) return -1;
    fprintf(stderr, "[settings] saved %s\n", g_ini);
    return 0;
}

int hostopt_save_renderer_state(void) {
    if (!g_ini[0]) return -1;
    /* the file as it is, less its renderer / vulkan_crashed lines */
    char *keep = NULL;
    size_t n = 0, cap = 0;
    FILE *f = fopen(g_ini, "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char tmp[512];
            snprintf(tmp, sizeof tmp, "%s", line);
            char *eq = strchr(tmp, '=');
            if (eq) {
                *eq = 0;
                char *k = trim(tmp);
                if (ieq(k, "renderer") || ieq(k, "vulkan_crashed")) continue;
            }
            size_t l = strlen(line);
            if (n + l + 1 > cap) {
                size_t nc = (cap ? cap * 2 : 4096) + l;
                char *nb = (char *)realloc(keep, nc);
                if (!nb) { free(keep); fclose(f); return -1; }
                keep = nb;
                cap = nc;
            }
            memcpy(keep + n, line, l);
            n += l;
            keep[n] = 0;
        }
        fclose(f);
    }
    char tmp[sizeof g_ini + 8];
    f = ini_begin(tmp, sizeof tmp);
    if (!f) { free(keep); return -1; }
    if (n) {
        fwrite(keep, 1, n, f);
        if (keep[n - 1] != '\n') fputc('\n', f);
    }
    free(keep);
    char buf[64];
    format(find("renderer"), g_hostopt.renderer, buf, sizeof buf);
    fprintf(f, "renderer = %s\nvulkan_crashed = %d\n", buf, g_hostopt.vulkan_crashed ? 1 : 0);
    if (ini_commit(f, tmp) != 0) return -1;
    fprintf(stderr, "[settings] %s: renderer = %s, vulkan_crashed = %d\n", g_ini, buf, g_hostopt.vulkan_crashed ? 1 : 0);
    return 0;
}

/* bug reports (bugreport.c): the options in effect as illbleed.ini lines;
 * the ones an ILLBLEED_* variable fixed and the ones off their default say so */
size_t hostopt_format_active(char *out, size_t cap) {
    size_t n = 0;
    if (!cap) return 0;
    out[0] = 0;
    for (int i = 0; i < NOPTS; i++) {
        const opt_def *o = &k_opts[i];
        if (o->alias || opt_unused(o)) continue;   /* another game's option: not this game's settings */
        char v[64], d[64];
        int dev = o->field == &g_hostopt.developer_menu;
        format(o, dev ? hostopt_developer() : *o->field, v, sizeof v);
        format(o, opt_default(o), d, sizeof d);
        int env = hostopt_env_set(o->key);
        char note[112] = "";
        if (dev) snprintf(note, sizeof note, "    # developer mode %s (%s)", hostopt_developer() ? "on" : "off", hostopt_developer_source());
        else if (env) snprintf(note, sizeof note, "    # set by %s", o->env);
        else if (*o->field != opt_default(o) && o->field != &g_hostopt.preset) snprintf(note, sizeof note, "    # default %s", d);
        int k = snprintf(out + n, cap - n, "%s = %s%s\n", o->key, v, note);
        if (k < 0 || (size_t)k >= cap - n) { out[n] = 0; break; }
        n += (size_t)k;
    }
    return n;
}

int hostopt_guest_modified(void) {
    for (int i = 0; i < NOPTS; i++)
        if (k_opts[i].guest && *k_opts[i].field) return 1;
    return 0;
}

int hostopt_assists_on(void) {
    const hostopt *o = &g_hostopt;
    return o->cheat_invincible || o->cheat_pulse || o->cheat_monitor || o->cheat_adrenaline || o->cheat_no_bleed ||
           o->cheat_one_hit_kill || o->cheat_money || game_assists_on();   /* and the game's own (D2: no encounters) */
}

void hostopt_vanilla(void) {
    for (int i = 0; i < NOPTS; i++)
        if (k_opts[i].guest) *k_opts[i].field = 0;
    freecam_reset();
}

/* Scheduling priority.  With other processes busy (a parallel build) the
 * emulation thread at normal priority lost time slices and the game fell to
 * 15-18 vblank/s.  The emulation thread is the one that must keep up; the
 * presenter and the texture-decode workers run in the same process class
 * (above every normal-class thread); the decode workers are waited on by
 * the emulation thread, so they are not starved by it either: it blocks
 * while they run.  The audio output thread is already TIME_CRITICAL; MMCSS
 * also keeps it ahead of other processes' time-critical threads. */
void hostopt_priority_init(void) {
#ifdef _WIN32
    if (g_hostopt.priority != PRIORITY_HIGH) {
        fprintf(stderr, "[settings] priority normal\n");
        return;
    }
    /* a launcher that asked for a lower class (start /belownormal, a test
     * harness) keeps it */
    DWORD cls = GetPriorityClass(GetCurrentProcess());
    BOOL p = cls == NORMAL_PRIORITY_CLASS ? SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS) : FALSE;
    BOOL t = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    fprintf(stderr, "[settings] priority high: process %s, emulation thread above normal%s\n",
            p ? "above normal" : cls == NORMAL_PRIORITY_CLASS ? "class not raised (failed)" : "class kept as started",
            t ? "" : " (failed)");
#endif
}

void *hostopt_audio_thread_begin(void) {
#ifdef _WIN32
    if (g_hostopt.priority != PRIORITY_HIGH) return NULL;
    typedef HANDLE(WINAPI * set_fn)(LPCWSTR, LPDWORD);
    static set_fn set;
    static int loaded;
    if (!loaded) {
        loaded = 1;
        HMODULE m = LoadLibraryA("avrt.dll");
        if (m) set = (set_fn)(void (*)(void))GetProcAddress(m, "AvSetMmThreadCharacteristicsW");
    }
    DWORD idx = 0;
    HANDLE h = set ? set(L"Pro Audio", &idx) : NULL;
    fprintf(stderr, "[audio] output thread %s\n", h ? "registered with MMCSS (Pro Audio)" : "not registered with MMCSS");
    return h;
#else
    return NULL;
#endif
}

void hostopt_audio_thread_end(void *h) {
#ifdef _WIN32
    if (!h) return;
    typedef BOOL(WINAPI * revert_fn)(HANDLE);
    HMODULE m = GetModuleHandleA("avrt.dll");
    revert_fn revert = m ? (revert_fn)(void (*)(void))GetProcAddress(m, "AvRevertMmThreadCharacteristics") : NULL;
    if (revert) revert((HANDLE)h);
#else
    (void)h;
#endif
}

/* push every host option into its module (live switching) */
void hostopt_apply_all(void) {
    hostopt *o = &g_hostopt;
    if (g_aspect_env_x > 0.f && o->aspect == g_aspect_env_idx) {   /* ILLBLEED_ASPECT=x<factor>: that factor */
        pvr_set_wide_auto(0);
        pvr_set_wide_factor(g_aspect_env_x);
    } else {
        hostopt_apply_aspect(o->aspect);
    }
    pvr_vk_set_scale((unsigned)o->scale);
    pvr_vk_set_tex_filter(o->tex_filter);
    pvr_vk_set_aa(o->aa);
    pvr_vk_set_vsync(o->vsync);
    pvr_set_oit(o->oit);
    pvr_set_modvol(o->modvol);
    aica_set_limiter(o->limiter);
    g_dsp_on = o->dsp;
    g_audio_volume_q15 = o->volume * 32768 / 100;
    g_present_gamma = o->gamma;
}
