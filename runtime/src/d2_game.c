/* D2 (USA) game layer (game.h SH4RT_GAME_D2): things that read D2's own
 * variables, reached through entry hooks (config/d2/hooks.txt -> oracle.c
 * sh4rt_hook -> d2_hook).  Findings skill d2.md has the addresses.
 *
 * Automatic disc swap.  D2 is four GD-ROMs; when the story moves to the next
 * disc (or Start Game / Load Game needs another one) the game shows its
 * change-disc screen, sub_8C048EF4, every frame, with the disc it wants at
 * 0x8C3C8098 (1..4).  A player would open the lid, swap and close it.  Here,
 * while that screen runs and the drive holds another disc (or none), the
 * tray opens D2_OPEN_DELAY vblanks after the screen came up and closes with
 * the wanted disc from the set (hle.c: the images found next to the first)
 * D2_SWAP_DELAY vblanks later: about as long as a person takes, so the
 * game sees the same drive states as on hardware (open, then a new disc with
 * "unit attention").  The game then checks the disc itself (D2DISC<n>.ID)
 * and carries on.  ILLBLEED_AUTO_DISC=0 turns it off (then the input script's
 * tray-open / disc <n>, or a future menu item, swap by hand).
 *
 * Guest-visible timing depends only on vblank counts, so a scripted run with
 * a swap is reproducible.
 *
 * The screen is not seen (0.5.6): while it is up with the swap on, the
 * emulation runs unpaced with the host audio held (the cutscene
 * fast-forward's spg_set_fast_forward / audio_out_hold) and the overlay
 * covers the picture (OVL_SKIP_COVER: black, the ">>"), and the lid is
 * opened D2_OPEN_DELAY vblanks after the request and closed D2_SWAP_DELAY
 * later, short but well past the game's disc watcher, which polls the drive
 * each frame.  The game's own path is untouched: its screen, its fades, the
 * drive states, D2DISC<n>.ID.  What is left is the screen's fade in and out,
 * a fraction of a second unpaced.
 *
 * Movie skip (hostopt movie_skip, default on).  D2 has none: Start pauses a
 * Sofdec movie.  The movie task's per-frame function sub_8C07FA9A (context
 * 0x8C4ACFF0) reads the player's status through the leaf sub_8C07D51A
 * (*(0x8C4ACD98 + 88 * r4), refreshed each frame by sub_8C07D174) into
 * context +44 and runs its own end path when it reads 3 (MWE_PLY_STAT_PLAYEND):
 * the player stopped and freed, the display mode switched back, the next
 * scene.  A skip makes that one read say 3, so the game ends the movie the
 * way it ends one that played to the end.
 * Input: while the movie task runs, Start is held back from the game; a
 * press shorter than D2_SKIP_HOLD vblanks is passed on afterwards as a
 * Start press (the game's pause, as before), a longer one skips.  Esc and
 * Enter on the keyboard skip at once (Esc is Start's default key; Enter is
 * A's, which a movie ignores).  The first movie shows a hint once
 * (movie_skip_hint, saved in the ini); a held Start shows the overlay's
 * filling ring (overlay_skip_indicator). */
#include "sh4.h"
#include "replay.h"
#include "sh4rt.h"
#include "game.h"
#include "savestate.h"
#include "hostopt.h"
#include "kbm.h"
#include "d2_wide.h"
#include "host.h"
#include "aica_voice.h"   /* aica_rate_mul: the faster scene fast-forward */
#include "pvr.h"
#include "framepace.h"   /* smooth_slowdowns: the frame from njWaitVSync */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void overlay_message(const char *msg);   /* overlay.cpp: a toast */

#define D2_CHANGE_DISC_SCREEN 0x8C048EF4u   /* per frame while "Please insert disc N." is up */
#define D2_WANTED_DISC        0x8C3C8098u   /* the disc it asks for: 1..4 */
#define D2_OPEN_DELAY  60u   /* vblanks after the request: the lid opened (90, a person's pace, to 0.5.5; 10 opened it
                                * while the screen's own reads ran, and a state saved before then did not replay exactly) */
#define D2_SWAP_DELAY  20u   /* vblanks with the lid open: the disc swapped (120 to 0.5.5) */
#define D2_COVER_GAP   30u   /* vblanks without the screen's frame: it is gone, the cover off */
#define D2_COVER_TAIL  8u    /* ... once the continue task's mode is gone: the screen still fades out in the next task's first frames */
#define MODE_CONTINUE  0x8000u   /* mode mask: the continue task, which runs the change-disc screen */

void audio_out_hold(int on);   /* audio_out.c */

static int g_auto = -1;      /* ILLBLEED_AUTO_DISC (default on) */
static struct {
    int phase;               /* 0 idle, 1 waiting to open, 2 open, waiting to close */
    int disc;                /* the disc being put in */
    uint64_t at;             /* vblank of the next step */
    uint64_t last;           /* vblank of the screen's last frame (a gap: it closed) */
    int cover;               /* host only: the screen hidden (unpaced, audio held, the picture covered) */
    uint64_t cover_vb;       /* its first vblank, and host ticks (the log) */
    int64_t cover_t;
} g_swap;

static void swap_cover(int on) {
    uint64_t v = holly_raise_count(0, 3);
    if (on) {
        static int env = -1;   /* ILLBLEED_DISC_COVER=0: the screen shown, paced (A/B checks) */
        if (env < 0) {
            const char *e = getenv("ILLBLEED_DISC_COVER");
            env = !(e && *e == '0');
        }
        if (!env) return;
        if (!g_swap.cover) {
            g_swap.cover = 1;
            g_swap.cover_vb = v;
            g_swap.cover_t = host_ticks();
            fprintf(stderr, "[d2] vblank %llu: the change-disc screen hidden (unpaced, audio held, the picture covered)\n",
                    (unsigned long long)v);
        }
        /* every frame: the cutscene fast-forward, ending as its scene ends, turns these off */
        if (!spg_fast_forward()) spg_set_fast_forward(1);
        audio_out_hold(1);
    } else if (g_swap.cover) {
        g_swap.cover = 0;
        spg_set_fast_forward(0);
        audio_out_hold(0);
        fprintf(stderr, "[d2] vblank %llu: the change-disc screen gone after %llu vblanks (%.0f ms; its last frame at vblank %llu)\n",
                (unsigned long long)v, (unsigned long long)(v - g_swap.cover_vb),
                host_ticks_to_ms(host_ticks() - g_swap.cover_t), (unsigned long long)g_swap.last);
    }
}

/* a state load (d2_input_state_loaded): the cover is host-only, so it goes with
 * the screen it covered; a state loaded on the screen gets it back at the
 * screen's next frame (change_disc_screen).  Before, it stayed until the next
 * frame without the continue task's mode or 30 vblanks without the screen
 * (code review REVIEW-D2-1 #11).  The swap's own steps (g_swap.phase) are left:
 * they change what the game reads */
static void swap_cover_load(void) {
    if (!g_swap.cover) return;
    g_swap.cover = 0;
    spg_set_fast_forward(0);
    audio_out_hold(0);
    fprintf(stderr, "[d2] vblank %llu: the change-disc screen's cover off (state load)\n",
            (unsigned long long)holly_raise_count(0, 3));
}

static int auto_disc_on(void) {
    if (g_auto < 0) {
        const char *e = getenv("ILLBLEED_AUTO_DISC");
        g_auto = !(e && *e == '0');
        if (hle_disc_count() > 1)
            fprintf(stderr, "[d2] automatic disc swap %s (ILLBLEED_AUTO_DISC)\n", g_auto ? "on" : "off");
    }
    return g_auto;
}

static void change_disc_screen(sh4_ctx *c) {
    uint64_t v = holly_raise_count(0, 3);
    if (g_swap.phase && v > g_swap.last + 30) g_swap.phase = 0;   /* the screen went away and came back */
    g_swap.last = v;
    if (!auto_disc_on()) return;
    int want = (int)sh4_read32(c, D2_WANTED_DISC);
    /* hidden at every frame it draws.  The function also runs on after its continue task
     * (mode 0x8000): after the title's Start Game it fades the screen out for ~75 vblanks in the
     * new game's first mode (0x1020).  Up to 0.6.1 the cover came off at the mode change, so
     * "Please insert disc 1." was seen there for over a second, with the disc already in */
    swap_cover(1);
    switch (g_swap.phase) {
    case 0:
        if (want < 1 || want > 8 || hle_disc_number() == want) return;
        g_swap.disc = want;
        g_swap.at = v + D2_OPEN_DELAY;
        g_swap.phase = 1;
        fprintf(stderr, "[d2] vblank %llu: the game asks for disc %d (disc %d in): swapping it in\n",
                (unsigned long long)v, want, hle_disc_number());
        return;
    case 1:
        if (v < g_swap.at) return;
        hle_disc_change(0);
        g_swap.at = v + D2_SWAP_DELAY;
        g_swap.phase = 2;
        return;
    default:
        if (v < g_swap.at) return;
        if (hle_disc_change(g_swap.disc) != 0)
            fprintf(stderr, "[d2] disc %d is not in the set: the tray stays open (put the disc images "
                            "next to disc 1's)\n", g_swap.disc);
        g_swap.phase = 0;
        return;
    }
}

/* save states: a swap in progress goes with the disc state (hle.c's GDROM
 * section), so a state saved with the lid open loads with the same disc
 * going in at the same vblank.  The on/off switch is the player's: not saved. */
void d2_swap_state_io(ss_io *io) {
    int32_t phase = g_swap.phase, disc = g_swap.disc;
    uint64_t at = g_swap.at, last = g_swap.last;
    SS_VAR(io, phase);
    SS_VAR(io, disc);
    SS_VAR(io, at);
    SS_VAR(io, last);
    if (ss_loading(io)) {
        g_swap.phase = phase;
        g_swap.disc = disc;
        g_swap.at = at;
        g_swap.last = last;
    }
}

#define D2_MOVIE_TASK   0x8C07FA9Au   /* the movie task, per frame */
#define D2_MOVIE_STATUS 0x8C07D51Au   /* leaf: r0 = *(0x8C4ACD98 + 88 * r4), the player's status */
#define D2_STATUS_BASE  0x8C4ACD98u
#define D2_PLAYEND      3u
#define D2_SKIP_HOLD    60u           /* vblanks of Start: 1 s */
#define D2_TAP_LEN      6u            /* vblanks a held-back short Start press is passed on */
#define DC_START_BIT    (1u << 3)     /* Maple buttons, active low */
#ifndef VK_ESCAPE
#define VK_ESCAPE 0x1B
#define VK_RETURN 0x0D
#endif

static struct {
    uint64_t task_vb;    /* vblank the movie task last ran (~0: never) */
    int skip;            /* a skip waits for the task's status read */
    unsigned held;       /* vblanks Start has been held back */
    unsigned tap;        /* vblanks of a passed-on short press left */
    int latched;         /* Start held through a skip: kept from the game until released */
    int keys_prev;       /* Esc / Enter down at the last poll */
    int hinted;          /* the hint was shown this session */
} g_mv = {~0ull, 0, 0, 0, 0, 0, 0};

static int movie_running(uint64_t v) { return g_mv.task_vb != ~0ull && v - g_mv.task_vb <= 2; }

static void movie_task(void) {
    uint64_t v = holly_raise_count(0, 3);
    if (g_mv.task_vb == ~0ull || v - g_mv.task_vb > 30) {
        fprintf(stderr, "[d2] vblank %llu: a movie starts (skip: %s)\n", (unsigned long long)v,
                g_hostopt.movie_skip ? "hold Start, or Esc / Enter" : "off");
        if (g_hostopt.movie_skip && !g_hostopt.movie_skip_hint && !g_mv.hinted) {
            g_mv.hinted = 1;
            overlay_message("Hold Start (or press Esc / Enter) to skip the movie");
            g_hostopt.movie_skip_hint = 1;
            hostopt_save();
        }
    }
    g_mv.task_vb = v;
}

static void movie_status(sh4_ctx *c) {
    if (!g_mv.skip) return;
    g_mv.skip = 0;
    uint32_t a = D2_STATUS_BASE + 88u * c->r[4];
    fprintf(stderr, "[d2] vblank %llu: movie skipped (status 0x%08X: %u -> %u)\n",
            (unsigned long long)holly_raise_count(0, 3), a, sh4_read32(c, a), D2_PLAYEND);
    sh4_write32(c, a, D2_PLAYEND);
}

static void request_skip(const char *why) {
    if (g_mv.skip) return;
    g_mv.skip = 1;
    fprintf(stderr, "[d2] vblank %llu: movie skip (%s)\n", (unsigned long long)holly_raise_count(0, 3), why);
}

/* maple_input.c, port A, every condition read: Start held back while a movie
 * runs (buttons active low) */
void d2_movie_input(uint16_t *buttons) {
    if (g_sh4rt_game != SH4RT_GAME_D2) return;
    if (hostopt_capture_game()) {   /* our menu up: Esc / Enter held as it closes is no press (code review D-1) */
        g_mv.keys_prev = 1;
        g_mv.held = 0;
        return;
    }
    uint64_t v = holly_raise_count(0, 3);
    int start = !(*buttons & DC_START_BIT);
    if (g_mv.latched) {
        if (!start) g_mv.latched = 0;
        *buttons |= DC_START_BIT;
        return;
    }
    if (g_mv.tap) {   /* a short press passed on (the game's pause) */
        g_mv.tap--;
        *buttons &= (uint16_t)~DC_START_BIT;
        return;
    }
    if (!g_hostopt.movie_skip || !movie_running(v)) {
        g_mv.held = 0;
        g_mv.keys_prev = 0;
        return;
    }
    int keys = kbm_key_held(VK_ESCAPE) || kbm_key_held(VK_RETURN);
    if (keys && !g_mv.keys_prev) {
        request_skip("Esc / Enter");
        g_mv.latched = start;
        g_mv.held = 0;
    }
    g_mv.keys_prev = keys;
    if (keys) { *buttons |= DC_START_BIT; return; }
    if (start) {
        *buttons |= DC_START_BIT;
        if (++g_mv.held >= D2_SKIP_HOLD) {
            request_skip("Start held");
            g_mv.held = 0;
            g_mv.latched = 1;
        }
        return;
    }
    if (g_mv.held) {   /* released early: the press goes to the game now */
        g_mv.held = 0;
        g_mv.tap = D2_TAP_LEN - 1;
        *buttons &= (uint16_t)~DC_START_BIT;
    }
}

/* ---- In-engine cutscenes: fast-forward (findings skill d2.md "Cutscene
 * fast-forward").  D2's real-time scenes have no skip of their own (Start
 * pauses them).  The game's mode mask *(*0x8C2D1244) has 0x20 while a scene
 * or its dialogue runs: only the scene task sets it (0x8C0AD5E0, as a scene
 * starts) and clears it (0x8C0AD84C, "demo exit"), so it alone says a scene
 * runs.  0x01 (a fight), 0x02 (on foot outdoors) and 0x40 (first person) are
 * where the player is; a scene that starts outdoors keeps 0x02 (0x2022: the
 * scenes outside the first cabin, report 111614, which no Start hold ran
 * through until 1.0.2, 0x02 being taken for the player's control).  Holding Start for 0.4 s, or
 * one press of R3, Esc or Enter, in a scene runs the emulation unpaced
 * (spg_set_fast_forward: pvr_display.c then skips the renders it will not
 * show and presents a few pictures a second) and holds the host audio, until
 * the mask loses 0x20, or Start is pressed again.
 * The overlay shows a filling ring while Start is held and ">>" while it
 * runs (overlay_skip_indicator).  The game itself plays every frame and
 * sees an idle pad (Start is held back from it), so its state when control
 * returns is the one watching gives.  A short Start press is passed on (the
 * game's pause).  While it runs, ADX stream starts (ADXT_StartAfs 0x8C099D58:
 * patid, file id), ADXF opens by name (0x8C09A492) and mode changes are logged: the scene's beats, the entry
 * point for a real skip later. */
#define D2_STATE_PTR   0x8C2D1244u
#define D2_ADXT_START_AFS 0x8C099D58u
#define D2_ADXF_OPEN_NAME 0x8C09A492u   /* ADXF's open by file name (adxf r4, name r5) */
#define MODE_SCENE     0x20u
#define MODE_PLAYER    (0x01u | 0x02u | 0x40u)
#define D2_MODE_CAM_MOVE 0x04000000u   /* mode mask bit: a camera mode request is pending, or a camera transition (mode 0x8C089782) runs; she is on foot as ever */

void audio_out_hold(int on);   /* audio_out.c */

#define D2_FF_HOLD   24u   /* vblanks of Start in a scene: 0.4 s (a shorter press pauses) */
#define D2_HOLD_SHOW  4u   /* vblanks of a hold before its indicator shows (a tap shows none) */
enum { OVL_SKIP_NONE, OVL_SKIP_HOLD, OVL_SKIP_FORWARD, OVL_SKIP_COVER };   /* overlay.cpp's skip indicator kinds */
void overlay_skip_indicator(int kind, float fill);

static struct {
    unsigned held, tap;
    int tap_latch;      /* the tap is the game's pause's Start: latched after it while still held */
    int paused;         /* the game's pause is up (ff_pause_track) */
    uint64_t pause_wait; /* the vblank until which a Start passed on may bring the pause up (0: none) */
    uint64_t pause_up_vb; /* the last vblank the pause word read 1 */
    uint64_t pause_vb0;   /* the vblank the pause came up */
    uint32_t pause_apos;  /* the scene's audio position in the pause (ff_pause_track) */
    int latched, r3_prev, esc_prev, ent_prev;
    int on;
    uint64_t on_vb;
    int64_t on_t;       /* host ticks at the start (the speed in the log) */
    uint32_t mode;      /* the mask at the last frame, for the log */
    unsigned streams;   /* ADX starts while on */
} g_ff;

static int ram_addr(uint32_t a) { return a >= 0x8C000000u && a < 0x8D000000u - 0x200u; }

static uint32_t game_mode(sh4_ctx *c) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    return ram_addr(st) ? sh4_read32(c, st) : ~0u;
}

static int in_scene(uint32_t m) { return m != ~0u && (m & MODE_SCENE); }

/* A sound flashback (findings skill d2.md "Sound flashbacks"): the event
 * "CALL SOUNDFB" (0x8C0539E8, run by SETNEXTTASKDEMO 0x8C07E890 for its flag
 * 0x10000) creates the task 0x8C053BF8, which shows a still picture while an
 * ADX stream (WorldEV) plays the voices, the picture faded in and out
 * (0x1000) between lines.  The task sets the mode bit 0x10000 and its
 * running word 0x8C3C8890 = 1 at its first frame and clears both at its
 * DEL_TASK; the scene bit 0x20 is not set, so in_scene() alone ended a
 * fast-forward there ("the scene ended") and a Start hold did nothing.  The
 * other events that set 0x10000 (the R05PANEL .. I32TIME set of 0x8C05464C:
 * panels, switches, a piano) are played, so only this task counts as a
 * scene.  The fast-forward runs it as it runs a scene: every frame, the
 * stream decoded at the guest's pace with the host audio held. */
#define MODE_EVENT       0x10000u
#define D2_SOUNDFB_RUN   0x8C3C8890u
/* The staff roll ("CALL STAFF" sub_8C0519D4 creates the task sub_8C051B8E,
 * priority 0x1252, when this word is 0): its first frame (sub_8C051A0C,
 * loading q_staff.pvm / q_stafffire.pvm) sets the word to 1, its end sets
 * it back to 0 and the task then deletes itself ("STAFF EXIT", 0x8C051B54) */
#define D2_STAFF_RUN     0x8C3C872Cu
/* The event set 0x8C05464C (mode 0x10000) starts event number *(state + 0xBC):
 * 0 R05PANEL, 1 R14PANEL, 2 R15PANEL, 3 R14SWITCH1, 4 R14SWITCH2, 5 R22PIANO,
 * 6 R26WELCOME, 7 I26GM, 8 I27GM, 9 I28BACK, 10 I31PROBLEM, 11 I32TIME
 * (the "CALL ..." strings at 0x8C065424..0x8C0654CC) */
#define D2_EVENT_IDX     0xBCu
static int in_sound_fb(sh4_ctx *c, uint32_t m) {
    return m != ~0u && (m & MODE_EVENT) && !(m & MODE_PLAYER) && sh4_read32(c, D2_SOUNDFB_RUN) == 1u;
}

/* The ending's stretches the fast-forward runs through (reports 223855,
 * 224548: a Start hold did nothing after the final boss).  After the boss's
 * last scene the ending is: event 7 I26GM (a blank screen and an ADX stream,
 * about 78 s, ends by itself), event 8 I27GM (not fast-forwarded: in a replay
 * without input it waited on), the movies ZEND1 / ZENDGM (the movie skip),
 * event 10 I31PROBLEM (a timed picture; it chains to "CALL STAFF" itself,
 * sub_8C05CB0E), the staff roll (D2_STAFF_RUN 1), then event 11 I32TIME,
 * the Millennium Countdown Clock, which is never fast-forwarded: the staff
 * roll's word goes back to 0 before it, and the fast-forward stops there
 * ("the scene ended").  Only frames are run faster here (no faster sound),
 * except in event 8 (below).
 *
 * Event 8, I27GM (since 0.6.0; findings skill d2.md "The ending's event
 * sequence"): its task 0x8C05BBD0 (block 0x8C3C8B64: +0 running, +0x24
 * SoundFrame, +0x28 TotalFrame, +0x2C padflag) plays an ADX stream of
 * 2,675 "sound frames" (1470 samples: 89 s) and computes SoundFrame from
 * its play position every frame (0x8C05BD34); past 2594 (86.5 s) it sets
 * padflag.  Its pad handler 0x8C05BC58 then waits for an A press (the
 * game's pad copy *0x8C2D0DBC + 0x20, bit 4): only then does it set event
 * 9 (I28BACK) and fade out; with no A it waits for ever (the stream ends
 * at 2675 and SoundFrame reads 0).  So the fast-forward runs event 8 only
 * while padflag is 0, with the scene sound x2 as in a scene (the stream is
 * all it waits on), and stops when padflag goes 1: the A press stays the
 * player's (the fast-forward never presses a button; the game has no skip
 * of its own there).
 *
 * Event 9, I28BACK (since 0.6.2; report 222733: three Start holds did
 * nothing): the dates counting back from 2000 to December 1999, white on
 * black.  Its task 0x8C05C124 (block 0x8C3C8B94) counts its frames at +0x34
 * and ends by itself at a fixed count (0x8C05C1B0), about 14 s; it takes no
 * button and the movie ZEND1 follows.  It waits on no stream, so only its
 * frames are run faster (no faster sound), and the fast-forward ends as the
 * movie starts (the movie skip's). */
#define D2_EV_I26GM      7u
#define D2_EV_I27GM      8u
#define D2_EV_I28BACK    9u
#define D2_EV_I31PROBLEM 10u
#define D2_I27GM_RUN     0x8C3C8B64u   /* 1 while the I27GM task runs (0 before its first frame) */
#define D2_I27GM_PADFLAG 0x8C3C8B90u   /* +0x2C: 1 once the stream passed 2594 sound frames: A is taken */
static uint32_t ending_event(sh4_ctx *c, uint32_t m) {
    if (m == ~0u || (m & MODE_PLAYER) || !(m & MODE_EVENT)) return ~0u;
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    return ram_addr(st) ? sh4_read32(c, st + D2_EVENT_IDX) : ~0u;
}
/* event 8 before the game takes the player's A (the task's init clears padflag;
 * before its first frame the word is the last run's) */
static int in_i27gm_wait(sh4_ctx *c, uint32_t m) {
    return ending_event(c, m) == D2_EV_I27GM &&
           (sh4_read32(c, D2_I27GM_RUN) == 0u || sh4_read32(c, D2_I27GM_PADFLAG) == 0u);
}
static int in_ending(sh4_ctx *c, uint32_t m) {
    if (m == ~0u || (m & MODE_PLAYER)) return 0;
    if (sh4_read32(c, D2_STAFF_RUN) == 1u) return 1;
    uint32_t ev = ending_event(c, m);
    return ev == D2_EV_I26GM || ev == D2_EV_I28BACK || ev == D2_EV_I31PROBLEM || in_i27gm_wait(c, m);
}

/* The final boss's dark phase (since 0.6.2; report 222733: the one stretch of
 * the end fight, vblanks 943921..953512, that no Start hold ran through).
 * After the boss's fourth stage the picture goes black under the HUD while
 * the mode stays a fight's (0x01), so in_scene() refused it.  One coroutine,
 * 0x8C1480C0, runs it, in area 0x24, with the game's event flag 0x39 set
 * (the fight's pad is locked: 0x8C0EC658 clears its buttons and stick while
 * the flag is up, so no shot and no turn; only the quick lists answer):
 *   1. a wait of 900 frames (30 s); then it gives Laura the items 0x20 and 0x21
 *   2. a voice (ADX 0x01000005, 83 s).  The player may use item 0x20 from the
 *      item list already: that sets the story bit 0x20 (S + 0xD8) and cuts it
 *   3. with the voice over, a wait for that item, for as long as it takes
 *   4. the item used: the closing voice (ADX 0x01000042), then the light is
 *      back and the next stage is set up, which clears the flag
 * 1, 2 and 4 wait on a frame count or a stream and are run through; 3 is the
 * player's, so the fast-forward stops there ("control") and never uses the
 * item.  2 and 3 differ only in where the coroutine stands: in 2 it asks
 * every frame whether the voice still plays (0x8C13FB7C called from
 * 0x8C148296, an entry hook).  Not while a list or the status screen is up.
 * Three other pieces of creature code set the flag (0x8C156430, 0x8C1A38F8,
 * 0x8C1A3C48): should one do it in this area, the pad is as dead there, and
 * the fast-forward ends as the flag goes. */
#define D2_STREAM_PLAYS  0x8C13FB7Cu   /* is the stream of handle r4 still playing */
#define D2_DARK_VOICE_RA 0x8C14829Au   /* ... asked by the dark phase's first voice */
#define D2_DARK_FLAGS    0x8C4C1018u   /* the event flags 0x20..0x3F */
#define D2_DARK_FLAG     0x02000000u   /* flag 0x39: the fight's pad locked */
#define D2_DARK_AREA     0x24u
#define D2_ITEM20_COUNT  0x8C3C8250u   /* the inventory's item 0x20 (-1: not had) */
#define D2_DARK_USED     0x20u         /* S + 0xD8: item 0x20 used */
#define D2_DARK_POLL     8u            /* vblanks without the question: the voice is over */
#define MODE_MENUS       0x02040180u   /* the quick lists (0x100), the status screen (0x02000000, 0x40000, 0x80) */
enum { DARK_NO, DARK_WAIT, DARK_VOICE, DARK_CLOSE };
static uint64_t g_dark_vb;   /* the last vblank + 1 its first voice was asked after (0: not; asked again every frame) */
static int boss_dark(sh4_ctx *c, uint32_t m) {
    if (m == ~0u || !(m & 0x01u) || (m & MODE_MENUS)) return DARK_NO;
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    if (!ram_addr(st) || sh4_read32(c, st + 8u) != D2_DARK_AREA || !(sh4_read32(c, D2_DARK_FLAGS) & D2_DARK_FLAG)) return DARK_NO;
    if (sh4_read32(c, st + 0xD8u) & D2_DARK_USED) return DARK_CLOSE;
    if ((int32_t)sh4_read32(c, D2_ITEM20_COUNT) < 0) return DARK_WAIT;
    return g_dark_vb && holly_raise_count(0, 3) < g_dark_vb + D2_DARK_POLL ? DARK_VOICE : DARK_NO;
}

/* a scene the fast-forward runs through: an in-engine scene, a sound
 * flashback, one of the ending's stretches or the final boss's dark phase */
static int ff_scene_mode(sh4_ctx *c, uint32_t m) {
    return in_scene(m) || in_sound_fb(c, m) || in_ending(c, m) || boss_dark(c, m);
}
static uint32_t g_ff_mode;   /* the mode mask at the last ff_scene (the log) */
static int ff_scene(sh4_ctx *c) { return ff_scene_mode(c, g_ff_mode = game_mode(c)); }

/* d2_wide.h: a Sofdec movie is playing (its task ran within 2 vblanks) */
int d2_movie_playing(void) { return g_sh4rt_game == SH4RT_GAME_D2 && movie_running(holly_raise_count(0, 3)); }

/* Esc is the game's right now (game_d2.c, gamedesc.h game_esc_for_game): a
 * movie with the movie skip on, a scene with the cutscene fast-forward on, or
 * a fast-forward running (Esc stops it).  Set at every pad poll (d2_input),
 * read by the window's message thread: the quick menu then leaves Esc to
 * the skip / fast-forward; outside them Esc opens the quick menu */
static volatile int g_esc_game;
int d2_esc_for_game(void) { return g_sh4rt_game == SH4RT_GAME_D2 && g_esc_game; }

/* d2_wide.c (the cutscene zoom): an in-engine scene, no movie */
int d2_in_cutscene(sh4_ctx *c) { return in_scene(game_mode(c)) && !movie_running(holly_raise_count(0, 3)); }

/* Faster scenes (hostopt ff_fast_scenes: part of cutscene_fast_forward since
 * 0.6.1, always on but for ILLBLEED_FF_FAST_SCENES=0, developers' A/B; its own
 * Settings row before; findings skill d2.md "Faster scene fast-forward").  A real-time scene's clock, the timeline controller
 * 0x8C4BEE04, is re-synced to its ADX stream's play position every frame
 * (0x8C0AB07C; the position through sub_8C0162A8, samples / 1470), and a
 * sound flashback waits on its stream too.  While the fast-forward runs in a
 * scene or a sound flashback, every AICA voice steps D2_FF_SCENE_RATE times
 * as fast (aica_voice.h aica_rate_mul): the stream plays out in fewer guest
 * frames, the clock follows it, and the scene's event interpreter still reads
 * every clock value in order (the motion ring and the events are the game's;
 * no frame is jumped).  The scene ends in about 1.35x less host time; x3 and
 * x8 gave the same, the audio time being the cap.  Never in a movie, in
 * gameplay or under the change-disc cover; back to 1 when the fast-forward
 * stops, at a state load, and whenever it is off (then the voices
 * step exactly as before: aica_voice.c multiplies only above 1).  The story
 * at control is the same as watching (progress fields: tools/
 * d2_progress_compare.py, test d2_ff_fast_scenes); the guest frame count and
 * time-dependent words are not, so the hash tests that compare a
 * fast-forward with watching run with ILLBLEED_FF_FAST_SCENES=0.
 *
 * x2 since 0.5.8 (0.5.7: x3).  At x3 a Start stop in the middle of a scene
 * left about 28 pops in the next 5 s (reports 221745 / 221813): the stream
 * voice stepping 3x had run ahead of the game's per-vblank ADX ring refill,
 * and after the stop it reads the ring out of phase with the refill (pops
 * one vblank apart).  At x2 the same stop gives none (test
 * d2_ff_stop_no_pops) and a scene fast-forwards about 2.2x real time instead
 * of 3.2x.  ILLBLEED_D2_FF_SCENE_RATE (2..8) overrides it, for experiments. */
#define D2_FF_SCENE_RATE 2
static int ff_scene_rate(void) {
    static int r;
    if (!r) {
        const char *e = getenv("ILLBLEED_D2_FF_SCENE_RATE");
        int v = e ? atoi(e) : 0;
        r = (v >= 2 && v <= 8) ? v : D2_FF_SCENE_RATE;
        if (r != D2_FF_SCENE_RATE) fprintf(stderr, "[d2] fast-forward: scene sound rate x%d (ILLBLEED_D2_FF_SCENE_RATE)\n", r);
    }
    return r;
}
static int g_ff_rate = 1;   /* the multiplier in effect (log) */
static void ff_rate(int mul) {
    if (mul == g_ff_rate) return;
    g_ff_rate = mul;
    aica_rate_mul = mul;
    fprintf(stderr, "[d2] vblank %llu: fast-forward: scene sound x%d\n", (unsigned long long)holly_raise_count(0, 3), mul);
}

