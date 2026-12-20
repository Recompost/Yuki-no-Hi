/* PowerVR2 Tile Accelerator input decoder (polygon path of the TA FIFO) and
 * the YUV converter (YUV path of the TA FIFO).
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/pvr/pvr_ta.cpp (decoder) and legacy/boot/boot_bus.cpp
 * (YUV converter); see THIRD_PARTY_NOTICES.md.  Changes: C11, user tile clip
 * (type 1) is recorded and attached to the strips that enable it, object list
 * set (type 2) is counted, modifier volume triangles are recorded with their
 * volume instruction and cull mode, and polygons with two volumes (PCW bit 6)
 * keep their second parameter set (TSP/TCW and per-vertex colours / UV).
 *
 * Parameter types (PCW bits 31:29): 0 end of list, 1 user tile clip, 2 object
 * list set, 4 polygon / modifier volume header, 5 sprite header, 7 vertex.
 * A polygon header is 64 bytes for intensity colour with offset or two
 * volumes; vertices are 64 bytes for textured float colour, textured two
 * volumes, sprites and modifier volumes.  End of list returns ISTNRM bit
 * 7/8/9/10/21 for list type 0..4 (the open list, else the PCW's list type).
 *
 * Two volumes (polygon types 3/4, vertex types 9-14): header words 4/5 are
 * TSP/TCW of the second set (type 4: face colours 0 and 1 at words 8-11 and
 * 12-15); vertices: untextured packed / intensity colour 0 at word 4, 1 at
 * word 5; textured: UV, base, offset of set 0 at words 4-7, of set 1 at 8-11
 * (16-bit UV in words 4 and 8).  Modifier volume header word 1 holds the
 * volume instruction [31:29] and cull mode [28:27]; each 64-byte vertex
 * parameter is one triangle (x, y, z of A, B, C in words 1-9).
 */
#include "pvr.h"
#include "sh4rt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MODE_NONE, MODE_POLY, MODE_SPRITE, MODE_MODVOL };

static pvr_list g_list;
static uint32_t g_current = 7;          /* open list type, 7 = none */
static int g_mode;
static uint32_t g_pcw, g_isp, g_tsp, g_tcw;
static uint32_t g_two, g_tsp2, g_tcw2, g_mv_isp;
static float g_face[4], g_face_off[4], g_face2[4];
static uint32_t g_sprite_base, g_sprite_off;
static int g_vtx64, g_pending, g_strip_open;
static uint32_t g_buf[16];
static uint16_t g_uclip[4] = {0, 0, 63, 31};
static uint64_t g_objlist_sets;

static const uint32_t k_list_end_irq[5] = {1u << 7, 1u << 8, 1u << 9, 1u << 10, 1u << 21};

static float ta_f32(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }

/* saturation as the reference TA decoder: clamp, scale, truncate */
static uint32_t sat8(float v) {
    if (v != v) return 255;
    if (v < 0.f) v = 0.f;
    if (v > 1.f) v = 1.f;
    return (uint32_t)(v * 255.f);
}
static uint32_t argbf(float a, float r, float g, float b) {
    return sat8(a) << 24 | sat8(r) << 16 | sat8(g) << 8 | sat8(b);
}
/* face colour scaled by a vertex intensity, alpha kept from the face colour */
static uint32_t intensity(const float *face, float level) {
    uint32_t i = sat8(level);
    uint32_t r = sat8(face[1]) * i / 256, g = sat8(face[2]) * i / 256, b = sat8(face[3]) * i / 256;
    return sat8(face[0]) << 24 | r << 16 | g << 8 | b;
}
static void uv16(pvr_vertex *v, uint32_t packed) {
    v->u = ta_f32(packed & 0xFFFF0000u);
    v->v = ta_f32(packed << 16);
}
static uint32_t list_of(uint32_t current, uint32_t pcw) { return current == 7 ? (pcw >> 24) & 7 : current; }
static int global_is64(uint32_t pcw) {
    uint32_t col = (pcw >> 4) & 3;
    return col == 2 && ((pcw & (1u << 6)) || (pcw & (1u << 2)));
}

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t elem) {
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap : 256;
    while (n < need) n *= 2;
    void *q = realloc(p, (size_t)n * elem);
    if (!q) abort();
    *cap = n;
    return q;
}

