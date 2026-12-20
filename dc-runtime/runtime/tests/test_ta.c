/* TA decoder + render list + software backend tests: hand-built TA streams
 * (packed / float / intensity colour, 64-byte headers and vertices, 16-bit
 * UV, sprites, user tile clip, end-of-list interrupts) and rasterised pixels
 * (background plane, depth, top-left rule on translucent strips, per-triangle
 * sort, punch-through, textures twiddled / strided / VQ / palette / mipmap,
 * framebuffer write, render to texture, scan-out). */
#include "sh4.h"
#include "sh4rt.h"
#include "pvr.h"
#include "game.h"   /* g_sh4rt_game: test_fb_write16 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

/* CPU time of the process in ms (all threads): a time limit that a loaded
 * machine cannot trip (on Windows clock() is wall time) */
static double cpu_ms(void) {
#ifdef _WIN32
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0;
    return ((double)(((unsigned long long)k.dwHighDateTime << 32) | k.dwLowDateTime) +
            (double)(((unsigned long long)u.dwHighDateTime << 32) | u.dwLowDateTime)) / 1e4;
#else
    return (double)clock() * 1000.0 / CLOCKS_PER_SEC;
#endif
}

static int g_fail, g_pass;
#define CHECK(cond, ...) do { if (cond) g_pass++; else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static sh4_ctx *C;
static uint32_t regs[0x800];
#define REG(a) regs[((a) - 0x005F8000u) >> 2]

static uint32_t fu(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* ---- PCW / ISP / TSP / TCW builders ---- */
#define PT_EOL 0u
#define PT_UCLIP 1u
#define PT_POLY 4u
#define PT_SPRITE 5u
#define PT_VTX 7u
static uint32_t pcw(uint32_t type, uint32_t list, uint32_t col, int tex, int off, int gour, int uv16) {
    return type << 29 | list << 24 | col << 4 | (uint32_t)tex << 3 | (uint32_t)off << 2 | (uint32_t)gour << 1 |
           (uint32_t)uv16;
}
#define ISP(depth, cull) ((uint32_t)(depth) << 29 | (uint32_t)(cull) << 27)
#define TSP(src, dst, usealpha, shading, filter, su, sv) \
    ((uint32_t)(src) << 29 | (uint32_t)(dst) << 26 | 2u << 22 | (uint32_t)(usealpha) << 20 | \
     (uint32_t)(filter) << 13 | (uint32_t)(shading) << 6 | (uint32_t)(su) << 3 | (uint32_t)(sv))

/* ---- stream builder ---- */
static uint32_t S[4096];
static uint32_t SN;
static void unit(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g, uint32_t h) {
    uint32_t u[8] = {a, b, c, d, e, f, g, h};
    memcpy(S + SN, u, 32);
    SN += 8;
}
static void vtx_packed(float x, float y, float z, uint32_t col, int eos) {
    unit(PT_VTX << 29 | (uint32_t)eos << 28, fu(x), fu(y), fu(z), 0, 0, col, 0);
}
static void vtx_tex(float x, float y, float z, float u, float v, uint32_t col, int eos) {
    unit(PT_VTX << 29 | (uint32_t)eos << 28, fu(x), fu(y), fu(z), fu(u), fu(v), col, 0);
}
static void eol(void) { unit(0, 0, 0, 0, 0, 0, 0, 0); }
static uint32_t feed(void) {   /* through dma.c's TA input; returns ISTNRM bits raised */
    uint32_t before = holly_status(0);
    holly_clear(C, 0, 7); holly_clear(C, 0, 8); holly_clear(C, 0, 9); holly_clear(C, 0, 10); holly_clear(C, 0, 21);
    (void)before;
    ta_fifo_input(C, (const uint8_t *)S, SN * 4);
    SN = 0;
    return holly_status(0) & ((1u << 7) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 21));
}

/* ---- VRAM helpers ---- */
static void vw32(uint32_t a32, uint32_t v) { memcpy(sh4rt_vram() + pvr_vram32_off(a32), &v, 4); }
static void tw16(uint32_t a64, uint16_t v) { memcpy(sh4rt_vram() + a64, &v, 2); }

/* frame 64x64, background plane at PARAM_BASE + 0x4000 (32-bit path), colour bg */
static void setup_frame(uint32_t bg) {
    memset(regs, 0, sizeof regs);
    REG(0x005F813Cu) = 0x00010001u;   /* TA_GLOB_TILE_CLIP: 2 x 2 tiles */
    REG(0x005F8020u) = 0;             /* PARAM_BASE */
    REG(0x005F808Cu) = (0x4000u / 4) | 1u << 24;   /* ISP_BACKGND_T: tag, skip 1 */
    REG(0x005F8088u) = fu(0.0001f);   /* ISP_BACKGND_D */
    REG(0x005F8098u) = 0;             /* ISP_FEED_CFG: auto sort */
    /* HALF_OFFSET: 7, the boot value both games keep.  D2 mode reads it
     * (pvr_rlist.c: frame.hw PVR_HW_HALF_OFFSET); pvr_soft follows it and
     * pvr_vk renders as with 7, so with 0 the two disagreed (scene_037) */
    REG(0x005F8080u) = 7;
    vw32(0x4000, ISP(7, 0));
    vw32(0x4004, 2u << 22);           /* no fog */
    vw32(0x4008, 0);
    float xy[3][2] = {{0, 0}, {640, 0}, {0, 480}};
    for (int i = 0; i < 3; i++) {
        uint32_t p = 0x400C + (uint32_t)i * 16;
        vw32(p, fu(xy[i][0])); vw32(p + 4, fu(xy[i][1])); vw32(p + 8, fu(0.0001f)); vw32(p + 12, bg);
    }
}

static uint32_t px[4096 * 16];
static pvr_rlist RL;
static const char *g_rlist_dir;   /* --rlist-dir: save every scene for test_gpu */
static int g_scene;
static void render(void) {
    sh4rt_vram_touch_all();   /* the scenes write VRAM directly (sh4rt.h, write generations) */
    pvr_rlist_build(&RL, pvr_ta_list(), regs, sh4rt_vram());
    CHECK(pvr_soft_backend()->render(pvr_soft_backend(), &RL, px), "backend ran");
    if (g_rlist_dir) {
        char path[1024];
        snprintf(path, sizeof path, "%s/scene_%03d.rlist", g_rlist_dir, g_scene++);
        CHECK(pvr_rlist_save(&RL, path), "render list saved to %s", path);
    }
}
static uint32_t at(int x, int y) { return px[y * 64 + x]; }   /* RGBA8, R low */
#define RGBA(r, g, b, a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)
static int near_px(uint32_t a, uint32_t b, int tol) {
    for (int k = 0; k < 32; k += 8) {
        int d = (int)((a >> k) & 255) - (int)((b >> k) & 255);
        if (d < -tol || d > tol) return 0;
    }
    return 1;
}

/* opaque quad strip (0,0)-(w,h) */
static void quad_packed(uint32_t list, uint32_t isp, uint32_t tsp, float x0, float y0, float x1, float y1, float z,
                        uint32_t col) {
    unit(pcw(PT_POLY, list, 0, 0, 0, 1, 0), isp, tsp, 0, 0, 0, 0, 0);
    vtx_packed(x0, y0, z, col, 0);
    vtx_packed(x1, y0, z, col, 0);
    vtx_packed(x0, y1, z, col, 0);
    vtx_packed(x1, y1, z, col, 1);
}

