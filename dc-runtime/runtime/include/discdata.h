/* The installed game data: a sector-exact copy of the player's disc in one
 * file of our own format (game\data\illbleed.sbd), written by the installer
 * from their .gdi, .cue/.bin or .chd, and read by discimg.c like any other
 * image (kind "data").  The game reads sectors by FAD as before: nothing is
 * extracted as loose files and no file system is emulated.
 *
 * Layout (little-endian):
 *   0     header, DISCDATA_HEADER bytes:
 *           "STBLDATA", version, ntracks, chunk size, data offset and size,
 *           total sectors, the CRC-32 table's offset and count, the SHA-256
 *           of the data region, the source image's kind, a CRC-32 of the
 *           table and of the header itself, then the track table (number,
 *           FAD, sectors, data/audio, stored sector size, first sector)
 *   4096  CRC-32 of every DISCDATA_CHUNK sectors of the data region
 *   data  every stored sector of every track, in track order, each as the
 *         2352 bytes discimg_read(raw = 1) gives for the source image (the
 *         whole sector; zero-padded when the source stores 2048 or 2336;
 *         audio as little-endian PCM)
 *
 * Reads through this file are byte-identical to reads through the source
 * image, raw and cooked: the stored sector is the source's raw read, and the
 * cooked read takes the same user bytes (by the stored sector size) from it.
 * Each chunk is checked against its CRC-32 the first time it is read; a
 * damaged chunk fails the read with a message naming the fix. */
#ifndef DISCDATA_H
#define DISCDATA_H

#include <stddef.h>
#include <stdint.h>

#include "discimg.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DISCDATA_MAGIC "STBLDATA"
#define DISCDATA_VERSION 1u
#define DISCDATA_HEADER 4096u
#define DISCDATA_SECTOR 2352u
#define DISCDATA_CHUNK 16u            /* sectors per CRC-32 */
#define DISCDATA_NAME "illbleed.sbd"  /* in game\data */

typedef struct {
    int32_t num;
    uint32_t fad;
    uint32_t nsect;
    int32_t is_data;
    int32_t sector_size;   /* the source's stored size (cooked reads skip by it) */
    uint32_t pad;
    uint64_t first;        /* index of the track's first sector in the data region */
} discdata_track;

typedef struct {
    uint32_t version, ntracks, chunk, nchunks;
    uint64_t data_offset, data_bytes, total_sectors, crc_offset;
    uint8_t sha256[32];
    char kind[8];
    discdata_track tracks[DISCIMG_MAX_TRACKS];
} discdata_header;

/* 1 when the file starts with the magic (does not validate the rest) */
int discdata_is(const char *path);

/* Reads and checks the header and the CRC table (magic, version, header and
 * table CRCs, the file's length, the track table).  0 ok; else -1 and a
 * reason.  crc_out (may be NULL): the table, malloc'd, nchunks entries. */
int discdata_read_header(const char *path, discdata_header *h, uint32_t **crc_out, char *err, size_t cap);

/* progress: done / total bytes; return non-zero to cancel */
typedef int (*discdata_progress)(void *user, uint64_t done, uint64_t total);

/* Writes src's every stored sector to out_path (the caller writes to a
 * temporary name and renames).  0 ok; -1 failure, -2 cancelled (out_path is
 * removed in both cases).  sha_hex: the data region's SHA-256. */
int discdata_write(discimg *src, const char *out_path, discdata_progress cb, void *user, char sha_hex[65],
                   char *err, size_t cap);

/* Reads the whole file back: the header, every chunk's CRC-32 and the
 * data's SHA-256 against the header.  0 ok, -1 damaged (reason in err),
 * -2 cancelled.  sha_hex (may be NULL): the SHA-256 found. */
int discdata_verify(const char *path, discdata_progress cb, void *user, char sha_hex[65], char *err, size_t cap);

/* bytes a data file of src takes (to check free space first) */
uint64_t discdata_size_for(const discimg *src);

/* CRC-32 (IEEE, reflected 0xEDB88320) and a small SHA-256 for the format */
uint32_t discdata_crc32(uint32_t crc, const void *p, size_t n);
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } discdata_sha;
void discdata_sha_init(discdata_sha *s);
void discdata_sha_update(discdata_sha *s, const void *p, size_t n);
void discdata_sha_final(discdata_sha *s, uint8_t out[32]);

#ifdef __cplusplus
}
#endif
#endif
