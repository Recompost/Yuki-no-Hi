/* D2 widescreen (d2_wide.c): the guest side of the widescreen policy in
 * pvr.h ("Widescreen") for D2's Ninja build, and the cutscene zoom. */
#pragma once
#include <stdint.h>
#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* d2_game.c d2_hook / d2_hook_exit: 1 if addr was one of d2_wide's hooks */
int d2_wide_hook(sh4_ctx *c, uint32_t addr);
int d2_wide_hook_exit(sh4_ctx *c, uint32_t addr);
void d2_wide_frame(sh4_ctx *c);   /* the per-frame function's entry: the factor brought up to date */

/* d2_game.c: a Sofdec movie is playing.  pvr_display.c draws such a frame
 * as a screen-space frame (pvr_set_screen_frame): the movie picture is 2D,
 * 4:3 in the centre at any aspect. */
int d2_movie_playing(void);
/* d2_game.c: Esc is the game's now (the movie skip, the cutscene fast-forward):
 * the quick menu does not open on it (gamedesc.h game_esc_for_game) */
int d2_esc_for_game(void);

/* pvr_rlist.c: an exact-flat strip at 1/w z is one of the 2D layers Ninja's
 * 2D functions drew in the last few vblanks (D2 only; 0 otherwise) */
int d2_wide_2d_layer(float z);

/* pvr_display.c pvr_start_render: the render about to be built.  Returns the
 * cutscene zoom for it (1 = none): the 4:3 picture scaled by that about the
 * centre (pvr_set_zoom). */
float d2_wide_render_zoom(void);
/* pvr_display.c pvr_start_render: 1 while the rifle's scope is drawn (D2
 * only): the render is black outside the 4:3 centre (pvr_set_pillar) */
int d2_wide_pillar(void);

/* save states (pvr_display_state_io, the fields Illbleed's widescreen patch
 * uses, so the layout is the same): the factor applied to the guest's
 * projection, whether it is known and the value written */
void d2_wide_state_get(float *applied, int32_t *known, float *written);
void d2_wide_state_loaded(sh4_ctx *c, float applied, int32_t known, float written);

#ifdef __cplusplus
}
#endif