static void test_decoder(void) {
    pvr_ta_reset();
    /* opaque: packed colour triangle */
    unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0), ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
    vtx_packed(0, 0, 1, 0xFFFF0000u, 0);
    vtx_packed(10, 0, 1, 0xFF00FF00u, 0);
    vtx_packed(0, 10, 1, 0xFF0000FFu, 1);
    /* second strip in the same list: float colour (type 1) */
    unit(pcw(PT_POLY, 0, 1, 0, 0, 1, 0), ISP(6, 0), 0, 0, 0, 0, 0, 0);
    unit(PT_VTX << 29, fu(1), fu(2), fu(3), fu(1.f), fu(1.f), fu(0.5f), fu(0.f));
    unit(PT_VTX << 29 | 1u << 28, fu(4), fu(5), fu(6), fu(0.5f), fu(0.f), fu(0.f), fu(2.f));
    eol();
    uint32_t bits = feed();
    CHECK(bits == 1u << 7, "opaque EOL raises bit 7 (got 0x%08X)", bits);
    const pvr_list *l = pvr_ta_list();
    CHECK(l->nstrips == 2 && l->nverts == 5, "2 strips / 5 verts (got %u / %u)", l->nstrips, l->nverts);
    CHECK(l->strips[0].count == 3 && l->verts[1].base == 0xFF00FF00u && l->verts[2].x == 0 && l->verts[2].y == 10,
          "packed vertices decoded");
    CHECK(l->verts[3].base == 0xFFFF7F00u, "float colour ARGB (1,1,.5,0) -> FFFF7F00 (got %08X)", l->verts[3].base);
    CHECK(l->verts[4].base == 0x7F0000FFu, "float colour saturates (got %08X)", l->verts[4].base);
    CHECK((l->strips[0].isp >> 23 & 1) == 1, "PCW Gouraud copied into ISP bit 23");

    /* translucent: intensity with offset (64-byte header), textured intensity vertex */
    unit(pcw(PT_POLY, 2, 2, 1, 1, 1, 0), ISP(6, 0), 0, 0, 0, 0, 0, 0);
    unit(fu(1.f), fu(1.f), fu(0.5f), fu(0.25f), fu(0.f), fu(0.f), fu(1.f), fu(0.f));   /* face, face offset */
    unit(PT_VTX << 29 | 1u << 28, fu(7), fu(8), fu(9), fu(0.25f), fu(0.75f), fu(0.5f), fu(1.0f));
    /* 16-bit UV, packed, textured */
    unit(pcw(PT_POLY, 2, 0, 1, 0, 1, 1), ISP(6, 0), 0, 0, 0, 0, 0, 0);
    unit(PT_VTX << 29 | 1u << 28, fu(1), fu(1), fu(1), (fu(0.5f) & 0xFFFF0000u) | (fu(0.25f) >> 16), 0, 0x80112233u, 0);
    eol();
    bits = feed();
    CHECK(bits == 1u << 9, "translucent EOL raises bit 9 (got 0x%08X)", bits);
    CHECK(l->nstrips == 4, "4 strips (got %u)", l->nstrips);
    const pvr_vertex *v = &l->verts[5];
    CHECK(v->x == 7 && v->u == 0.25f && v->v == 0.75f, "64-byte header paired; vertex after it decoded");
    CHECK(v->base == 0xFF7E3F1Fu, "intensity 0.5 of face (1,1,.5,.25) (got %08X)", v->base);
    CHECK(v->offset == 0x0000FE00u, "offset intensity 1.0 of face offset (got %08X)", v->offset);
    CHECK(l->verts[6].u == 0.5f && l->verts[6].v == 0.25f && l->verts[6].base == 0x80112233u, "16-bit UV decoded");

    /* punch-through via a list opened by a sprite; sprite D solved on the plane */
    uint64_t pb0 = pvr_ta_param_bytes();
    unit(pcw(PT_SPRITE, 4, 0, 1, 0, 0, 1), ISP(6, 0), 0, 0, 0xFF00FF00u, 0x00000010u, 0, 0);
    unit(PT_VTX << 29, fu(0), fu(0), fu(1), fu(10), fu(0), fu(2), fu(10));
    unit(fu(10), fu(3), fu(0), fu(10), 0, fu(0.f) >> 16, (fu(1.f) & 0xFFFF0000u), (fu(1.f) & 0xFFFF0000u) | fu(1.f) >> 16);
    eol();
    bits = feed();
    CHECK(bits == 1u << 21, "punch-through EOL raises bit 21 (got 0x%08X)", bits);
    /* the console stores a textured sprite as one quad of 23 words (probe disc 10 TS_SPRITE_TEX) */
    CHECK(pvr_ta_param_bytes() - pb0 == 23 * 4, "textured sprite: 23 parameter words (got %llu bytes)",
          (unsigned long long)(pvr_ta_param_bytes() - pb0));
    const pvr_strip *sp = &l->strips[l->nstrips - 1];
    CHECK(sp->count == 4, "sprite = 4-vertex strip");
    const pvr_vertex *d = &l->verts[sp->first + 2];
    CHECK(d->x == 0 && d->y == 10 && fabsf(d->z - 2.f) < 1e-5f && fabsf(d->u - 0.f) < 1e-6f &&
              fabsf(d->v - 1.f) < 1e-6f, "sprite D: (0,10) z=2 uv=(0,1) (got z=%f uv=%f,%f)", d->z, d->u, d->v);
    CHECK(l->verts[sp->first].base == 0xFF00FF00u && l->verts[sp->first].offset == 0x10, "sprite colours");

    /* modifier volume list: counted, EOL bit 8 */
    unit(pcw(PT_POLY, 1, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0, 0, 0);
    unit(PT_VTX << 29, 0, 0, 0, 0, 0, 0, 0);
    unit(0, 0, 0, 0, 0, 0, 0, 0);
    eol();
    bits = feed();
    CHECK(bits == 1u << 8, "opaque MV EOL raises bit 8 (got 0x%08X)", bits);
    CHECK(l->modvol_tris == 1, "1 modifier volume triangle");
    /* EOL with no open list: interrupt for the PCW's list type (as IllbleedRecomp/Flycast) */
    unit(3u << 24, 0, 0, 0, 0, 0, 0, 0);
    bits = feed();
    CHECK(bits == 1u << 10, "empty translucent MV EOL raises bit 10 (got 0x%08X)", bits);
    CHECK(l->list_ends[0] == 1 && l->list_ends[2] == 1 && l->list_ends[4] == 1, "list end counts");
    pvr_ta_reset();
    CHECK(pvr_ta_list()->nstrips == 0, "reset empties the list");
    /* an untextured sprite: 19 words (probe disc 10 TS_SPRITE) */
    pb0 = pvr_ta_param_bytes();
    unit(pcw(PT_SPRITE, 4, 0, 0, 0, 0, 0), ISP(6, 0), 0, 0, 0xFF00FF00u, 0, 0, 0);
    unit(PT_VTX << 29, fu(0), fu(0), fu(1), fu(10), fu(0), fu(2), fu(10));
    unit(fu(10), fu(3), fu(0), fu(10), 0, 0, 0, 0);
    eol();
    feed();
    CHECK(pvr_ta_param_bytes() - pb0 == 19 * 4, "untextured sprite: 19 parameter words (got %llu bytes)",
          (unsigned long long)(pvr_ta_param_bytes() - pb0));
    pvr_ta_reset();
}

static void test_background_depth(void) {
    setup_frame(0xFF204060u);
    pvr_ta_reset();
    /* far red drawn after near green: depth mode 6 (>=) keeps green */
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 8, 8, 40, 40, 0.5f, 0xFF00FF00u);
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 16, 16, 56, 56, 0.25f, 0xFFFF0000u);
    eol();
    feed();
    render();
    CHECK(at(2, 2) == RGBA(0x20, 0x40, 0x60, 0xFF), "background colour (got %08X)", at(2, 2));
    CHECK(at(20, 20) == RGBA(0, 255, 0, 255), "near green wins (got %08X)", at(20, 20));
    CHECK(at(50, 50) == RGBA(255, 0, 0, 255), "far red where uncovered (got %08X)", at(50, 50));
    CHECK(at(8, 8) == RGBA(0, 255, 0, 255) && at(7, 8) != RGBA(0, 255, 0, 255) && at(39, 39) == RGBA(0, 255, 0, 255) &&
              at(40, 20) == RGBA(255, 0, 0, 255), "integer edges: [8,40) covered");
    /* Gouraud: horizontal ramp */
    pvr_ta_reset();
    unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0), ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
    vtx_packed(0, 0, 1, 0xFF000000u, 0);
    vtx_packed(64, 0, 1, 0xFFFFFFFFu, 0);
    vtx_packed(0, 64, 1, 0xFF000000u, 0);
    vtx_packed(64, 64, 1, 0xFFFFFFFFu, 1);
    eol();
    feed();
    render();
    uint32_t mid = at(32, 10);
    CHECK(near_px(mid, RGBA(130, 130, 130, 255), 3), "Gouraud midpoint ~130 (got %08X)", mid);
    /* culling: cull mode 3 (cull positive area) drops this CW-in-math strip */
    pvr_ta_reset();
    quad_packed(0, ISP(7, 3), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 64, 64, 1, 0xFFFFFFFFu);
    quad_packed(0, ISP(7, 2), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 32, 32, 1, 0xFF0000FFu);
    eol();
    feed();
    render();
    CHECK(RL.culled == 2, "one quad's 2 triangles culled (got %u)", RL.culled);
}

static void test_translucent(void) {
    /* 50% white over black as a 2-triangle strip whose diagonal crosses pixel
     * centres: every pixel must be blended exactly once */
    setup_frame(0xFF000000u);
    pvr_ta_reset();
    unit(pcw(PT_POLY, 2, 0, 0, 0, 1, 0), ISP(7, 0), TSP(4, 5, 1, 0, 0, 0, 0), 0, 0, 0, 0, 0);
    vtx_packed(0, 0, 1, 0x80FFFFFFu, 0);
    vtx_packed(64, 0, 1, 0x80FFFFFFu, 0);
    vtx_packed(0, 64, 1, 0x80FFFFFFu, 0);
    vtx_packed(64, 64, 1, 0x80FFFFFFu, 1);
    eol();
    feed();
    render();
    int bad = 0;
    uint32_t ref = at(10, 30);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++)
            if (at(x, y) != ref) bad++;
    CHECK(near_px(ref, RGBA(128, 128, 128, 191), 1) && bad == 0,
          "uniform 50%% blend, no seam (ref %08X, %d differing pixels)", ref, bad);

    /* per-triangle sort: near blue submitted first, far red second; auto sort
     * draws red first, so blue (alpha 0.5 over red over black) dominates */
    pvr_ta_reset();
    quad_packed(2, ISP(7, 0), TSP(4, 5, 1, 0, 0, 0, 0), 0, 0, 64, 64, 0.9f, 0x800000FFu);
    quad_packed(2, ISP(7, 0), TSP(4, 5, 1, 0, 0, 0, 0), 0, 0, 64, 64, 0.1f, 0x80FF0000u);
    eol();
    feed();
    render();
    uint32_t c = at(32, 32);
    CHECK(RL.translucent_sorted == 4, "4 translucent triangles sorted (got %u)", RL.translucent_sorted);
    CHECK(near_px(c | 0xFF000000u, RGBA(64, 0, 128, 255), 2), "sorted blend: far red then near blue (got %08X)", c);
    /* presort mode (ISP_FEED_CFG bit 0): submission order kept */
    REG(0x005F8098u) = 1;
    render();
    c = at(32, 32);
    CHECK(near_px(c | 0xFF000000u, RGBA(128, 0, 64, 255), 2), "presorted: submission order (got %08X)", c);
}

