/* The pad's Back button (Xbox View / Back, Steam Deck View).  The Dreamcast
 * pad has no such button, so the game never sees it; STILLBLEED uses it for
 * two host shortcuts (padcombo.c, no host calls: unit-tested by
 * runtime/tests/test_padcombo.c):
 *
 *  - Back pressed alone opens the quick menu (1.1.0; before, the Settings
 *    screen) or closes the open menu
 *    at once, on the PRESS (v0.7.15: on the release it felt laggy).  If
 *    another button or trigger goes down while that Back is still held, the
 *    press was a chord after all (Steam Input, Windows' own controller
 *    shortcuts, Back + L): PADC_CHORD, and the overlay closes the menu it
 *    just opened, with no side effects, and lets the chord through (Back +
 *    RB / LB: a quick save / load when pad_quick_chord is on; padc_quick_chord).
 *    Back pressed with another button already held opens nothing.  The
 *    release does nothing, so a held Back never re-opens anything.
 *  (Until v0.7.28 Back held + L five times toggled developer mode; that is
 *  now only a switch in Settings > Help, advanced options; owner's call.)
 *
 * L never reaches the game while Back is held, nor after Back is let go
 * until L is released too (padc_l_blocked): in the game L re-centres the
 * camera, so a Back + L chord (Steam Input, a shortcut) does not move it.
 *
 * R3 (the right stick clicked in; the Dreamcast pad has no such button and
 * it is unmapped by default) re-centres the camera as L does: padc_r3_step
 * reports a click when R3 is let go, unless the click was spoiled (Back held
 * at any moment of it: a chord, as for any button; a menu open; the right
 * stick pushed meanwhile: RS + stick is the free camera's nearer/farther).
 * The overlay hands a click to freecam_recentre_request (freecam.c). */
#ifndef PADCOMBO_H
#define PADCOMBO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PADC_XI_BACK     0x0020u   /* XINPUT_GAMEPAD_BACK */
#define PADC_XI_LB       0x0100u   /* XINPUT_GAMEPAD_LEFT_SHOULDER */
#define PADC_XI_RB       0x0200u   /* XINPUT_GAMEPAD_RIGHT_SHOULDER */
#define PADC_XI_RS       0x0080u   /* XINPUT_GAMEPAD_RIGHT_THUMB (R3) */
#define PADC_TRIG_OTHER  30        /* a trigger past this while Back is held is "another button"
                                      (XINPUT_GAMEPAD_TRIGGER_THRESHOLD); sticks never count */

enum { PADC_NONE = 0, PADC_SETTINGS = 1, PADC_CHORD = 3 };

typedef struct {
    int back;              /* Back down at the last step */
    int other;             /* something else was down while Back was held */
} padc_state;

/* One pad reading (XInput buttons, triggers 0..255).  Returns PADC_SETTINGS
 * on a clean Back press (nothing else held), PADC_CHORD when something else
 * then goes down while that Back is still held (once per hold), else
 * PADC_NONE. */
int padc_step(padc_state *s, uint16_t xi, uint8_t lt, uint8_t rt);
/* The quick save / load chord (hostopt pad_quick_chord, off by default):
 * called with the reading that made padc_step return PADC_CHORD.  Back + RB
 * alone (Back pressed first, so the clean Back press has opened the quick
 * menu, which the chord closes again) is PADC_QSAVE, Back + LB alone
 * PADC_QLOAD; anything else held with them (a trigger, a face button, both
 * shoulders) is an ordinary chord (PADC_NONE).  Steam Input's own chords use
 * the Steam / guide button, never Back + a shoulder alone. */
enum { PADC_QSAVE = 1, PADC_QLOAD = 2 };
int padc_quick_chord(uint16_t xi, uint8_t lt, uint8_t rt);
/* The pad is gone (unplugged, battery, XInput failed): forget what was held
 * without acting.  A Back still held when it comes back is not a fresh press:
 * it has to be released first. */
void padc_disconnected(padc_state *s);

/* The game-side filter: 1 while L (LT and LB) must be withheld from the game.
 * *blocked is the filter's state (start at 0). */
int padc_l_blocked(int *blocked, uint16_t xi, uint8_t lt);

/* R3 as the camera re-centre (see the top).  One reading per vblank: xi the
 * XInput buttons, moved = the right stick is past its dead zone, blocked = R3
 * must not re-centre now (a menu open, R3 mapped to a Dreamcast button).
 * Returns 1 once, at the release of a clean click. */
typedef struct {
    int down;      /* R3 down at the last reading */
    int spoiled;   /* this hold of R3 is not a re-centre */
} padc_r3_state;
int padc_r3_step(padc_r3_state *s, uint16_t xi, int moved, int blocked);
/* the pad is gone: an R3 still held when it comes back is not a click */
void padc_r3_disconnected(padc_r3_state *s);

#ifdef __cplusplus
}
#endif
#endif