static pvr_strip *open_strip(void) {
    if (!g_strip_open) {
        g_list.strips = grow(g_list.strips, &g_list.cap_strips, g_list.nstrips + 1, sizeof(pvr_strip));
        pvr_strip *s = &g_list.strips[g_list.nstrips++];
        memset(s, 0, sizeof *s);
        s->list = g_current;
        s->pcw = g_pcw;
        s->isp = g_isp;
        s->tsp = g_tsp;
        s->tcw = g_tcw;
        s->first = g_list.nverts;
        s->clip_mode = (g_pcw >> 16) & 3;
        memcpy(s->clip, g_uclip, sizeof g_uclip);
        s->two = g_mode == MODE_POLY && g_two;
        s->tsp2 = s->two ? g_tsp2 : 0;
        s->tcw2 = s->two ? g_tcw2 : 0;
        g_strip_open = 1;
    }
    return &g_list.strips[g_list.nstrips - 1];
}

/* Bytes of ISP/TSP parameters the console's TA stores for one triangle of a
 * strip with this PCW (probe discs 8-9, OPB_UP / SAN_FIXED: untextured packed
 * colour is 15 words, 3 header words + 3 vertices of x, y, z and colour; each
 * triangle of a strip is stored on its own).  Textured, offset and two-volume
 * sizes follow the same layout (UV 2 words, 1 for 16-bit UV, offset colour 1,
 * the second set's TSP / TCW and per-vertex words) but are unmeasured. */
static uint32_t tri_param_bytes(uint32_t pcw, int two, int sprite) {
    const int tex = (pcw & 8) != 0, small = sprite || (pcw & 1), off = tex && (pcw & 4);
    uint32_t set = 1u + (tex ? (small ? 1u : 2u) : 0u) + (off ? 1u : 0u);   /* per vertex, per set */
    uint32_t words = 3u + 3u * (3u + set);
    if (two) words += 2u + 3u * set;
    return words * 4u;
}
/* A sprite is stored as one quad, not two triangles: 3 header words and 4
 * vertices of x, y, z and its set, 19 words untextured and 23 textured
 * (probe disc 10 TS_SPRITE / TS_SPRITE_TEX, read from TA_ITP_CURRENT; two
 * triangles counted 30 / 36) */
static uint32_t sprite_param_bytes(uint32_t pcw) {
    return (3u + 4u * (3u + ((pcw & 8) ? 2u : 1u))) * 4u;
}
static uint64_t g_param_bytes;   /* since TA_LIST_INIT (pvr_ta_param_bytes) */

/* v2: the second parameter set (two-volume polygons), else NULL */
static void push_vertex(const pvr_vertex *v, const pvr_vertex *v2) {
    pvr_strip *s = open_strip();
    g_list.verts = grow(g_list.verts, &g_list.cap_verts, g_list.nverts + 1, sizeof(pvr_vertex));
    if (v2 || g_list.verts2) {   /* verts2 parallels verts once used */
        g_list.verts2 = grow(g_list.verts2, &g_list.cap_verts2, g_list.cap_verts, sizeof(pvr_vertex));
        g_list.verts2[g_list.nverts] = v2 ? *v2 : *v;
    }
    g_list.verts[g_list.nverts++] = *v;
    if (++s->count >= 3 && g_mode != MODE_SPRITE) g_param_bytes += tri_param_bytes(s->pcw, s->two, 0);
}

uint64_t pvr_ta_param_bytes(void) { return g_param_bytes; }

/* Render-done times of the list as it stands (pvr.h), a model fitted to probe
 * discs 7 and 9 (fix item 11; SH-4 cycles from STARTRENDER).  Per tile:
 *  - ISP: 47 per triangle whose bounding box touches the tile, 0.034 per
 *    pixel it covers there (its area spread over those tiles);
 *  - TSP: 2,335 (shading the tile's visible surface), 2.0 per translucent
 *    pixel (every layer is shaded), 1.2 per punch-through pixel (also on the
 *    ISP, which waits for the alpha test), texturing 1.5 per textured pixel
 *    at one texel per pixel, r (texels per pixel from the triangle's UV area;
 *    at most 1 with mipmaps) times that below 1 and r^0.7 above; opaque
 *    textured pixels count at most 1,024 per tile;
 *  - the ISP runs ahead of the TSP, so a tile takes the larger of the two.
 * Bit 2 (TSP) after 1,100 + the tiles + 4,800; bit 1 (ISP) the TSP-only time
 * of the last 13 tiles (or all, if fewer) before that, but not before the
 * ISP alone could finish.  Fits disc 7's full-screen cases (707k background
 * only, 2.49M for 64 opaque layers, 3.12M / 10.59M for 4 / 16 translucent,
 * 2.14M for 4 punch-through, 771k for 9,600 small triangles, 1.39M textured)
 * and most 64 x 64 scenes (8k-60k) to about 15 %.
 * geometry 0: the tiles alone (each the TSP's 2,335), for D2: its widescreen
 * projects and culls a wider view into the list, and the times the guest sees
 * must not depend on the aspect (test d2_widescreen). */