/* one modifier volume triangle (64-byte vertex parameter) */
static void mv_tri(float ax, float ay, float az, float bx, float by, float bz, float cx, float cy, float cz) {
    unit(PT_VTX << 29, fu(ax), fu(ay), fu(az), fu(bx), fu(by), fu(bz), fu(cx));
    unit(fu(cy), fu(cz), 0, 0, 0, 0, 0, 0);
}
/* a box over [x0, x1) x [y0, y1) between 1/w zf (back) and zn (front) in
 * list `list`: front and back quads (the sides are edge-on); the last
 * triangle under a header with the volume instruction */
static void mv_box(uint32_t list, uint32_t instr, float x0, float y0, float x1, float y1, float zn, float zf) {
    unit(pcw(PT_POLY, list, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0, 0, 0);
    mv_tri(x0, y0, zn, x1, y0, zn, x0, y1, zn);
    mv_tri(x1, y0, zn, x1, y1, zn, x0, y1, zn);
    mv_tri(x0, y0, zf, x1, y0, zf, x0, y1, zf);
    unit(pcw(PT_POLY, list, 0, 0, 0, 0, 0) | 1u << 6, instr << 29, 0, 0, 0, 0, 0, 0);
    mv_tri(x1, y0, zf, x1, y1, zf, x0, y1, zf);
}

static void test_modvol(void) {
    /* cheap shadow: an affected white floor (z 0.5), an unaffected red
     * strip; one inside-last box (1/w 0.1 .. 1.0) over [16, 48) */
    setup_frame(0xFF000000u);
    REG(0x005F8074u) = 0x100u | 0x80u;   /* FPU_SHAD_SCALE: cheap shadow, 128/256 */
    pvr_ta_reset();
    unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0) | 1u << 7, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
    vtx_packed(0, 0, 0.5f, 0xFFFFFFFFu, 0);
    vtx_packed(64, 0, 0.5f, 0xFFFFFFFFu, 0);
    vtx_packed(0, 64, 0.5f, 0xFFFFFFFFu, 0);
    vtx_packed(64, 64, 0.5f, 0xFFFFFFFFu, 1);
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 28, 64, 36, 0.6f, 0xFFFF0000u);
    eol();
    mv_box(1, 1, 16, 16, 48, 48, 1.0f, 0.1f);
    eol();
    uint32_t bits = feed();
    CHECK(bits == ((1u << 7) | (1u << 8)), "opaque and opaque MV EOL (got 0x%08X)", bits);
    const pvr_list *l = pvr_ta_list();
    CHECK(l->nmv == 4 && l->mv[3].mode == 1 && l->mv[0].mode == 0 && l->mv[0].list == 1 && l->mv[1].z[0] == 1.0f &&
              l->mv[3].x[0] == 48 && l->mv_pcw6 == 1,
          "4 volume triangles recorded, the last with instruction 1 (nmv %u)", l->nmv);
    CHECK(l->strips[0].pcw >> 7 & 1, "affected strip keeps PCW bit 7");
    render();
    CHECK(RL.nmvtris == 4 && RL.frame.shadow_scale == 0x180u, "render list carries volumes and FPU_SHAD_SCALE");
    CHECK(at(32, 20) == RGBA(127, 127, 127, 255), "inside: white x 128/256 = 127 (got %08X)", at(32, 20));
    CHECK(at(8, 20) == RGBA(255, 255, 255, 255) && at(52, 52) == RGBA(255, 255, 255, 255), "outside unchanged");
    CHECK(at(32, 30) == RGBA(255, 0, 0, 255), "unaffected polygon inside unchanged (got %08X)", at(32, 30));
    CHECK(at(16, 16) == RGBA(127, 127, 127, 255) && at(15, 16) == RGBA(255, 255, 255, 255) &&
              at(47, 47) == RGBA(127, 127, 127, 255) && at(48, 47) == RGBA(255, 255, 255, 255),
          "volume edges follow the fill rule: [16, 48)");
    {   /* the same scene with a volume and a polygon whose boxes start 2^31 or
         * more right of / below the screen (D2's outdoor fight end: shadow
         * volumes at x ~ 1e10): nothing drawn, and no scan of the int range */
        pvr_ta_reset();
        unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0) | 1u << 7, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
        vtx_packed(0, 0, 0.5f, 0xFFFFFFFFu, 0);
        vtx_packed(64, 0, 0.5f, 0xFFFFFFFFu, 0);
        vtx_packed(0, 64, 0.5f, 0xFFFFFFFFu, 0);
        vtx_packed(64, 64, 0.5f, 0xFFFFFFFFu, 1);
        quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 28, 64, 36, 0.6f, 0xFFFF0000u);
        unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0), ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
        vtx_packed(3e9f, 10, 0.9f, 0xFF00FF00u, 0);
        vtx_packed(4e9f, 10, 0.9f, 0xFF00FF00u, 0);
        vtx_packed(3e9f, 50, 0.9f, 0xFF00FF00u, 1);
        unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0), ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
        vtx_packed(10, 3e9f, 0.9f, 0xFF00FF00u, 0);
        vtx_packed(50, 3e9f, 0.9f, 0xFF00FF00u, 0);
        vtx_packed(10, 4e9f, 0.9f, 0xFF00FF00u, 1);
        eol();
        mv_box(1, 1, 16, 16, 48, 48, 1.0f, 0.1f);
        unit(pcw(PT_POLY, 1, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0, 0, 0);
        mv_tri(3e9f, 10, 1.0f, 4e9f, 10, 1.0f, 3e9f, 50, 1.0f);
        mv_tri(10, 3e9f, 1.0f, 50, 3e9f, 1.0f, 10, 4e9f, 1.0f);
        unit(pcw(PT_POLY, 1, 0, 0, 0, 0, 0) | 1u << 6, 1u << 29, 0, 0, 0, 0, 0, 0);
        mv_tri(3e9f, 10, 0.1f, 4e9f, 50, 0.1f, 3e9f, 50, 0.1f);
        eol();
        feed();
        const double t0 = cpu_ms();
        render();
        const double ms = cpu_ms() - t0;
        CHECK(ms < 2000, "far-away triangles: render %.0f ms of CPU time", ms);
        CHECK(at(32, 20) == RGBA(127, 127, 127, 255) && at(8, 20) == RGBA(255, 255, 255, 255) &&
                  at(32, 30) == RGBA(255, 0, 0, 255) && at(63, 12) == RGBA(255, 255, 255, 255) &&
                  at(12, 63) == RGBA(255, 255, 255, 255),
              "far-away triangles: nothing drawn (got %08X %08X %08X %08X %08X)", at(32, 20), at(8, 20), at(32, 30),
              at(63, 12), at(12, 63));
    }
    /* the floor in front of the box (1/w 2.0): not inside */
    pvr_ta_reset();
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 64, 64, 2.0f, 0xFF00FF00u);
    S[SN - 40] |= 1u << 7;   /* the quad's PCW: affected */
    eol();
    mv_box(1, 1, 16, 16, 48, 48, 1.0f, 0.1f);
    eol();
    feed();
    render();
    CHECK(at(32, 32) == RGBA(0, 255, 0, 255), "surface in front of the volume not shadowed (got %08X)", at(32, 32));
    /* outside-last after inside-last: A and not B */
    pvr_ta_reset();
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 64, 64, 0.5f, 0xFFFFFFFFu);
    S[SN - 40] |= 1u << 7;
    eol();
    mv_box(1, 1, 8, 8, 40, 40, 1.0f, 0.1f);
    mv_box(1, 2, 24, 24, 56, 56, 1.0f, 0.1f);
    eol();
    feed();
    render();
    CHECK(at(12, 12) == RGBA(127, 127, 127, 255) && at(30, 30) == RGBA(255, 255, 255, 255) &&
              at(50, 50) == RGBA(255, 255, 255, 255),
          "inclusion then exclusion: shadow only in A - B (got %08X %08X %08X)", at(12, 12), at(30, 30), at(50, 50));
    /* two parameters (FPU_SHAD_SCALE bit 8 = 0, PCW bit 6): packed colours
     * 0 / 1 at vertex words 4 / 5, the second set's TSP at header word 4 */
    REG(0x005F8074u) = 0x80u;
    pvr_ta_reset();
    unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0) | 1u << 7 | 1u << 6, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0,
         TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0);
    float q[4][2] = {{0, 0}, {64, 0}, {0, 64}, {64, 64}};
    for (int i = 0; i < 4; i++)
        unit(PT_VTX << 29 | (uint32_t)(i == 3) << 28, fu(q[i][0]), fu(q[i][1]), fu(0.5f), 0xFF0000FFu, 0xFFFFFF00u, 0, 0);
    eol();
    mv_box(1, 1, 16, 16, 48, 48, 1.0f, 0.1f);
    eol();
    feed();
    CHECK(l->nverts == 4 && l->verts2 && l->verts[0].base == 0xFF0000FFu && l->verts2[0].base == 0xFFFFFF00u &&
              l->strips[0].two,
          "two-volume vertex: both colours decoded");
    render();
    CHECK(at(32, 20) == RGBA(255, 255, 0, 255) && at(8, 8) == RGBA(0, 0, 255, 255),
          "two parameters: second colour inside, first outside (got %08X %08X)", at(32, 20), at(8, 8));
    REG(0x005F8074u) = 0;
    pvr_ta_reset();
}

/* Near-clamped shadow volumes (pvr_rlist.c mv_nearclip): a triangular prism
 * like Illbleed's bone shadows, rings top T, middle T + L, bottom T + 2L in
 * view space (X sx, Y sy, w), projected the way njCnkModVertex does:
 * x = X / w + 320, and 1/w = 1e5 instead when w <= 1e-5. */
