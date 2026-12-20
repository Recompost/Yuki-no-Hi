/* Quick-save pictures and labels (qsmeta.c): each quick save gets a sidecar
 * file "<state>.thumb" next to it (quicksave.ilbstate.thumb,
 * quicksave.1.ilbstate.thumb, ...) with a small picture of the game frame the
 * save was asked for on (never the menu: the presenter draws the overlay over
 * the picture, the picture itself has none), the area the player was in
 * (gamedesc.h game_area_name) and when it was made.  The quick menu's Quick
 * load list shows them.
 *
 * When: the picture and the area are taken when the quick save is asked for
 * (sh4rt_ss_request: F5, the quick menu, the script's `savestate quick`), on
 * the emulation thread; the save's safe point attaches them to the save
 * (its vblank and cycle), and the save writer thread writes the sidecar after
 * the state, so the emulation never waits for it.  The backups' sidecars are
 * renamed with the states (sh4rt_ss_rotate_backups).  A sidecar whose vblank
 * and cycle are not its state's (a rename that failed, a state from before
 * sidecars) is not shown (qs_meta_read).
 *
 * File: "SBQTHMB1", u32 w, u32 h, u64 vblank, u64 cycles, i64 time (Unix
 * seconds, UTC), char area[64], then w*h RGB bytes, rows top to bottom.  A
 * picture the size of 0 x 0 means none (video off). */
#ifndef QSMETA_H
#define QSMETA_H

#include <stddef.h>
#include <stdint.h>

#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QS_THUMB_W 384   /* 16:9, twice the quick menu's 1080p size (176 x 99) */
#define QS_THUMB_H 216

typedef struct {
    uint64_t vblank, cycles;    /* the state's (its header) */
    int64_t time;               /* Unix seconds (UTC) */
    char area[64];              /* "" unknown */
    uint32_t w, h;              /* QS_THUMB_W x QS_THUMB_H, or 0 x 0: no picture */
    uint32_t px[QS_THUMB_W * QS_THUMB_H];   /* 0xFFRRGGBB */
} qs_meta;

/* sh4rt_ss_request (a quick save): the picture and the area now, held until
 * the save takes them; a later request replaces them */
void qs_meta_capture(sh4_ctx *c);
/* the save's safe point: what qs_meta_capture took (NULL if nothing), with
 * vblank and cycles set; the caller frees it */
qs_meta *qs_meta_take(uint64_t vblank, uint64_t cycles);
/* "<state>.thumb" */
void qs_meta_path(const char *state_path, char *out, size_t cap);
/* the writer thread, after the state is in place: the sidecar (m NULL:
 * removes an old one, so no other save's picture is left beside the state).
 * 1 written */
int qs_meta_write(const char *state_path, const qs_meta *m);
/* the sidecar of state_path, checked against the state's header; 1 read */
int qs_meta_read(const char *state_path, qs_meta *m);

/* pvr_display.c: the picture presented last (the GPU's, else the software
 * renderer's, else the scan-out), cropped to 16:9 at its centre and reduced
 * to w x h (0xFFRRGGBB); 0 when there is none */
int pvr_thumb_grab(uint32_t *argb, int w, int h);
/* savestate.c: a state file's vblank and cycle (its header); 1 when the file
 * is a save state */
int sh4rt_ss_peek(const char *path, uint64_t *vblank, uint64_t *cycles);

#ifdef __cplusplus
}
#endif
#endif
