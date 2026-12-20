/* IP.BIN and the ISO 9660 tree of a GD-ROM's high-density area (disc.h).
 *
 * IP.BIN is the first 16 sectors of the high-density data track (FAD 45150):
 * hardware id at 0x00, maker 0x10, device info 0x20, area symbols 0x30,
 * product number 0x40 (10), version 0x4A (6), release date 0x50 (8), boot
 * file 0x60 (16), title 0x80 (128).  The primary volume descriptor is ISO
 * sector 16 of the same track; directory extents are absolute LBAs, so a
 * file's FAD is its extent + 150. */
#include "disc.h"
#include "util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define HD_FAD (DISCIMG_HD_START_LBA + 150u)

static void field(char *dst, const uint8_t *src, size_t n) {
    memcpy(dst, src, n);
    dst[n] = 0;
    while (n && (dst[n - 1] == ' ' || dst[n - 1] == 0)) dst[--n] = 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)dst[i] < 0x20 || (unsigned char)dst[i] > 0x7E) dst[i] = '?';
}

int disc_read_ip(discimg *d, ip_info *ip, char *err, size_t cap) {
    memset(ip, 0, sizeof *ip);
    int ti = discimg_track_index(d, HD_FAD);
    const discimg_track *t = discimg_track_at(d, ti);
    if (!t || t->fad != HD_FAD || !t->is_data) {
        snprintf(err, cap, "This image has no GD-ROM high-density data track (LBA 45000): it is not a "
                           "Dreamcast GD-ROM image.");
        return -1;
    }
    uint8_t s[2048];
    if (discimg_read(d, HD_FAD, 1, s, 0)) {
        snprintf(err, cap, "The image could not be read at its first data sector.");
        return -1;
    }
    field(ip->hardware, s + 0x00, 16);
    field(ip->maker, s + 0x10, 16);
    field(ip->area, s + 0x30, 8);
    field(ip->product, s + 0x40, 10);
    field(ip->version, s + 0x4A, 6);
    field(ip->date, s + 0x50, 8);
    field(ip->boot, s + 0x60, 16);
    field(ip->title, s + 0x80, 128);
    field(ip->device, s + 0x20, 16);
    if (strcmp(ip->hardware, "SEGA SEGAKATANA")) {
        snprintf(err, cap, "This is not a Dreamcast disc image (no SEGA SEGAKATANA header).");
        return -1;
    }
    return 0;
}

static int cmp_files(const void *a, const void *b) {
    return strcmp(((const iso_file *)a)->path, ((const iso_file *)b)->path);
}

/* visited: every directory extent read so far (a directory that points back
 * at itself or an ancestor would otherwise recurse to the depth limit, and two
 * such records per level make that exponential) */
typedef struct { iso_file *v; int n, cap; uint32_t *dirs; int ndirs, dcap; uint64_t dir_bytes; } flist;
/* Bounds for a hostile image (review round 2 N13: 4096 directories of up to
 * 64 MiB each could make setup read 256 GiB).  Illbleed has a handful of
 * directories; its largest (AMAZON, ~2,360 files) is about 120 KB. */