static void mv_proj(const double *p, float *o) {
    double rw = p[2] > 1e-5 ? 1.0 / p[2] : 100000.0;
    o[0] = (float)(p[0] * rw + 320.0);
    o[1] = (float)(p[1] * rw + 240.0);
    o[2] = (float)rw;
}
static const double MV_T[3][2] = {{-30, -20}, {30, -20}, {0, 25}}, MV_L[3] = {12, 16, -6};
static void mv_prism(const double *tw) {   /* top ring depths per column */
    float r[3][3][3];   /* ring, column, x y z */
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 3; i++) {
            double p[3] = {MV_T[i][0] + k * MV_L[0], MV_T[i][1] + k * MV_L[1], tw[i] + k * MV_L[2]};
            mv_proj(p, r[k][i]);
        }
    unit(pcw(PT_POLY, 1, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0, 0, 0);
#define MVV(k, i) r[k][i][0], r[k][i][1], r[k][i][2]
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 3; i++) {
            int j = (i + 1) % 3;
            mv_tri(MVV(k, i), MVV(k, j), MVV(k + 1, i));
            mv_tri(MVV(k, j), MVV(k + 1, j), MVV(k + 1, i));
        }
    mv_tri(MVV(0, 0), MVV(0, 1), MVV(0, 2));
    unit(pcw(PT_POLY, 1, 0, 0, 0, 0, 0) | 1u << 6, 1u << 29, 0, 0, 0, 0, 0, 0);
    mv_tri(MVV(2, 0), MVV(2, 2), MVV(2, 1));
#undef MVV
}
/* after a build: 1 if no clamped vertex is left and every cut point (1/w 20,
 * the plane w = 0.05) is where a true edge of the prism (any two of its
 * vertices) crosses that plane; -1 if the volume was left as the game sent
 * it; 0 otherwise */
static int mv_cut_ok(const double *tw) {
    double P[9][3];
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 3; i++) {
            P[k * 3 + i][0] = MV_T[i][0] + k * MV_L[0];
            P[k * 3 + i][1] = MV_T[i][1] + k * MV_L[1];
            P[k * 3 + i][2] = tw[i] + k * MV_L[2];
        }
    int clamped = 0, cuts = 0, bad = 0;
    for (uint32_t t = 0; t < RL.nmvtris; t++)
        for (int j = 0; j < 3; j++) {
            const pvr_mvtri *m = &RL.mvtris[t];
            if (m->z[j] == 100000.0f) clamped++;
            if (fabsf(m->z[j] - 20.f) > 1e-3f) continue;
            cuts++;
            double best = 1e30;
            for (int a = 0; a < 9; a++)
                for (int b = 0; b < 9; b++) {
                    if ((P[a][2] - 0.05) * (P[b][2] - 0.05) >= 0) continue;
                    double s = (0.05 - P[a][2]) / (P[b][2] - P[a][2]);
                    double x = (P[a][0] + s * (P[b][0] - P[a][0])) / 0.05 + 320;
                    double y = (P[a][1] + s * (P[b][1] - P[a][1])) / 0.05 + 240;
                    double d = fabs(x - m->x[j]) + fabs(y - m->y[j]);
                    if (d < best) best = d;
                }
            bad += best > 0.05;
        }
    if (clamped) return cuts ? 0 : -1;
    return cuts && !bad;
}
/* A beam like D2's flashlight (pvr.h pvr_mv_note_clamped): two rings of 24
 * vertices, the near one behind the camera (w -50 .. -62, tilted), the far one
 * in front (w 30), one quad per column and a fan cap on each ring: 92
 * triangles, one in-front vertex per column and no common direction, so the
 * line search cannot place the clamped ring.  With the game's true positions
 * noted it is cut at w = 0.05 on the true side edges; without them it is left
 * as the game sent it. */
enum { BEAM_N = 24 };
static void beam_pts(double P[2][BEAM_N][3]) {
    for (int i = 0; i < BEAM_N; i++) {
        double a = i * 6.283185307179586 / BEAM_N;
        P[0][i][0] = 40 * cos(a) + 7;
        P[0][i][1] = 40 * sin(a) - 5;
        P[0][i][2] = -50 - 12 * (0.5 + 0.5 * cos(a));
        P[1][i][0] = 10 * cos(a) + 3;
        P[1][i][1] = 10 * sin(a) + 2;
        P[1][i][2] = 30;
    }
}
static void mv_beam(int note) {
    double P[2][BEAM_N][3];
    float r[2][BEAM_N][3];
    beam_pts(P);
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < BEAM_N; i++) {
            mv_proj(P[k][i], r[k][i]);
            if (note && r[k][i][2] == 100000.0f) pvr_mv_note_clamped(r[k][i][0], r[k][i][1], P[k][i][0], P[k][i][1], P[k][i][2]);
        }
    unit(pcw(PT_POLY, 1, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0, 0, 0);
#define BV(k, i) r[k][i][0], r[k][i][1], r[k][i][2]
    for (int i = 0; i < BEAM_N; i++) {
        int j = (i + 1) % BEAM_N;
        mv_tri(BV(0, i), BV(0, j), BV(1, i));
        mv_tri(BV(0, j), BV(1, j), BV(1, i));
    }
    for (int i = 1; i + 1 < BEAM_N; i++) mv_tri(BV(1, 0), BV(1, i), BV(1, i + 1));
    for (int i = 1; i + 2 < BEAM_N; i++) mv_tri(BV(0, 0), BV(0, i + 1), BV(0, i));
    unit(pcw(PT_POLY, 1, 0, 0, 0, 0, 0) | 1u << 6, 1u << 29, 0, 0, 0, 0, 0, 0);
    mv_tri(BV(0, 0), BV(0, BEAM_N - 1), BV(0, BEAM_N - 2));
#undef BV
}
/* 1 if cut: no clamped vertex left, every cut point (1/w 20) on a side edge
 * (near i to far i) where it crosses w = 0.05, and all 24 side edges cut;
 * -1 if left with its clamped vertices; 0 otherwise */
static int mv_beam_ok(void) {
    double P[2][BEAM_N][3];
    beam_pts(P);
    int clamped = 0, bad = 0, hit[BEAM_N] = {0};
    for (uint32_t t = 0; t < RL.nmvtris; t++)
        for (int j = 0; j < 3; j++) {
            const pvr_mvtri *m = &RL.mvtris[t];
            if (m->z[j] == 100000.0f) clamped++;
            if (fabsf(m->z[j] - 20.f) > 1e-3f) continue;
            double best = 1e30;
            int bi = -1;
            for (int e = 0; e < 2 * BEAM_N; e++) {   /* side edges near i - far i, diagonals near i+1 - far i */
                int i = e % BEAM_N;
                const double *a = P[0][e < BEAM_N ? i : (i + 1) % BEAM_N], *b = P[1][i];
                double s = (0.05 - a[2]) / (b[2] - a[2]);
                double x = (a[0] + s * (b[0] - a[0])) / 0.05 + 320, y = (a[1] + s * (b[1] - a[1])) / 0.05 + 240;
                double d = fabs(x - m->x[j]) + fabs(y - m->y[j]);
                if (d < best) { best = d; bi = e; }
            }
            if (best > 0.05) bad++;
            else if (bi < BEAM_N) hit[bi] = 1;
        }
    if (clamped) return RL.nmvtris == 92 ? -1 : 0;
    int all = 1;
    for (int i = 0; i < BEAM_N; i++) all &= hit[i];
    return !bad && all;
}
static void test_mv_beam(void) {
    pvr_ta_reset();
    eol();
    mv_beam(0);
    eol();
    feed();
    render();
    CHECK(mv_beam_ok() == -1, "two-ring beam, clamped ring not reported: left as sent (nmvtris %u)", RL.nmvtris);
    pvr_ta_reset();
    eol();
    mv_beam(1);
    eol();
    feed();
    render();
    CHECK(mv_beam_ok() == 1, "two-ring beam, the game's true positions noted: cut on its side edges (nmvtris %u)",
          RL.nmvtris);
    pvr_ta_reset();
}
static void test_mv_nearclip(void) {
    setup_frame(0xFF000000u);
    /* the camera so close that the middle ring is behind it too, and no
     * frame direction seen yet: nothing to reconstruct from, left as is */
    const double close[3] = {3, 3, 3}, one_column[3] = {8, 3, 3};
    /* ... while a receiver on screen (PCW bit 7) is near enough to be inside
     * it: 1/w 0.5 (w 2) against the top ring's 1/3 */
    pvr_ta_reset();
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 64, 64, 0.01f, 0xFFFFFFFFu);
    S[SN - 40] |= 1u << 7;
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 40, 40, 64, 64, 0.5f, 0xFFFFFFFFu);
    S[SN - 40] |= 1u << 7;
    eol();
    mv_prism(close);
    eol();
    feed();
    render();
    CHECK(mv_cut_ok(close) == -1, "both rings behind the camera, no direction yet, a receiver in reach: left as is "
          "(nmvtris %u)", RL.nmvtris);
    /* every receiver on screen farther than the volume's in-front vertices
     * (1/w 0.01 < 1/3; the near one only off screen): it cannot be inside,
     * the volume is dropped (its clamped triangles drew wrong wedges) */
    pvr_ta_reset();
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 64, 64, 0.01f, 0xFFFFFFFFu);
    S[SN - 40] |= 1u << 7;
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 80, -40, 200, 120, 0.5f, 0xFFFFFFFFu);
    S[SN - 40] |= 1u << 7;
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), 40, 40, 64, 64, 0.5f, 0xFFFFFFFFu);   /* not a receiver */
    eol();
    mv_prism(close);
    eol();
    feed();
    render();
    CHECK(RL.nmvtris == 0, "no receiver in reach: the unreconstructable volume dropped (nmvtris %u)", RL.nmvtris);
    /* a near receiver triangle crossing into the screen counts (clipped, not
     * judged by its corners): x -100 .. 10 at 1/w 0.5 */
    pvr_ta_reset();
    quad_packed(0, ISP(6, 0), TSP(1, 0, 0, 0, 0, 0, 0), -100, 0, 10, 64, 0.5f, 0xFFFFFFFFu);
    S[SN - 40] |= 1u << 7;
    eol();
    mv_prism(close);
    eol();
    feed();
    render();
    CHECK(mv_cut_ok(close) == -1, "a receiver reaching into the screen: left as is (nmvtris %u)", RL.nmvtris);
    /* one column still has two vertices in front: the frame direction from
     * that column alone, the volume cut at w = 0.05 */
    pvr_ta_reset();
    eol();
    mv_prism(one_column);
    eol();
    feed();
    render();
    CHECK(mv_cut_ok(one_column) == 1, "direction from one column: cut on the true lines (nmvtris %u)", RL.nmvtris);
    /* the next frame has no direction of its own: the last one's */
    pvr_ta_reset();
    eol();
    mv_prism(close);
    eol();
    feed();
    render();
    CHECK(mv_cut_ok(close) == 1, "both rings behind the camera: cut with the last frame's direction (nmvtris %u)",
          RL.nmvtris);
    pvr_ta_reset();
    test_mv_beam();
}

