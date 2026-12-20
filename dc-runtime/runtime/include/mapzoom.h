/* Zoom for the game's in-game map (option map_zoom, Enhanced).
 *
 * Illbleed's map (Y in play: event lock 0x8C1A41E8 == 3, pause screen
 * 0x8C1A41EC == 6; VISITOR STATUS > MAP: screen 5) is drawn by sub_8C074FB4,
 * which places every point as  screen = (point - player) * s + scroll +
 * (320, 288)  with s read each frame from the code literal 0x8C075148 (0.6f).
 * The same s scales the scroll limit; the routine culls triangles outside
 * its window (160..480 x 160..416) after placing them, and the player marker
 * and arrows have a fixed size (findings skill illbleed.md, "The in-game
 * map's draw routine").  There is no zoom in the game: L, R and X do nothing
 * on the map.
 *
 * With the option on, on the map L (LT / LB by default) zooms out and R
 * (RT / RB) zooms in, a full trigger doubling or halving in 45 vblanks;
 * both together go back to the game's scale; passing the game's scale stops
 * there until the trigger is let go.  The mouse wheel zooms too (one notch:
 * 2^(1/3); the wheel is bound to nothing, and reaches the map whether or
 * not the cursor is captured).
 * The range is 0.25x..4x.  L / R are kept from the game while it shows the
 * map (it ignores them there) and until released, so a trigger held as the
 * map closes is not the camera's L.
 *
 * The zoom is the game's own: the literal is set to 0.6 * zoom while the map
 * is up and is 0.6 at every other time (put back as the map's fade-out ends,
 * when the screen number changes).  So the game places, culls and clamps at
 * that scale.  One guest word differs while zoomed; a state saved then holds
 * it, and loading such a state takes its zoom on the map, or puts 0.6 back
 * off the map or with the option off (one word compared per poll; nothing is
 * written while it is 0.6).  With the option off the pad is unchanged.
 *
 * mapzoom_step is the input logic (unit-tested in runtime/tests/
 * test_mapzoom.c); mapzoom_poll applies it to port A's reading and writes
 * the literal (maple_input.c). */
#ifndef MAPZOOM_H
#define MAPZOOM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MZ_EVENT_LOCK  0x8C1A41E8u
#define MZ_SCREEN      0x8C1A41ECu
#define MZ_SCREEN_MAP  6u            /* Y in play */
#define MZ_SCREEN_MENU_MAP 5u        /* VISITOR STATUS > MAP */
#define MZ_SCALE_LIT   0x8C075148u   /* sub_8C074FB4's scale literal */
#define MZ_SCALE_GAME  0x3F19999Au   /* 0.6f */

#define MAPZOOM_MIN 0.25f
#define MAPZOOM_MAX 4.0f
#define MZ_TRIG_ON  64     /* a trigger past a quarter is held */
#define MZ_TRIG_OFF 16     /* and let go below this */
#define MZ_DOUBLE_VB 45.f  /* a full trigger doubles / halves the zoom in 45 vblanks */
#define MZ_WHEEL_STEP 1.2599210f   /* one wheel notch: 2^(1/3) */

typedef struct {
    float zoom;          /* 1 = the game's scale */
    int l_eat, r_eat;    /* a trigger kept from the game until released */
    int latch;           /* both held, or stopped at 1x: no change until both are let go */
} mapzoom;

/* one pad reading: map = the map is up; lt / rt the triggers (zeroed while
 * kept from the game); dt vblanks since the last reading (1..4); wheel in
 * notches (positive: zoom in).  Returns 1 if the zoom changed. */
int mapzoom_step(mapzoom *m, int map, uint8_t *lt, uint8_t *rt, unsigned dt, float wheel);
/* the literal's bits for a zoom (MZ_SCALE_GAME at 1) */
uint32_t mapzoom_literal(float zoom);
/* the map's screens */
int mapzoom_is_map(uint32_t lock, uint32_t screen);

/* ---- the mouse pans the map (mappan_poll; always on: a mouse feature) ----
 *
 * The game scrolls the map digitally: sub_8C074FB4 tests the held direction
 * bits 0x8C1A4E80 (0x10 up, 0x20 down, 0x40 left, 0x80 right: the D-pad, and
 * the stick past its per-axis dead zone of 20 as 8-way bits, sub_8C05E726)
 * and moves the scroll (screen pixels, independent of the scale) by 8 *
 * *(0x8C1A4E60) a frame: one speed, whatever the tilt.  Right / down
 * subtract (the view moves right / down).  It then clamps the scroll to the
 * map's extent (+0x20..+0x2C of the struct, times the scale) every frame it
 * is not re-centring.  So a stick fed from the mouse could not follow it;
 * the mouse moves the scroll itself, before the game's frame: sens / 80
 * screen pixels per count (0.5 at the default 40), the same direction as the
 * stick (mouse right = the view moves right), and the game's own clamp
 * holds it inside the map.  Only once the map has faded in (the game reads
 * the directions and clamps only then: alpha 255, MP_FADE), not while the
 * game re-centres (+0x42 set) and not while a direction is held on the pad
 * or keys (the pad wins).  The counts are dropped in each of these cases.
 *
 * The right button's Back (kbm_pause_mouse) closes the map at once: the
 * game's B on a scrolled map only starts a re-centre, and a mouse-panned map
 * is nearly always scrolled, so on its press the scroll is set to 0 (as the
 * re-centre would end) and the B closes. */
#define MP_SCROLL_X   0x8C1AF5D8u   /* float, struct 0x8C1AF5A8 + 0x30 */
#define MP_SCROLL_Y   0x8C1AF5DCu   /* + 0x34 */
#define MP_RECENTRE   0x8C1AF5EAu   /* s16 + 0x42: the game is re-centring */
#define MP_FADE       0x8C1A520Cu   /* float 0..1: the map's fade; it scrolls and clamps at 1 only */
#define MP_STICK_DEAD 20            /* the game's per-axis dead zone (0x8C1A4FAA) */
#define MP_DIR_BITS   0xF0u         /* Dreamcast D-pad up / down / left / right */
#define MP_PX_PER_SENS (1.f / 80.f)

/* the map takes its scroll input: its alpha min(255, (int)(fade * 255)) is
 * 255 (sub_8C074FB4 skips the directions and the clamp otherwise) */
int mappan_map_live(float fade);
/* pressed: Dreamcast bits, 1 = pressed; jx, jy: the stick bytes */
int mappan_pad_dir(uint32_t pressed, uint8_t jx, uint8_t jy);
/* moves the scroll by the counts; returns 1 if it moved (not with pad_dir) */
int mappan_step(float *sx, float *sy, float dx, float dy, int sens, int pad_dir);

struct sh4_ctx;
/* port A's condition after the button mapping (maple_input.c) */
void mapzoom_poll(struct sh4_ctx *c, uint8_t *lt, uint8_t *rt, uint64_t vblank);
void mappan_poll(struct sh4_ctx *c, uint32_t pressed, uint8_t jx, uint8_t jy, uint64_t vblank);
void mapzoom_state_loaded(void);
float mapzoom_current(void);   /* the zoom (tests, the log) */

#ifdef __cplusplus
}
#endif

#endif