static void ff_start(const char *why) {
    if (g_ff.on) return;
    g_ff.on = 1;
    g_ff.on_vb = holly_raise_count(0, 3);
    g_ff.streams = 0;
    g_ff.on_t = host_ticks();
    spg_set_fast_forward(1);
    audio_out_hold(1);
    fprintf(stderr, "[d2] vblank %llu: cutscene fast-forward on (%s), mode 0x%08X\n", (unsigned long long)g_ff.on_vb, why,
            g_ff_mode);
}

static void ff_stop(const char *why) {
    if (!g_ff.on) return;
    g_ff.on = 0;
    ff_rate(1);   /* the faster scene sound ends with it */
    spg_set_fast_forward(0);
    audio_out_hold(0);
    uint64_t v = holly_raise_count(0, 3);
    /* a state load: the vblank count is the loaded state's (0.5.6 printed the
     * difference, wrapped below 0: "18446744073709534817 vblanks ... 5.7e15x") */
    if (!strcmp(why, "state load") || v < g_ff.on_vb) {
        fprintf(stderr, "[d2] vblank %llu: cutscene fast-forward off (%s)\n", (unsigned long long)v, why);
        return;
    }
    /* the speed: guest vblanks (60 a second watched) over the host time */
    double s = host_ticks_to_ms(host_ticks() - g_ff.on_t) / 1000.0;
    fprintf(stderr, "[d2] vblank %llu: cutscene fast-forward off (%s): %llu vblanks in %.1f s (%.1fx real time), "
                    "%u ADX streams\n", (unsigned long long)v, why, (unsigned long long)(v - g_ff.on_vb), s,
            s > 0.0 ? (double)(v - g_ff.on_vb) / 60.0 / s : 0.0, g_ff.streams);
}

/* the per-frame function's entry: the end of the scene */
static void ff_frame(sh4_ctx *c) {
    uint32_t m = game_mode(c);
    if (g_ff.on && m != g_ff.mode)
        fprintf(stderr, "[d2] vblank %llu: fast-forward: mode 0x%X\n", (unsigned long long)holly_raise_count(0, 3), m);
    g_ff.mode = m;
    /* the change-disc screen is gone: no frame of it for a while (it skips a few while the game checks the new
     * disc), a short one once its continue task (0x8000) ended */
    if (g_swap.cover && holly_raise_count(0, 3) > g_swap.last + ((m != ~0u && !(m & MODE_CONTINUE)) ? D2_COVER_TAIL : D2_COVER_GAP))
        swap_cover(0);
    if (g_ff.on && !ff_scene_mode(c, m))
        ff_stop((m != ~0u && (m & MODE_PLAYER)) ? "control"
                : ending_event(c, m) == D2_EV_I27GM ? "event 8 I27GM takes A now"
                                                    : "the scene ended");
    /* the faster scene sound: only in a scene, a sound flashback, the ending's event 8 or the final boss's dark
     * phase's voices being fast-forwarded */
    ff_rate(g_ff.on && g_hostopt.ff_fast_scenes && !g_swap.cover && !movie_running(holly_raise_count(0, 3)) &&
                       (in_scene(m) || in_sound_fb(c, m) || in_i27gm_wait(c, m) || boss_dark(c, m) > DARK_WAIT)
                   ? ff_scene_rate()
                   : 1);
}

/* ADXT_StartAfs(adxt r4, partition r5, file r6) */
static int mode_log_on(void);
static void ff_adx(sh4_ctx *c) {
    if (!g_ff.on && !mode_log_on()) return;   /* (ILLBLEED_D2_MODE_LOG: always) */
    if (g_ff.on) g_ff.streams++;
    fprintf(stderr, "[d2] vblank %llu: fast-forward: ADX stream partition %u file %u (handle 0x%08X)\n",
            (unsigned long long)holly_raise_count(0, 3), c->r[5], c->r[6], c->r[4]);
}

/* ADXF's open by name: the file (an AFS archive, an ADX) */
static void ff_adxf(sh4_ctx *c) {
    if (!g_ff.on && !mode_log_on()) return;
    char name[64];
    uint32_t p = c->r[5];
    size_t n = 0;
    if (ram_addr(p))
        for (; n + 1 < sizeof name; n++) {
            uint32_t ch = sh4_read8(c, p + (uint32_t)n);
            if (!ch || ch < 0x20 || ch > 0x7E) break;
            name[n] = (char)ch;
        }
    name[n] = 0;
    fprintf(stderr, "[d2] vblank %llu: fast-forward: ADX file open '%s'\n", (unsigned long long)holly_raise_count(0, 3), name);
}

/* R3 (the right stick clicked: no Dreamcast button) for the one-press
 * fast-forward, from the input script's host pad or the XInput pad; not
 * while R3 is mapped to a Dreamcast button (then it is that button only) */
static int ff_r3_live(void) {
    host_pad hp;
    if (g_hostopt.map[XB_RTHUMB] != DCB_NONE) return 0;
    if (maple_input_script_hostpad(&hp)) return (hp.buttons & 0x0080) != 0;
    if (!g_hostopt_capture && maple_input_xinput(&hp)) return (hp.buttons & 0x0080) != 0;
    return 0;
}
static int ff_r3_down(void) {   /* through the bug report's replay tape (replay.h) */
    return (int)replay_tape(RP_GAME0, replay_playing() ? 0 : (uint64_t)ff_r3_live());
}

/* The game's own pause in a scene or a sound flashback (Start): 0x8C2EF230 is
 * 1 while it is up (findings skill d2.md "Cutscene fast-forward").  The scene
 * stands still, so a fast-forward there would run nothing: while it is up,
 * Start is the game's (the next press unpauses), no hold is counted, no
 * one-press button starts one and no indicator shows (0.5.6 showed the hold
 * ring and ">>" over the paused scene, and nothing moved). */
#define D2_SCENE_PAUSED 0x8C2EF230u
/* The word is also 1 at other moments a scene stands still (the end of the
 * first scene, fast-forwarded: vblank 15729 of d2_cutscene_ff_controls), so
 * it counts as the pause only after a Start press was passed to the game:
 * it must turn 1 within D2_PAUSE_SEEN vblanks of the press.  While the pause
 * is up the word does not read 1 at every pad poll (0 three vblanks after it
 * came up in d2_ff_paused, 1 again after), so the pause lasts until it has
 * read 0 for D2_PAUSE_GONE vblanks. */
#define D2_PAUSE_SEEN 30u
#define D2_PAUSE_GONE 10u
/* After the unpausing Start the word can stay 1 (report 204047), and it can
 * read 1 when the scene is not paused at all (report 20261220-155721, the
 * cabin: 1 while the scene waited at a segment's start; a Start there was
 * taken for the pause, the scene then ran, the next Start paused it and was
 * taken for the unpause, and a hold after it ran the fast-forward under the
 * pause, ">>" over the dimmed scene).  The truth is the scene's sound: the
 * timeline 0x8C4BEE04 (+0 its state, negative when ended) keeps the audio
 * position at +0x24, which stands still from the vblank the pause comes up
 * (the frame +0x0C eases on for a second, so not that) and moves again when
 * it is let go.  So while a timeline runs, the pause is let go when that
 * position moves (after D2_PAUSE_SETTLE vblanks), not at the unpausing
 * Start; the word reading 0 for D2_PAUSE_GONE vblanks also lets it go.
 * With no running timeline the unpausing Start lets go at once, as before.
 * The timeline is a scene's: in a sound flashback and in the ending it stands
 * still at the last scene's end with a state that is not negative, so there
 * it says nothing (1.0.2 took the ending for paused after a tap of Start, and
 * no hold ran the fast-forward any more; test d2_ending_ff_i26gm). */
#define D2_TIMELINE      0x8C4BEE04u
#define D2_PAUSE_SETTLE  4u
static int scene_audio_pos(sh4_ctx *c, uint32_t *a) {
    if (!c || !c->ram || !in_scene(game_mode(c)) || (int32_t)sh4_read32(c, D2_TIMELINE) < 0) return 0;
    *a = sh4_read32(c, D2_TIMELINE + 0x24u);
    return 1;
}
static void ff_pause_let_go(uint64_t v, const char *why) {
    g_ff.paused = 0;
    fprintf(stderr, "[d2] vblank %llu: the game's pause is let go (%s)\n", (unsigned long long)v, why);
}
static void ff_pause_track(sh4_ctx *c) {
    const uint64_t v = holly_raise_count(0, 3);
    int up = c && c->ram && sh4_read32(c, D2_SCENE_PAUSED) == 1u;
    uint32_t a;
    /* the ending's events and staff roll have no pause of the game's: Start does nothing there, and the word is 1 all along */
    if (c && c->ram && (g_ff.paused || g_ff.pause_wait) && in_ending(c, game_mode(c))) {
        g_ff.paused = 0;
        g_ff.pause_wait = 0;
        return;
    }
    if (g_ff.paused) {
        if (scene_audio_pos(c, &a)) {
            if (v <= g_ff.pause_vb0 + D2_PAUSE_SETTLE) g_ff.pause_apos = a;
            else if (a != g_ff.pause_apos) {
                ff_pause_let_go(v, "the scene's sound runs");
                return;
            }
        }
        if (up) g_ff.pause_up_vb = v;
        else if (v > g_ff.pause_up_vb + D2_PAUSE_GONE) ff_pause_let_go(v, "the word reads 0");
    } else if (g_ff.pause_wait) {
        if (up) {
            g_ff.paused = 1;
            g_ff.pause_wait = 0;
            g_ff.pause_up_vb = g_ff.pause_vb0 = v;
            if (scene_audio_pos(c, &a)) g_ff.pause_apos = a;
            fprintf(stderr, "[d2] vblank %llu: the game's pause is up (no fast-forward until it is let go)\n",
                    (unsigned long long)v);
        } else if (v > g_ff.pause_wait) g_ff.pause_wait = 0;
    }
}
static int ff_paused(sh4_ctx *c) { (void)c; return g_ff.paused; }

/* overlay.cpp: the skip indicators (OVL_SKIP_*), refreshed at every poll */
static void ff_indicator(sh4_ctx *c) {
    uint64_t v = holly_raise_count(0, 3);
    if (g_swap.cover) overlay_skip_indicator(OVL_SKIP_COVER, 1.f);
    else if (g_ff.on) overlay_skip_indicator(OVL_SKIP_FORWARD, 1.f);
    else if (g_mv.held >= D2_HOLD_SHOW && movie_running(v)) overlay_skip_indicator(OVL_SKIP_HOLD, (float)g_mv.held / (float)D2_SKIP_HOLD);
    else if (g_ff.held >= D2_HOLD_SHOW && c && c->ram && ff_scene(c) && !ff_paused(c))
        overlay_skip_indicator(OVL_SKIP_HOLD, (float)g_ff.held / (float)D2_FF_HOLD);
    else overlay_skip_indicator(OVL_SKIP_NONE, 0.f);
}

/* maple_input.c via d2_input: Start held back in a scene (buttons active low).
 * In a scene: Start held D2_FF_HOLD vblanks (0.4 s), R3, Esc or Enter starts
 * the fast-forward; a shorter Start press is passed on when it is let go (the
 * game's pause).  Once on it runs until the scene ends, or until Start (or
 * Esc, Start's key) is pressed again; R3, Enter and the other buttons do not
 * stop it (A still reaches the game: the dialogue it would have hurried). */
static void scope_r3(void);
static void cutscene_input(sh4_ctx *c, uint16_t *buttons) {
    int start = !(*buttons & DC_START_BIT);
    int r3 = ff_r3_down(), r3_press = r3 && !g_ff.r3_prev;
    g_ff.r3_prev = r3;
    if (r3_press) scope_r3();   /* through the rifle's scope: the zoom's snap */
    int esc = kbm_key_held(VK_ESCAPE), ent = kbm_key_held(VK_RETURN);
    int esc_press = esc && !g_ff.esc_prev, ent_press = ent && !g_ff.ent_prev;
    g_ff.esc_prev = esc;
    g_ff.ent_prev = ent;
    ff_pause_track(c);
    if (g_ff.latched) {
        if (!start && !esc) g_ff.latched = 0;
        *buttons |= DC_START_BIT;
        return;
    }
    if (g_ff.tap) {
        g_ff.tap--;
        *buttons &= (uint16_t)~DC_START_BIT;
        if (!g_ff.tap && g_ff.tap_latch) {   /* the pause's Start: held back now until let go */
            g_ff.tap_latch = 0;
            g_ff.latched = start || esc;
        }
        return;
    }
    uint64_t v = holly_raise_count(0, 3);
    if (!g_hostopt.cutscene_ff || movie_running(v) || !c || !c->ram || !ff_scene(c)) {
        g_ff.held = 0;
        return;
    }
    if (ff_paused(c)) {   /* the game's pause: every button is the game's */
        g_ff.held = 0;
        if (g_ff.on) ff_stop("the game's pause");
        if (start) {   /* its unpause: passed on as a tap; a Start held on after it is no hold */
            fprintf(stderr, "[d2] vblank %llu: Start in the game's pause: passed on (no fast-forward hold)\n", (unsigned long long)v);
            g_ff.tap = D2_TAP_LEN - 1;
            g_ff.tap_latch = 1;
            /* In some scenes the pause word stays 1 after the unpause (report
             * 204047); with a running timeline the pause is let go once the
             * scene's sound moves (ff_pause_track), so a Start that did not
             * unpause leaves it up.  With none, let go now. */
            g_ff.pause_wait = 0;
            uint32_t a;
            if (scene_audio_pos(c, &a))
                fprintf(stderr, "[d2] vblank %llu: Start in the game's pause: let go once the scene's sound runs\n",
                        (unsigned long long)v);
            else
                ff_pause_let_go(v, "its unpause Start");
        }
        return;
    }
    if (g_ff.on) {   /* Start (or Esc) again: back to normal speed (not passed on) */
        if (start || esc_press) {
            ff_stop(start ? "Start" : "Esc");
            g_ff.latched = 1;
            *buttons |= DC_START_BIT;
        }
        return;
    }
    if (r3_press || esc_press || ent_press) {   /* the one-press buttons: at once */
        ff_start(r3_press ? "R3" : esc_press ? "Esc" : "Enter");
        g_ff.held = 0;
        g_ff.latched = start || esc;
        if (start || esc) *buttons |= DC_START_BIT;
        return;
    }
    if (esc) { *buttons |= DC_START_BIT; return; }   /* Esc held from before the scene: not a press */
    if (start) {
        *buttons |= DC_START_BIT;
        if (++g_ff.held >= D2_FF_HOLD) {
            ff_start("Start held");
            g_ff.held = 0;
            g_ff.latched = 1;
        }
        return;
    }
    if (g_ff.held) {   /* released early: the press goes to the game now (its pause) */
        g_ff.held = 0;
        g_ff.tap = D2_TAP_LEN - 1;
        g_ff.pause_wait = holly_raise_count(0, 3) + D2_TAP_LEN + D2_PAUSE_SEEN;   /* the game's pause, if it comes up */
        *buttons &= (uint16_t)~DC_START_BIT;
    }
}

/* ---- First-person look (findings skill d2.md "First-person look").
 * The player context 0x8C3C7B2C (P) is run each frame by sub_8C03C932: while
 * the game pad's on-bits (*0x8C2D0DBC + 0x18) hold Y it sets P+0x94 = 1 and
 * turns the look offsets P+0xD8 (yaw) / P+0xDC (pitch), floats in degrees, by
 * a speed P+0xE0 / P+0xE4 that grows 0.1 a frame up to 2.0 while a direction
 * is held (the D-pad, or the stick digitised into direction bits at P+0xAC),
 * clamped to +-30; with Y released it eases them back to 0 and clears the
 * flag.  The stick is a switch there: half-way does nothing, full tilt
 * accelerates (0.1 a frame) to 2 degrees a frame: 60 a second, as the game
 * runs at 30 frames a second (the look eases back 2 a frame too).  Small
 * corrections are hard.
 *
 * Enhanced (each a setting, D2 only):
 *  - first_person_toggle: a Y press enters the look, the next leaves it.  The
 *    latch forces Y to the game only while sub_8C03C932 runs (an entry hook
 *    stamps it: exploring); it drops as soon as that stops (cutscene,
 *    dialogue, menu, fight, death), when the game does not take the look
 *    within a few frames or leaves it by itself, on a state load and during
 *    a movie: Y never sticks.  (0x8C3CC5B8 is no use here: it is 0 in the
 *    cabin a second after control starts.)
 *  - cam1p_freelook (right stick looks): the right stick enters the look as
 *    Y does and turns it analog: radial dead zone (look_deadzone), response
 *    curve (look_curve, an exponent), stick_camera_sensitivity; full tilt is
 *    the game's top speed.  It writes the offsets and zeroes the game's
 *    speeds; the game's own clamp (+-30) still applies.  Released, the view
 *    eases back as the game's does (or stays, with the toggle latched).
 *    R3 centres the look.
 * RB gives Y (map_rb = Y in D2's Enhanced preset; LB until 0.5.6), so it is a look button.
 *
 * The mouse look (0.6.2, cam1p_freelook): moving the mouse enters the look as
 * the right stick does, and the view stays where the mouse left it.  The game
 * examines and walks from a table of views (node P+0xC, 52-byte entries at
 * 0x8C06B24C: word 0 what A examines there, -1 nothing; then up, right,
 * down, left): not by where the look points, and not at all while the look's
 * flag is up (sub_8C036CC4 returns).  So in a mouse look A (where this view
 * has something to examine) or a direction ends it: the view turns back to
 * the middle in a few frames and the same press reaches the game then, kept
 * down for it if it was let go meanwhile.  Y ends it as well; the item and
 * weapon menus (L, R) open over it, and it goes on when they close.  The
 * mouse does not enter it while a direction or button is held, while she
 * walks to the next view (the camera path's word 0x8C3E8D10), or on the
 * "take it?" prompt (P+0xE8).  A look turned on with Y and turned by the
 * mouse is a mouse look from then on. */
#define D2_P          0x8C3C7B2Cu
#define D2_LOOK_FLAG  (D2_P + 0x94u)
#define D2_LOOK_YAW   (D2_P + 0xD8u)
#define D2_LOOK_PITCH (D2_P + 0xDCu)
#define D2_LOOK_VYAW  (D2_P + 0xE0u)
#define D2_LOOK_VPIT  (D2_P + 0xE4u)
#define D2_LOOK_FN    0x8C03C932u   /* the look, per frame while exploring (hook) */
#define D2_LOOK_MAX   30.f          /* the game's clamp, degrees */
#define D2_LOOK_RATE  60.f          /* degrees a second at full tilt: the game's 2 a frame at 30 fps */
#define DC_Y_BIT      (1u << 9)
#define DC_B_BIT        (1u << 1)
#define DC_DPAD_BITS     0x00F0u       /* up / down / left / right, active low */
#define DC_X_BIT       (1u << 10)
#define DC_A_BIT        (1u << 2)
#define LOOK_GRACE    8u            /* polls the game has to take a forced Y */
#define D2_NODE       (D2_P + 0x0Cu)  /* the view she stands at */
#define D2_TAKE       (D2_P + 0xE8u)  /* 1: the "take it?" prompt (A takes it, B leaves it) */
#define D2_NODES      0x8C06B24Cu     /* 52 bytes a view; word 0: what A examines, -1 nothing */
#define D2_NODE_N     0x100u
#define D2_PATH_BUSY  0x8C3E8D10u     /* 1 while the camera goes to the next view */
#define LOOK_M_ENTER  0.5f            /* degrees of mouse movement that enter the look (a knocked desk does not) */
#define LOOK_M_KEEP   6u              /* polls a press let go early stays down for the game (it runs at 30 a second) */
#define LOOK_M_LATE   8u              /* vblanks without the look function that end a mouse look */
#define LOOK_DPAD     0xF0u           /* the D-pad's bits */
#define MODE_QUICK    0x100u          /* mode mask: the item or weapon menu is open */

int maple_input_script_rstick(float *x, float *y);   /* maple_input.c */
int maple_input_xinput(host_pad *out);

static struct {
    int latch;          /* toggle: Y forced */
    int yprev;          /* the player's Y at the last poll */
    unsigned forced;    /* polls Y has been forced without the game's flag */
    int had_flag;       /* the game's look flag was seen while forcing */
    int rs_prev;        /* R3 at the last poll */
    int rs_moved;       /* the right stick moved while R3 was down */
    uint64_t fn_vb;     /* vblank the look function last ran (~0: never) */
    int log;            /* ILLBLEED_D2_LOOK_LOG */
    uint64_t log_v;
    int mouse;          /* 1: the mouse keeps the look on; 2: ending it, the press that did waits */
    float m_r, m_u;     /* the mouse's movement so far, not yet a look */
    uint64_t m_vb;      /* its last movement */
    int m_busy;         /* at the last poll a button or direction was held */
    uint16_t m_btn;     /* that press: A and the D-pad (1 = pressed), the stick */
    uint8_t m_x, m_y;
    unsigned m_out;     /* polls since the look was over */
} g_lk = {.fn_vb = ~0ull};

static float rdf(sh4_ctx *c, uint32_t a) { uint32_t u = sh4_read32(c, a); float f; memcpy(&f, &u, 4); return f; }
static void wrf(sh4_ctx *c, uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); sh4_write32(c, a, u); }

/* the right stick (-1..1, y: up positive) after the radial dead zone and the
 * response curve; R3 in *r3.  Scripted runs: rstick= and RS. */
static float d2_rstick(float *x, float *y, int *r3) {
    float rx = 0.f, ry = 0.f;
    host_pad hp;
    *r3 = 0;
    if (replay_playing()) {
    } else if (maple_input_script_rstick(&rx, &ry)) {
        ry = -ry;   /* the script's y: -1 = up */
        if (maple_input_script_hostpad(&hp)) *r3 = (hp.buttons & 0x0080) != 0;
    } else if (!g_hostopt_capture && maple_input_xinput(&hp)) {
        rx = hp.rx / 32767.f;
        ry = hp.ry / 32767.f;   /* XInput: up is positive */
        *r3 = (hp.buttons & 0x0080) != 0;
    }
    replay_tape_f2(RP_GAME1, &rx, &ry);   /* the bug report's replay tape (replay.h) */
    *r3 = (int)replay_tape(RP_GAME2, (uint64_t)(*r3 != 0));
    float m = sqrtf(rx * rx + ry * ry);
    float dz = (float)g_hostopt.look_deadzone / 100.f;
    *x = *y = 0.f;
    if (m <= dz || m < 1e-4f) return 0.f;
    float s = (m - dz) / (1.f - dz);
    if (s > 1.f) s = 1.f;
    s = powf(s, (float)g_hostopt.look_curve / 100.f);
    *x = rx / m * s;
    *y = ry / m * s;
    return s;
}

/* the mouse look's end (above), before the toggle and the right stick; *ypress
 * is taken when it ends the look */
static void look_mouse_end(sh4_ctx *c, maple_cond *out, uint64_t v, int flag, int *ypress) {
    uint16_t btn = (uint16_t)(~out->buttons & (DC_A_BIT | LOOK_DPAD));
    int stick = abs((int)out->joyx - 128) > 64 || abs((int)out->joyy - 128) > 64;
    uint32_t node = sh4_read32(c, D2_NODE);
    if (g_lk.mouse == 1 && node < D2_NODE_N && sh4_read32(c, D2_NODES + node * 52u) == 0xFFFFFFFFu)
        btn &= (uint16_t)~DC_A_BIT;   /* nothing to examine here: A leaves the look alone */
    int act = btn || stick;
    g_lk.m_busy = act || (uint16_t)(~out->buttons & DC_A_BIT);
    if (g_lk.mouse == 1 && (act || *ypress)) {
        fprintf(stderr, "[d2] vblank %llu: mouse look: ended by %s\n", (unsigned long long)v,
                !act ? "Y" : btn & DC_A_BIT ? "A" : "a direction");
        if (!act) *ypress = 0;
        g_lk.mouse = 2;
        g_lk.m_out = 0;
        g_lk.m_btn = 0;
        g_lk.m_x = g_lk.m_y = 128;
    }
    if (g_lk.mouse != 2) return;
    out->buttons |= DC_Y_BIT;
    if (act) {   /* the press as it is now, for when it is let go before the game can take it */
        g_lk.m_btn = btn;
        g_lk.m_x = out->joyx;
        g_lk.m_y = out->joyy;
    } else {
        out->buttons &= (uint16_t)~g_lk.m_btn;
        out->joyx = g_lk.m_x;
        out->joyy = g_lk.m_y;
    }
    if (flag) {
        float yaw = rdf(c, D2_LOOK_YAW) * 0.7f, pitch = rdf(c, D2_LOOK_PITCH) * 0.7f;
        wrf(c, D2_LOOK_YAW, fabsf(yaw) < 1.f ? 0.f : yaw);
        wrf(c, D2_LOOK_PITCH, fabsf(pitch) < 1.f ? 0.f : pitch);
    } else if (++g_lk.m_out >= LOOK_M_KEEP) {
        g_lk.mouse = 0;
    }
}

static void look_input(sh4_ctx *c, maple_cond *out) {
    if (!c || !c->ram) return;
    uint64_t v = holly_raise_count(0, 3);
    if (g_lk.mouse == 1 && (game_mode(c) & MODE_QUICK)) {   /* the item or weapon menu over it: the look waits under it */
        g_lk.fn_vb = v;
        return;
    }
    /* a mouse look has no Y held under it: a late game frame (3 vblanks or
     * more; seen in the cabin) must not end it */
    int control = g_lk.fn_vb != ~0ull && v - g_lk.fn_vb <= (g_lk.mouse ? LOOK_M_LATE : 2u) && !movie_running(v);
    int flag = sh4_read32(c, D2_LOOK_FLAG) == 1;
    int y = !(out->buttons & DC_Y_BIT);
    int ypress = y && !g_lk.yprev;
    g_lk.yprev = y;
    float sx, sy;
    int r3;
    float mag = g_hostopt.cam1p_freelook ? d2_rstick(&sx, &sy, &r3) : (sx = sy = 0.f, r3 = 0, 0.f);
    if (!control) {
        if (g_lk.latch || g_lk.mouse)
            fprintf(stderr, "[d2] vblank %llu: %s released (not exploring)\n", (unsigned long long)v,
                    g_lk.latch ? "first-person look" : "mouse look");
        g_lk.latch = 0;
        g_lk.mouse = 0;
        g_lk.m_r = g_lk.m_u = 0.f;
        g_lk.forced = 0;
        g_lk.had_flag = 0;
        return;
    }
    look_mouse_end(c, out, v, flag, &ypress);
    y = !(out->buttons & DC_Y_BIT);
    if (g_hostopt.first_person_toggle && ypress) {
        g_lk.latch = !g_lk.latch;
        g_lk.forced = 0;
        g_lk.had_flag = 0;
        fprintf(stderr, "[d2] vblank %llu: first-person look %s (toggle)\n", (unsigned long long)v,
                g_lk.latch ? "on" : "off");
    }
    if (!g_hostopt.first_person_toggle) g_lk.latch = 0;
    int force = g_lk.latch || mag > 0.f || g_lk.mouse == 1;
    if (force && !y) {
        /* the game must take the forced Y: a scene without the look, a fight */
        if (flag) {
            g_lk.had_flag = 1;
            g_lk.forced = 0;
        } else if (g_lk.had_flag || ++g_lk.forced > LOOK_GRACE) {
            if (g_lk.latch)
                fprintf(stderr, "[d2] vblank %llu: first-person look released (the game %s)\n", (unsigned long long)v,
                        g_lk.had_flag ? "left it" : "did not take it");
            g_lk.latch = 0;
            g_lk.mouse = 0;
            g_lk.had_flag = 0;
            force = 0;
        }
    } else if (!force) {
        g_lk.forced = 0;
        g_lk.had_flag = 0;
    }
    if (force) out->buttons &= (uint16_t)~DC_Y_BIT;
    /* R3 (clicked without turning the stick): the look back to the centre */
    if (r3 && mag > 0.f) g_lk.rs_moved = 1;
    if (!r3 && g_lk.rs_prev && !g_lk.rs_moved && flag) {
        wrf(c, D2_LOOK_YAW, 0.f);
        wrf(c, D2_LOOK_PITCH, 0.f);
        fprintf(stderr, "[d2] vblank %llu: first-person look centred (R3)\n", (unsigned long long)v);
    }
    if (!r3) g_lk.rs_moved = 0;
    g_lk.rs_prev = r3;
    if (mag > 0.f && flag) {   /* the analog look: right = yaw down, up = pitch up (the game's way) */
        const float k = D2_LOOK_RATE / 60.f * (float)g_hostopt.stick_cam_sens / 100.f;
        float yaw = rdf(c, D2_LOOK_YAW) - sx * k;
        float pitch = rdf(c, D2_LOOK_PITCH) + (g_hostopt.look_invert_y ? -sy : sy) * k;
        if (yaw > D2_LOOK_MAX) yaw = D2_LOOK_MAX;
        if (yaw < -D2_LOOK_MAX) yaw = -D2_LOOK_MAX;
        if (pitch > D2_LOOK_MAX) pitch = D2_LOOK_MAX;
        if (pitch < -D2_LOOK_MAX) pitch = -D2_LOOK_MAX;
        wrf(c, D2_LOOK_YAW, yaw);
        wrf(c, D2_LOOK_PITCH, pitch);
        wrf(c, D2_LOOK_VYAW, 0.f);
        wrf(c, D2_LOOK_VPIT, 0.f);
    }
    if (g_lk.log && v >= g_lk.log_v + 15 && (flag || force)) {
        g_lk.log_v = v;
        fprintf(stderr, "[d2] look v=%llu flag %d forced %d latch %d stick (%.2f %.2f) yaw %.2f pitch %.2f\n",
                (unsigned long long)v, flag, force, g_lk.latch, sx, sy, rdf(c, D2_LOOK_YAW), rdf(c, D2_LOOK_PITCH));
    }
}

/* ---- First-person look outdoors (findings skill d2.md "First person outdoors").
 * Outdoors (and in the free-roam rooms: mode mask 2) Y held is a different
 * routine from the cabin's: the per-frame entry 0x8C04812A runs the set-up
 * 0x8C048218 once (context B = 0x8C3C7FB4, B+0 = 1) and then the update
 * 0x8C048390, and the camera takes the view 0x8C4AE794 at +0xF4 (the setter
 * 0x8C08BE8C).  B+0x10 is the look direction, B+0x24 the side axis
 * (horizontal, the heading - 90 degrees), B+0x40 / +0x44 the yaw / pitch in
 * degrees: each frame a D-pad direction turns the vectors 2 degrees (yaw about
 * up, pitch about the side axis), clamped to +-30.  Y let go leaves it at once
 * (B+0 = 0); the next entry starts from the centre.
 * Enhanced (the same settings as the cabin's):
 *  - first_person_toggle: a Y press in free roam holds Y for the game until
 *    the next press; it drops when free roam ends (the mask leaves 2, a
 *    movie), on a state load, and when the game does not take the view within
 *    OFP_GRACE polls or leaves it.
 *  - cam1p_freelook: in that view the right stick turns the look, analog
 *    (dead zone, curve, sensitivity, look_invert_y), within the game's +-30;
 *    it sets the yaw / pitch and rebuilds the two vectors from them (the
 *    heading from the side axis).  R3 clicked centres it.  The stick does not
 *    enter the view here: outside it the stick is the third-person camera's. */
#define D2_OFP        0x8C3C7FB4u   /* B: +0 1 while the view runs */
#define D2_OFP_DIR    (D2_OFP + 0x10u)
#define D2_OFP_SIDE   (D2_OFP + 0x24u)
#define D2_OFP_YAW    (D2_OFP + 0x40u)
#define D2_OFP_PITCH  (D2_OFP + 0x44u)
#define D2_OFP_VIEW   0x8C4AE794u   /* the camera's +0xF4 in this view */
#define OFP_GRACE     12u
static int in_ram(sh4_ctx *c, uint32_t a);

static struct {
    int latch, had, yprev, rs_prev, rs_moved, on_prev;
    unsigned forced;
    uint64_t log_v;
} g_of;

static int ofp_active(sh4_ctx *c) {
    uint32_t cam = sh4_read32(c, 0x8C4AE568u);
    return in_ram(c, cam) && sh4_read32(c, D2_OFP) == 1u && sh4_read32(c, cam + 0xF4u) == D2_OFP_VIEW;
}