static void test_punch_clip(void) {
    setup_frame(0xFF000000u);
    REG(0x005F811Cu) = 0x80;   /* PT_ALPHA_REF */
    pvr_ta_reset();
    quad_packed(4, ISP(6, 0), TSP(1, 0, 1, 0, 0, 0, 0), 0, 0, 32, 64, 1, 0x7FFF0000u);   /* alpha 127: rejected */
    quad_packed(4, ISP(6, 0), TSP(1, 0, 1, 0, 0, 0, 0), 32, 0, 64, 64, 1, 0x80FF0000u);  /* alpha 128: kept */
    eol();
    feed();
    render();
    CHECK(at(10, 10) == RGBA(0, 0, 0, 255), "punch-through below ref discarded (got %08X)", at(10, 10));
    CHECK(at(40, 10) == RGBA(255, 0, 0, 128), "punch-through at ref drawn (got %08X)", at(40, 10));

    /* user tile clip: tile (1,1) only, inside mode; then outside mode */
    pvr_ta_reset();
    unit(PT_UCLIP << 29, 0, 0, 0, 1, 1, 1, 1);
    unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0) | 2u << 16, ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
    vtx_packed(0, 0, 1, 0xFF00FF00u, 0);
    vtx_packed(64, 0, 1, 0xFF00FF00u, 0);
    vtx_packed(0, 64, 1, 0xFF00FF00u, 0);
    vtx_packed(64, 64, 1, 0xFF00FF00u, 1);
    eol();
    feed();
    render();
    CHECK(at(31, 31) == RGBA(0, 0, 0, 255) && at(32, 32) == RGBA(0, 255, 0, 255) && at(63, 63) == RGBA(0, 255, 0, 255) &&
              at(40, 10) == RGBA(0, 0, 0, 255), "inside clip: only tile (1,1) drawn");
    pvr_ta_reset();
    unit(PT_UCLIP << 29, 0, 0, 0, 1, 1, 1, 1);
    unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0) | 3u << 16, ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 0, 0, 0);
    vtx_packed(0, 0, 1, 0xFF00FF00u, 0);
    vtx_packed(64, 0, 1, 0xFF00FF00u, 0);
    vtx_packed(0, 64, 1, 0xFF00FF00u, 0);
    vtx_packed(64, 64, 1, 0xFF00FF00u, 1);
    eol();
    feed();
    render();
    CHECK(at(40, 40) == RGBA(0, 0, 0, 255) && at(10, 10) == RGBA(0, 255, 0, 255), "outside clip");
}

static void tex_quad(uint32_t tsp, uint32_t tcw, uint32_t col) {
    unit(pcw(PT_POLY, 0, 0, 1, 0, 1, 0), ISP(7, 0), tsp, tcw, 0, 0, 0, 0);
    vtx_tex(0, 0, 1, 0, 0, col, 0);
    vtx_tex(64, 0, 1, 1, 0, col, 0);
    vtx_tex(0, 64, 1, 0, 1, col, 0);
    vtx_tex(64, 64, 1, 1, 1, col, 1);
    eol();
    feed();
}

static void test_textures(void) {
    setup_frame(0xFF000000u);
    uint8_t *vram = sh4rt_vram();
    /* strided (non-twiddled) 8x8 RGB565: left half red, right half blue */
    uint32_t A = 0x100000;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) tw16(A + 2u * (uint32_t)(y * 8 + x), x < 4 ? 0xF800 : 0x001F);
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 0, 0, 0, 0, 0), 1u << 27 | 1u << 26 | (A >> 3), 0xFFFFFFFFu);
    render();
    CHECK(at(8, 30) == RGBA(255, 0, 0, 255) && at(56, 30) == RGBA(0, 0, 255, 255), "strided RGB565 decal (got %08X %08X)",
          at(8, 30), at(56, 30));
    /* modulate (shading 1) with a grey vertex colour */
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 0, 1, 0, 0, 0), 1u << 27 | 1u << 26 | (A >> 3), 0xFF808080u);
    render();
    CHECK(near_px(at(8, 30), RGBA(128, 0, 0, 255), 1), "modulate (got %08X)", at(8, 30));

    /* twiddled 8x8 ARGB1555: one green texel at (7,0) = twiddled index 42 */
    uint32_t B = 0x101000;
    memset(vram + B, 0, 128);
    tw16(B + 84, 0x83E0);
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 1, 0, 0, 0, 0), 0u << 27 | (B >> 3), 0xFFFFFFFFu);
    render();
    CHECK(at(60, 4) == RGBA(0, 255, 0, 255) && at(4, 4) == RGBA(0, 0, 0, 0) && at(60, 12) == RGBA(0, 0, 0, 0),
          "twiddled texel (7,0) (got %08X %08X)", at(60, 4), at(4, 4));

    /* bilinear: 2-texel ramp seen at a texel boundary is a blend */
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 0, 0, 1, 0, 0), 1u << 27 | 1u << 26 | (A >> 3), 0xFFFFFFFFu);
    render();
    uint32_t m = at(32, 30);
    CHECK(near_px(m, RGBA(128, 0, 128, 255), 20), "bilinear at the red/blue boundary (got %08X)", m);

    /* PAL8 (twiddled) with ARGB8888 palette: index 5 everywhere */
    uint32_t P = 0x102000;
    memset(vram + P, 5, 64);
    REG(0x005F8108u) = 3;                  /* PAL_RAM_CTRL: ARGB8888 */
    REG(0x005F9000u + 4 * (256 + 5)) = 0xFF123456u;   /* bank 1 */
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 0, 0, 0, 0, 0), 6u << 27 | 1u << 25 | (P >> 3), 0xFFFFFFFFu);
    render();
    CHECK(at(20, 20) == RGBA(0x12, 0x34, 0x56, 0xFF), "PAL8 bank 1 (got %08X)", at(20, 20));
    /* PAL4: nibble order (low nibble = even twiddled index) */
    memset(vram + P, 0x21, 32);
    REG(0x005F9000u + 4 * (16 * 3 + 1)) = 0xFF0000FFu;
    REG(0x005F9000u + 4 * (16 * 3 + 2)) = 0xFFFF0000u;
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 0, 0, 0, 0, 0), 5u << 27 | 3u << 21 | (P >> 3), 0xFFFFFFFFu);
    render();
    CHECK(at(4, 4) == RGBA(0, 0, 255, 255) && at(4, 12) == RGBA(255, 0, 0, 255), "PAL4 nibbles (got %08X %08X)", at(4, 4),
          at(4, 12));

    /* VQ 8x8 RGB565: codebook entry 1 = 4 texels of green, indices all 1 */
    uint32_t V = 0x104000;
    memset(vram + V, 0, 2048 + 16);
    for (int k = 0; k < 4; k++) tw16(V + 8 + 2u * (uint32_t)k, 0x07E0);
    memset(vram + V + 2048, 1, 16);
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 0, 0, 0, 0, 0), 1u << 30 | 1u << 27 | (V >> 3), 0xFFFFFFFFu);
    render();
    CHECK(at(33, 33) == RGBA(0, 255, 0, 255), "VQ (got %08X)", at(33, 33));

    /* mipmapped 8x8 twiddled RGB565: level 0 (8x8) white, smaller levels red;
     * drawn at 64x64 (magnified) it samples level 0; drawn at 2x2 a small level */
    uint32_t M = 0x108000;
    memset(vram + M, 0, 0x100);
    for (int i = 0; i < 1 + 4 + 16; i++) tw16(M + 6 + 2u * (uint32_t)i, 0xF800);      /* 1x1, 2x2, 4x4 */
    for (int i = 0; i < 64; i++) tw16(M + 0x30 + 2u * (uint32_t)i, 0xFFFF);           /* 8x8 at 0x18 texels */
    pvr_ta_reset();
    tex_quad(TSP(1, 0, 0, 0, 0, 0, 0), 1u << 31 | 1u << 27 | (M >> 3), 0xFFFFFFFFu);
    render();
    CHECK(at(30, 30) == RGBA(255, 255, 255, 255), "mip level 0 when magnified (got %08X)", at(30, 30));
    pvr_ta_reset();
    unit(pcw(PT_POLY, 0, 0, 1, 0, 1, 0), ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 1u << 31 | 1u << 27 | (M >> 3), 0, 0, 0, 0);
    vtx_tex(0, 0, 1, 0, 0, 0xFFFFFFFFu, 0);
    vtx_tex(2, 0, 1, 1, 0, 0xFFFFFFFFu, 0);
    vtx_tex(0, 2, 1, 0, 1, 0xFFFFFFFFu, 0);
    vtx_tex(2, 2, 1, 1, 1, 0xFFFFFFFFu, 1);
    eol();
    feed();
    render();
    CHECK(at(0, 0) == RGBA(255, 0, 0, 255), "small mip level when minified (got %08X)", at(0, 0));
    uint64_t dec; uint32_t ent; size_t bytes;
    pvr_texcache_stats(&dec, &ent, &bytes);
    render();
    uint64_t dec2;
    pvr_texcache_stats(&dec2, &ent, &bytes);
    CHECK(dec2 == dec, "unchanged texture is not decoded again");
    tw16(M + 6, 0x001F);   /* content change -> new key */
    render();
    pvr_texcache_stats(&dec2, &ent, &bytes);
    CHECK(dec2 == dec + 1, "changed texture is decoded again");
}

