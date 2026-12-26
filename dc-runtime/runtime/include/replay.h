/* Bug-report replay: the host input the game was given since a save state
 * (on disk, or a snapshot kept in memory), so a report can be played again
 * from that state up to the moment of the report (runtime/src/replay.c).
 *
 * The tape.  Every value the host hands to guest-visible code (the port A
 * pad after its source, the keys, mouse, wheel and map pan read by the
 * games' assists, the right stick and R3 for the cameras, whether a menu of
 * ours holds the pad, the RTC and the memory card's clock) goes through
 * replay_tape(channel, value).  While recording (always: a compare and,
 * when the value changed, one ring entry) it returns the value; while a
 * replay plays it returns the recorded one instead.  Entries are keyed by
 * the channel's own call count, so several polls in one vblank (the game
 * reads the pad more than once) are each replayed as they were.  The ring
 * holds RP_RING changes; each save state written (save_file) or loaded
 * (apply_and_run) marks a base: its path, vblank and cycle count, the
 * call counts and the values then.  So does each snapshot the emulation
 * keeps in memory (savestate.c roll_point: every
 * ILLBLEED_REPLAY_SNAPSHOT_SECONDS, 60, of play, the newest two), so a report
 * long after the last save or load still has a replay.  The last RP_BASES
 * bases are kept; a load starts the list again.  Only the emulation thread
 * calls these.
 *
 * A bug report (bugreport.c) takes the tape from the newest base at least
 * RP_LEAD (30 s) before the report, else the oldest usable one; usable: at
 * most ILLBLEED_BUGREPORT_REPLAY_MINUTES (10) old, the ring still reaching
 * it, a snapshot still kept, a file not saved over by a later base.  The
 * report's worker writes replay.txt beside the state: a file's copy (checked
 * with sh4rt_ss_peek: same vblank and cycles) or the snapshot coded as F5's
 * (sh4rt_ss_roll_write), as replay-base.ilbstate.
 *
 * ILLBLEED_REPLAY=<report folder> plays it: the state is loaded
 * (ILLBLEED_LOADSTATE), the settings are the report's settings.txt (copied
 * to a scratch folder as its illbleed.ini; ILLBLEED_REPLAY_INI=<file> for
 * another), the memory cards, save states and reports go to that scratch
 * folder (%TEMP%\<product>-replay) unless set, and every taped value comes
 * from replay.txt until the report's vblank.  There the log says whether
 * every entry was used where it was recorded (same vblank), a state hash
 * "replay_end" is printed (statehash.c), and a headless run (or
 * ILLBLEED_REPLAY_EXIT=1) exits; with a window the host input takes over.
 *
 * "In step to the end" compares the input's calls only, not the guest's RAM:
 * a replay whose RAM differs can say it.  A memory card still out at the base
 * (maple.c maple_card_out, after a quick load) is on the tape as
 * `# card_out <A> <B> <C> <D>`, the DMAs left per port, only when not all 0.
 *
 * Not on the tape: a guest-changing setting changed between the base and the
 * report (the replay uses the report's settings throughout), the Settings
 * screen's actions that write the guest (cheats applied at once, a disc
 * change, Illbleed's soft reset), and an input script's pokes and RAM
 * waits (scripts are tests).  replay.txt says so. */
#ifndef REPLAY_H
#define REPLAY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RP_PAD,          /* port A after its source (script or host), before the assists: maple_cond packed */
    RP_CAPTURE,      /* g_hostopt_capture as guest-visible code reads it (hostopt_capture_game) */
    RP_RECENTRE,     /* hostopt_recentre_inject */
    RP_KEY,          /* kbm_key_held */
    RP_MOUSE,        /* kbm_mouse_delta: two floats */
    RP_PAN,          /* kbm_map_pan_take: two floats */
    RP_WHEEL,        /* kbm_wheel_take: a float */
    RP_RECENTRE_KEY, /* kbm_recentre_held */
    RP_CAM_STICK,    /* the right-stick camera's stick (freecam.c stick): x, y floats */
    RP_CAM_BUTTONS,  /* ... its R3 / LT / connected bits and the R3 click request */
    RP_RTC,          /* aica.c rtc_now */
    RP_VMU_TIME,     /* maple_vmu.c vmu_time */
    RP_GAME0,        /* a game's own host reads (D2: R3 for the fast-forward) */
    RP_GAME1,        /* (D2: the right stick for the look, x / y floats) */
    RP_GAME2,        /* (D2: its R3) */
    RP_GAME3,        /* (D2: the LB press of lb_map: the map) */
    RP_COUNT
};