/* the yaw / pitch (degrees) into the game's vectors */
static void ofp_set(sh4_ctx *c, float yaw, float pitch) {
    const float d2r = 3.14159265f / 180.f;
    float old = rdf(c, D2_OFP_YAW);
    float h = atan2f(rdf(c, D2_OFP_SIDE), rdf(c, D2_OFP_SIDE + 8u)) / d2r + 90.f - old + yaw;
    float hr = h * d2r, pr = pitch * d2r, sr = (h - 90.f) * d2r;
    wrf(c, D2_OFP_DIR, cosf(pr) * sinf(hr));
    wrf(c, D2_OFP_DIR + 4u, sinf(pr));
    wrf(c, D2_OFP_DIR + 8u, cosf(pr) * cosf(hr));
    wrf(c, D2_OFP_SIDE, sinf(sr));
    wrf(c, D2_OFP_SIDE + 4u, 0.f);
    wrf(c, D2_OFP_SIDE + 8u, cosf(sr));
    wrf(c, D2_OFP_YAW, yaw);
    wrf(c, D2_OFP_PITCH, pitch);
}

static void ofp_input(sh4_ctx *c, maple_cond *out) {
    if (!c || !c->ram) return;
    uint64_t v = holly_raise_count(0, 3);
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    int roam = in_ram(c, st) && sh4_read32(c, st) == 2u && !movie_running(v);
    int on = roam && ofp_active(c);
    int y = !(out->buttons & DC_Y_BIT);
    int ypress = y && !g_of.yprev;
    g_of.yprev = y;
    if (on != g_of.on_prev && g_lk.log)
        fprintf(stderr, "[d2] vblank %llu: first person outdoors %s\n", (unsigned long long)v, on ? "on" : "off");
    g_of.on_prev = on;
    if (!roam || !g_hostopt.first_person_toggle) {
        if (g_of.latch) fprintf(stderr, "[d2] vblank %llu: first-person look outdoors released (not free roam)\n", (unsigned long long)v);
        g_of.latch = 0;
    } else if (ypress) {
        g_of.latch = !g_of.latch;
        g_of.forced = 0;
        g_of.had = 0;
        fprintf(stderr, "[d2] vblank %llu: first-person look outdoors %s (toggle)\n", (unsigned long long)v, g_of.latch ? "on" : "off");
    }
    if (g_of.latch && !y) {
        if (on) {
            g_of.had = 1;
            g_of.forced = 0;
        } else if (g_of.had || ++g_of.forced > OFP_GRACE) {
            fprintf(stderr, "[d2] vblank %llu: first-person look outdoors released (the game %s)\n", (unsigned long long)v,
                    g_of.had ? "left it" : "did not take it");
            g_of.latch = 0;
            g_of.had = 0;
        }
        if (g_of.latch) out->buttons &= (uint16_t)~DC_Y_BIT;
    }
    if (!on || !g_hostopt.cam1p_freelook) {
        g_of.rs_prev = g_of.rs_moved = 0;
        return;
    }
    float sx, sy;
    int r3;
    float mag = d2_rstick(&sx, &sy, &r3);
    if (r3 && mag > 0.f) g_of.rs_moved = 1;
    if (!r3 && g_of.rs_prev && !g_of.rs_moved) {
        ofp_set(c, 0.f, 0.f);
        fprintf(stderr, "[d2] vblank %llu: first-person look outdoors centred (R3)\n", (unsigned long long)v);
    }
    if (!r3) g_of.rs_moved = 0;
    g_of.rs_prev = r3;
    if (mag > 0.f) {   /* right = yaw down, up = pitch up, as the D-pad */
        const float k = D2_LOOK_RATE / 60.f * (float)g_hostopt.stick_cam_sens / 100.f;
        float yaw = rdf(c, D2_OFP_YAW) - sx * k;
        float pitch = rdf(c, D2_OFP_PITCH) + (g_hostopt.look_invert_y ? -sy : sy) * k;
        if (yaw > D2_LOOK_MAX) yaw = D2_LOOK_MAX;
        if (yaw < -D2_LOOK_MAX) yaw = -D2_LOOK_MAX;
        if (pitch > D2_LOOK_MAX) pitch = D2_LOOK_MAX;
        if (pitch < -D2_LOOK_MAX) pitch = -D2_LOOK_MAX;
        ofp_set(c, yaw, pitch);
        if (g_lk.log && v >= g_of.log_v + 15) {
            g_of.log_v = v;
            fprintf(stderr, "[d2] look outdoors v=%llu stick (%.2f %.2f) yaw %.2f pitch %.2f dir (%.3f %.3f %.3f)\n",
                    (unsigned long long)v, sx, sy, yaw, pitch, rdf(c, D2_OFP_DIR), rdf(c, D2_OFP_DIR + 4u), rdf(c, D2_OFP_DIR + 8u));
        }
    }
}

/* ---- The photo viewfinder (findings skill d2.md "The photo viewfinder").
 * The camera item's view is a task of its own on V = 0x8C4AD020 (set up by
 * 0x8C080F40: V+0 = 1, the mode mask |= 0x80000; per frame 0x8C0813CE runs
 * its phase V+8).  Phase 3 is aiming: while V+0xC == 0 the update
 * 0x8C080B04 turns the view by the held directions (the pad's +8 bits or the
 * stick digitised at *0x8C2D0DBC + 0xAC: 0x10 up, 0x20 down, 0x80 right,
 * 0x40 left), 2 degrees a game frame, no ramp, by rotating the direction
 * V+0x8C about the up axis (yaw V+0xBC) or the side axis V+0xA0 (pitch
 * V+0xC0), each within +-V+0xB8 (30, or 8 where *(*0x8C2D1244 + 0x20) == 2);
 * the 0x10000 / 0x20000 held bits zoom (the field of view V+0x98 from V+0x78
 * down by up to 40).  A starts the photo (V+0xC non-zero through the shot and
 * the "Select a VMU to save" screen), B leaves (phase 5, mask |= 0x1000).
 * Each entry starts at yaw = pitch = 0 from the base view V+0x6C.  The stick
 * is a switch (half tilt does nothing), and the left stick is the only way.
 * Enhanced (cam1p_freelook, as the first-person looks): while aiming the
 * right stick turns the view, analog (dead zone, curve, speed, look_invert_y)
 * at the first-person look's rate, within the game's clamp; it writes the
 * yaw / pitch and rebuilds the direction and side axis from the base view.
 * R3 clicked centres it (the entry's view); the mouse turns it (look_mouse).
 * The left stick, A and B stay the game's. */
#define D2_VF          0x8C4AD020u   /* V: +0 1 while the camera item is out */
#define D2_VF_PHASE    (D2_VF + 0x08u)   /* 3: aiming */
#define D2_VF_SHOT     (D2_VF + 0x0Cu)   /* 0 while aiming; the photo and its save screen: not 0 */
#define D2_VF_BASE     (D2_VF + 0x6Cu)   /* the view at yaw = pitch = 0 */
#define D2_VF_DIR      (D2_VF + 0x8Cu)
#define D2_VF_SIDE     (D2_VF + 0xA0u)
#define D2_VF_MAX      (D2_VF + 0xB8u)   /* the game's clamp, degrees */
#define D2_VF_YAW      (D2_VF + 0xBCu)
#define D2_VF_PITCH    (D2_VF + 0xC0u)
#define D2_MODE_VF     0x00080000u   /* mode mask: the camera item is out */

static struct {
    int on_prev, rs_prev, rs_moved;
    uint64_t log_v;
} g_vf;

/* aiming through the viewfinder now (the game's update runs); *max its clamp */
static int vf_active(sh4_ctx *c, float *max) {
    uint32_t m = game_mode(c);
    if (m == ~0u || !(m & D2_MODE_VF) || (m & 0x200u) || movie_running(holly_raise_count(0, 3))) return 0;
    if (sh4_read32(c, D2_VF) != 1u || sh4_read32(c, D2_VF_PHASE) != 3u || sh4_read32(c, D2_VF_SHOT) != 0u) return 0;
    float mx = rdf(c, D2_VF_MAX);
    float bx = rdf(c, D2_VF_BASE), by = rdf(c, D2_VF_BASE + 4u), bz = rdf(c, D2_VF_BASE + 8u);
    float bl = bx * bx + by * by + bz * bz, hl = bx * bx + bz * bz;
    if (!(mx > 0.f && mx <= 90.f) || !(bl > 0.8f && bl < 1.2f) || !(hl > 0.01f)) return 0;   /* not the layout we know */
    *max = mx;
    return 1;
}

/* the yaw / pitch (degrees) into the game's vectors: the base view turned by
 * the pitch about its side axis, then by the yaw about the up axis, as the
 * game's 2-degree steps compose (they commute: the pitch is about the side
 * axis the yaw turned) */
static void vf_set(sh4_ctx *c, float yaw, float pitch) {
    const float d2r = 3.14159265f / 180.f;
    float bx = rdf(c, D2_VF_BASE), by = rdf(c, D2_VF_BASE + 4u), bz = rdf(c, D2_VF_BASE + 8u);
    float h0 = atan2f(bx, bz);
    float sx = -cosf(h0), sz = sinf(h0);   /* the side axis at yaw 0: horizontal, the heading - 90 */
    float cp = cosf(pitch * d2r), sp = sinf(pitch * d2r);
    float kd = sx * bx + sz * bz;          /* s . b */
    /* Rodrigues about s: b cos p + (s x b) sin p + s (s . b)(1 - cos p); s x b = (-sz by, sz bx - sx bz, sx by) */
    float dx = bx * cp - sz * by * sp + sx * kd * (1.f - cp);
    float dy = by * cp + (sz * bx - sx * bz) * sp;
    float dz = bz * cp + sx * by * sp + sz * kd * (1.f - cp);
    float ca = cosf(yaw * d2r), sa = sinf(yaw * d2r);   /* about up: x' = x cos a + z sin a, z' = z cos a - x sin a */
    wrf(c, D2_VF_DIR, dx * ca + dz * sa);
    wrf(c, D2_VF_DIR + 4u, dy);
    wrf(c, D2_VF_DIR + 8u, dz * ca - dx * sa);
    wrf(c, D2_VF_SIDE, sx * ca + sz * sa);
    wrf(c, D2_VF_SIDE + 4u, 0.f);
    wrf(c, D2_VF_SIDE + 8u, sz * ca - sx * sa);
    wrf(c, D2_VF_YAW, yaw);
    wrf(c, D2_VF_PITCH, pitch);
}

static float clampf_abs(float v, float m) { return v > m ? m : v < -m ? -m : v; }

static void vf_input(sh4_ctx *c) {
    if (!c || !c->ram) return;
    uint64_t v = holly_raise_count(0, 3);
    float max = 0.f;
    int on = vf_active(c, &max);
    if (on != g_vf.on_prev && g_lk.log)
        fprintf(stderr, "[d2] vblank %llu: photo viewfinder %s\n", (unsigned long long)v, on ? "aiming" : "not aiming");
    g_vf.on_prev = on;
    if (!on || !g_hostopt.cam1p_freelook) {
        g_vf.rs_prev = g_vf.rs_moved = 0;
        return;
    }
    float sx, sy;
    int r3;
    float mag = d2_rstick(&sx, &sy, &r3);
    if (r3 && mag > 0.f) g_vf.rs_moved = 1;
    if (!r3 && g_vf.rs_prev && !g_vf.rs_moved) {
        vf_set(c, 0.f, 0.f);
        fprintf(stderr, "[d2] vblank %llu: photo viewfinder centred (R3)\n", (unsigned long long)v);
    }
    if (!r3) g_vf.rs_moved = 0;
    g_vf.rs_prev = r3;
    if (mag > 0.f) {   /* right = yaw down, up = pitch up, as the game's directions */
        const float k = D2_LOOK_RATE / 60.f * (float)g_hostopt.stick_cam_sens / 100.f;
        float yaw = clampf_abs(rdf(c, D2_VF_YAW) - sx * k, max);
        float pitch = clampf_abs(rdf(c, D2_VF_PITCH) + (g_hostopt.look_invert_y ? -sy : sy) * k, max);
        vf_set(c, yaw, pitch);
        if (g_lk.log && v >= g_vf.log_v + 15) {
            g_vf.log_v = v;
            fprintf(stderr, "[d2] viewfinder v=%llu stick (%.2f %.2f) yaw %.2f pitch %.2f (clamp %.0f) dir (%.3f %.3f %.3f)\n",
                    (unsigned long long)v, sx, sy, yaw, pitch, max, rdf(c, D2_VF_DIR), rdf(c, D2_VF_DIR + 4u),
                    rdf(c, D2_VF_DIR + 8u));
        }
    }
}

/* ---- The mouse in the first-person looks and in a fight's aim ----
 * First person (the cabin's look, the outdoor one and the photo viewfinder):
 * while the game's look runs, the mouse turns it by mouse_sensitivity x
 * KBM_DEG_PER_COUNT degrees a count (mouse_invert_y), within the game's clamp
 * (+-30; the viewfinder's own), as the right stick does.  In the cabin the
 * mouse enters the look as well (look_mouse_end above); outdoors it is the
 * third-person camera's, so there Y enters the look, and the camera item the
 * viewfinder.
 * The hunting rifle's scope: "The rifle's scope", below.
 * A fight: "The fight's sight", below. */
#define D2_SIGHT       0x8C4C54B4u   /* its screen x, +4 y */
#define SIGHT_PX_DEG   (640.f / 68.f)
static struct {
    int on;             /* the sight is at x, y (else it is the game's) */
    float x, y;
    float over;         /* pixels pushed past a border, right positive; over_vb: the last */
    uint64_t over_vb;
    int turn;           /* 1 X / B pressed for an edge turn, 2 the view turns */
    uint64_t turn_vb;
    unsigned press;     /* polls left of that press, of the pad's bit */
    uint16_t bit;
    uint64_t stick_vb;  /* the stick last moved it */
    uint64_t sight_vb, lock_vb;   /* the vblank a sight routine / the one that holds a target last ran */
    int locks;          /* the last sight routine was that one (the handgun) */
    int free;           /* the place was taken from it, with this weapon: it waits */
    int wait;           /* the stick takes nothing from it until it has been let go */
    uint32_t tgt;       /* the target it holds */
    float hold;         /* 0 the game's turn of the view with the sight .. 1 ours (aim_pan_exit) */
    uint32_t actor;     /* Laura's task in a fight (aim_pan_exit: only her aiming calls it) */
    uint32_t fn_log;
    uint64_t log_v;
} g_aim;

/* the assists Invincibility and One-hit kills (damage_entry, below) */
#define HIT_ACTORS 16
static struct {
    uint32_t player;    /* Laura's actor data (0: not seen since the last load) */
    unsigned hits;      /* hits logged */
    uint32_t cur;       /* the actor of the hit in progress (entry -> exit; 0: none) */
    float dmg, before;  /* its damage (the game's) and life before */
    const char *note;   /* the assist's part in it */
    uint32_t actor[HIT_ACTORS];   /* enemies hit, and their hits so far */
    unsigned count[HIT_ACTORS];
    int random;         /* this fight came from the step roll (fight_start); 0: the story's, or not known */
    int in_fight;       /* the mode mask had the fight bit at the last frame */
    uint32_t staged[HIT_ACTORS];   /* actors whose code reads the life they were given (staged_mark) */
    unsigned staged_n;  /* marks made (the ring's next slot) */
    char phase_note[48];
} g_hit;
/* the assist "Infinite ammo": the counts as one of the four functions starts (below) */
static struct {
    uint32_t on;       /* the function running (0: none, or the assist off) */
    uint32_t weapon;
    int32_t mag[2], spare[2];   /* weapons 2 and 4 */
    int32_t stock;     /* weapon 3 */
    unsigned said;
} g_ammo;

/* this poll's mouse turn in degrees (right, up); 0 when it did not move */
static int mouse_turn_deg_at(int sens, float *right, float *up) {
    float mdx = 0.f, mdy = 0.f, mr = 0.f, mu = 0.f;
    kbm_mouse_delta(&mdx, &mdy);
    *right = *up = 0.f;
    if (mdx == 0.f && mdy == 0.f) return 0;
    kbm_mouse_angles(mdx, mdy, sens, g_hostopt.mouse_invert_y, &mr, &mu);
    *right = mr * 57.2957795f;
    *up = mu * 57.2957795f;
    return *right != 0.f || *up != 0.f;
}
static int mouse_turn_deg(float *right, float *up) { return mouse_turn_deg_at(g_hostopt.mouse_sens, right, up); }

static float clamp_look(float d) { return d > D2_LOOK_MAX ? D2_LOOK_MAX : d < -D2_LOOK_MAX ? -D2_LOOK_MAX : d; }

/* ---- The rifle's scope (since 1.0.2; report 111825) ----
 * Aiming the hunting rifle outdoors, the view through the scope is a camera
 * routine of its own, 0x8C095CB8 (r4 = its block S), once a game frame while
 * the player aims: S+0x1C the pitch (up is less) and S+0x20 the yaw (right is
 * less) in degrees, turned by the stick and then clamped there (the pitch to
 * +-50, the yaw in some scenes to +-80 about S+0x84), S+0x40 the zoom, 0 to
 * S+0x44 (5000, or less with something in the way), 100 a frame by L (out)
 * and R (in).  S+0x48 is not 0 while a shot's kick or the raise runs: the
 * stick does nothing then.
 *  - the mouse: its turn since the last frame is added at the routine's entry,
 *    so the game's own clamps hold.  Speed: the fight's
 *    (combat_mouse_sensitivity), less the further in the zoom is
 *  - the wheel: SCOPE_NOTCH of zoom a notch, forward in, over a few frames;
 *    W / S zoom too (d2_keys.c k_scope: R / L)
 * Nothing is written while neither moves: the pad's scope is the game's. */
#define D2_SCOPE_FN    0x8C095CB8u
#define SCOPE_NOTCH    500.f
#define SCOPE_STEP     250.f          /* the most of it in a frame */
#define SCOPE_LIVE     8u             /* vblanks since its last frame */
static struct {
    uint64_t vb;        /* its last frame (0: none) */
    float yaw, pitch;   /* degrees right and up, not yet given */
    float zoom;         /* likewise, in positive */
    float z, max;       /* the zoom and its most at its last frame (R3's snap) */
    uint64_t log_v;
} g_scope;
int d2_scope_live(void);
/* R3 through the scope (Enhanced, bumper_steps, since 1.0.2): all the way in,
 * or all the way out when more than half in; over a few frames (SCOPE_STEP) */
static void scope_r3(void) {
    if (!g_hostopt.bumper_steps || !d2_scope_live() || g_scope.max <= 0.f) return;
    int out = g_scope.z > g_scope.max * 0.5f;
    g_scope.zoom = out ? -g_scope.z : g_scope.max - g_scope.z;
    fprintf(stderr, "[d2] vblank %llu: R3 in the scope: zoom %s (%.0f of %.0f)\n",
            (unsigned long long)holly_raise_count(0, 3), out ? "out" : "in", g_scope.z, g_scope.max);
}
int d2_scope_live(void) {
    uint64_t v = holly_raise_count(0, 3);
    return g_scope.vb && v >= g_scope.vb && v - g_scope.vb <= SCOPE_LIVE;
}
static void scope_drop(void) { g_scope.yaw = g_scope.pitch = g_scope.zoom = 0.f; }
/* every poll: 1 while the scope has the mouse */
static int scope_mouse(void) {
    if (!d2_scope_live()) {
        scope_drop();
        return 0;
    }
    float r, u;
    if (mouse_turn_deg_at(g_hostopt.combat_mouse_sens, &r, &u)) {
        g_scope.yaw += r;
        g_scope.pitch += u;
    }
    g_scope.zoom += kbm_wheel_take() * SCOPE_NOTCH;
    return 1;
}
/* the routine's entry */
static void scope_entry(sh4_ctx *c) {
    uint32_t s = c->r[4];
    uint64_t v = holly_raise_count(0, 3);
    g_scope.vb = v;
    if (!in_ram(c, s) || !in_ram(c, s + 0x88u)) return;
    if (rdf(c, s + 0x48u) != 0.f) {
        scope_drop();
        return;
    }
    float z = rdf(c, s + 0x40u), max = rdf(c, s + 0x44u);
    g_scope.z = z;
    g_scope.max = max;
    if (g_scope.zoom != 0.f) {
        float d = g_scope.zoom > SCOPE_STEP ? SCOPE_STEP : g_scope.zoom < -SCOPE_STEP ? -SCOPE_STEP : g_scope.zoom;
        g_scope.zoom -= d;
        z += d;
        if (z > max) z = max;
        if (z < 0.f) z = 0.f;
        if (z == 0.f || z == max) g_scope.zoom = 0.f;   /* at an end: nothing saved up */
        wrf(c, s + 0x40u, z);
    }
    if (g_scope.yaw != 0.f || g_scope.pitch != 0.f) {
        float k = 1.f / (1.f + (z > 0.f ? z : 0.f) / 2500.f);   /* the routine's own magnification, 1 + 2 z / 5000 */
        wrf(c, s + 0x1Cu, rdf(c, s + 0x1Cu) - g_scope.pitch * k);
        wrf(c, s + 0x20u, rdf(c, s + 0x20u) - g_scope.yaw * k);
        g_scope.yaw = g_scope.pitch = 0.f;
    }
    if (g_lk.log && v >= g_scope.log_v + 15) {
        g_scope.log_v = v;
        fprintf(stderr, "[d2] scope v=%llu block %08X pitch %.3f yaw %.3f zoom %.0f of %.0f\n", (unsigned long long)v, s,
                rdf(c, s + 0x1Cu), rdf(c, s + 0x20u), z, max);
    }
}

/* first person: the mouse turns the cabin's look, the outdoor one or the photo viewfinder, whichever runs */
static void look_mouse(sh4_ctx *c) {
    float r, u;
    if (!c || !c->ram || scope_mouse() || !mouse_turn_deg(&r, &u)) return;
    uint64_t v = holly_raise_count(0, 3);
    int cabin = g_lk.fn_vb != ~0ull && v - g_lk.fn_vb <= 2 && !movie_running(v) && !(game_mode(c) & MODE_QUICK);
    if (cabin && g_lk.mouse == 2) return;   /* the view is on its way back */
    if (cabin && g_hostopt.cam1p_freelook && !g_lk.mouse) {
        if (g_lk.latch) {   /* Y's look, turned by the mouse */
            g_lk.latch = 0;
            g_lk.mouse = 1;
        } else if (!g_lk.m_busy && sh4_read32(c, D2_LOOK_FLAG) != 1u && sh4_read32(c, D2_PATH_BUSY) != 1u &&
                   sh4_read32(c, D2_TAKE) != 1u) {
            if (v - g_lk.m_vb > 10) g_lk.m_r = g_lk.m_u = 0.f;
            g_lk.m_vb = v;
            g_lk.m_r += r;
            g_lk.m_u += u;
            if (fabsf(g_lk.m_r) + fabsf(g_lk.m_u) >= LOOK_M_ENTER) {
                g_lk.mouse = 1;
                g_lk.forced = 0;
                g_lk.had_flag = 0;
                g_lk.m_r = g_lk.m_u = 0.f;
                fprintf(stderr, "[d2] vblank %llu: mouse look: on\n", (unsigned long long)v);
            }
        }
    }
    if (cabin && sh4_read32(c, D2_LOOK_FLAG) == 1) {
        float yaw = clamp_look(rdf(c, D2_LOOK_YAW) - r), pitch = clamp_look(rdf(c, D2_LOOK_PITCH) + u);
        wrf(c, D2_LOOK_YAW, yaw);   /* right = yaw down, as the stick */
        wrf(c, D2_LOOK_PITCH, pitch);
        wrf(c, D2_LOOK_VYAW, 0.f);
        wrf(c, D2_LOOK_VPIT, 0.f);
        if (g_lk.log && v >= g_aim.log_v + 15) {
            g_aim.log_v = v;
            fprintf(stderr, "[d2] look v=%llu mouse (%.2f %.2f deg) yaw %.2f pitch %.2f\n", (unsigned long long)v, r, u, yaw, pitch);
        }
        return;
    }
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    if (in_ram(c, st) && sh4_read32(c, st) == 2u && !movie_running(v) && ofp_active(c)) {
        float yaw = clamp_look(rdf(c, D2_OFP_YAW) - r), pitch = clamp_look(rdf(c, D2_OFP_PITCH) + u);
        ofp_set(c, yaw, pitch);
        if (g_lk.log && v >= g_aim.log_v + 15) {
            g_aim.log_v = v;
            fprintf(stderr, "[d2] look outdoors v=%llu mouse (%.2f %.2f deg) yaw %.2f pitch %.2f\n", (unsigned long long)v, r, u, yaw,
                    pitch);
        }
        return;
    }
    float max;
    if (vf_active(c, &max)) {   /* the photo viewfinder, within its clamp */
        float yaw = clampf_abs(rdf(c, D2_VF_YAW) - r, max), pitch = clampf_abs(rdf(c, D2_VF_PITCH) + u, max);
        vf_set(c, yaw, pitch);
        if (g_lk.log && v >= g_aim.log_v + 15) {
            g_aim.log_v = v;
            fprintf(stderr, "[d2] viewfinder v=%llu mouse (%.2f %.2f deg) yaw %.2f pitch %.2f\n", (unsigned long long)v, r, u, yaw, pitch);
        }
    }
}

/* ---- The fight's sight (findings skill d2.md "The fight's sight and its view") ----
 * The sight is a point on the 640x480 screen (0x8C4C54B4 x, +4 y).  Each
 * frame the game moves it with one of three routines (0x8C19BBF4 picks):
 * 0x8C19B8AC eases it to the centre + the stick x ~312 by 3 to 10% a frame and
 * not at all within 10 pixels of there, 0x8C19B9F0 moves it with the D-pad,
 * 0x8C19B58C holds it on a target.  The view turns with it: 0x8C134B44 makes
 * the turn 15 degrees x (sight - centre) / half the screen.
 * The mouse's aim is a place of its own, x and y, from the sight's at the
 * first movement: a count moves it as far as combat_mouse_sensitivity x
 * KBM_DEG_PER_COUNT degrees of the 68 degree view are across 640 pixels, and
 * the three routines' exits put it in the sight, so nothing eases it and no
 * small movement is lost.  It stays while the mouse rests.
 * The view meanwhile rests in the middle half and makes its whole turn in
 * the outer part (aim_pan_exit), so every angle the game reaches is reached.
 * Dropped when the fight ends, when the D-pad is pressed and, with
 * combat_aiming 0, when the stick leaves AIM_TAKEOVER with the mouse at rest:
 * the game's routine goes on from where the sight is.
 * X / B turn the view to the next target: Laura's task (aim_pan_exit) holds it
 * at +0xE0 (left, X) and +0xDC (right, B), 0 for none, the words the HUD's
 * prompts are drawn from; its routine is 0x8C135FFE at rest and 0x8C135B40
 * then 0x8C135E1C in the turn.  Mouse movement in a turn is dropped and the
 * sight goes back to the centre, whatever pressed the button.
 * combat_aiming 1 (Enhanced): the pad's left stick moves that same place at
 * a speed, AIM_STICK_SPEED pixels a second at full tilt x
 * combat_stick_sensitivity, by the square of the tilt past a small dead
 * zone, instead of being eased to; the D-pad stays the game's.  0: nothing
 * here reads or writes for the pad.
 * The handgun: 0x8C19B58C holds the sight on a target by itself.  In the
 * game X and B do nothing then (0x8C135600), and the D-pad or a push of the
 * stick left / right chooses the next target (0x8C4FE0DC, its id), with a turn
 * of the view if it is far.  The mouse, or with combat_aiming 1 the stick,
 * takes the place from it and keeps it; the next target asked for, a turn or
 * a change to the handgun gives it back (aim_give), and the stick must then be
 * let go before it takes it again.  With combat_aiming 1 the game does not
 * see the stick then, and X / B are the D-pad's left / right (aim_handgun).
 * combat_edge_turn: the mouse pushed AIM_PUSH pixels on past the left or
 * right border presses X / B once, if there is a target on that side. */
#define D2_SIGHT_LOCK  0x8C19B58Cu
#define D2_LOCK_TGT    0x8C4FE0DCu   /* its target, an actor's id */
#define D2_SIGHT_STICK 0x8C19B8ACu
#define D2_SIGHT_DPAD  0x8C19B9F0u
#define D2_SIGHT_PAN   0x8C134B44u
#define D2_PAN         0x8C4FCA2Cu   /* the view's turn with the sight, degrees: down, +4 right */
#define D2_TASK_NOW    0x8C4C5404u   /* the task whose code runs */
#define D2_AIM_REST    0x8C135FFEu
#define D2_AIM_TURN0   0x8C135B40u
#define D2_AIM_TURN1   0x8C135E1Cu
#define D2_TGT_RIGHT   0xDCu
#define D2_TGT_LEFT    0xE0u
#define AIM_CX 320.f
#define AIM_CY 240.f
#define AIM_RX 312.f                 /* as far as the stick takes it */
#define AIM_RY 232.f
#define AIM_TAKEOVER   0.25f
#define AIM_PUSH       120.f         /* pixels on past the border: 2/5 of the way from the centre to it */
#define AIM_PUSH_REST  15u           /* vblanks without a push outward: the push starts again */
#define AIM_PRESS      4u            /* polls X / B is held */
#define AIM_STICK_DZ   0.08f
#define AIM_STICK_SPEED 600.f
#define AIM_TURN_WAIT  30u           /* vblanks for the turn to begin */
#define AIM_HOLD       0.5f          /* the view rests while the sight is within this part of the way to the border */

static void aim_drop(void) {
    g_aim.on = 0;
    g_aim.over = 0.f;
    g_aim.turn = 0;
    g_aim.press = 0;
}

static float aim_clamp(float v, float mid, float r) { return v < mid - r ? mid - r : v > mid + r ? mid + r : v; }

static void aim_take(sh4_ctx *c, uint64_t v, const char *who) {
    if (g_aim.on) return;
    g_aim.on = 1;
    g_aim.free = g_aim.locks;
    g_aim.x = aim_clamp(rdf(c, D2_SIGHT), AIM_CX, AIM_RX);
    g_aim.y = aim_clamp(rdf(c, D2_SIGHT + 4u), AIM_CY, AIM_RY);
    g_aim.over = 0.f;
    fprintf(stderr, "[d2] vblank %llu: %s moves the fight's sight\n", (unsigned long long)v, who);
}

/* the sight back to the routine that holds it on a target */
static void aim_give(uint64_t v, const char *why) {
    g_aim.wait = 1;
    g_aim.free = 0;
    g_aim.over = 0.f;
    if (!g_aim.on) return;
    g_aim.on = 0;
    fprintf(stderr, "[d2] vblank %llu: aim: the game holds the sight again (%s)\n", (unsigned long long)v, why);
}

/* a push past a border: 1 when it is enough for a turn */
static int aim_push(float past, uint64_t v) {
    if (past == 0.f) {
        if (v - g_aim.over_vb > AIM_PUSH_REST) g_aim.over = 0.f;
        return 0;
    }
    if (g_aim.over * past < 0.f || v - g_aim.over_vb > AIM_PUSH_REST) g_aim.over = 0.f;
    g_aim.over += past;
    g_aim.over_vb = v;
    return fabsf(g_aim.over) >= AIM_PUSH;
}

#define AIM_XB (DC_X_BIT | DC_B_BIT)
#define DC_LEFT_BIT  (1u << 6)
#define DC_RIGHT_BIT (1u << 7)
#define AIM_LR (DC_LEFT_BIT | DC_RIGHT_BIT)

/* combat_aiming 1, the handgun: the stick is the sight's alone, X / B choose the next target */
static void aim_handgun(maple_cond *out) {
    if (!g_aim.locks || !g_hostopt.combat_aim) return;
    out->joyx = out->joyy = 128;
    if (!(out->buttons & DC_X_BIT)) out->buttons &= (uint16_t)~DC_LEFT_BIT;
    if (!(out->buttons & DC_B_BIT)) out->buttons &= (uint16_t)~DC_RIGHT_BIT;
}

