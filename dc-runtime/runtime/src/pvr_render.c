/* PowerVR2 frame output: the tile buffer's write to VRAM (FB_W_*) and the
 * display's scan-out (FB_R_*).
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/pvr/pvr_render.cpp (writeFramebuffer, readFramebuffer);
 * see THIRD_PARTY_NOTICES.md.  Changes: C11; VRAM is stored in 64-bit-path
 * order (memory.c), so framebuffer (32-bit path) addresses go through
 * pvr_vram32_off and texture targets index it directly.
 */
#include "pvr.h"
#include "sh4rt.h"
#include "game.h"
#ifdef __SWITCH__
#include "pvr_dk.h"
#endif

#include <stdlib.h>
#include <string.h>

#define VRAM_MASK 0x7FFFFFu
#define R(a) regs[((a) - 0x005F8000u) >> 2]
#define FB_R_CTRL       0x005F8044u
#define FB_W_CTRL       0x005F8048u
#define FB_W_LINESTRIDE 0x005F804Cu
#define FB_R_SOF1       0x005F8050u
#define FB_R_SOF2       0x005F8054u
#define FB_R_SIZE       0x005F805Cu
#define FB_W_SOF1       0x005F8060u
#define FB_X_CLIP       0x005F8068u
#define FB_Y_CLIP       0x005F806Cu
#define SPG_CONTROL     0x005F80D0u
#define VO_CONTROL      0x005F80E8u

/* FB_W_CTRL fb_packmode: 0 KRGB0555, 1 RGB565, 2 ARGB4444, 3 ARGB1555
 * (alpha threshold [23:16]), 4 RGB888 packed, 5 KRGB0888, 6 ARGB8888.
 * FB_W_SOF1 bit 24 = the target is texture memory (render to texture,
 * 64-bit path, 16-bit modes only, channels rounded). */
/* Bytes of VRAM the renderer has written (1 per byte), for statehash.c: the
 * rendered picture differs between the soft and Vulkan backends by design, so
 * guest-state hashes keep it apart.  Kept only when a hash may be taken. */
static uint8_t *g_fbmask;
static int g_fbmask_init;
const uint8_t *pvr_fb_written_mask(void) { return g_fbmask; }
static uint8_t *fbmask(void) {
    if (!g_fbmask_init) {
        g_fbmask_init = 1;
        if (getenv("ILLBLEED_HASH_OUT") || getenv("ILLBLEED_HASH_AT") || getenv("ILLBLEED_HASH_DUMP") ||
            getenv("ILLBLEED_INPUT_SCRIPT"))
            g_fbmask = (uint8_t *)calloc(1, VRAM_MASK + 1u);
    }
    return g_fbmask;
}

/* FB_W_CTRL bit 3 (fb_dither) with a 16-bit pack mode, every game but
 * Illbleed (the console, probe disc 9 DITHER_565 / DITHER_4444): each 8-bit
 * channel, alpha too, gets (M[y & 3][x & 3] << (8 - n)) >> 4 added, saturates,
 * and is truncated to its n bits (x, y: target pixels).  Ours wrote the
 * channels truncated (rounded for texture targets) without it, as STILLBLEED
 * still does: its frames stay as released. */
static const uint8_t k_dither[4][4] = {{5, 13, 7, 15}, {9, 1, 11, 3}, {6, 14, 4, 12}, {10, 2, 8, 0}};
static inline uint32_t dq(uint32_t v, unsigned bits, uint32_t m) {
    v += (m << (8 - bits)) >> 4;
    return (v > 255 ? 255 : v) >> (8 - bits);
}
static uint32_t dither16(uint32_t mode, uint32_t c, uint32_t x, uint32_t y, uint32_t ctrl) {
    const uint32_t m = k_dither[y & 3][x & 3];
    const uint32_t r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255, a = c >> 24;
    switch (mode) {
    case 0: return (((ctrl >> 8) & 0x80) << 8) | dq(r, 5, m) << 10 | dq(g, 5, m) << 5 | dq(b, 5, m);
    case 1: return dq(r, 5, m) << 11 | dq(g, 6, m) << 5 | dq(b, 5, m);
    case 2: return dq(a, 4, m) << 12 | dq(r, 4, m) << 8 | dq(g, 4, m) << 4 | dq(b, 4, m);
    default: return (a >= ((ctrl >> 16) & 255) ? 0x8000u : 0) | dq(r, 5, m) << 10 | dq(g, 5, m) << 5 | dq(b, 5, m);
    }
}

