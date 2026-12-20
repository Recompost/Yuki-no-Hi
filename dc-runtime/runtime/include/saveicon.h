/* The game's own VMU save icon (the one setup turns into illbleed.exe's
 * icon, tools/setup/vmuicon.c), read at start-up from the player's
 * 1ST_READ.BIN for the quick save / load indicator (overlay.cpp).  Nothing
 * of it is in the repository or the release: it is located in the boot file
 * on the player's PC each run, as setup does. */
#ifndef STILLBLEED_SAVEICON_H
#define STILLBLEED_SAVEICON_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* reads the boot file at path and keeps its icon (frame 0) as 32x32 RGBA;
 * 0 on success, else -1 (logged: the indicator falls back to the text toast) */
int saveicon_load_boot(const char *path);
/* games other than Illbleed (D2): the palette and frame-0 offsets in the boot
 * file from the save code's VMS header description (saveicon.c); 0 or -1 */
int saveicon_locate_vms(const uint8_t *bin, size_t n, size_t *pal_off, size_t *bmp_off, char *why, size_t wcap);
/* the icon, 32x32 RGBA rows top first, or NULL when it was not found */
const uint8_t *saveicon_rgba(void);
/* nearest-neighbour scale of a 32x32 RGBA icon to size x size RGBA */
void saveicon_scale(const uint8_t rgba32[32 * 32 * 4], int size, uint8_t *out);
/* a .ico (16, 32, 48 and 256 px, BMP images with alpha) of a 32x32 RGBA
 * icon: malloc'd (free()), or NULL */
uint8_t *saveicon_make_ico(const uint8_t rgba32[32 * 32 * 4], size_t *len);
/* <game exe> --write-icon <out.ico> [<1ST_READ.BIN>]: the icon of the boot
 * file (the player's own) to out; 0, else 1 (logged).  The shortcut icon of
 * a package, made from the local disc at package time, never committed. */
int saveicon_write_ico(const char *boot, const char *out);

#ifdef __cplusplus
}
#endif

#endif