/* every poll of a fight (d2_input) */
static void aim_input(sh4_ctx *c, maple_cond *out) {
    if (!c || !c->ram) return;
    uint64_t v = holly_raise_count(0, 3);
    uint32_t m = game_mode(c);
    if (m == ~0u || !(m & 0x01u) || (m & MODE_SCENE) || movie_running(v)) {
        if (g_aim.on && g_lk.log) fprintf(stderr, "[d2] vblank %llu: mouse aim: the fight is over\n", (unsigned long long)v);
        aim_drop();
        g_aim.actor = 0;
        g_aim.wait = 1;   /* the stick she walked with is no aim */
        g_aim.locks = 0;
        return;
    }
    if (m & MODE_QUICK) {   /* the item or weapon menu: its keys step the list, the sight waits where it is */
        g_aim.wait = 1;
        return;
    }
    float r, u;
    int moved = mouse_turn_deg_at(g_hostopt.combat_mouse_sens, &r, &u);
    uint32_t a = g_aim.actor, fn = a ? sh4_read32(c, a) : 0;
    if (g_lk.log && fn != g_aim.fn_log) {
        g_aim.fn_log = fn;
        fprintf(stderr, "[d2] vblank %llu: aim: routine %08X\n", (unsigned long long)v, fn);
    }
    int turning = fn == D2_AIM_TURN0 || fn == D2_AIM_TURN1;
    int live = g_aim.sight_vb && v - g_aim.sight_vb <= 12u;   /* the game moves the sight now */
    if (turning || g_aim.turn == 1) {
        if (turning && g_aim.turn != 2) {
            g_aim.turn = 2;
            if (g_lk.log) fprintf(stderr, "[d2] vblank %llu: aim: the view turns to a target\n", (unsigned long long)v);
        }
        if (turning && g_aim.locks) aim_give(v, "a turn");
        else if (turning && live && g_hostopt.combat_aim) aim_take(c, v, "the turn");   /* the D-pad's place goes to the centre too */
        if (turning && g_aim.on) {   /* eased: the view turns with the sight */
            g_aim.x = AIM_CX + (g_aim.x - AIM_CX) * 0.8f;
            g_aim.y = AIM_CY + (g_aim.y - AIM_CY) * 0.8f;
        }
        if (g_aim.press) {
            g_aim.press--;
            out->buttons &= (uint16_t)~g_aim.bit;
        }
        aim_handgun(out);
        if (!turning && v - g_aim.turn_vb > AIM_TURN_WAIT) g_aim.turn = 0;   /* the game took no turn */
        return;
    }
    if (g_aim.turn == 2) {
        g_aim.turn = 0;
        g_aim.press = 0;
        g_aim.over = 0.f;
        if (g_aim.locks) g_aim.wait = 1;
        if (g_aim.on) {
            g_aim.x = AIM_CX;
            g_aim.y = AIM_CY;
        }
        if (g_lk.log)
            fprintf(stderr, "[d2] vblank %llu: aim: the turn is over%s\n", (unsigned long long)v, g_aim.on ? ", the sight in the centre" : "");
    }
    float px = ((float)out->joyx - 128.f) / 127.f, py = ((float)out->joyy - 128.f) / 127.f;
    int lock = g_aim.lock_vb && v - g_aim.lock_vb <= 12u;
    const char *drop = NULL;
    float pm = sqrtf(px * px + py * py);
    if (pm <= AIM_STICK_DZ) g_aim.wait = 0;
    if (lock && (out->buttons & (AIM_XB | AIM_LR)) != (AIM_XB | AIM_LR)) aim_give(v, "the next target");   /* the one it holds, if alone */
    if (g_hostopt.combat_aim && !(lock && g_aim.wait) && live && pm > AIM_STICK_DZ) {
        float s = pm > 1.f ? 1.f : (pm - AIM_STICK_DZ) / (1.f - AIM_STICK_DZ);
        uint64_t dt = v - g_aim.stick_vb;
        if (dt > 4u) dt = 1;   /* a new push */
        g_aim.stick_vb = v;
        s = s * s * AIM_STICK_SPEED / 60.f * (float)g_hostopt.combat_stick_sens / 100.f * (float)dt;
        aim_take(c, v, "the pad's stick");
        g_aim.x = aim_clamp(g_aim.x + px / pm * s, AIM_CX, AIM_RX);
        g_aim.y = aim_clamp(g_aim.y + py / pm * s, AIM_CY, AIM_RY);
    } else if (!moved && !g_hostopt.combat_aim && (fabsf(px) > AIM_TAKEOVER || fabsf(py) > AIM_TAKEOVER)) drop = "the pad's stick takes the sight";
    else if (!lock && (out->buttons & DC_DPAD_BITS) != DC_DPAD_BITS) drop = "the D-pad takes the sight";
    if (drop && g_aim.on) {
        fprintf(stderr, "[d2] vblank %llu: mouse aim: %s at (%.0f %.0f)\n", (unsigned long long)v, drop, g_aim.x, g_aim.y);
        aim_drop();
    }
    if (moved && live) {
        aim_take(c, v, "mouse aim: the mouse");
        float x = g_aim.x + r * SIGHT_PX_DEG, y = g_aim.y - u * SIGHT_PX_DEG;
        g_aim.x = aim_clamp(x, AIM_CX, AIM_RX);
        g_aim.y = aim_clamp(y, AIM_CY, AIM_RY);
        if (aim_push(x - g_aim.x, v)) {
            int right = g_aim.over > 0.f;
            uint32_t t = a && fn == D2_AIM_REST ? sh4_read32(c, a + (right ? D2_TGT_RIGHT : D2_TGT_LEFT)) : 0;
            g_aim.over = 0.f;   /* one push, one turn */
            if (t && lock && sh4_read32(c, t + 8u) == g_aim.tgt) t = 0;   /* the one it holds already */
            if (t && g_hostopt.combat_edge_turn) {
                g_aim.turn = 1;
                g_aim.turn_vb = v;
                g_aim.bit = lock ? right ? DC_RIGHT_BIT : DC_LEFT_BIT : right ? DC_B_BIT : DC_X_BIT;
                g_aim.press = AIM_PRESS;
            }
            if (g_hostopt.combat_edge_turn)
                fprintf(stderr, "[d2] vblank %llu: mouse aim: pushed past the %s border: %s\n", (unsigned long long)v,
                        right ? "right" : "left", t ? right ? "B, the next target" : "X, the next target" : "no target there");
        }
    }
    aim_handgun(out);
    if (g_aim.on && g_lk.log && v >= g_aim.log_v + 15) {
        g_aim.log_v = v;
        fprintf(stderr, "[d2] mouse aim v=%llu at (%.1f %.1f) sight (%.1f %.1f) routine %08X targets %08X %08X\n", (unsigned long long)v,
                g_aim.x, g_aim.y, rdf(c, D2_SIGHT), rdf(c, D2_SIGHT + 4u), fn, a ? sh4_read32(c, a + D2_TGT_LEFT) : 0,
                a ? sh4_read32(c, a + D2_TGT_RIGHT) : 0);
    }
}

/* the sight's three routines, at their return */
static void aim_sight_exit(sh4_ctx *c, uint32_t fn) {
    uint64_t v = holly_raise_count(0, 3);
    g_aim.sight_vb = v;
    g_aim.locks = fn == D2_SIGHT_LOCK;
    if (g_aim.locks) {
        uint32_t t = sh4_read32(c, D2_LOCK_TGT);
        g_aim.lock_vb = v;
        if (g_aim.on && !g_aim.free) aim_give(v, "the handgun's aim");   /* a place from another weapon */
        else if (t != g_aim.tgt && g_aim.turn == 1) aim_give(v, "the edge's target");
        g_aim.tgt = t;
    } else g_aim.free = 0;
    if (!g_aim.on) return;
    wrf(c, D2_SIGHT, g_aim.x);
    wrf(c, D2_SIGHT + 4u, g_aim.y);
}

/* 0x8C134B44 at its return: the view's turn for this frame's sight */
static float aim_pan(float turn, float at, float mid) {
    float t = fabsf(at - mid) / mid;
    if (t < 1e-4f) return turn;
    float k = t <= AIM_HOLD ? 0.f : (t - AIM_HOLD) / (1.f - AIM_HOLD) / t;
    return turn * (1.f + (k - 1.f) * g_aim.hold);
}
static void aim_pan_exit(sh4_ctx *c) {
    uint32_t t = sh4_read32(c, D2_TASK_NOW);
    g_aim.actor = in_ram(c, t) && in_ram(c, t + 0x200u) ? t : 0;
    if (g_aim.on) g_aim.hold = g_aim.hold < 0.9f ? g_aim.hold + 0.1f : 1.f;   /* a third of a second, so the view never jumps */
    else g_aim.hold = g_aim.hold > 0.1f ? g_aim.hold - 0.1f : 0.f;
    if (g_aim.hold <= 0.f) return;
    wrf(c, D2_PAN, aim_pan(rdf(c, D2_PAN), rdf(c, D2_SIGHT + 4u), AIM_CY));
    wrf(c, D2_PAN + 4u, aim_pan(rdf(c, D2_PAN + 4u), rdf(c, D2_SIGHT), AIM_CX));
}

/* ---- the right-stick free camera, third person (hostopt freecam) ----
 *
 * D2's camera object is *0x8C4AE568 (0x8C5B1380): +0x154 eye, +0x160 target
 * (world floats), +0xF4 another camera to use instead (first person, set
 * scenes: non-zero), +0xF0 the FOV (68).  On foot outdoors the game trails
 * the eye ~500 units behind the target (the player + ~150 up) and every
 * frame calls the view builder sub_8C086D20, which copies the eye to +0x40
 * and +0xB8, puts normalize(target - eye) at +0x4C and +0xC4 and builds the
 * Ninja view (njSetPerspective, the view matrix) that draws and culls.
 *
 * The hook at the entry of sub_8C086D20 moves the eye about the target by
 * the yaw / pitch / distance offsets, so the view, culling and LOD use the
 * moved camera; the game's own eye is put back (with the copies the builder
 * made of ours) at the entry of the next frame, 0x8C010D12, before any game
 * logic reads it: the game's follow and the player's movement see their own
 * camera.  With the offsets at zero nothing is written.  The moved eye keeps
 * out of the ground and walls through the game's own collision sweep (below).
 *
 * Active only in free roam while the game runs its follow camera: the mode
 * mask *(*0x8C2D1244) == 2 (on foot, outdoors and in the free-roam interiors
 * such as the crashed plane; 0x40 the cabin's first person), no other camera
 * at +0xF4, the camera's mode task (+0x13C, a task of 0x8C010902: its +4 is
 * the mode function) running the follow mode sub_8C0886FC, the builder's
 * third argument 0, no movie.  The game changes the mode task with the
 * place: in the plane's aisle (mask still 2) it switches to the fixed mode
 * sub_8C0890D8, so the mask alone does not say "follow".  When the follow
 * mode ends with the free camera turned, the offsets are dropped: where the
 * game's own eye and target carry on smoothly the eye eases from ours to the
 * game's over FC_BLEND vblanks; where the game cuts (the aisle's fixed
 * camera hangs by the ceiling), and for a first-person view or a movie, the
 * free camera cuts with it.
 *
 * On the snowmobile (mask 0x0A, at times 0x200A) the game runs its own camera
 * mode sub_8C08B174 (mode index 1) on the same camera object: eye +0x154,
 * target +0x160 (her on the snowmobile + ~145 up), its own collision sweep, and the
 * same view builder each frame (from 0x8C08B59A, or 0x8C08ADC8 after a run of
 * blocked sweeps), with r6 left over from its work, not 0.  The free camera
 * turns that eye the same way (fc_riding).  Getting on and off, the view
 * 0x8C4AE794 at +0xF4 is in use for a moment (not turned): the offsets drop.
 * The ride never reads our eye (a fixed 1e-4 rad turn leaves every frame of a
 * scripted ride identical), but what the moved view shows changes what the
 * game does with things on screen: the snow puffs near the camera
 * (sub_8C133FBC, within 1000 units of camera +0x40) draw D2's shared random
 * numbers (0x8C0765E0 + 0x10), and the guest's CPU time differs; the ride,
 * which reacts to those, drifts apart by rounding at first (findings d2.md).
 *
 * Input: right stick X yaw, Y pitch (cam3p_invert_x / _y, stick_camera_
 * sensitivity, the look dead zone and curve); RS held: Y nearer / farther;
 * R3 clicked: back to the game's camera; R3 held FC_TOGGLE_VB (0.5 s) with
 * the stick still: the free camera off (eases back) or on again, with a
 * message on screen.  Released, freecam_mode return eases the offsets back
 * to zero; hold keeps them until R3.  A state load clears them.
 * ILLBLEED_D2_CAM_LOG=1 logs the offsets and the eyes. */
#define D2_CAM_PTR     0x8C4AE568u
#define D2_VIEW_FN     0x8C086D20u
#define D2_FRAME_FN    0x8C010D12u
/* njWaitVSync (the main loop's vsync wait after each frame, 0x8C010EE4): its entry ends a
 * frame's work, its return starts the next (framepace.h, hostopt smooth_slowdowns) */
#define D2_WAIT_VSYNC  0x8C0A0F52u
#define CAM_POS        0x40u
#define CAM_DIR        0x4Cu
#define CAM_POS2       0xB8u
#define CAM_DIR2       0xC4u
#define CAM_EXT        0xF4u
#define CAM_EYE        0x154u
#define CAM_TGT        0x160u
#define FC_YAW_RATE    2.0f    /* radians a second at full tilt, x sensitivity */
#define FC_PITCH_MIN   -0.35f  /* the eye's elevation over the target, radians: low, the collision keeps it over the ground */
#define FC_PITCH_MAX   1.30f
#define FC_DIST_MAX    0.70f   /* log scale: x0.5 .. x2 */
#define CAM_TASK       0x13Cu        /* the camera's mode task (0x8C010902's 24-byte task; +4 its function) */
#define D2_CAM_FOLLOW  0x8C0886FCu   /* the follow camera mode (eye on a leash behind the player) */
#define FC_BLEND       18u           /* vblanks the eye eases to the game's when its follow mode ends */
#define FC_BLEND_JUMP  150.f         /* the target moved more in a frame: a cut, no ease */
#define FC_TOGGLE_VB   30u           /* R3 held this long (0.5 s), the stick still: the free camera off / on */
#define D2_CAM_RIDE    0x8C08B174u   /* the snowmobile's camera mode (index 1): eye +0x154 / target +0x160 as the follow's */
#define D2_CAM_RIDE_VIEW  0x8C08B59Au   /* its per-frame call of the view builder returns here ... */
#define D2_CAM_RIDE_VIEW2 0x8C08ADC8u   /* ... or here (sub_8C08AD14, after a run of blocked sweeps) */
#define D2_MODE_RIDE     0x08u         /* mode mask: riding the snowmobile (0x0A) */
#define D2_MODE_RIDE_X   0x2000u       /* mode mask: set in stretches of the ride */
#define D2_AREA_KIND     8u            /* *(*0x8C2D1244 + 8): the area's number (fc_open_area); 3 a room with fixed views */
static int fc_open_area(uint32_t kind);
static int fc_outdoors(sh4_ctx *c);
static int fc_narrow(sh4_ctx *c);
#define D2_PLAYER_POS    0x8C2D12C4u

static struct {
    float yaw, pitch, dist;     /* offsets: radians, radians, log scale */
    float sx, sy;               /* the stick at the last poll (after the dead zone) */
    int zoom;                   /* RS held while moving: the stick's Y zooms */
    int r3_prev, r3_moved;
    uint64_t r3_vb;             /* vblank R3 went down */
    int r3_toggled;             /* this hold toggled: its release does not centre */
    int off;                    /* turned off with R3 held (the player's, this session) */
    int active;                 /* our eye is in the camera */
    uint32_t cam;
    float eye[3], put[3];       /* the game's eye, ours */
    uint64_t put_vb;            /* vblank our eye was last in the camera */
    float tgt[3];               /* the target then */
    int blend;                  /* vblanks of the ease out left (0: none) */
    uint64_t blend_vb;          /* vblank the ease out started */
    float bfrom[3];             /* our last eye: the ease starts there */
    uint32_t mode_fn;           /* the camera mode last seen (log) */
    float ok_yaw, ok_pitch, ok_dist;   /* the last offsets whose eye was clear of the world */
    uint64_t turn_vb;           /* vblank the stick last turned the camera */
    float steer;                /* the player's own yaw turns (mouse, stick; a blocked turn taken back), radians, not yet
                                 * taken by modern movement (move_input); never the return's ease, a centre or a cut */
    float pull[3];              /* outdoors: the line's pull on the eye, eased (fc_pull_ease) */
    float soff[3];              /* our eye shown last, from the target (fc_out) */
    int off_ok, settle;         /* off is recent; the shown eye eases to the wanted one (after a block) */
    uint64_t off_vb, hold_vb;   /* vblank of off; the vblank a block began (0: none) */
    int pull_ok, pull_pend;     /* pull is the last frame's; the raw pull grew last frame too */
    int ride;                   /* the last view was the snowmobile's camera */
    float lift, lift_at;        /* outdoors: radians the eye is raised over a slope that blocks it (fc_view); its distance */
    uint64_t pull_vb;
    int log;
    uint64_t log_v;
} g_fc;

static int in_ram(sh4_ctx *c, uint32_t a) { (void)c; return a >= 0x8C000000u && a < 0x8D000000u - 0x200u; }

/* free roam: on foot (mask 2; the camera-request bit 0x04000000 is set from
 * a request until the mode table has run it, also for a request of the mode
 * already running: the mode itself says whether the camera changed), no
 * other camera, no movie */
static int fc_free_roam(sh4_ctx *c, uint32_t cam) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    if (!in_ram(c, st) || (sh4_read32(c, st) & ~D2_MODE_CAM_MOVE) != 2u) return 0;
    if (!in_ram(c, cam) || sh4_read32(c, cam + CAM_EXT) != 0) return 0;
    return !movie_running(holly_raise_count(0, 3));
}

/* the camera's mode: its mode task's function (0: none) */
static uint32_t fc_mode(sh4_ctx *c, uint32_t cam) {
    uint32_t t = in_ram(c, cam) ? sh4_read32(c, cam + CAM_TASK) : 0;
    return in_ram(c, t) ? sh4_read32(c, t + 4u) : 0;
}

/* the free camera may turn the eye: free roam and the game's follow camera */
static int fc_follow(sh4_ctx *c, uint32_t cam) { return fc_free_roam(c, cam) && fc_mode(c, cam) == D2_CAM_FOLLOW; }

/* on the snowmobile: the riding bit (0x08) with on foot outdoors (2), the
 * game's 0x2000 and a camera request (D2_MODE_CAM_MOVE) and nothing else (no
 * status screen, list, first person, pause), no other camera, no movie, the
 * camera's mode task the snowmobile's own (D2_CAM_RIDE) */
static int fc_riding(sh4_ctx *c, uint32_t cam) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    if (!in_ram(c, st)) return 0;
    uint32_t m = sh4_read32(c, st) & ~(D2_MODE_CAM_MOVE | D2_MODE_RIDE_X);
    if (m != (2u | D2_MODE_RIDE)) return 0;
    if (!in_ram(c, cam) || sh4_read32(c, cam + CAM_EXT) != 0) return 0;
    return fc_mode(c, cam) == D2_CAM_RIDE && !movie_running(holly_raise_count(0, 3));
}

static int fc_zero(void) { return g_fc.yaw == 0.f && g_fc.pitch == 0.f && g_fc.dist == 0.f; }

static void fc_drop(const char *why) {
    if (!fc_zero() && why) fprintf(stderr, "[d2] free camera back to the game's (%s)\n", why);
    g_fc.pull_ok = 0;
    g_fc.lift = g_fc.lift_at = 0.f;
    g_fc.yaw = g_fc.pitch = g_fc.dist = 0.f;
    g_fc.ok_yaw = g_fc.ok_pitch = g_fc.ok_dist = 0.f;
}

/* the game's eye back (and the builder's copies of ours), before its frame */
static void fc_restore(sh4_ctx *c) {
    if (!g_fc.active) return;
    g_fc.active = 0;
    uint32_t cam = g_fc.cam;
    if (rdf(c, cam + CAM_EYE) != g_fc.put[0] || rdf(c, cam + CAM_EYE + 4) != g_fc.put[1] ||
        rdf(c, cam + CAM_EYE + 8) != g_fc.put[2])
        return;   /* the game placed a new eye meanwhile */
    float d[3], n = 0.f;
    for (int i = 0; i < 3; i++) {
        d[i] = rdf(c, cam + CAM_TGT + 4u * i) - g_fc.eye[i];
        n += d[i] * d[i];
    }
    n = n > 0.f ? 1.f / sqrtf(n) : 0.f;
    for (int i = 0; i < 3; i++) {
        uint32_t o = 4u * i;
        wrf(c, cam + CAM_EYE + o, g_fc.eye[i]);
        if (rdf(c, cam + CAM_POS + o) == g_fc.put[i]) wrf(c, cam + CAM_POS + o, g_fc.eye[i]);
        if (rdf(c, cam + CAM_POS2 + o) == g_fc.put[i]) wrf(c, cam + CAM_POS2 + o, g_fc.eye[i]);
        wrf(c, cam + CAM_DIR + o, d[i] * n);
        wrf(c, cam + CAM_DIR2 + o, d[i] * n);
    }
}

/* ---- the free camera's collision: the game's own sweep ----
 * D2's camera mode sub_8C0886FC keeps its eye out of the world with the
 * collision sweep the player's movement uses too (sub_8C1A3F70): the query
 * set-up sub_8C0CAFD4(q, start, vector, radius) (q: start, vector, end,
 * radius, then results zeroed) and the sweep sub_8C0CEAFC(q, out, stop):
 * r0 != 0 on a hit and, with stop set, the sphere's position at the first
 * contact at q + 0x3C (the camera then puts its eye there; radius 30).
 *
 * The free camera makes two sweeps a frame: a sphere dropped at the eye's
 * x / z from the target's height lifts the eye onto the ground there, then a
 * sphere from the target (the player's head) to that eye brings it in to the
 * first contact: a slope behind her, a wall, a post.  So the eye stays a
 * sphere's radius over the ground, and walls come with the same query.
 *
 * The calls run the game's code on scratch space below the stack pointer with
 * the CPU state saved and put back (the guest clock and every register as
 * before; no interrupt or event runs during them), and everything they write
 * that is not rebuilt identically is put back: the word at 0x8C24CB00, the
 * game's shared work area (*0x8C2D0DC0, the sweep's lists) and the stack
 * under the game's.  Checked: a run that sweeps and drops the answer ends
 * with the same state hash as one that does not sweep. */
#define D2_SWEEP_SETUP   0x8C0CAFD4u
#define D2_SWEEP         0x8C0CEAFCu
#define D2_SWEEP_LAST    0x8C24CB00u   /* cleared by every sweep */
#define D2_SWEEP_WORK    0x8C2D0DC0u   /* -> the game's shared work area (0x8CF00000), the sweep's lists */
#define D2_SWEEP_WORK_LEN 0x4000u
#define D2_SWEEP_STACK_LEN 0x4000u  /* the stack under the game's, ours and the sweep's (0x600 deep seen) */
#define FC_RADIUS        30.f          /* the game camera's */
#define FC_MIN_CLEAR     90.f          /* the eye's least distance from the target (or a quarter of the game's): nearer is blocked */
#define FC_LIFT_STEP     0.1f          /* outdoors: radians a try the eye is raised over a slope that blocks it (fc_view) */
#define FC_LIFT_MAX      0.8f          /* ... at most */
#define FC_LIFT_DOWN     0.02f         /* ... and let down a frame (30 frames a second: 0.6 rad/s) */
#define FC_SLACK         10.f          /* outdoors: units a frame the eye may come in below the least distance (fc_view) */
#define FC_LIFT_JUMP     40.f          /* the eye's distance from her head changed more in a frame: eased (fc_out's settle) */
#define FC_REFINE        4             /* sweeps at most to settle a contact on the line */
#define FC_SHOWN_CLEAR   22.f          /* a narrow path: the eye shown at least this far from a wall (the drawn snow is a little off the collision's) */
#define FC_MARGIN        20.f          /* the log's check: the eye at least this over the ground */

static int fc_sweep_r(sh4_ctx *c, float radius, const float from[3], const float to[3], float hit[3]) {
    sh4_ctx save = *c;
    uint32_t last = sh4_read32(c, D2_SWEEP_LAST);
    static uint8_t work[D2_SWEEP_WORK_LEN];
    uint32_t wk = sh4_read32(c, D2_SWEEP_WORK);
    if (!in_ram(c, wk) || !in_ram(c, wk + D2_SWEEP_WORK_LEN - 1u)) return -1;
    memcpy(work, (uint8_t *)c->ram + (wk & 0x00FFFFFFu), sizeof work);
    static uint8_t stack[D2_SWEEP_STACK_LEN];
    uint32_t sb = c->r[15] - D2_SWEEP_STACK_LEN;
    if (!in_ram(c, sb) || !in_ram(c, c->r[15])) return -1;
    memcpy(stack, (uint8_t *)c->ram + (sb & 0x00FFFFFFu), sizeof stack);
    uint32_t sp = (c->r[15] - 0x400u) & ~15u;
    uint32_t out = sp, q = sp + 0x100u, vin = sp + 0x180u;
    for (int i = 0; i < 3; i++) {
        wrf(c, vin + 4u * i, from[i]);
        wrf(c, vin + 12u + 4u * i, to[i] - from[i]);
    }
    c->next_event = ~0ull;   /* no interrupt or event inside the call */
    c->r[15] = sp;
    c->r[4] = q;
    c->r[5] = vin;
    c->r[6] = vin + 12u;
    c->fr[4].f = radius;
    sh4_call(c, D2_SWEEP_SETUP);
    c->r[4] = q;
    c->r[5] = out;
    c->r[6] = 1;
    sh4_call(c, D2_SWEEP);
    int r = c->r[0] != 0;
    for (int i = 0; i < 3; i++) hit[i] = rdf(c, q + 0x3Cu + 4u * i);
    *c = save;
    sh4_write32(c, D2_SWEEP_LAST, last);
    memcpy((uint8_t *)c->ram + (wk & 0x00FFFFFFu), work, sizeof work);
    memcpy((uint8_t *)c->ram + (sb & 0x00FFFFFFu), stack, sizeof stack);
    return r;
}

static int fc_sweep(sh4_ctx *c, const float from[3], const float to[3], float hit[3]) {
    return fc_sweep_r(c, FC_RADIUS, from, to, hit);
}

/* Outdoors (fc_open_area) the line's pull on the eye (base: the eye over the
 * ground; p: brought in to the first contact) is eased: a pull that grows
 * is followed from its second frame on (FC_PULL_IN of the way a frame), one
 * that lets go eases out (FC_PULL_OUT).  The sweep can touch the edge of a
 * piece of wreckage for a single frame as the eye passes over it: taken at
 * once, the eye dropped ~260 units for one frame and came straight back (a
 * jerk; outside the crashed plane, eye high over the debris).  Rooms keep
 * the exact contact (the plane's seats are near). */
#define FC_PULL_IN   0.6f
#define FC_PULL_OUT  0.2f
#define FC_PULL_JUMP 60.f   /* a pull that grows by less in a frame is followed at once */
static void fc_pull_ease(sh4_ctx *c, const float t[3], const float base[3], float p[3]) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    int open = in_ram(c, st) && fc_open_area(sh4_read32(c, st + D2_AREA_KIND));
    uint64_t v = holly_raise_count(0, 3);
    float raw[3] = {p[0] - base[0], p[1] - base[1], p[2] - base[2]};
    if (!open || !g_fc.pull_ok || v - g_fc.pull_vb > 4) {
        memcpy(g_fc.pull, raw, sizeof raw);
        g_fc.pull_pend = 0;
    } else {
        float lr = sqrtf(raw[0] * raw[0] + raw[1] * raw[1] + raw[2] * raw[2]);
        float ls = sqrtf(g_fc.pull[0] * g_fc.pull[0] + g_fc.pull[1] * g_fc.pull[1] + g_fc.pull[2] * g_fc.pull[2]);
        float k;
        float step = sqrtf((raw[0] - g_fc.pull[0]) * (raw[0] - g_fc.pull[0]) + (raw[1] - g_fc.pull[1]) * (raw[1] - g_fc.pull[1]) +
                           (raw[2] - g_fc.pull[2]) * (raw[2] - g_fc.pull[2]));
        int narrow = fc_narrow(c);
        if (narrow && lr > ls + 1.f && (step < FC_PULL_JUMP || v - g_fc.turn_vb <= 4)) {
            k = step < FC_PULL_JUMP ? 1.f : FC_PULL_IN;   /* along a wall, or the player turns into one: held back, the eye was inside it */
            g_fc.pull_pend = 1;
        } else if (lr > ls + 1.f) {
            k = g_fc.pull_pend ? FC_PULL_IN : 0.f;
            g_fc.pull_pend = 1;
        } else {
            k = FC_PULL_OUT;
            g_fc.pull_pend = 0;
        }
        /* letting go, or the player turning: the old pull over the new
         * ground can be inside it; then more of the way, at most all of it
         * (the contact, clear) */
        int check = narrow && (!g_fc.pull_pend || v - g_fc.turn_vb <= 4);
        float was[3];
        memcpy(was, g_fc.pull, sizeof was);
        for (;; k = k < 0.5f ? 0.5f : 1.f) {
            float s[3], h[3];
            for (int i = 0; i < 3; i++) {
                g_fc.pull[i] = was[i] + (raw[i] - was[i]) * k;
                s[i] = base[i] + g_fc.pull[i];
            }
            if (!check || k >= 1.f || fc_sweep(c, t, s, h) <= 0) break;
            float m[3] = {h[0] - s[0], h[1] - s[1], h[2] - s[2]};
            if (m[0] * m[0] + m[1] * m[1] + m[2] * m[2] <= (FC_RADIUS - FC_SHOWN_CLEAR) * (FC_RADIUS - FC_SHOWN_CLEAR)) break;
        }
    }
    g_fc.pull_ok = 1;
    g_fc.pull_vb = v;
    for (int i = 0; i < 3; i++) p[i] = base[i] + g_fc.pull[i];
}

/* our eye into the camera (the game's own kept for fc_restore) */
static void fc_put(sh4_ctx *c, uint32_t cam, const float e[3], const float t[3], const float p[3]) {
    for (int i = 0; i < 3; i++) {
        g_fc.eye[i] = e[i];
        g_fc.put[i] = p[i];
        g_fc.tgt[i] = t[i];
        wrf(c, cam + CAM_EYE + 4u * i, p[i]);
    }
    g_fc.cam = cam;
    g_fc.active = 1;
    g_fc.put_vb = holly_raise_count(0, 3);
}

/* the game's camera left its follow mode: the eye eases from ours to the
 * game's new one (fc_view while g_fc.blend) */
static void fc_blend_view(sh4_ctx *c, uint32_t cam) {
    uint64_t v = holly_raise_count(0, 3);
    float s = (float)(v - g_fc.blend_vb) / (float)FC_BLEND;
    if (s >= 1.f) { g_fc.blend = 0; return; }
    s = s * s * (3.f - 2.f * s);
    float e[3], t[3], p[3];
    for (int i = 0; i < 3; i++) {
        e[i] = rdf(c, cam + CAM_EYE + 4u * i);
        t[i] = rdf(c, cam + CAM_TGT + 4u * i);
        p[i] = g_fc.bfrom[i] + (e[i] - g_fc.bfrom[i]) * s;
    }
    fc_put(c, cam, e, t, p);
}

/* A narrow path, the eye about to be shown (q, from her head): the easing (a block,
 * a pull) goes straight from one clear eye to the next and can pass through a
 * hill between them.  Where the sphere is in a wall up to its middle or
 * more (nearer than FC_SHOWN_CLEAR), the eye is moved off it.  A longer push
 * is something thin between her and the eye, which is clear beyond it. */
#define FC_SHOWN_MOST  90.f
static void fc_keep_clear(sh4_ctx *c, const float t[3], float q[3]) {
    if (!fc_narrow(c)) return;
    float s[3] = {t[0] + q[0], t[1] + q[1], t[2] + q[2]}, h[3];
    if (fc_sweep(c, t, s, h) <= 0) return;
    float m[3] = {h[0] - s[0], h[1] - s[1], h[2] - s[2]}, n = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    if (!(n > FC_RADIUS - FC_SHOWN_CLEAR) || n > FC_SHOWN_MOST) return;
    float k = (n - (FC_RADIUS - FC_SHOWN_CLEAR)) / n;
    for (int i = 0; i < 3; i++) q[i] += m[i] * k;
}