void pvr_ta_render_times(uint32_t tiles_x, uint32_t tiles_y, int geometry, uint32_t *t_isp, uint32_t *t_tsp) {
    static float isp[64 * 32], tsp[64 * 32], texop[64 * 32], texop_px[64 * 32];
    if (tiles_x < 1) tiles_x = 1;
    if (tiles_y < 1) tiles_y = 1;
    if (tiles_x > 64) tiles_x = 64;
    if (tiles_y > 32) tiles_y = 32;
    const uint32_t nt = tiles_x * tiles_y;
    const float W = (float)(tiles_x * 32), H = (float)(tiles_y * 32);
    for (uint32_t i = 0; i < nt; i++) isp[i] = tsp[i] = texop[i] = texop_px[i] = 0.f;
    for (uint32_t si = 0; geometry && si < g_list.nstrips; si++) {
        const pvr_strip *s = &g_list.strips[si];
        if (s->list != 0 && s->list != 2 && s->list != 4) continue;
        const int tex = (s->pcw & 8) != 0, mip = (s->tcw >> 31) & 1;
        const float tw = (float)(8u << ((s->tsp >> 3) & 7)), th = (float)(8u << (s->tsp & 7));
        for (uint32_t k = 2; k < s->count; k++) {
            const pvr_vertex *a = &g_list.verts[s->first + k - 2], *b = a + 1, *c = a + 2;
            float x0 = fminf(a->x, fminf(b->x, c->x)), x1 = fmaxf(a->x, fmaxf(b->x, c->x));
            float y0 = fminf(a->y, fminf(b->y, c->y)), y1 = fmaxf(a->y, fmaxf(b->y, c->y));
            if (!(x1 > 0.f && y1 > 0.f && x0 < W && y0 < H)) continue;   /* off the tiles (or NaN) */
            float cx0 = fmaxf(x0, 0.f), cx1 = fminf(x1, W), cy0 = fmaxf(y0, 0.f), cy1 = fminf(y1, H);
            float bb = (x1 - x0) * (y1 - y0);
            float area = 0.5f * fabsf((b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y));
            float ac = bb > 0.f ? area * ((cx1 - cx0) * (cy1 - cy0)) / bb : 0.f;
            uint32_t tx0 = (uint32_t)(cx0 / 32.f), ty0 = (uint32_t)(cy0 / 32.f);
            uint32_t tx1 = (uint32_t)fminf((float)(tiles_x - 1), cx1 / 32.f);
            uint32_t ty1 = (uint32_t)fminf((float)(tiles_y - 1), cy1 / 32.f);
            if (tx1 < tx0 || ty1 < ty0) continue;
            const float n = (float)((tx1 - tx0 + 1) * (ty1 - ty0 + 1)), pxt = ac / n;   /* pixels per tile */
            float tc = 0.f;   /* texturing cost per pixel */
            if (tex && area > 0.f) {
                float ta = 0.5f * fabsf((b->u - a->u) * (c->v - a->v) - (c->u - a->u) * (b->v - a->v)) * tw * th;
                float r = sqrtf(ta / area);
                if (r != r) r = 1.f;
                if (mip && r > 1.f) r = 1.f;
                tc = 1.5f * (r < 1.f ? r : powf(fminf(r, 64.f), .7f));
            }
            const float pt = s->list == 4 ? 1.2f * pxt : 0.f;
            const float isp_add = 47.f + 0.034f * pxt + pt;
            const float tsp_add = (s->list == 2 ? 2.0f * pxt : 0.f) + pt + (s->list != 0 ? tc * pxt : 0.f);
            for (uint32_t ty = ty0; ty <= ty1; ty++)
                for (uint32_t tx = tx0; tx <= tx1; tx++) {
                    const uint32_t i = ty * tiles_x + tx;
                    isp[i] += isp_add;
                    tsp[i] += tsp_add;
                    if (s->list == 0 && tc > 0.f) { texop[i] += tc * pxt; texop_px[i] += pxt; }
                }
        }
    }
    double total = 0, isp_sum = 0, tsp_only = 0;
    for (uint32_t i = 0; i < nt; i++) {
        double t = 2335.0 + tsp[i] + (texop_px[i] > 1024.f ? texop[i] * 1024.0 / texop_px[i] : texop[i]);
        double p = isp[i];
        isp_sum += p;
        total += p > t ? p : t;
        tsp_only += t > p ? t - p : 0.0;
    }
    double b2 = 1100.0 + total + 4800.0;
    double b1 = b2 - 4800.0 - tsp_only / nt * (nt < 13 ? nt : 13);
    if (b1 < 1100.0 + isp_sum) b1 = 1100.0 + isp_sum;
    if (b1 > b2 - 4800.0) b1 = b2 - 4800.0;
    const double cap = 2e9;
    *t_isp = (uint32_t)(b1 < cap ? b1 : cap);
    *t_tsp = (uint32_t)(b2 < cap ? b2 : cap);
}void pvr_ta_param_reset(void) { g_param_bytes = 0; }

