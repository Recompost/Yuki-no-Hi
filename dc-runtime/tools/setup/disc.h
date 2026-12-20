/* The player's disc: IP.BIN identity, the ISO 9660 file list of the
 * high-density area, files streamed out of the image (discimg.h). */
#ifndef STILLBLEED_SETUP_DISC_H
#define STILLBLEED_SETUP_DISC_H

#include "discimg.h"

typedef struct {
    char hardware[17];   /* "SEGA SEGAKATANA" */
    char maker[17];
    char product[11];    /* "T46001N" (trimmed) */
    char version[7];     /* "V1.002" */
    char date[9];        /* "20010321" */
    char area[9];        /* "U" etc. */
    char boot[17];       /* "1ST_READ.BIN" */
    char title[129];
    char device[17];     /* "8075 GD-ROM1/4": the disc number of a set at 0x2B, of 0x2D */
} ip_info;

/* 0, or -1 with a player-readable reason (no GD-ROM data track, no IP.BIN) */
int disc_read_ip(discimg *d, ip_info *ip, char *err, size_t cap);

typedef struct {
    char *path;          /* "AMAZON/MANATEE.DRV" (no ;1) */
    uint32_t fad;        /* first sector */
    uint32_t size;       /* bytes */
} iso_file;

/* every file of the high-density area's ISO 9660 tree, sorted by path */
int disc_list_files(discimg *d, iso_file **out, int *n, char *err, size_t cap);
void disc_free_files(iso_file *f, int n);
const iso_file *disc_find(const iso_file *f, int n, const char *path);   /* case-insensitive */

/* streams a file: cb gets each chunk in order (return non-zero to stop) */
int disc_stream(discimg *d, const iso_file *f, int (*cb)(void *u, const uint8_t *p, size_t n), void *u);

#endif