/* our eye out, every follow frame with the offsets set (p: where it should
 * be; NULL: blocked, no clear eye for the offsets this frame).  A block used
 * to show the game's own eye at once and ours again when it cleared: on the
 * Mountain Hut's slope the sweep from her head touched the ground at its very
 * start for two frames (report 094422, vblanks 306827 / 306829) and the eye
 * dropped ~190 units and came back, a hard cut.  Now a block holds the last
 * eye shown (from the target) for FC_HOLD vblanks, then eases to the game's;
 * after a block the shown eye eases to the wanted one (FC_SETTLE of the way a
 * frame) until within 2 units.  The game's eye is used straight away only
 * when none of ours was shown in the last frames. */
#define FC_HOLD    12u
#define FC_SETTLE  0.3f
static void fc_out(sh4_ctx *c, uint32_t cam, const float e[3], const float t[3], const float *p) {
    uint64_t v = holly_raise_count(0, 3);
    int recent = g_fc.off_ok && v - g_fc.off_vb <= 4;
    float want[3], q[3];
    if (!p) {
        g_fc.pull_ok = 0;
        if (!recent) { g_fc.off_ok = 0; g_fc.hold_vb = 0; return; }   /* the game's eye this frame */
        if (!g_fc.hold_vb) g_fc.hold_vb = v;
        g_fc.settle = 1;
        for (int i = 0; i < 3; i++) want[i] = v - g_fc.hold_vb < FC_HOLD ? g_fc.soff[i] : e[i] - t[i];
    } else {
        g_fc.hold_vb = 0;
        for (int i = 0; i < 3; i++) want[i] = p[i] - t[i];
    }
    if (g_fc.settle && recent) {
        float dmax = 0.f;
        for (int i = 0; i < 3; i++) {
            q[i] = g_fc.soff[i] + (want[i] - g_fc.soff[i]) * FC_SETTLE;
            if (fabsf(want[i] - q[i]) > dmax) dmax = fabsf(want[i] - q[i]);
        }
        if (p && dmax < 2.f) g_fc.settle = 0;
    } else {
        memcpy(q, want, sizeof q);
        if (p) g_fc.settle = 0;
    }
    if (g_fc.log >= 3 && (!p || g_fc.settle))
        fprintf(stderr, "[d2] fch %llu %s off (%.1f %.1f %.1f) want (%.1f %.1f %.1f)\n", (unsigned long long)v,
                p ? "settle" : v - g_fc.hold_vb < FC_HOLD ? "hold" : "to the game's", q[0], q[1], q[2], want[0], want[1],
                want[2]);
    fc_keep_clear(c, t, q);
    memcpy(g_fc.soff, q, sizeof q);
    g_fc.off_ok = 1;
    g_fc.off_vb = v;
    float o[3] = {t[0] + q[0], t[1] + q[1], t[2] + q[2]};
    if (g_fc.log && fc_outdoors(c)) {   /* the check on the eye shown: a thin ray from her head meets no wall before it */
        float g[3];
        int hit = fc_sweep_r(c, 2.f, t, o, g) > 0;
        float m = sqrtf((g[0] - o[0]) * (g[0] - o[0]) + (g[1] - o[1]) * (g[1] - o[1]) + (g[2] - o[2]) * (g[2] - o[2]));
        if (hit && m > 3.f)
            fprintf(stderr, "[d2] free camera v=%llu: the eye shown (%.0f %.0f %.0f) is behind a wall by %.0f\n",
                    (unsigned long long)v, o[0], o[1], o[2], m - 2.f);
    }
    fc_put(c, cam, e, t, o);
    if (g_fc.log >= 3)   /* every frame (the eye's path: tools, not tests) */
        fprintf(stderr, "[d2] fcf %llu e %.1f %.1f %.1f p %.1f %.1f %.1f t %.1f %.1f %.1f yaw %.3f pitch %.3f\n",
                (unsigned long long)v, e[0], e[1], e[2], o[0], o[1], o[2], t[0], t[1], t[2], g_fc.yaw, g_fc.pitch);
}

/* A narrow path (fc_narrow): the eye beside a wall its line grazes.  What the sweep hands back
 * is not the first contact: it is the far end of the sweep pushed off the wall
 * (at a right angle to it) until the sphere is clear.  Taken back on to the
 * line, as rooms do, that moves the eye by almost nothing where the line runs
 * nearly along the wall, and after FC_REFINE tries it was still behind it:
 * on disc 4's narrow path (area 0x1E, report 20261219-162202) 6 units inside the
 * mountain, the view from under the snow.  So the eye goes where the sphere
 * was pushed to, as the game's own camera does, and slides along the wall as
 * the view turns.  h: in the first sweep's answer, out the eye; 1 when a sweep
 * from her head to it finds it clear, 0 when it does not settle (a corner). */
#define FC_SLIDE_COS 0.5f   /* the eye at most 60 degrees off the line asked for; more is blocked (over her head) */
static int fc_slide(sh4_ctx *c, const float t[3], float h[3]) {
    float q[3];
    for (int k = 0; k < FC_REFINE; k++) {
        memcpy(q, h, sizeof q);
        if (fc_sweep(c, t, q, h) <= 0) return 0;
        if (fabsf(h[0] - q[0]) + fabsf(h[1] - q[1]) + fabsf(h[2] - q[2]) <= 2.f) return 1;
    }
    return 0;
}

/* the eye for the offsets (oy, op, od) from the game's (d = eye - target, r
 * its length), kept out of the world by the game's sweep: p the eye, base the
 * eye over the ground before the line's pull, want the eye asked for.
 * Returns 1 when blocked: the first contact on the line from her head is
 * nearer than clear; *at the eye's distance from her head (after the pull). */
static int fc_place(sh4_ctx *c, int slide, const float t[3], const float d[3], float r, float clear, float oy, float op, float od,
                    float p[3], float base[3], float want[3], int *lifted_out, int *pulled_out, float *at) {
    float yaw = atan2f(d[0], d[2]) + oy;
    float pitch = asinf(d[1] / r) + op;
    if (pitch < FC_PITCH_MIN) pitch = FC_PITCH_MIN;
    if (pitch > FC_PITCH_MAX) pitch = FC_PITCH_MAX;
    float rr = r * expf(od);
    p[0] = t[0] + rr * cosf(pitch) * sinf(yaw);
    p[1] = t[1] + rr * sinf(pitch);
    p[2] = t[2] + rr * cosf(pitch) * cosf(yaw);
    float h[3];
    memcpy(want, p, 3 * sizeof *p);
    /* 1: the ground at the eye's x / z: a sphere dropped from the target's
     * height (or the eye's, if higher) to just under the eye; the eye
     * goes up onto it, at the same x / z */
    float top[3] = {p[0], (p[1] > t[1] ? p[1] : t[1]) + 1.f, p[2]}, bot[3] = {p[0], p[1] - FC_RADIUS, p[2]};
    int lifted = fc_sweep(c, top, bot, h) > 0 && h[1] > p[1];
    if (lifted) p[1] = h[1];
    memcpy(base, p, 3 * sizeof *p);
    /* 2: the line from the target: a slope, a wall or a post in between
     * brings the eye in to where the sphere touches it.  The contact is
     * taken onto the line (from inside a cramped room the sweep can hand
     * back a point off it: in the plane one straight over her head, which
     * looked down on her from above) */
    int pulled = fc_sweep(c, t, p, h) > 0 && fabsf(h[0] - p[0]) + fabsf(h[1] - p[1]) + fabsf(h[2] - p[2]) > 1.f;
    int blocked = 0;
    *at = sqrtf((p[0] - t[0]) * (p[0] - t[0]) + (p[1] - t[1]) * (p[1] - t[1]) + (p[2] - t[2]) * (p[2] - t[2]));
    if (pulled && slide && fc_slide(c, t, h)) {
        /* a narrow path: along the wall (fc_slide) */
        float v2[3] = {p[0] - t[0], p[1] - t[1], p[2] - t[2]}, s[3] = {h[0] - t[0], h[1] - t[1], h[2] - t[2]};
        float l2 = sqrtf(v2[0] * v2[0] + v2[1] * v2[1] + v2[2] * v2[2]), n = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        blocked = !(n >= clear) || s[0] * v2[0] + s[1] * v2[1] + s[2] * v2[2] < FC_SLIDE_COS * n * l2;
        memcpy(p, h, 3 * sizeof *p);
        *at = n;
    } else if (pulled) {
        /* the contact can be a point the sphere slid on to (past the
         * first touch): sweep again to the point found until it holds */
        float v2[3] = {p[0] - t[0], p[1] - t[1], p[2] - t[2]};
        float l2 = v2[0] * v2[0] + v2[1] * v2[1] + v2[2] * v2[2];
        float s = 1.f;
        for (int k = 0; k < FC_REFINE && l2 > 0.f; k++) {
            float s2 = ((h[0] - t[0]) * v2[0] + (h[1] - t[1]) * v2[1] + (h[2] - t[2]) * v2[2]) / l2;
            if (s2 < 0.f) s2 = 0.f;
            if (s2 > s) s2 = s;
            int moved = (s - s2) * sqrtf(l2) > 2.f;
            s = s2;
            if (!moved && k > 0) break;
            float q[3] = {t[0] + s * v2[0], t[1] + s * v2[1], t[2] + s * v2[2]};
            if (s * sqrtf(l2) < clear || fc_sweep(c, t, q, h) <= 0) break;
        }
        blocked = !(s * sqrtf(l2) >= clear);
        for (int i = 0; i < 3; i++) p[i] = t[i] + s * v2[i];
        *at = s * sqrtf(l2);
    }
    *lifted_out = lifted;
    *pulled_out = pulled;
    return blocked;
}

/* the view builder's entry: our eye in */
static void fc_view(sh4_ctx *c) {
    fc_restore(c);
    uint32_t cam = sh4_read32(c, D2_CAM_PTR);
    uint32_t fn = fc_mode(c, cam);
    /* the snowmobile's camera calls the builder with r6 left over from its
     * own work (not 0): its two per-frame calls are known by their return */
    int ride = fc_riding(c, cam) && (c->pr == D2_CAM_RIDE_VIEW || c->pr == D2_CAM_RIDE_VIEW2);
    if (c->r[6] != 0 && !ride) return;   /* a mode's set-up view: the next frame's call decides */
    int roam = fc_free_roam(c, cam);
    if (g_fc.log && (fn != g_fc.mode_fn || (g_fc.log >= 2 && holly_raise_count(0, 3) % 30 == 0)))
        fprintf(stderr, "[d2] vblank %llu: camera mode %08X%s player (%.0f %.0f %.0f) eye (%.0f %.0f %.0f) target (%.0f %.0f %.0f)\n",
                (unsigned long long)holly_raise_count(0, 3), fn, fn == D2_CAM_FOLLOW ? " (follow)" : "",
                rdf(c, 0x8C2D12C4u), rdf(c, 0x8C2D12C8u), rdf(c, 0x8C2D12CCu), rdf(c, cam + CAM_EYE), rdf(c, cam + CAM_EYE + 4),
                rdf(c, cam + CAM_EYE + 8), rdf(c, cam + CAM_TGT), rdf(c, cam + CAM_TGT + 4), rdf(c, cam + CAM_TGT + 8));
    g_fc.mode_fn = fn;
    if (g_fc.log >= 3 && in_ram(c, cam))   /* every frame: the game's eye and target (the eye's path: tools, not tests) */
        fprintf(stderr, "[d2] fcg %llu e %.1f %.1f %.1f t %.1f %.1f %.1f m %08X pl %.1f %.1f %.1f\n",
                (unsigned long long)holly_raise_count(0, 3), rdf(c, cam + CAM_EYE), rdf(c, cam + CAM_EYE + 4),
                rdf(c, cam + CAM_EYE + 8), rdf(c, cam + CAM_TGT), rdf(c, cam + CAM_TGT + 4), rdf(c, cam + CAM_TGT + 8), fn,
                rdf(c, D2_PLAYER_POS), rdf(c, D2_PLAYER_POS + 4), rdf(c, D2_PLAYER_POS + 8));
    if (!g_hostopt.freecam) { fc_drop(NULL); g_fc.blend = 0; return; }
    if (ride != g_fc.ride) {   /* on or off the snowmobile: the game's camera changes too; ours starts again behind */
        if (!fc_zero() && (ride || (roam && fn == D2_CAM_FOLLOW)))
            fprintf(stderr, "[d2] vblank %llu: free camera back to the game's (%s the snowmobile)\n",
                    (unsigned long long)holly_raise_count(0, 3), ride ? "on" : "off");
        if (ride || (roam && fn == D2_CAM_FOLLOW)) fc_drop(NULL);
        g_fc.ride = ride;
    }
    if (!ride && (!roam || fn != D2_CAM_FOLLOW)) {
        if (!fc_zero()) {
            /* ease out only where the game's own camera moves on smoothly:
             * free roam (no first person, no movie), our eye in the last frame
             * or two, the game's eye and target where they were.  Where the
             * game cuts (the plane's aisle: its fixed camera hangs far off by
             * the ceiling) we cut with it: an ease would fly through the seats */
            float jump = 0.f, cut = 0.f;
            for (int i = 0; i < 3; i++) {
                jump += fabsf(rdf(c, cam + CAM_TGT + 4u * i) - g_fc.tgt[i]);
                cut += fabsf(rdf(c, cam + CAM_EYE + 4u * i) - g_fc.eye[i]);
            }
            int ease = roam && holly_raise_count(0, 3) - g_fc.put_vb <= 4 && jump < FC_BLEND_JUMP && cut < FC_BLEND_JUMP;
            if (ease) {
                memcpy(g_fc.bfrom, g_fc.put, sizeof g_fc.bfrom);
                g_fc.blend = 1;
                g_fc.blend_vb = holly_raise_count(0, 3);
                fprintf(stderr, "[d2] vblank %llu: free camera eases back to the game's (camera mode %08X)\n",
                        (unsigned long long)holly_raise_count(0, 3), fn);
                fc_drop(NULL);
            } else {
                uint32_t st = sh4_read32(c, D2_STATE_PTR);
                if (roam)
                    fprintf(stderr, "[d2] vblank %llu: free camera back to the game's (it cut to camera mode %08X)\n",
                            (unsigned long long)holly_raise_count(0, 3), fn);
                else
                    fprintf(stderr, "[d2] vblank %llu: free camera back to the game's (not free roam: mask 0x%X, other camera "
                            "0x%X, camera mode %08X%s)\n",
                            (unsigned long long)holly_raise_count(0, 3), in_ram(c, st) ? sh4_read32(c, st) : ~0u,
                            in_ram(c, cam) ? sh4_read32(c, cam + CAM_EXT) : 0u, fn,
                            movie_running(holly_raise_count(0, 3)) ? ", a movie" : "");
                fc_drop(NULL);
            }
        }
        if (g_fc.blend && roam) fc_blend_view(c, cam);
        else g_fc.blend = 0;
        return;
    }
    g_fc.blend = 0;
    if (fc_zero()) return;
    float e[3], t[3], d[3];
    for (int i = 0; i < 3; i++) {
        e[i] = rdf(c, cam + CAM_EYE + 4u * i);
        t[i] = rdf(c, cam + CAM_TGT + 4u * i);
        d[i] = e[i] - t[i];
    }
    float r = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(r > 1.f) || !(r < 1e5f)) return;
    /* the nearest the eye may come to her head: nearer, the turn that took it
     * there is blocked (a wall, a seat) and the last clear offsets are used.
     *
     * Outdoors (fc_open_area) a blocked eye is first raised over the slope
     * (FC_LIFT_STEP at a time, FC_LIFT_MAX at most, let down FC_LIFT_DOWN a
     * frame once clear), and may come in below the least distance by
     * FC_SLACK a frame (to half of it) where the contact creeps in as the line
     * grazes an edge; only where neither clears the line does the turn stop,
     * as in rooms (a wall: the contact drops at once).  Until 0.6.0 it
     * stopped at once: on disc 3's cliff
     * top above the stone bridge, a hill and the slope close round her, the
     * line from her head grazed the slope's edge, just over the least
     * distance at the eye's angle and well under it a hair either way (62 at
     * yaw 1.30, >= 94 at 1.33, 37 at 1.49), so every frame's turn, left or
     * right, was taken back and the view stood still with the stick held
     * over (reports 200340 / 200853: 22 game frames at vblanks 555592-555638,
     * 16 at 553382-553414), until her own eye moved enough to block the last
     * clear offsets too and ours eased ~50-90 degrees to the game's within a
     * few frames (the "swing free").  A smaller least distance (60, 40) left
     * the same notch nearer in; the eye at the contact however near (as the
     * game's own camera does) came to within 20 units of her head with the
     * hill's slope at her shoulder */
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    int open = in_ram(c, st) && fc_open_area(sh4_read32(c, st + D2_AREA_KIND));
    float clear = 0.25f * r > FC_MIN_CLEAR ? 0.25f * r : FC_MIN_CLEAR;
    float p[3], base[3], want[3];
    /* the offsets this frame: the player's, or the last clear ones when
     * those are blocked; only a turn of the stick that runs into the wall is
     * taken back for good (she walking up to a wall keeps the player's angle) */
    float oy = g_fc.yaw, op = g_fc.pitch, od = g_fc.dist;
    int turning = holly_raise_count(0, 3) - g_fc.turn_vb <= 4;
    float lift = 0.f, eye_at, least = clear;   /* least: the distance the eye shown was held to (the log's check) */
    for (int attempt = 0;; attempt++) {
        int lifted, pulled;
        int blocked;
        if (!open) {
            blocked = fc_place(c, 0, t, d, r, clear, oy, op, od, p, base, want, &lifted, &pulled, &eye_at);
        } else {
            /* outdoors: the last frame's lift let down a little, else raised a
             * step at a time until the line is clear (FC_LIFT_*, the pitch
             * limit); none clear: blocked, as in rooms */
            float l0 = g_fc.lift > FC_LIFT_DOWN ? g_fc.lift - FC_LIFT_DOWN : 0.f;
            /* the lift counts from the angle shown: pushed down past the pitch
             * floor, the whole of it went on getting back up to the floor */
            int narrow = fc_narrow(c);
            float pl = FC_PITCH_MIN - asinf(d[1] / r);
            if (!narrow || pl < op) pl = op;
            float pmax = FC_PITCH_MAX - asinf(d[1] / r) - pl;   /* the lift that reaches the pitch limit */
            /* the eye may come in on the last frame's distance by FC_SLACK a
             * frame below the least (not under half of it): a line grazing a
             * slope's edge moves its contact a little with each step of the
             * turn, and a fixed least distance made a notch the eye could not
             * leave either way (above) */
            float need = clear;
            if (g_fc.off_ok && holly_raise_count(0, 3) - g_fc.off_vb <= 4 && g_fc.lift_at > 0.f && g_fc.lift_at - FC_SLACK < need)
                need = g_fc.lift_at - FC_SLACK > 0.5f * clear ? g_fc.lift_at - FC_SLACK : 0.5f * clear;
            /* the tries: the lift let down, the last frame's, then up a step at a time to the most */
            float tries[16];   /* FC_LIFT_MAX / FC_LIFT_STEP + 3 at most */
            int n = 0;
            tries[n++] = l0;
            if (g_fc.lift != l0) tries[n++] = g_fc.lift;
            for (float l = l0 + FC_LIFT_STEP; l < FC_LIFT_MAX - 1e-4f; l += FC_LIFT_STEP) tries[n++] = l;
            tries[n++] = FC_LIFT_MAX;
            blocked = 1;
            for (int i = 0; i < n && blocked; i++) {
                if (i > 0 && tries[i] > pmax + FC_LIFT_STEP) break;   /* past the pitch limit: the same eye */
                blocked = fc_place(c, narrow, t, d, r, need, oy, pl + tries[i], od, p, base, want, &lifted, &pulled, &eye_at);
                if (!blocked) lift = tries[i];
            }
            least = need;
            if (g_fc.log >= 3 && (lift > 0.f || blocked))
                fprintf(stderr, "[d2] fcl %llu lift %.2f eye at %.1f (least %.0f)%s\n", (unsigned long long)holly_raise_count(0, 3),
                        lift, eye_at, need, blocked ? " blocked" : "");
            if (!blocked) {
                /* the lift changed by more than a step and a half in a frame
                 * (a post or a ridge across the line at once: 0.6 rad, ~300
                 * units, in report 200340 at vblank 550493), or the eye out
                 * from her head by more than FC_LIFT_JUMP: the shown eye eases
                 * there (fc_out's settle), as after a block.  In to a contact
                 * at the same lift is taken at once */
                if (fabsf(lift - g_fc.lift) > 1.5f * FC_LIFT_STEP || eye_at - g_fc.lift_at > FC_LIFT_JUMP) g_fc.settle = 1;
                g_fc.lift = lift;
                g_fc.lift_at = eye_at;
            }
        }
        if (g_fc.log && (lifted || pulled) && holly_raise_count(0, 3) >= g_fc.log_v + 15)
            fprintf(stderr, "[d2] free camera v=%llu collision:%s%s%s eye (%.0f %.0f %.0f) -> (%.0f %.0f %.0f)\n",
                    (unsigned long long)holly_raise_count(0, 3), lifted ? " ground" : "", pulled ? " line" : "",
                    blocked ? " blocked" : "", want[0], want[1], want[2], p[0], p[1], p[2]);
        if (!blocked) {
            g_fc.ok_yaw = oy;
            g_fc.ok_pitch = op;
            g_fc.ok_dist = od;
            break;
        }
        /* blocked: the last clear offsets (a turn stops at the wall); if those
         * are blocked too (she walked up to it), the game's eye this frame */
        if (g_fc.log >= 3)
            fprintf(stderr, "[d2] fcb %llu attempt %d blocked: eye (%.1f %.1f %.1f) -> (%.1f %.1f %.1f)%s clear %.0f r %.0f\n",
                    (unsigned long long)holly_raise_count(0, 3), attempt, want[0], want[1], want[2], p[0], p[1], p[2],
                    lifted ? " lifted" : "", clear, r);
        if (attempt > 0 || (oy == g_fc.ok_yaw && op == g_fc.ok_pitch && od == g_fc.ok_dist)) { fc_out(c, cam, e, t, NULL); return; }
        oy = g_fc.ok_yaw;
        op = g_fc.ok_pitch;
        od = g_fc.ok_dist;
        if (turning) {
            g_fc.steer += oy - g_fc.yaw;   /* the turn taken back steers nothing */
            g_fc.yaw = oy;
            g_fc.pitch = op;
            g_fc.dist = od;
        }
        if (oy == 0.f && op == 0.f && od == 0.f) { fc_out(c, cam, e, t, NULL); return; }
    }
    fc_pull_ease(c, t, base, p);
    if (g_fc.log) {   /* the check: the ground straight below the eye (a sphere dropped from well above it) */
        float hi[3] = {p[0], p[1] + 2000.f, p[2]}, lo[3] = {p[0], p[1] - 4000.f, p[2]}, g[3];
        if (fc_sweep(c, hi, lo, g) > 0 && p[1] < g[1] - FC_RADIUS + FC_MARGIN)
            fprintf(stderr, "[d2] free camera v=%llu: the eye (%.0f %.0f %.0f) is under the ground + %.0f (ground %.0f)\n",
                    (unsigned long long)holly_raise_count(0, 3), p[0], p[1], p[2], FC_MARGIN, g[1] - FC_RADIUS);
        /* and the eye too near her, or past the first contact on the line
         * from her head (inside a wall or a seat) */
        float v2[3] = {p[0] - t[0], p[1] - t[1], p[2] - t[2]};
        float l2 = v2[0] * v2[0] + v2[1] * v2[1] + v2[2] * v2[2], n = sqrtf(l2), at = n;
        if (fc_sweep(c, t, p, g) > 0 && l2 > 0.f)
            at = ((g[0] - t[0]) * v2[0] + (g[1] - t[1]) * v2[1] + (g[2] - t[2]) * v2[2]) / n;
        if (!(n >= least - 1.f) || at < n - FC_RADIUS)
            fprintf(stderr, "[d2] free camera v=%llu: the eye (%.0f %.0f %.0f) is not clear of the world (%.0f from her, "
                    "least %.0f; the first contact at %.0f)\n",
                    (unsigned long long)holly_raise_count(0, 3), p[0], p[1], p[2], n, least, at);
    }
    fc_out(c, cam, e, t, p);
    uint64_t v = holly_raise_count(0, 3);
    if (g_fc.log && v >= g_fc.log_v + 15) {
        g_fc.log_v = v;
        fprintf(stderr, "[d2] free camera v=%llu yaw %.2f pitch %.2f dist %.2f eye (%.0f %.0f %.0f) -> (%.0f %.0f %.0f) target (%.0f %.0f %.0f)\n",
                (unsigned long long)v, g_fc.yaw, g_fc.pitch, g_fc.dist, e[0], e[1], e[2], p[0], p[1], p[2], t[0], t[1], t[2]);
    }
}

/* ILLBLEED_D2_CAM_LOG=3: while riding, at the start of each frame (the game's
 * own eye back): the snowmobile's place, heading and the mask, as the game's
 * logic sees them (tests compare runs with and without the stick) */
static void fc_ride_trace(sh4_ctx *c) {
    if (g_fc.log < 3) return;
    uint32_t st = sh4_read32(c, D2_STATE_PTR), cam = sh4_read32(c, D2_CAM_PTR);
    uint32_t m = in_ram(c, st) ? sh4_read32(c, st) : 0u;
    if (!(m & D2_MODE_RIDE)) return;
    fprintf(stderr, "[d2] fcr %llu mask %X pos %.3f %.3f %.3f heading %08X eye %.3f %.3f %.3f mode %08X\n",
            (unsigned long long)holly_raise_count(0, 3), m, rdf(c, D2_PLAYER_POS), rdf(c, D2_PLAYER_POS + 4),
            rdf(c, D2_PLAYER_POS + 8), sh4_read32(c, D2_PLAYER_POS + 0x10u), in_ram(c, cam) ? rdf(c, cam + CAM_EYE) : 0.f,
            in_ram(c, cam) ? rdf(c, cam + CAM_EYE + 4) : 0.f, in_ram(c, cam) ? rdf(c, cam + CAM_EYE + 8) : 0.f, fc_mode(c, cam));
}

/* ---- the outdoor camera (hostopt outdoor_camera): follow, not the area's set views ----
 * D2's camera changes mode on request: sub_8C0873E8(index, argument) (at
 * once) or sub_8C087418 (eased) put the request at camera +0x130 (1: at
 * once), +0x134 (the index), +0x138 (the argument) and OR 0x04000000 into
 * the mode mask; the camera's frame sub_8C087258 hands it to the mode table
 * sub_8C0874B4(index, argument), which records the index at +0x128 (the last
 * at +0x120), deletes the old mode task and creates the new one, and clears
 * the mask bit.  Indexes (the mode the table's set-up creates): 2 follow
 * (0x8C08862C -> 0x8C0886FC), 3 back to follow (records 2), 4 a fixed view
 * (0x8C089018), 5 0x8C08925A, 6 a set view reached by a move (0x8C089782,
 * then 0x8C08989A), 7 0x8C089BC0, 8 0x8C08A77C; 0, 1, 9, 10, 11 the event
 * cameras (10 and 11 from the fight / scene code, 0x8C0D3D10 / 0x8C0D3D46).
 *
 * The area's cameras are zones: the floor under the player carries a zone id
 * (its polygon's attribute, below 100), and on foot the player's code calls
 * sub_8C0D3B6E(id) (from 0x8C0D3CAC / 0x8C0D3CD4) as she steps onto
 * another floor: id <= 1 leaves the zone (follow, index 2, unless the area
 * kind *(*0x8C2D1244 + 8) is 3: a room keeps its view), else the zone record
 * with that id (camera +0x1F0 count, +0x1F4 the records, 20 bytes: id, mode
 * index, at-once flag, argument, leave flag) is requested by sub_8C0D3AC0 and
 * becomes camera +0x1EC.  Round the crashed plane they are index 6 (a move to
 * a set view high over the snow).
 *
 * With the option on, the right-stick camera on, on foot (mask 2) in the open
 * (fc_open_area; the plane's inside and the cabin are 3) and no other camera
 * in use, a zone whose camera is a set or fixed view (4..8) is entered as
 * "no zone" (id 1): the follow camera stays (or comes back, if a zone camera
 * is up), with our free camera and ground collision.  Events and scenes ask
 * the mode table directly and are never changed; rooms keep their views.
 * ILLBLEED_D2_CAM_LOG=1 logs the zones and the mode changes. */
#define D2_CAM_MODE_SET  0x8C0874B4u   /* the mode table (index r4, argument r5): entry */
#define D2_CAM_ZONE      0x8C0D3B6Eu   /* the camera zone change (zone id r4): entry */
#define CAM_MODE_IDX     0x128u
#define CAM_ZONE         0x1ECu        /* the zone record in force (0: none) */
#define CAM_ZONES_N      0x1F0u
#define CAM_ZONES        0x1F4u

static int fc_zone_set_view(uint32_t idx) { return idx >= 4u && idx <= 8u; }

/* The area word *(*0x8C2D1244 + 8) is the area's number, set by each disc's
 * event table as the player moves between areas (disc 1 / 2 0x8C0B0A18: 0,
 * 2..8, 10, 0x26; disc 3 0x8C0B1EF8: 0x13..0x19; disc 4 0x8C0B2E40: 0x21,
 * 0x24; 0x8C0B35C8: 0x25); the zone code itself only keeps a room's view for
 * 3.  The open snow fields, where the follow camera replaces the set views:
 * 0 (discs 1 and 2, round the crashed plane and the Mountain Hut) and 0x13
 * (disc 3: reports 210520, 210705 and 211858, zones 10 (mode 8), 12 and 13
 * (mode 6) cut away from the follow camera there in 0.5.7) and 0x1E (disc 4,
 * the mountain path: reports 20261219-124042 and -162202). */
static int fc_open_area(uint32_t kind) { return kind == 0u || kind == 0x13u || kind == 0x1Eu; }

/* disc 4's mountain path: the wall close beside her all the way, where the
 * line from her head runs along it.  There the eye slides along the wall
 * (fc_slide) and every eased eye is checked.  The wide fields (0, 0x13) keep
 * the contact on the line: on disc 3's cliff top (d2_free_camera_cliff) the
 * slide held the view still for 10 frames of a turn. */
static int fc_narrow(sh4_ctx *c) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    return in_ram(c, st) && sh4_read32(c, st + D2_AREA_KIND) == 0x1Eu;
}
static int fc_outdoors(sh4_ctx *c) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    return in_ram(c, st) && fc_open_area(sh4_read32(c, st + D2_AREA_KIND));
}

static uint32_t fc_zone_record(sh4_ctx *c, uint32_t cam, uint32_t id) {
    int32_t n = (int32_t)sh4_read32(c, cam + CAM_ZONES_N);
    uint32_t r = sh4_read32(c, cam + CAM_ZONES);
    if (n <= 0 || n > 1024 || !in_ram(c, r) || !in_ram(c, r + 20u * (uint32_t)n)) return 0;
    for (int32_t i = 0; i < n; i++, r += 20u)
        if (sh4_read32(c, r) == id) return r;
    return 0;
}

static void fc_zone(sh4_ctx *c) {
    uint32_t id = c->r[4], cam = sh4_read32(c, D2_CAM_PTR), st = sh4_read32(c, D2_STATE_PTR);
    if (!in_ram(c, cam) || !in_ram(c, st)) return;
    uint32_t mask = sh4_read32(c, st), kind = sh4_read32(c, st + D2_AREA_KIND);
    uint32_t rec = id > 1u ? fc_zone_record(c, cam, id) : 0u, idx = rec ? sh4_read32(c, rec + 4u) : ~0u;
    int open = (mask & ~D2_MODE_CAM_MOVE) == 2u && fc_open_area(kind) && sh4_read32(c, cam + CAM_EXT) == 0 &&
               !movie_running(holly_raise_count(0, 3));
    int follow = g_hostopt.outdoor_camera && g_hostopt.freecam && !g_fc.off && open && rec && fc_zone_set_view(idx);
    static uint32_t last = ~0u;
    if (g_fc.log && id != last)
        fprintf(stderr, "[d2] vblank %llu: camera zone %u (mode %d, argument 0x%X; in force 0x%X) area kind %u, mask 0x%X, "
                "player (%.0f %.0f %.0f)%s\n",
                (unsigned long long)holly_raise_count(0, 3), id, rec ? (int)idx : -1, rec ? sh4_read32(c, rec + 12u) : 0u,
                sh4_read32(c, cam + CAM_ZONE), kind, mask, rdf(c, D2_PLAYER_POS), rdf(c, D2_PLAYER_POS + 4),
                rdf(c, D2_PLAYER_POS + 8), follow ? ": the follow camera stays (outdoor camera)" : "");
    last = id;
    if (follow) c->r[4] = 1;   /* "no zone": the follow camera (leaves a zone camera in force) */
}