static void global(const uint32_t *p) {
    g_mode = MODE_POLY;
    g_pcw = p[0];
    /* the TA takes texture, offset, Gouraud and 16-bit UV from the PCW */
    g_isp = (p[1] & ~(0xFu << 22)) | ((g_pcw & 0xFu) << 22);
    g_tsp = p[2];
    g_tcw = p[3];
    uint32_t col = (g_pcw >> 4) & 3;
    int tex = (g_pcw & 8) != 0, vol = (g_pcw & 64) != 0, off = (g_pcw & 4) != 0;
    if (col == 2) {
        const uint32_t *face = (vol || off) ? p + 8 : p + 4;
        for (int i = 0; i < 4; i++) g_face[i] = ta_f32(face[i]);
        if (!vol && off) for (int i = 0; i < 4; i++) g_face_off[i] = ta_f32(p[12 + i]);
        if (vol) for (int i = 0; i < 4; i++) g_face2[i] = ta_f32(p[12 + i]);
    }
    g_two = vol;
    g_tsp2 = vol ? p[4] : 0;
    g_tcw2 = vol ? p[5] : 0;
    g_vtx64 = (tex && col == 1) || (vol && tex);
    g_strip_open = 0;
}

static void vertex(const uint32_t *p) {
    if (g_mode == MODE_MODVOL) {
        g_list.modvol_tris++;
        g_param_bytes += 48;   /* 3 header words + x, y, z of 3 vertices (unmeasured) */
        g_list.mv = grow(g_list.mv, &g_list.cap_mv, g_list.nmv + 1, sizeof(pvr_mvtri));
        pvr_mvtri *t = &g_list.mv[g_list.nmv++];
        for (int i = 0; i < 3; i++) {
            t->x[i] = ta_f32(p[1 + 3 * i]);
            t->y[i] = ta_f32(p[2 + 3 * i]);
            t->z[i] = ta_f32(p[3 + 3 * i]);
        }
        t->list = (uint8_t)g_current;
        t->mode = (uint8_t)(g_mv_isp >> 29);
        t->cull = (uint8_t)((g_mv_isp >> 27) & 3);
        t->culled = 0;
        return;
    }
    if (g_mode == MODE_NONE) { g_list.ignored++; return; }
    pvr_vertex v;
    memset(&v, 0, sizeof v);
    if (g_mode == MODE_SPRITE) {
        pvr_vertex a = v, b = v, c = v, d = v;
        a.x = ta_f32(p[1]); a.y = ta_f32(p[2]); a.z = ta_f32(p[3]);
        b.x = ta_f32(p[4]); b.y = ta_f32(p[5]); b.z = ta_f32(p[6]);
        c.x = ta_f32(p[7]); c.y = ta_f32(p[8]); c.z = ta_f32(p[9]);
        d.x = ta_f32(p[10]); d.y = ta_f32(p[11]);
        if (g_pcw & 8) { uv16(&a, p[13]); uv16(&b, p[14]); uv16(&c, p[15]); }
        /* D lies on the plane through A, B and C: solve for its depth and UV */
        float abx = b.x - a.x, aby = b.y - a.y, acx = c.x - a.x, acy = c.y - a.y;
        float apx = d.x - a.x, apy = d.y - a.y;
        float k3 = acx * aby - acy * abx;
        float k2 = k3 != 0 ? (apx * aby - apy * abx) / k3 : 0;
        float k1 = abx != 0 ? (apx - k2 * acx) / abx : (aby != 0 ? (apy - k2 * acy) / aby : 0);
        d.z = a.z + k1 * (b.z - a.z) + k2 * (c.z - a.z);
        d.u = a.u + k1 * (b.u - a.u) + k2 * (c.u - a.u);
        d.v = a.v + k1 * (b.v - a.v) + k2 * (c.v - a.v);
        a.base = b.base = c.base = d.base = g_sprite_base;
        a.offset = b.offset = c.offset = d.offset = g_sprite_off;
        g_strip_open = 0;
        push_vertex(&a, NULL); push_vertex(&b, NULL); push_vertex(&d, NULL); push_vertex(&c, NULL);
        g_strip_open = 0;
        g_param_bytes += sprite_param_bytes(g_pcw);
        return;
    }
    v.x = ta_f32(p[1]); v.y = ta_f32(p[2]); v.z = ta_f32(p[3]);
    uint32_t col = (g_pcw >> 4) & 3;
    int tex = (g_pcw & 8) != 0, vol = (g_pcw & 64) != 0, small = (g_pcw & 1) != 0;
    int packed = col == 0, floating = col == 1;
    if (!tex) {
        if (vol) v.base = packed ? p[4] : intensity(g_face, ta_f32(p[4]));
        else if (packed) v.base = p[6];
        else if (floating) v.base = argbf(ta_f32(p[4]), ta_f32(p[5]), ta_f32(p[6]), ta_f32(p[7]));
        else v.base = intensity(g_face, ta_f32(p[6]));
    } else {
        if (small) uv16(&v, p[4]);
        else { v.u = ta_f32(p[4]); v.v = ta_f32(p[5]); }
        if (vol) {
            if (packed) { v.base = p[6]; v.offset = p[7]; }
            else { v.base = intensity(g_face, ta_f32(p[6])); v.offset = intensity(g_face_off, ta_f32(p[7])); }
        } else if (packed) { v.base = p[6]; v.offset = p[7]; }
        else if (floating) {
            v.base = argbf(ta_f32(p[8]), ta_f32(p[9]), ta_f32(p[10]), ta_f32(p[11]));
            v.offset = argbf(ta_f32(p[12]), ta_f32(p[13]), ta_f32(p[14]), ta_f32(p[15]));
        } else {
            v.base = intensity(g_face, ta_f32(p[6]));
            v.offset = intensity(g_face_off, ta_f32(p[7]));
        }
    }
    if (vol) {   /* the second parameter set */
        pvr_vertex v2 = v;
        if (!tex) v2.base = packed ? p[5] : intensity(g_face2, ta_f32(p[5]));
        else {
            if (small) uv16(&v2, p[8]);
            else { v2.u = ta_f32(p[8]); v2.v = ta_f32(p[9]); }
            if (packed) { v2.base = p[10]; v2.offset = p[11]; }
            else { v2.base = intensity(g_face2, ta_f32(p[10])); v2.offset = intensity(g_face_off, ta_f32(p[11])); }
        }
        push_vertex(&v, &v2);
    } else push_vertex(&v, NULL);
    if (p[0] & (1u << 28)) g_strip_open = 0;   /* end of strip */
}

