/* PowerVR2 frame -> render list: texture decoding (all CLX2 formats, twiddled,
 * strided, VQ, mipmaps, palettes) with a content-keyed cache, the
 * ISP_BACKGND_T background plane, draw order and per-draw state.
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/pvr/pvr_render.cpp (describe/fetch/level/twiddle,
 * mip offset tables, background, buildList, texture identity) and
 * native/include/ib/render_list.hpp (the IR); see THIRD_PARTY_NOTICES.md.
 * Changes: C11; VRAM is kept in 64-bit-path order here so texture addresses
 * index it directly and 32-bit-path addresses go through pvr_vram32_off;
 * translucent triangles are sorted individually (not whole strips), or left
 * in submission order for the backends' per-pixel sort (frame.autosort);
 * draws carry a screen-space 2D flag for widescreen (pvr.h); triangles
 * are wound to positive area for a top-left fill rule; the TA user tile clip
 * is carried in the draw state; bump-map textures (format 4) are decoded as
 * S/R angle pairs instead of being dropped; format 7 is read as ARGB1555;
 * modifier volumes: the volume triangles are carried with culling resolved,
 * and draws of PCW-bit-7 polygons say how they are affected (cheap shadow,
 * or the second parameter set with its own state and vertices), see pvr.h.
 */
#include "pvr.h"
#include "display.h"
#include "sh4rt.h"
#include "host.h"
#include "game.h"
#include "d2_wide.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>   /* texture decode workers */
#endif

#define VRAM_MASK 0x7FFFFFu
#define R(a) regs[((a) - 0x005F8000u) >> 2]
#define PARAM_BASE      0x005F8020u
#define ISP_BACKGND_D   0x005F8088u
#define ISP_BACKGND_T   0x005F808Cu
#define ISP_FEED_CFG    0x005F8098u
#define FOG_COL_RAM     0x005F80B0u
#define FOG_COL_VERT    0x005F80B4u
#define FOG_DENSITY     0x005F80B8u
#define FPU_SHAD_SCALE  0x005F8074u
#define TEXT_CONTROL    0x005F80E4u
#define SCALER_CTL      0x005F80F4u
#define PAL_RAM_CTRL    0x005F8108u
#define PT_ALPHA_REF    0x005F811Cu
#define HALF_OFFSET     0x005F8080u
/* frame.hw for every game but Illbleed (pvr.h PVR_HW_*) */
#define PVR_HW_RULES (PVR_HW_FOG | PVR_HW_SHADE | PVR_HW_BLEND | PVR_HW_POINT | PVR_HW_BILINEAR | PVR_HW_HALF_OFFSET)
#define TA_GLOB_TILE_CLIP 0x005F813Cu
#define FOG_TABLE       0x005F8200u
#define PALETTE         0x005F9000u

uint32_t pvr_vram32_off(uint32_t a) {
    a &= VRAM_MASK;
    return ((a & 0x3FFFFCu) << 1) | ((a & 0x400000u) ? 4u : 0u) | (a & 3u);
}
static uint32_t load32(const uint8_t *vram, uint32_t a32) {
    uint32_t v;
    memcpy(&v, vram + pvr_vram32_off(a32 & ~3u), 4);
    return v;
}
static float rlist_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static void *rlist_grow(void *p, uint32_t *cap, uint32_t need, size_t elem) {
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap : 256;
    while (n < need) n *= 2;
    void *q = realloc(p, (size_t)n * elem);
    if (!q) abort();
    *cap = n;
    return q;
}

/* ------------------------------------------------------------------------
 * Texels
 * ---------------------------------------------------------------------- */
