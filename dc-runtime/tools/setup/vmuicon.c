/* The game's VMU save icon to a Windows .ico (see vmuicon.h).  Pure C; the
 * PNG entries use miniz's PNG writer (MIT, already in the installer). */
#include "vmuicon.h"

/* VMUICON_NO_PNG: every .ico image is a BMP, never a PNG (the runtime,
 * runtime/src/saveicon.c, whose miniz has no deflate) */
#ifndef VMUICON_NO_PNG
#include "miniz.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const int vmuicon_sizes[VMUICON_NSIZES] = {16, 24, 32, 48, 64, 128, 256};

static const char SAVE_NAME[] = "ILLBLEED.SAV";   /* followed by its NUL: vmuicon_locate's (Illbleed's) */

static uint32_t vmuicon_rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* the icon in front of the name at `at`: code loads its palette and bitmap
 * addresses from one literal pool, and it looks like an icon */
static int vmuicon_icon_before(const uint8_t *bin, size_t n, uint32_t load_addr, size_t at) {
    if (at < VMUICON_BYTES) return 0;
    size_t cand = at - VMUICON_BYTES;
    uint32_t pal = load_addr + (uint32_t)cand, bmp = pal + VMUICON_PAL_BYTES;
    int pool = 0;
    for (size_t i = 0; i + 8 <= n && !pool; i += 4)   /* SH-4 literal pools are 4-aligned */
        pool = vmuicon_rd32(bin + i) == pal && vmuicon_rd32(bin + i + 4) == bmp;
    if (!pool) return 0;
    /* a bitmap of one colour is no icon, nor an all-zero palette */
    int used = 0, seen[16] = {0};
    for (int i = 0; i < VMUICON_FRAME_BYTES; i++) {
        uint8_t b = bin[cand + VMUICON_PAL_BYTES + i];
        used += !seen[b >> 4]++;
        used += !seen[b & 15]++;
    }
    int palnz = 0;
    for (int i = 0; i < VMUICON_PAL_BYTES; i++) palnz |= bin[cand + i];
    return used >= 2 && palnz;
}

int vmuicon_locate_name(const uint8_t *bin, size_t n, uint32_t load_addr, const char *save_name, size_t *off, char *why,
                        size_t whycap) {
    if (!save_name || !*save_name) {
        snprintf(why, whycap, "no save file name to look for");
        return -1;
    }
    const size_t nl = strlen(save_name) + 1;   /* with the NUL */
    /* the name is also in the save code's messages: of every copy, the one
     * with the icon in front of it */
    unsigned names = 0, hits = 0;
    size_t at = 0;
    for (size_t i = 0; n >= nl && i <= n - nl; i++)
        if (bin[i] == (uint8_t)save_name[0] && !memcmp(bin + i, save_name, nl)) {
            names++;
            if (vmuicon_icon_before(bin, n, load_addr, i)) { hits++; at = i; }
        }
    if (hits != 1) {
        if (!names) snprintf(why, whycap, "the save file name %s is not in the boot file", save_name);
        else if (!hits)
            snprintf(why, whycap, "none of the %u copies of the save file name %s has the icon in front of "
                                  "it (palette and bitmap addresses in one literal pool)", names, save_name);
        else snprintf(why, whycap, "%u copies of the save file name %s look like the icon", hits, save_name);
        return -1;
    }
    *off = at - VMUICON_BYTES;
    return 0;
}

int vmuicon_locate(const uint8_t *bin, size_t n, uint32_t load_addr, size_t *off, char *why, size_t whycap) {
    return vmuicon_locate_name(bin, n, load_addr, SAVE_NAME, off, why, whycap);
}

/* Games that keep the icon away from any save name (D2): the save code hands
 * the VMU library a header description (the Shinobi BUP VMS info: palette
 * pointer, bitmap pointer, icon count, animation speed, eyecatch type, ...)
 * kept as initialised data in the boot file.  Of every 4-aligned (palette,
 * bitmap, count 1-3) triple that points into the boot file at something that
 * looks like an icon (a non-zero palette, a bitmap of 4 or more colours), the
 * one the most save files use (D2: 3 copies at 0x8C0668A8.., one per file
 * kind).  Frame 0 is used. */