static void test_framebuffer(void) {
    setup_frame(0xFF000000u);
    pvr_ta_reset();
    quad_packed(0, ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 32, 64, 1, 0xFFFF8000u);
    eol();
    feed();
    /* ARGB8888 framebuffer at 0x200000, then scan it out */
    REG(0x005F8048u) = 6;                       /* FB_W_CTRL */
    REG(0x005F8060u) = 0x200000;                /* FB_W_SOF1 */
    REG(0x005F804Cu) = 64 * 4 / 8;              /* FB_W_LINESTRIDE */
    REG(0x005F8068u) = 63u << 16;
    REG(0x005F806Cu) = 63u << 16;
    pvr_render_stats st;
    pvr_render(pvr_ta_list(), regs, sh4rt_vram(), NULL, &st);
    CHECK(st.width == 64 && st.height == 64 && st.triangles == 4, "render stats");
    REG(0x005F8044u) = 1u | 3u << 2 | 1u << 23;   /* FB_R_CTRL: on, 0888 */
    REG(0x005F8050u) = 0x200000;
    REG(0x005F805Cu) = 63u | 63u << 10 | 1u << 20;
    uint32_t *scan = NULL;
    int w = 0, h = 0;
    CHECK(pvr_scanout(regs, sh4rt_vram(), 0, &scan, &w, &h) && w == 64 && h == 64, "scan-out 64x64 (%dx%d)", w, h);
    if (scan && w == 64) {
        CHECK(scan[10 * 64 + 5] == 0xFFFF8000u && scan[10 * 64 + 40] == 0xFF000000u, "scan-out pixels (got %08X %08X)",
              scan[10 * 64 + 5], scan[10 * 64 + 40]);
        pvr_write_bmp("test_ta_frame.bmp", scan, w, h);
    }
    /* RGB565 framebuffer + 565 scan-out */
    REG(0x005F8048u) = 1;
    REG(0x005F804Cu) = 64 * 2 / 8;
    REG(0x005F8060u) = 0x280000;
    pvr_ta_reset();
    quad_packed(0, ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 32, 64, 1, 0xFF00FF00u);
    eol();
    feed();
    pvr_render(pvr_ta_list(), regs, sh4rt_vram(), NULL, &st);
    REG(0x005F8044u) = 1u | 1u << 2 | 1u << 23;
    REG(0x005F8050u) = 0x280000;
    REG(0x005F805Cu) = 31u | 63u << 10 | 1u << 20;
    CHECK(pvr_scanout(regs, sh4rt_vram(), 0, &scan, &w, &h) && w == 64 && scan[64 + 3] == 0xFF00FC00u,
          "565 scan-out (got %08X)", scan ? scan[64 + 3] : 0);
    /* render to texture: 565, 64-bit path, linear rows */
    REG(0x005F8060u) = 0x01000000u | 0x300000u;
    pvr_ta_reset();
    quad_packed(0, ISP(7, 0), TSP(1, 0, 0, 0, 0, 0, 0), 0, 0, 64, 64, 1, 0xFFFF0000u);
    eol();
    feed();
    pvr_render(pvr_ta_list(), regs, sh4rt_vram(), NULL, &st);
    uint16_t t;
    memcpy(&t, sh4rt_vram() + 0x300000 + 2 * (5 * 64 + 7), 2);
    CHECK(t == 0xF800, "render to texture writes 565 through the 64-bit path (got %04X)", t);
    free(scan);
}

/* pvr_write_framebuffer's 16-bit display modes (its vectorised row
 * conversion) against the per-pixel rule written out here: pack modes 0-3,
 * dither on and off, Illbleed (never dithered) and D2, odd clip windows and
 * strides (rows starting at either half of a 32-bit word, partial last
 * words), random pixels; the bytes around the window must stay as they were */
static uint32_t fbw_dq(uint32_t v, unsigned bits, uint32_t m, int dith) {
    if (dith) v += (m << (8 - bits)) >> 4;
    return (v > 255 ? 255 : v) >> (8 - bits);
}
static uint32_t fbw_rnd(uint32_t *s) {
    *s = *s * 1103515245u + 12345u;
    return *s >> 8;
}
static void test_fb_write16(void) {
    static const uint8_t M[4][4] = {{5, 13, 7, 15}, {9, 1, 11, 3}, {6, 14, 4, 12}, {10, 2, 8, 0}};
    const uint32_t W = 100, H = 9;
    uint32_t *px = (uint32_t *)malloc(W * H * 4);
    uint8_t *ref = (uint8_t *)malloc(0x800000);
    if (!px || !ref) { CHECK(0, "memory"); free(px); free(ref); return; }
    const sh4rt_game_id saved = g_sh4rt_game;
    uint32_t seed = 12345u, bad = 0, cases = 0;
#define FBW_RND() fbw_rnd(&seed)
    for (int game = 0; game < 2; game++)
        for (uint32_t mode = 0; mode < 4; mode++)
            for (int d = 0; d < 2; d++)
                for (int rep = 0; rep < 6; rep++) {
                    g_sh4rt_game = game ? SH4RT_GAME_ILLBLEED : SH4RT_GAME_D2;
                    for (uint32_t i = 0; i < W * H; i++) { const uint32_t lo = FBW_RND(); px[i] = lo ^ FBW_RND() << 16; }
                    uint8_t *vram = sh4rt_vram();
                    for (uint32_t i = 0; i < 0x800000; i += 0x10000) memset(vram + i, (int)(FBW_RND() & 255), 0x10000);
                    for (uint32_t i = 0x100000; i < 0x140000; i++) vram[i] = (uint8_t)FBW_RND();
                    /* the 32-bit path's banks: rows in bank 0, in bank 1 (0x400000 on),
                     * and rows across the 4 MiB boundary (pvr_write_framebuffer's
                     * four-word stores take only rows inside one bank) */
                    static const uint32_t region[3] = {0x100000u, 0x500000u, 0x3FFC00u};
                    const uint32_t r0 = region[rep % 3];
                    for (uint32_t i = 0; i < 0x4000; i++) vram[pvr_vram32_off(r0 + i)] = (uint8_t)FBW_RND();
                    const uint32_t base = r0 + 2u * (FBW_RND() % 64u), stride = 8u * (25u + FBW_RND() % 8u);
                    const uint32_t xmin = FBW_RND() % 20u, xmax = W - 1 - FBW_RND() % 20u;
                    const uint32_t ymin = FBW_RND() % 3u, ymax = H - 1 - FBW_RND() % 3u;
                    const uint32_t kb = FBW_RND() & 0x8000u, ctrl = mode | (d ? 8u : 0u) | kb | (FBW_RND() & 0xFF0000u);
                    REG(0x005F8048u) = ctrl;
                    REG(0x005F8060u) = base;
                    REG(0x005F804Cu) = stride / 8;
                    REG(0x005F8068u) = xmin | xmax << 16;
                    REG(0x005F806Cu) = ymin | ymax << 16;
                    memcpy(ref, vram, 0x800000);
                    const int dith = d && !game;
                    for (uint32_t y = ymin; y <= ymax; y++)
                        for (uint32_t x = xmin; x <= xmax; x++) {
                            const uint32_t c = px[y * W + x], m = M[y & 3][x & 3];
                            const uint32_t r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255, a = c >> 24;
                            uint32_t v;
                            if (mode == 0) v = ((ctrl >> 8) & 0x80) << 8 | fbw_dq(r, 5, m, dith) << 10 | fbw_dq(g, 5, m, dith) << 5 | fbw_dq(b, 5, m, dith);
                            else if (mode == 1) v = fbw_dq(r, 5, m, dith) << 11 | fbw_dq(g, 6, m, dith) << 5 | fbw_dq(b, 5, m, dith);
                            else if (mode == 2) v = fbw_dq(a, 4, m, dith) << 12 | fbw_dq(r, 4, m, dith) << 8 | fbw_dq(g, 4, m, dith) << 4 | fbw_dq(b, 4, m, dith);
                            else v = (a >= ((ctrl >> 16) & 255) ? 0x8000u : 0) | fbw_dq(r, 5, m, dith) << 10 | fbw_dq(g, 5, m, dith) << 5 | fbw_dq(b, 5, m, dith);
                            const uint32_t at = base + y * stride + 2 * x;
                            ref[pvr_vram32_off(at)] = (uint8_t)v;
                            ref[pvr_vram32_off(at + 1)] = (uint8_t)(v >> 8);
                        }
                    pvr_write_framebuffer(regs, vram, px, W, H);
                    cases++;
                    if (memcmp(ref, vram, 0x800000)) {
                        if (!bad++)
                            for (uint32_t i = 0; i < 0x800000; i++)
                                if (ref[i] != vram[i]) {
                                    printf("  game %d mode %u dither %d: VRAM byte %06X %02X, want %02X\n", game, mode, d, i, vram[i], ref[i]);
                                    break;
                                }
                    }
                }
#undef FBW_RND
    g_sh4rt_game = saved;
    CHECK(!bad, "16-bit framebuffer writes as the per-pixel rule (%u of %u cases differ)", bad, cases);
    free(px);
    free(ref);
}

