/* D2's own ">" glyph for the overlay's skip indicators (overlay.cpp
 * draw_skip): read at run time from the disc in the drive, never shipped.
 *
 * The name-entry keyboard texture "KeyBoardEng" (512x512, ARGB4444, VQ) in
 * P_SUBST02.PVM (the same picture on all four discs) holds the game's font
 * as white glyphs on transparent texels; its row "< > { } ..." has the
 * chevron at about x 43-60, y 180-194 (findings skill d2.md, "Cutscene
 * fast-forward: speed, buttons and indicator").  The cell's alpha is cut to
 * its bounding box and checked against the mirrored "<" beside it, so a
 * different picture there gives no glyph (the overlay then draws its own).
 *
 * Read once, on the first call (the overlay's start, during the boot logos):
 * the file's ~200 sectors through gdrom_read_sectors (thread-safe; the
 * guest's drive state is not touched). */
#include "sh4rt.h"
#include "game.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GLYPH_MAX 32
static uint8_t g_rgba[GLYPH_MAX * GLYPH_MAX * 4];
static int g_w, g_h, g_state;   /* g_state: 0 not tried, 1 found, -1 none */

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* a file in the root directory of the disc in the drive: malloc'd, *n bytes */
static uint8_t *read_root_file(const char *name, uint32_t *n) {
    uint8_t pvd[2048], dir[2048];
    size_t nl = strlen(name);
    if (gdrom_read_sectors(GDROM_HD_START_FAD + 16, 1, pvd, 0) != 0 || memcmp(pvd + 1, "CD001", 5)) return NULL;
    uint32_t root = le32(pvd + 156 + 2), rsize = le32(pvd + 156 + 10);
    uint32_t nsec = rsize / 2048u + (rsize % 2048u != 0);
    if (nsec > 64u) nsec = 64u;
    for (uint32_t s = 0; s < nsec; s++) {
        if (gdrom_read_sectors(root + 150 + s, 1, dir, 0) != 0) return NULL;
        for (uint32_t o = 0; o + 33 < 2048 && dir[o]; o += dir[o]) {
            uint8_t fl = dir[o + 32];
            const char *id = (const char *)dir + o + 33;
            if (dir[o] < 34u || 33u + fl > dir[o] || o + dir[o] > 2048u) break;
            if (fl < nl || memcmp(id, name, nl) != 0 || (fl != nl && id[nl] != ';')) continue;
            uint32_t lba = le32(dir + o + 2), size = le32(dir + o + 10);
            if (!size || size > (4u << 20)) return NULL;
            uint32_t ns = (size + 2047u) / 2048u;
            uint8_t *buf = (uint8_t *)malloc((size_t)ns * 2048u);
            if (!buf) return NULL;
            if (gdrom_read_sectors(lba + 150, ns, buf, 0) != 0) { free(buf); return NULL; }
            *n = size;
            return buf;
        }
    }
    return NULL;
}

static uint32_t untwiddle(uint32_t x, uint32_t y) {
    uint32_t r = 0;
    for (int i = 0; i < 10; i++) r |= ((y >> i) & 1u) << (2 * i) | ((x >> i) & 1u) << (2 * i + 1);
    return r;
}

/* the alpha (0..15) of texel (x, y) of a 512x512 ARGB4444 VQ texture */
static int vq_alpha(const uint8_t *book, const uint8_t *idx, uint32_t x, uint32_t y) {
    uint32_t e = idx[untwiddle(x >> 1, y >> 1)];
    /* a codebook entry's four texels: (x, y), (x, y+1), (x+1, y), (x+1, y+1) */
    uint32_t k = (x & 1u) * 2u + (y & 1u);
    return le16(book + e * 8u + k * 2u) >> 12;
}