static int vmuicon_looks_like_icon(const uint8_t *pal, const uint8_t *bmp) {
    int palnz = 0, used = 0, seen[16] = {0};
    for (int i = 0; i < VMUICON_PAL_BYTES; i++) palnz |= pal[i];
    for (int i = 0; i < VMUICON_FRAME_BYTES; i++) {
        used += !seen[bmp[i] >> 4]++;
        used += !seen[bmp[i] & 15]++;
    }
    return palnz && used >= 4;
}
int vmuicon_locate_vms(const uint8_t *bin, size_t n, uint32_t load_addr, size_t *pal_off, size_t *bmp_off, char *why,
                       size_t whycap) {
    enum { MAXC = 16 };
    struct { uint32_t p, b; int k; } c[MAXC];
    int nc = 0;
    const uint32_t lo = load_addr, hi = load_addr + (uint32_t)n;
    for (size_t i = 0; i + 16 <= n; i += 4) {
        uint32_t p = vmuicon_rd32(bin + i), b = vmuicon_rd32(bin + i + 4);
        unsigned cnt = (unsigned)bin[i + 8] | (unsigned)bin[i + 9] << 8;
        unsigned speed = (unsigned)bin[i + 10] | (unsigned)bin[i + 11] << 8;
        unsigned eye = (unsigned)bin[i + 12] | (unsigned)bin[i + 13] << 8;   /* eyecatch type 0-3 */
        if (cnt < 1 || cnt > 3 || speed < 1 || speed > 60 || eye > 3 || p < lo || p + VMUICON_PAL_BYTES > hi || b < lo ||
            b + (uint32_t)cnt * VMUICON_FRAME_BYTES > hi || b == p)
            continue;
        if (!vmuicon_looks_like_icon(bin + (p - lo), bin + (b - lo))) continue;
        int j = 0;
        while (j < nc && !(c[j].p == p && c[j].b == b)) j++;
        if (j == nc) {
            if (nc == MAXC) continue;
            c[nc].p = p; c[nc].b = b; c[nc].k = 0; nc++;
        }
        c[j].k++;
    }
    int best = -1, tie = 0;
    for (int j = 0; j < nc; j++)
        if (best < 0 || c[j].k > c[best].k) { best = j; tie = 0; }
        else if (c[j].k == c[best].k) tie = 1;
    if (best < 0 || tie || c[best].k < 2) {
        snprintf(why, whycap, "no VMS icon description used by two or more save files in the boot file (%d candidate(s))", nc);
        return -1;
    }
    *pal_off = c[best].p - lo;
    *bmp_off = c[best].b - lo;
    return 0;
}

void vmuicon_to_rgba(const uint8_t pal[VMUICON_PAL_BYTES], const uint8_t frame[VMUICON_FRAME_BYTES],
                     uint8_t rgba[32 * 32 * 4]) {
    for (int i = 0; i < 32 * 32; i++) {
        int idx = (frame[i >> 1] >> ((i & 1) ? 0 : 4)) & 15;
        unsigned c = (unsigned)pal[idx * 2] | (unsigned)pal[idx * 2 + 1] << 8;   /* ARGB4444 */
        rgba[i * 4 + 0] = (uint8_t)(((c >> 8) & 15) * 17);
        rgba[i * 4 + 1] = (uint8_t)(((c >> 4) & 15) * 17);
        rgba[i * 4 + 2] = (uint8_t)((c & 15) * 17);
        rgba[i * 4 + 3] = (uint8_t)(((c >> 12) & 15) * 17);
    }
}

void vmuicon_scale(const uint8_t rgba32[32 * 32 * 4], int size, uint8_t *out) {
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
            memcpy(out + ((size_t)y * (size_t)size + (size_t)x) * 4, rgba32 + ((y * 32 / size) * 32 + x * 32 / size) * 4, 4);
}

static void vmuicon_put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void vmuicon_put32(uint8_t *p, uint32_t v) { vmuicon_put16(p, v & 0xFFFF); vmuicon_put16(p + 2, v >> 16); }

/* the classic icon image: BITMAPINFOHEADER (height doubled), BGRA bottom-up,
 * then the AND mask (1 = transparent), rows padded to 32 bits */