/* hostopt dither (pvr.h): the presented picture with the console's 16-bit
 * dither, the pattern on native pixels (scale x scale host pixels each, the
 * widescreen columns' pattern continuing from the 4:3 picture's) */
int pvr_present_dither_mode(uint32_t fb_w_ctrl) {
    return (fb_w_ctrl & 8u) && (fb_w_ctrl & 7u) <= 3u && !sh4rt_game_is_illbleed() ? (int)(fb_w_ctrl & 7u) : -1;
}
static inline uint32_t dq8(uint32_t v, unsigned bits, uint32_t m) {
    uint32_t e = dq(v, bits, m) << (8 - bits);
    return e | e >> bits;   /* back to 8 bits, the bits replicated as the 16-bit scan-out does */
}
void pvr_present_dither(uint32_t *argb, uint32_t w, uint32_t h, unsigned scale, uint32_t pad, int mode) {
    if (mode < 0 || !scale) return;
    const unsigned rb = mode == 2 ? 4 : 5, gb = mode == 2 ? 4 : mode == 1 ? 6 : 5;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *row = k_dither[(y / scale) & 3];
        uint32_t *p = argb + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            const int32_t q = (int32_t)x - (int32_t)pad;
            const int32_t nx = q >= 0 ? q / (int32_t)scale : (q - (int32_t)scale + 1) / (int32_t)scale;
            const uint32_t m = row[nx & 3], c = p[x];
            p[x] = (c & 0xFF000000u) | dq8((c >> 16) & 255, rb, m) << 16 | dq8((c >> 8) & 255, gb, m) << 8 | dq8(c & 255, rb, m);
        }
    }
}
/* One row of the display framebuffer's 16-bit modes (0-3), 8 pixels at a
 * time with SSE2: the same bits as the per-pixel code (dither16 / the
 * truncation).  The dither is a saturating byte add (dq's min(255, v + d))
 * of each channel's (M << (8 - n)) >> 4 = M >> 1 (5 bits), M >> 2 (6), M (4),
 * with nothing added to alpha outside 4444 (0555 ignores it, 1555 compares it
 * as it is); without the dither nothing is added, and both truncate.  The
 * pattern repeats every 4 pixels, so one vector of adds serves the row.
 * Writes whole groups of 8 pixels: up to 14 bytes after the row's last. */
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define PVR_FB16_SSE2 1
#include <emmintrin.h>
static void fb16_row_sse2(const uint32_t *src, uint32_t n, uint8_t *dst, uint32_t mode, const uint8_t *drow,
                          uint32_t x0, uint32_t kbit, uint32_t at_ref) {
    uint8_t add[16] = {0};
    if (drow) {
        for (int i = 0; i < 4; i++) {
            const uint32_t m = drow[(x0 + (uint32_t)i) & 3u];
            const uint8_t d5 = (uint8_t)(m >> 1), d6 = (uint8_t)(m >> 2), d4 = (uint8_t)m;
            add[4 * i + 0] = mode == 2 ? d4 : d5;                 /* R */
            add[4 * i + 1] = mode == 2 ? d4 : mode == 1 ? d6 : d5;   /* G */
            add[4 * i + 2] = mode == 2 ? d4 : d5;                 /* B */
            add[4 * i + 3] = mode == 2 ? d4 : 0;                  /* A */
        }
    }
    const __m128i D = _mm_loadu_si128((const __m128i *)add), bias = _mm_set1_epi32(0x8000), flip = _mm_set1_epi16(-32768);
    const __m128i k = _mm_set1_epi32((int)kbit), thr = _mm_set1_epi32((int)at_ref - 1);
    uint32_t tail[8];
    for (uint32_t i = 0; i < n; i += 8, dst += 16) {
        const uint32_t *s = src + i;
        if (n - i < 8) {   /* the last pixels: never read past the row's end */
            memset(tail, 0, sizeof tail);
            memcpy(tail, s, (n - i) * 4);
            s = tail;
        }
        __m128i px[2];
        for (int h = 0; h < 2; h++) {
            const __m128i c = _mm_adds_epu8(_mm_loadu_si128((const __m128i *)(s + 4 * h)), D);
            __m128i v;
            switch (mode) {
            case 0:
                v = _mm_or_si128(_mm_or_si128(_mm_slli_epi32(_mm_and_si128(c, _mm_set1_epi32(0xF8)), 7),
                                              _mm_and_si128(_mm_srli_epi32(c, 6), _mm_set1_epi32(0x3E0))),
                                 _mm_or_si128(_mm_and_si128(_mm_srli_epi32(c, 19), _mm_set1_epi32(0x1F)), k));
                break;
            case 1:
                v = _mm_or_si128(_mm_or_si128(_mm_slli_epi32(_mm_and_si128(c, _mm_set1_epi32(0xF8)), 8),
                                              _mm_and_si128(_mm_srli_epi32(c, 5), _mm_set1_epi32(0x7E0))),
                                 _mm_and_si128(_mm_srli_epi32(c, 19), _mm_set1_epi32(0x1F)));
                break;
            case 2:
                v = _mm_or_si128(_mm_or_si128(_mm_and_si128(_mm_slli_epi32(c, 4), _mm_set1_epi32(0xF00)),
                                              _mm_and_si128(_mm_srli_epi32(c, 8), _mm_set1_epi32(0xF0))),
                                 _mm_or_si128(_mm_and_si128(_mm_srli_epi32(c, 20), _mm_set1_epi32(0xF)),
                                              _mm_and_si128(_mm_srli_epi32(c, 16), _mm_set1_epi32(0xF000))));
                break;
            default:   /* 1555: alpha >= the threshold sets bit 15 */
                v = _mm_or_si128(_mm_or_si128(_mm_slli_epi32(_mm_and_si128(c, _mm_set1_epi32(0xF8)), 7),
                                              _mm_and_si128(_mm_srli_epi32(c, 6), _mm_set1_epi32(0x3E0))),
                                 _mm_or_si128(_mm_and_si128(_mm_srli_epi32(c, 19), _mm_set1_epi32(0x1F)),
                                              _mm_and_si128(_mm_cmpgt_epi32(_mm_srli_epi32(c, 24), thr),
                                                            _mm_set1_epi32(0x8000))));
                break;
            }
            px[h] = _mm_sub_epi32(v, bias);   /* 0..65535 -> signed 16-bit range for the pack */
        }
        _mm_storeu_si128((__m128i *)dst, _mm_xor_si128(_mm_packs_epi32(px[0], px[1]), flip));
    }
}
#else
#define PVR_FB16_SSE2 0
#endif