/* the texture's data (PVRT chunk) by its name in the PVM's table */
static const uint8_t *pvm_texture(const uint8_t *b, uint32_t n, const char *want, uint32_t *w, uint32_t *h,
                                  uint8_t *pix, uint8_t *dat, uint32_t *len) {
    if (n < 16 || memcmp(b, "PVMH", 4)) return NULL;
    uint16_t flags = le16(b + 8), count = le16(b + 10);
    uint32_t o = 12, want_i = ~0u;
    for (uint32_t i = 0; i < count && o + 2 <= n; i++) {
        o += 2;
        if (flags & 8) {
            if (o + 28 > n) return NULL;
            if (!strncmp((const char *)b + o, want, 28)) want_i = i;
            o += 28;
        }
        if (flags & 4) o += 2;
        if (flags & 2) o += 2;
        if (flags & 1) o += 4;
    }
    if (want_i == ~0u) return NULL;
    uint32_t k = 0;
    for (uint32_t p = 8 + le32(b + 4); p + 16 <= n;) {
        if (!memcmp(b + p, "GBIX", 4)) { p += 8 + le32(b + p + 4); continue; }
        if (memcmp(b + p, "PVRT", 4)) return NULL;
        uint32_t size = le32(b + p + 4);
        if (size < 8 || p + 8 + size > n) return NULL;
        if (k++ == want_i) {
            *pix = b[p + 8];
            *dat = b[p + 9];
            *w = le16(b + p + 12);
            *h = le16(b + p + 14);
            *len = size - 8;
            return b + p + 16;
        }
        p += 8 + size;
    }
    return NULL;
}

static void glyph_load(void) {
    g_state = -1;
    uint32_t n = 0;
    uint8_t *f = read_root_file("P_SUBST02.PVM", &n);
    if (!f) { fprintf(stderr, "[d2] skip indicator: P_SUBST02.PVM not read (the overlay draws its own)\n"); return; }
    uint32_t w = 0, h = 0, len = 0;
    uint8_t pix = 0, dat = 0;
    const uint8_t *t = pvm_texture(f, n, "KeyBoardEng", &w, &h, &pix, &dat, &len);
    /* ARGB4444, VQ: a 256-entry codebook (2 KiB), then 256 x 256 twiddled indices */
    if (!t || pix != 2 || dat != 3 || w != 512 || h != 512 || len < 2048u + 256u * 256u) {
        fprintf(stderr, "[d2] skip indicator: no keyboard texture as expected (the overlay draws its own)\n");
        free(f);
        return;
    }
    const uint8_t *book = t, *idx = t + 2048;
    /* the cells of "<" and ">", their bounding boxes by alpha */
    uint32_t x0 = 512, y0 = 512, x1 = 0, y1 = 0, lx0 = 512, lx1 = 0;
    for (uint32_t y = 170; y < 206; y++)
        for (uint32_t x = 4; x < 70; x++) {
            if (vq_alpha(book, idx, x, y) < 3) continue;
            if (x >= 36) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            } else {
                if (x < lx0) lx0 = x;
                if (x > lx1) lx1 = x;
            }
        }
    uint32_t gw = x1 + 1 - x0, gh = y1 + 1 - y0;
    if (x1 < x0 || gw < 8 || gh < 8 || gw > GLYPH_MAX || gh > GLYPH_MAX || lx1 < lx0 || lx1 + 1 - lx0 != gw) {
        fprintf(stderr, "[d2] skip indicator: no chevron glyph in the keyboard texture (the overlay draws its own)\n");
        free(f);
        return;
    }
    /* ">" must be "<" mirrored */
    uint32_t same = 0, ink = 0;
    for (uint32_t y = 0; y < gh; y++)
        for (uint32_t x = 0; x < gw; x++) {
            int a = vq_alpha(book, idx, x0 + x, y0 + y) >= 8, b = vq_alpha(book, idx, lx1 - x, y0 + y) >= 8;
            ink += (uint32_t)(a | b);
            same += (uint32_t)(a & b);
        }
    if (!ink || same * 10u < ink * 8u) {
        fprintf(stderr, "[d2] skip indicator: the glyph is not a chevron (the overlay draws its own)\n");
        free(f);
        return;
    }
    for (uint32_t y = 0; y < gh; y++)
        for (uint32_t x = 0; x < gw; x++) {
            uint8_t *d = g_rgba + ((size_t)y * gw + x) * 4;
            d[0] = d[1] = d[2] = 255;   /* the font is white; the overlay tints it */
            d[3] = (uint8_t)(vq_alpha(book, idx, x0 + x, y0 + y) * 17);
        }
    g_w = (int)gw;
    g_h = (int)gh;
    g_state = 1;
    fprintf(stderr, "[d2] skip indicator: the game's chevron glyph (%dx%d, P_SUBST02.PVM KeyBoardEng)\n", g_w, g_h);
    free(f);
}

/* overlay.cpp: the glyph, white RGBA w x h, or NULL (not D2, or not found) */
const uint8_t *d2_chevron_rgba(int *w, int *h) {
    if (g_sh4rt_game != SH4RT_GAME_D2) return NULL;
    if (!g_state) glyph_load();
    if (g_state != 1) return NULL;
    *w = g_w;
    *h = g_h;
    return g_rgba;
}