static uint8_t *vmuicon_bmp_entry(const uint8_t *rgba, int s, size_t *len) {
    size_t mrow = (size_t)((s + 31) / 32) * 4;
    *len = 40 + (size_t)s * (size_t)s * 4 + mrow * (size_t)s;
    uint8_t *b = (uint8_t *)calloc(1, *len);
    if (!b) return NULL;
    vmuicon_put32(b, 40);
    vmuicon_put32(b + 4, (uint32_t)s);
    vmuicon_put32(b + 8, (uint32_t)s * 2);
    vmuicon_put16(b + 12, 1);
    vmuicon_put16(b + 14, 32);
    vmuicon_put32(b + 20, (uint32_t)((size_t)s * (size_t)s * 4 + mrow * (size_t)s));
    uint8_t *px = b + 40, *mask = px + (size_t)s * (size_t)s * 4;
    for (int y = 0; y < s; y++)
        for (int x = 0; x < s; x++) {
            const uint8_t *p = rgba + ((size_t)(s - 1 - y) * (size_t)s + (size_t)x) * 4;
            uint8_t *q = px + ((size_t)y * (size_t)s + (size_t)x) * 4;
            q[0] = p[2];
            q[1] = p[1];
            q[2] = p[0];
            q[3] = p[3];
            if (!p[3]) mask[(size_t)y * mrow + (size_t)(x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
        }
    return b;
}

uint8_t *vmuicon_make_ico_rgba(const uint8_t rgba32[32 * 32 * 4], const int *sizes, int nsizes, size_t *len) {
    if (!rgba32 || !sizes || nsizes < 1 || nsizes > VMUICON_MAX_SIZES) return NULL;
    for (int i = 0; i < nsizes; i++)
        if (sizes[i] < 1 || sizes[i] > 256) return NULL;
    uint8_t *img[VMUICON_MAX_SIZES] = {0};
    size_t ilen[VMUICON_MAX_SIZES] = {0};
    int png[VMUICON_MAX_SIZES] = {0};
    uint8_t *pix = (uint8_t *)malloc(256 * 256 * 4);
    int ok = pix != NULL;
    for (int i = 0; ok && i < nsizes; i++) {
        int s = sizes[i];
        vmuicon_scale(rgba32, s, pix);
#ifndef VMUICON_NO_PNG
        if (s >= 128) {
            png[i] = 1;
            img[i] = (uint8_t *)tdefl_write_image_to_png_file_in_memory_ex(pix, s, s, 4, &ilen[i], 9, MZ_FALSE);
        } else
#endif
        {
            img[i] = vmuicon_bmp_entry(pix, s, &ilen[i]);
        }
        ok = img[i] != NULL;
    }
    free(pix);
    uint8_t *out = NULL;
    if (ok) {
        size_t total = 6 + 16 * (size_t)nsizes;
        for (int i = 0; i < nsizes; i++) total += ilen[i];
        out = (uint8_t *)malloc(total);
        if (out) {
            vmuicon_put16(out, 0);
            vmuicon_put16(out + 2, 1);   /* icon */
            vmuicon_put16(out + 4, (unsigned)nsizes);
            size_t at = 6 + 16 * (size_t)nsizes;
            for (int i = 0; i < nsizes; i++) {
                uint8_t *e = out + 6 + 16 * i;
                int s = sizes[i];
                e[0] = (uint8_t)(s & 255);   /* 256 is written as 0 */
                e[1] = (uint8_t)(s & 255);
                e[2] = 0;
                e[3] = 0;
                vmuicon_put16(e + 4, 1);
                vmuicon_put16(e + 6, 32);
                vmuicon_put32(e + 8, (uint32_t)ilen[i]);
                vmuicon_put32(e + 12, (uint32_t)at);
                memcpy(out + at, img[i], ilen[i]);
                at += ilen[i];
            }
            *len = total;
        }
    }
    for (int i = 0; i < nsizes; i++) {
#ifndef VMUICON_NO_PNG
        if (png[i]) { mz_free(img[i]); continue; }
#endif
        free(img[i]);
    }
    (void)png;
    return out;
}

uint8_t *vmuicon_make_ico(const uint8_t *icon, int nframes, size_t *len) {
    if (!icon || nframes < 1) return NULL;
    uint8_t rgba32[32 * 32 * 4];
    vmuicon_to_rgba(icon, icon + VMUICON_PAL_BYTES, rgba32);   /* frame 0 */
    return vmuicon_make_ico_rgba(rgba32, vmuicon_sizes, VMUICON_NSIZES, len);
}