void pvr_write_framebuffer(const uint32_t *regs, uint8_t *vram, const uint32_t *rgba, uint32_t w, uint32_t h) {
    uint8_t *mk = fbmask();
    uint32_t ctrl = R(FB_W_CTRL), sof = R(FB_W_SOF1), base = sof & VRAM_MASK;
    uint32_t stride = (R(FB_W_LINESTRIDE) & 0x1FF) * 8;
    uint32_t xc = R(FB_X_CLIP), yc = R(FB_Y_CLIP);
    uint32_t xmin = xc & 0x7FF, xmax = (xc >> 16) & 0x7FF;
    uint32_t ymin = yc & 0x3FF, ymax = (yc >> 16) & 0x3FF;
    if (xmax > w - 1) xmax = w - 1;
    if (ymax > h - 1) ymax = h - 1;
    uint32_t mode = ctrl & 7;
    uint32_t bpp = mode == 4 ? 3 : mode >= 5 ? 4 : 2;
    /* the line pitch is FB_W_LINESTRIDE, as on the console, also when the
     * list's tiles span more than the clipped target: D2 renders its 128 x 128
     * screen captures (render to texture) with a 640 x 480 region array, clip
     * 0..127 and stride 256 bytes; taking the larger of the two put each row 5
     * texture rows apart (the damage effect's bands) and wrote 128 KiB past the
     * texture.  0 (never set) keeps the list's width */
    uint32_t pitch = stride ? stride : w * bpp;
    uint32_t kbit = ((ctrl >> 8) & 0x80) << 8;
    int texture = (sof & 0x01000000u) != 0;
    const int dith = (ctrl & 8u) && mode <= 3 && !sh4rt_game_is_illbleed();
    if (texture && mode > 3) return;   /* only 16-bit texture targets exist */
    /* nothing inside the clip (FB_X_CLIP's left edge at or past the picture's
     * width: xmax clamped below it): the fast path's word count wrapped and it
     * wrote before its row buffer (code review S-9) */
    if (xmin > xmax || ymin > ymax) return;
    {   /* VRAM write generations (sh4rt.h): the rows written */
        uint32_t first = base + ymin * pitch + xmin * bpp, len = (ymax - ymin) * pitch + (xmax + 1 - xmin) * bpp;
        if (texture) sh4rt_vram_touch(first & ~1u, len + 1);
        else sh4rt_vram_touch32(first & ~3u, len + 4);
    }
    if (!texture && (mode <= 3 || mode >= 5)) {
        /* fast path for the display framebuffer (same results as the general
         * loop below): mode hoisted, 32-bit-path offsets computed inline */
        /* each row converted into a linear buffer, then stored a 32-bit word
         * at a time (consecutive words are 8 bytes apart in VRAM); the
         * partial words at the row's ends keep their other bytes */
        uint32_t at_ref = ((ctrl >> 16) & 255);
        uint8_t rowb[2048 * 4 + 16];
        if (xmax - xmin + 1 > 2048) goto general;
        for (uint32_t y = ymin; y <= ymax; y++) {
            const uint32_t *row = rgba + (size_t)y * w;
            uint32_t as = base + y * pitch + xmin * bpp, a0 = as & ~3u, lead = as & 3u;
            uint32_t nbytes = (xmax + 1 - xmin) * bpp, total = lead + nbytes, words = (total + 3) >> 2;
            memcpy(rowb, vram + pvr_v32(a0), 4);
            memcpy(rowb + (words - 1) * 4, vram + pvr_v32(a0 + (words - 1) * 4), 4);
            uint8_t *p = rowb + lead;
            if (mode <= 3) {
#if PVR_FB16_SSE2
                fb16_row_sse2(row + xmin, xmax + 1 - xmin, p, mode, dith ? k_dither[y & 3] : NULL, xmin, kbit, at_ref);
                if (total & 3u) {   /* the last word's bytes after the row: as they were (the SSE2 loop wrote whole groups) */
                    const uint32_t last = (words - 1) * 4;
                    memcpy(rowb + total, vram + pvr_v32(a0 + last) + (total - last), words * 4 - total);
                }
#else
                for (uint32_t x = xmin; x <= xmax; x++, p += 2) {
                    uint32_t c = row[x];
                    uint32_t r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255, a = c >> 24;
                    uint32_t px16;
                    if (dith) px16 = dither16(mode, c, x, y, ctrl);
                    else if (mode == 0) px16 = kbit | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3);
                    else if (mode == 1) px16 = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3);
                    else if (mode == 2) px16 = (a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4);
                    else px16 = (a >= at_ref ? 0x8000u : 0) | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3);
                    p[0] = (uint8_t)px16;
                    p[1] = (uint8_t)(px16 >> 8);
                }
#endif
            } else {
                for (uint32_t x = xmin; x <= xmax; x++, p += 4) {
                    uint32_t c = row[x];
                    uint32_t r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255, a = c >> 24;
                    uint32_t v = mode == 5 ? ((ctrl & 0xFF00u) << 16 | r << 16 | g << 8 | b) : (a << 24 | r << 16 | g << 8 | b);
                    memcpy(p, &v, 4);
                }
            }
            uint32_t k = 0;