static uint32_t expand(uint32_t v, unsigned bits) {
    return bits == 4 ? v * 17 : (v << (8 - bits)) | (v >> (2 * bits - 8));
}
static uint32_t texel16(uint32_t t, uint32_t format) {
    switch (format) {
    case 0: case 7:   /* ARGB1555 (7 is reserved and read as 1555) */
        return (t & 0x8000 ? 0xFF000000u : 0) | expand((t >> 10) & 31, 5) << 16 |
               expand((t >> 5) & 31, 5) << 8 | expand(t & 31, 5);
    case 1: return 0xFF000000u | expand(t >> 11, 5) << 16 | expand((t >> 5) & 63, 6) << 8 | expand(t & 31, 5);
    case 2: return expand(t >> 12, 4) << 24 | expand((t >> 8) & 15, 4) << 16 | expand((t >> 4) & 15, 4) << 8 |
                   expand(t & 15, 4);
    case 4: /* bump map: S (elevation) in R, R (rotation) in G */
        return 0xFF000000u | ((t >> 8) & 255) << 16 | (t & 255) << 8;
    default: return 0xFFFF00FFu;
    }
}
static uint32_t palette_entry(const uint32_t *regs, uint32_t index) {
    uint32_t v = R(PALETTE + 4 * (index & 1023));
    switch (R(PAL_RAM_CTRL) & 3) {
    case 0: return texel16(v & 0xFFFF, 0);
    case 1: return texel16(v & 0xFFFF, 1);
    case 2: return texel16(v & 0xFFFF, 2);
    default: return v;
    }
}
static uint32_t clampb(int v) { return (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
static uint32_t yuv(int y, int u, int v) {
    int r = (int)(y + 1.375f * (v - 128)), g = (int)(y - 0.34375f * (u - 128) - 0.6875f * (v - 128));
    int b = (int)(y + 1.71875f * (u - 128));
    return 0xFF000000u | clampb(r) << 16 | clampb(g) << 8 | clampb(b);
}

static uint32_t g_spread[1024];
static void init_spread(void) {
    if (g_spread[1023]) return;
    for (uint32_t v = 0; v < 1024; v++) {
        uint32_t s = 0;
        for (unsigned i = 0; i < 10; i++) s |= ((v >> i) & 1u) << (2 * i);
        g_spread[v] = s;
    }
}
static unsigned ctz32(uint32_t v) { unsigned n = 0; if (!v) return 32; while (!(v & 1u)) { v >>= 1; n++; } return n; }

static uint32_t twiddle(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    uint32_t m = w < h ? w : h;
    if (!m) m = 1;
    unsigned bits = ctz32(m);
    uint32_t mask = m - 1;
    uint32_t index = g_spread[y & mask & 1023] | g_spread[x & mask & 1023] << 1;
    uint32_t block = w > h ? x >> bits : y >> bits;
    return index + (block << (2 * bits));
}

/* offsets of each mipmap level (by log2 of its size) from the texture start:
 * texels for the other formats, index bytes after the codebook for VQ */
static const uint32_t k_mip_point[11] = {0x3, 0x4, 0x8, 0x18, 0x58, 0x158, 0x558, 0x1558, 0x5558, 0x15558, 0x55558};
static const uint32_t k_vq_mip_point[11] = {0x0, 0x1, 0x2, 0x6, 0x16, 0x56, 0x156, 0x556, 0x1556, 0x5556, 0x15556};

typedef struct {
    uint32_t address, width, height, format, stride, palette, start;
    int vq, twiddled, supported, mip;
    unsigned levels;
} texdesc;

static texdesc tex_level(const texdesc *base, unsigned L) {
    texdesc t = *base;
    if (!base->mip) return t;
    unsigned size = base->width >> L;
    if (!size) size = 1;
    unsigned index = ctz32(size);
    t.width = t.height = size;
    if (t.vq) {
        unsigned vqi = index < 1 ? 1 : index;   /* the 1x1 VQ level has no index: use 2x2 */
        t.width = t.height = 1u << vqi;
        t.address = base->start + 2048 + k_vq_mip_point[vqi];
    } else {
        uint32_t bpp = t.format == 5 ? 4 : t.format == 6 ? 8 : 16;
        t.address = base->start + k_mip_point[index] * bpp / 8;
    }
    return t;
}

static texdesc describe(uint32_t tsp, uint32_t tcw, const uint32_t *regs) {
    texdesc t;
    memset(&t, 0, sizeof t);
    t.width = 8u << ((tsp >> 3) & 7);
    t.height = 8u << (tsp & 7);
    t.format = (tcw >> 27) & 7;
    t.vq = (tcw & (1u << 30)) != 0;
    t.address = (tcw & 0x1FFFFFu) << 3;
    t.twiddled = 1;
    if (t.format == 5) t.palette = ((tcw >> 21) & 63) << 4;
    else if (t.format == 6) t.palette = ((tcw >> 25) & 3) << 8;
    else {
        t.twiddled = !(tcw & (1u << 26));
        if (!t.twiddled) {
            t.vq = 0;
            t.stride = (tcw & (1u << 25)) ? (R(TEXT_CONTROL) & 31) * 32 : t.width;
        }
    }
    t.start = t.address;
    t.mip = (tcw >> 31) && t.twiddled && t.width == t.height;
    t.levels = t.mip ? ctz32(t.width) + 1 : 1;
    if (t.vq) t.address += 2048;
    if (t.mip) t = tex_level(&t, 0);
    t.supported = 1;
    return t;
}

static uint8_t tex8(const uint8_t *vram, uint32_t o) { return vram[o & VRAM_MASK]; }
static uint32_t tex16(const uint8_t *vram, uint32_t o) {
    o &= VRAM_MASK & ~1u;
    return (uint32_t)vram[o] | (uint32_t)vram[o + 1] << 8;
}

static uint32_t fetch(const texdesc *t, uint32_t x, uint32_t y, const uint8_t *vram, const uint32_t *regs,
                      uint32_t codebook) {
    if (t->vq) {
        uint8_t index = tex8(vram, t->address + twiddle(x / 2, y / 2, t->width / 2, t->height / 2));
        uint32_t sub = (y & 1) | ((x & 1) << 1);
        uint32_t raw = tex16(vram, codebook + index * 8u + sub * 2);
        if (t->format == 5 || t->format == 6) return palette_entry(regs, t->palette + (raw & 0xFF));
        return t->format == 3 ? texel16(raw, 1) : texel16(raw, t->format);
    }
    if (t->format == 5) {
        uint32_t i = twiddle(x, y, t->width, t->height);
        uint8_t b = tex8(vram, t->address + i / 2);
        return palette_entry(regs, t->palette + ((i & 1) ? b >> 4 : b & 15));
    }
    if (t->format == 6) return palette_entry(regs, t->palette + tex8(vram, t->address + twiddle(x, y, t->width, t->height)));
    if (t->format == 3) {
        uint32_t base = t->twiddled ? twiddle(x & ~1u, y, t->width, t->height) : y * t->stride + (x & ~1u);
        uint32_t pair = t->twiddled ? twiddle(x | 1u, y, t->width, t->height) : base + 1;
        uint32_t a = tex16(vram, t->address + 2 * base), b = tex16(vram, t->address + 2 * pair);
        return yuv((int)((x & 1) ? b >> 8 : a >> 8), (int)(a & 0xFF), (int)(b & 0xFF));
    }
    uint32_t i = t->twiddled ? twiddle(x, y, t->width, t->height) : y * t->stride + x;
    return texel16(tex16(vram, t->address + 2 * i), t->format);
}

/* ------------------------------------------------------------------------
 * Texture cache, keyed by content
 * ---------------------------------------------------------------------- */
static uint64_t rl_mix64(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 33);
}
static uint64_t hash_vram(const uint8_t *vram, uint32_t first, uint32_t last) {
    first &= ~7u;
    last = (last + 7) & ~7u;
    if (last > VRAM_MASK + 1) last = VRAM_MASK + 1;
    if (last <= first) return 0;
    uint64_t a = 0x84222325CBF29CE4ull ^ first, b = ~a;
    const uint8_t *p = vram + first;
    size_t n = last - first, i = 0;
    for (; i + 16 <= n; i += 16) {
        uint64_t x, y;
        memcpy(&x, p + i, 8);
        memcpy(&y, p + i + 8, 8);
        a = (a ^ x) * 0x9E3779B97F4A7C15ull;
        b = (b ^ y) * 0xC2B2AE3D27D4EB4Full;
        a ^= a >> 29;
        b ^= b >> 31;
    }
    for (; i < n; i++) a = (a ^ p[i]) * 0x100000001B3ull;
    return rl_mix64(a, b);
}

/* hash_vram of the game's VRAM, reused while no 4 KiB page of the range has
 * been written since it was computed (sh4rt.h, VRAM write generations).
 * ILLBLEED_TEXHASH_CHECK=1 recomputes every reused hash and reports any
 * difference (a VRAM writer that does not stamp its pages). */
#define HM_CAP 4096u
static struct { uint32_t first, last; uint64_t hash, seq; int used; } g_hm[HM_CAP];
static int g_hm_check = -1;
static uint64_t g_hm_hits, g_hm_misses, g_hm_stale;
static uint64_t hash_vram_cached(const uint8_t *vram, uint32_t first, uint32_t last) {
    if (vram != sh4rt_vram()) return hash_vram(vram, first, last);
    if (g_hm_check < 0) {
        const char *e = getenv("ILLBLEED_TEXHASH_CHECK");
        g_hm_check = e && e[0] && e[0] != '0';
    }
    uint32_t s = (uint32_t)rl_mix64(first, last) & (HM_CAP - 1);
    uint32_t f = first & ~7u, l = (last + 7) & ~7u;
    if (l > VRAM_MASK + 1) l = VRAM_MASK + 1;
    if (g_hm[s].used && g_hm[s].first == first && g_hm[s].last == last && sh4rt_vram_range_seq(f, l) <= g_hm[s].seq) {
        g_hm_hits++;
        if (g_hm_check) {
            uint64_t h = hash_vram(vram, first, last);
            if (h != g_hm[s].hash && g_hm_stale++ < 20)
                fprintf(stderr, "[tex] stale VRAM hash for 0x%06X..0x%06X: a VRAM write was not stamped\n", first, last);
            return h;
        }
        return g_hm[s].hash;
    }
    g_hm_misses++;
    g_hm[s].seq = sh4rt_vram_seq();
    g_hm[s].hash = hash_vram(vram, first, last);
    g_hm[s].first = first;
    g_hm[s].last = last;
    g_hm[s].used = 1;
    return g_hm[s].hash;
}

static uint64_t texture_identity(const texdesc *base, uint32_t tsp, uint32_t tcw, const uint32_t *regs,
                                 const uint8_t *vram) {
    uint32_t bpp = base->format == 5 ? 4 : base->format == 6 ? 8 : 16;
    uint32_t last;
    if (base->vq) last = base->address + (base->width / 2) * (base->height / 2);
    else if (!base->twiddled) last = base->start + base->stride * base->height * 2;
    else last = base->address + base->width * base->height * bpp / 8;   /* level 0 is stored last */
    /* a render still in flight that writes these bytes (render to texture)
     * is completed first: the texture is what the guest's VRAM holds */
    if (pvr_render_pending && vram == sh4rt_vram()) pvr_render_pending_read(base->start, last + 1);
    uint64_t h = rl_mix64(tcw, tsp & 0x3F);
    if (!base->twiddled) h = rl_mix64(h, R(TEXT_CONTROL) & 31);
    h = rl_mix64(h, hash_vram_cached(vram, base->start, last));
    if (base->format == 5 || base->format == 6) {
        h = rl_mix64(h, R(PAL_RAM_CTRL) & 3);
        uint32_t count = base->format == 5 ? 16 : 256;
        for (uint32_t i = 0; i < count; i++) h = rl_mix64(h, R(PALETTE + 4 * ((base->palette + i) & 1023)));
    }
    return h;
}

static pvr_texture **g_tc;           /* entries */
static uint32_t g_tc_n, g_tc_cap;
static int32_t *g_tc_idx;            /* open-addressed index into g_tc, -1 empty */
static uint32_t g_tc_idx_cap;
static uint64_t g_tc_frame, g_tc_decodes;
static size_t g_tc_bytes;
#define TC_BUDGET ((size_t)256 << 20)

static void tc_reindex(void) {
    uint32_t cap = 1024;
    while (cap < g_tc_n * 2 + 16) cap *= 2;
    if (cap != g_tc_idx_cap) {
        free(g_tc_idx);
        g_tc_idx = (int32_t *)malloc(cap * sizeof(int32_t));
        if (!g_tc_idx) abort();
        g_tc_idx_cap = cap;
    }
    for (uint32_t i = 0; i < cap; i++) g_tc_idx[i] = -1;
    for (uint32_t i = 0; i < g_tc_n; i++) {
        uint32_t s = (uint32_t)(g_tc[i]->key ^ (g_tc[i]->key >> 32)) & (cap - 1);
        while (g_tc_idx[s] >= 0) s = (s + 1) & (cap - 1);
        g_tc_idx[s] = (int32_t)i;
    }
}
static pvr_texture *tc_find(uint64_t key) {
    if (!g_tc_idx_cap) return NULL;
    uint32_t s = (uint32_t)(key ^ (key >> 32)) & (g_tc_idx_cap - 1);
    while (g_tc_idx[s] >= 0) {
        if (g_tc[g_tc_idx[s]]->key == key) return g_tc[g_tc_idx[s]];
        s = (s + 1) & (g_tc_idx_cap - 1);
    }
    return NULL;
}
static void tc_insert(pvr_texture *t) {
    g_tc = rlist_grow(g_tc, &g_tc_cap, g_tc_n + 1, sizeof *g_tc);
    g_tc[g_tc_n++] = t;
    if (g_tc_n * 2 + 16 > g_tc_idx_cap) { tc_reindex(); return; }
    uint32_t s = (uint32_t)(t->key ^ (t->key >> 32)) & (g_tc_idx_cap - 1);
    while (g_tc_idx[s] >= 0) s = (s + 1) & (g_tc_idx_cap - 1);
    g_tc_idx[s] = (int32_t)(g_tc_n - 1);
}
/* drops textures unused for a while, or the oldest ones over the budget */
static void tc_trim(void) {
    int over = g_tc_bytes > TC_BUDGET;
    if (!over && (g_tc_frame % 64)) return;
    uint64_t keep = over ? PVR_VK_INFLIGHT_MAX + 2 : 600;   /* lists of renders in flight point at their textures */
    uint32_t j = 0;
    for (uint32_t i = 0; i < g_tc_n; i++) {
        pvr_texture *t = g_tc[i];
        if (g_tc_frame - t->last_use > keep) {
            g_tc_bytes -= (size_t)t->level_off[t->levels] * 4;
            free(t->texels);
            free(t);
        } else g_tc[j++] = t;
    }
    if (j != g_tc_n) { g_tc_n = j; tc_reindex(); }
}

void pvr_texcache_stats(uint64_t *decodes, uint32_t *entries, size_t *bytes) {
    *decodes = g_tc_decodes; *entries = g_tc_n; *bytes = g_tc_bytes;
}

/* ------------------------------------------------------------------------
 * Fast decoding: one loop per kind of texture, with the palette (and the VQ
 * codebook) converted once per texture and the twiddle as a sum of a per-
 * column and a per-row table.  Texel for texel the same as fetch() (checked
 * on every format by test_texdecode); levels smaller than 2x2 and textures
 * that run past the end of VRAM (fetch() wraps) take fetch().
 * ---------------------------------------------------------------------- */
#if defined(_MSC_VER) && !defined(__clang__)
#define DEC_INLINE static __forceinline
#else
#define DEC_INLINE static inline __attribute__((always_inline))
#endif

/* twiddle(x, y, w, h) == tx[x] + ty[y] for x < w, y < h */
static void twiddle_tables(uint32_t w, uint32_t h, uint32_t *tx, uint32_t *ty) {
    uint32_t m = w < h ? w : h;
    if (!m) m = 1;
    unsigned bits = ctz32(m);
    uint32_t mask = m - 1;
    for (uint32_t x = 0; x < w; x++)
        tx[x] = (g_spread[x & mask & 1023] << 1) + (w > h ? (x >> bits) << (2 * bits) : 0);
    for (uint32_t y = 0; y < h; y++)
        ty[y] = g_spread[y & mask & 1023] + (w > h ? 0 : (y >> bits) << (2 * bits));
}
static uint32_t rlist_rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
/* yuv() in integers: its float terms are multiples of 1/32 and exact, and a
 * truncation toward zero differs from the floor (>> 5) only below zero,
 * where both clamp to 0 */
static uint32_t yuv_int(int y, int u, int v) {
    int r = (32 * y + 44 * (v - 128)) >> 5, g = (32 * y - 11 * (u - 128) - 22 * (v - 128)) >> 5;
    int b = (32 * y + 55 * (u - 128)) >> 5;
    return 0xFF000000u | clampb(r) << 16 | clampb(g) << 8 | clampb(b);
}
/* twiddled loops walk tiles of up to 16 x 16 texels, whose source is one
 * contiguous run of the twiddled data */
static uint32_t tile_of(uint32_t w, uint32_t h) {
    uint32_t t = w < h ? w : h;
    return t < 16 ? t : 16;
}
#define TILED(w, h, T, ...)                                                                                           \
    for (uint32_t y0_ = 0; y0_ < (h); y0_ += (T))                                                                   \
        for (uint32_t x0_ = 0; x0_ < (w); x0_ += (T))                                                               \
            for (uint32_t y = y0_; y < y0_ + (T); y++)                                                              \
                for (uint32_t x = x0_; x < x0_ + (T); x++) __VA_ARGS__

DEC_INLINE void dec16_tw(uint32_t *px, const uint8_t *src, const uint32_t *tx, const uint32_t *ty, uint32_t w,
                         uint32_t h, uint32_t fmt) {
    const uint32_t T = tile_of(w, h);
    TILED(w, h, T, { px[(size_t)y * w + x] = texel16(rlist_rd16(src + 2 * (size_t)(ty[y] + tx[x])), fmt); })
}
DEC_INLINE void dec16_lin(uint32_t *px, const uint8_t *src, uint32_t stride, uint32_t w, uint32_t h, uint32_t fmt) {
    for (uint32_t y = 0; y < h; y++, px += w) {
        const uint8_t *row = src + 2 * (size_t)y * stride;
        for (uint32_t x = 0; x < w; x++) px[x] = texel16(rlist_rd16(row + 2 * (size_t)x), fmt);
    }
}

/* one level into px (w x h, the level's size); 0: use fetch() */
static int decode_level_fast(const texdesc *lv, uint32_t w, uint32_t h, uint32_t *px, const uint8_t *vram,
                             const uint32_t (*cb)[4], const uint32_t *pal) {
    uint32_t tx[1024], ty[1024];   /* reentrant: decode workers */
    const uint64_t end = (uint64_t)VRAM_MASK + 1;
    if (w < 2 || h < 2 || w > 1024 || h > 1024) return 0;
    if (lv->vq) {
        uint32_t hw = w / 2, hh = h / 2;
        if (lv->width != w || lv->height != h || (uint64_t)lv->address + (uint64_t)hw * hh > end) return 0;
        twiddle_tables(hw, hh, tx, ty);
        const uint8_t *idx = vram + lv->address;
        const uint32_t T = tile_of(hw, hh);
        TILED(hw, hh, T, {
            const uint32_t *c = cb[idx[ty[y] + tx[x]]];   /* sub-texel (y & 1) | (x & 1) << 1 */
            uint32_t *r0 = px + (size_t)(2 * y) * w + 2 * x, *r1 = r0 + w;
            r0[0] = c[0];
            r0[1] = c[2];
            r1[0] = c[1];
            r1[1] = c[3];
        })
        return 1;
    }
    const uint8_t *src = vram + lv->address;
    if (lv->format == 5 || lv->format == 6) {   /* palettes: always twiddled */
        uint64_t bytes = lv->format == 5 ? ((uint64_t)w * h + 1) / 2 : (uint64_t)w * h;
        if ((uint64_t)lv->address + bytes > end) return 0;
        twiddle_tables(w, h, tx, ty);
        const uint32_t T = tile_of(w, h);
        if (lv->format == 6) TILED(w, h, T, { px[(size_t)y * w + x] = pal[src[ty[y] + tx[x]]]; })
        else
            TILED(w, h, T, {
                uint32_t i = ty[y] + tx[x];
                uint8_t b = src[i >> 1];
                px[(size_t)y * w + x] = pal[(i & 1) ? b >> 4 : b & 15];
            })
        return 1;
    }
    /* 16-bit texels: bytes the level reads */
    uint64_t bytes = lv->twiddled ? 2ull * w * h : 2ull * ((uint64_t)(h - 1) * lv->stride + w);
    if ((uint64_t)lv->address + bytes > end || (lv->address & 1)) return 0;
    if (lv->format == 3) {   /* YUV422: texel pairs share U and V */
        if (lv->twiddled) {
            twiddle_tables(w, h, tx, ty);
            const uint32_t T = tile_of(w, h);
            TILED(w, h, T, {
                if (x & 1) continue;
                uint32_t a = rlist_rd16(src + 2 * (size_t)(ty[y] + tx[x])), b = rlist_rd16(src + 2 * (size_t)(ty[y] + tx[x + 1]));
                px[(size_t)y * w + x] = yuv_int((int)(a >> 8), (int)(a & 0xFF), (int)(b & 0xFF));
                px[(size_t)y * w + x + 1] = yuv_int((int)(b >> 8), (int)(a & 0xFF), (int)(b & 0xFF));
            })
            return 1;
        }
        for (uint32_t y = 0; y < h; y++, px += w)
            for (uint32_t x = 0; x < w; x += 2) {
                uint32_t i0 = y * lv->stride + x;
                uint32_t a = rlist_rd16(src + 2 * (size_t)i0), b = rlist_rd16(src + 2 * (size_t)i0 + 2);
                px[x] = yuv_int((int)(a >> 8), (int)(a & 0xFF), (int)(b & 0xFF));
                px[x + 1] = yuv_int((int)(b >> 8), (int)(a & 0xFF), (int)(b & 0xFF));
            }
        return 1;
    }
    if (lv->twiddled) {
        twiddle_tables(w, h, tx, ty);
        switch (lv->format) {
        case 0: case 7: dec16_tw(px, src, tx, ty, w, h, 0); return 1;
        case 1: dec16_tw(px, src, tx, ty, w, h, 1); return 1;
        case 2: dec16_tw(px, src, tx, ty, w, h, 2); return 1;
        case 4: dec16_tw(px, src, tx, ty, w, h, 4); return 1;
        default: return 0;
        }
    }
    switch (lv->format) {
    case 0: case 7: dec16_lin(px, src, lv->stride, w, h, 0); return 1;
    case 1: dec16_lin(px, src, lv->stride, w, h, 1); return 1;
    case 2: dec16_lin(px, src, lv->stride, w, h, 2); return 1;
    case 4: dec16_lin(px, src, lv->stride, w, h, 4); return 1;
    default: return 0;
    }
}

/* every level of base into texels (laid out by level_off); fast: the
 * decoders above where they apply, else fetch() for every texel (the
 * reference) */
static void decode_levels(const texdesc *base, uint32_t tcw, const uint32_t *regs, const uint8_t *vram,
                          uint32_t *texels, const uint32_t *level_off, int fast) {
    uint32_t codebook = (tcw & 0x1FFFFFu) << 3;
    uint32_t pal[256], cb[256][4];
    if (fast) {   /* the palette (256 entries: VQ indices reach past 16) and the VQ codebook, converted once */
        int paletted = base->format == 5 || base->format == 6;
        if (paletted)
            for (uint32_t i = 0; i < 256; i++) pal[i] = palette_entry(regs, base->palette + i);
        if (base->vq)
            for (uint32_t i = 0; i < 256; i++)
                for (uint32_t s = 0; s < 4; s++) {
                    uint32_t raw = tex16(vram, codebook + i * 8u + s * 2);
                    cb[i][s] = paletted ? pal[raw & 0xFF] : base->format == 3 ? texel16(raw, 1) : texel16(raw, base->format);
                }
    }
    for (unsigned l = 0; l < base->levels; l++) {
        texdesc lv = tex_level(base, l);
        uint32_t w = base->width >> l, h = base->height >> l;
        if (!w) w = 1;
        if (!h) h = 1;
        uint32_t *px = texels + level_off[l];
        if (fast && decode_level_fast(&lv, w, h, px, vram, (const uint32_t(*)[4])cb, pal)) continue;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
                px[y * w + x] = fetch(&lv, x % lv.width, y % lv.height, vram, regs, codebook);
    }
}

/* texel count of every level, and each level's offset (levels + 1 entries) */
static uint32_t level_layout(const texdesc *base, uint32_t *level_off) {
    uint32_t total = 0;
    for (unsigned l = 0; l < base->levels; l++) {
        uint32_t w = base->width >> l, h = base->height >> l;
        if (!w) w = 1;
        if (!h) h = 1;
        level_off[l] = total;
        total += w * h;
    }
    level_off[base->levels] = total;
    return total;
}

static int g_tex_ref = -1;   /* ILLBLEED_TEXDECODE=ref: the per-texel reference decoder */

/* A frame's texture misses are decoded at the end of pvr_rlist_build, on
 * a small pool of worker threads when there are several (scene starts bring
 * 10-65 at once); the backends only read the texels after the build.
 * ILLBLEED_TEX_THREADS=n (default: CPU count - 1, at most 8; 0 or 1:
 * decode each texture when it is first met). */
typedef struct { texdesc base; uint32_t tcw; pvr_texture *t; } dec_job;
static dec_job *g_jobs;
static uint32_t g_njobs, g_cap_jobs;
static uint64_t g_job_texels;
static const uint32_t *g_job_regs;
static const uint8_t *g_job_vram;
static int g_tex_threads = -1;
static void run_job(const dec_job *j) {
    decode_levels(&j->base, j->tcw, g_job_regs, g_job_vram, j->t->texels, j->t->level_off, !g_tex_ref);
}
#ifdef _WIN32
static HANDLE g_pool_go, g_pool_done;
static volatile LONG g_pool_next, g_pool_active;
static void pool_drain(void) {
    for (;;) {
        LONG i = InterlockedIncrement(&g_pool_next) - 1;
        if (i >= (LONG)g_njobs) break;
        run_job(&g_jobs[i]);
    }
}
static DWORD WINAPI pool_worker(LPVOID arg) {
    (void)arg;
    for (;;) {
        WaitForSingleObject(g_pool_go, INFINITE);
        pool_drain();
        if (InterlockedDecrement(&g_pool_active) == 0) SetEvent(g_pool_done);
    }
    return 0;
}
#else
static volatile int32_t g_pool_next;
static void pool_take_jobs(void *ctx, int i) {
    (void)ctx;
    (void)i;
    for (;;) {
        int32_t k = host_atomic_inc32(&g_pool_next) - 1;
        if (k >= (int32_t)g_njobs) break;
        run_job(&g_jobs[k]);
    }
}
#endif
static void flush_jobs(const uint32_t *regs, const uint8_t *vram) {
    if (!g_njobs) return;
    g_job_regs = regs;
    g_job_vram = vram;
#ifdef _WIN32
    static int nworkers = -1;
    if (nworkers < 0) {
        nworkers = 0;
        if (g_tex_threads > 1) {
            g_pool_go = CreateSemaphoreA(NULL, 0, 64, NULL);
            g_pool_done = CreateEventA(NULL, FALSE, FALSE, NULL);
            for (int i = 0; g_pool_go && g_pool_done && i < g_tex_threads - 1; i++)
                if (CreateThread(NULL, 0, pool_worker, NULL, 0, NULL)) nworkers++;
        }
    }
    if (nworkers && g_njobs > 1 && g_job_texels >= 16384) {
        LONG n = (LONG)(g_njobs - 1 < (uint32_t)nworkers ? g_njobs - 1 : (uint32_t)nworkers);
        g_pool_next = 0;
        g_pool_active = n;
        ResetEvent(g_pool_done);
        ReleaseSemaphore(g_pool_go, n, NULL);
        pool_drain();   /* this thread takes jobs too */
        WaitForSingleObject(g_pool_done, INFINITE);
    } else
#else
    if (g_tex_threads > 1 && g_njobs > 1 && g_job_texels >= 16384) {
        int n = g_njobs < (uint32_t)g_tex_threads ? (int)g_njobs : g_tex_threads;
        host_atomic_store32(&g_pool_next, 0);
        host_pool_run(n, pool_take_jobs, NULL);   /* host.h: this thread takes jobs too */
    } else
#endif
        for (uint32_t i = 0; i < g_njobs; i++) run_job(&g_jobs[i]);
    g_njobs = 0;
    g_job_texels = 0;
}

static pvr_texture *decode_texture(const texdesc *base, uint32_t tcw, uint64_t key, const uint32_t *regs,
                                   const uint8_t *vram) {
    pvr_texture *t = (pvr_texture *)calloc(1, sizeof *t);
    if (!t) abort();
    t->width = base->width;
    t->height = base->height;
    t->levels = base->levels;
    t->key = key;
    uint32_t total = level_layout(base, t->level_off);
    t->texels = (uint32_t *)malloc((size_t)total * 4);
    if (!t->texels) abort();
    if (g_tex_ref < 0) {
        const char *e = getenv("ILLBLEED_TEXDECODE");
        g_tex_ref = e && !strcmp(e, "ref");
    }
    if (g_tex_threads < 0) {
        const char *e = getenv("ILLBLEED_TEX_THREADS");
        int n = 1;
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        n = (int)si.dwNumberOfProcessors - 1;
        if (n > 8) n = 8;
#else
        n = host_cpu_count();   /* this thread and the pool's workers (the Switch: 3) */
        if (n > 8) n = 8;
#endif
        if (e && *e) n = atoi(e);
        g_tex_threads = n < 1 ? 1 : n > 32 ? 32 : n;
    }
    if (g_tex_threads > 1) {   /* decoded by flush_jobs at the end of the build */
        g_jobs = rlist_grow(g_jobs, &g_cap_jobs, g_njobs + 1, sizeof *g_jobs);
        g_jobs[g_njobs].base = *base;
        g_jobs[g_njobs].tcw = tcw;
        g_jobs[g_njobs].t = t;
        g_njobs++;
        g_job_texels += total;
    } else
        decode_levels(base, tcw, regs, vram, t->texels, t->level_off, !g_tex_ref);
    g_tc_bytes += (size_t)total * 4;
    g_tc_decodes++;
    hostprof_count(HOSTCNT_TEX_DECODE, 1);
    return t;
}

uint32_t pvr_texture_decode(uint32_t tsp, uint32_t tcw, const uint32_t *regs, const uint8_t *vram, uint32_t *out,
                            int reference) {
    init_spread();
    texdesc base = describe(tsp & 0x3F, tcw, regs);
    uint32_t off[16];
    uint32_t total = level_layout(&base, off);
    if (out) decode_levels(&base, tcw, regs, vram, out, off, !reference);
    return total;
}

/* per-frame lookup (tcw, tsp size bits) -> rlist texture index */
#define FT_CAP 4096u
static struct { uint32_t tcw, tsp; int32_t idx; uint64_t frame; } g_ft[FT_CAP];

static int32_t texture_for(pvr_rlist *rl, uint32_t tsp, uint32_t tcw, const uint32_t *regs, const uint8_t *vram) {
    tsp &= 0x3F;
    uint32_t s = (uint32_t)rl_mix64(tcw, tsp) & (FT_CAP - 1);
    for (uint32_t probe = 0; probe < FT_CAP; probe++, s = (s + 1) & (FT_CAP - 1)) {
        if (g_ft[s].frame != g_tc_frame) break;
        if (g_ft[s].tcw == tcw && g_ft[s].tsp == tsp) return g_ft[s].idx;
    }
    texdesc base = describe(tsp, tcw, regs);
    uint64_t key = texture_identity(&base, tsp, tcw, regs, vram);
    pvr_texture *t = tc_find(key);
    if (!t) { t = decode_texture(&base, tcw, key, regs, vram); tc_insert(t); }
    t->last_use = g_tc_frame;
    rl->textures = rlist_grow((void *)rl->textures, &rl->cap_tex, rl->ntex + 1, sizeof *rl->textures);
    rl->textures[rl->ntex++] = t;
    int32_t idx = (int32_t)(rl->ntex - 1);
    /* the picture of one of our renders to texture: where its texels are in
     * that render's GPU picture (pvr.h pvr_rtt_ref; the decoded texels stay
     * the fallback) */
    pvr_rtt_ref ref;
    if (pvr_rtt_live && vram == sh4rt_vram() &&
        pvr_rtt_lookup(base.start, base.format, !base.twiddled && !base.vq && base.levels == 1, base.stride, base.width,
                       base.height, &ref)) {
        if (!rl->has_rtt) {   /* the textures before this one: none */
            rl->rtt = rlist_grow(rl->rtt, &rl->cap_rtt, rl->cap_tex, sizeof *rl->rtt);
            for (uint32_t i = 0; i + 1 < rl->ntex; i++) rl->rtt[i].id = -1;
            rl->has_rtt = 1;
        }
    } else ref.id = -1;
    if (rl->has_rtt) {
        rl->rtt = rlist_grow(rl->rtt, &rl->cap_rtt, rl->ntex, sizeof *rl->rtt);
        rl->rtt[idx] = ref;
    }
    if (g_ft[s].frame != g_tc_frame) {   /* free slot found above (else the table is full: no memo) */
        g_ft[s].frame = g_tc_frame;
        g_ft[s].tcw = tcw;
        g_ft[s].tsp = tsp;
        g_ft[s].idx = idx;
    }
    return idx;
}

/* pvr.h */
int pvr_rtt_wide_draw(const pvr_rlist *rl, const pvr_draw *dr, const pvr_rtt_ref *r, int wide) {
    if (!wide || dr->st.screen2d || !r->wide3d) return 0;
    if (r->wide3d & PVR_RTT_WIDE_FRAME) return 1;
    if (!(r->wide3d & PVR_RTT_WIDE_CORNER) || !dr->count) return 0;
    float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
    for (uint32_t k = dr->first; k < dr->first + dr->count && k < rl->nverts; k++) {
        const pvr_vertex *v = &rl->verts[k];
        x0 = fminf(x0, v->x);
        x1 = fmaxf(x1, v->x);
        y0 = fminf(y0, v->y);
        y1 = fmaxf(y1, v->y);
    }
    return x0 <= 0.5f && x1 >= (float)rl->frame.width - 0.5f && y0 <= 0.5f && y1 >= (float)rl->frame.height - 0.5f;
}

/* ------------------------------------------------------------------------
 * Background plane (ISP_BACKGND_T: a polygon stored in VRAM at PARAM_BASE)
 * ---------------------------------------------------------------------- */
static void background(const uint32_t *regs, const uint8_t *vram, pvr_strip *s, pvr_vertex v4[4]) {
    uint32_t tag = R(ISP_BACKGND_T);
    /* Every game but Illbleed (the console, probe disc 7: BG_TAG_ADDR): tag offset in bits 2:0, tag
     * address (words) in bits 23:3, skip in 26:24, as KOS and Flycast read it.
     * STILLBLEED keeps its released reading (maintenance-only: its frames
     * must not change). */
    const int own = !sh4rt_game_is_illbleed();
    uint32_t addr = own ? (tag >> 3) & 0x1FFFFFu : tag & 0x1FFFFFu;
    uint32_t base = ((R(PARAM_BASE) & 0xF00000u) + addr * 4) & VRAM_MASK;
    uint32_t skip = (tag >> 24) & 7, stride = (3 + skip) * 4;
    uint32_t ptr = base + 12 + (own ? tag & 7 : (tag >> 21) & 7) * stride;
    if (pvr_render_pending && vram == sh4rt_vram()) {   /* renders in flight that write these words: completed first */
        uint32_t lo = 0xFFFFFFFFu, hi = 0;
        for (uint32_t a = base & ~3u; a < ptr + 3 * stride + 32; a += 4) {
            uint32_t o = pvr_vram32_off(a & VRAM_MASK);
            if (o < lo) lo = o;
            if (o + 4 > hi) hi = o + 4;
        }
        pvr_render_pending_read(lo, hi);
    }
    memset(s, 0, sizeof *s);
    s->list = 0;
    s->isp = load32(vram, base);
    s->tsp = load32(vram, base + 4);
    s->tcw = load32(vram, base + 8);
    int textured = (s->isp >> 25) & 1, small = (s->isp >> 22) & 1, offset = (s->isp >> 24) & 1;
    pvr_vertex v[3];
    memset(v, 0, sizeof v);
    for (int i = 0; i < 3; i++) {
        uint32_t p = ptr;
        v[i].x = rlist_f32(load32(vram, p));
        v[i].y = rlist_f32(load32(vram, p + 4));
        p += 12;
        if (textured) {
            if (small) {
                uint32_t uv = load32(vram, p);
                v[i].u = rlist_f32(uv & 0xFFFF0000u);
                v[i].v = rlist_f32(uv << 16);
                p += 4;
            } else {
                v[i].u = rlist_f32(load32(vram, p));
                v[i].v = rlist_f32(load32(vram, p + 4));
                p += 8;
            }
        }
        v[i].base = load32(vram, p);
        p += 4;
        if (offset) v[i].offset = load32(vram, p);
        ptr += stride;
    }
    float depth = rlist_f32(R(ISP_BACKGND_D)) - 1e-6f;
    if (!(depth > 1e-11f)) depth = 1e-11f;
    if (own) {
        /* the plane over its own three vertices; the fourth corner completes
         * the parallelogram (the plane's colours and u/v extrapolated, as the
         * ISP interpolates them across the whole tile area) */
        pvr_vertex d = v[2];
        d.x = v[1].x + v[2].x - v[0].x;
        d.y = v[1].y + v[2].y - v[0].y;
        d.u = v[1].u + v[2].u - v[0].u;
        d.v = v[1].v + v[2].v - v[0].v;
        uint32_t cb = 0, co = 0;
        for (int sh = 0; sh < 32; sh += 8) {
            int b = (int)((v[1].base >> sh) & 255) + (int)((v[2].base >> sh) & 255) - (int)((v[0].base >> sh) & 255);
            int o = (int)((v[1].offset >> sh) & 255) + (int)((v[2].offset >> sh) & 255) - (int)((v[0].offset >> sh) & 255);
            cb |= (uint32_t)(b < 0 ? 0 : b > 255 ? 255 : b) << sh;
            co |= (uint32_t)(o < 0 ? 0 : o > 255 ? 255 : o) << sh;
        }
        d.base = cb;
        d.offset = co;
        v4[0] = v[0]; v4[1] = v[1]; v4[2] = v[2]; v4[3] = d;
        for (int i = 0; i < 4; i++) v4[i].z = depth;
        s->isp = (s->isp & 0x1FFFFFFFu) | (7u << 29);
        s->isp &= ~(3u << 27);
        s->first = 0;
        s->count = 4;
        return;
    }
    float scale = ((R(SCALER_CTL) >> 16) & 1) ? 2.f : 1.f;
    if (!textured) {
        v[0].x = -256.f * scale; v[0].y = 0;
        v[1].x = 896.f * scale;  v[1].y = 0;
        v[2].x = v[0].x;         v[2].y = 480.f;
    } else {
        if (v[2].x == v[1].x) { v[2].x = v[0].x; v[2].u = v[0].u; }
        float du = (v[1].u - v[0].u) * .4f;
        v[0].x = (v[0].x - 256.f) * scale; v[0].u -= du;
        v[1].x = (v[1].x + 256.f) * scale; v[1].u += du;
        v[2].x = (v[2].x - 256.f) * scale; v[2].u -= du;
    }
    pvr_vertex d = v[2];
    d.x = v[1].x;
    d.u = v[1].u;
    v4[0] = v[0]; v4[1] = v[1]; v4[2] = v[2]; v4[3] = d;
    for (int i = 0; i < 4; i++) v4[i].z = depth;
    s->isp = (s->isp & 0x1FFFFFFFu) | (7u << 29);
    s->isp &= ~(3u << 27);
    s->first = 0;
    s->count = 4;
}

/* ------------------------------------------------------------------------
 * Draw list
 * ---------------------------------------------------------------------- */
typedef struct {
    const pvr_strip *s;
    const pvr_vertex *v[3];
    float key;
    uint32_t seq;
} tri_ref;

static int cmp_tri(const void *pa, const void *pb) {
    const tri_ref *a = (const tri_ref *)pa, *b = (const tri_ref *)pb;
    if (a->key < b->key) return -1;
    if (a->key > b->key) return 1;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

static void make_state(pvr_draw_state *st, const pvr_strip *s, uint32_t pass, int32_t tex, int bump, int screen2d) {
    memset(st, 0, sizeof *st);
    st->screen2d = (uint8_t)screen2d;
    st->list = (uint8_t)pass;
    st->depth_mode = (uint8_t)(s->isp >> 29);
    st->depth_write = !(s->isp & (1u << 26)) && pass != 2;
    st->blend = pass == 2;
    st->src_factor = (uint8_t)(s->tsp >> 29);
    st->dst_factor = (uint8_t)((s->tsp >> 26) & 7);
    st->textured = (s->isp >> 25) & 1;
    st->offset = (s->isp >> 24) & 1;
    st->use_alpha = (s->tsp >> 20) & 1;
    st->ignore_tex_alpha = (s->tsp >> 19) & 1;
    st->shading = (uint8_t)((s->tsp >> 6) & 3);
    st->fog = (uint8_t)((s->tsp >> 22) & 3);
    st->linear = ((s->tsp >> 13) & 3) != 0;
    st->clamp_u = (s->tsp >> 16) & 1;
    st->clamp_v = (s->tsp >> 15) & 1;
    st->flip_u = (s->tsp >> 18) & 1;
    st->flip_v = (s->tsp >> 17) & 1;
    st->bumpmap = (uint8_t)bump;
    st->texture = tex;
    if (s->clip_mode >= 2) {
        st->clip_mode = (uint8_t)s->clip_mode;
        st->clip[0] = (uint16_t)(s->clip[0] * 32);
        st->clip[1] = (uint16_t)(s->clip[1] * 32);
        st->clip[2] = (uint16_t)((s->clip[2] + 1) * 32);
        st->clip[3] = (uint16_t)((s->clip[3] + 1) * 32);
    }
}

static float area_of(const pvr_vertex *a, const pvr_vertex *b, const pvr_vertex *c) {
    return (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
}

/* the strip's three vertices, flat shading resolved (the last vertex's
 * colours), wound positively */
static void tri_verts(const pvr_strip *s, const pvr_vertex *const v[3], float area, pvr_vertex o[3]) {
    o[0] = *v[0]; o[1] = *v[1]; o[2] = *v[2];
    if (!(s->isp & (1u << 23))) {   /* flat shading: the last vertex's colours */
        o[0].base = o[1].base = o[2].base;
        o[0].offset = o[1].offset = o[2].offset;
    }
    if (area < 0) { pvr_vertex t = o[1]; o[1] = o[2]; o[2] = t; }   /* positive winding */
}

/* the draw state of a strip's parameter set (second: TSP2 / TCW2) */
static void strip_state(pvr_rlist *rl, pvr_draw_state *st, const pvr_strip *s, int second, uint32_t pass,
                        const uint32_t *regs, const uint8_t *vram, int screen2d) {
    pvr_strip t = *s;
    if (second) { t.tsp = s->tsp2; t.tcw = s->tcw2; }
    int32_t tex = -1;
    int bump = 0;
    if (t.isp & (1u << 25)) {
        tex = texture_for(rl, t.tsp, t.tcw, regs, vram);
        bump = ((t.tcw >> 27) & 7) == 4;
    }
    make_state(st, &t, pass, tex, bump, screen2d);
}

/* append one triangle with the strip's state, merging with the previous
 * draw; mod (PVR_MOD_*) as decided by pvr_rlist_build, v2 = the second
 * parameter set's vertices for PVR_MOD_TWO */
static void emit_tri(pvr_rlist *rl, const pvr_strip *s, uint32_t pass, const pvr_vertex *const v[3],
                     const uint32_t *regs, const uint8_t *vram, int screen2d, uint8_t mod,
                     const pvr_vertex *const v2[3]) {
    rl->triangles++;
    float area = area_of(v[0], v[1], v[2]);
    uint32_t cull = (s->isp >> 27) & 3;
    if (area == 0 || area != area || (cull == 2 && area < 0) || (cull == 3 && area > 0)) { rl->culled++; return; }
    pvr_draw_state st, st2;
    strip_state(rl, &st, s, 0, pass, regs, vram, screen2d);
    memset(&st2, 0, sizeof st2);
    if (mod == PVR_MOD_TWO) strip_state(rl, &st2, s, 1, pass, regs, vram, screen2d);
    pvr_vertex o[3];
    tri_verts(s, v, area, o);
    uint32_t first = rl->nverts;
    rl->verts = rlist_grow(rl->verts, &rl->cap_verts, rl->nverts + 3, sizeof(pvr_vertex));
    memcpy(rl->verts + rl->nverts, o, sizeof o);
    if (mod == PVR_MOD_TWO && !rl->verts2) {   /* first two-parameter draw: verts2 starts as a copy */
        rl->cap_verts2 = 0;
        rl->verts2 = rlist_grow(NULL, &rl->cap_verts2, rl->cap_verts, sizeof(pvr_vertex));
        memcpy(rl->verts2, rl->verts, (size_t)rl->nverts * sizeof(pvr_vertex));
    }
    if (rl->verts2) {
        rl->verts2 = rlist_grow(rl->verts2, &rl->cap_verts2, rl->nverts + 3, sizeof(pvr_vertex));
        if (mod == PVR_MOD_TWO) tri_verts(s, v2, area, rl->verts2 + rl->nverts);
        else memcpy(rl->verts2 + rl->nverts, o, sizeof o);
    }
    rl->nverts += 3;
    if (rl->ndraws) {
        pvr_draw *last = &rl->draws[rl->ndraws - 1];
        if (last->first + last->count == first && !memcmp(&last->st, &st, sizeof st) && last->mod == mod &&
            !memcmp(&last->st2, &st2, sizeof st2)) {
            last->count += 3;
            return;
        }
    }
    rl->draws = rlist_grow(rl->draws, &rl->cap_draws, rl->ndraws + 1, sizeof(pvr_draw));
    pvr_draw *d = &rl->draws[rl->ndraws++];
    memset(d, 0, sizeof *d);
    d->st = st;
    d->first = first;
    d->count = 3;
    d->mod = mod;
    d->st2 = st2;
}

/* second-set vertices of a strip triangle (same indices in l->verts2) */
static void tri_verts2(const pvr_list *l, const pvr_vertex *const v[3], const pvr_vertex *v2[3]) {
    for (int k = 0; k < 3; k++) v2[k] = l->verts2 + (v[k] - l->verts);
}

/* triangles of a strip: v[i-2], v[i-1], v[i] with the first two swapped on
 * odd i to keep the strip's winding */
static void strip_tri(const pvr_strip *s, const pvr_vertex *verts, uint32_t i, const pvr_vertex *v[3]) {
    v[0] = &verts[s->first + i - 2];
    v[1] = &verts[s->first + i - 1];
    v[2] = &verts[s->first + i];
    if (i & 1) { const pvr_vertex *t = v[0]; v[0] = v[1]; v[1] = t; }
}

/* ------------------------------------------------------------------------
 * Settings: widescreen factor and per-pixel translucency sorting
 * ---------------------------------------------------------------------- */
static float g_wide = -1.f;
static int g_wide_auto;   /* aspect "auto": the factor follows the output (pvr_wide_auto_output) */
static int g_oit = -1;

float pvr_wide_factor(void) {
    if (g_wide < 0.f) {
        float a = 4.f / 3.f;
        const char *e = getenv("ILLBLEED_ASPECT");
        if (e && *e) {
            float x = 0.f, y = 0.f;
            if ((e[0] == 'a' || e[0] == 'A') && (e[1] == 'u' || e[1] == 'U')) {   /* auto */
                g_wide_auto = 1;
                a = 16.f / 9.f;   /* until the first output size (pvr_display.c, at start-up) */
            } else if ((e[0] == 'x' || e[0] == 'X') && sscanf(e + 1, "%f", &x) == 1 && x > 0.f) {
                /* x<factor>: the widescreen factor itself, exactly (a replay's tape: replay.c) */
                pvr_set_wide_factor(x);
                return g_wide;
            } else if (sscanf(e, "%f:%f", &x, &y) == 2 && x > 0.f && y > 0.f) a = x / y;
            else if (sscanf(e, "%f", &x) == 1 && x > 0.f) a = x;
        }
        pvr_set_wide_factor(a / (4.f / 3.f));
    }
    return g_wide;
}
void pvr_set_wide_factor(float wide) {
    if (!(wide >= 1.001f)) wide = 1.f;   /* narrower than 4:3 is not supported: 4:3 */
    if (wide > 4.f) wide = 4.f;
    g_wide = wide;
}
int pvr_wide_auto(void) {
    (void)pvr_wide_factor();   /* ILLBLEED_ASPECT read */
    return g_wide_auto;
}
void pvr_set_wide_auto(int on) {
    (void)pvr_wide_factor();
    g_wide_auto = on != 0;
}
int pvr_wide_auto_output(int w, int h) {
    if (!pvr_wide_auto()) return 0;
    float wide = dm_auto_wide(w, h);
    if (!(wide >= 1.f)) return 0;   /* unknown size (minimised): keep the last */
    float before = g_wide;
    pvr_set_wide_factor(wide);
    if (g_wide == before) return 0;
    fprintf(stderr, "[pvr] aspect auto: output %dx%d -> %.4f:1 (widescreen x%.4f)\n", w, h, 4.f / 3.f * g_wide, g_wide);
    return 1;
}
int pvr_oit_enabled(void) {
    if (g_oit < 0) {
        const char *e = getenv("ILLBLEED_OIT");
        g_oit = !(e && e[0] == '0');
    }
    return g_oit;
}
void pvr_set_oit(int on) { g_oit = on != 0; }
static int g_modvol = -1;
int pvr_modvol_enabled(void) {
    if (g_modvol < 0) {
        const char *e = getenv("ILLBLEED_MODVOL");
        g_modvol = !(e && e[0] == '0');
    }
    return g_modvol;
}
void pvr_set_modvol(int on) { g_modvol = on != 0; }
static int g_screen_frame;   /* pvr_set_screen_frame: the frame is screen space throughout */
void pvr_set_screen_frame(int on) { g_screen_frame = on != 0; }
/* D2's screen filters: two full-frame translucent quads, each a 128x128
 * texture (one VQ) stretched over the whole 640x480 frame, darken the
 * picture in play (the dark-room shading) and through the fades.  2D by the
 * priority grid (1/w 0.25), they were pillarboxed: the picture beside the
 * 4:3 centre was left lighter, a visible 4:3 frame that flashed in at the
 * cut from a scene to play.  A full-frame textured quad that magnifies its
 * texture 2x or more is such a filter, stretched over the wide picture like
 * the world under it; a full-screen picture (the title's art, 1024x512 at
 * texel for pixel) keeps its 4:3 shape.  D2 only (Illbleed unchanged). */
static int screen_filter(const pvr_strip *s, const pvr_vertex *v, const pvr_frame_params *f) {
    if (g_sh4rt_game != SH4RT_GAME_D2 || !(s->isp & (1u << 25)) || s->count != 4) return 0;
    float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
    for (uint32_t i = 0; i < 4; i++) {
        const pvr_vertex *p = &v[s->first + i];
        x0 = fminf(x0, p->x); x1 = fmaxf(x1, p->x); y0 = fminf(y0, p->y); y1 = fmaxf(y1, p->y);
        u0 = fminf(u0, p->u); u1 = fmaxf(u1, p->u); v0 = fminf(v0, p->v); v1 = fmaxf(v1, p->v);
    }
    if (x0 > 1.f || y0 > 1.f || x1 < (float)f->width - 1.f || y1 < (float)f->height - 1.f) return 0;
    const float tw = (float)(8u << ((s->tsp >> 3) & 7)), th = (float)(8u << (s->tsp & 7));
    return (u1 - u0) * tw * 2.f <= x1 - x0 && (v1 - v0) * th * 2.f <= y1 - y0;
}
/* D2's screen fans: the final boss's fight darkens the picture with a fan of
 * untextured 2D triangles (1/w 0.2222, gouraud: clear at the centre, black
 * at the rim) from the frame's exact centre out to a ring beyond the 4:3
 * frame (report 223217: 36 a frame, x -70 .. 710).  Pillarboxed, the 3D
 * beside the 4:3 centre stayed bright, a 4:3 box.  An untextured 2D strip
 * with a vertex at the frame's centre and one beyond its edge is such a
 * full-screen effect: stretched over the wide picture like the world under
 * it (its ring then still reaches past the wide edges).  D2 only. */
static int screen_fans_on(void) {   /* ILLBLEED_SCREEN_FANS=0: left 2D (the 0.5.8 4:3 box; A/B checks) */
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("ILLBLEED_SCREEN_FANS");
        on = !(e && *e == '0');
    }
    return on;
}
static int screen_fan(const pvr_strip *s, const pvr_vertex *v, const pvr_frame_params *f) {
    if (g_sh4rt_game != SH4RT_GAME_D2 || (s->isp & (1u << 25)) || !screen_fans_on()) return 0;
    const float cx = (float)f->width * .5f, cy = (float)f->height * .5f;
    int centre = 0, beyond = 0;
    for (uint32_t i = 0; i < s->count; i++) {
        const pvr_vertex *p = &v[s->first + i];
        if (fabsf(p->x - cx) < .01f && fabsf(p->y - cy) < .01f) centre = 1;
        else if (p->x < 0.f || p->x > (float)f->width || p->y < 0.f || p->y > (float)f->height) beyond = 1;
    }
    return centre && beyond;
}

/* ILLBLEED_WIDE_2D_LOG=N (tests): every N widescreen renders, what became of
 * the full-screen 2D effects in them: D2's screen fans and filters stretched
 * with the world, and the 2D strips left in the 4:3 centre (pillarboxed)
 * that reach past the 4:3 frame's edge or cover the whole frame (a 4:3 box
 * beside the wide 3D: report 223217's fan before 0.5.8).  Counts since the
 * last line. */
static int strip_2d(const pvr_strip *s, const pvr_vertex *verts);
static void wide2d_log(const pvr_list *l, const pvr_frame_params *f, const uint8_t *is2d, float zoom) {
    static int every = -1;
    static uint32_t renders, with_fans, fans, filters, past, full;
    static char example[200];   /* the first boxed strip since the last line */
    if (every < 0) {
        const char *e = getenv("ILLBLEED_WIDE_2D_LOG");
        every = e ? atoi(e) : 0;
    }
    if (every <= 0 || f->wide <= 1.f) return;
    uint32_t nf = 0;
    for (uint32_t si = 0; si < l->nstrips; si++) {
        const pvr_strip *s = &l->strips[si];
        if (!(s->list == 0 || s->list == 2 || s->list == 4) || s->count < 3) continue;
        if (zoom == 1.f && strip_2d(s, l->verts)) {
            if (screen_fan(s, l->verts, f)) nf++;
            else if (screen_filter(s, l->verts, f)) filters++;
        }
        if (!is2d[si]) continue;
        float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
        for (uint32_t i = 0; i < s->count; i++) {
            const pvr_vertex *p = &l->verts[s->first + i];
            x0 = fminf(x0, p->x); x1 = fmaxf(x1, p->x); y0 = fminf(y0, p->y); y1 = fmaxf(y1, p->y);
        }
        /* past a side of the 4:3 frame and at least half its width: a screen-wide layer, not a
         * sprite drifting off the edge or the game's tiny off-screen quads */
        int is_past = (x0 < -0.5f || x1 > (float)f->width + 0.5f) && x1 - x0 >= (float)f->width * .5f;
        int is_full = !is_past && x0 <= 0.5f && x1 >= (float)f->width - 0.5f && y0 <= 0.5f && y1 >= (float)f->height - 0.5f;
        past += is_past;
        full += is_full;
        if ((is_past || is_full) && !example[0]) {
            float u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
            for (uint32_t i = 0; i < s->count; i++) {
                const pvr_vertex *p = &l->verts[s->first + i];
                u0 = fminf(u0, p->u); u1 = fmaxf(u1, p->u); v0 = fminf(v0, p->v); v1 = fmaxf(v1, p->v);
            }
            snprintf(example, sizeof example,
                     "render %u: list %u, %u vertices, %s %ux%u u %.3f..%.3f v %.3f..%.3f, x %.1f..%.1f, y %.1f..%.1f, "
                     "1/w %.4f, colour %08X", renders, s->list, s->count, (s->isp & (1u << 25)) ? "textured" : "untextured",
                     8u << ((s->tsp >> 3) & 7), 8u << (s->tsp & 7), u0, u1, v0, v1, x0, x1, y0, y1, l->verts[s->first].z,
                     l->verts[s->first].base);
        }
    }
    fans += nf;
    with_fans += nf != 0;
    if (++renders < (uint32_t)every) return;
    fprintf(stderr, "[wide2d] %u renders: screen fans stretched %u (in %u renders), screen filters stretched %u; "
                    "2D left in the 4:3 centre: %u past its edge, %u full-frame%s%s%s\n",
            renders, fans, with_fans, filters, past, full, example[0] ? " (the first: " : "", example,
            example[0] ? ")" : "");
    renders = with_fans = fans = filters = past = full = 0;
    example[0] = 0;
}

static float g_zoom = 1.f;   /* pvr_set_zoom: the 4:3 picture zoomed (D2's cutscene zoom) */
void pvr_set_zoom(float z) { g_zoom = z > 1.f && z < 4.f ? z : 1.f; }
static int g_pillar;         /* pvr_set_pillar: black outside the 4:3 centre (D2's rifle scope) */
void pvr_set_pillar(int on) { g_pillar = on != 0; }

/* Pillarbox (pvr_set_pillar): two opaque black quads over everything outside
 * the 4:3 centre, x pre-divided by `wide` as 3D is (the backends stretch 3D
 * by `wide` about the centre, so [cx - cx / wide, cx + cx / wide] is the 4:3
 * centre of the wide picture).  Translucent list, drawn last: source ONE,
 * destination ZERO (plain black), depth test "always", at the frame's
 * nearest 1/w (so the per-pixel sort puts them in front as well). */
static void emit_pillars(pvr_rlist *rl, const uint32_t *regs, const uint8_t *vram) {
    const pvr_frame_params *f = &rl->frame;
    const float cx = (float)f->width * .5f, h = (float)f->height, in = cx / f->wide;
    float zmax = 0.f;
    for (uint32_t i = 0; i < rl->nverts; i++)
        if (rl->verts[i].z > zmax && rl->verts[i].z < 1e30f) zmax = rl->verts[i].z;
    if (!(zmax > 0.f)) zmax = 1.f;
    pvr_strip s;
    memset(&s, 0, sizeof s);
    s.list = 2;
    s.isp = (7u << 29) | (1u << 26);   /* depth "always", no depth write, no cull, flat, untextured */
    s.tsp = (1u << 29) | (2u << 22);   /* ONE, ZERO; no fog */
    s.count = 4;
    const float xs[2][2] = {{-8.f, cx - in}, {cx + in, (float)f->width + 8.f}};
    for (int k = 0; k < 2; k++) {
        pvr_vertex v[4];
        memset(v, 0, sizeof v);
        v[0].x = xs[k][0]; v[0].y = 0.f;
        v[1].x = xs[k][1]; v[1].y = 0.f;
        v[2].x = xs[k][0]; v[2].y = h;
        v[3].x = xs[k][1]; v[3].y = h;
        for (int i = 0; i < 4; i++) { v[i].z = zmax; v[i].base = 0xFF000000u; }
        for (uint32_t i = 2; i < 4; i++) {
            const pvr_vertex *tv[3];
            strip_tri(&s, v, i, tv);
            emit_tri(rl, &s, 2, tv, regs, vram, 0, PVR_MOD_NONE, NULL);
        }
    }
}
/* Zoom (pvr_set_zoom, pvr.h "Widescreen"): every vertex scaled by `zoom`
 * about the frame's centre, x pre-divided by `wide` as 3D is (the backends
 * stretch every draw of such a frame by `wide`, all being 3D).  User clips
 * follow, except one covering the whole frame. */
static float zoom_x(float x, float cx, float k) { return cx + (x - cx) * k; }
static void zoom_frame(pvr_rlist *rl, float zoom) {
    const pvr_frame_params *f = &rl->frame;
    const float cx = (float)f->width * .5f, cy = (float)f->height * .5f, kx = zoom / f->wide, ky = zoom;
    for (uint32_t i = 0; i < rl->nverts; i++) {
        rl->verts[i].x = zoom_x(rl->verts[i].x, cx, kx);
        rl->verts[i].y = zoom_x(rl->verts[i].y, cy, ky);
        if (rl->verts2) {
            rl->verts2[i].x = rl->verts[i].x;
            rl->verts2[i].y = rl->verts[i].y;
        }
    }
    for (uint32_t i = 0; i < rl->nmvtris; i++)
        for (int k = 0; k < 3; k++) {
            rl->mvtris[i].x[k] = zoom_x(rl->mvtris[i].x[k], cx, kx);
            rl->mvtris[i].y[k] = zoom_x(rl->mvtris[i].y[k], cy, ky);
        }
    for (uint32_t i = 0; i < rl->ndraws; i++) {
        pvr_draw_state *st[2] = {&rl->draws[i].st, &rl->draws[i].st2};
        for (int k = 0; k < 2; k++) {
            uint16_t *c = st[k]->clip;
            if (st[k]->clip_mode < 2 || (c[0] == 0 && c[1] == 0 && c[2] >= f->width && c[3] >= f->height)) continue;
            float x0 = floorf(zoom_x(c[0], cx, kx)), x1 = ceilf(zoom_x(c[2], cx, kx));
            float y0 = floorf(zoom_x(c[1], cy, ky)), y1 = ceilf(zoom_x(c[3], cy, ky));
            c[0] = (uint16_t)(x0 < 0.f ? 0.f : x0);
            c[1] = (uint16_t)(y0 < 0.f ? 0.f : y0);
            c[2] = (uint16_t)(x1 < 0.f ? 0.f : x1 > 65535.f ? 65535.f : x1);
            c[3] = (uint16_t)(y1 < 0.f ? 0.f : y1 > 65535.f ? 65535.f : y1);
        }
    }
}

uint32_t pvr_wide_pad(uint32_t w, float wide, unsigned scale) {
    if (!(wide > 1.f)) return 0;
    return (uint32_t)((double)w * scale * (wide - 1.f) * 0.5 + 0.5);
}

/* Screen-space 2D strip (see pvr.h, "Widescreen"): one 1/w for every vertex,
 * and either at least 0.5 (a priority p = 1/(1/w) of 2 or less: text such as
 * "Could not perform autoload." steps p by 0.00001 per glyph from 1.01498)
 * or at least 0.05 (p <= 20) with 1000 p within 0.02 of an integer.  The
 * game puts its 2D layers at 1/w = 1/p (HUD 1.106..1.115, menus 10..12.7,
 * title 2.0..10.006, measured).  3D that near and exactly facing the camera
 * does not occur in the captured frames (flat 3D strips there have
 * 1/w <= 0.027); between 0.05 and 0.5 the priority grid keeps chance
 * matches at 4%.
 * The 1/w must be exactly one value: camera-facing 3D at a fixed distance
 * comes out of the projection equal only up to rounding (see
 * camera_attached below). */
static int strip_2d(const pvr_strip *s, const pvr_vertex *verts) {
    if (s->count < 3) return 0;
    float z = verts[s->first].z;
    if (!(z > 0.f) || !(z < 1e30f)) return 0;
    for (uint32_t i = 1; i < s->count; i++)
        if (verts[s->first + i].z != z) return 0;
    /* D2: one of the 1/w values Ninja's 2D functions drew at (d2_wide.c),
     * priorities up to 3040 (1/w 0.00033) */
    if (g_sh4rt_game == SH4RT_GAME_D2 && d2_wide_2d_layer(z)) return 1;
    if (!(z >= 0.05f)) return 0;
    if (z >= 0.5f) return 1;
    double q = 1000.0 / (double)z;
    return fabs(q - floor(q + 0.5)) <= 0.02;
}

/* Camera-attached 3D (pvr.h, "Widescreen"): models the game places at a
 * fixed distance in front of the camera, facing it, such as the story
 * intro's name cards ("KEVIN KERTSMAN": textured quads at view depth 1.5,
 * 1/w 0.6667) and a black frame around a flashback (1/w 0.9524).  They go
 * through Ninja's projection, so the widened projection squeezes them like
 * any 3D and they must be stretched back with the 3D; but their 1/w is one
 * value up to rounding.  Per vertex the projection's FDIVs differ by a few
 * ulps on most frames (card corners 0x3F2AAAAA/AB/AC, relative spread
 * 1.8e-7 .. 2.4e-5) and agree exactly on others (an on-screen card at
 * 0x3F2AAAAA x4), which made a card flip between 3D (4:3 size) and 2D
 * (squeezed to 1/wide) from frame to frame.  The game's screen-space 2D
 * (Ninja's 2D functions) writes 1/w = 1/priority, exactly one value.
 * So: a strip whose 1/w spreads by more than nothing but at most 1e-4
 * (relative) is camera-attached 3D, and so is every exact-flat strip of the
 * same frame with the same list, texture word and 1/w within 1e-3 (the
 * cards share one texture; the copies the game parks off screen spread on
 * every frame).  Other 3D at 1/w >= 0.05 in the intro spreads >= 2.4e-4 per
 * triangle and much more per strip. */
#define NOISE_MAX 1e-4
#define FAMILY_TOL 1e-3
static int strip_noisy_flat(const pvr_strip *s, const pvr_vertex *verts, float *z_out) {
    if (s->count < 3) return 0;
    float lo = verts[s->first].z, hi = lo;
    for (uint32_t i = 1; i < s->count; i++) {
        float v = verts[s->first + i].z;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (!(lo >= 0.05f) || !(hi < 1e30f) || !(hi > lo)) return 0;
    *z_out = hi;
    return ((double)hi - (double)lo) / (double)hi <= NOISE_MAX;
}

/* Perspective in a render (screen-space frames, pvr_set_screen_frame): a
 * strip of lists 0/2/4 whose 1/w spreads by more than rounding (NOISE_MAX,
 * relative), i.e. geometry through a projection.  Illbleed's map is all
 * exact-flat strips (each piece one 1/w: 0.2222 on the priority grid,
 * 0.223..0.234 off it), while the game state already says "map" for about 20
 * renders that still draw the fading world (thousands of such triangles,
 * 1/w down to 0.002).  Measured: 0 in 719 map renders (HK00A, HK09A), >= 2801
 * triangles in each of the 44 world renders under the flag. */
static int has_perspective(const pvr_list *l) {
    for (uint32_t si = 0; si < l->nstrips; si++) {
        const pvr_strip *s = &l->strips[si];
        if (!(s->list == 0 || s->list == 2 || s->list == 4) || s->count < 3) continue;
        float lo = l->verts[s->first].z, hi = lo;
        for (uint32_t i = 1; i < s->count; i++) {
            float v = l->verts[s->first + i].z;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        if (hi > 0.f && hi < 1e30f && ((double)hi - (double)lo) / (double)hi > NOISE_MAX) return 1;
    }
    return 0;
}

/* Untextured and one colour (base ARGB) at every vertex that is drawn
 * (flat shading: each triangle's last one): extending it to the wide picture
 * stretches no image.  Gradients and textures do not qualify. */
static int uniform_colour(uint32_t isp, const pvr_vertex *v, uint32_t n) {
    if (isp & (1u << 25) || n < 3) return 0;
    uint32_t from = (isp & (1u << 23)) ? 0 : 2;
    for (uint32_t i = from + 1; i < n; i++)
        if (v[i].base != v[from].base) return 0;
    return 1;
}

/* ---- Modifier volumes that reach behind the camera (near clamp) ----
 * Ninja's njCnkModVertex (0x8C1360AC, SDK) projects a modifier volume vertex
 * as x = X sx / w + cx with 1/w from FDIV, but when the view depth w is not
 * above 1e-5 (literal 0x8C13611C) it uses 1/w = 1e5 (0x8C136120) instead:
 * the vertex keeps the signs of its view X, Y and lands "at infinity" with
 * the nearest possible depth, though it really lies behind the camera.  There
 * is no clipping anywhere.  Illbleed's character shadows are one volume per
 * bone: three rings of 4 vertices, the bone's outline (top), the outline
 * moved along the light by L (middle) and by 2L (bottom), 20 triangles; the
 * light is fixed in the world and points toward the default camera behind
 * the player, so the bottom ring routinely passes behind the camera (43 of
 * 55 volumes in the starting area).  The real hardware draws these clamped
 * triangles the same way (it rasterises what the TA is given), and where the
 * eye is near a volume (a free-camera view beside or in front of the player)
 * the wrong far end makes the volume's parity wrong over a screen-wide wedge:
 * the dark triangle from the player's head that flashes as the idle
 * animation moves the bones.
 * The game's intent is a volume cut at the camera.  The clamped vertex's
 * view X, Y survive the clamp (X sx = (x - cx) / 1e5), and the volume's rings
 * are collinear (bottom = top + 2 (middle - top), residual ~1e-7), so its
 * true depth is recovered from the line through two in-front vertices of the
 * same volume.  Where the middle ring is behind the camera too: the line
 * through the previous volume's vertices (the 28-triangle volumes come in
 * chains, one outline extruded step by step), else the frame's extrusion
 * direction (one light: every column of every volume in a frame measured
 * parallel to 1e-5) from an in-front vertex; a frame with no column to
 * measure it on (the camera flying into her head for first person: both
 * extruded rings behind it) uses the last frame's (mv_frame_dir, below).  The volume is then clipped at the plane w = NEAR_W and capped
 * there (a fan over the cut's segments, in front of everything), the standard
 * z-pass shadow-volume fix: a closed volume again, toggling exactly where the
 * game's 3D volume is.  Volumes without clamped vertices pass unchanged;
 * those whose clamped vertices are not on such a line are dropped when no
 * receiver on screen is near enough to be inside them (receiver_zmax,
 * below), else pass unchanged (ILLBLEED_MV_NEARCLIP=0: never change them). */
#define MV_CLAMP_Z 100000.0f   /* njCnkModVertex's 1/w for w <= 1e-5 */
#define MV_CX 320.0            /* Ninja's screen centre (_nj_screen_, 0x8C1C8A64) */
#define MV_CY 240.0
#define NEAR_W 0.05            /* the cut plane (view units; the volumes start at w ~ 10) */
#define MV_MAXT 64             /* triangles of a volume the line search takes */
#define MV_MAXT_KNOWN 128      /* ... with every clamped vertex's position from the game (mvw_find) */

typedef struct { double X, Y, w; float x, y, z; int clamped; } mv_vtx;
static uint64_t g_mv_nearclip_done, g_mv_nearclip_failed;   /* volumes cut / clamped but not on a line (MV log) */

/* The true view position of clamped volume vertices, from the game (pvr.h
 * pvr_mv_note_clamped: D2's projection keeps w in its output buffer).  A
 * volume with only two rings (D2's flashlight beam: a near ring behind the
 * camera, a far ring in front, joined by one quad per column) has no second
 * in-front vertex on a column and no common extrusion direction, so its
 * clamped vertices cannot be found on a line; with the game's w they are
 * known.  Keyed by the clamped vertex's exact screen x, y; a small table
 * overwritten in turn (stale entries for the same x, y bits are the same
 * vertex).  Empty for a game that does not report them: nothing changes. */
#define MVW_CAP 4096u
static struct { uint32_t xb, yb; double X, Y, w; int used; } g_mvw[MVW_CAP];
static uint64_t g_mvw_noted, g_mvw_found;
static uint32_t mvw_slot(uint32_t xb, uint32_t yb) { return (uint32_t)rl_mix64(xb, yb) & (MVW_CAP - 1); }
void pvr_mv_note_clamped(float x, float y, double X, double Y, double w) {
    uint32_t xb, yb;
    memcpy(&xb, &x, 4);
    memcpy(&yb, &y, 4);
    uint32_t s = mvw_slot(xb, yb);
    g_mvw[s].xb = xb;
    g_mvw[s].yb = yb;
    g_mvw[s].X = X;
    g_mvw[s].Y = Y;
    g_mvw[s].w = w;
    g_mvw[s].used = 1;
    g_mvw_noted++;
}
static int mvw_find(float x, float y, mv_vtx *p) {
    uint32_t xb, yb;
    memcpy(&xb, &x, 4);
    memcpy(&yb, &y, 4);
    uint32_t s = mvw_slot(xb, yb);
    if (!g_mvw[s].used || g_mvw[s].xb != xb || g_mvw[s].yb != yb || !(g_mvw[s].w <= 1.0001e-5)) return 0;
    p->X = g_mvw[s].X;
    p->Y = g_mvw[s].Y;
    p->w = g_mvw[s].w;
    return 1;
}
/* every clamped vertex of the volume has its true position noted */
static int mvw_all_known(const pvr_mvtri *t, uint32_t n) {
    mv_vtx p;
    for (uint32_t i = 0; i < n; i++)
        for (int j = 0; j < 3; j++)
            if (t[i].z[j] == MV_CLAMP_Z && !mvw_find(t[i].x[j], t[i].y[j], &p)) return 0;
    return 1;
}

static int nearclip_enabled(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("ILLBLEED_MV_NEARCLIP");
        on = !(e && e[0] == '0');
    }
    return on;
}

/* the volume's vertices (exact float matches) with view coordinates; the
 * clamped ones reconstructed on an extrusion line; 0 if that fails */
static int mv_view_coords(const pvr_mvtri *t, uint32_t n, const pvr_mvtri *prev, uint32_t nprev, mv_vtx *v,
                          uint32_t *nv, uint32_t cap, uint16_t (*idx)[3], const double *dir, double *dir_out) {
    *nv = 0;
    for (uint32_t i = 0; i < n + nprev; i++)
        for (int j = 0; j < 3; j++) {
            const pvr_mvtri *ti = i < n ? &t[i] : &prev[i - n];
            if (i >= n && ti->z[j] == MV_CLAMP_Z) continue;   /* the previous volume: in-front vertices only */
            uint32_t k = 0;
            while (k < *nv && !(v[k].x == ti->x[j] && v[k].y == ti->y[j] && v[k].z == ti->z[j])) k++;
            if (k == *nv) {
                if (*nv == cap) return 0;
                mv_vtx *p = &v[(*nv)++];
                p->x = ti->x[j]; p->y = ti->y[j]; p->z = ti->z[j];
                p->clamped = p->z == MV_CLAMP_Z;
                if (!(p->z > 0.f) || !(p->z <= MV_CLAMP_Z) || !(fabsf(p->x) < 1e30f) || !(fabsf(p->y) < 1e30f)) return 0;
                if (p->clamped && mvw_find(p->x, p->y, p)) {
                    p->clamped = 2;   /* the game's own position: no line needed */
                    g_mvw_found++;
                } else if (p->clamped) {
                    p->X = (p->x - MV_CX) / (double)MV_CLAMP_Z;
                    p->Y = (p->y - MV_CY) / (double)MV_CLAMP_Z;
                    p->w = 0;
                } else {
                    p->w = 1.0 / (double)p->z;
                    p->X = (p->x - MV_CX) * p->w;
                    p->Y = (p->y - MV_CY) * p->w;
                }
            }
            if (i < n) idx[i][j] = (uint16_t)k;
        }
    int failed = 0;
    for (uint32_t c = 0; c < *nv; c++) {
        if (v[c].clamped != 1) continue;
        double best = 1e-4, bw = 0, bX = 0, bY = 0;
        int found = 0;
        for (uint32_t a = 0; a < *nv; a++) {
            if (v[a].clamped) continue;
            for (uint32_t b = 0; b < *nv; b++) {
                if (b == a || v[b].clamped) continue;
                double dX = v[b].X - v[a].X, dY = v[b].Y - v[a].Y, dw = v[b].w - v[a].w, tt, res, scale;
                if (fabs(dX) >= fabs(dY)) {
                    if (dX == 0) continue;
                    tt = (v[c].X - v[a].X) / dX;
                    res = fabs(v[a].Y + tt * dY - v[c].Y);
                } else {
                    tt = (v[c].Y - v[a].Y) / dY;
                    res = fabs(v[a].X + tt * dX - v[c].X);
                }
                scale = fabs(v[c].X) + fabs(v[c].Y) + 1e-6;
                double w = v[a].w + tt * dw;
                if (tt > 1.0 && w <= 1.0001e-5 && res / scale < best) {
                    best = res / scale;
                    bw = w;
                    bX = v[a].X + tt * dX;
                    bY = v[a].Y + tt * dY;
                    found = 1;
                    if (dir_out) { dir_out[0] = dX; dir_out[1] = dY; dir_out[2] = dw; }
                }
            }
        }
        /* no second in-front vertex on its column (the camera is close: the
         * middle ring is behind it too): the frame's extrusion direction
         * (one light for every volume) from any in-front vertex */
        if (!found && dir) {
            double dd = dir[0] * dir[0] + dir[1] * dir[1];
            for (uint32_t a = 0; a < *nv && dd > 0; a++) {
                if (v[a].clamped) continue;
                double ex = v[c].X - v[a].X, ey = v[c].Y - v[a].Y;
                double s = (ex * dir[0] + ey * dir[1]) / dd;
                double res = fabs(ex * dir[1] - ey * dir[0]) / sqrt(dd);
                double scale = fabs(v[c].X) + fabs(v[c].Y) + 1e-6;
                double w = v[a].w + s * dir[2];
                if (s > 0 && w <= 1.0001e-5 && res / scale < best) {
                    best = res / scale;
                    bw = w;
                    bX = v[a].X + s * dir[0];
                    bY = v[a].Y + s * dir[1];
                    found = 1;
                }
            }
        }
        if (!found) {
            if (!dir_out) return 0;
            failed = 1;   /* finding the frame direction: the other columns may still have it */
            continue;
        }
        v[c].X = bX; v[c].Y = bY; v[c].w = bw;
    }
    return !failed;
}

static void mv_emit(pvr_rlist *rl, const pvr_mvtri *proto, const mv_vtx *p[3]) {
    rl->mvtris = rlist_grow(rl->mvtris, &rl->cap_mvtris, rl->nmvtris + 2, sizeof(pvr_mvtri));
    pvr_mvtri t = *proto;
    t.mode = 0;
    for (int j = 0; j < 3; j++) {
        if (p[j]->clamped || p[j]->z == 0.f) {   /* a cut point or a recovered vertex: project */
            t.x[j] = (float)(p[j]->X / p[j]->w + MV_CX);
            t.y[j] = (float)(p[j]->Y / p[j]->w + MV_CY);
            t.z[j] = (float)(1.0 / p[j]->w);
        } else {                                  /* an untouched vertex keeps its exact values */
            t.x[j] = p[j]->x; t.y[j] = p[j]->y; t.z[j] = p[j]->z;
        }
    }
    rl->mvtris[rl->nmvtris++] = t;
}

static mv_vtx mv_cut(const mv_vtx *a, const mv_vtx *b) {
    double s = (NEAR_W - a->w) / (b->w - a->w);
    mv_vtx r;
    memset(&r, 0, sizeof r);
    r.X = a->X + s * (b->X - a->X);
    r.Y = a->Y + s * (b->Y - a->Y);
    r.w = NEAR_W;
    return r;   /* z == 0: projected by mv_emit */
}

/* one volume [t, t + n) (its last triangle carries the volume instruction):
 * 1 if it was clipped and capped into rl, 0 to copy it unchanged (no
 * clamped vertex), -1 if it has clamped vertices that cannot be
 * reconstructed (the caller copies it unchanged or drops it) */
static int mv_nearclip(pvr_rlist *rl, const pvr_mvtri *t, uint32_t n, const pvr_mvtri *prev, uint32_t nprev,
                       const double *dir) {
    enum { CAP = 3 * MV_MAXT_KNOWN, MAXT = MV_MAXT_KNOWN };
    mv_vtx v[CAP];
    uint16_t idx[MAXT][3];
    uint32_t nv;
    if (!nearclip_enabled()) return 0;
    int any = 0, culls = 0;
    for (uint32_t i = 0; i < n; i++) {
        culls |= t[i].cull >= 2;
        for (int j = 0; j < 3; j++) any |= t[i].z[j] == MV_CLAMP_Z;
    }
    if (!any) return 0;
    if (n > MAXT || culls) return -1;   /* clipping and caps would need their winding */
    /* the vertex cap as before for volumes the line search takes (same results) */
    if (!mv_view_coords(t, n, prev, nprev, v, &nv, n > MV_MAXT ? CAP : 3 * MV_MAXT, idx, dir, NULL)) return -1;
    g_mv_nearclip_done++;
    uint32_t first = rl->nmvtris;
    mv_vtx seg[MAXT][2];
    uint32_t nseg = 0;
    for (uint32_t i = 0; i < n; i++) {
        const mv_vtx *p[3] = {&v[idx[i][0]], &v[idx[i][1]], &v[idx[i][2]]};
        int in[3], nin = 0;
        for (int j = 0; j < 3; j++) nin += in[j] = p[j]->w >= NEAR_W;
        if (nin == 3) { mv_emit(rl, &t[i], p); continue; }
        if (nin == 0) continue;
        /* the clipped polygon (3 or 4 corners) in order, and the cut segment */
        mv_vtx cut[2], poly_store[2];
        const mv_vtx *poly[4];
        int np = 0, nc = 0;
        for (int j = 0; j < 3; j++) {
            const mv_vtx *a = p[j], *b = p[(j + 1) % 3];
            if (in[j]) poly[np++] = a;
            if (in[j] != in[(j + 1) % 3]) {
                cut[nc] = mv_cut(a, b);
                poly_store[nc] = cut[nc];
                poly[np++] = &poly_store[nc];
                nc++;
            }
        }
        for (int k = 1; k + 1 < np; k++) {
            const mv_vtx *q[3] = {poly[0], poly[k], poly[k + 1]};
            mv_emit(rl, &t[i], q);
        }
        if (nc == 2 && nseg < MAXT) { seg[nseg][0] = cut[0]; seg[nseg][1] = cut[1]; nseg++; }
    }
    /* the cap: triangles (seg[0][0], a, b) over the cut's segments; their
     * parity covers the inside of the closed cut outline(s) */
    for (uint32_t s = 1; s < nseg; s++) {
        const mv_vtx *q[3] = {&seg[0][0], &seg[s][0], &seg[s][1]};
        mv_emit(rl, &t[n - 1], q);
    }
    rl->mvtris = rlist_grow(rl->mvtris, &rl->cap_mvtris, rl->nmvtris + 1, sizeof(pvr_mvtri));
    if (rl->nmvtris == first) {   /* all cut away: a degenerate triangle still ends the volume */
        pvr_mvtri e = t[n - 1];
        for (int j = 0; j < 3; j++) { e.x[j] = 0; e.y[j] = 0; e.z[j] = 1; }
        rl->mvtris[rl->nmvtris++] = e;
    }
    rl->mvtris[rl->nmvtris - 1].mode = t[n - 1].mode;
    for (uint32_t i = first; i < rl->nmvtris; i++) rl->mvtris[i].cull = 0;
    return 1;
}

/* The frame's extrusion direction in view space (X sx, Y sy, w): Illbleed's
 * shadow volumes all extrude along one light (measured: every column of every
 * volume in a frame has the same direction to 1e-5).  Taken from the first
 * volume with its clamped vertices on lines through two of its in-front
 * vertices; else from the first clamped vertex on such a line at all (the
 * camera flying into her head for first person: both extruded rings of most
 * volumes are behind it, and only a few columns of the chained volumes still
 * have two vertices in front); 0 if there is none. */
static int mv_frame_dir(const pvr_list *l, double *dir) {
    enum { CAP = 192, MAXT = MV_MAXT };
    mv_vtx v[CAP];
    uint16_t idx[MAXT][3];
    for (int any_column = 0; any_column < 2; any_column++) {
        uint32_t nv, s = 0;
        for (uint32_t i = 0; i < l->nmv; i++) {
            if (!l->mv[i].mode || l->mv[i].mode > 2) continue;
            uint32_t n = i + 1 - s;
            int clamped = 0, pure = 1;
            for (uint32_t k = s; k <= i; k++) {
                pure &= l->mv[k].list == l->mv[i].list;
                for (int j = 0; j < 3; j++) clamped |= l->mv[k].z[j] == MV_CLAMP_Z;
            }
            dir[0] = dir[1] = dir[2] = 0;
            if (pure && clamped && n <= MAXT) {
                int whole = mv_view_coords(&l->mv[s], n, NULL, 0, v, &nv, CAP, idx, NULL, dir);
                if ((whole || any_column) && dir[0] * dir[0] + dir[1] * dir[1] > 0) return 1;
            }
            s = i + 1;
        }
    }
    dir[0] = dir[1] = dir[2] = 0;
    return 0;
}

/* The last frame direction found (copy_volumes).  The light is fixed in the
 * world, so the view-space direction only changes when the camera turns; a
 * frame without one of its own (all of the fly-in's middle part) uses the
 * last.  It only reconstructs a clamped vertex that lies on its line from
 * an in-front vertex of the same volume (mv_view_coords' 1e-4 test), so a
 * stale direction after the camera turned leaves the volumes as they are. */
static double g_mv_last_dir[3];
static int g_mv_have_last_dir;

/* A near-clamped volume that cannot be reconstructed (no frame direction:
 * an in-game close-up straight into the light, e.g. Eriko's face in the
 * HH00A cutscene, report 20261211-090730) still bounds where it can be.
 * Its vertices are in front of the camera (1/w as sent) or behind it
 * (clamped: true w <= 1e-5), so the whole closed volume, inside the convex
 * hull of its vertices, has w <= the largest w of its in-front vertices:
 * 1/w >= zfront, the smallest 1/w among them.  A receiver (PCW bit 7) whose
 * visible part is all farther (1/w < zfront) is never inside it, and the
 * game's 3D volume affects nothing on screen; the clamped triangles would
 * only flip the parity over wrong wedges (the black slivers over the
 * background behind her).  Such a volume is dropped, which is what a
 * parity of 0 everywhere does for inclusion and exclusion alike.
 *
 * The largest 1/w of receiver geometry on screen ([0, w) x [0, h) in guest
 * coordinates: the wide picture's 3D maps back to it too), per phase: 0
 * opaque and punch-through (volume list 1), 1 translucent (list 3).  Each
 * triangle is clipped to the screen and 1/w (linear in screen space) taken
 * at the clipped corners; anything not finite counts as "in reach". */
static double tri_onscreen_zmax(const pvr_vertex *a, const pvr_vertex *b, const pvr_vertex *c, double w, double h) {
    double p[9][3], q[9][3];
    int n = 3;
    const pvr_vertex *v[3] = {a, b, c};
    for (int i = 0; i < 3; i++) {
        if (!isfinite(v[i]->x) || !isfinite(v[i]->y) || !isfinite(v[i]->z)) return INFINITY;
        p[i][0] = v[i]->x; p[i][1] = v[i]->y; p[i][2] = v[i]->z;
    }
    for (int e = 0; e < 4 && n; e++) {   /* x >= 0, x <= w, y >= 0, y <= h */
        int ax = e >= 2;
        double lim = e == 1 ? w : e == 3 ? h : 0, sg = e == 1 || e == 3 ? -1 : 1;
        int m = 0;
        for (int i = 0; i < n; i++) {
            const double *s = p[i], *t = p[(i + 1) % n];
            double ds = sg * (s[ax] - lim), dt = sg * (t[ax] - lim);
            if (ds >= 0) memcpy(q[m++], s, sizeof q[0]);
            if ((ds >= 0) != (dt >= 0)) {
                double k = ds / (ds - dt);
                for (int j = 0; j < 3; j++) q[m][j] = s[j] + k * (t[j] - s[j]);
                m++;
            }
        }
        n = m;
        memcpy(p, q, (size_t)n * sizeof q[0]);
    }
    double zmax = -INFINITY;
    for (int i = 0; i < n; i++)
        if (p[i][2] > zmax) zmax = p[i][2];
    return zmax;
}
static void receiver_zmax(const pvr_list *l, double w, double h, double *zr) {
    zr[0] = zr[1] = -INFINITY;
    for (uint32_t si = 0; si < l->nstrips; si++) {
        const pvr_strip *s = &l->strips[si];
        if (!(s->pcw & (1u << 7)) || s->count < 3) continue;
        int ph = s->list == 2 ? 1 : s->list == 0 || s->list == 4 ? 0 : -1;
        if (ph < 0) continue;
        const pvr_vertex *v = &l->verts[s->first];
        for (uint32_t i = 0; i + 2 < s->count; i++) {
            double z = tri_onscreen_zmax(&v[i], &v[i + 1], &v[i + 2], w, h);
            if (z > zr[ph]) zr[ph] = z;
        }
    }
}
/* the smallest 1/w of the volume's in-front vertices; 0 if it is not made
 * of in-front and clamped vertices only */
static double mv_zfront(const pvr_mvtri *t, uint32_t n) {
    double zf = INFINITY;
    for (uint32_t i = 0; i < n; i++)
        for (int j = 0; j < 3; j++) {
            float z = t[i].z[j];
            if (z == MV_CLAMP_Z) continue;
            if (!(z > 0.f) || !(z < MV_CLAMP_Z) || !isfinite(t[i].x[j]) || !isfinite(t[i].y[j])) return 0;
            if (z < zf) zf = z;
        }
    return isfinite(zf) ? zf : 0;
}
static uint64_t g_mv_dropped;   /* near-clamped volumes dropped: no receiver in reach (MV log) */

/* Modifier volume triangles into the render list (near-clamped volumes cut
 * at the camera, above; culling resolved) and which phases have a closed
 * volume: bit 0 opaque (list 1), bit 1 translucent (list 3). */
static uint32_t copy_volumes(pvr_rlist *rl, const pvr_list *l, double scr_w, double scr_h) {
    uint32_t phases = 0;
    double zr[2];
    int have_zr = 0;
    rl->mvtris = rlist_grow(rl->mvtris, &rl->cap_mvtris, l->nmv + 1, sizeof(pvr_mvtri));
    uint32_t start[4] = {0, 0, 0, 0};   /* per list: where its open volume starts in rl->mvtris */
    pvr_mvtri prev[64];
    uint32_t nprev = 0, prev_list = 0;
    double dir[3];
    int have_dir = 0;
    if (nearclip_enabled() && l->nmv) {
        if (mv_frame_dir(l, dir)) {
            memcpy(g_mv_last_dir, dir, sizeof dir);
            g_mv_have_last_dir = have_dir = 1;
        } else if (g_mv_have_last_dir) {
            memcpy(dir, g_mv_last_dir, sizeof dir);
            have_dir = 1;
        }
    }
    for (uint32_t i = 0; i < l->nmv; i++) {
        pvr_mvtri t = l->mv[i];
        if (t.list != 1 && t.list != 3) continue;
        if (t.mode > 2) t.mode = 0;   /* reserved instructions: a normal triangle (none seen) */
        rl->mvtris = rlist_grow(rl->mvtris, &rl->cap_mvtris, rl->nmvtris + 1, sizeof(pvr_mvtri));
        rl->mvtris[rl->nmvtris++] = t;
        if (!t.mode) continue;
        int kept = 1;
        /* a closed volume: the triangles of its list since the last one ended
         * (volumes of the two lists do not interleave in the frames seen; a
         * volume with another list's triangles inside is left as it is) */
        uint32_t s = start[t.list], n = rl->nmvtris - s;
        int pure = 1;
        for (uint32_t k = s; k < rl->nmvtris && pure; k++) pure = rl->mvtris[k].list == t.list;
        /* larger volumes only when the game gave every clamped vertex's
         * position (mvw_find: D2's flashlight beam, 92 triangles) */
        if (pure && (n <= MV_MAXT || (n <= MV_MAXT_KNOWN && nearclip_enabled() && mvw_all_known(&rl->mvtris[s], n)))) {
            pvr_mvtri buf[MV_MAXT_KNOWN];
            memcpy(buf, &rl->mvtris[s], n * sizeof *buf);
            rl->nmvtris = s;
            /* the previous volume as the game sent it: a chain of volumes
             * (an outline extruded twice, one volume per step) has the line
             * through a clamped vertex there */
            int r = mv_nearclip(rl, buf, n, prev, prev_list == t.list ? nprev : 0, have_dir ? dir : NULL);
            if (r < 0) {   /* not reconstructable: dropped if no receiver on screen can be inside (above) */
                double zf = mv_zfront(buf, n);
                if (!have_zr) { receiver_zmax(l, scr_w, scr_h, zr); have_zr = 1; }
                kept = !(zf > 0 && zr[t.list == 3] * (1 + 1e-4) < zf);
                if (kept) g_mv_nearclip_failed++;
                else g_mv_dropped++;
            }
            if (r <= 0 && kept) {
                memcpy(&rl->mvtris[s], buf, n * sizeof *buf);
                rl->nmvtris = s + n;
            }
            if (n <= MV_MAXT) {
                memcpy(prev, buf, n * sizeof *buf);
                nprev = n;
                prev_list = t.list;
            } else {
                nprev = 0;
            }
        } else {
            nprev = 0;
        }
        if (kept) phases |= t.list == 1 ? 1u : 2u;
        start[1] = start[3] = rl->nmvtris;
    }
    for (uint32_t i = 0; i < rl->nmvtris; i++) {
        pvr_mvtri *t = &rl->mvtris[i];
        float area = (t->x[1] - t->x[0]) * (t->y[2] - t->y[0]) - (t->x[2] - t->x[0]) * (t->y[1] - t->y[0]);
        t->culled = area == 0 || area != area || (t->cull == 2 && area < 0) || (t->cull == 3 && area > 0);
    }
    return phases;
}

/* how a strip is affected by modifier volumes: PCW bit 7 in a phase that
 * has volumes; FPU_SHAD_SCALE bit 8 = cheap shadow, else the second
 * parameter set (two-volume polygons only) */
static uint8_t strip_mod(const pvr_strip *s, uint32_t phases, uint32_t shad) {
    if (!(s->pcw & (1u << 7))) return PVR_MOD_NONE;
    if (!(phases & (s->list == 2 ? 2u : 1u))) return PVR_MOD_NONE;
    if (shad & 0x100) return PVR_MOD_SHADOW;
    return s->two ? PVR_MOD_TWO : PVR_MOD_NONE;
}

/* ILLBLEED_MV_LOG: what the game does with modifier volumes */
static void mv_log(const pvr_list *l, uint32_t shad) {
    static int left = -1;
    static uint64_t renders;
    renders++;
    if (left < 0) { const char *e = getenv("ILLBLEED_MV_LOG"); left = e ? atoi(e) : 0; }
    if (left <= 0) return;
    uint32_t mvt[4] = {0}, mode[4][3] = {{0}}, vols[4] = {0}, cullm[4] = {0};
    float zlo = 1e30f, zhi = -1e30f;
    int flat = 1;
    for (uint32_t i = 0; i < l->nmv; i++) {
        const pvr_mvtri *t = &l->mv[i];
        uint32_t li = t->list & 3;
        mvt[li]++;
        mode[li][t->mode > 2 ? 2 : t->mode]++;
        if (t->mode == 1 || t->mode == 2) vols[li]++;
        cullm[li] |= 1u << t->cull;
        for (int k = 0; k < 3; k++) {
            if (t->z[k] < zlo) zlo = t->z[k];
            if (t->z[k] > zhi) zhi = t->z[k];
            if (t->z[k] != l->mv[0].z[0]) flat = 0;
        }
    }
    /* affected (PCW bit 7) strips / triangles per list, and how many have two volumes */
    uint32_t aff_s[5] = {0}, aff_t[5] = {0}, aff_two[5] = {0}, two_only[5] = {0};
    for (uint32_t i = 0; i < l->nstrips; i++) {
        const pvr_strip *s = &l->strips[i];
        uint32_t li = s->list < 5 ? s->list : 0, n = s->count >= 3 ? s->count - 2 : 0;
        if (s->pcw & (1u << 7)) { aff_s[li]++; aff_t[li] += n; if (s->two) aff_two[li]++; }
        else if (s->two) two_only[li]++;
    }
    if (!l->nmv && !aff_s[0] && !aff_s[2] && !aff_s[4] && !two_only[0] && !two_only[2] && !two_only[4]) return;
    left--;
    fprintf(stderr,
            "[mv] render %llu: OPMV %u tris (normal %u, inside-last %u, outside-last/reserved %u, cull modes 0x%X) "
            "TRMV %u tris (normal %u, inside-last %u, outside-last %u, cull 0x%X) volumes %u/%u, MV hdr PCW6 %u, "
            "z %.4g..%.4g%s | affected strips/tris OP %u/%u PT %u/%u TR %u/%u (two-volume %u/%u/%u; unaffected "
            "two-volume %u/%u/%u) | FPU_SHAD_SCALE 0x%03X (%s, %u/256) | near-clamped volumes so far: cut %llu, "
            "dropped (no receiver in reach) %llu, left as they are %llu; clamped vertices placed from the game's w %llu\n",
            (unsigned long long)renders, mvt[1], mode[1][0], mode[1][1], mode[1][2], cullm[1], mvt[3],
            mode[3][0], mode[3][1], mode[3][2], cullm[3], vols[1], vols[3], l->mv_pcw6, l->nmv ? zlo : 0.f,
            l->nmv ? zhi : 0.f, l->nmv && flat ? " (one z)" : "", aff_s[0], aff_t[0], aff_s[4], aff_t[4], aff_s[2],
            aff_t[2], aff_two[0], aff_two[4], aff_two[2], two_only[0], two_only[4], two_only[2], shad & 0x1FF,
            (shad & 0x100) ? "cheap shadow" : "two parameters", shad & 0xFF,
            (unsigned long long)g_mv_nearclip_done, (unsigned long long)g_mv_dropped,
            (unsigned long long)g_mv_nearclip_failed, (unsigned long long)g_mvw_found);
}

void pvr_rlist_build(pvr_rlist *rl, const pvr_list *l, const uint32_t *regs, const uint8_t *vram) {
    init_spread();
    g_tc_frame++;
    rl->nverts = rl->ndraws = rl->ntex = 0;
    rl->has_rtt = 0;
    rl->triangles = rl->culled = rl->unsupported = rl->translucent_sorted = 0;
    free(rl->verts2);   /* allocated again by the first two-parameter draw */
    rl->verts2 = NULL;
    rl->cap_verts2 = 0;
    rl->nmvtris = 0;
    const uint32_t shad = R(FPU_SHAD_SCALE) & 0x1FF;
    mv_log(l, shad);
    const uint32_t gclip = R(TA_GLOB_TILE_CLIP);
    uint32_t phases = pvr_modvol_enabled()
                          ? copy_volumes(rl, l, ((gclip & 63) + 1) * 32.0, (((gclip >> 16) & 15) + 1) * 32.0)
                          : 0;
    if (!phases) rl->nmvtris = 0;   /* no closed volume: nothing can be inside */

    pvr_frame_params *f = &rl->frame;
    uint32_t clip = R(TA_GLOB_TILE_CLIP);
    f->width = ((clip & 63) + 1) * 32;
    f->height = (((clip >> 16) & 15) + 1) * 32;
    f->alpha_ref = (float)(R(PT_ALPHA_REF) & 255);
    f->fog_col_table = (R(FOG_COL_RAM) & 0xFFFFFFu) | 0xFF000000u;
    f->fog_col_vertex = (R(FOG_COL_VERT) & 0xFFFFFFu) | 0xFF000000u;
    uint32_t d = R(FOG_DENSITY);
    f->fog_density = (float)((d >> 8) & 255) / 128.f * exp2f((float)(int8_t)(d & 255));
    for (int i = 0; i < 128; i++) f->fog_table[i] = (uint16_t)R(FOG_TABLE + 4u * (uint32_t)i);
    f->wide = pvr_wide_factor();
    f->autosort = 0;
    f->shadow_scale = shad;
    /* the console's pixel rules (probe discs 6-9): every game but Illbleed,
     * whose released frames stay as they are (maintenance-only) */
    f->hw = sh4rt_game_is_illbleed() ? 0u : PVR_HW_RULES;
    f->half_offset = R(HALF_OFFSET) & 7u;

    /* screen-space 2D strips (widescreen policy, pvr.h): flat-1/w layers;
     * full-width ones of one flat colour (fades, covers, bars) are extended
     * over the wide picture: no image is ever stretched.  In 2D-only frames
     * too: skipping an intro covers the 4:3 picture with a full-screen white
     * or black 2D quad while the flat-colour background plane is extended,
     * so a 4:3 cover left coloured side bars. */
    static uint8_t *is2d;
    static uint32_t cap2d;
    is2d = rlist_grow(is2d, &cap2d, l->nstrips + 1, 1);
    /* a screen-space frame (the in-game map, pvr_set_screen_frame): every
     * strip is 2D, whatever its 1/w.  The map's explored-area pieces are
     * exact-flat screen-space quads at 1/w 0.2222 (on the priority grid, 2D
     * by the test) next to ones at 0.223..0.234 (off it, 3D by the test);
     * stretching only the latter by `wide` slid them apart as the map was
     * scrolled.  Only when the render has no perspective: the game state
     * turns to the map ~20 renders before the world stops being drawn
     * (it fades out), and all-2D squeezed that world into the 4:3 centre
     * (v0.7.19 play-test). */
    const int all2d = g_screen_frame && f->wide > 1.f && !has_perspective(l);
    /* a zoomed frame (pvr_set_zoom): the whole 4:3 picture is scaled as one,
     * so nothing is 2D */
    const float zoom = f->wide > 1.f ? g_zoom : 1.f;
    for (uint32_t si = 0; si < l->nstrips; si++) {
        const pvr_strip *s = &l->strips[si];
        is2d[si] = zoom == 1.f && (s->list == 0 || s->list == 2 || s->list == 4) &&
                   (all2d ? s->count >= 3 : strip_2d(s, l->verts) && !screen_filter(s, l->verts, f) &&
                                                !screen_fan(s, l->verts, f));
    }
    /* camera-attached 3D: exact-flat strips of a family that also has a
     * strip with rounding-level 1/w spread are 3D too.  At 4:3 too: there
     * the flag only selects the HUD filter (hostopt.h hud_filter), which
     * must not flip on a name card from frame to frame either. */
    if (!all2d) {
        static struct { uint32_t list, tcw; float z; } *fam;
        static uint32_t cap_fam;
        uint32_t nfam = 0;
        for (uint32_t si = 0; si < l->nstrips; si++) {
            const pvr_strip *s = &l->strips[si];
            float z;
            if (is2d[si] || !(s->list == 0 || s->list == 2 || s->list == 4) || !strip_noisy_flat(s, l->verts, &z)) continue;
            fam = rlist_grow(fam, &cap_fam, nfam + 1, sizeof *fam);
            fam[nfam].list = s->list;
            fam[nfam].tcw = s->tcw;
            fam[nfam].z = z;
            nfam++;
        }
        for (uint32_t si = 0; nfam && si < l->nstrips; si++) {
            if (!is2d[si]) continue;
            const pvr_strip *s = &l->strips[si];
            float z = l->verts[s->first].z;
            for (uint32_t k = 0; k < nfam; k++)
                if (fam[k].list == s->list && fam[k].tcw == s->tcw && fabsf(fam[k].z - z) <= FAMILY_TOL * z) {
                    is2d[si] = 0;
                    break;
                }
        }
    }
    for (uint32_t si = 0; si < l->nstrips; si++) {
        if (!is2d[si]) continue;
        const pvr_strip *s = &l->strips[si];
        float x0 = l->verts[s->first].x, x1 = x0;
        for (uint32_t i = 1; i < s->count; i++) {
            float x = l->verts[s->first + i].x;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
        }
        if (x0 <= 0.5f && x1 >= (float)f->width - 0.5f && uniform_colour(s->isp, l->verts + s->first, s->count))
            is2d[si] = 0;
    }
    /* a full-frame 2D copy of one of our renders to texture kept with its
     * wide columns (pvr_rtt_wide_copy) is stretched with the world, so it
     * covers the wide picture and samples those columns (D2's final boss
     * afterimage: the scene at VRAM 0x6C6800, 512x480 written, drawn back
     * over the frame and faded; a 4:3 box before).  Widescreen only */
    if (f->wide > 1.f && (pvr_rtt_live || pvr_render_pending) && vram == sh4rt_vram()) {
        for (uint32_t si = 0; si < l->nstrips; si++) {
            const pvr_strip *s = &l->strips[si];
            if (!is2d[si] || !(s->isp & (1u << 25))) continue;
            float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
            for (uint32_t i = 0; i < s->count; i++) {
                const pvr_vertex *p = &l->verts[s->first + i];
                x0 = fminf(x0, p->x); x1 = fmaxf(x1, p->x); y0 = fminf(y0, p->y); y1 = fmaxf(y1, p->y);
                u0 = fminf(u0, p->u); u1 = fmaxf(u1, p->u); v0 = fminf(v0, p->v); v1 = fmaxf(v1, p->v);
            }
            if (x0 > 0.5f || x1 < (float)f->width - 0.5f || y0 > 0.5f || y1 < (float)f->height - 0.5f) continue;
            const texdesc td = describe(s->tsp, s->tcw, regs);
            /* the render to texture may still be in flight (its first frame drawn back):
             * completed first, as texture_for would for these bytes */
            if (pvr_render_pending) pvr_render_pending_read(td.start, td.start + 8);
            /* a second parameter set on that texture (this strip's, or any
             * other's in the list): rtt_apply leaves it as decoded, so the copy
             * stays 2D (code review D2-3 #3) */
            int second = 0;
            for (uint32_t sj = 0; sj < l->nstrips && !second; sj++) {
                const pvr_strip *o = &l->strips[sj];
                second = o->two && (sj == si || describe(o->tsp2, o->tcw2, regs).start == td.start);
            }
            if (pvr_rtt_live && !second &&
                pvr_rtt_wide_copy(td.start, td.format, !td.twiddled && !td.vq && td.levels == 1, td.stride, td.width,
                                  td.height, u0, u1, v0, v1, f->wide))
                is2d[si] = 0;
        }
    }
    wide2d_log(l, f, is2d, zoom);

    /* background: widescreen extends it only when it is one flat colour;
     * otherwise (textured or shaded) it stays at 4:3 in the centre, over
     * opaque black at its depth across the whole width */
    pvr_strip bg;
    pvr_vertex bgv[4];
    background(regs, vram, &bg, bgv);
    int bg2d = 0;
    if (f->wide > 1.f && zoom == 1.f && !uniform_colour(bg.isp, bgv, 3)) {
        pvr_strip blk = bg;
        pvr_vertex bv[4];
        memcpy(bv, bgv, sizeof bv);
        blk.isp &= ~((1u << 25) | (1u << 24));             /* no texture, no offset */
        blk.tsp = (blk.tsp & ~(3u << 22)) | (2u << 22);    /* no fog */
        for (int i = 0; i < 4; i++) { bv[i].base = 0xFF000000u; bv[i].offset = 0; }
        for (uint32_t i = 2; i < 4; i++) {
            const pvr_vertex *v[3];
            strip_tri(&blk, bv, i, v);
            emit_tri(rl, &blk, 0, v, regs, vram, 0, PVR_MOD_NONE, NULL);
        }
        bg2d = 1;
    }
    for (uint32_t i = 2; i < 4; i++) {
        const pvr_vertex *v[3];
        strip_tri(&bg, bgv, i, v);
        emit_tri(rl, &bg, 0, v, regs, vram, bg2d, PVR_MOD_NONE, NULL);
    }
    /* opaque, then punch-through, in submission order */
    static const uint32_t passes[2] = {0, 4};
    for (int p = 0; p < 2; p++)
        for (uint32_t si = 0; si < l->nstrips; si++) {
            const pvr_strip *s = &l->strips[si];
            if (s->list != passes[p]) continue;
            uint8_t mod = strip_mod(s, phases, shad);
            for (uint32_t i = 2; i < s->count; i++) {
                const pvr_vertex *v[3], *v2[3];
                strip_tri(s, l->verts, i, v);
                if (mod == PVR_MOD_TWO) tri_verts2(l, v, v2);
                emit_tri(rl, s, passes[p], v, regs, vram, is2d[si], mod, v2);
            }
        }
    /* translucent: when the ISP auto-sorts (ISP_FEED_CFG bit 0 = 0), either
     * in submission order for the backend's per-pixel sort (frame.autosort),
     * or per triangle here, farthest first (1/w grows toward the viewer; the
     * key is the triangle's nearest point) */
    static tri_ref *tris;
    static uint32_t cap_tris;
    static uint8_t *tri2d;
    static uint32_t cap_tri2d;
    uint32_t n = 0;
    for (uint32_t si = 0; si < l->nstrips; si++) {
        const pvr_strip *s = &l->strips[si];
        if (s->list != 2) continue;
        for (uint32_t i = 2; i < s->count; i++) {
            tris = rlist_grow(tris, &cap_tris, n + 1, sizeof *tris);
            tri2d = rlist_grow(tri2d, &cap_tri2d, n + 1, 1);
            tri_ref *t = &tris[n];
            strip_tri(s, l->verts, i, t->v);
            t->s = s;
            float z = t->v[0]->z;
            if (t->v[1]->z > z) z = t->v[1]->z;
            if (t->v[2]->z > z) z = t->v[2]->z;
            t->key = z == z ? z : 0;
            tri2d[n] = is2d[si];
            t->seq = n++;
        }
    }
    if (!(R(ISP_FEED_CFG) & 1) && n > 0) {
        if (pvr_oit_enabled()) f->autosort = 1;
        else if (n > 1) qsort(tris, n, sizeof *tris, cmp_tri);
        rl->translucent_sorted = n;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint8_t mod = strip_mod(tris[i].s, phases, shad);
        const pvr_vertex *v2[3];
        if (mod == PVR_MOD_TWO) tri_verts2(l, tris[i].v, v2);
        emit_tri(rl, tris[i].s, 2, tris[i].v, regs, vram, tri2d[tris[i].seq], mod, v2);
    }
    if (g_pillar && f->wide > 1.f && zoom == 1.f) emit_pillars(rl, regs, vram);
    if (zoom != 1.f) zoom_frame(rl, zoom);
    flush_jobs(regs, vram);   /* this frame's texture misses */
    tc_trim();
}

void pvr_rlist_free(pvr_rlist *rl) {
    free(rl->verts);
    free(rl->draws);
    free((void *)rl->textures);
    free(rl->verts2);
    free(rl->mvtris);
    free(rl->rtt);
    memset(rl, 0, sizeof *rl);
}