/* the mode table's entry (log) */
static void fc_mode_change(sh4_ctx *c) {
    if (!g_fc.log) return;
    uint32_t cam = sh4_read32(c, D2_CAM_PTR), st = sh4_read32(c, D2_STATE_PTR);
    fprintf(stderr, "[d2] vblank %llu: camera mode change %u (argument 0x%X) from 0x%08X; was %u, mode fn %08X, mask 0x%X, "
            "area kind %u, player (%.0f %.0f %.0f)\n",
            (unsigned long long)holly_raise_count(0, 3), c->r[4], c->r[5], c->pr,
            in_ram(c, cam) ? sh4_read32(c, cam + CAM_MODE_IDX) : 0u, fc_mode(c, cam),
            in_ram(c, st) ? sh4_read32(c, st) : ~0u, in_ram(c, st) ? sh4_read32(c, st + D2_AREA_KIND) : ~0u,
            rdf(c, D2_PLAYER_POS), rdf(c, D2_PLAYER_POS + 4), rdf(c, D2_PLAYER_POS + 8));
}

/* every poll: the stick into the offsets */
static void fc_input(sh4_ctx *c) {
    if (!g_hostopt.freecam || !c || !c->ram) return;
    float sx, sy;
    int r3;
    float mag = d2_rstick(&sx, &sy, &r3);
    if (g_hostopt.cam3p_invert_x) sx = -sx;
    if (g_hostopt.cam3p_invert_y) sy = -sy;
    uint64_t v = holly_raise_count(0, 3);
    uint32_t cam = sh4_read32(c, D2_CAM_PTR);
    int ride = fc_riding(c, cam);
    int roam = fc_free_roam(c, cam) || ride;
    if (r3 && !g_fc.r3_prev) {
        g_fc.r3_vb = v;
        g_fc.r3_toggled = 0;
    }
    if (r3 && mag > 0.f) g_fc.r3_moved = 1;
    /* R3 held still for half a second (free roam, not in a first-person
     * view, whose R3 centres the look): the free camera off or on */
    if (r3 && !g_fc.r3_moved && !g_fc.r3_toggled && roam && v - g_fc.r3_vb >= FC_TOGGLE_VB) {
        g_fc.r3_toggled = 1;
        g_fc.off = !g_fc.off;
        overlay_message(g_fc.off ? "Right-stick camera off (hold R3 to turn it back on)"
                                 : "Right-stick camera on (hold R3 to turn it off)");
        fprintf(stderr, "[d2] vblank %llu: free camera %s (R3 held)\n", (unsigned long long)v, g_fc.off ? "off" : "on");
    }
    if (!r3 && g_fc.r3_prev && !g_fc.r3_moved && !g_fc.r3_toggled && !fc_zero()) {
        fc_drop(NULL);
        fprintf(stderr, "[d2] vblank %llu: free camera centred (R3)\n", (unsigned long long)v);
    }
    if (!r3) {
        g_fc.r3_moved = 0;
        g_fc.r3_toggled = 0;
    }
    g_fc.r3_prev = r3;
    uint32_t fn = fc_mode(c, cam);
    int turn = ride || (roam && fn == D2_CAM_FOLLOW);
    if (!turn || g_fc.off) {
        /* the log (tests): the stick moved where the free camera does not turn */
        static uint32_t said = ~0u;
        uint32_t why = !roam ? 0u : g_fc.off ? 1u : fn;
        if (mag > 0.f && g_fc.log && why != said && roam)
            fprintf(stderr, "[d2] vblank %llu: free camera: the stick is not used (%s %08X)\n", (unsigned long long)v,
                    g_fc.off ? "turned off; camera mode" : "the game's camera mode", fn);
        if (mag > 0.f) said = why;
    }
    if (!turn) return;
    {   /* tests: ILLBLEED_D2_RIDE_CAM_YAW=<radians>, a fixed yaw offset while riding (no stick read) */
        static const char *e;
        static int init;
        if (!init) { init = 1; e = getenv("ILLBLEED_D2_RIDE_CAM_YAW"); }
        if (e && *e && ride) { g_fc.yaw = (float)atof(e); return; }
    }
    if (g_fc.off) {   /* turned off: ease back behind the player, then the game's camera */
        if (!fc_zero()) {
            g_fc.yaw *= 0.85f;
            g_fc.pitch *= 0.85f;
            g_fc.dist *= 0.85f;
            if (fabsf(g_fc.yaw) < 0.002f && fabsf(g_fc.pitch) < 0.002f && fabsf(g_fc.dist) < 0.002f) fc_drop(NULL);
        }
        return;
    }
    const float k = FC_YAW_RATE / 60.f * (float)g_hostopt.stick_cam_sens / 100.f;
    /* the mouse (captured): an angle per count (mouse_sensitivity), as STILLBLEED's camera */
    float mdx = 0.f, mdy = 0.f, mr = 0.f, mu = 0.f;
    kbm_mouse_delta(&mdx, &mdy);
    if (mdx != 0.f || mdy != 0.f) kbm_mouse_angles(mdx, mdy, g_hostopt.mouse_sens, g_hostopt.mouse_invert_y, &mr, &mu);
    if (mr != 0.f || mu != 0.f) {
        g_fc.turn_vb = holly_raise_count(0, 3);
        static uint64_t said_vb;
        if (g_fc.log && g_fc.turn_vb > said_vb + 30)
            fprintf(stderr, "[d2] vblank %llu: free camera: the mouse turns it (%.4f, %.4f rad)\n", (unsigned long long)g_fc.turn_vb, mr, mu);
        said_vb = g_fc.turn_vb;
        g_fc.yaw -= mr;   /* right: the view turns right */
        g_fc.steer -= mr;
        if (g_fc.yaw > 3.14159265f) g_fc.yaw -= 6.28318531f;
        if (g_fc.yaw < -3.14159265f) g_fc.yaw += 6.28318531f;
        g_fc.pitch -= mu;  /* up: the view looks up */
        if (g_fc.pitch > 1.2f) g_fc.pitch = 1.2f;
        if (g_fc.pitch < -1.2f) g_fc.pitch = -1.2f;
    }
    if (mag > 0.f) {
        g_fc.turn_vb = holly_raise_count(0, 3);
        if (r3) {
            g_fc.dist -= sy * k;   /* up: nearer */
            if (g_fc.dist > FC_DIST_MAX) g_fc.dist = FC_DIST_MAX;
            if (g_fc.dist < -FC_DIST_MAX) g_fc.dist = -FC_DIST_MAX;
        } else {
            g_fc.yaw -= sx * k;   /* right: the camera swings round to the left of the player, the view turns right */
            g_fc.steer -= sx * k;
            if (g_fc.yaw > 3.14159265f) g_fc.yaw -= 6.28318531f;
            if (g_fc.yaw < -3.14159265f) g_fc.yaw += 6.28318531f;
            g_fc.pitch -= sy * k;  /* up: the eye goes down, the view looks up */
            if (g_fc.pitch > 1.2f) g_fc.pitch = 1.2f;
            if (g_fc.pitch < -1.2f) g_fc.pitch = -1.2f;
        }
        if (g_fc.log >= 3)   /* every turning poll: the stick and the offsets asked for (tools, not tests) */
            fprintf(stderr, "[d2] fci %llu stick %.3f %.3f%s yaw %.3f pitch %.3f dist %.3f\n", (unsigned long long)v, sx, sy,
                    r3 ? " R3" : "", g_fc.yaw, g_fc.pitch, g_fc.dist);
    } else if (mr == 0.f && mu == 0.f && g_hostopt.freecam_mode == FREECAM_RETURN && !fc_zero()) {
        g_fc.yaw *= 0.92f;
        g_fc.pitch *= 0.92f;
        g_fc.dist *= 0.92f;
        if (fabsf(g_fc.yaw) < 0.002f && fabsf(g_fc.pitch) < 0.002f && fabsf(g_fc.dist) < 0.002f) fc_drop(NULL);
    }
}

/* ---- The MAP from the quick item list (hostopt map_item_opens_map;
 * findings skill d2.md "The quick item list and the status screen").
 * L opens the quick item list (item context Q = 0x8C3C80C0: Q+4 its state,
 * 2 while the list is up; the selected item at Q+0x34; the mode mask gains
 * 0x100).  A there uses the item (sub_8C04AF80); items whose property word
 * (0x8C070AC0 + 0x14 * id) has bit 2, MAP A among them, only buzz.  Start
 * does nothing while the list is up (the field's Start checks refuse mode
 * 0x100); B closes it.  Start opens the status screen through sub_8C01B29A
 * (context S = 0x8C3C70BC: *S 1 while it is open, S+0x70 the shelf cursor,
 * 0 = MAP at the top, S+0x74 the open page, 0xFF on the shelves, 0x40 the
 * map, once the screen has opened: while it opens the page word counts up
 * through other values, 0x40 among them, to 0xFF); A on the MAP shelf shows
 * the map.
 *
 * With the option on, A on the MAP in the list is kept from the game and the
 * player's own presses are played for it, each waiting on the game's state:
 * B (the list closes), Start (the status screen opens, as the field's Start
 * does), Up until the cursor is on the MAP shelf, A (the map).  The game
 * runs its own routines, sounds and checks for each, so nothing is drawn or
 * written by us; a step the game does not take within its time stops the
 * sequence and gives the pad back.  The pad is the player's again once the
 * map is up (B closes it, B again returns to play). */
#define D2_Q            0x8C3C80C0u
#define D2_Q_STATE      (D2_Q + 0x04u)   /* 2: the quick item list is up */
#define D2_Q_ITEM       (D2_Q + 0x34u)   /* the selected item (0x8C3C80F4) */
#define D2_Q_AUTO       0x8C3C80BCu      /* 1: the list is driven by the game, not the pad */
#define D2_ITEM_MAP_A   0x17u
#define D2_S            0x8C3C70BCu      /* the status screen: 1 while open */
#define D2_S_CURSOR     (D2_S + 0x70u)   /* the shelf cursor: 0 MAP, 1 inventory, 2 weapons, ... */
#define D2_S_PAGE       (D2_S + 0x74u)   /* 0xFF the shelves, 0x40 the map (once opened) */
#define D2_PAGE_SHELF   0xFFu
#define D2_PAGE_MAP     0x40u
#define DC_UP_BIT       (1u << 4)
#define MI_PRESS        4u      /* polls a played press is held */
#define MI_GAP          8u      /* polls after a played press before the next (the game runs at 30 frames a second) */
#define MI_GAP_LONG     30u     /* after A on the shelf: the page opens before another is played */

enum { MI_IDLE, MI_CLOSE, MI_OPEN, MI_SHELF, MI_BACK };
#define MI_BACK_WAIT    90u     /* polls for the B back from the map to reach the shelves */
static struct {
    int phase;
    uint16_t bit;       /* the button being played, 0: none */
    unsigned t, gap;    /* polls left of the press and its gap; the gap's length */
    unsigned waited;    /* polls in this phase */
    int aprev;          /* the player's A at the last poll */
    int alatch;         /* the player's A is kept from the game until released */
    int opening;        /* the page has left 0xFF: the screen's opening (sub_8C01B378 sets it to 0) */
    int apressed;       /* A was played on the shelves (the page's 0x40 is then the map) */
    int shown;          /* the map on screen was opened by the shortcut */
    int bprev;          /* the player's B at the last poll */
    int blatch;         /* the player's B is kept from the game until released */
    int back;           /* B was pressed on the shortcut's map: its way back to the shelves */
    int lb;             /* the sequence / map is LB's (lb_map), not the item's */
    int lbprev;         /* LB (the game's own, hostopt_lb_game_held) at the last poll */
    unsigned lbb;       /* polls left of the B that LB plays on LB's map (LB closes it as B does) */
} g_mi;

static int map_item(uint32_t id) { return id == D2_ITEM_MAP_A; }
static const char *mi_name(void) { return g_mi.lb ? "LB map" : "map item"; }

static void mi_stop(const char *why) {
    fprintf(stderr, "[d2] vblank %llu: %s: %s\n", (unsigned long long)holly_raise_count(0, 3), mi_name(), why);
    g_mi.phase = MI_IDLE;
    g_mi.bit = 0;
    g_mi.t = 0;
    g_mi.lb = 0;
}

/* ---- The map from LB (hostopt lb_map: Enhanced; findings skill d2.md
 * "The map from LB and the snowmobile").
 * With the option on and Laura not riding, the pad's LB is the game's own
 * button (gamedesc.h pad_lb_game: hostpad.c then gives it no remapping, and
 * withholds it with Back held as it does L, so Back + LB stays the quick load
 * only).  A press plays the status screen's own way to its map, as the map
 * item does (map_item_input: Start, Up to the MAP shelf, A; B on the map
 * returns to play).
 * It is taken when nothing holds the pad (no scene or fight bit, no status
 * screen or quick item list up, no movie), and the played Start then meets
 * the game's own Start checks (the field's sub_8C0F29E4 outdoors, the
 * cabin's): if the screen has not opened within MI_LB_WAIT polls, the game
 * refused and the pad is given back.  Refusals are silent (the log only;
 * 0.5.7 showed a toast).  LB is taken only in field play: the mask 0x02
 * (outdoors) or 0x40 (the cabin's first person), nothing else but a camera
 * move 0x04000000 (0.5.7 played its Start into the ending's 0x10000).  LB
 * again while that map is shown closes it as B does (a B press played:
 * g_mi.lbb).
 * Riding the snowmobile (the mode mask's riding bit 0x08) LB is its pad
 * mapping (map_lb: L, the brake), as on the console: the game has no map
 * there (its Start check refuses mode 0x08).  From 0.5.7 to 0.6.0 LB opened
 * the map while riding too, the riding bit taken out for one call of that
 * check; removed in 0.6.1 (the owner's decision).  g_lb_riding is the bit at
 * the last poll, so getting on or off moves LB over one poll late.
 * Off: LB is its remapping, and nothing is read, written or hooked
 * differently. */
#define MODE_RIDE        0x08u          /* mode mask: riding the snowmobile */
#define MI_LB_WAIT       30u            /* polls for the status screen to open on LB's Start */

static volatile int g_lb_riding;   /* the riding bit at the last poll (d2_input): LB is then its mapping */

static int lb_pad_free(sh4_ctx *c) {   /* no screen, list or movie holds the pad */
    return c && c->ram && sh4_read32(c, D2_S) != 1u && sh4_read32(c, D2_Q_STATE) != 2u &&
           !movie_running(holly_raise_count(0, 3));
}

/* gamedesc.h pad_lb_game: LB is the map's, not riding (any thread) */
int d2_pad_lb_game(void) { return g_sh4rt_game == SH4RT_GAME_D2 && g_hostopt.lb_map && !g_lb_riding; }

/* gamedesc.h pad_shoulder (bumper_steps: Enhanced): with the item or weapon
 * list open LB / RB are the D-pad's Left / Right (the list's previous / next
 * entry), in a fight with no list X / B (the next target on the left / right;
 * on the snowmobile too, where LB is the brake otherwise).  g_steps is
 * d2_keys.c's layout at the last poll, so a change takes one poll. */
int d2_pad_steps(const uint8_t *ram);   /* d2_keys.c */
static volatile int g_steps;
int d2_scope_live(void);
int d2_pad_shoulder(int xb) {
    if (!g_hostopt.bumper_steps) return -1;
    /* through the rifle's scope (since 1.0.2): LB / RB are L / R, the game's
     * zoom out / in, as the triggers */
    if (d2_scope_live()) return xb == XB_LB ? DCB_LTRIG : DCB_RTRIG;
    if (!g_steps) return -1;
    if (g_steps == 1) return xb == XB_LB ? DCB_LEFT : DCB_RIGHT;
    return xb == XB_LB ? DCB_X : DCB_B;
}

/* a press of `bit` (a gap after it) unless one is under way; 1 while one is */
static int mi_play(uint16_t bit, unsigned gap) {
    if (g_mi.t) return 1;
    g_mi.bit = bit;
    g_mi.gap = gap;
    g_mi.t = MI_PRESS + gap;
    return 0;
}

/* 1 while the sequence owns the pad (the player's input is then not the game's) */
static int map_item_input(sh4_ctx *c, maple_cond *out) {
    int a = !(out->buttons & DC_A_BIT);
    int apress = a && !g_mi.aprev;
    g_mi.aprev = a;
    if (g_mi.alatch) {
        if (!a) g_mi.alatch = 0;
        else out->buttons |= DC_A_BIT;
    }
    /* LB (lb_map: the game's own LB, hostpad.c), its press on the replay tape; every poll */
    int lbh = hostopt_lb_game_held();
    int lbpress = (int)replay_tape(RP_GAME3, replay_playing() ? 0 : (uint64_t)(lbh && !g_mi.lbprev));
    g_mi.lbprev = lbh;
    if (lbpress && g_mi.phase == MI_IDLE && g_mi.shown && g_mi.lb && !g_mi.lbb) {
        /* LB again on the map LB opened: closed back to play as B closes it
         * (a B press played for the player, below: the shelves, then the
         * shelves' own close) */
        fprintf(stderr, "[d2] vblank %llu: %s: LB on the map: closed as B\n", (unsigned long long)holly_raise_count(0, 3), mi_name());
        g_mi.lbb = MI_PRESS;
        lbpress = 0;
    }
    if (g_mi.lbb) {   /* that B: the player's own as far as the code below and the game see */
        g_mi.lbb--;
        out->buttons &= (uint16_t)~DC_B_BIT;
    }
    int b = !(out->buttons & DC_B_BIT);
    int bpress = b && !g_mi.bprev;
    g_mi.bprev = b;
    if (g_mi.blatch) {
        if (!b) g_mi.blatch = 0;
        else out->buttons |= DC_B_BIT;
        bpress = 0;
    }
    {   /* ILLBLEED_D2_RIDE_LOG=1: once a vblank while riding, mode, position and the L trigger the game gets
         * (LB is L riding: test d2_lb_map) */
        static int lg = -1;
        static uint64_t last;
        if (lg < 0) {
            const char *e = getenv("ILLBLEED_D2_RIDE_LOG");
            lg = e && *e && *e != '0';
        }
        uint64_t v = holly_raise_count(0, 3);
        uint32_t m = c && c->ram ? game_mode(c) : ~0u;
        if (lg && v != last && m != ~0u && (m & MODE_RIDE)) {
            last = v;
            fprintf(stderr, "[d2] ride v=%llu mode %X pos %.3f %.3f %.3f heading %X L %u\n", (unsigned long long)v, m,
                    rdf(c, 0x8C2D12C4u), rdf(c, 0x8C2D12C8u), rdf(c, 0x8C2D12CCu), sh4_read32(c, 0x8C2D12D4u),
                    (unsigned)out->ltrig);
        }
    }
    if (g_mi.phase == MI_IDLE && g_mi.shown && c && c->ram) {
        /* the map the shortcut opened: B (the player's own, to the game)
         * takes it back to the shelves, then one more B is played for the
         * shelves' own close, so one B returns to play.  The status screen
         * closed, or its page changed without a B: the game's two steps */
        uint32_t page = sh4_read32(c, D2_S_PAGE) & 0xFFFFu;
        if (sh4_read32(c, D2_S) != 1u) {
            g_mi.shown = g_mi.back = g_mi.lb = 0;
        } else if (page == D2_PAGE_MAP) {
            if (bpress) g_mi.back = 1;
        } else if (!g_mi.back) {
            g_mi.shown = g_mi.lb = 0;
        } else {
            fprintf(stderr, "[d2] vblank %llu: %s: B on the map: back to play\n", (unsigned long long)holly_raise_count(0, 3),
                    mi_name());
            g_mi.shown = g_mi.back = 0;
            g_mi.phase = MI_BACK;
            g_mi.waited = 0;
            g_mi.blatch = b;   /* the player's B still held is not a press in play */
        }
    }
    if (g_mi.phase == MI_IDLE && lbpress && !g_mi.shown && g_hostopt.lb_map && lb_pad_free(c)) {
        uint32_t m = game_mode(c);
        const char *no = NULL;
        /* field play only: on foot (outdoors 0x02, the cabin's first person
         * 0x40, a camera move 0x04000000 aside).  Never a Start played into
         * anything else (riding 0x08: only the poll she gets on, LB is L
         * after it; the ending's 0x10000, menus, scenes, fights, events):
         * refused silently, in the log only */
        uint32_t rest = m & ~(0x02u | 0x40u | D2_MODE_CAM_MOVE);
        if (m == ~0u || rest || !(m & (0x02u | 0x40u))) no = "not now";
        if (no) {
            fprintf(stderr, "[d2] vblank %llu: LB map: %s (mode 0x%X)\n", (unsigned long long)holly_raise_count(0, 3), no, m);
        } else {
            g_mi.lb = 1;
            fprintf(stderr, "[d2] vblank %llu: %s: LB (mode 0x%X): the status screen's map\n",
                    (unsigned long long)holly_raise_count(0, 3), mi_name(), m);
            g_mi.phase = MI_OPEN;
            g_mi.waited = 0;
        }
    }
    if (g_mi.phase == MI_IDLE) {
        if (!apress || !g_hostopt.map_item_opens_map || !c || !c->ram || movie_running(holly_raise_count(0, 3)))
            return 0;
        uint32_t m = game_mode(c);
        if (m == ~0u || !(m & MODE_QUICK) || (m & (MODE_SCENE | 0x01u)) || sh4_read32(c, D2_Q_STATE) != 2u ||
            sh4_read32(c, D2_Q_AUTO) == 1u || !map_item(sh4_read32(c, D2_Q_ITEM)))
            return 0;
        fprintf(stderr, "[d2] vblank %llu: map item: used from the quick list (mode 0x%X): the status screen's map\n",
                (unsigned long long)holly_raise_count(0, 3), m);
        g_mi.phase = MI_CLOSE;
        g_mi.waited = 0;
        g_mi.alatch = 1;
    }
    /* the sequence: the player's buttons and sticks are not the game's */
    out->buttons = 0xFFFFu;
    out->joyx = out->joyy = 0x80;
    out->ltrig = out->rtrig = 0;
    if (g_mi.t) {
        if (g_mi.t > g_mi.gap) out->buttons &= (uint16_t)~g_mi.bit;
        g_mi.t--;
    }
    g_mi.waited++;
    uint32_t m = game_mode(c);
    if (m == ~0u || (m & (MODE_SCENE | 0x01u))) {   /* a scene or a fight took over */
        mi_stop("stopped (a scene or a fight)");
        return 1;
    }
    switch (g_mi.phase) {
    case MI_CLOSE:   /* B: the list closes (its own close and sound) */
        if (!(m & MODE_QUICK) && !g_mi.t) {
            g_mi.phase = MI_OPEN;
            g_mi.waited = 0;
        } else if (g_mi.waited > 60) {
            mi_stop("stopped (the list did not close)");
        } else if (m & MODE_QUICK) {
            mi_play(DC_B_BIT, MI_GAP);
        }
        break;
    case MI_OPEN:   /* Start: the status screen, as the field's Start opens it */
        if (sh4_read32(c, D2_S) == 1u && !g_mi.t) {
            g_mi.phase = MI_SHELF;
            g_mi.waited = 0;
            g_mi.opening = g_mi.apressed = 0;
        } else if (g_mi.lb && g_mi.waited > MI_LB_WAIT) {   /* the game's own Start check refused */
            mi_stop("not opened (the game's Start refused)");   /* silently: the log only */
        } else if (g_mi.waited > 90) {
            mi_stop("stopped (the status screen did not open)");
        } else if (sh4_read32(c, D2_S) != 1u) {
            mi_play(DC_START_BIT, MI_GAP);
        }
        break;
    case MI_SHELF: {   /* Up to the MAP shelf, then A */
        /* the page is a 16-bit word that also counts through the opening
         * (0, ... 0x30, 0x40, ... 0xA0, then 0xFF): 0x40 is the map only
         * after A was played on the shelves */
        uint32_t page = sh4_read32(c, D2_S_PAGE) & 0xFFFFu, cur = sh4_read32(c, D2_S_CURSOR);
        if (page != D2_PAGE_SHELF) g_mi.opening = 1;   /* the 0xFF before it is the last opening's */
        if (page == D2_PAGE_MAP && g_mi.apressed && !g_mi.t) {
            fprintf(stderr, "[d2] vblank %llu: %s: the map is shown\n", (unsigned long long)holly_raise_count(0, 3), mi_name());
            g_mi.phase = MI_IDLE;
            g_mi.bit = 0;
            g_mi.alatch = a;   /* an A still held is not a press on the map */
            g_mi.shown = 1;
            g_mi.back = 0;
            return 1;
        }
        if (g_mi.waited > 600) {
            mi_stop("stopped (the map did not open)");
        } else if (sh4_read32(c, D2_S) != 1u) {
            mi_stop("stopped (the status screen closed)");
        } else if (page == D2_PAGE_SHELF && g_mi.opening) {   /* the opening is over: the shelves take input */
            if (cur != 0) mi_play(DC_UP_BIT, MI_GAP);
            else if (!mi_play(DC_A_BIT, MI_GAP_LONG)) g_mi.apressed = 1;   /* again if it was not taken */
        }
        break;
    }
    case MI_BACK: {   /* the shelves after the map: B, the shelves' own close, until the screen is shut */
        uint32_t page = sh4_read32(c, D2_S_PAGE) & 0xFFFFu;
        if (sh4_read32(c, D2_S) != 1u && !g_mi.t) {
            fprintf(stderr, "[d2] vblank %llu: %s: the status screen is closed (mode 0x%X)\n",
                    (unsigned long long)holly_raise_count(0, 3), mi_name(), m);
            g_mi.phase = MI_IDLE;
            g_mi.bit = 0;
            g_mi.lb = 0;
        } else if (g_mi.waited > MI_BACK_WAIT) {
            mi_stop("stopped (the status screen did not close)");
        } else if (page == D2_PAGE_SHELF && sh4_read32(c, D2_S) == 1u) {
            mi_play(DC_B_BIT, MI_GAP);
        }
        break;
    }
    default:
        mi_stop("stopped");
        break;
    }
    return 1;
}

/* ---- Modern movement on foot outdoors (hostopt d2_movement; findings
 * skill d2.md "Movement on foot outdoors").
 *
 * D2 walks on tank controls: the left stick's X turns Laura (analog, nothing
 * below ~0.10; her turn speed moves a fifth of the way to X x 4.93 degrees a
 * frame each frame, so it builds up and coasts), Y forward
 * walks (from ~0.23) or runs (analog speed), Y back steps back and, held
 * past 0.75 through 17 frames of the step back, turns her round.  Her heading is the Ninja angle at
 * 0x8C2D12D4 (65536 a turn, not wrapped; she walks along (sin, cos) of it in
 * x / z) and the player task *0x8C4C5400 runs its state function at +0:
 * 0x8C19783E standing, 0x8C195AF4 walking / running / turning (others: a
 * step back 0x8C19651C, the turn round 0x8C196AC8, actions).
 *
 * Modern converts the stick the game reads, nothing else: the stick's
 * direction seen from the camera (the free camera's, when it is turned) is
 * a target heading (within MV_SNAP of straight: straight, mv_snap); X is
 * the one that gives her, by the game's own turn speed, a turn next frame
 * of the game's top speed while far and of a share of what is left near
 * it, so she slows into it (none within half a
 * degree, so no jitter); she turns at the game's own speed (Modern
 * turning's Fast and Quick, which added to the float heading the game
 * turns, were dropped in 0.6.1).  Y is forward:
 * past the dead zone (movement_deadzone) a walk at once, growing with the
 * tilt to a run (the game's speeds), eased off while she is more than 45
 * degrees off and nothing
 * past 110 (she turns on the spot first).  The stick alone always steers,
 * straight back from her too: she turns round on the spot and walks (up
 * to 0.4.1 a push within 30 degrees of behind her gave the game's own
 * turn round instead).  Quick turn: the stick within 30 degrees of behind
 * her and a press of B (free on foot: B does nothing there in the game) is
 * the game's own turn round: full back until it starts, then nothing while
 * it plays, then steering again; that B is kept from the game while it is
 * held.  B with the stick anywhere else goes to the game as ever.  The camera
 * heading is kept for a push held in one direction, also through a cut to
 * another of the game's views (below).  The game moves her, so its
 * collision, slopes and speeds apply.  Only on foot outdoors (mode mask 2,
 * or 2 with D2_MODE_CAM_MOVE while the game's camera moves between set
 * views; the game's own camera, no movie), standing or moving, with the D-pad
 * idle; everywhere else (fights, first person, scenes, rooms with fixed
 * views, menus) the pad goes through untouched (in another action during
 * a converted push the stick reads idle until let go).  Tank (Original)
 * writes nothing and reads nothing.  ILLBLEED_D2_MOVE_LOG=1 logs it. */
#define D2_PLAYER_TASK   0x8C4C5400u   /* -> the player task: +0 its state function */
#define D2_STATE_STAND   0x8C19783Eu   /* standing */
#define D2_STATE_MOVE    0x8C195AF4u   /* walking, running, turning */
#define D2_STATE_BACK    0x8C19651Cu   /* a step back: entered from standing with "back" (input +8 bit 0x20) */
#define D2_STATE_TURN    0x8C196AC8u   /* the turn round */
#define MV_QT_CONE       30.f          /* back + B: the stick within this of directly behind her */
#define MV_QT_GRACE      20u           /* back + B: B up to this many vblanks after the push back started (she is already steering round) */
#define MV_QT_FEED       60u           /* polls of full back at most, waiting for the turn round to start */
#define D2_HEADING       0x8C2D12D4u   /* Laura's heading, Ninja angle (int, not wrapped) */
#define D2_POS           0x8C2D12C4u   /* her position (x, y, z) outdoors */
#define MV_X_MIN         0.11f         /* the game turns from ~0.10 */
#define MV_APPROACH      0.35f         /* near the stick's heading: her turn a frame, this much of what is left */
#define MV_TURN_K        0.2f          /* the game's turn speed: v += K (X x TOP - v) a frame (measured) */
#define MV_TURN_TOP      4.93f         /* degrees a frame at X full tilt, walking (898 / 65536 of a turn) */
#define MV_Y_WALK        0.25f         /* the game walks from here (the same walk up to 0.3) */
#define MV_ON_HEADING    3.f           /* the log's "on the stick's heading", degrees */
#define MV_RING          20u           /* polls: the log's "lately" */
#define MV_RELATCH       35.f          /* the stick moved this far from the push's direction: the camera on screen again */
#define MV_CUT_DEG       25.f          /* the camera's heading moved this far in one poll: a cut */
#define MV_SNAP          6.f           /* the stick within this of straight up / down / left / right: straight */
#define MV_WOBBLE        4.f           /* the stick's direction moved less than this (after the snap): the same push direction */
#define MV_HOLD_YAW      0.035f        /* a push starting with the free camera turned more than this (radians, 2 degrees) holds its view */