#if PVR_FB16_SSE2
            /* the row's whole words inside one 4 MiB bank: 8 bytes apart from
             * one base, four at a time (two 16-byte loads keep the other
             * bank's words between them); the partial words at the ends and
             * a row across a bank's end take the loop below, as does one that ends
             * at the top of VRAM (the last store would pass it by 4 bytes) */
            if (((a0 & 0x7FFFFFu) >> 22) == (((a0 & 0x7FFFFFu) + 4 * (words - 1)) >> 22) &&
                (a0 & 0x7FFFFFu) + 4 * words < 0x800000u) {
                const uint32_t kend = words - ((total & 3u) ? 1u : 0u);
                k = lead ? 1u : 0u;
                if (k) {   /* the first, partial word */
                    uint32_t o = pvr_v32(a0);
                    memcpy(vram + o, rowb, 4);
                    if (mk)
                        for (uint32_t i = 0; i < 4; i++)
                            if (i >= lead && i < total) mk[o + i] = 1;
                }
                uint8_t *d0 = vram + pvr_v32(a0);
                for (; k + 4 <= kend; k += 4) {
                    uint8_t *p = d0 + 8 * k;
                    const __m128i n = _mm_loadu_si128((const __m128i *)(rowb + 4 * k));
                    const __m128i a = _mm_loadu_si128((const __m128i *)p), b = _mm_loadu_si128((const __m128i *)(p + 16));
                    _mm_storeu_si128((__m128i *)p, _mm_unpacklo_epi32(n, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 3, 1))));
                    _mm_storeu_si128((__m128i *)(p + 16), _mm_unpackhi_epi32(n, _mm_shuffle_epi32(b, _MM_SHUFFLE(3, 1, 0, 0))));
                    if (mk) {
                        uint8_t *m = mk + (p - vram);
                        memset(m, 1, 4);
                        memset(m + 8, 1, 4);
                        memset(m + 16, 1, 4);
                        memset(m + 24, 1, 4);
                    }
                }
            }