static uint32_t process(const uint32_t *p) {
    uint32_t pcw = p[0];
    switch (pcw >> 29) {
    case 0: {
        uint32_t list = list_of(g_current, pcw);
        g_current = 7;
        g_mode = MODE_NONE;
        g_strip_open = 0;
        if (list < 5) { g_list.list_ends[list]++; return k_list_end_irq[list]; }
        return 0;
    }
    case 1:   /* user tile clip: tile units, inclusive */
        g_uclip[0] = (uint16_t)(p[4] & 63);
        g_uclip[1] = (uint16_t)(p[5] & 31);
        g_uclip[2] = (uint16_t)(p[6] & 63);
        g_uclip[3] = (uint16_t)(p[7] & 31);
        g_strip_open = 0;
        return 0;
    case 2:   /* object list set: only meaningful to the TA's own list builder */
        g_objlist_sets++;
        g_strip_open = 0;
        return 0;
    case 4:
        g_current = list_of(g_current, pcw);
        if (g_current == 1 || g_current == 3) {
            g_mode = MODE_MODVOL;
            g_vtx64 = 1;
            g_mv_isp = p[1];
            if (pcw & (1u << 6)) g_list.mv_pcw6++;
        } else {
            global(p);
        }
        return 0;
    case 5:
        g_current = list_of(g_current, pcw);
        g_mode = MODE_SPRITE;
        g_pcw = pcw;
        g_isp = (p[1] & ~(0xFu << 22)) | ((pcw & 0xFu) << 22);
        g_tsp = p[2];
        g_tcw = p[3];
        g_sprite_base = p[4];
        g_sprite_off = p[5];
        g_vtx64 = 1;
        g_strip_open = 0;
        return 0;
    case 7:
        vertex(p);
        return 0;
    default:
        g_list.ignored++;
        return 0;
    }
}