/* the line pitch is FB_W_LINESTRIDE even when the list's tiles are wider than
 * the target: D2's damage effect captures the screen into a 128 x 128 texture
 * with a 640 x 480 list, clip 0..127 and stride 256 bytes (render 2471 of its
 * hit); a pitch of max(stride, width * 2) put each row 5 texture rows apart
 * (horizontal bands ~19 lines apart on screen) and wrote 128 KiB past it */
static void test_fb_stride_narrower(void) {
    const uint32_t W = 640, H = 480, base = 0x200000u;
    uint32_t *px = (uint32_t *)malloc(W * H * 4);
    uint8_t *ref = (uint8_t *)malloc(0x800000);
    if (!px || !ref) { CHECK(0, "memory"); free(px); free(ref); return; }
    const sh4rt_game_id saved = g_sh4rt_game;
    g_sh4rt_game = SH4RT_GAME_D2;
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) px[y * W + x] = 0xFF000000u | (y & 255) << 16 | (x & 255);   /* R = column, B = row (ABGR) */
    uint8_t *vram = sh4rt_vram();
    for (uint32_t i = 0; i < 0x800000; i++) vram[i] = (uint8_t)(i * 7u);
    memcpy(ref, vram, 0x800000);
    REG(0x005F8048u) = 1;                      /* 565, no dither */
    REG(0x005F8060u) = 0x01000000u | base;     /* texture target */
    REG(0x005F804Cu) = 256 / 8;
    REG(0x005F8068u) = 127u << 16;
    REG(0x005F806Cu) = 127u << 16;
    for (uint32_t y = 0; y < 128; y++)
        for (uint32_t x = 0; x < 128; x++) {
            const uint32_t r = x & 255, b = y & 255;
            uint32_t r5 = r >> 3, b5 = b >> 3;   /* texture targets round (pvr_write_framebuffer QB) */
            if (r5 != 31) r5 += (r >> 2) & 1;
            if (b5 != 31) b5 += (b >> 2) & 1;
            const uint16_t v = (uint16_t)(r5 << 11 | b5);
            memcpy(ref + base + y * 256 + 2 * x, &v, 2);
        }
    pvr_write_framebuffer(regs, vram, px, W, H);
    uint32_t first = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < 0x800000 && first == 0xFFFFFFFFu; i++)
        if (ref[i] != vram[i]) first = i;
    if (first != 0xFFFFFFFFu) printf("  byte %06X: %02X, want %02X\n", first, vram[first], ref[first]);
    CHECK(first == 0xFFFFFFFFu, "render to texture with a stride narrower than the list: rows 256 bytes apart, "
                                "nothing written past the texture (first wrong byte %06X)", first);
    g_sh4rt_game = saved;
    memset(regs, 0, sizeof regs);   /* the next tests start from clear registers */
    free(px);
    free(ref);
}

/* a clip that starts at or past the picture's right edge (FB_X_CLIP 640..700
 * with a 640-wide list): nothing is written.  xmax was clamped to 639 below
 * xmin, and the display fast path's word count wrapped: it wrote before its
 * row buffer (code review S-9) */
static void test_fb_empty_clip(void) {
    const uint32_t W = 640, H = 480, base = 0x100000u;
    uint32_t *px = (uint32_t *)malloc(W * H * 4);
    uint8_t *ref = (uint8_t *)malloc(0x800000);
    if (!px || !ref) { CHECK(0, "memory"); free(px); free(ref); return; }
    for (uint32_t i = 0; i < W * H; i++) px[i] = 0xFF00FF00u;
    uint8_t *vram = sh4rt_vram();
    for (uint32_t i = 0; i < 0x800000; i++) vram[i] = (uint8_t)(i * 13u);
    memcpy(ref, vram, 0x800000);
    REG(0x005F8048u) = 1;                      /* 565 */
    REG(0x005F8060u) = base;                   /* the display target */
    REG(0x005F804Cu) = 1280 / 8;
    REG(0x005F8068u) = 700u << 16 | 640u;      /* x 640..700 */
    REG(0x005F806Cu) = 479u << 16;
    pvr_write_framebuffer(regs, vram, px, W, H);
    CHECK(memcmp(ref, vram, 0x800000) == 0, "a clip right of the picture writes nothing");
    memset(regs, 0, sizeof regs);
    free(px);
    free(ref);
}

/* widescreen 2D/3D classification (pvr.h "Widescreen") and screen-space
 * frames (pvr_set_screen_frame: Illbleed's map, whose exact-flat pieces at
 * 1/w 0.2222 and 0.223..0.234 must not be split into 2D and stretched 3D,
 * while a world render under the same game state keeps its 3D) */
static int screen2d_of(float x) {   /* the draw with a vertex at x: its screen2d, -1 none */
    for (uint32_t i = 0; i < RL.ndraws; i++)
        for (uint32_t k = 0; k < RL.draws[i].count; k++)
            if (RL.verts[RL.draws[i].first + k].x == x) return RL.draws[i].st.screen2d;
    return -1;
}
static void map_like_scene(void) {
    pvr_ta_reset();
    uint32_t tsp = TSP(4, 5, 1, 0, 0, 0, 0);
    quad_packed(2, ISP(7, 0), tsp, 4, 4, 20, 20, 1.f / 4.5f, 0xFF580C00u);   /* exact flat, on the priority grid */
    unit(pcw(PT_POLY, 2, 0, 0, 0, 1, 0), ISP(7, 0), tsp, 0, 0, 0, 0, 0);      /* flat, off the priority grid */
    vtx_packed(24, 4, 0.2235f, 0xFFB21900u, 0);
    vtx_packed(40, 4, 0.2235f, 0xFFB21900u, 0);
    vtx_packed(24, 20, 0.2235f, 0xFF9C1600u, 0);
    vtx_packed(40, 20, 0.2235f, 0xFF9C1600u, 1);
    quad_packed(2, ISP(7, 0), tsp, 0, 40, 640, 48, 0.5f, 0x80000000u);      /* full-width flat colour */
    eol();
    feed();
}
static void world_like_scene(void) {
    pvr_ta_reset();
    uint32_t tsp = TSP(4, 5, 1, 0, 0, 0, 0);
    quad_packed(2, ISP(7, 0), tsp, 2, 2, 6, 6, 1.f / 1.106f, 0xFF00FF00u);   /* HUD: flat, priority 1.106 */
    unit(pcw(PT_POLY, 0, 0, 0, 0, 1, 0), ISP(7, 0), tsp, 0, 0, 0, 0, 0);      /* a floor in perspective */
    vtx_packed(10, 30, 0.0050f, 0xFF404040u, 0);
    vtx_packed(54, 30, 0.0050f, 0xFF404040u, 0);
    vtx_packed(10, 60, 0.0200f, 0xFF606060u, 0);
    vtx_packed(54, 60, 0.0200f, 0xFF606060u, 1);
    quad_packed(2, ISP(7, 0), tsp, 30, 4, 40, 12, 0.2235f, 0xFFB21900u);     /* flat, off the priority grid */
    eol();
    feed();
}
static void test_widescreen_classes(void) {
    setup_frame(0xFF000000u);
    pvr_set_wide_factor(16.f / 9.f / (4.f / 3.f));
    pvr_set_screen_frame(0);
    map_like_scene();
    render();
    CHECK(screen2d_of(4) == 1 && screen2d_of(24) == 0 && screen2d_of(0) == 0,
          "16:9: flat 1/w 1/4.5 is 2D, flat off-grid 1/w is 3D, full-width flat colour extended (got %d %d %d)",
          screen2d_of(4), screen2d_of(24), screen2d_of(0));
    pvr_set_screen_frame(1);
    map_like_scene();
    render();
    CHECK(screen2d_of(4) == 1 && screen2d_of(24) == 1 && screen2d_of(0) == 0,
          "16:9 screen-space frame: every strip 2D, full-width flat colour still extended (got %d %d %d)",
          screen2d_of(4), screen2d_of(24), screen2d_of(0));
    /* the map's opening: the state already says "map" while the world is
     * still drawn (fading out, ~20 renders; v0.7.19 play-test "it squishes
     * the image").  That render has perspective, so it keeps its 3D, and the
     * off-grid flat strip in it is 3D as without the flag. */
    world_like_scene();
    render();
    CHECK(screen2d_of(10) == 0 && screen2d_of(2) == 1 && screen2d_of(30) == 0,
          "16:9 screen-space flag over a world render: perspective stays 3D, HUD 2D, off-grid flat 3D (got %d %d %d)",
          screen2d_of(10), screen2d_of(2), screen2d_of(30));
    pvr_set_screen_frame(0);
    world_like_scene();
    render();
    CHECK(screen2d_of(10) == 0 && screen2d_of(2) == 1 && screen2d_of(30) == 0,
          "16:9 world render without the flag: the same (got %d %d %d)", screen2d_of(10), screen2d_of(2),
          screen2d_of(30));
    pvr_set_screen_frame(1);
    pvr_set_wide_factor(1.f);
    map_like_scene();
    render();
    CHECK(screen2d_of(4) == 1 && screen2d_of(24) == 0, "4:3: the screen-space flag changes nothing (got %d %d)",
          screen2d_of(4), screen2d_of(24));
    pvr_set_screen_frame(0);
}

