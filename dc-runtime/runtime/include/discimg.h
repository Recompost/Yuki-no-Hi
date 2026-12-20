/* Disc images read in place: .gdi (+ track files), .cue/.bin (Redump's
 * GD-ROM layout included) and .chd (MAME's compressed format, via libchdr).
 *
 * One interface for the runtime's GD-ROM (gdrom.c) and the installer
 * (tools/setup): open an image, list its tracks, read sectors by FAD.  No
 * track is ever copied; the player's files are only opened for reading.
 *
 * Addressing is by FAD (frame address = LBA + 150), the unit of the GD-ROM
 * drive and the BIOS.  A GD-ROM's high-density area starts at LBA 45000
 * (FAD 45150); its first track is track 3.
 *
 * Plain C, no runtime dependencies (tools/setup builds this file on its own).
 * Paths are UTF-8 (or the ANSI code page, as Windows' argv gives them). */
#ifndef DISCIMG_H
#define DISCIMG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISCIMG_MAX_TRACKS 99
#define DISCIMG_HD_START_LBA 45000u

typedef struct {
    int num;            /* track number, 1-99 */
    uint32_t fad;       /* FAD of the track's first sector (INDEX 01) */
    uint32_t nsect;     /* sectors stored from fad on */
    int is_data;        /* 1 = data track, 0 = audio */
    int sector_size;    /* bytes per stored sector: 2352, 2336 or 2048 */
} discimg_track;

typedef struct discimg discimg;

/* Opens an image by its extension (.gdi, .cue, .chd; a CHD is also
 * recognised by its signature).  NULL on failure, with a one-line reason in
 * err (may be NULL). */
discimg *discimg_open(const char *path, char *err, size_t errcap);
void discimg_close(discimg *d);

const char *discimg_kind(const discimg *d);      /* "gdi", "cue" or "chd" */
int discimg_track_count(const discimg *d);
const discimg_track *discimg_track_at(const discimg *d, int idx);   /* 0-based */
/* the files holding the sectors (track files, or the .chd itself) */
int discimg_file_count(const discimg *d);
const char *discimg_file_path(const discimg *d, int i);
/* index of the track holding fad, -1 if none */
int discimg_track_index(const discimg *d, uint32_t fad);

/* Reads count sectors from fad.  raw = 0: the 2048 user bytes of each data
 * sector (audio sectors fail); raw = 1: each sector as 2352 bytes (the whole
 * stored sector, zero-padded if stored smaller; audio as little-endian PCM).
 * 0 on success, -1 on failure. */
int discimg_read(discimg *d, uint32_t fad, uint32_t count, uint8_t *dst, int raw);

/* Why the last discimg_read failed (0 after one that succeeded):
 *   RANGE    outside every track, or a cooked read of an audio track
 *   IO       a file of the image could not be opened or read (moved, a drive
 *            not connected or failing): nothing is known about the bytes, and
 *            the next read tries again
 *   DAMAGED  read, but wrong: a chunk of the installed game data fails its
 *            CRC-32, or a CHD hunk does not decompress */
enum { DISCIMG_ERR_NONE = 0, DISCIMG_ERR_RANGE = 1, DISCIMG_ERR_IO = 2, DISCIMG_ERR_DAMAGED = 3 };
int discimg_last_error(const discimg *d);

/* Host time of discimg_read's parts, summed over every image since the last
 * discimg_times_take (which clears them): the installed data's first-read
 * checks (file read, CRC-32), the image file reads (fseek + fread, or CHD
 * hunk decodes) and the copy out.  Ticks of QueryPerformanceCounter (0
 * elsewhere).  The runtime's slow-read line uses them (gdrom.c). */
typedef struct {
    int64_t check_io, check_crc, read_io, copy;
    uint32_t chunks, runs;   /* data chunks checked, file reads / CHD hunks */
} discimg_times;
void discimg_times_take(discimg_times *out);

/* fopen for UTF-8 paths on Windows (falls back to the ANSI code page when the
 * text is not UTF-8); plain fopen elsewhere. */
FILE *discimg_fopen(const char *path, const char *mode);

#ifdef __cplusplus
}
#endif
#endif
