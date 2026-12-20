/* The Visual Memory filesystem on a 128 KiB card image (pure functions, no
 * I/O; vmucards.c and the tests use them).
 *
 * Layout (all words little-endian), from the system block (255):
 *   0x00 16 x 0x55, 0x46 FAT block, 0x48 FAT blocks, 0x4A directory block
 *   (the first; the directory runs downwards), 0x4C directory blocks,
 *   0x50 user blocks (0 .. n-1 hold files).
 *   FAT: one u16 per block: 0xFFFC free, 0xFFFA the last block of a chain,
 *   else the next block.
 *   Directory entry (32 bytes): 0x00 type (0x00 none, 0x33 data, 0xCC game),
 *   0x01 copy protect, 0x02 first block, 0x04 name (12 bytes, space padded),
 *   0x10 BCD time (century, year, month, day, hour, minute, second, weekday),
 *   0x18 size in blocks, 0x1A header offset in blocks (game files 1).
 *   A file's VMS header (at its header offset): 0x00 VM description (16),
 *   0x10 DC description (32), 0x30 application (16), 0x40 icons, 0x42
 *   animation speed, 0x44 eyecatch type, 0x46 CRC, 0x48 data length, then
 *   the palette at 0x60 and the icons (512 bytes each) from 0x80.
 */
#ifndef VMUFS_H
#define VMUFS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VMUFS_BLOCK   512u
#define VMUFS_BLOCKS  256u
#define VMUFS_IMAGE   (VMUFS_BLOCK * VMUFS_BLOCKS)
#define VMUFS_FREE    0xFFFCu
#define VMUFS_LAST    0xFFFAu
#define VMUFS_T_DATA  0x33
#define VMUFS_T_GAME  0xCC

typedef struct {
    int dir_index;                   /* entry number in the directory (0 = the first) */
    int type;                        /* VMUFS_T_DATA / VMUFS_T_GAME / other */
    int copy_protect;
    int first_block, blocks, header_off;
    char name[13];                   /* trailing spaces removed */
    int year, month, day, hour, minute, second;   /* from the BCD time (0 if unset) */
    char desc_vm[17], desc_dc[33];   /* the VMS header's descriptions, trimmed (empty if none) */
} vmufs_file;

/* 0 when the image is a sound filesystem: the system block's mark and
 * geometry, the directory's chain, every file's chain (in range, as long as
 * its size, no block shared, no loop).  Else -1 and why. */
int vmufs_check(const uint8_t *img, char *why, size_t cap);

/* the files, in directory order; returns how many (at most max) or -1 when
 * the image is not a filesystem */
int vmufs_list(const uint8_t *img, vmufs_file *out, int max);

/* free blocks in the user area; -1 when the image is not a filesystem */
int vmufs_free_blocks(const uint8_t *img);
int vmufs_user_blocks(const uint8_t *img);

/* the file's bytes in chain order (header included), at most cap; returns
 * the count, or -1 on a broken chain */
long vmufs_read_file(const uint8_t *img, const vmufs_file *f, uint8_t *out, size_t cap);

/* delete the file named name (exact, case-sensitive as stored): its FAT
 * chain freed, its directory entry cleared, then the image checked again.
 * 0 on success; -1 (and why) when it is not there or the result would not
 * be a sound filesystem (the image is then left as it was). */
int vmufs_delete(uint8_t *img, const char *name, char *why, size_t cap);

/* ---- Illbleed's save (ILLBLEED.SAV, data after a 1-icon VMS header):
 * "ILLBLEED" (8 bytes), u8 used[3] at 8, u8 character[3] at 0x0C (the
 * progress struct's +0x2F; 1 = Eriko), u32 stage id[3] at 0x10 (+0x1C),
 * s32 money[3] at 0x28 (+0x18), then the three 0x3B0-byte progress
 * structs (0x8C1A394C) from 0x70 (FUN_8C01D764). */
typedef struct {
    int used;
    int character;
    uint32_t stage;
    int32_t money;
} vmufs_ib_slot;
#define VMUFS_IB_SLOTS 3
/* 1 when f is Illbleed's save and out[] was filled */
int vmufs_illbleed_slots(const uint8_t *img, const vmufs_file *f, vmufs_ib_slot out[VMUFS_IB_SLOTS]);
/* where a stage id is, for people: "the souvenir-photo studio", "an attraction (area HM01A)" */
const char *vmufs_illbleed_area(uint32_t stage, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