/* D2's screen fans (pvr_rlist.c screen_fan; the final boss's darkening,
 * report 223217): an untextured 2D triangle from the frame's exact centre
 * to beyond its edge is stretched with the world (3D); one from the centre
 * that stays inside the frame, and the same fan in Illbleed, stay 2D */
static void fan_scene(void) {
    pvr_ta_reset();
    uint32_t tsp = TSP(4, 5, 1, 0, 0, 0, 0);
    const float z = 1.f / 4.5f;   /* on the priority grid: 2D by the test */
    unit(pcw(PT_POLY, 2, 0, 0, 0, 1, 0), ISP(7, 0), tsp, 0, 0, 0, 0, 0);   /* the fan's piece: centre to past the edges (the test frame is 64 x 64) */
    vtx_packed(32, 32, z, 0x00000000u, 0);
    vtx_packed(-7.5f, -0.25f, z, 0xFF000000u, 0);
    vtx_packed(70.75f, -0.25f, z, 0xFF000000u, 1);
    unit(pcw(PT_POLY, 2, 0, 0, 0, 1, 0), ISP(7, 0), tsp, 0, 0, 0, 0, 0);   /* from the centre, inside the frame */
    vtx_packed(32, 32, z, 0x00000000u, 0);
    vtx_packed(35.5f, 40, z, 0xFF000000u, 0);
    vtx_packed(28.5f, 40, z, 0xFF000000u, 1);
    eol();
    feed();
}
static void test_widescreen_fans(void) {
    const sh4rt_game_id game = g_sh4rt_game;
    setup_frame(0xFF000000u);
    pvr_set_wide_factor(16.f / 9.f / (4.f / 3.f));
    pvr_set_screen_frame(0);
    g_sh4rt_game = SH4RT_GAME_D2;
    fan_scene();
    render();
    CHECK(screen2d_of(-7.5f) == 0 && screen2d_of(35.5f) == 1,
          "16:9 D2: a 2D fan from the centre past the edge is stretched, one inside stays 2D (got %d %d)",
          screen2d_of(-7.5f), screen2d_of(35.5f));
    g_sh4rt_game = SH4RT_GAME_ILLBLEED;
    fan_scene();
    render();
    CHECK(screen2d_of(-7.5f) == 1 && screen2d_of(35.5f) == 1, "16:9 Illbleed: both stay 2D (got %d %d)",
          screen2d_of(-7.5f), screen2d_of(35.5f));
    g_sh4rt_game = game;
    pvr_set_wide_factor(1.f);
}

/* pillarbox (pvr_set_pillar, D2's rifle scope): with wide > 1 two black
 * quads after everything else, 3D (stretched by wide), covering x outside
 * [cx - cx / wide, cx + cx / wide]; nothing at 4:3 or with the flag off */
static int pillar_draws(float *lo, float *hi) {   /* black translucent ONE/ZERO "always" draws at the end */
    int n = 0;
    *lo = 1e30f; *hi = -1e30f;
    for (uint32_t i = RL.ndraws; i-- > 0;) {
        const pvr_draw *d = &RL.draws[i];
        if (d->st.list != 2 || d->st.depth_mode != 7 || d->st.src_factor != 1 || d->st.dst_factor != 0 || d->st.screen2d ||
            d->st.textured || RL.verts[d->first].base != 0xFF000000u)
            break;
        for (uint32_t k = 0; k < d->count; k++) {
            float x = RL.verts[d->first + k].x;
            if (x > 0.f && x < 64.f) { if (x < *lo) *lo = x; if (x > *hi) *hi = x; }
        }
        n++;
    }
    return n;
}
static void test_pillar(void) {
    setup_frame(0xFF000000u);
    const float wide = 16.f / 9.f / (4.f / 3.f);
    pvr_set_wide_factor(wide);
    float lo, hi;
    world_like_scene();
    render();
    uint32_t base = RL.ndraws;
    CHECK(pillar_draws(&lo, &hi) == 0, "16:9 without the flag: no pillarbox draws");
    pvr_set_pillar(1);
    world_like_scene();
    render();
    int n = pillar_draws(&lo, &hi);
    const float in = 32.f / wide;
    CHECK(n >= 1 && RL.ndraws > base && fabsf(lo - (32.f - in)) < 1e-3f && fabsf(hi - (32.f + in)) < 1e-3f,
          "16:9 with the flag: black quads outside the 4:3 centre, drawn last (draws %d, inner edges %.3f %.3f, want %.3f %.3f)",
          n, lo, hi, 32.f - in, 32.f + in);
    pvr_set_wide_factor(1.f);
    world_like_scene();
    render();
    CHECK(pillar_draws(&lo, &hi) == 0 && RL.ndraws == base, "4:3 with the flag: nothing added (draws %u, want %u)",
          RL.ndraws, base);
    pvr_set_pillar(0);
}
/* code review D2-3 #2: which 3D draws of a render to texture's picture map
 * onto the capture's whole wide width.  The render wrote its whole frame (D2's
 * truck, 640x480): any.  A part from the corner (the final boss afterimage,
 * [0,512)x[0,480) of 640x480): only a draw that covers the frame; a quad in
 * the 3D world (a monitor) keeps the native picture's columns.  4:3, a 2D
 * draw, or no corner: never. */
static void test_rtt_wide_draw(void) {
    pvr_vertex v[8];
    memset(v, 0, sizeof v);
    const float full[4][2] = {{0, 0}, {640, 0}, {0, 480}, {640, 480}}, mon[4][2] = {{200, 100}, {456, 100}, {200, 356}, {456, 356}};
    for (int i = 0; i < 4; i++) {
        v[i].x = full[i][0]; v[i].y = full[i][1];
        v[4 + i].x = mon[i][0]; v[4 + i].y = mon[i][1];
    }
    pvr_rlist rl;
    memset(&rl, 0, sizeof rl);
    rl.frame.width = 640;
    rl.frame.height = 480;
    rl.verts = v;
    rl.nverts = 8;
    pvr_draw dfull, dmon;
    memset(&dfull, 0, sizeof dfull);
    memset(&dmon, 0, sizeof dmon);
    dfull.first = 0; dfull.count = 4;
    dmon.first = 4; dmon.count = 4;
    pvr_rtt_ref frame, corner, none;
    memset(&frame, 0, sizeof frame);
    frame.wide3d = PVR_RTT_WIDE_FRAME | PVR_RTT_WIDE_CORNER;
    corner = frame;
    corner.wide3d = PVR_RTT_WIDE_CORNER;
    none = frame;
    none.wide3d = 0;
    CHECK(pvr_rtt_wide_draw(&rl, &dfull, &frame, 1) && pvr_rtt_wide_draw(&rl, &dmon, &frame, 1),
          "rtt wide: whole frame written: every 3D draw (0.5.8)");
    CHECK(pvr_rtt_wide_draw(&rl, &dfull, &corner, 1), "rtt wide: a part from the corner, a full-frame draw: whole width");
    CHECK(!pvr_rtt_wide_draw(&rl, &dmon, &corner, 1), "rtt wide: a part from the corner, a monitor quad: native columns");
    CHECK(!pvr_rtt_wide_draw(&rl, &dfull, &none, 1) && !pvr_rtt_wide_draw(&rl, &dfull, &frame, 0),
          "rtt wide: not from the corner, or 4:3: never");
    dfull.st.screen2d = 1;
    CHECK(!pvr_rtt_wide_draw(&rl, &dfull, &frame, 1), "rtt wide: a 2D draw: never");
}
static void test_yuv(void) {
    /* one 16x16 macroblock: Y = 100, U = 110, V = 120 */
    sh4rt_reg_set(0x005F8148u, 0x400000);
    sh4rt_reg_set(0x005F814Cu, 0);
    pvr_yuv_init();
    uint8_t blk[384];
    memset(blk, 110, 64);
    memset(blk + 64, 120, 64);
    memset(blk + 128, 100, 256);
    holly_clear(C, 0, 6);
    pvr_yuv_input(C, blk, sizeof blk);
    uint8_t *v = sh4rt_vram() + 0x400000;
    CHECK(v[0] == 110 && v[1] == 100 && v[2] == 120 && v[3] == 100 && v[32 * 15 + 31] == 100,
          "YUV422 texels (U Y V Y)");
    CHECK(holly_status(0) & (1u << 6), "YUV done raises bit 6");
}

#ifdef _WIN32
#include <direct.h>
#define MKDIR(d) _mkdir(d)
#else
#include <sys/stat.h>
#define MKDIR(d) mkdir(d, 0777)
#endif

int main(int argc, char **argv) {
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--rlist-dir")) { g_rlist_dir = argv[++i]; MKDIR(g_rlist_dir); }
    C = (sh4_ctx *)calloc(1, sizeof *C);
    if (!C || sh4_mem_init(C) != 0) return 1;
    pvr_soft_set_threads(4);
    test_decoder();
    test_background_depth();
    test_translucent();
    test_punch_clip();
    test_modvol();
    test_mv_nearclip();
    test_textures();
    test_framebuffer();
    test_fb_write16();
    test_fb_stride_narrower();
    test_fb_empty_clip();
    test_widescreen_classes();
    test_widescreen_fans();
    test_pillar();
    test_rtt_wide_draw();
    test_yuv();
    printf("test_ta: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