static struct {
    int on;             /* converting this poll */
    int log;
    uint64_t log_v;
    float x0, z0;       /* where a push started (the log's check) */
    float hc0, want0;   /* the camera heading and the stick's heading then, degrees */
    float ref, sdir;    /* the camera heading kept for the push, the stick's direction then (degrees) */
    float sd_keep;      /* the stick's direction in use (a wobble under MV_WOBBLE keeps it), degrees */
    int hold_view;      /* the free camera is turned in this push: the view is held on the push's heading (mv_hold_view) */
    float turned;       /* the player's camera turns in this push, degrees (the log) */
    float want_last, view_last;   /* the push's heading and the view's at the last poll, degrees (the log) */
    unsigned polls;
    float rx[MV_RING], rz[MV_RING];   /* her position at the last polls (the log's check) */
    int qt;             /* the game's turn round (back + B; never the stick alone): 0 none, 1 giving the game full back, 2 its turn playing */
    int b_down, b_press;   /* B held at this poll, newly pressed (d2_input, every poll) */
    int b_eat;          /* the B that started a turn round: kept from the game until let go */
    uint64_t back_v;    /* the vblank the current push started pointing behind her (0: it did not); B within MV_QT_GRACE of it still turns her round */
    unsigned qt_polls;  /* polls of full back given */
    uint64_t qt_v0;     /* the vblank it started (the log) */
    int32_t hd_last;    /* her heading when it last changed */
    float vel;          /* her turn at the game's last frame, degrees (+: the heading up) */
    int still;          /* polls since the heading changed */
    uint64_t v0;        /* the push's first vblank (the log) */
    float e0, over;     /* how far off she was then; how far past the stick's heading she went (the log) */
    int reached;        /* she has been on the stick's heading in this push */
    float tilt;         /* the stick's tilt at the last poll (the log) */
    int cam_seen;       /* cam_fn / cam_hc hold the last poll's camera */
    uint32_t cam_fn;    /* the game camera's mode function at the last poll */
    float cam_hc;       /* the camera heading at the last poll, degrees */
    uint64_t cut_v;     /* the vblank of the last camera cut (0: none yet) */
    int gate_log;       /* the log's last gate (1 on foot, 0 not) */
} g_mv2;

static float wrap180(float d) {
    d = fmodf(d, 360.f);
    if (d > 180.f) d -= 360.f;
    if (d <= -180.f) d += 360.f;
    return d;
}

/* the camera's view heading in degrees (atan2(dx, dz) of target - eye), the
 * free camera's turn included: what the player sees */
static int mv_camera_heading(sh4_ctx *c, uint32_t cam, float *deg) {
    float e[3], t[3];
    for (int i = 0; i < 3; i++) {
        e[i] = g_fc.active ? g_fc.eye[i] : rdf(c, cam + CAM_EYE + 4u * i);   /* the game's eye */
        t[i] = rdf(c, cam + CAM_TGT + 4u * i);
    }
    float dx = t[0] - e[0], dz = t[2] - e[2];
    if (!(dx * dx + dz * dz > 1.f) || !(dx * dx + dz * dz < 1e12f)) return 0;
    *deg = (atan2f(dx, dz) + g_fc.yaw) * 57.2957795f;
    return 1;
}

/* the stick's direction (degrees, 0 up, 90 right) held straight: within
 * MV_SNAP of up, down, left or right it is exactly that, and the rest of
 * each 45 degrees is spread over what is left, so a diagonal stays 45 and
 * nothing jumps.  A pad pushed "straight" reads a few degrees off at the
 * gate (the 0.4.0 play test's: down at -0.086 0.992, 4.9 degrees left, and
 * up 3 to 4 to the left on average), and she walked that much to one side */
static float mv_snap(float sd) {
    float axis = 90.f * floorf(sd / 90.f + 0.5f);
    float d = sd - axis, ad = fabsf(d);
    if (ad <= MV_SNAP) return axis;
    return axis + (d > 0.f ? 1.f : -1.f) * (ad - MV_SNAP) * 45.f / (45.f - MV_SNAP);
}

/* on foot in free roam, as the free camera's fc_free_roam, but the mode mask
 * may also have D2_MODE_CAM_MOVE: the game's camera moving between two of
 * its set views (the crashed plane's outside: mode 0x8C089782 ORs the bit in
 * and clears it as it hands over to 0x8C08989A, ~100 vblanks), which leaves
 * Laura's controls as they are.  With mask == 2 alone a push held through
 * such a cut went to the game as it was: down became the tank's step back
 * and its turn round (0.4.0) */
static int mv_on_foot(sh4_ctx *c, uint32_t cam) {
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    if (!in_ram(c, st) || (sh4_read32(c, st) & ~D2_MODE_CAM_MOVE) != 2u) return 0;
    if (!in_ram(c, cam) || sh4_read32(c, cam + CAM_EXT) != 0) return 0;
    return !movie_running(holly_raise_count(0, 3));
}

/* every poll on foot: a camera cut is a change of the camera's mode or a jump
 * of its heading (the free camera's re-centre included) */
static void mv_cut_watch(sh4_ctx *c, uint32_t cam, float hc) {
    uint32_t fn = fc_mode(c, cam);
    if (g_mv2.cam_seen && (fn != g_mv2.cam_fn || fabsf(wrap180(hc - g_mv2.cam_hc)) > MV_CUT_DEG)) {
        g_mv2.cut_v = holly_raise_count(0, 3);
        if (g_mv2.log)
            fprintf(stderr, "[d2] vblank %llu: modern move: camera cut (mode %08X -> %08X, heading %.1f -> %.1f)%s\n",
                    (unsigned long long)g_mv2.cut_v, g_mv2.cam_fn, fn, wrap180(g_mv2.cam_hc), wrap180(hc),
                    g_mv2.on ? ": the push keeps the last camera's direction" : "");
    }
    g_mv2.cam_fn = fn;
    g_mv2.cam_hc = hc;
    g_mv2.cam_seen = 1;
}

/* The free camera turned during a push (or turned when it started) is held
 * on the push's heading: its yaw offset takes up the game's own follow
 * camera's swing.  The free camera's yaw is an offset from the game's camera,
 * which swings round behind her as she turns: so a turn of the view by T
 * steered her by T, then the game's camera followed her by T more and the
 * view ended 2T round, T past where she walked (0.4.2's play test: "a camera
 * turn does not steer her, the two drift apart"; measured 46-64 degrees after
 * 45-63 degree turns, the same with W and with the stick).  Held, the view
 * stays where the player turned it and she walks where it looks; as the
 * game's camera comes round behind her the offset goes to 0.  Not while the
 * free camera is off, centred (R3) or not the follow camera (a cut drops the
 * offsets; the push keeps its heading as before). */
static void mv_hold_view(float hc) {
    if (!g_mv2.hold_view) return;
    if (!g_hostopt.freecam || g_fc.off || fc_zero() || g_mv2.cam_fn != D2_CAM_FOLLOW) {
        g_mv2.hold_view = 0;
        return;
    }
    float game = hc - g_fc.yaw * 57.2957795f;   /* the game's own camera heading */
    g_fc.yaw = wrap180(g_mv2.ref - game) / 57.2957795f;
}

static void mv_end(sh4_ctx *c, const char *why) {
    g_mv2.hold_view = 0;
    if (!g_mv2.on) return;
    g_mv2.on = 0;
    if (!g_mv2.log || !c || !c->ram) return;
    if (g_mv2.reached && fabsf(g_mv2.e0) > MV_ON_HEADING)
        fprintf(stderr, "[d2] modern move: past the stick's heading by %.1f degrees at most\n", g_mv2.over);
    float dx = rdf(c, D2_POS) - g_mv2.x0, dz = rdf(c, D2_POS + 8) - g_mv2.z0;
    float d = sqrtf(dx * dx + dz * dz);
    if (d < 1.f)
        fprintf(stderr, "[d2] vblank %llu: modern move ends (%s): did not move\n", (unsigned long long)holly_raise_count(0, 3), why);
    else if (g_mv2.qt)   /* let go in the turn round: it plays out, and where she went says nothing */
        fprintf(stderr, "[d2] vblank %llu: modern move ends (%s) in the turn round: moved %.0f\n",
                (unsigned long long)holly_raise_count(0, 3), why, d);
    else {
        /* the way she went over the last MV_RING polls against the stick's
         * heading (the first turn excluded) */
        unsigned o = g_mv2.polls >= MV_RING ? g_mv2.polls % MV_RING : 0;
        float lx = rdf(c, D2_POS) - g_mv2.rx[o], lz = rdf(c, D2_POS + 8) - g_mv2.rz[o];
        float h = atan2f(dx, dz) * 57.2957795f, lh = atan2f(lx, lz) * 57.2957795f;
        fprintf(stderr, "[d2] vblank %llu: modern move ends (%s): moved %.0f (tilt %.2f) at heading %.1f (lately %.0f at %.1f), "
                        "camera %.1f, the stick's heading %.1f: off %.0f degrees\n", (unsigned long long)holly_raise_count(0, 3),
                why, d, g_mv2.tilt, h, sqrtf(lx * lx + lz * lz), lh, g_mv2.hc0, g_mv2.want0, fabsf(wrap180(lh - g_mv2.want0)));
        if (fabsf(g_mv2.turned) > 0.5f) {   /* the free camera turned during it: the push went with it */
            float face = (float)((int32_t)sh4_read32(c, D2_HEADING) & 0xFFFF) * (360.f / 65536.f);
            fprintf(stderr, "[d2] modern move: the free camera turned the push by %.0f degrees; at the end she faced %.1f (walked at %.1f), "
                            "the push's heading %.1f (off %.0f degrees), the view %.1f (the stick %.0f degrees off it on screen)\n",
                    fabsf(g_mv2.turned), wrap180(face), lh, wrap180(g_mv2.want_last), fabsf(wrap180(face - g_mv2.want_last)),
                    wrap180(g_mv2.view_last), fabsf(wrap180(g_mv2.view_last - g_mv2.want_last - g_mv2.sdir)));
        }
    }
}

/* a push starts: her heading a (not turning yet) and e degrees off the
 * stick's; where from (the log's check) */
static void mv_begin(sh4_ctx *c, float hc, float want, int32_t a, float e) {
    if (g_mv2.on) return;
    g_mv2.on = 1;
    g_mv2.hd_last = a;
    g_mv2.vel = 0.f;
    g_mv2.still = 0;
    g_mv2.v0 = holly_raise_count(0, 3);
    g_mv2.e0 = e;
    g_mv2.reached = fabsf(e) <= MV_ON_HEADING;
    g_mv2.over = 0.f;
    g_mv2.x0 = rdf(c, D2_POS);
    g_mv2.z0 = rdf(c, D2_POS + 8);
    g_mv2.hc0 = wrap180(hc);
    g_mv2.want0 = wrap180(want);
    g_mv2.polls = 0;
    g_mv2.turned = 0.f;
}

/* the turn round is over (or given up): steering again */
static void mv_qt_end(sh4_ctx *c, const char *why) {
    if (!g_mv2.qt) return;
    if (g_mv2.log && c && c->ram) {
        int32_t a = (int32_t)sh4_read32(c, D2_HEADING);
        fprintf(stderr, "[d2] vblank %llu: modern move: turn round %s after %llu vblanks, heading %.1f\n",
                (unsigned long long)holly_raise_count(0, 3), why ? why : "done",
                (unsigned long long)(holly_raise_count(0, 3) - g_mv2.qt_v0), wrap180((float)(a & 0xFFFF) * (360.f / 65536.f)));
    }
    g_mv2.qt = 0;
}

static void move_input(sh4_ctx *c, maple_cond *out) {
    if (!g_hostopt.d2_movement) { g_mv2.on = g_mv2.qt = g_mv2.b_eat = g_mv2.hold_view = 0; return; }   /* tank: nothing read, nothing written */
    float steer = g_fc.steer * 57.2957795f;   /* the player's camera turns since the last poll, degrees (taken here only) */
    g_fc.steer = 0.f;
    if (g_mv2.b_eat) {   /* the quick turn's B: not the game's until let go */
        if (g_mv2.b_down) out->buttons |= DC_B_BIT;
        else g_mv2.b_eat = 0;
    }
    if (!c || !c->ram) return;
    float sx = ((int)out->joyx - 128) / 127.f, sy = (128 - (int)out->joyy) / 127.f;   /* sy: up positive */
    float m = sqrtf(sx * sx + sy * sy);
    uint32_t cam = sh4_read32(c, D2_CAM_PTR);
    uint32_t task = sh4_read32(c, D2_PLAYER_TASK);
    uint32_t st = in_ram(c, task) ? sh4_read32(c, task) : 0;
    float hc = 0.f, dz = g_hostopt.d2_move_deadzone / 100.f;
    int foot = mv_on_foot(c, cam) && mv_camera_heading(c, cam, &hc);
    if (foot) mv_cut_watch(c, cam, hc);
    else g_mv2.cam_seen = 0;
    if (g_mv2.log && foot != g_mv2.gate_log && m > dz) {
        uint32_t sp = sh4_read32(c, D2_STATE_PTR);
        fprintf(stderr, "[d2] vblank %llu: modern move: %s (mode mask 0x%X, camera mode %08X)\n",
                (unsigned long long)holly_raise_count(0, 3), foot ? "on foot" : "not on foot: the pad as it is",
                in_ram(c, sp) ? sh4_read32(c, sp) : 0u, fc_mode(c, cam));
        g_mv2.gate_log = foot;
    }
    if (m <= dz || m < 0.02f || (~out->buttons & DC_DPAD_BITS) || !foot) {
        mv_end(c, m <= dz || m < 0.02f ? "stick let go" : "not on foot outdoors");
        if (g_mv2.qt == 1) mv_qt_end(c, "stick let go");
        else if (g_mv2.qt == 2 && st != D2_STATE_TURN) mv_qt_end(c, NULL);   /* played out with the stick let go */
        return;   /* the pad as it is */
    }
    if (g_mv2.qt && (st == D2_STATE_BACK || st == D2_STATE_TURN || (g_mv2.qt == 1 && (st == D2_STATE_STAND || st == D2_STATE_MOVE)))) {
        /* the turn round: full back, as a player holds it, until the game's
         * own turn round starts (from standing it steps back, and after 17
         * frames of the step back with the stick still past 96 of 128 it turns
         * round: 0x8C19651C); then nothing more is needed, its animation plays */
        if (st == D2_STATE_TURN) {
            if (g_mv2.qt == 1 && g_mv2.log)
                fprintf(stderr, "[d2] vblank %llu: modern move: the turn round starts after %llu vblanks of back\n",
                        (unsigned long long)holly_raise_count(0, 3), (unsigned long long)(holly_raise_count(0, 3) - g_mv2.qt_v0));
            g_mv2.qt = 2;
            out->joyx = out->joyy = 0x80;
            return;
        }
        float sd = atan2f(sx, sy) * 57.2957795f;
        if (g_mv2.qt == 2 || ++g_mv2.qt_polls > MV_QT_FEED || fabsf(wrap180(sd - g_mv2.sdir)) > 45.f) {
            mv_qt_end(c, g_mv2.qt == 2 ? "the step back after it" : g_mv2.qt_polls > MV_QT_FEED ? "no turn round" : "the stick turned away");
            out->joyx = out->joyy = 0x80;
            return;
        }
        out->joyx = 0x80;
        out->joyy = 0xFF;   /* full back */
        return;
    }
    if (g_mv2.qt == 2) mv_qt_end(c, g_mv2.on ? NULL : "done (let go in it)");   /* the turn round is over: steering again */
    if (st != D2_STATE_STAND && st != D2_STATE_MOVE) {
        /* another action (a pick-up, a step back, aiming...): a push already
         * converted gives the game an idle stick until it is let go, so the
         * raw direction never reaches it as a tank command; a new push
         * passes as it is */
        if (g_mv2.on) out->joyx = out->joyy = 0x80;
        return;
    }
    if (m > 1.f) m = 1.f;
    g_mv2.tilt = m;
    float sd = mv_snap(atan2f(sx, sy) * 57.2957795f);   /* the stick's direction: 0 up, 90 right */
    /* the camera heading is taken when a push starts and kept while the stick
     * holds its direction: the game's camera swings round to follow her, and
     * a live heading would walk her in a circle round it, or turn her round
     * at a cut to one of the game's set views (a push held through a cut goes
     * on the way it went until the stick is let go or turned).  The
     * player's turns of the free camera (mouse, right stick) go in at once,
     * and the view is then held on the push (mv_hold_view); a new direction
     * (over MV_RELATCH from the push's) takes the camera on screen again. */
    /* a wobble of the stick (a pad held "straight" wanders a few degrees past
     * the snap) is no new direction: under MV_WOBBLE from the direction in
     * use it keeps that one, so X does not flip from side to side */
    if (g_mv2.on && fabsf(wrap180(sd - g_mv2.sd_keep)) < MV_WOBBLE) sd = g_mv2.sd_keep;
    else g_mv2.sd_keep = sd;
    int latched = 0;
    if (!g_mv2.on || fabsf(wrap180(sd - g_mv2.sdir)) > MV_RELATCH) {
        latched = 1;
        g_mv2.ref = hc;
        g_mv2.sdir = sd;
        g_mv2.hold_view = fabsf(g_fc.yaw) > MV_HOLD_YAW;   /* the free camera turned round: its view is held */
    } else if (g_mv2.cam_fn == D2_CAM_FOLLOW && steer != 0.f) {
        /* the player's turns of the free camera steer the push (only on the
         * follow camera: its offsets dropped at a cut to a set view, the
         * return's ease and R3's centre are no turn) */
        g_mv2.ref += steer;
        g_mv2.turned += steer;
        g_mv2.hold_view = 1;
    }
    float yaw_was = g_fc.yaw;
    mv_hold_view(hc);
    float view = hc + (g_fc.yaw - yaw_was) * 57.2957795f;   /* the view's heading this frame (the log) */
    int32_t a = (int32_t)sh4_read32(c, D2_HEADING);
    float cur = (float)(a & 0xFFFF) * (360.f / 65536.f);
    float want = g_mv2.ref - sd;   /* stick right: the heading goes down (turns right) */
    float e = wrap180(want - cur);
    float ae = fabsf(e);
    uint64_t now = holly_raise_count(0, 3);
    if (latched) g_mv2.back_v = ae >= 180.f - MV_QT_CONE ? now : 0;
    /* back + B: B pressed while the stick points behind her, or within
     * MV_QT_GRACE of a push that started behind her (she may have steered out
     * of the cone already), or already held when that push starts */
    int back_recent = g_mv2.back_v && now - g_mv2.back_v <= MV_QT_GRACE;
    if ((g_mv2.b_press && (ae >= 180.f - MV_QT_CONE || back_recent)) ||
        (g_mv2.b_down && !g_mv2.b_eat && latched && g_mv2.back_v)) {
        g_mv2.back_v = 0;
        /* back + B, the quick turn: the game's own turn round (full back from
         * here on, above); this B never reaches the game */
        g_mv2.b_eat = 1;
        out->buttons |= DC_B_BIT;
        g_mv2.qt = 1;
        g_mv2.qt_polls = 0;
        g_mv2.qt_v0 = holly_raise_count(0, 3);
        if (g_mv2.log)
            fprintf(stderr, "[d2] vblank %llu: modern move: back + B (the stick %.0f degrees off her heading): turn round\n",
                    (unsigned long long)g_mv2.qt_v0, ae);
        mv_begin(c, hc, want, a, e);
        out->joyx = 0x80;
        out->joyy = 0xFF;
        return;
    }
    /* her turn speed: the heading's change at the game's last frame (it
     * turns every other vblank; still for longer: not turning) */
    mv_begin(c, hc, want, a, e);
    if (a != g_mv2.hd_last) {
        int32_t d = a - g_mv2.hd_last;
        if (abs(d) >= 4096) d = 0;   /* not a frame's turn (a scene's own placing) */
        g_mv2.vel = (float)d * (360.f / 65536.f);
        g_mv2.hd_last = a;
        g_mv2.still = 0;
    } else if (++g_mv2.still > 2) {
        g_mv2.vel = 0.f;
    }
    /* the turn: the game's turn speed moves a fifth of the way to X's own
     * speed each frame (MV_TURN_K, MV_TURN_TOP: measured), so it builds up
     * and coasts */
    float s = e > 0.f ? 1.f : -1.f;
    float ve = g_mv2.vel * s;   /* the game's own turn toward it, degrees a frame */
    /* the X that makes her own turn next frame the speed wanted there: the
     * game's top speed while far, then MV_APPROACH of what is left each
     * frame, so she slows into the stick's heading.  (0.4.0 braked with a
     * full tilt the other way once the stop distance was all that was left;
     * near the heading that pulse sent her back each time: a wobble of ~14
     * vblanks that held her 0.7 to 1.8 degrees to one side, 1.4 on average) */
    float vd = fminf(MV_TURN_TOP, ae * MV_APPROACH);
    float u = (vd - (1.f - MV_TURN_K) * ve) / (MV_TURN_K * MV_TURN_TOP);   /* toward it */
    if (u > 1.f) u = 1.f;
    if (u < -1.f) u = -1.f;
    if (ae < 0.5f && fabsf(ve) < 0.3f) u = 0.f;
    else if (u > 0.f && u < MV_X_MIN) u = MV_X_MIN;   /* the least X the game turns with */
    else if (u < 0.f && u > -MV_X_MIN) u = 0.f;       /* a light brake: her own turn fades by itself */
    float x = -u * s;   /* + turns the heading up: x left */
    /* forward while turning: full within 45 degrees (an arc), none past 110
     * (a turn on the spot first); past the dead zone the walk starts at
     * once (the game walks from 0.25) and grows to a run at full tilt */
    float t = dz < 1.f ? (m - dz) / (1.f - dz) : 1.f;
    if (t < 0.f) t = 0.f;
    float f = ae <= 45.f ? 1.f : ae >= 110.f ? 0.f : (110.f - ae) / 65.f;
    float y = (MV_Y_WALK + (1.f - MV_Y_WALK) * t) * f;
    out->joyx = (uint8_t)(128 + (int)lrintf(x * 127.f));
    out->joyy = (uint8_t)(128 - (int)lrintf(y * 127.f));
    /* the log's response time: on the stick's heading (within MV_ON_HEADING)
     * the first time, and how far past it she went */
    if (!g_mv2.reached && ae <= MV_ON_HEADING) {
        g_mv2.reached = 1;
        if (g_mv2.log)
            fprintf(stderr, "[d2] vblank %llu: modern move: on the stick's heading after %llu vblanks (from %.0f degrees off)\n",
                    (unsigned long long)holly_raise_count(0, 3), (unsigned long long)(holly_raise_count(0, 3) - g_mv2.v0),
                    fabsf(g_mv2.e0));
    }
    if (g_mv2.reached && e * g_mv2.e0 < 0.f && ae > g_mv2.over) g_mv2.over = ae;
    g_mv2.want_last = want;
    g_mv2.view_last = view;
    g_mv2.rx[g_mv2.polls % MV_RING] = rdf(c, D2_POS);
    g_mv2.rz[g_mv2.polls % MV_RING] = rdf(c, D2_POS + 8);
    g_mv2.polls++;
    uint64_t v = holly_raise_count(0, 3);
    if (g_mv2.log && v >= g_mv2.log_v + 15) {
        g_mv2.log_v = v;
        fprintf(stderr, "[d2] modern move v=%llu stick (%.2f %.2f) camera %.1f want %.1f heading %.1f off %.1f -> x %.2f y %.2f%s\n",
                (unsigned long long)v, sx, sy, wrap180(view), wrap180(want), wrap180(cur), e, x, y, g_mv2.hold_view ? " (view held)" : "");
    }
}

/* maple_input.c, port A, every condition read (after the script or the host
 * pad, before the recorder): D2's input features */
void d2_input(sh4_ctx *c, maple_cond *out) {
    if (g_sh4rt_game != SH4RT_GAME_D2) return;
    static int init;
    if (!init) {
        init = 1;
        const char *e = getenv("ILLBLEED_D2_LOOK_LOG");
        g_lk.log = e && *e && *e != '0';
        e = getenv("ILLBLEED_D2_CAM_LOG");
        g_fc.log = e && *e ? atoi(e) : 0;
        e = getenv("ILLBLEED_D2_MOVE_LOG");
        g_mv2.log = e && *e && *e != '0';
        if (g_lk.log)
            fprintf(stderr, "[d2] look options: toggle %d, right stick %d, dead zone %d%%, curve %.2f, speed %.2f, RB = %s, LB map %d\n",
                    g_hostopt.first_person_toggle, g_hostopt.cam1p_freelook, g_hostopt.look_deadzone,
                    g_hostopt.look_curve / 100.0, g_hostopt.stick_cam_sens / 100.0, hostopt_dcb_names[g_hostopt.map[XB_RB]],
                    g_hostopt.lb_map);
    }
    /* B's press, read every poll (also where the features below return
     * early: the map's B held into play is no new press) */
    {
        int b = !(out->buttons & DC_B_BIT);
        g_mv2.b_press = b && !g_mv2.b_down;
        g_mv2.b_down = b;
    }
    {   /* riding the snowmobile: LB is its mapping (L, the brake) from the next poll (d2_pad_lb_game) */
        uint32_t m = c && c->ram ? game_mode(c) : ~0u;
        g_lb_riding = m != ~0u && (m & MODE_RIDE);
        g_steps = m != ~0u ? d2_pad_steps(c->ram) : 0;
    }
    d2_movie_input(&out->buttons);
    g_esc_game = (g_hostopt.movie_skip && movie_running(holly_raise_count(0, 3))) || g_ff.on ||
                 (g_hostopt.cutscene_ff && c && c->ram && ff_scene(c));
    ff_indicator(c);
    if (hostopt_capture_game()) {   /* our menu open: the game sees an idle pad */
        /* and a key or Start held as it closes is no new press (the Esc or
         * Enter that closed it started the fast-forward: code review D-1) */
        g_ff.esc_prev = g_ff.ent_prev = g_ff.r3_prev = 1;
        g_ff.latched = 1;
        return;
    }
    if (map_item_input(c, out)) return;
    cutscene_input(c, &out->buttons);
    look_input(c, out);
    ofp_input(c, out);
    vf_input(c);
    look_mouse(c);
    aim_input(c, out);
    fc_input(c);
    move_input(c, out);

}

/* after a state load (maple_input_state_loaded): no latch from the old timeline */
/* ---- Settings' Title screen (titlereset.h; game_d2.c title_words) ----
 * D2's soft reset (A+B+X+Y, then Start) takes it back to the title from play
 * (the owner, 0.5.5: and a card save loads from there).  Its state as
 * titlereset's words, from the mode mask *(*0x8C2D1244) (findings d2.md:
 * boot logos 0x5000 / 0x4000, title 0x4200 / 0x200, title menu 0x10001000 /
 * 0x10000000, the insert-disc screen 0xD000 / 0xC000; after the soft reset:
 * 0x200 for a frame (TASK RESET), 0x5000 (the fade in), then 0x4000 at PRESS
 * START BUTTON, ~180 vblanks after the press; 2026-12-16 frame dumps):
 *   mode 0, phase 3 / 4  the title (0x4000; the boot logos look the same) / its
 *                        menu (never pressed: at the title the
 *                        combination may leave the game, as Illbleed's does)
 *   mode 0, phase 0      a fade (0x5000), a reset under way (0x200 alone: the
 *                        game's TASK RESET bit; mask 0)
 *   mode 1               not now: the insert-disc screen, a movie, the memory
 *                        card written in the last 2 s (a save under way)
 *   mode 2               the reset may be pressed */
long long vmu_unit_idle_vbl(int unit);   /* maple_internal.h */
void d2_title_words(sh4_ctx *c, uint32_t *mode, uint32_t *phase) {
    *mode = 0;
    *phase = 0;
    uint32_t p = sh4_read32(c, D2_STATE_PTR);
    if (!in_ram(c, p)) return;
    uint32_t m = sh4_read32(c, p);
    if (m & 0x10000000u) { *phase = 4; return; }
    if (m & 0x8000u) { *mode = 1; return; }   /* the insert-disc screen (0xD000 / 0xC000) */
    if ((m & 0x5000u) == 0x4000u) { *phase = 3; return; }   /* the title (PRESS START BUTTON; the boot logos too) */
    if (m == 0 || (m & 0x4200u)) return;   /* its fade (0x5000), a reset under way (0x200 alone: TASK RESET) */
    long long idle = vmu_unit_idle_vbl(0);
    if (d2_movie_playing() || (idle >= 0 && idle < 120)) { *mode = 1; return; }
    *mode = 2;
}

/* game_d2.c host_at_rest (savestate.c roll_point): the assists' host-side
 * state is what a load leaves (d2_input_state_loaded), so a replay snapshot
 * taken now plays back as recorded: the right-stick camera may be in (its eye
 * is the game's then) but with no offset, ease, hold or pull, no first-person look, no fast-forward, no modern-movement turn or aim */
int d2_host_at_rest(sh4_ctx *c) {
    (void)c;
    if (g_fc.blend || g_fc.hold_vb || g_fc.settle) return 0;
    if (fabsf(g_fc.pull[0]) + fabsf(g_fc.pull[1]) + fabsf(g_fc.pull[2]) > 1e-3f) return 0;
    if (fabsf(g_fc.yaw) > 1e-4f || fabsf(g_fc.pitch) > 1e-4f || fabsf(g_fc.dist) > 1e-4f || fabsf(g_fc.steer) > 1e-4f) return 0;
    if (g_lk.latch || g_lk.mouse || g_lk.forced || g_of.latch || g_of.forced || g_ff.on || g_ff.latched) return 0;
    if (g_mv2.on || g_mv2.qt || g_mv2.hold_view || g_aim.on || g_aim.hold > 0.f) return 0;
    return 1;
}

void d2_input_state_loaded(void) {
    g_lk.latch = 0;
    g_lk.mouse = 0;
    g_lk.m_r = g_lk.m_u = 0.f;
    g_lk.m_vb = 0;
    g_lk.forced = 0;
    g_lk.had_flag = 0;
    g_lk.yprev = 1;   /* a Y held through the load is not a new press */
    g_lk.rs_prev = 0;
    g_lk.fn_vb = ~0ull;
    g_of.latch = g_of.had = 0;
    g_of.forced = 0;
    g_of.yprev = 1;
    g_of.rs_prev = g_of.rs_moved = 0;
    g_vf.rs_prev = g_vf.rs_moved = 0;
    g_fc.active = 0;  /* the loaded state has the game's own eye */
    fc_drop(NULL);
    g_fc.blend = 0;
    g_fc.r3_prev = 0;
    g_fc.r3_toggled = 0;
    g_mv2.on = 0;
    g_mv2.qt = 0;
    g_mv2.b_eat = 0;
    g_mv2.b_down = 1;   /* a B held through the load is not a new press */
    g_mv2.cam_seen = 0;
    g_mv2.cut_v = 0;
    g_mv2.hold_view = 0;
    g_fc.steer = 0.f;
    aim_drop();
    g_scope.vb = 0;
    scope_drop();
    g_aim.hold = 0.f;
    g_aim.actor = 0;
    g_aim.sight_vb = g_aim.lock_vb = 0;
    g_hit.player = 0;
    g_hit.cur = 0;
    memset(g_hit.actor, 0, sizeof g_hit.actor);
    g_hit.random = 0;   /* a fight in the loaded state counts as the story's (stage hits) */
    memset(g_hit.staged, 0, sizeof g_hit.staged);   /* marked again as their code runs */
    swap_cover_load();
    g_dark_vb = 0;
    g_ammo.on = 0;
    ff_stop("state load");
    ff_rate(1);   /* never left faster by a load */
    g_ff.held = g_ff.tap = 0;
    g_ff.tap_latch = 0;
    g_ff.paused = 0;
    g_ff.pause_wait = 0;
    g_ff.latched = 1;   /* a Start held through the load is not a new press */
    g_ff.r3_prev = g_ff.esc_prev = g_ff.ent_prev = 1;   /* nor R3, Esc or Enter */
    if (g_mi.phase != MI_IDLE) mi_stop("stopped (state load)");
    g_mi.aprev = 1;     /* an A held through the load is not a new press */
    g_mi.alatch = 0;
    g_mi.shown = g_mi.back = g_mi.blatch = 0;
    g_mi.lb = 0;
    g_mi.lbb = 0;
    g_mi.lbprev = 1;    /* an LB held through the load is not a new press */
    g_mi.bprev = 1;     /* likewise B */
}

/* ILLBLEED_D2_MODE_LOG=1: the game's mode mask and control word as they change
 * (once a frame, at the per-frame function's entry) */