static int g_trace = -1;
static uint64_t g_units;
static void trace(const char *what, uint32_t pcw) {
    if (g_trace < 0) { const char *e = getenv("ILLBLEED_TA_TRACE"); g_trace = e ? atoi(e) : 0; }
    if (g_trace <= 0) return;
    g_trace--;
    fprintf(stderr, "[ta] %s pcw=%08X units=%llu strips=%u verts=%u list=%u mode=%d\n", what, pcw,
            (unsigned long long)g_units, g_list.nstrips, g_list.nverts, g_current, g_mode);
}

uint32_t pvr_ta_write(const uint32_t unit[8]) {
    g_units++;
    if ((unit[0] >> 29) == 0 || (unit[0] >> 29) == 4 || (unit[0] >> 29) == 5) trace("param", unit[0]);
    if (g_pending) {
        memcpy(g_buf + 8, unit, 32);
        g_pending = 0;
        return process(g_buf);
    }
    uint32_t pcw = unit[0], type = pcw >> 29;
    int wide = 0;
    if (type == 7) wide = g_vtx64;
    else if (type == 4) {
        uint32_t list = list_of(g_current, pcw);
        wide = list != 1 && list != 3 && global_is64(pcw);
    }
    if (wide) {
        memcpy(g_buf, unit, 32);
        g_pending = 1;
        return 0;
    }
    return process(unit);
}

void pvr_ta_reset(void) {
    trace("reset", 0);
    g_list.nstrips = 0;
    g_list.nverts = 0;
    g_list.modvol_tris = 0;
    g_list.nmv = 0;
    g_list.mv_pcw6 = 0;
    g_list.ignored = 0;
    memset(g_list.list_ends, 0, sizeof g_list.list_ends);
    g_current = 7;
    g_mode = MODE_NONE;
    g_pending = g_strip_open = 0;
    g_uclip[0] = 0; g_uclip[1] = 0; g_uclip[2] = 63; g_uclip[3] = 31;
}

const pvr_list *pvr_ta_list(void) { return &g_list; }

void pvr_list_free(pvr_list *l) {
    free(l->strips);
    free(l->verts);
    free(l->verts2);
    free(l->mv);
    memset(l, 0, sizeof *l);
}

/* ------------------------------------------------------------------------
 * YUV converter.  TA_YUV_TEX_BASE 0x005F8148 (destination, 64-bit path),
 * TA_YUV_TEX_CTRL 0x005F814C (u_size [5:0], v_size [13:8] in 16-pixel
 * macroblocks - 1; bit 16 = 4:2:2 input, bit 24 = one texture per macroblock,
 * neither supported), TA_YUV_TEX_CNT 0x005F8150 (macroblocks converted).
 * Input: 384-byte 4:2:0 macroblocks (U 8x8, V 8x8, Y as four 8x8 blocks).
 * Output: YUV422 texels (U, Y0, V, Y1) with a row pitch of the frame width.
 * When the frame completes, ISTNRM bit 6.
 * ---------------------------------------------------------------------- */
#define TA_YUV_TEX_BASE 0x005F8148u
#define TA_YUV_TEX_CTRL 0x005F814Cu
#define TA_YUV_TEX_CNT  0x005F8150u

uint8_t *sh4rt_vram(void);

static uint8_t g_yblk[384];
static uint32_t g_yfill, g_ydest, g_yx, g_yy, g_ywidth, g_yheight, g_yblocks, g_ycount;

