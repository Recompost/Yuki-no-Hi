/* The game's VMU save icon, taken from the player's own 1ST_READ.BIN at
 * install time and turned into a Windows .ico for the built illbleed.exe.
 * Nothing here holds game data: the icon is located and converted on the
 * player's PC and never shipped (make_release checks the package).
 *
 * A Dreamcast VMS file icon is a 16-entry palette (ARGB4444, little-endian,
 * 32 bytes) and one 32x32 4-bit bitmap per animation frame (512 bytes, two
 * pixels a byte, the high nibble the left pixel).  Illbleed keeps the palette
 * and its single frame together in 1ST_READ.BIN, directly in front of the
 * save file's name "ILLBLEED.SAV", and the save code loads both addresses
 * from one literal pool (findings: illbleed.md, "Save/load"). */
#ifndef STILLBLEED_VMUICON_H
#define STILLBLEED_VMUICON_H

#include <stddef.h>
#include <stdint.h>

#define VMUICON_PAL_BYTES 32
#define VMUICON_FRAME_BYTES 512
#define VMUICON_BYTES (VMUICON_PAL_BYTES + VMUICON_FRAME_BYTES)
#define VMUICON_LOAD_ADDR 0x8C010000u   /* where the boot file is loaded */

/* Finds the icon (palette + frame 0) in a boot file: the one "ILLBLEED.SAV\0"
 * with the palette and bitmap right in front of it, confirmed by a literal
 * pool holding the palette's and the bitmap's addresses (load_addr + offset,
 * then + 0x20) next to each other.  0 and *off on success; else -1 and a
 * reason in why. */
int vmuicon_locate(const uint8_t *bin, size_t n, uint32_t load_addr, size_t *off, char *why, size_t whycap);
/* The same for another save file name (save_name, without its NUL; the
 * product's PRODUCT_SAVE_NAME): vmuicon_locate is this with "ILLBLEED.SAV". */
int vmuicon_locate_name(const uint8_t *bin, size_t n, uint32_t load_addr, const char *save_name, size_t *off, char *why,
                        size_t whycap);
/* A game that keeps its icon away from any save name (D2; PRODUCT_ICON_VMS):
 * the palette and frame-0 offsets from the save code's VMS header
 * descriptions (palette pointer, bitmap pointer, icon count 1-3, animation
 * speed 1-60, eyecatch type 0-3; 4-aligned), the pair the most save files use
 * (at least two, no tie).  The palette and the frame need not be adjacent. */
int vmuicon_locate_vms(const uint8_t *bin, size_t n, uint32_t load_addr, size_t *pal_off, size_t *bmp_off, char *why,
                       size_t whycap);

/* The sizes of the .ico, in its directory's order */
#define VMUICON_NSIZES 7
extern const int vmuicon_sizes[VMUICON_NSIZES];   /* 16, 24, 32, 48, 64, 128, 256 */

/* One 32x32 frame to RGBA (row 0 at the top): palette entry alpha 0..15
 * becomes 0..255. */
void vmuicon_to_rgba(const uint8_t pal[VMUICON_PAL_BYTES], const uint8_t frame[VMUICON_FRAME_BYTES],
                     uint8_t rgba[32 * 32 * 4]);

/* Nearest-neighbour scale of a 32x32 RGBA picture to size x size. */
void vmuicon_scale(const uint8_t rgba32[32 * 32 * 4], int size, uint8_t *out);

/* icon = palette followed by frames (nframes >= 1; frame 0 is used).  The
 * .ico holds every size of vmuicon_sizes, nearest-neighbour: 32-bit BMP with
 * an AND mask up to 64, PNG for 128 and 256.  Returns a malloc'd file
 * (free()) and its length, or NULL. */
uint8_t *vmuicon_make_ico(const uint8_t *icon, int nframes, size_t *len);

/* The same from a 32x32 RGBA picture, at the given sizes (1..256, at most
 * VMUICON_MAX_SIZES of them, in that order).  Built with VMUICON_NO_PNG (the
 * runtime: no deflate) every image is a BMP, 256 included. */
#define VMUICON_MAX_SIZES 16
uint8_t *vmuicon_make_ico_rgba(const uint8_t rgba32[32 * 32 * 4], const int *sizes, int nsizes, size_t *len);

#endif