static int mode_log_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("ILLBLEED_D2_MODE_LOG");
        on = e && *e && *e != '0';
    }
    return on;
}
static void mode_log(sh4_ctx *c) {
    static uint32_t last_mode = ~0u, last_ctl = ~0u;
    if (!mode_log_on() || !c || !c->ram) return;
    uint32_t st = sh4_read32(c, D2_STATE_PTR);
    uint32_t mode = in_ram(c, st) ? sh4_read32(c, st) : ~0u;
    uint32_t ctl = sh4_read32(c, 0x8C3CC5B8u);
    static uint32_t last_staff = ~0u, last_fb = ~0u, last_task = ~0u;
    uint32_t staff = sh4_read32(c, D2_STAFF_RUN), fb = sh4_read32(c, D2_SOUNDFB_RUN);
    uint32_t tb = sh4_read32(c, 0x8C2D0DBCu);
    uint32_t task = in_ram(c, tb) ? sh4_read32(c, tb + 0xCu) : ~0u;   /* the task block's +0xC */
    uint32_t ev = in_ram(c, st) ? sh4_read32(c, st + D2_EVENT_IDX) : ~0u;
    uint32_t area = in_ram(c, st) ? sh4_read32(c, st + D2_AREA_KIND) : ~0u;
    static uint32_t last_area = ~0u;
    if (mode != last_mode || ctl != last_ctl || staff != last_staff || fb != last_fb || task != last_task || area != last_area)
        fprintf(stderr, "[d2] vblank %llu: mode 0x%X control %u staff roll %u sound flashback %u task +0xC 0x%08X area 0x%X event %u\n",
                (unsigned long long)holly_raise_count(0, 3), mode, ctl, staff, fb, task, area, ev);
    last_area = area;
    last_task = task;
    last_mode = mode;
    last_ctl = ctl;
    last_staff = staff;
    last_fb = fb;
}

/* The main loop (0x8C010EFC) calls the per-frame function with the same R15
 * every frame.  A move means a call came back with the stack unbalanced: the
 * loop then reads its saved registers from the wrong words and the stack walks
 * into the vectors at VBR 0x8C00F400 (the 0.2.0 outdoor-fight lock-up: the
 * coroutine restore 0x8C06133C, config/d2/unwinds.txt).  Logged, a few times. */
static void stack_check(sh4_ctx *c) {
    static uint32_t sp;
    static unsigned n;
    if (sp && c->r[15] != sp && n++ < 8)
        fprintf(stderr, "[d2] vblank %llu: the main loop's stack moved: R15 0x%08X -> 0x%08X\n",
                (unsigned long long)holly_raise_count(0, 3), sp, c->r[15]);
    sp = c->r[15];
}

/* ---- the assist "Random encounters: Off" (hostopt cheat_no_encounters) ----
 * D2's random encounters come from one per-frame step check while Laura is
 * on foot outdoors (0x8C0F2374, called from 0x8C0F2A80): if the gate
 * 0x8C0F1BB0 says an encounter may come now (no story flag holds them off, no
 * menu, outdoors), it adds the distance walked this frame to the player's
 * counter (+0x134; +0x138 a second total), and each time the counter has gone
 * a set distance since the last roll (+0xC8, the distance from the area's
 * table) it rolls rand() (0x8C05F4C0) against a chance that grows with the
 * distance (0x8C0F1CD0).  A hit calls 0x8C0F22CC, which zeroes the counter,
 * picks the creatures (0x8C0EDBDE), sets mode bit 0x40000000 and starts the
 * fade into the fight (task 0x8C0F1F6C).
 * The story's own fights do not pass that roll: the fights in scenes are set
 * up by the scene's script (mode 0x20 -> 0x21001), and the script's
 * "fight these creatures here" (0x8C1395A0) puts the group in 0x8C2C3748 and
 * calls 0x8C0F22CC directly, past the step check.  So the assist answers "no"
 * to the gate for the step check's call only (its return address, 0x8C0F2386):
 * no distance gathers, no roll is made, and when the assist is turned back on
 * the counter starts from where it was, not from a long walk.  The gate's other
 * callers (the fight's fade-in task, the script's fight) get the game's own
 * answer. */
#define D2_ENC_GATE    0x8C0F1BB0u   /* 1: a random encounter may come now (exit hook) */
#define D2_ENC_STEP_RA 0x8C0F2386u   /* the step check's call of the gate returns here */
static void enc_gate(sh4_ctx *c) {
    if (!g_hostopt.cheat_no_encounters || c->pr != D2_ENC_STEP_RA || !c->r[0]) return;
    static int said;
    if (!said) {
        said = 1;
        fprintf(stderr, "[d2] vblank %llu: random encounters held off (assist)\n",
                (unsigned long long)holly_raise_count(0, 3));
    }
    c->r[0] = 0;
}

/* ---- Assists "Invincibility" and "One-hit kills" (findings d2.md "Life and
 * damage").  Every hit in a fight, Laura's and the creatures', goes through
 * one function, 0x8C098EE4 (fr4 = the damage): unless 0x8C4C5568 is set, the
 * actor is dead (its +0x10C bit 0x40) or 0x8C0EC630 says no, it takes fr4
 * from the life (a float at +0x1C) of the actor *0x8C4C5404, and at 0 or
 * below it starts the death.  Laura's actor is the one 0x8C09864C copies to
 * 0x8C2D12A0 every frame (her life is then 0x8C2D12B0, what the HUD shows):
 * that hook remembers it.  The entry hook changes only fr4: with
 * Invincibility a hit on Laura takes 0; with One-hit kills a hit on anything
 * else takes its whole life in a random encounter, and in the story's fights
 * (the bosses) one stage of it (stage_damage).  Nothing else is written.
 *
 * Coverage (d2.md "Life and damage: the other ways"): no other code sets the
 * death bit; the game over (mode |= 4) is set only by the creatures' attack
 * interpreter 0x8C0EBB9C after a hit through the wrapper 0x8C098F7E; a
 * creature made of parts passes a part's loss on to its body through this
 * function too (0x8C1632FC, 0x8C14F5EE).  A watch on Laura's life saw no other
 * writer in the opening or the first outdoor fight. */
#define D2_DAMAGE_FN   0x8C098EE4u
#define D2_PLAYER_COPY 0x8C09864Cu
#define D2_ACTOR_PTR   0x8C4C5404u
#define ACTOR_LIFE     0x1Cu
#define ACTOR_MAX_LIFE 0x18u     /* s16: the life the creature was given (its init stores it with the life) */
#define D2_FIGHT_START 0x8C0F22CCu   /* a fight is set up (the step roll's, or a script's) */
#define D2_FIGHT_STEP_RA 0x8C0F2B48u /* ... from the step roll: it tail-calls 0x8C0F22CC, so pr is its caller's */
#define MODE_FIGHT     0x01u

/* the story's fights include the bosses, and a boss's stages are set by its
 * own code when its life falls past a share of the life it was given (seen:
 * 80 %, 65 % and 50 % in the staged creature 0x8C14880E, 50 % in 0x8C15B374;
 * 33 % and 25 % elsewhere).  A hit there takes the actor to just under the
 * next of these marks, so every mark is passed by a hit of its own, frames
 * apart, as a player with a strong weapon would: the boss's code sees each
 * stage.  The last mark's hit kills.  Never less than the game's own damage. */
static const float k_stage_marks[] = {0.80f, 0.65f, 0.50f, 0.33f, 0.25f, 0.f};

static float stage_damage(float life, float max, float dmg) {
    if (!(max > 0.f)) return dmg;   /* no life given to measure the marks by: the game's own hit */
    if (life > max) max = life;
    float target = -1.f;
    for (size_t i = 0; i < sizeof k_stage_marks / sizeof k_stage_marks[0]; i++) {
        float mark = k_stage_marks[i] * max;
        if (mark < life) {   /* the first mark this hit has to pass */
            target = mark > 0.f ? floorf(mark) - 1.f : -1.f;
            break;
        }
    }
    float d = life - target;
    return d > dmg ? d : dmg;
}

/* Which story-fight creatures have stages (0.5.6).  A creature that changes
 * behaviour as its life falls compares its life with a share of the life it
 * was given (+0x18, d2.md "Life and damage").  In the creatures' code
 * (0x8C140000..0x8C1A6000) only ten functions read +0x18 of the current
 * actor (*0x8C4C5404; a static scan for mov.w @(24,Rn), each through that
 * pointer): 0x8C145C58 (life <= given x (1 - K), from the staged creature
 * 0x8C14880E), 0x8C15B374 (0.5), 0x8C1A3420 (0.333) and seven that pass it on
 * (0x8C1489D0, 0x8C14DA4C, 0x8C157CB0, 0x8C159990, 0x8C15DDEC, 0x8C15FF8C,
 * 0x8C165D98).  0x8C1A3420 is in the code all creatures share (past the
 * species' own, 0x8C142EDC..0x8C1945CC) and ordinary creatures run it (the
 * random encounter's 111 and 161 did): a low-life behaviour, not a boss's
 * stages, so it does not count.  The entry hooks of the other nine mark the
 * current actor.  A story fight's creature that is marked, or that was given
 * a life of D2_BIG_LIFE or more (the creatures met so far were given
 * 111..240: a guard for a boss whose stages hang on something else; the
 * test's ILLBLEED_D2_STAGE_LIFE lowers it), takes one stage a hit; any other
 * dies in one hit, as in a random encounter.  Seen: the fight Marcus's
 * lunchbox starts (report-102058: creature 0x8C710200, behaviour 0x8C18E948,
 * given 240; its species' code reads no +0x18) took six stage hits before. */
#define D2_BIG_LIFE 500
static int big_life(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("ILLBLEED_D2_STAGE_LIFE");
        v = e && atoi(e) > 0 ? atoi(e) : D2_BIG_LIFE;
    }
    return v;
}
static int staged_has(uint32_t a) {
    for (int k = 0; k < HIT_ACTORS; k++)
        if (g_hit.staged[k] == a) return 1;
    return 0;
}
static void staged_mark(sh4_ctx *c, uint32_t fn) {
    uint32_t a = sh4_read32(c, D2_ACTOR_PTR);
    if (!in_ram(c, a) || staged_has(a)) return;
    g_hit.staged[g_hit.staged_n++ % HIT_ACTORS] = a;
    fprintf(stderr, "[d2] vblank %llu: actor %08X (life given %d) has stages: its code reads the life it was given (%08X)\n",
            (unsigned long long)holly_raise_count(0, 3), a, (int)(int16_t)sh4_read16(c, a + ACTOR_MAX_LIFE), fn);
}
static void staged_forget(uint32_t a) {
    for (int k = 0; k < HIT_ACTORS; k++)
        if (g_hit.staged[k] == a) g_hit.staged[k] = 0;
}
static const uint32_t k_staged_fns[] = {0x8C145C58u, 0x8C1489D0u, 0x8C14DA4Cu, 0x8C157CB0u, 0x8C159990u,
                                        0x8C15B374u, 0x8C15DDECu, 0x8C15FF8Cu, 0x8C165D98u};

/* 0x8C0F22CC: a fight is being set up; random when the step roll called it */
static void fight_start(sh4_ctx *c) {
    g_hit.random = c->pr == D2_FIGHT_STEP_RA;
    fprintf(stderr, "[d2] vblank %llu: fight set up (%s)\n", (unsigned long long)holly_raise_count(0, 3),
            g_hit.random ? "random encounter" : "the story's");
}

/* per frame: a fight that ends forgets its kind (a fight set up any other way counts as the story's) */
static void fight_frame(sh4_ctx *c) {
    uint32_t m = game_mode(c);
    int in = m != ~0u && (m & MODE_FIGHT);
    if (g_hit.in_fight && !in) g_hit.random = 0;
    g_hit.in_fight = in;
}

static void damage_entry(sh4_ctx *c) {
    g_hit.cur = 0;
    uint32_t a = sh4_read32(c, D2_ACTOR_PTR);
    if (!in_ram(c, a)) return;
    float dmg = c->fr[4].f, life = rdf(c, a + ACTOR_LIFE);
    if (!(dmg > 0.f) || !(life > 0.f)) return;
    int laura = g_hit.player && a == g_hit.player;
    g_hit.note = "";
    if (laura && g_hostopt.cheat_invincible) {
        c->fr[4].f = 0.f;
        g_hit.note = " (invincibility: none taken)";
    } else if (!laura && g_hit.player && g_hostopt.cheat_one_hit_kill) {
        float max = (float)(int16_t)sh4_read16(c, a + ACTOR_MAX_LIFE);
        if (g_hit.random) {
            c->fr[4].f = life + 1.f;
            g_hit.note = " (one-hit kills: all of it)";
        } else if (!staged_has(a) && max < (float)big_life()) {
            c->fr[4].f = life + 1.f;
            g_hit.note = " (one-hit kills, story fight, no stages: all of it)";
        } else {
            c->fr[4].f = stage_damage(life, max, dmg);
            g_hit.note = c->fr[4].f > life ? " (one-hit kills, story fight: the last stage)"
                                           : " (one-hit kills, story fight: one stage)";
        }
    }
    g_hit.cur = a;
    g_hit.dmg = dmg;
    g_hit.before = life;
}

/* the hit's outcome (exit hook): the log, and an enemy's hits counted to its death */
static void damage_exit(sh4_ctx *c) {
    uint32_t a = g_hit.cur;
    g_hit.cur = 0;
    if (!a || sh4_read32(c, D2_ACTOR_PTR) != a) return;
    float after = rdf(c, a + ACTOR_LIFE);
    int laura = a == g_hit.player;
    int took = after < g_hit.before, noted = g_hit.note[0] != 0;
    if (!took && !noted) return;   /* the game did not count it */
    unsigned n = 0;
    if (!laura) {
        int k, free_k = -1;
        for (k = 0; k < HIT_ACTORS && g_hit.actor[k] != a; k++)
            if (free_k < 0 && !g_hit.actor[k]) free_k = k;
        if (k == HIT_ACTORS) {
            k = free_k >= 0 ? free_k : (int)(g_hit.hits % HIT_ACTORS);
            g_hit.actor[k] = a;
            g_hit.count[k] = 0;
        }
        n = took ? ++g_hit.count[k] : g_hit.count[k];
        if (after <= 0.f) {
            g_hit.actor[k] = 0;
            staged_forget(a);   /* its slot may hold another creature later */
        }
    }
    /* a stage hit: which of the six stages (the five marks, then the death) it is in now */
    g_hit.phase_note[0] = 0;
    if (!laura && strstr(g_hit.note, "story fight: ")) {
        float max = (float)(int16_t)sh4_read16(c, a + ACTOR_MAX_LIFE);
        if (max < g_hit.before) max = g_hit.before;
        int marks = (int)(sizeof k_stage_marks / sizeof k_stage_marks[0]), passed = 0;
        for (int i = 0; i < marks - 1; i++)
            if (after < k_stage_marks[i] * max) passed++;
        if (after <= 0.f) passed = marks;
        /* the log only: the on-screen "Phase n/6" of 0.5.6 is gone (the owner, 0.5.7: README explains the stages) */
        snprintf(g_hit.phase_note, sizeof g_hit.phase_note, ", phase %d/%d", passed < marks ? passed + 1 : marks, marks);
    }
    g_hit.hits++;
    if (g_hit.hits > 400) return;
    uint64_t v = holly_raise_count(0, 3);
    if (laura)
        fprintf(stderr, "[d2] vblank %llu: hit %u: Laura, %.1f damage, life %.1f -> %.1f%s\n", (unsigned long long)v, g_hit.hits,
                g_hit.dmg, g_hit.before, after, g_hit.note);
    else
        fprintf(stderr, "[d2] vblank %llu: hit %u: %s %08X (life given %d, behaviour %08X), %.1f damage, life %.1f -> %.1f%s%s%s%u hit%s\n",
                (unsigned long long)v, g_hit.hits, g_hit.player ? "an enemy" : "an actor", a,
                (int)(int16_t)sh4_read16(c, a + ACTOR_MAX_LIFE), sh4_read32(c, a), g_hit.dmg, g_hit.before, after, g_hit.note,
                g_hit.phase_note,
                after <= 0.f ? "; it dies after " : "; ", n, n == 1 ? "" : "s");
}

/* ---- the assist "Infinite ammo" (hostopt cheat_infinite_ammo) ----
 * The inventory 0x8C3C81D0 holds a count per item, -1 while not had.  Items
 * 0..4 are the weapons and their count is what is in the magazine; the table
 * 0x8C070AB0 (20 bytes a weapon, +8) gives its size:
 *   0  15 rounds, refilled for nothing     1  10 rounds, likewise
 *   2  1 shell, from item 0x0C             4  6 rounds, from item 0x0D
 *   3  no magazine: its count is the rounds had
 * so 2, 4 and 3 are the ones that run out (item 6, the hunting rifle, has no
 * count of rounds).  Four functions are all that take or ask for a round:
 * 0x8C04AE86 (a shot: -1 from the weapon 0x8C3C8130), 0x8C04B522 (the reload,
 * r4 = the weapon; r0 = 1 if it loaded), 0x8C04B622 (every weapon's reload,
 * as a fight ends) and 0x8C04B6D2 (may weapon r4 reload / fire again).  With the assist on:
 *  - a reload of 2 or 4 fills the magazine and the spare count is put back
 *    to what it was.  With too few spare, or none, it fills it all the same
 *  - "may it reload" is yes for a 2 or 4 with room and for a 3
 *  - a shot of 3 leaves its count, and at 0 it still fires
 * A shot still empties the magazine and the reload is the game's own, with
 * its animation.  Only weapons the player has (count not -1) are touched, no
 * item is ever given, and no spare count is raised: turned off, the counts
 * are those it was turned on with, and what was picked up since. */
#define D2_INVENTORY    0x8C3C81D0u
#define D2_WEAPON_NOW   0x8C3C8130u
#define D2_MAG_SIZE(w)  (0x8C070AB0u + 0x14u * (w) + 8u)
#define D2_SHOT_FN      0x8C04AE86u
#define D2_RELOAD_FN    0x8C04B522u
#define D2_RELOAD_ALL   0x8C04B622u
#define D2_MAY_RELOAD   0x8C04B6D2u
static int32_t item_rd(sh4_ctx *c, uint32_t id) { return (int32_t)sh4_read32(c, D2_INVENTORY + 4u * id); }
static uint32_t ammo_item(uint32_t w) { return w == 2u ? 0x0Cu : w == 4u ? 0x0Du : 0u; }

static void ammo_entry(sh4_ctx *c, uint32_t fn) {
    g_ammo.on = 0;
    if (!g_hostopt.cheat_infinite_ammo) return;
    g_ammo.on = fn;
    g_ammo.weapon = fn == D2_SHOT_FN ? sh4_read32(c, D2_WEAPON_NOW) : c->r[4];
    for (uint32_t i = 0; i < 2; i++) {
        g_ammo.mag[i] = item_rd(c, 2u + 2u * i);
        g_ammo.spare[i] = item_rd(c, ammo_item(2u + 2u * i));
    }
    g_ammo.stock = item_rd(c, 3);
}

static void ammo_log(const char *what, uint32_t w, int32_t from, int32_t to, int32_t spare) {
    if (g_ammo.said >= 200) return;
    g_ammo.said++;
    fprintf(stderr, "[d2] vblank %llu: infinite ammo: weapon %u %s: %d -> %d, %d spare kept\n",
            (unsigned long long)holly_raise_count(0, 3), w, what, (int)from, (int)to, (int)spare);
}

static void ammo_exit(sh4_ctx *c, uint32_t fn) {
    if (g_ammo.on != fn) return;   /* off as the function started, or a state was loaded inside it */
    g_ammo.on = 0;
    uint32_t w = g_ammo.weapon;
    if (fn == D2_SHOT_FN) {
        if (w != 3u || g_ammo.stock < 0) return;
        sh4_write32(c, D2_INVENTORY + 4u * 3u, (uint32_t)g_ammo.stock);
        c->r[0] = 0;   /* the game's answer for a shot of 3 (-1: nothing to fire) */
        ammo_log("fired", 3, g_ammo.stock, g_ammo.stock, g_ammo.stock);
        return;
    }
    if (fn == D2_MAY_RELOAD) {
        if (w == 3u) c->r[0] = g_ammo.stock >= 0;
        else if (w == 2u || w == 4u) {
            int32_t mag = g_ammo.mag[w == 4u];
            c->r[0] = mag >= 0 && mag != (int32_t)sh4_read32(c, D2_MAG_SIZE(w));
        }
        return;
    }
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t k = 2u + 2u * i;
        int32_t size = (int32_t)sh4_read32(c, D2_MAG_SIZE(k));
        if ((fn == D2_RELOAD_FN && w != k) || g_ammo.mag[i] < 0 || g_ammo.mag[i] == size) continue;
        sh4_write32(c, D2_INVENTORY + 4u * k, (uint32_t)size);
        sh4_write32(c, D2_INVENTORY + 4u * ammo_item(k), (uint32_t)g_ammo.spare[i]);
        if (fn == D2_RELOAD_FN) c->r[0] = 1;
        ammo_log("reloaded", k, g_ammo.mag[i], size, g_ammo.spare[i]);
    }
}

/* ---- Modifier volumes behind the camera (pvr.h pvr_mv_note_clamped).
 * D2's modifier-volume vertex projection (Ninja's njCnkModVertex,
 * 0x8C1E1580; literals 1e-5 / 1e5 at 0x8C1E15F0 / F4) takes a block at r4:
 * +0 the vertex count, +4 the source vertices (x, y, z: 12 bytes each), +8 a
 * cache-line pointer, +12 the output (a store-queue address: the results go
 * straight on), +16..+28 the screen scale x, y and centre x, y.  Each vertex
 * goes through the matrix (FTRV), then x = X sx / w + cx, y = Y sy / w + cy
 * with 1/w = 1e5 when w <= 1e-5: a vertex behind the camera keeps only its
 * view X, Y and lands "at infinity".  The TA never sees the true w, so the
 * entry hook repeats the game's arithmetic (the same matrix and operations,
 * so x, y come out bit for bit as the game will send them) and notes each
 * clamped vertex's true position for the renderer, which can then cut the
 * volume at the camera where it really is: the flashlight beam around the
 * camera in the post-fight pan has its near ring behind the camera, and with
 * that ring clamped the beam broke into dark shards and wedges. */
#define D2_MOD_VERTEX 0x8C1E1580u
static float rdf_(sh4_ctx *c, uint32_t a) { uint32_t u = sh4_read32(c, a); float f; memcpy(&f, &u, 4); return f; }
static uint64_t g_modv_noted;
static void mod_vertex_entry(sh4_ctx *c) {
    uint32_t b = c->r[4];
    if (!in_ram(c, b)) return;
    uint32_t n = sh4_read32(c, b), src = sh4_read32(c, b + 4u);
    if (!n || n > 4096u || !in_ram(c, src) || !in_ram(c, src + 12u * n - 4u)) return;
    const float sx = rdf_(c, b + 16u), sy = rdf_(c, b + 20u), cx = rdf_(c, b + 24u), cy = rdf_(c, b + 28u);
    const float lim = rdf_(c, 0x8C1E15F0u), big = rdf_(c, 0x8C1E15F4u);   /* 1e-5, 1e5 */
    sh4_freg save[4];
    memcpy(save, &c->fr[4], sizeof save);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = src + 12u * i;
        c->fr[4].u = sh4_read32(c, a);
        c->fr[5].u = sh4_read32(c, a + 4u);
        c->fr[6].u = sh4_read32(c, a + 8u);
        c->fr[7].f = 1.f;
        sh4_ftrv(c, 4);
        const float X = c->fr[4].f, Y = c->fr[5].f, w = c->fr[6].f;
        if (w > lim) continue;   /* in front: sent as it is */
        /* the game's order: Y sy, X sx, then times 1/w (1e5), then + centre */
        float y = sh4_fmul(c, sh4_fmul(c, Y, sy), big) + cy;
        float x = sh4_fmul(c, sh4_fmul(c, X, sx), big) + cx;
        if (!isfinite(x) || !isfinite(y) || !isfinite(w)) continue;
        /* the renderer's view X, Y are about 320, 240: x = 320 + X' / w */
        pvr_mv_note_clamped(x, y, (double)X * sx + ((double)cx - 320.0) * w, (double)Y * sy + ((double)cy - 240.0) * w, w);
        g_modv_noted++;
    }
    memcpy(&c->fr[4], save, sizeof save);
}

/* oracle.c sh4rt_hook_exit (config/d2/hooks.txt `exit`): 1 if it was D2's */
int d2_hook_exit(sh4_ctx *c, uint32_t addr) {
    if (g_sh4rt_game != SH4RT_GAME_D2) return 0;
    if (addr == D2_WAIT_VSYNC) {
        framepace_wait_leave(c);
        return 1;
    }
    if (addr == D2_ENC_GATE) {
        enc_gate(c);
        return 1;
    }
    if (addr == D2_DAMAGE_FN) {
        damage_exit(c);
        return 1;
    }
    if (addr == D2_SIGHT_LOCK || addr == D2_SIGHT_STICK || addr == D2_SIGHT_DPAD) {
        aim_sight_exit(c, addr);
        return 1;
    }
    if (addr == D2_SIGHT_PAN) {
        aim_pan_exit(c);
        return 1;
    }
    if (addr == D2_SHOT_FN || addr == D2_RELOAD_FN || addr == D2_RELOAD_ALL || addr == D2_MAY_RELOAD) {
        ammo_exit(c, addr);
        return 1;
    }
    return d2_wide_hook_exit(c, addr);
}

/* ---- Snow footsteps on the pad (hostopt d2_snow_steps) ----
 * Every sound the game starts goes through 0x8C014454 (r4 = the sound id); a
 * footstep is started by the step's sound emitter task 0x8C0EEAE8 (a call at
 * 0x8C0EED48, so pr = 0x8C0EED4C), created per step by the player's
 * animation code.  The id is the ground's: on the snow outdoors one of eight
 * 0x10000035..0x1000003C (picked at random each step), inside the crashed
 * plane 0x10000059..0x1000005C (headless walks from D2_PLANE_OUTSIDE_STATE
 * and D2_PLANE_STATE, 2026-12-16).  Only the snow ids give a pulse.
 * Walking and running are the same player state (0x8C195AF4) with the same
 * ids; the step rate tells them apart: about 33 vblanks between steps at a
 * walk (62 units a step), 20-22 at a run (about 105).  A pulse goes through
 * the game's Jump Pack path (maple_input_rumble: Rumble strength scales it,
 * no host input = no motor), never over the game's own rumble.  Host-side
 * only: the guest is never written. */
#define D2_SOUND_REQ   0x8C014454u
#define D2_STEP_RET    0x8C0EED4Cu   /* pr: the footstep emitter's call */
#define D2_SNOW_STEP0  0x10000035u
#define D2_SNOW_STEP1  0x1000003Cu
#define D2_STEP_RUN_VB 27u           /* fewer vblanks since the last step: a run */
#define D2_STEP_WALK_LEVEL 1
#define D2_STEP_WALK_MS    70u
#define D2_STEP_RUN_LEVEL  2
#define D2_STEP_RUN_MS     45u
void maple_input_rumble(int port, int level /*0..7*/, uint32_t ms);   /* maple_internal.h */
unsigned maple_input_game_rumble_starts(void);
int maple_input_game_rumbling(void);
static struct {
    uint64_t last_vb;
    unsigned ours;   /* maple_input_game_rumble_starts after our last pulse */
    int log;
} g_step = {0, 0, -1};
static void step_sound(sh4_ctx *c) {
    static int lg = -1;
    if (lg < 0) {
        const char *e = getenv("ILLBLEED_D2_SND_LOG");
        lg = e && *e && *e != '0';
        e = getenv("ILLBLEED_RUMBLE_LOG");
        g_step.log = e && *e && *e != '0';
    }
    uint64_t v = holly_raise_count(0, 3);
    if (lg) {
        uint32_t task = sh4_read32(c, D2_PLAYER_TASK), st = sh4_read32(c, D2_STATE_PTR);
        fprintf(stderr, "[d2] snd %llu id %08X pr %08X pl %08X mask %X kind %u pst %08X pos %.0f %.0f %.0f\n",
                (unsigned long long)v, c->r[4], c->pr, task, in_ram(c, st) ? sh4_read32(c, st) : 0,
                in_ram(c, st) ? sh4_read32(c, st + 8) : 0, in_ram(c, task) ? sh4_read32(c, task) : 0, rdf(c, 0x8C2D12C4u),
                rdf(c, 0x8C2D12C8u), rdf(c, 0x8C2D12CCu));
    }
    if (c->pr != D2_STEP_RET || c->r[4] < D2_SNOW_STEP0 || c->r[4] > D2_SNOW_STEP1) return;
    uint64_t gap = v > g_step.last_vb ? v - g_step.last_vb : ~0ull;
    g_step.last_vb = v;
    if (!g_hostopt.d2_snow_steps || g_hostopt.rumble <= 0) return;
    if (maple_input_game_rumbling() && maple_input_game_rumble_starts() != g_step.ours) return;   /* the game's own */
    int run = gap < D2_STEP_RUN_VB;
    int level = run ? D2_STEP_RUN_LEVEL : D2_STEP_WALK_LEVEL;
    uint32_t ms = run ? D2_STEP_RUN_MS : D2_STEP_WALK_MS;
    if (g_step.log)
        fprintf(stderr, "[d2] vblank %llu: snow step (%s, %s): rumble level %d for %u ms\n", (unsigned long long)v,
                run ? "run" : "walk", gap == ~0ull || gap > 600 ? "the first" : "after a step", level, ms);
    maple_input_rumble(0, level, ms);
    g_step.ours = maple_input_game_rumble_starts();
}
/* oracle.c sh4rt_hook: 1 if the hook was D2's */
int d2_hook(sh4_ctx *c, uint32_t addr) {
    if (g_sh4rt_game != SH4RT_GAME_D2) return 0;
    if (addr == D2_WAIT_VSYNC) {
        framepace_wait_enter(c);
        return 1;
    }
    if (addr == D2_SOUND_REQ) {
        step_sound(c);
        return 1;
    }
    if (addr == D2_MOD_VERTEX) {
        mod_vertex_entry(c);
        return 1;
    }
    if (addr == D2_CHANGE_DISC_SCREEN) {
        change_disc_screen(c);
        return 1;
    }
    if (addr == D2_LOOK_FN) {
        g_lk.fn_vb = holly_raise_count(0, 3);
        return 1;
    }
    if (addr == D2_SCOPE_FN) {
        scope_entry(c);
        return 1;
    }
    if (addr == D2_STREAM_PLAYS) {
        if (c->pr == D2_DARK_VOICE_RA) g_dark_vb = holly_raise_count(0, 3) + 1u;
        return 1;
    }
    if (addr == D2_SHOT_FN || addr == D2_RELOAD_FN || addr == D2_RELOAD_ALL || addr == D2_MAY_RELOAD) {
        ammo_entry(c, addr);
        return 1;
    }
    if (addr == D2_DAMAGE_FN) {
        damage_entry(c);
        return 1;
    }
    if (addr == D2_FIGHT_START) {
        fight_start(c);
        return 1;
    }
    for (size_t i = 0; i < sizeof k_staged_fns / sizeof k_staged_fns[0]; i++)
        if (addr == k_staged_fns[i]) {
            staged_mark(c, addr);
            return 1;
        }
    if (addr == D2_PLAYER_COPY) {
        uint32_t a = sh4_read32(c, D2_ACTOR_PTR);
        if (in_ram(c, a)) g_hit.player = a;
        return 1;
    }
    if (addr == D2_ADXF_OPEN_NAME) {
        ff_adxf(c);
        return 1;
    }
    if (addr == D2_ADXT_START_AFS) {
        ff_adx(c);
        return 1;
    }
    if (addr == D2_VIEW_FN) {
        fc_view(c);
        return 1;
    }
    if (addr == D2_CAM_MODE_SET) {
        fc_mode_change(c);
        return 1;
    }
    if (addr == D2_CAM_ZONE) {
        fc_zone(c);
        return 1;
    }
    if (addr == D2_FRAME_FN) {
        stack_check(c);
        fc_restore(c);
        fc_ride_trace(c);
        mode_log(c);
        fight_frame(c);
        ff_frame(c);
        d2_wide_frame(c);
        return 1;
    }
    if (d2_wide_hook(c, addr)) return 1;
    if (addr == D2_MOVIE_TASK) {
        movie_task();
        return 1;
    }
    if (addr == D2_MOVIE_STATUS) {
        movie_status(c);
        return 1;
    }
    return 0;
}
