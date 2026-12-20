/* Software rasteriser for Dear ImGui draw data: the overlay without the
 * Vulkan presenter (GDI window) and in the headless screenshot test.
 * Triangles with per-vertex colour and the font atlas (nearest texel),
 * scissored, blended source-over; pixel centres, top-left fill rule. */
#include "overlay_internal.h"

#include <math.h>
#include <stdint.h>

static inline float edge(float ax, float ay, float bx, float by, float px, float py) {
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

/* blend s (RGBA float 0..1, premultiplied no) over the 0xAARRGGBB pixel */
static inline void os_blend(uint32_t *d, float r, float g, float b, float a, int premul) {
    if (a <= 0.f) return;
    if (a > 1.f) a = 1.f;
    uint32_t p = *d;
    float dr = (float)((p >> 16) & 255), dg = (float)((p >> 8) & 255), db = (float)(p & 255);
    float ia = 1.f - a;
    int nr = (int)(r * 255.f * a + dr * ia + 0.5f), ng = (int)(g * 255.f * a + dg * ia + 0.5f),
        nb = (int)(b * 255.f * a + db * ia + 0.5f);
    nr = nr > 255 ? 255 : nr;
    ng = ng > 255 ? 255 : ng;
    nb = nb > 255 ? 255 : nb;
    uint32_t na = 255u;
    if (premul) {   /* a premultiplied layer: its alpha accumulates as source-over */
        int x = (int)(a * 255.f + (float)(p >> 24) * ia + 0.5f);
        na = (uint32_t)(x > 255 ? 255 : x);
    }
    *d = na << 24 | (uint32_t)nr << 16 | (uint32_t)ng << 8 | (uint32_t)nb;
}

static void tri(const ImDrawVert *v0, const ImDrawVert *v1, const ImDrawVert *v2, uint32_t *px, int W, int x0c, int y0c,
                int x1c, int y1c, const unsigned char *atlas, int tw, int th, int premul) {
    float area = edge(v0->pos.x, v0->pos.y, v1->pos.x, v1->pos.y, v2->pos.x, v2->pos.y);
    if (area == 0.f) return;
    if (area < 0.f) { const ImDrawVert *t = v1; v1 = v2; v2 = t; area = -area; }
    float minx = fminf(v0->pos.x, fminf(v1->pos.x, v2->pos.x)), maxx = fmaxf(v0->pos.x, fmaxf(v1->pos.x, v2->pos.x));
    float miny = fminf(v0->pos.y, fminf(v1->pos.y, v2->pos.y)), maxy = fmaxf(v0->pos.y, fmaxf(v1->pos.y, v2->pos.y));
    int xa = (int)floorf(minx), xb = (int)ceilf(maxx), ya = (int)floorf(miny), yb = (int)ceilf(maxy);
    if (xa < x0c) xa = x0c;
    if (ya < y0c) ya = y0c;
    if (xb > x1c) xb = x1c;
    if (yb > y1c) yb = y1c;
    if (xa >= xb || ya >= yb) return;
    /* top-left rule: an edge owns its pixels when it is a top or left edge */
    const ImDrawVert *vs[3] = {v0, v1, v2};
    int tl[3];
    for (int i = 0; i < 3; i++) {
        const ImDrawVert *a = vs[(i + 1) % 3], *b = vs[(i + 2) % 3];
        float dx = b->pos.x - a->pos.x, dy = b->pos.y - a->pos.y;
        int topleft = (dy == 0.f && dx > 0.f) || dy < 0.f;
        tl[i] = topleft;
    }
    float inv = 1.f / area;
    float c[3][4];
    for (int i = 0; i < 3; i++) {
        ImU32 col = vs[i]->col;
        c[i][0] = (float)(col & 255) / 255.f;
        c[i][1] = (float)((col >> 8) & 255) / 255.f;
        c[i][2] = (float)((col >> 16) & 255) / 255.f;
        c[i][3] = (float)((col >> 24) & 255) / 255.f;
    }
    int flat = vs[0]->col == vs[1]->col && vs[1]->col == vs[2]->col;
    for (int y = ya; y < yb; y++) {
        float py = (float)y + 0.5f;
        for (int x = xa; x < xb; x++) {
            float pxf = (float)x + 0.5f;
            float w0 = edge(v1->pos.x, v1->pos.y, v2->pos.x, v2->pos.y, pxf, py);
            float w1 = edge(v2->pos.x, v2->pos.y, v0->pos.x, v0->pos.y, pxf, py);
            float w2 = edge(v0->pos.x, v0->pos.y, v1->pos.x, v1->pos.y, pxf, py);
            if (!(w0 > 0.f || (w0 == 0.f && tl[0])) || !(w1 > 0.f || (w1 == 0.f && tl[1])) ||
                !(w2 > 0.f || (w2 == 0.f && tl[2])))
                continue;
            w0 *= inv;
            w1 *= inv;
            w2 *= inv;
            float u = w0 * v0->uv.x + w1 * v1->uv.x + w2 * v2->uv.x;
            float v = w0 * v0->uv.y + w1 * v1->uv.y + w2 * v2->uv.y;
            int tx = (int)(u * (float)tw), ty = (int)(v * (float)th);
            tx = tx < 0 ? 0 : tx >= tw ? tw - 1 : tx;
            ty = ty < 0 ? 0 : ty >= th ? th - 1 : ty;
            const unsigned char *t = atlas + ((size_t)ty * tw + tx) * 4;
            float r, g, b, a;
            if (flat) { r = c[0][0]; g = c[0][1]; b = c[0][2]; a = c[0][3]; }
            else {
                r = w0 * c[0][0] + w1 * c[1][0] + w2 * c[2][0];
                g = w0 * c[0][1] + w1 * c[1][1] + w2 * c[2][1];
                b = w0 * c[0][2] + w1 * c[1][2] + w2 * c[2][2];
                a = w0 * c[0][3] + w1 * c[1][3] + w2 * c[2][3];
            }
            r *= t[0] / 255.f;
            g *= t[1] / 255.f;
            b *= t[2] / 255.f;
            a *= t[3] / 255.f;
            os_blend(&px[(size_t)y * W + x], r, g, b, a, premul);
        }
    }
}

static void os_draw(const ImDrawData *dd, uint32_t *argb, int W, int H, const unsigned char *atlas, int tw, int th, int premul) {
    if (!dd || !argb || !atlas) return;
    ImVec2 off = dd->DisplayPos;
    ImVec2 sc = dd->FramebufferScale;
    for (int n = 0; n < dd->CmdListsCount; n++) {
        const ImDrawList *cl = dd->CmdLists[n];
        const ImDrawVert *vb = cl->VtxBuffer.Data;
        const ImDrawIdx *ib = cl->IdxBuffer.Data;
        for (int i = 0; i < cl->CmdBuffer.Size; i++) {
            const ImDrawCmd *cmd = &cl->CmdBuffer[i];
            if (cmd->UserCallback) continue;
            int x0 = (int)((cmd->ClipRect.x - off.x) * sc.x), y0 = (int)((cmd->ClipRect.y - off.y) * sc.y);
            int x1 = (int)ceilf((cmd->ClipRect.z - off.x) * sc.x), y1 = (int)ceilf((cmd->ClipRect.w - off.y) * sc.y);
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > W) x1 = W;
            if (y1 > H) y1 = H;
            if (x0 >= x1 || y0 >= y1) continue;
            for (unsigned k = 0; k + 2 < cmd->ElemCount; k += 3) {
                ImDrawVert a = vb[cmd->VtxOffset + ib[cmd->IdxOffset + k]];
                ImDrawVert b = vb[cmd->VtxOffset + ib[cmd->IdxOffset + k + 1]];
                ImDrawVert c = vb[cmd->VtxOffset + ib[cmd->IdxOffset + k + 2]];
                a.pos.x = (a.pos.x - off.x) * sc.x; a.pos.y = (a.pos.y - off.y) * sc.y;
                b.pos.x = (b.pos.x - off.x) * sc.x; b.pos.y = (b.pos.y - off.y) * sc.y;
                c.pos.x = (c.pos.x - off.x) * sc.x; c.pos.y = (c.pos.y - off.y) * sc.y;
                tri(&a, &b, &c, argb, W, x0, y0, x1, y1, atlas, tw, th, premul);
            }
        }
    }
}

void overlay_soft_draw(const ImDrawData *dd, uint32_t *argb, int W, int H, const unsigned char *atlas, int tw, int th) {
    os_draw(dd, argb, W, H, atlas, tw, th, 0);
}
/* into a premultiplied-alpha layer (cleared to 0 by the caller): the Direct3D 11
 * presenter blends it over the picture with ONE / INV_SRC_ALPHA, which gives the
 * same pixels as overlay_soft_draw over that picture (up to rounding) */
void overlay_soft_draw_premul(const ImDrawData *dd, uint32_t *argb, int W, int H, const unsigned char *atlas, int tw, int th) {
    os_draw(dd, argb, W, H, atlas, tw, th, 1);
}