void pvr_yuv_init(void) {
    g_yx = g_yy = g_yfill = 0;
    g_ydest = sh4rt_reg_get(TA_YUV_TEX_BASE) & 0x7FFFFFu;
    g_ycount = 0;
    sh4rt_reg_set(TA_YUV_TEX_CNT, 0);
    uint32_t ctrl = sh4rt_reg_get(TA_YUV_TEX_CTRL);
    g_ywidth = ((ctrl & 63) + 1) * 16;
    g_yheight = (((ctrl >> 8) & 63) + 1) * 16;
    g_yblocks = (g_ywidth / 16) * (g_yheight / 16);
}

static void yuv_macroblock(sh4_ctx *c) {
    uint8_t *vram = sh4rt_vram();
    const uint8_t *uv = g_yblk, *y = g_yblk + 128;
    const struct { uint32_t uv, y, out; } quads[4] = {
        {0, 0, 0}, {4, 64, 16}, {32, 128, g_ywidth * 16}, {36, 192, g_ywidth * 16 + 16}};
#define YPUT(o, val) (vram[(g_ydest + (o)) & 0x7FFFFFu] = (val))
    for (int qi = 0; qi < 4; qi++) {
        for (uint32_t row = 0; row < 8; row += 2) {
            for (uint32_t col = 0; col < 8; col += 2) {
                uint8_t u = uv[quads[qi].uv + (row / 2) * 8 + col / 2];
                uint8_t v = uv[quads[qi].uv + (row / 2) * 8 + col / 2 + 64];
                const uint8_t *yy = y + quads[qi].y + row * 8 + col;
                uint32_t o0 = quads[qi].out + row * g_ywidth * 2 + col * 2, o1 = o0 + g_ywidth * 2;
                YPUT(o0, u); YPUT(o0 + 1, yy[0]); YPUT(o0 + 2, v); YPUT(o0 + 3, yy[1]);
                YPUT(o1, u); YPUT(o1 + 1, yy[8]); YPUT(o1 + 2, v); YPUT(o1 + 3, yy[9]);
            }
        }
    }
#undef YPUT
    sh4rt_vram_touch(g_ydest, 15 * g_ywidth * 2 + 32);   /* the 16 rows written (sh4rt.h) */
    g_ycount++;
    sh4rt_reg_set(TA_YUV_TEX_CNT, g_ycount);
    g_ydest += 32;
    g_yx += 16;
    if (g_yx == g_ywidth) {
        g_ydest += 15 * g_ywidth * 2;
        g_yx = 0;
        g_yy += 16;
        if (g_yy == g_yheight) g_yy = 0;
    }
    if (g_ycount == g_yblocks) holly_raise(c, 0, 6);
}

void pvr_yuv_input(sh4_ctx *c, const uint8_t *data, uint32_t len) {
    pvr_render_sync();   /* writes VRAM through the pointer (pvr_display.c, deferred renders) */
    if (!g_yblocks) pvr_yuv_init();
    for (uint32_t i = 0; i < len; i++) {
        if (g_yfill == 0 && g_ycount == g_yblocks) pvr_yuv_init();
        g_yblk[g_yfill++] = data[i];
        if (g_yfill >= sizeof g_yblk) { yuv_macroblock(c); g_yfill = 0; }
    }
}

/* ---- save states (savestate.c): the display list being received, the TA's
 * decoding state and the YUV converter.  New TA state goes here too. ---- */
