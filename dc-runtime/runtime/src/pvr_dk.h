/* pvr_dk.h -- deko3d on the Switch (pvr_dk.c; docs/PORTABILITY.md step 6) */
#ifndef PVR_DK_H
#define PVR_DK_H
#include <stdint.h>
#include "pvr.h"

/* presents the picture (0xAARRGGBB, w x h) at the next vsync: 4:3, centred,
 * 1080p docked / 720p handheld.  1 = presented (or nothing to present); 0 =
 * deko3d is not available, the caller presents some other way. */
int pvr_dk_present(const uint32_t *argb, int w, int h);

/* draws the render list at native size into rgba (frame.width x height,
 * RGBA8 bytes as pvr_backend.render); 0 on failure */
int pvr_dk_render(const pvr_rlist *rl, uint32_t *rgba);
/* ILLBLEED_DK_CHECK=n: every n-th render also drawn with deko3d and compared
 * with the software renderer's picture (logged; dumped with ILLBLEED_DUMP_FRAMES) */
void pvr_dk_check(const pvr_rlist *rl, const uint32_t *soft_rgba);

#endif