#endif
            for (; k < words; k++) {
                uint32_t o = pvr_v32(a0 + 4 * k);
                memcpy(vram + o, rowb + 4 * k, 4);
                if (mk) {
                    uint32_t b0 = 4 * k, b1 = b0 + 4;
                    if (b0 >= lead && b1 <= total) memset(mk + o, 1, 4);
                    else
                        for (uint32_t i = b0; i < b1; i++)
                            if (i >= lead && i < total) mk[o + (i - b0)] = 1;
                }
            }
        }
        return;
    }
    if (0) {
general:;
    }
    for (uint32_t y = ymin; y <= ymax; y++) {
        for (uint32_t x = xmin; x <= xmax; x++) {
            uint32_t c = rgba[(size_t)y * w + x];
            uint32_t r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255, a = c >> 24;
            uint32_t at = base + y * pitch + x * bpp;
            uint32_t px16 = 0;
            int is16 = 1;
            if (dith) px16 = dither16(mode, c, x, y, ctrl);
            else switch (mode) {
            #define QB(v, bits) (((v) >> (8 - (bits))) + ((texture && ((v) >> (8 - (bits))) != (0xFFu >> (8 - (bits)))) ? (((v) >> (7 - (bits))) & 1) : 0))
            case 0: px16 = kbit | QB(r, 5) << 10 | QB(g, 5) << 5 | QB(b, 5); break;
            case 1: px16 = QB(r, 5) << 11 | QB(g, 6) << 5 | QB(b, 5); break;
            case 2: px16 = QB(a, 4) << 12 | QB(r, 4) << 8 | QB(g, 4) << 4 | QB(b, 4); break;
            case 3: px16 = (a >= ((ctrl >> 16) & 255) ? 0x8000u : 0) | QB(r, 5) << 10 | QB(g, 5) << 5 | QB(b, 5); break;
            #undef QB
            default: is16 = 0; break;
            }
            if (is16) {
                uint32_t o = texture ? ((at & VRAM_MASK) & ~1u) : pvr_vram32_off(at & ~1u);
                vram[o] = (uint8_t)px16;
                vram[o + 1] = (uint8_t)(px16 >> 8);
                if (mk) mk[o] = mk[o + 1] = 1;
            } else if (mode == 4) {
                vram[pvr_vram32_off(at)] = (uint8_t)b;
                vram[pvr_vram32_off(at + 1)] = (uint8_t)g;
                vram[pvr_vram32_off(at + 2)] = (uint8_t)r;
                if (mk) mk[pvr_vram32_off(at)] = mk[pvr_vram32_off(at + 1)] = mk[pvr_vram32_off(at + 2)] = 1;
            } else {
                uint32_t v = mode == 5 ? ((ctrl & 0xFF00u) << 16 | r << 16 | g << 8 | b) : (a << 24 | r << 16 | g << 8 | b);
                uint32_t o = pvr_vram32_off(at & ~3u);
                memcpy(vram + o, &v, 4);
                if (mk) memset(mk + o, 1, 4);
            }
        }
    }
}