#define MAX_DIRS 512
#define MAX_DIR_BYTES (4u * 1024 * 1024)
#define MAX_ALL_DIR_BYTES (32ull * 1024 * 1024)
#define MAX_FILES 200000

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static int walk(discimg *d, uint32_t lba, uint32_t size, const char *prefix, flist *out, int depth) {
    if (depth > 16 || size > MAX_DIR_BYTES) return -1;
    out->dir_bytes += size;
    if (out->dir_bytes > MAX_ALL_DIR_BYTES) return -1;
    for (int i = 0; i < out->ndirs; i++)
        if (out->dirs[i] == lba) return -1;   /* a loop (or a directory listed twice) */
    if (out->ndirs >= MAX_DIRS) return -1;
    if (out->ndirs == out->dcap) {
        out->dcap = out->dcap ? out->dcap * 2 : 64;
        uint32_t *nd = (uint32_t *)realloc(out->dirs, sizeof(uint32_t) * (size_t)out->dcap);
        if (!nd) return -1;
        out->dirs = nd;
    }
    out->dirs[out->ndirs++] = lba;
    uint32_t nsec = (size + 2047) / 2048;
    uint8_t *buf = (uint8_t *)malloc((size_t)nsec * 2048);
    if (!buf) return -1;
    if (discimg_read(d, lba + 150u, nsec, buf, 0)) { free(buf); return -1; }
    int r = 0;
    for (uint32_t off = 0; off < nsec * 2048u && !r;) {
        uint8_t len = buf[off];
        if (len == 0) {  /* records never cross a sector: skip to the next one */
            off = (off / 2048 + 1) * 2048;
            continue;
        }
        if (off + len > nsec * 2048u || len < 34) break;
        const uint8_t *rec = buf + off;
        uint32_t ext = le32(rec + 2), dlen = le32(rec + 10);
        uint8_t flags = rec[25], nl = rec[32];
        const char *name = (const char *)rec + 33;
        if (33u + nl > len) { r = -1; break; }   /* the name runs past its record */
        off += len;
        if (nl == 1 && (name[0] == 0 || name[0] == 1)) continue;   /* . and .. */
        char nm[256];
        size_t k = 0;
        for (; k < nl && k < sizeof nm - 1 && name[k] != ';'; k++) nm[k] = name[k];
        nm[k] = 0;
        if (k && nm[k - 1] == '.') nm[k - 1] = 0;   /* "NAME." with no extension */
        char *path = *prefix ? xprintf("%s/%s", prefix, nm) : xstrdup(nm);
        if (flags & 2) {
            r = walk(d, ext, dlen, path, out, depth + 1);
            free(path);
        } else {
            if (out->n >= MAX_FILES) { free(path); r = -1; break; }
            if (out->n == out->cap) {
                out->cap = out->cap ? out->cap * 2 : 512;
                out->v = (iso_file *)realloc(out->v, sizeof(iso_file) * (size_t)out->cap);
                if (!out->v) abort();
            }
            out->v[out->n].path = path;
            out->v[out->n].fad = ext + 150u;
            out->v[out->n].size = dlen;
            out->n++;
        }
    }
    free(buf);
    return r;
}

int disc_list_files(discimg *d, iso_file **out, int *n, char *err, size_t cap) {
    uint8_t pvd[2048];
    *out = NULL;
    *n = 0;
    if (discimg_read(d, HD_FAD + 16, 1, pvd, 0) || pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5)) {
        snprintf(err, cap, "The image has no readable ISO 9660 file system in its high-density area.");
        return -1;
    }
    const uint8_t *root = pvd + 156;
    flist l = {0};
    if (walk(d, le32(root + 2), le32(root + 10), "", &l, 0)) {
        snprintf(err, cap, "The image's file system could not be read (a damaged or incomplete image).");
        disc_free_files(l.v, l.n);
        free(l.dirs);
        return -1;
    }
    free(l.dirs);
    qsort(l.v, (size_t)l.n, sizeof *l.v, cmp_files);
    *out = l.v;
    *n = l.n;
    return 0;
}

void disc_free_files(iso_file *f, int n) {
    for (int i = 0; i < n; i++) free(f[i].path);
    free(f);
}

const iso_file *disc_find(const iso_file *f, int n, const char *path) {
    for (int i = 0; i < n; i++)
        if (!_stricmp(f[i].path, path)) return &f[i];
    return NULL;
}

int disc_stream(discimg *d, const iso_file *f, int (*cb)(void *u, const uint8_t *p, size_t n), void *u) {
    enum { CHUNK = 256 };
    static uint8_t buf[CHUNK * 2048];
    uint32_t left = f->size, fad = f->fad;
    while (left) {
        uint32_t want = (left + 2047) / 2048;
        if (want > CHUNK) want = CHUNK;
        if (discimg_read(d, fad, want, buf, 0)) return -1;
        size_t bytes = (size_t)want * 2048;
        if (bytes > left) bytes = left;
        if (cb(u, buf, bytes)) return -2;
        left -= (uint32_t)bytes;
        fad += want;
    }
    return 0;
}