#include "savestate.h"
void pvr_ta_state_io(ss_io *io) {
    uint32_t ns = g_list.nstrips, nv = g_list.nverts, nm = g_list.nmv, has2 = g_list.verts2 != NULL;
    SS_VAR(io, ns);
    SS_VAR(io, nv);
    SS_VAR(io, nm);
    SS_VAR(io, has2);
    /* counts from a file: far beyond any frame's list (a few hundred thousand
     * vertices), else refused before anything is allocated */
    const uint32_t max_n = 1u << 22;
    if (ss_loading(io) && (ns > max_n || nv > max_n || nm > max_n)) {
        ss_fail(io, "TA list too long");
        ns = nv = nm = has2 = 0;
    } else if (ss_loading(io)) {
        g_list.strips = grow(g_list.strips, &g_list.cap_strips, ns, sizeof(pvr_strip));
        g_list.verts = grow(g_list.verts, &g_list.cap_verts, nv, sizeof(pvr_vertex));
        if (has2) {
            g_list.verts2 = grow(g_list.verts2, &g_list.cap_verts2, g_list.cap_verts, sizeof(pvr_vertex));
        } else {
            free(g_list.verts2);
            g_list.verts2 = NULL;
            g_list.cap_verts2 = 0;
        }
        g_list.mv = grow(g_list.mv, &g_list.cap_mv, nm, sizeof(pvr_mvtri));
        g_list.nstrips = ns;
        g_list.nverts = nv;
        g_list.nmv = nm;
    }
    ss_bytes(io, g_list.strips, (size_t)ns * sizeof(pvr_strip));
    ss_bytes(io, g_list.verts, (size_t)nv * sizeof(pvr_vertex));
    if (has2) ss_bytes(io, g_list.verts2, (size_t)nv * sizeof(pvr_vertex));
    ss_bytes(io, g_list.mv, (size_t)nm * sizeof(pvr_mvtri));
    if (ss_loading(io))   /* the renderer indexes verts with each strip's range */
        for (uint32_t i = 0; i < ns; i++)
            if ((uint64_t)g_list.strips[i].first + g_list.strips[i].count > nv) {
                ss_fail(io, "TA strip outside its vertex list");
                break;
            }
    /* and the other per-strip fields (review round 3, not reached by it): a
     * two-parameter strip reads its second set from verts2 (pvr_rlist.c
     * tri_verts2: from a NULL verts2 without it); the user clip is in tiles
     * (x 0..63, y 0..31, as process() masks it; the render list stores it
     * x32 in 16 bits); a volume triangle's cull mode is 0..3 (a shift count
     * in the volume log) */
    if (ss_loading(io)) {
        const char *bad = NULL;
        for (uint32_t i = 0; i < ns && !bad; i++) {
            const pvr_strip *s = &g_list.strips[i];
            if (s->two && !has2) bad = "TA two-parameter strip without its second vertex set";
            else if (s->clip[0] > 63 || s->clip[2] > 63 || s->clip[1] > 31 || s->clip[3] > 31)
                bad = "TA strip user clip out of range";
        }
        for (uint32_t i = 0; i < nm && !bad; i++)
            if (g_list.mv[i].cull > 3) bad = "TA modifier volume cull mode out of range";
        if (bad) ss_fail(io, bad);
    }
    SS_VAR(io, g_list.modvol_tris);
    SS_VAR(io, g_list.ignored);
    SS_VAR(io, g_list.list_ends);
    SS_VAR(io, g_list.mv_pcw6);
    SS_VAR(io, g_current);
    SS_VAR(io, g_mode);
    SS_VAR(io, g_pcw);
    SS_VAR(io, g_isp);
    SS_VAR(io, g_tsp);
    SS_VAR(io, g_tcw);
    SS_VAR(io, g_two);
    SS_VAR(io, g_tsp2);
    SS_VAR(io, g_tcw2);
    SS_VAR(io, g_mv_isp);
    SS_VAR(io, g_face);
    SS_VAR(io, g_face_off);
    SS_VAR(io, g_face2);
    SS_VAR(io, g_sprite_base);
    SS_VAR(io, g_sprite_off);
    SS_VAR(io, g_vtx64);
    SS_VAR(io, g_pending);
    SS_VAR(io, g_strip_open);
    SS_VAR(io, g_buf);
    SS_VAR(io, g_uclip);
    SS_VAR(io, g_objlist_sets);
    SS_VAR(io, g_yblk);
    SS_VAR(io, g_yfill);
    SS_VAR(io, g_ydest);
    SS_VAR(io, g_yx);
    SS_VAR(io, g_yy);
    SS_VAR(io, g_ywidth);
    SS_VAR(io, g_yheight);
    SS_VAR(io, g_yblocks);
    SS_VAR(io, g_ycount);
    /* indexes from a file (review round 2 N3): the YUV fill indexes the
     * 384-byte macroblock, and an open strip is the last of the list (a
     * strip open with none in the list would write strips[-1]) */
    if (ss_loading(io) && g_yfill >= sizeof g_yblk) {
        ss_fail(io, "YUV converter fill index out of range");
        g_yfill = 0;
    }
    if (ss_loading(io) && g_strip_open && g_list.nstrips == 0) {
        ss_fail(io, "TA strip open with an empty list");
        g_strip_open = 0;
    }
    /* the user clip the next strips take (see the strips above) */
    if (ss_loading(io) && (g_uclip[0] > 63 || g_uclip[2] > 63 || g_uclip[1] > 31 || g_uclip[3] > 31)) {
        ss_fail(io, "TA user clip out of range");
        g_uclip[0] = 0; g_uclip[1] = 0; g_uclip[2] = 63; g_uclip[3] = 31;
    }
}