/* Renders in flight (pvr.h pvr_render_begin): each keeps its render list and
 * picture buffer until its end, oldest first in a ring; the list of a render
 * that did not stay in flight is reused by the next one. */
#define RQ_N (PVR_VK_INFLIGHT_MAX + 1)
static struct {
    pvr_rlist rl;
    uint32_t *pixels;
    size_t cap;
    pvr_backend *be;   /* the backend to finish it */
} g_rq[RQ_N];
static int g_rq_head, g_rq_n;
static const pvr_rlist *g_last_rl = &g_rq[0].rl;
const pvr_rlist *pvr_render_last_rlist(void) { return g_last_rl; }
int pvr_render_in_flight(void) { return g_rq_n; }

/* Builds the render list and starts the backend.  Returns 1 when the picture
 * is in flight (pvr_render_end writes it), 0 when it is already in VRAM (or
 * nothing to draw). */
int pvr_render_begin(const pvr_list *l, const uint32_t *regs, uint8_t *vram, pvr_backend *be, pvr_render_stats *st,
                     int allow_defer) {
    if (g_rq_n >= RQ_N - 1 || (g_rq_n && !allow_defer)) pvr_render_sync();   /* oldest first, into VRAM */
    int q = (g_rq_head + g_rq_n) % RQ_N;
    pvr_rlist *rl = &g_rq[q].rl;
    int64_t t0 = hostprof_ticks();
    pvr_rlist_build(rl, l, regs, vram);   /* may complete renders in flight whose targets it reads */
    hostprof_add(HOSTPROF_RLIST, hostprof_ticks() - t0);
    g_last_rl = rl;
    size_t need = (size_t)rl->frame.width * rl->frame.height;
    if (need > g_rq[q].cap) {
        free(g_rq[q].pixels);
        g_rq[q].pixels = (uint32_t *)malloc(need * 4);
        g_rq[q].cap = g_rq[q].pixels ? need : 0;
        if (!g_rq[q].pixels) return 0;
    }
    uint32_t *px = g_rq[q].pixels;
    if (!be) be = pvr_soft_backend();
    int r = 0, deferred = 0;
    if (allow_defer && be->render_async) {
        r = be->render_async(be, rl, px);
        if (r == 2) {
            g_rq[q].be = be;
            g_rq_n++;
            deferred = 1;
            goto stats;
        }
    } else r = be->render(be, rl, px);
#ifdef __SWITCH__
    if (r && be == pvr_soft_backend()) pvr_dk_check(rl, px);   /* pvr_dk.c: ILLBLEED_DK_CHECK */
#endif
    if (g_rq_n) pvr_render_sync();   /* the backend failed with renders in flight: theirs reach VRAM first */
    if (!r && be != pvr_soft_backend()) pvr_soft_backend()->render(pvr_soft_backend(), rl, px);
    pvr_write_framebuffer(regs, vram, px, rl->frame.width, rl->frame.height);
stats:
    if (st) {
        st->width = rl->frame.width;
        st->height = rl->frame.height;
        st->triangles = rl->triangles;
        st->culled = rl->culled;
        st->unsupported = rl->unsupported;
        st->translucent = rl->translucent_sorted;
        st->modvol_tris = (uint32_t)l->modvol_tris;
        st->fb_addr = R(FB_W_SOF1);
        st->fb_mode = R(FB_W_CTRL) & 7;
    }
    return deferred;
}

