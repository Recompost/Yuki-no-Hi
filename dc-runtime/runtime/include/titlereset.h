/* The game's title screens and Settings' "Title screen" (return to title).
 *
 * Title state (Illbleed USA; findings skill illbleed.md "Title screens and
 * the soft reset").  Two guest words tell the title screens apart from
 * everything else:
 *   TR_MODE  s16 0x8C1A4FA8, the game mode: 0 boot, movies and title;
 *            2 play (park and attractions); 3 the intro story after NEW
 *            GAME; 4 the memory card / OPTIONS screens; 7 the bonus minigame.
 *   TR_PHASE u32 0x8C1A5C30, the title's phase: 0 the "Michael Reynold's
 *            Virtual Horror Land" card (also 0 before the title: movies);
 *            1-2 the logo coming in (presses ignored); 3 PRESS START
 *            BUTTON (only Start goes on); 4 the NEW GAME / LOAD GAME /
 *            OPTIONS menu (A or Start select); 6 NEW GAME picked; 7 a
 *            screen past the title.  It is not cleared afterwards: in play
 *            it keeps its last value (7 in every save state looked at).
 * The title screens are mode 0 with phase 3 (PRESS START) or 4 (the menu):
 * title_screen_from.
 *
 * Soft reset.  The Dreamcast pad's reset (hold A+B+X+Y, press Start) takes
 * Illbleed back to PRESS START (mode 0, phase 3, about 90 vblanks later)
 * from play (park, attractions, a boss fight, the true ending's cut-scene
 * and final boss, the finale), VISITOR STATUS, the map, the intro story
 * (mode 3), the LOAD GAME and OPTIONS screens (mode 4) and the bonus
 * minigame (mode 7); also from the title menu and the "Could not perform
 * autoload." message.  During the boot movies (mode 1), the real-time
 * intro, the logo and PRESS START (mode 0) it makes the game's main
 * function return, which is the Dreamcast's way back to its own menu: the
 * game calls syBtExit and STILLBLEED ends ("[hle] game requested BIOS
 * menu").  So the option is offered only in modes 2, 3, 4 and 7.
 * "Title screen" in Settings presses that combination through the pad
 * input path (maple_input.c, port A) as a player does: A+B+X+Y for
 * TR_HOLD vblanks, then Start with them for TR_HOLD, then nothing for
 * TR_GAP, repeated until the game mode turns 0 (the reset has begun) or
 * TR_TIMEOUT vblanks have passed (then a toast: "Can't return to the title
 * here").  Once the reset has begun the pad stays idle until the title is
 * up (at most TR_SETTLE vblanks).  While it runs the player's own input is
 * not passed to the game.  Nothing is written to guest memory, and with no
 * request nothing at all changes (the golden hashes are the same).
 *
 * The state machine (tr_*) is pure and unit-tested (test_titlereset); the
 * titlereset_* functions read guest RAM, log and show the toasts. */
#ifndef TITLERESET_H
#define TITLERESET_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_MODE  0x8C1A4FA8u   /* s16: 0 boot / title, 2 play, 3 intro story, 4 card UI / OPTIONS, 7 minigame */
#define TR_PHASE 0x8C1A5C30u   /* u32: the title's phase (3 PRESS START, 4 menu; stale after the title) */

enum { TITLE_NONE, TITLE_PRESS_START, TITLE_MENU };
/* mode: the s16 at TR_MODE (sign-extended or not); phase: the u32 at TR_PHASE */
int title_screen_from(uint32_t mode, uint32_t phase);

/* Dreamcast buttons, pressed = 1 (input_script.h's INS_* bits) */
#define TR_DC_B     (1u << 1)
#define TR_DC_A     (1u << 2)
#define TR_DC_START (1u << 3)
#define TR_DC_Y     (1u << 9)
#define TR_DC_X     (1u << 10)
#define TR_DC_ABXY  (TR_DC_A | TR_DC_B | TR_DC_X | TR_DC_Y)

#define TR_HOLD    12    /* vblanks of A+B+X+Y, then as many with Start as well */
#define TR_GAP     16    /* vblanks of nothing before the next try */
#define TR_TIMEOUT 360   /* vblanks (6 s) of tries before giving up */
#define TR_SETTLE  600   /* vblanks after the reset began to wait for the title */

enum { TR_IDLE, TR_PRESSING, TR_RESETTING };
enum { TR_EV_NONE, TR_EV_BEGUN, TR_EV_DONE, TR_EV_FAILED, TR_EV_LATE };
/* why the option cannot be used now (tr_unavailable) */
enum { TR_OK, TR_AT_TITLE, TR_BUSY };

typedef struct {
    int state;          /* TR_IDLE / TR_PRESSING / TR_RESETTING */
    uint64_t t0;        /* the vblank the request started */
    uint64_t begun;     /* the vblank the mode turned 0 */
    int tries;          /* combinations pressed so far (the log) */
} titlereset;

/* the option's availability: mode 0 is the boot sequence or the title
 * already (nothing to return from) */
int tr_unavailable(const titlereset *t, uint32_t mode);
/* starts pressing at vblank v (only when tr_unavailable says TR_OK) */
void tr_begin(titlereset *t, uint64_t v);
/* the pad at vblank v while it runs: returns 1 and sets *buttons (pressed =
 * 1) when the game's pad is replaced (idle stick and triggers), 0 when the
 * player's pad goes through */
int tr_pad(const titlereset *t, uint64_t v, uint32_t *buttons);
/* once per vblank with the game's state: returns a TR_EV_* */
int tr_vblank(titlereset *t, uint64_t v, uint32_t mode, uint32_t phase);
void tr_cancel(titlereset *t);

/* ---- the running game (titlereset.c) ---- */
struct sh4_ctx;
/* the title screen the game is on now (TITLE_*), from guest RAM */
int titlereset_screen(struct sh4_ctx *c);
/* TR_OK, TR_AT_TITLE or TR_BUSY for the guest now */
int titlereset_unavailable(struct sh4_ctx *c);
/* Settings confirmed "Return to the title screen?" (overlay.cpp) */
void titlereset_request(struct sh4_ctx *c);
/* overlay_vblank: advances the presses, logs, the toast on failure */
void titlereset_vblank(struct sh4_ctx *c);
/* maple_input.c, port A, after everything else touched the pad (before the
 * recorder): the combination replaces the pad while it runs */
void titlereset_poll(uint16_t *buttons_active_low, uint8_t *lt, uint8_t *rt, uint8_t *x, uint8_t *y);
/* a state load: a reset in progress belongs to the old timeline */
void titlereset_state_loaded(void);
int titlereset_running(void);

#ifdef __cplusplus
}
#endif
#endif