#define RP_RING (1u << 18)   /* changes kept: 6 MiB, allocated at the first change */

int replay_playing(void);
int replay_loading(void);   /* 1 while a replay's own state is being loaded (the tape is read, not started) */
uint64_t replay_tape(int ch, uint64_t live);
/* two floats on one channel */
void replay_tape_f2(int ch, float *a, float *b);
/* main.c, before hostopt_init: ILLBLEED_REPLAY */
void replay_init(void);
/* savestate.c: a state taken (save_file, on the emulation thread) / applied */
void replay_base_saved(const char *path, uint64_t vblank, uint64_t cycles);
void replay_base_loaded(const char *path, uint64_t vblank, uint64_t cycles);
/* savestate.c roll_point: a snapshot kept in memory (no file) as a base */
void replay_base_snapshot(uint64_t vblank, uint64_t cycles);
/* savestate.c roll_point: 1 when no input changed for quiet_vb vblanks and the pad, sticks and keys are at
 * rest (a snapshot then holds no host-side assist state the tape would miss) */
int replay_input_quiet(uint32_t quiet_vb);
/* maple_input.c, at each port A poll: the end of a replay */
void replay_poll(void *c, uint64_t v);

/* bugreport.c: on the emulation thread, a copy of the tape from the newest
 * base to vblank now (NULL when there is none or it is too old: *why says
 * why); on the report's worker, the base state's path, vblank and cycles
 * (to check the file with sh4rt_ss_peek and copy it) and replay.txt */
typedef struct replay_snap replay_snap;
replay_snap *replay_snap_take(uint64_t now, char *why, size_t why_cap);
const char *replay_snap_base(const replay_snap *s, uint64_t *vblank, uint64_t *cycles);
uint64_t replay_snap_changes(const replay_snap *s);
/* the base is a snapshot in memory: lent to the report (savestate.h sh4rt_ss_roll_write; returned by
 * replay_snap_free), else NULL (a state file: replay_snap_base's path) */
void *replay_snap_snapshot(const replay_snap *s);
char *replay_snap_text(const replay_snap *s, const char *product);   /* malloc'd */
void replay_snap_free(replay_snap *s);

/* The picture's aspect: widescreen changes what the game computes (the
 * projection), so a replay plays at the recorded aspect, never this display's
 * (aspect "auto" headless followed the primary display's mode).  The tape's
 * "aspect" line (since Yuki no Hi 0.5.9: the aspect at the tape's base, code
 * review D2-3 #4; a change after it is counted per vblank and
 * said in the tape's header and the log, not replayed; older reports:
 * system.txt's Renderer line, the report's aspect) becomes ILLBLEED_ASPECT
 * unless that is set.  spec: a menu ratio
 * ("16:9") when the factor is one exactly, else "x<factor>" (pvr_rlist.c) */
void replay_aspect_spec(float wide, char *out, size_t cap);
int replay_aspect_from_system(const char *system_txt, char *out, size_t cap);   /* 0: none there */
const char *replay_tape_aspect(void);   /* the loaded tape's aspect line, "" without */

/* tests (test_replay.c): the tape without the game */
void replay_test_reset(void);
int replay_test_load(const char *text, char *err, size_t cap);   /* plays from the text's base */

#ifdef __cplusplus
}
#endif
#endif