/* completes the oldest render pvr_render_begin left in flight (regs/vram as
 * given there): waits for the backend, falls back to the soft renderer if it
 * failed, writes the picture to VRAM.  Returns 0 if the backend failed. */
int pvr_render_end(const uint32_t *regs, uint8_t *vram) {
    if (!g_rq_n) return 1;
    int q = g_rq_head;
    g_rq_head = (g_rq_head + 1) % RQ_N;
    g_rq_n--;
    pvr_backend *be = g_rq[q].be;
    g_rq[q].be = NULL;
    const pvr_rlist *rl = &g_rq[q].rl;
    int ok = be->finish(be);
    if (!ok) pvr_soft_backend()->render(pvr_soft_backend(), rl, g_rq[q].pixels);
    pvr_write_framebuffer(regs, vram, g_rq[q].pixels, rl->frame.width, rl->frame.height);
    return ok;
}

void pvr_render(const pvr_list *l, const uint32_t *regs, uint8_t *vram, pvr_backend *be, pvr_render_stats *st) {
    if (pvr_render_begin(l, regs, vram, be, st, 0)) pvr_render_end(regs, vram);
}

/* FB_R_CTRL: enable [0], depth [3:2] (0 0555, 1 565, 2 888 packed, 3 0888),
 * concat [6:4], vclk_div [23].  FB_R_SIZE: x_size [9:0] (32-bit words - 1),
 * y_size [19:10] (lines - 1), modulus [29:20] (words + 1 between lines). */
int pvr_scanout_geom(const uint32_t *regs, int odd, pvr_scan_geom *gm) {
    uint32_t ctrl = R(FB_R_CTRL), size = R(FB_R_SIZE);
    if (!(ctrl & 1) || (R(VO_CONTROL) & 8)) return 0;
    int width = (int)((size & 0x3FF) + 1) * 2;
    int height = (int)(((size >> 10) & 0x3FF) + 1);
    int modulus = (int)(((size >> 20) & 0x3FF) - 1) * 2;
    uint32_t depth = (ctrl >> 2) & 3, concat = (ctrl >> 4) & 7;
    int bpp = 2;
    if (depth == 2) { bpp = 3; width = width * 2 / 3; modulus = modulus * 2 / 3; }
    else if (depth == 3) { bpp = 4; width /= 2; modulus /= 2; }
    uint32_t addr = R(FB_R_SOF1);
    if (R(SPG_CONTROL) & 0x10) {
        /* interlaced: both fields in one buffer -> show the whole frame */
        if (width == modulus && R(FB_R_SOF2) == R(FB_R_SOF1) + (uint32_t)(width * bpp)) { modulus = 0; height *= 2; }
        else addr = odd ? R(FB_R_SOF2) : R(FB_R_SOF1);
    } else if (!((ctrl >> 23) & 1) && height > 240) height = 240;
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048) return 0;
    gm->addr = addr;
    gm->width = width;
    gm->height = height;
    gm->modulus = modulus;
    gm->bpp = bpp;
    gm->depth = depth;
    gm->concat = concat;
    return 1;
}

int pvr_scanout(const uint32_t *regs, const uint8_t *vram, int odd, uint32_t **pixels, int *pw, int *ph) {
    pvr_scan_geom gm;
    if (!pvr_scanout_geom(regs, odd, &gm)) return 0;
    const int width = gm.width, height = gm.height, bpp = gm.bpp;
    const uint32_t depth = gm.depth, concat = gm.concat;
    uint32_t addr = gm.addr;
    uint32_t *out = (uint32_t *)realloc(*pixels, (size_t)width * height * 4);
    if (!out) return 0;
    *pixels = out;
    *pw = width;
    *ph = height;
    /* each row's bytes gathered from the 32-bit path a word at a time
     * (consecutive words are 8 bytes apart in VRAM), then converted */
    uint8_t row[2048 * 4 + 8];
    size_t o = 0;
    for (int y = 0; y < height; y++) {
        uint32_t a0 = addr & ~3u, n = (addr & 3u) + (uint32_t)(width * bpp);
        for (uint32_t k = 0; k < n; k += 4) memcpy(row + k, vram + pvr_v32(a0 + k), 4);
        const uint8_t *p = row + (addr & 3u);
        uint32_t *dst = out + o;
        if (depth == 0) {
            for (int x = 0; x < width; x++) {
                uint32_t s = (uint32_t)p[2 * x] | (uint32_t)p[2 * x + 1] << 8;
                uint32_t r = ((s >> 10) & 31) << 3 | concat, g = ((s >> 5) & 31) << 3 | concat, b = (s & 31) << 3 | concat;
                dst[x] = 0xFF000000u | (r & 255) << 16 | (g & 255) << 8 | (b & 255);
            }
        } else if (depth == 1) {
            for (int x = 0; x < width; x++) {
                uint32_t s = (uint32_t)p[2 * x] | (uint32_t)p[2 * x + 1] << 8;
                uint32_t r = (s >> 11) << 3 | concat, g = ((s >> 5) & 63) << 2 | (concat & 3), b = (s & 31) << 3 | concat;
                dst[x] = 0xFF000000u | (r & 255) << 16 | (g & 255) << 8 | (b & 255);
            }
        } else {
            int step = depth == 3 ? 4 : 3;
            for (int x = 0; x < width; x++) {
                const uint8_t *q = p + x * step;
                dst[x] = 0xFF000000u | (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0];
            }
        }
        o += (size_t)width;
        addr += (uint32_t)(width * (depth == 3 ? 4 : depth == 2 ? 3 : 2)) + (uint32_t)(gm.modulus * bpp);
    }
    return 1;
}

/* ---- save states (savestate.c): which VRAM bytes the renderer wrote
 * (statehash.c leaves them out), when this run keeps that mask ---- */
#include "savestate.h"
void pvr_render_state_io(ss_io *io) {
    uint8_t *m = fbmask();
    int32_t have = m != NULL;
    SS_VAR(io, have);
    if (!have) {
        if (m && ss_loading(io)) {
            memset(m, 0, VRAM_MASK + 1u);
            fprintf(stderr, "[savestate] note: the state has no rendered-bytes mask (saved without a "
                            "hash or input script); VRAM hashes may include rendered pixels\n");
        }
        return;
    }
    if (m) ss_bytes(io, m, VRAM_MASK + 1u);
    else ss_skip(io, VRAM_MASK + 1u);
}
