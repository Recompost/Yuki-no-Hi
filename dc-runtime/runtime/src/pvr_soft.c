/* Software backend for the PowerVR2 render list: the reference renderer.
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled), legacy/pvr/pvr_render.cpp (class Raster: shading, fog table
 * lookup, blending, depth compare, sampling, LOD); see THIRD_PARTY_NOTICES.md.
 * Changes: C11; samples the render list's decoded textures; a top-left fill
 * rule with exactly antisymmetric edge functions (pixel centres on an edge
 * shared by two triangles are drawn once, so translucent strips do not
 * double-blend along their diagonals); the user tile clip; bump-map shading;
 * row chunks spread over worker threads; optional N x internal resolution;
 * widescreen (frame.wide: 3D stretched about the centre, 2D at native size,
 * pvr.h); per-pixel translucency sorting (frame.autosort), the reference for
 * the Vulkan backend's per-pixel lists: every translucent fragment that
 * passes a forced >= depth test against the opaque depth is kept with its
 * shaded colour, then each pixel's fragments are blended farthest first
 * (increasing 1/w; ties in submission order), each with its own blend
 * factors, the colour stored as 8 bits after every blend as in list order.
 *
 * Modifier volumes (pvr.h "Modifier volumes"), the reference for the Vulkan
 * backend: when the opaque and punch-through draws of a row chunk are done,
 * each opaque volume (list 1, in order) toggles a per-pixel parity where one
 * of its non-culled triangles (same coverage rule, 3D mapping) has 1/w
 * strictly greater than the stored depth, then folds the parity into the
 * pixel's inside flag over its bounding box (inside-last: inside |= parity;
 * outside-last: inside &= !parity).  Pixels whose visible opaque fragment
 * was affected (PCW bit 7) and that end inside take that fragment's inside
 * colour: cheap shadow = the stored 8-bit R, G, B times FPU_SHAD_SCALE / 256
 * (truncated, alpha kept); two parameters = the fragment shaded with its
 * second set.  Translucent volumes (list 3) are rasterised into per-pixel
 * lists of (1/w, volume); an affected translucent fragment counts, per
 * volume, the faces in front of its own 1/w, and inside is scaled (cheap
 * shadow, before blending) or shaded and blended with the second set.
 * Semantics as in BlueStingerRecomp (MIT; soft_raster / volumes.comp, cheap
 * shadow only) and the KallistiOS documentation; see THIRD_PARTY_NOTICES.md.
 *
 * Pixel model: pixel (x, y) is sampled at (x + 0.5, y + 0.5).  Colours are
 * floats in 0..1 and stored as 8-bit RGBA after every write (as the tile
 * buffer would).  Depth is 1/w (larger = nearer), cleared to 0.
 */
#include "pvr.h"
#include "host.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
/* Every thread renders under MXCSR 0x1F80: round to nearest, no flush to
 * zero or denormals-are-zero, exceptions masked (a new thread's mode).  The
 * game thread's own mode mirrors the guest's FPSCR (helpers.c), so it is
 * saved, set and restored around the render: rows no longer depend on which
 * thread drew them (review 7 C-1), and the restore is explicit, so
 * sh4rt_fp_check sees no clobber. */
#define SOFT_MXCSR 0x1F80u
#define SOFT_FP_ENTER(saved) unsigned int saved = _mm_getcsr(); _mm_setcsr(SOFT_MXCSR)
#define SOFT_FP_LEAVE(saved) _mm_setcsr(saved)
#elif defined(__aarch64__) || defined(_M_ARM64)
/* The same on AArch64: FPCR RMode 00 (to nearest) and FZ off, a new
 * thread's mode; the game thread's mirrors the guest's FPSCR (helpers.c). */
#define SOFT_FPCR_MODE (7ull << 22)   /* RMode (22-23), FZ (24) */
#define SOFT_FP_ENTER(saved)                                    \
    unsigned long long saved;                                   \
    __asm__ volatile("mrs %0, fpcr" : "=r"(saved));             \
    __asm__ volatile("msr fpcr, %0" : : "r"(saved & ~SOFT_FPCR_MODE))
#define SOFT_FP_LEAVE(saved) __asm__ volatile("msr fpcr, %0" : : "r"(saved))
#else
#define SOFT_FP_ENTER(saved) (void)0
#define SOFT_FP_LEAVE(saved) (void)0
#endif

typedef struct { float r, g, b, a; } col4;

/* i / 255.f for i = 0..255, each the float nearest to i / 255 (what the
 * divide gives, rounding to nearest: the render runs under MXCSR 0x1F80): an
 * unpack is four loads, not four divides (review 7 P-2) */
static const float k255[256] = {
    0.f, 0x1.010102p-8f, 0x1.010102p-7f, 0x1.818182p-7f, 0x1.010102p-6f, 0x1.414142p-6f,
    0x1.818182p-6f, 0x1.c1c1c2p-6f, 0x1.010102p-5f, 0x1.212122p-5f, 0x1.414142p-5f, 0x1.616162p-5f,
    0x1.818182p-5f, 0x1.a1a1a2p-5f, 0x1.c1c1c2p-5f, 0x1.e1e1e2p-5f, 0x1.010102p-4f, 0x1.111112p-4f,
    0x1.212122p-4f, 0x1.313132p-4f, 0x1.414142p-4f, 0x1.515152p-4f, 0x1.616162p-4f, 0x1.717172p-4f,
    0x1.818182p-4f, 0x1.919192p-4f, 0x1.a1a1a2p-4f, 0x1.b1b1b2p-4f, 0x1.c1c1c2p-4f, 0x1.d1d1d2p-4f,
    0x1.e1e1e2p-4f, 0x1.f1f1f2p-4f, 0x1.010102p-3f, 0x1.09090ap-3f, 0x1.111112p-3f, 0x1.19191ap-3f,
    0x1.212122p-3f, 0x1.29292ap-3f, 0x1.313132p-3f, 0x1.39393ap-3f, 0x1.414142p-3f, 0x1.49494ap-3f,
    0x1.515152p-3f, 0x1.59595ap-3f, 0x1.616162p-3f, 0x1.69696ap-3f, 0x1.717172p-3f, 0x1.79797ap-3f,
    0x1.818182p-3f, 0x1.89898ap-3f, 0x1.919192p-3f, 0x1.99999ap-3f, 0x1.a1a1a2p-3f, 0x1.a9a9aap-3f,
    0x1.b1b1b2p-3f, 0x1.b9b9bap-3f, 0x1.c1c1c2p-3f, 0x1.c9c9cap-3f, 0x1.d1d1d2p-3f, 0x1.d9d9dap-3f,
    0x1.e1e1e2p-3f, 0x1.e9e9eap-3f, 0x1.f1f1f2p-3f, 0x1.f9f9fap-3f, 0x1.010102p-2f, 0x1.050506p-2f,
    0x1.09090ap-2f, 0x1.0d0d0ep-2f, 0x1.111112p-2f, 0x1.151516p-2f, 0x1.19191ap-2f, 0x1.1d1d1ep-2f,
    0x1.212122p-2f, 0x1.252526p-2f, 0x1.29292ap-2f, 0x1.2d2d2ep-2f, 0x1.313132p-2f, 0x1.353536p-2f,
    0x1.39393ap-2f, 0x1.3d3d3ep-2f, 0x1.414142p-2f, 0x1.454546p-2f, 0x1.49494ap-2f, 0x1.4d4d4ep-2f,
    0x1.515152p-2f, 0x1.555556p-2f, 0x1.59595ap-2f, 0x1.5d5d5ep-2f, 0x1.616162p-2f, 0x1.656566p-2f,
    0x1.69696ap-2f, 0x1.6d6d6ep-2f, 0x1.717172p-2f, 0x1.757576p-2f, 0x1.79797ap-2f, 0x1.7d7d7ep-2f,
    0x1.818182p-2f, 0x1.858586p-2f, 0x1.89898ap-2f, 0x1.8d8d8ep-2f, 0x1.919192p-2f, 0x1.959596p-2f,
    0x1.99999ap-2f, 0x1.9d9d9ep-2f, 0x1.a1a1a2p-2f, 0x1.a5a5a6p-2f, 0x1.a9a9aap-2f, 0x1.adadaep-2f,
    0x1.b1b1b2p-2f, 0x1.b5b5b6p-2f, 0x1.b9b9bap-2f, 0x1.bdbdbep-2f, 0x1.c1c1c2p-2f, 0x1.c5c5c6p-2f,
    0x1.c9c9cap-2f, 0x1.cdcdcep-2f, 0x1.d1d1d2p-2f, 0x1.d5d5d6p-2f, 0x1.d9d9dap-2f, 0x1.dddddep-2f,
    0x1.e1e1e2p-2f, 0x1.e5e5e6p-2f, 0x1.e9e9eap-2f, 0x1.ededeep-2f, 0x1.f1f1f2p-2f, 0x1.f5f5f6p-2f,
    0x1.f9f9fap-2f, 0x1.fdfdfep-2f, 0x1.010102p-1f, 0x1.030304p-1f, 0x1.050506p-1f, 0x1.070708p-1f,
    0x1.09090ap-1f, 0x1.0b0b0cp-1f, 0x1.0d0d0ep-1f, 0x1.0f0f1p-1f, 0x1.111112p-1f, 0x1.131314p-1f,
    0x1.151516p-1f, 0x1.171718p-1f, 0x1.19191ap-1f, 0x1.1b1b1cp-1f, 0x1.1d1d1ep-1f, 0x1.1f1f2p-1f,
    0x1.212122p-1f, 0x1.232324p-1f, 0x1.252526p-1f, 0x1.272728p-1f, 0x1.29292ap-1f, 0x1.2b2b2cp-1f,
    0x1.2d2d2ep-1f, 0x1.2f2f3p-1f, 0x1.313132p-1f, 0x1.333334p-1f, 0x1.353536p-1f, 0x1.373738p-1f,
    0x1.39393ap-1f, 0x1.3b3b3cp-1f, 0x1.3d3d3ep-1f, 0x1.3f3f4p-1f, 0x1.414142p-1f, 0x1.434344p-1f,
    0x1.454546p-1f, 0x1.474748p-1f, 0x1.49494ap-1f, 0x1.4b4b4cp-1f, 0x1.4d4d4ep-1f, 0x1.4f4f5p-1f,
    0x1.515152p-1f, 0x1.535354p-1f, 0x1.555556p-1f, 0x1.575758p-1f, 0x1.59595ap-1f, 0x1.5b5b5cp-1f,
    0x1.5d5d5ep-1f, 0x1.5f5f6p-1f, 0x1.616162p-1f, 0x1.636364p-1f, 0x1.656566p-1f, 0x1.676768p-1f,
    0x1.69696ap-1f, 0x1.6b6b6cp-1f, 0x1.6d6d6ep-1f, 0x1.6f6f7p-1f, 0x1.717172p-1f, 0x1.737374p-1f,
    0x1.757576p-1f, 0x1.777778p-1f, 0x1.79797ap-1f, 0x1.7b7b7cp-1f, 0x1.7d7d7ep-1f, 0x1.7f7f8p-1f,
    0x1.818182p-1f, 0x1.838384p-1f, 0x1.858586p-1f, 0x1.878788p-1f, 0x1.89898ap-1f, 0x1.8b8b8cp-1f,
    0x1.8d8d8ep-1f, 0x1.8f8f9p-1f, 0x1.919192p-1f, 0x1.939394p-1f, 0x1.959596p-1f, 0x1.979798p-1f,
    0x1.99999ap-1f, 0x1.9b9b9cp-1f, 0x1.9d9d9ep-1f, 0x1.9f9fap-1f, 0x1.a1a1a2p-1f, 0x1.a3a3a4p-1f,
    0x1.a5a5a6p-1f, 0x1.a7a7a8p-1f, 0x1.a9a9aap-1f, 0x1.ababacp-1f, 0x1.adadaep-1f, 0x1.afafbp-1f,
    0x1.b1b1b2p-1f, 0x1.b3b3b4p-1f, 0x1.b5b5b6p-1f, 0x1.b7b7b8p-1f, 0x1.b9b9bap-1f, 0x1.bbbbbcp-1f,
    0x1.bdbdbep-1f, 0x1.bfbfcp-1f, 0x1.c1c1c2p-1f, 0x1.c3c3c4p-1f, 0x1.c5c5c6p-1f, 0x1.c7c7c8p-1f,
    0x1.c9c9cap-1f, 0x1.cbcbccp-1f, 0x1.cdcdcep-1f, 0x1.cfcfdp-1f, 0x1.d1d1d2p-1f, 0x1.d3d3d4p-1f,
    0x1.d5d5d6p-1f, 0x1.d7d7d8p-1f, 0x1.d9d9dap-1f, 0x1.dbdbdcp-1f, 0x1.dddddep-1f, 0x1.dfdfep-1f,
    0x1.e1e1e2p-1f, 0x1.e3e3e4p-1f, 0x1.e5e5e6p-1f, 0x1.e7e7e8p-1f, 0x1.e9e9eap-1f, 0x1.ebebecp-1f,
    0x1.ededeep-1f, 0x1.efeffp-1f, 0x1.f1f1f2p-1f, 0x1.f3f3f4p-1f, 0x1.f5f5f6p-1f, 0x1.f7f7f8p-1f,
    0x1.f9f9fap-1f, 0x1.fbfbfcp-1f, 0x1.fdfdfep-1f, 0x1p+0f,
};
static col4 unpack_argb(uint32_t c) {
    col4 o = {k255[(c >> 16) & 255], k255[(c >> 8) & 255], k255[c & 255], k255[c >> 24]};
    return o;
}
static col4 unpack_rgba(uint32_t c) {   /* R low byte */
    col4 o = {k255[c & 255], k255[(c >> 8) & 255], k255[(c >> 16) & 255], k255[c >> 24]};
    return o;
}
/* fminf / fmaxf, inline: a NaN operand gives the other one.  Of two equal
 * operands smin gives the second; no caller compares a -0 with a +0 where
 * the sign could reach the picture (bounds are taken to int, the rest is
 * compared with 1 or 1e-6). */
static inline float smin(float a, float b) { return a != a ? b : b != b ? a : a < b ? a : b; }
static inline float smax(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }

static float soft_clamp01(float v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : (v == v ? v : 0.f); }
static uint32_t q8(float v) { return (uint32_t)(soft_clamp01(v) * 255.f + 0.5f); }
static uint32_t pack_rgba(col4 c) { return q8(c.r) | q8(c.g) << 8 | q8(c.b) << 16 | q8(c.a) << 24; }
static col4 lerp4(col4 p, col4 q, float k) {
    col4 o = {p.r + (q.r - p.r) * k, p.g + (q.g - p.g) * k, p.b + (q.b - p.b) * k, p.a + (q.a - p.a) * k};
    return o;
}
static col4 towards(col4 c, col4 to, float k) {
    col4 o = {c.r + (to.r - c.r) * k, c.g + (to.g - c.g) * k, c.b + (to.b - c.b) * k, c.a};
    return o;
}

/* a translucent fragment kept for the per-pixel sort */
typedef struct {
    uint32_t pix;       /* index in the target */
    float z;
    uint32_t seq;       /* translucent triangle number (submission order) */
    uint32_t draw;
    col4 c;
    uint32_t alt;       /* blended with the draw's second parameter set (st2) */
} frag;
/* one thread's fragments, and its sort's index and counts; kept across renders */
typedef struct {
    frag *f;
    size_t n, cap;
    uint32_t *idx, *cnt;
    size_t idx_cap, cnt_cap;
} fragbuf;
/* At most FRAG_MAX fragments are kept at once (36 bytes each): a fuller
 * chunk is resolved and goes on, as is one whose buffer cannot grow (review
 * 7 C-3; never reached by the game at 1x).  A buffer larger than FRAG_KEEP is
 * freed after the render. */
#define FRAG_MAX ((size_t)1 << 22)
#define FRAG_KEEP ((size_t)1 << 20)

/* a modifier volume: triangles [first, end) of one list, closed by the last */
typedef struct {
    uint32_t first, end;
    uint8_t list, mode;              /* 1 / 3; 1 inclusion, 2 exclusion */
    int x0, y0, x1, y1;              /* target pixels the triangles can cover (inclusive) */
} mvol;

/* translucent modifier volume coverage of one pixel: triangle depth, volume */
typedef struct { float z; int32_t vol, next; } mventry;

typedef struct {
    const pvr_rlist *rl;
    uint32_t *color;    /* RGBA8, R low byte */
    float *depth;
    uint32_t w, h;
    float scale;
    float xa2d, xb2d;   /* target x = native x * xa + xb, for 2D draws */
    float xa3d, xb3d;   /* ... and for 3D draws (differs in widescreen) */
    float log2_scale;   /* log2f(scale), for the level of detail */
    uint32_t hw;        /* frame.hw: the console's pixel rules (pvr.h PVR_HW_*) */
    /* HALF_OFFSET (PVR_HW_HALF_OFFSET; else as with 7): coverage is sampled
     * at x + cpos in target pixels, texture coordinates tdelta further on
     * (both axes); bilinear texel centres at -bil_half texel */
    double cpos, tdelta;
    float bil_half;
    col4 fog_ram, fog_vtx;   /* the frame's fog colours, unpacked */
    int collect;        /* frame.autosort: translucent fragments go to fragbufs */
    /* modifier volumes (pvr.h): mv_op = opaque volumes act on affected
     * opaque / punch-through draws, mv_tr = translucent volumes on affected
     * translucent ones */
    int mv_op, mv_tr;
    mvol *vols;
    uint32_t nvols;
    uint8_t *mvst;      /* per pixel: 0x80 visible opaque fragment affected, bit 1 parity, bit 0 inside */
    uint32_t *alt;      /* per pixel: the visible opaque fragment's colour inside a volume */
} target;

/* per thread (row chunk) translucent volume lists */
typedef struct {
    int32_t *head;      /* CHUNK rows x w */
    mventry *e;
    size_t n, cap;
    int r0, r1;
} mvlists;

/* ---- fog table: indexed by a float-like encoding of FOG_DENSITY x 1/w,
 *      interpolating the two bytes of the entry ---- */
static float fog_alpha(const pvr_frame_params *f, float z) {
    float v = f->fog_density * z;
    if (!(v >= 1.f)) v = 1.f;
    if (v > 255.9999f) v = 255.9999f;
    float e = floorf(log2f(v));
    float m = v * 16.f / exp2f(e) - 16.f;
    int index = (int)(floorf(m) + e * 16.f);
    if (index < 0) index = 0;
    if (index > 127) index = 127;
    float fr = m - floorf(m);
    uint32_t entry = f->fog_table[index];
    return ((float)((entry >> 8) & 255) * (1 - fr) + (float)(entry & 255) * fr) / 255.f;
}
/* PVR_HW_FOG: the same index; the value goes from the entry's high byte (at
 * fraction 0) to its low byte in 64 truncated steps, f = 0..255 */
static uint32_t fog_f8(const pvr_frame_params *f, float z) {
    float v = f->fog_density * z;
    if (!(v >= 1.f)) v = 1.f;
    if (v > 255.9999f) v = 255.9999f;
    float e = floorf(log2f(v));
    float m = v * 16.f / exp2f(e) - 16.f;
    int index = (int)(floorf(m) + e * 16.f);
    if (index < 0) index = 0;
    if (index > 127) index = 127;
    int k = (int)((m - floorf(m)) * 64.f);
    if (k > 63) k = 63;
    if (k < 0) k = 0;
    uint32_t entry = f->fog_table[index], hi = (entry >> 8) & 255, lo = entry & 255;
    return (hi * (uint32_t)(64 - k) + lo * (uint32_t)k) >> 6;
}
/* PVR_HW_FOG: c towards the fog colour F by f / 256, on 8-bit channels,
 * truncated; alpha kept */
static col4 fog8(col4 c, col4 F, uint32_t f) {
    col4 o = {k255[(q8(c.r) * (256 - f) + q8(F.r) * f) >> 8], k255[(q8(c.g) * (256 - f) + q8(F.g) * f) >> 8],
              k255[(q8(c.b) * (256 - f) + q8(F.b) * f) >> 8], c.a};
    return o;
}

static int depth_pass(uint32_t mode, float z, float stored) {
    switch (mode) {
    case 0: return 0;
    case 1: return z < stored;
    case 2: return z == stored;
    case 3: return z <= stored;
    case 4: return z > stored;
    case 5: return z != stored;
    case 6: return z >= stored;
    default: return 1;
    }
}

static col4 factor(uint32_t f, col4 src, col4 dst, int source) {
    col4 other = source ? dst : src, o;
    switch (f) {
    case 0: o.r = o.g = o.b = o.a = 0; return o;
    case 1: o.r = o.g = o.b = o.a = 1; return o;
    case 2: return other;
    case 3: o.r = 1 - other.r; o.g = 1 - other.g; o.b = 1 - other.b; o.a = 1 - other.a; return o;
    case 4: o.r = o.g = o.b = o.a = src.a; return o;
    case 5: o.r = o.g = o.b = o.a = 1 - src.a; return o;
    case 6: o.r = o.g = o.b = o.a = dst.a; return o;
    default: o.r = o.g = o.b = o.a = 1 - dst.a; return o;
    }
}
static col4 blend(const pvr_draw_state *st, col4 src, col4 dst) {
    col4 sf = factor(st->src_factor, src, dst, 1), df = factor(st->dst_factor, src, dst, 0), o;
    o.r = smin(1.f, src.r * sf.r + dst.r * df.r);
    o.g = smin(1.f, src.g * sf.g + dst.g * df.g);
    o.b = smin(1.f, src.b * sf.b + dst.b * df.b);
    o.a = smin(1.f, src.a * sf.a + dst.a * df.a);
    return o;
}
/* PVR_HW_BLEND: blend instruction f for channel k (byte shift sh) of packed
 * RGBA src / dst, as a weight 0..256 (an 8-bit weight of 255 counts as 256) */
static inline uint32_t factor8(uint32_t f, uint32_t src, uint32_t dst, int source, unsigned sh) {
    uint32_t w;
    switch (f) {
    case 0: return 0;
    case 1: return 256;
    case 2: case 3: w = ((source ? dst : src) >> sh) & 255; break;
    case 4: case 5: w = src >> 24; break;
    default: w = dst >> 24; break;
    }
    w += w == 255;
    return (f & 1) ? 256 - w : w;   /* 3, 5, 7: the inverse */
}
/* PVR_HW_BLEND: out = min(255, ((src * Fs) >> 8) + ((dst * Fd) >> 8)) per
 * channel, alpha included; packed RGBA in and out */
static uint32_t blend8(const pvr_draw_state *st, uint32_t src, uint32_t dst) {
    uint32_t o = 0;
    for (unsigned sh = 0; sh < 32; sh += 8) {
        uint32_t v = ((((src >> sh) & 255) * factor8(st->src_factor, src, dst, 1, sh)) >> 8) +
                     ((((dst >> sh) & 255) * factor8(st->dst_factor, src, dst, 0, sh)) >> 8);
        o |= (v > 255 ? 255 : v) << sh;
    }
    return o;
}
/* a shaded colour blended onto the stored RGBA dst with st's factors */
static uint32_t blend_px(uint32_t hw, const pvr_draw_state *st, col4 src, uint32_t dst) {
    if (hw & PVR_HW_BLEND) return blend8(st, pack_rgba(src), dst);
    return pack_rgba(blend(st, src, unpack_rgba(dst)));
}

/* Texture sizes are powers of two (8 << n, each level a shift of that,
 * pvr_rlist.c), and for a power of two n, ((c % n) + n) % n is c & (n - 1)
 * for every int c in two's complement (review 7 P-3); other sizes keep the
 * divisions. */
static int wrapc(int c, uint32_t size, int clamp, int flip) {
    int n = (int)size;
    if (clamp) return c < 0 ? 0 : c >= n ? n - 1 : c;
    if (!(size & (size - 1))) {
        if (flip) {
            int m = c & (2 * n - 1);
            return m < n ? m : 2 * n - 1 - m;
        }
        return c & (n - 1);
    }
    if (flip) {
        int m = ((c % (2 * n)) + 2 * n) % (2 * n);
        return m < n ? m : 2 * n - 1 - m;
    }
    return ((c % n) + n) % n;
}

/* one mip level: its size and texels */
typedef struct { const uint32_t *px; uint32_t w, h; } tlevel;

static tlevel soft_tex_level(const pvr_texture *t, unsigned lvl) {
    tlevel l;
    l.w = t->width >> lvl;
    l.h = t->height >> lvl;
    if (!l.w) l.w = 1;
    if (!l.h) l.h = 1;
    l.px = t->texels + t->level_off[lvl];
    return l;
}
static col4 texel(const tlevel *l, const pvr_draw_state *st, int x, int y) {
    x = wrapc(x, l->w, st->clamp_u, st->flip_u);
    y = wrapc(y, l->h, st->clamp_v, st->flip_v);
    return unpack_argb(l->px[(uint32_t)y * l->w + (uint32_t)x]);
}
/* PVR_HW_POINT: the point-sampled texel of texel coordinate f; the console's
 * coordinate lands just below exact texel boundaries (2:1 minification takes
 * the even texels), not below 0 */
static int point_texel(float f, uint32_t hw) {
    if (!(hw & PVR_HW_POINT)) return (int)floorf(f);
    float g = f - (1.f / 1024.f);
    if (g < 0.f && f >= 0.f) g = 0.f;
    return (int)floorf(g);
}
static col4 sample_level(const pvr_texture *t, unsigned lvl, const pvr_draw_state *st, float u, float v, int linear,
                         uint32_t hw, float half) {
    const tlevel l = soft_tex_level(t, lvl);
    float fu = u * (float)l.w, fv = v * (float)l.h;
    if (!linear) return texel(&l, st, point_texel(fu, hw), point_texel(fv, hw));
    if (hw & PVR_HW_BILINEAR) {
        /* the console's filter: the texel coordinate a little nearer 0 (1/128
         * texel: low for u >= 0, as measured; high below 0, where only that
         * matches disc 7's repeat and flip cases), weights truncated to
         * 1/32, u pass then v pass, each truncating to 8 bits */
        const float e = 1.f / 128.f;
        float su = (fu >= 0.f ? fu - e : fu + e) - half, sv = (fv >= 0.f ? fv - e : fv + e) - half;
        float fiu = floorf(su), fiv = floorf(sv);
        int iu = (int)fiu, iv = (int)fiv;
        uint32_t wu = (uint32_t)((su - fiu) * 32.f), wv = (uint32_t)((sv - fiv) * 32.f);
        if (wu > 31) wu = 31;
        if (wv > 31) wv = 31;
        int x0 = wrapc(iu, l.w, st->clamp_u, st->flip_u), x1 = wrapc(iu + 1, l.w, st->clamp_u, st->flip_u);
        int y0 = wrapc(iv, l.h, st->clamp_v, st->flip_v), y1 = wrapc(iv + 1, l.h, st->clamp_v, st->flip_v);
        const uint32_t *r0 = l.px + (uint32_t)y0 * l.w, *r1 = l.px + (uint32_t)y1 * l.w;
        uint32_t a = r0[x0], b = r0[x1], c = r1[x0], d = r1[x1], o = 0;
        for (unsigned sh = 0; sh < 32; sh += 8) {
            uint32_t top = (((a >> sh) & 255) * (32 - wu) + ((b >> sh) & 255) * wu) >> 5;
            uint32_t bot = (((c >> sh) & 255) * (32 - wu) + ((d >> sh) & 255) * wu) >> 5;
            o |= ((top * (32 - wv) + bot * wv) >> 5) << sh;
        }
        return unpack_argb(o);
    }
    float su = fu - .5f, sv = fv - .5f;
    int iu = (int)floorf(su), iv = (int)floorf(sv);
    float du = su - (float)iu, dv = sv - (float)iv;
    col4 c00 = texel(&l, st, iu, iv), c10 = texel(&l, st, iu + 1, iv);
    col4 c01 = texel(&l, st, iu, iv + 1), c11 = texel(&l, st, iu + 1, iv + 1);
    return lerp4(lerp4(c00, c10, du), lerp4(c01, c11, du), dv);
}
/* point: nearest texel of the nearest level; bilinear/trilinear: linear
 * within and between levels */
static col4 ps_sample(const pvr_texture *t, const pvr_draw_state *st, float u, float v, float lod, uint32_t hw,
                      float half) {
    if (t->levels <= 1) return sample_level(t, 0, st, u, v, st->linear, hw, half);
    float maxl = (float)(t->levels - 1);
    if (!(lod > 0.f)) lod = 0.f;
    if (lod > maxl) lod = maxl;
    if (!st->linear) return sample_level(t, (unsigned)(lod + .5f), st, u, v, 0, hw, half);
    unsigned l0 = (unsigned)lod, l1 = l0 + 1 < t->levels ? l0 + 1 : t->levels - 1;
    col4 c0 = sample_level(t, l0, st, u, v, 1, hw, half);
    if (l1 == l0) return c0;
    return lerp4(c0, sample_level(t, l1, st, u, v, 1, hw, half), lod - (float)l0);
}

/* ---- edges: E(p) = sgn * (dx * (py - oy) - dy * (px - ox)), with the
 * origin the lexicographically smaller endpoint, so the two triangles that
 * share an edge evaluate exactly opposite values ---- */
typedef struct { double ox, oy, dx, dy, sgn; int incl; } edge;

static void edge_setup(edge *e, float px, float py, float qx, float qy) {
    int swap = (qx < px) || (qx == px && qy < py);
    if (swap) { float t = px; px = qx; qx = t; t = py; py = qy; qy = t; }
    e->ox = px; e->oy = py; e->dx = (double)qx - px; e->dy = (double)qy - py;
    e->sgn = swap ? -1.0 : 1.0;
    /* direction P->Q as traversed by the triangle */
    double ddx = e->dx * e->sgn, ddy = e->dy * e->sgn;
    e->incl = ddy < 0 || (ddy == 0 && ddx > 0);   /* "top-left" for positive winding */
}
static double edge_eval(const edge *e, double px, double py) {
    return e->sgn * (e->dx * (py - e->oy) - e->dy * (px - e->ox));
}

/* one parameter set of a triangle: state, vertices, colours */
typedef struct {
    const pvr_draw_state *st;
    const pvr_vertex *va, *vb, *vc;
    const pvr_texture *tex;
    col4 ca, cb, cc, oa, ob, oc;
} shade_in;

static void shade_setup(shade_in *si, const target *tg, const pvr_draw_state *st, const pvr_vertex *va,
                        const pvr_vertex *vb, const pvr_vertex *vc) {
    si->st = st;
    si->va = va; si->vb = vb; si->vc = vc;
    si->tex = st->textured && st->texture >= 0 ? tg->rl->textures[st->texture] : NULL;
    si->ca = unpack_argb(va->base); si->cb = unpack_argb(vb->base); si->cc = unpack_argb(vc->base);
    si->oa = unpack_argb(va->offset); si->ob = unpack_argb(vb->offset); si->oc = unpack_argb(vc->offset);
}

/* the TSP: the colour of one pixel of a parameter set (before the
 * punch-through alpha test and blending); p0..p2 perspective-correct
 * weights, z the interpolated 1/w */
static col4 shade(const target *tg, const shade_in *si, const edge *e0, const edge *e1, const edge *e2, double sum,
                  double px, double py, float p0, float p1, float p2, float z) {
    const pvr_draw_state *st = si->st;
    const pvr_frame_params *fp = &tg->rl->frame;
    const pvr_vertex *va = si->va, *vb = si->vb, *vc = si->vc;
    const pvr_texture *tex = si->tex;
    const col4 ca = si->ca, cb = si->cb, cc = si->cc, oa = si->oa, ob = si->ob, oc = si->oc;
    const float az = va->z, bz = vb->z, cz = vc->z;
    const col4 fog_ram = tg->fog_ram, fog_vtx = tg->fog_vtx;
    col4 base, off = {0, 0, 0, 0};
    base.r = ca.r * p0 + cb.r * p1 + cc.r * p2; base.g = ca.g * p0 + cb.g * p1 + cc.g * p2;
    base.b = ca.b * p0 + cb.b * p1 + cc.b * p2; base.a = ca.a * p0 + cb.a * p1 + cc.a * p2;
    if (st->offset || st->bumpmap) {   /* the only readers of the offset colour (below) */
        off.r = oa.r * p0 + ob.r * p1 + oc.r * p2; off.g = oa.g * p0 + ob.g * p1 + oc.g * p2;
        off.b = oa.b * p0 + ob.b * p1 + oc.b * p2; off.a = oa.a * p0 + ob.a * p1 + oc.a * p2;
    }
    if (!st->use_alpha) base.a = 1.f;
    if (st->fog == 3) {
        float fa = (tg->hw & PVR_HW_FOG) ? k255[(255u * fog_f8(fp, z)) >> 8] : fog_alpha(fp, z);
        base = fog_ram;
        base.a = fa;
    }
    col4 out = base;
    if (tex) {
        float u = p0 * va->u + p1 * vb->u + p2 * vc->u, v = p0 * va->v + p1 * vb->v + p2 * vc->v;
        if (tg->tdelta != 0.0) {   /* HALF_OFFSET: texture coordinates at another point than coverage */
            px += tg->tdelta;
            py += tg->tdelta;
            double q0 = edge_eval(e0, px, py) / sum * az, q1 = edge_eval(e1, px, py) / sum * bz;
            double q2 = edge_eval(e2, px, py) / sum * cz, qs = q0 + q1 + q2;
            if (qs == 0) qs = 1;
            u = (float)((q0 * va->u + q1 * vb->u + q2 * vc->u) / qs);
            v = (float)((q0 * va->v + q1 * vb->v + q2 * vc->v) / qs);
        }
        float lod = 0;
        if (tex->levels > 1) {
            /* level of detail from the UV change to the neighbouring pixels */
            float uv[2][2];
            for (int k = 0; k < 2; k++) {
                double qx = px + (k == 0), qy = py + (k == 1);
                double q0 = edge_eval(e0, qx, qy) / sum * az, q1 = edge_eval(e1, qx, qy) / sum * bz;
                double q2 = edge_eval(e2, qx, qy) / sum * cz, qs = q0 + q1 + q2;
                if (qs == 0) qs = 1;
                uv[k][0] = (float)((q0 * va->u + q1 * vb->u + q2 * vc->u) / qs);
                uv[k][1] = (float)((q0 * va->v + q1 * vb->v + q2 * vc->v) / qs);
            }
            float sx = hypotf((uv[0][0] - u) * tex->width, (uv[0][1] - v) * tex->height);
            float sy = hypotf((uv[1][0] - u) * tex->width, (uv[1][1] - v) * tex->height);
            float m = smax(smax(sx, sy), 1e-6f);
            lod = log2f(m) - 1.5f + tg->log2_scale;   /* reference sampler bias; scale keeps level */
        }
        col4 t = ps_sample(tex, st, u, v, lod, tg->hw, tg->bil_half);
        if (st->bumpmap) {
            /* S = elevation (0..pi/2), R = rotation (0..2pi); offset
             * colour carries K1 (A), K2 (R), K3 (G), Q (B) */
            float S = t.r * 1.5707963f, Rr = t.g * 6.2831853f, Q = off.b * 6.2831853f;
            float I = off.a + off.r * sinf(S) + off.g * cosf(S) * cosf(Rr - Q);
            t.r = t.g = t.b = 1.f;
            t.a = soft_clamp01(I);
        } else if (st->ignore_tex_alpha) t.a = 1.f;
        if ((tg->hw & PVR_HW_SHADE) && !st->bumpmap) {
            /* the console's shading on 8-bit values: products >> 8, an alpha
             * weight of 255 counts as 256; the offset saturates */
            const uint32_t tr = q8(t.r), tgg = q8(t.g), tb = q8(t.b), ta = q8(t.a);
            const uint32_t cr = q8(base.r), cg = q8(base.g), cb = q8(base.b), ca = q8(base.a);
            uint32_t r, g, b, a;
            switch (st->shading) {
            case 0: r = tr; g = tgg; b = tb; a = ta; break;
            case 1: r = (tr * cr) >> 8; g = (tgg * cg) >> 8; b = (tb * cb) >> 8; a = ta; break;
            case 2: {
                const uint32_t A = ta + (ta == 255);
                r = ((tr * A) >> 8) + ((cr * (256 - A)) >> 8);
                g = ((tgg * A) >> 8) + ((cg * (256 - A)) >> 8);
                b = ((tb * A) >> 8) + ((cb * (256 - A)) >> 8);
                a = ca;
                break;
            }
            default:
                r = (tr * cr) >> 8; g = (tgg * cg) >> 8; b = (tb * cb) >> 8;
                a = ((ta + (ta == 255)) * (ca + (ca == 255))) >> 8;
                if (a > 255) a = 255;
                break;
            }
            if (st->offset) {
                r += q8(off.r); g += q8(off.g); b += q8(off.b);
                if (r > 255) r = 255;
                if (g > 255) g = 255;
                if (b > 255) b = 255;
            }
            out.r = k255[r]; out.g = k255[g]; out.b = k255[b]; out.a = k255[a];
        } else {
            switch (st->shading) {
            case 0: out = t; break;
            case 1: out.r = t.r * base.r; out.g = t.g * base.g; out.b = t.b * base.b; out.a = t.a; break;
            case 2:
                out.r = t.r * t.a + base.r * (1 - t.a); out.g = t.g * t.a + base.g * (1 - t.a);
                out.b = t.b * t.a + base.b * (1 - t.a); out.a = base.a;
                break;
            default:
                out.r = t.r * base.r; out.g = t.g * base.g; out.b = t.b * base.b; out.a = t.a * base.a;
                break;
            }
            if (st->offset && !st->bumpmap) { out.r += off.r; out.g += off.g; out.b += off.b; }
        }
    }
    out.r = smin(out.r, 1.f); out.g = smin(out.g, 1.f); out.b = smin(out.b, 1.f);
    if (tg->hw & PVR_HW_FOG) {
        if (st->fog == 0) out = fog8(out, fog_ram, fog_f8(fp, z));
        else if (st->fog == 1 && st->offset) out = fog8(out, fog_vtx, q8(off.a));
        return out;
    }
    if (st->fog == 0) out = towards(out, fog_ram, fog_alpha(fp, z));
    else if (st->fog == 1 && st->offset) out = towards(out, fog_vtx, off.a);
    return out;
}

/* cheap shadow of a stored opaque colour: R, G, B times FPU_SHAD_SCALE / 256 */
static uint32_t shadow8(uint32_t c, uint32_t s) {
    return (c & 0xFF000000u) | (((c & 255) * s) >> 8) | ((((c >> 8) & 255) * s) >> 8) << 8 |
           ((((c >> 16) & 255) * s) >> 8) << 16;
}

static int fold_volume(int inside, int parity, int mode) {
    return mode == 1 ? (inside | parity) : (inside & !parity);
}

/* inside the translucent volumes at depth z (pixel pix, a row of lists m) */
static int tr_inside(const target *tg, const mvlists *m, uint32_t pix, float z) {
    int inside = 0, parity = 0;
    int32_t cur = -1;
    if (!m->head) return 0;
    for (int32_t e = m->head[pix - (uint32_t)m->r0 * tg->w]; e >= 0; e = m->e[e].next) {
        if (m->e[e].vol != cur) {
            if (cur >= 0) inside = fold_volume(inside, parity, tg->vols[cur].mode);
            parity = 0;
            cur = m->e[e].vol;
        }
        if (m->e[e].z > z) parity ^= 1;
    }
    if (cur >= 0) inside = fold_volume(inside, parity, tg->vols[cur].mode);
    return inside;
}

static void resolve_frags(target *tg, fragbuf *fb);

/* room for one more fragment: grow the buffer, or resolve what it holds
 * when it is full (FRAG_MAX) or cannot grow; 0 if it holds nothing and
 * cannot grow */
static int frag_room(target *tg, fragbuf *fb) {
    if (fb->n < fb->cap) return 1;
    size_t nc = fb->cap ? fb->cap * 2 : 4096;
    if (nc <= FRAG_MAX) {
        frag *nf = (frag *)realloc(fb->f, nc * sizeof *nf);
        if (nf) {
            fb->f = nf;
            fb->cap = nc;
            return 1;
        }
    }
    if (!fb->n) return 0;
    resolve_frags(tg, fb);
    return 1;
}

/* A bounding box whose left edge is at or past the target's right side, or
 * whose top is at or below the rows drawn, has no pixel there.  The box
 * clamps below would say so too (floor(min) past the last column / row)
 * except where min is 2^31 or more: (int)floorf then gives INT_MIN, and the
 * scan walked the whole int range one pixel at a time (D2's outdoor fight
 * end: shadow volume triangles at x ~ 1e10, a 20 s render on 8 threads). */
static inline int bbox_meets(float minx, float miny, uint32_t w, int row1) {
    return !(minx >= (float)w) && !(miny >= (float)row1);
}

static void raster_tri(target *tg, const pvr_draw *d, uint32_t vi, int row0, int row1, uint32_t seq, fragbuf *fb,
                       const mvlists *ml) {
    const pvr_vertex *va = &tg->rl->verts[vi], *vb = va + 1, *vc = va + 2;
    const pvr_draw_state *st = &d->st;
    const pvr_frame_params *fp = &tg->rl->frame;
    float s = tg->scale;
    float xa = st->screen2d ? tg->xa2d : tg->xa3d, xb = st->screen2d ? tg->xb2d : tg->xb3d;
    float ax = va->x * xa + xb, ay = va->y * s, bx = vb->x * xa + xb, by = vb->y * s, cx = vc->x * xa + xb, cy = vc->y * s;
    /* modifier volumes: the opaque phase records whether the visible
     * fragment is affected and its inside colour; translucent fragments test
     * their own depth against the translucent volumes */
    const int mv_opaque = tg->mv_op && st->list != 2;
    const int mv_trans = tg->mv_tr && st->list == 2 && d->mod != PVR_MOD_NONE;
    const int two = d->mod == PVR_MOD_TWO && (mv_opaque || mv_trans);
    const float sh_k = (float)(fp->shadow_scale & 255) / 256.f;
    /* per-pixel sorted translucency: a forced >= depth test, fragments kept */
    const int keep = tg->collect && st->list == 2;
    const uint32_t depth_mode = keep ? 6u : st->depth_mode;
    float minx = smin(ax, smin(bx, cx)), maxx = smax(ax, smax(bx, cx));
    float miny = smin(ay, smin(by, cy)), maxy = smax(ay, smax(by, cy));
    if (!(maxx >= minx) || !(maxy >= miny)) return;   /* NaN */
    if (!bbox_meets(minx, miny, tg->w, row1)) return;
    int x0 = minx < 0 ? 0 : (int)floorf(minx);
    int x1 = maxx > (float)tg->w - 1 ? (int)tg->w - 1 : (int)ceilf(maxx);
    int y0 = miny < (float)row0 ? row0 : (int)floorf(miny);
    int y1 = maxy > (float)(row1 - 1) ? row1 - 1 : (int)ceilf(maxy);
    if (st->screen2d && tg->xb2d > 0.f) {   /* widescreen: 2D stays inside the 4:3 area */
        int l = (int)tg->xb2d, r = (int)tg->w - 1 - (int)tg->xb2d;
        if (x0 < l) x0 = l;
        if (x1 > r) x1 = r;
    }
    if (x0 > x1 || y0 > y1) return;
    int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    if (st->clip_mode >= 2) {
        cx0 = (int)(st->clip[0] * xa + xb); cy0 = (int)(st->clip[1] * s);
        cx1 = (int)(st->clip[2] * xa + xb); cy1 = (int)(st->clip[3] * s);
        if (st->clip_mode == 2) {
            if (x0 < cx0) x0 = cx0;
            if (y0 < cy0) y0 = cy0;
            if (x1 > cx1 - 1) x1 = cx1 - 1;
            if (y1 > cy1 - 1) y1 = cy1 - 1;
            if (x0 > x1 || y0 > y1) return;
        }
    }
    edge e0, e1, e2;
    edge_setup(&e0, bx, by, cx, cy);   /* weight of a */
    edge_setup(&e1, cx, cy, ax, ay);   /* weight of b */
    edge_setup(&e2, ax, ay, bx, by);   /* weight of c */

    shade_in si1, si2;
    shade_setup(&si1, tg, st, va, vb, vc);
    if (two) {
        const pvr_vertex *v2 = &tg->rl->verts2[vi];
        shade_setup(&si2, tg, &d->st2, v2, v2 + 1, v2 + 2);
    }
    float az = va->z, bz = vb->z, cz = vc->z;
    /* per-pixel sorted translucency: a flat triangle (2D layers) has exactly
     * its 1/w everywhere, as the GPU interpolates it; b0 + b1 + b2 in float
     * is not always 1, and that ulp noise broke exact depth ties between
     * layers (submission order).  Other draws keep the interpolation. */
    const int flatz = keep && az == bz && bz == cz;

    /* dE/dpx per edge: edge values step exactly in double for screen-space
     * float coordinates (all terms stay on a common binary grid) */
    const double s0 = -e0.sgn * e0.dy, s1 = -e1.sgn * e1.dy, s2 = -e2.sgn * e2.dy;
    const double area2 = edge_eval(&e2, cx, cy);   /* E_ab(c) */
    if (!(area2 > 0)) return;
    const double inv_sum = 1.0 / area2;
    for (int y = y0; y <= y1; y++) {
        double py = y + tg->cpos;
        uint32_t *crow = tg->color + (size_t)y * tg->w;
        float *zrow = tg->depth + (size_t)y * tg->w;
        /* span of this row where all edges can be >= 0 (1-pixel margin; the
         * exact test below decides) */
        int xl = x0, xr = x1;
        {
            const edge *es[3] = {&e0, &e1, &e2};
            const double st3[3] = {s0, s1, s2};
            int empty = 0;
            for (int k = 0; k < 3 && !empty; k++) {
                double ev = edge_eval(es[k], x0 + tg->cpos, py);
                if (st3[k] > 0) {          /* grows to the right: x >= x0 - ev/s */
                    double xs = x0 - ev / st3[k] - 1.0;
                    if (xs > xl) xl = xs > (double)x1 + 1 ? x1 + 1 : (int)xs;
                } else if (st3[k] < 0) {   /* shrinks: x <= x0 + ev/(-s) */
                    double xe = x0 + ev / -st3[k] + 1.0;
                    if (xe < xr) xr = xe < (double)x0 - 1 ? x0 - 1 : (int)xe;
                } else if (ev < 0) empty = 1;
            }
            if (empty || xl > xr) continue;
        }
        double w0 = edge_eval(&e0, xl + tg->cpos, py), w1 = edge_eval(&e1, xl + tg->cpos, py), w2 = edge_eval(&e2, xl + tg->cpos, py);
        w0 -= s0; w1 -= s1; w2 -= s2;
        for (int x = xl; x <= xr; x++) {
            w0 += s0; w1 += s1; w2 += s2;
            double px = x + tg->cpos;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if ((w0 == 0 && !e0.incl) || (w1 == 0 && !e1.incl) || (w2 == 0 && !e2.incl)) continue;
            if (st->clip_mode == 3 && x >= cx0 && x < cx1 && y >= cy0 && y < cy1) continue;
            double sum = w0 + w1 + w2;   /* = twice the area, constant */
            if (!(sum > 0)) continue;
            float b0 = (float)(w0 * inv_sum), b1 = (float)(w1 * inv_sum), b2 = (float)(w2 * inv_sum);
            float z = flatz ? az : b0 * az + b1 * bz + b2 * cz;
            float *stored = &zrow[x];
            if (!depth_pass(depth_mode, z, *stored)) continue;
            /* perspective-correct weights (z is 1/w) */
            float p0 = b0 * az, p1 = b1 * bz, p2 = b2 * cz, ps = p0 + p1 + p2;
            if (ps != 0) { p0 /= ps; p1 /= ps; p2 /= ps; }
            col4 out = shade(tg, &si1, &e0, &e1, &e2, sum, px, py, p0, p1, p2, z);
            if (st->list == 4 && out.a * 255.f < fp->alpha_ref) continue;
            const uint32_t pix = (uint32_t)y * tg->w + (uint32_t)x;
            const pvr_draw_state *bst = st;   /* blend with this set's factors */
            uint32_t alt = 0;
            if (mv_trans && tr_inside(tg, ml, pix, z)) {
                if (two) { out = shade(tg, &si2, &e0, &e1, &e2, sum, px, py, p0, p1, p2, z); bst = &d->st2; alt = 1; }
                else { out.r *= sh_k; out.g *= sh_k; out.b *= sh_k; }
            }
            if (keep) {
                if (!frag_room(tg, fb)) {   /* no memory at all: blend in list order (review 7 C-3) */
                    crow[x] = blend_px(tg->hw, bst, out, crow[x]);
                    continue;
                }
                frag *f = &fb->f[fb->n++];
                f->pix = pix;
                f->z = z;
                f->seq = seq;
                f->draw = (uint32_t)(d - tg->rl->draws);
                f->c = out;
                f->alt = alt;
                continue;
            }
            crow[x] = bst->blend ? blend_px(tg->hw, bst, out, crow[x]) : pack_rgba(out);
            if (st->depth_write) *stored = z;
            if (mv_opaque) {   /* the visible fragment: affected?, and its colour inside a volume */
                tg->mvst[pix] = d->mod != PVR_MOD_NONE ? 0x80 : 0;
                if (d->mod == PVR_MOD_SHADOW) tg->alt[pix] = shadow8(crow[x], fp->shadow_scale & 255);
                else if (two) tg->alt[pix] = pack_rgba(shade(tg, &si2, &e0, &e1, &e2, sum, px, py, p0, p1, p2, z));
            }
        }
    }
}

/* ---- modifier volumes ---- */
/* one edge's part of the coverage test at (px, py), as raster_tri's */
static int mv_edge_pass(const edge *e, double px, double py) {
    double w = edge_eval(e, px, py);
    return !(w < 0) && !(w == 0 && !e->incl);
}
/* Pixels of rows [row0, row1) covered by volume triangle t (same coverage
 * rule and depth interpolation as raster_tri, 3D mapping): opaque phase
 * (m == NULL) toggles the parity where the triangle is in front of the
 * stored depth; translucent phase appends (z, volume) to the pixel's list. */
static void mv_raster(target *tg, const pvr_mvtri *t, int vol, int row0, int row1, mvlists *m) {
    const float s = tg->scale, xa = tg->xa3d, xb = tg->xb3d;
    float ax = t->x[0] * xa + xb, ay = t->y[0] * s, bx = t->x[1] * xa + xb, by = t->y[1] * s;
    float cx = t->x[2] * xa + xb, cy = t->y[2] * s, az = t->z[0], bz = t->z[1], cz = t->z[2];
    float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
    if (!(area != 0)) return;
    if (area < 0) {   /* positive winding, as the render list's draws */
        float tx = bx, ty = by, tz = bz;
        bx = cx; by = cy; bz = cz; cx = tx; cy = ty; cz = tz;
    }
    float minx = smin(ax, smin(bx, cx)), maxx = smax(ax, smax(bx, cx));
    float miny = smin(ay, smin(by, cy)), maxy = smax(ay, smax(by, cy));
    if (!(maxx >= minx) || !(maxy >= miny)) return;
    if (!bbox_meets(minx, miny, tg->w, row1)) return;
    int x0 = minx < 0 ? 0 : (int)floorf(minx);
    int x1 = maxx > (float)tg->w - 1 ? (int)tg->w - 1 : (int)ceilf(maxx);
    int y0 = miny < (float)row0 ? row0 : (int)floorf(miny);
    int y1 = maxy > (float)(row1 - 1) ? row1 - 1 : (int)ceilf(maxy);
    if (x0 > x1 || y0 > y1) return;
    edge e0, e1, e2;
    edge_setup(&e0, bx, by, cx, cy);
    edge_setup(&e1, cx, cy, ax, ay);
    edge_setup(&e2, ax, ay, bx, by);
    const double area2 = edge_eval(&e2, cx, cy);
    if (!(area2 > 0)) return;
    const double inv_sum = 1.0 / area2;
    /* Only the row's span is visited, and it is exactly the pixels the whole
     * bounding box would pass.  With finite coordinates every operation of
     * edge_eval is finite, and IEEE operations are monotonic in each operand,
     * so per row each edge's value is monotonic in px (direction: the sign of
     * s = -sgn * dy; constant for s == 0), and so is its pass test (>= 0, and
     * > 0 where the edge is not inclusive).  Each edge's limit is found by
     * walking from an estimate with the same evaluation and test as the
     * pixels below, which still evaluate every edge in full (no stepping:
     * the values, and so z, are bit for bit those of the box scan). */
    const edge *es[3] = {&e0, &e1, &e2};
    const double sl[3] = {-e0.sgn * e0.dy, -e1.sgn * e1.dy, -e2.sgn * e2.dy};
    const int finite = isfinite(ax) && isfinite(ay) && isfinite(bx) && isfinite(by) && isfinite(cx) && isfinite(cy);
    for (int y = y0; y <= y1; y++) {
        double py = y + tg->cpos;
        int xl = x0, xr = x1;
        if (finite) {
            for (int k = 0; k < 3 && xl <= xr; k++) {
                const edge *e = es[k];
#define MV_PASS(xx) mv_edge_pass(e, (xx) + tg->cpos, py)
                if (sl[k] == 0) {
                    if (!MV_PASS(x0)) xl = x1 + 1;   /* constant along the row */
                    continue;
                }
                /* estimate of the first (s > 0) or last (s < 0) passing pixel */
                double t = x0 - edge_eval(e, x0 + tg->cpos, py) / sl[k];
                int g = !(t > x0) ? x0 : t > (double)x1 ? x1 : (int)t;
                if (sl[k] > 0) {   /* passes from some x on: the first */
                    if (MV_PASS(g)) { while (g > x0 && MV_PASS(g - 1)) g--; }
                    else { do g++; while (g <= x1 && !MV_PASS(g)); }
                    if (g > xl) xl = g;
                } else {           /* passes up to some x: the last */
                    if (MV_PASS(g)) { while (g < x1 && MV_PASS(g + 1)) g++; }
                    else { do g--; while (g >= x0 && !MV_PASS(g)); }
                    if (g < xr) xr = g;
                }
#undef MV_PASS
            }
        }
        for (int x = xl; x <= xr; x++) {
            double px = x + tg->cpos;
            double w0 = edge_eval(&e0, px, py), w1 = edge_eval(&e1, px, py), w2 = edge_eval(&e2, px, py);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if ((w0 == 0 && !e0.incl) || (w1 == 0 && !e1.incl) || (w2 == 0 && !e2.incl)) continue;
            float b0 = (float)(w0 * inv_sum), b1 = (float)(w1 * inv_sum), b2 = (float)(w2 * inv_sum);
            float z = b0 * az + b1 * bz + b2 * cz;
            uint32_t pix = (uint32_t)y * tg->w + (uint32_t)x;
            if (!m) {
                if (z > tg->depth[pix]) tg->mvst[pix] ^= 2;
                continue;
            }
            if (m->n == m->cap) {
                size_t nc = m->cap ? m->cap * 2 : 4096;
                mventry *ne = (mventry *)realloc(m->e, nc * sizeof *ne);
                if (!ne) return;   /* no memory: the rest of this triangle is left out (review 7 C-3) */
                m->e = ne;
                m->cap = nc;
            }
            int32_t *h = &m->head[pix - (uint32_t)m->r0 * tg->w];
            m->e[m->n].z = z;
            m->e[m->n].vol = vol;
            m->e[m->n].next = *h;   /* triangles are visited last first: the list ends up in submission order */
            *h = (int32_t)m->n++;
        }
    }
}

/* the opaque phase's volumes over rows [r0, r1), then the affected visible
 * fragments inside take their inside colour */
static void opaque_volumes(target *tg, int r0, int r1) {
    const pvr_rlist *rl = tg->rl;
    for (uint32_t vi = 0; vi < tg->nvols; vi++) {
        const mvol *v = &tg->vols[vi];
        if (v->list != 1 || v->y1 < r0 || v->y0 >= r1) continue;
        for (uint32_t i = v->first; i < v->end; i++)
            if (!rl->mvtris[i].culled) mv_raster(tg, &rl->mvtris[i], (int)vi, r0, r1, NULL);
        int ya = v->y0 > r0 ? v->y0 : r0, yb = v->y1 < r1 - 1 ? v->y1 : r1 - 1;
        for (int y = ya; y <= yb; y++)   /* close: fold the parity into the inside flag */
            for (int x = v->x0; x <= v->x1; x++) {
                uint8_t *p = &tg->mvst[(size_t)y * tg->w + (size_t)x];
                *p = (uint8_t)((*p & 0x80) | fold_volume(*p & 1, (*p >> 1) & 1, v->mode));
            }
    }
    for (size_t i = (size_t)r0 * tg->w; i < (size_t)r1 * tg->w; i++)
        if ((tg->mvst[i] & 0x81) == 0x81) tg->color[i] = tg->alt[i];
}

/* the translucent phase's volume lists for rows [r0, r1) */
static void translucent_volumes(target *tg, int r0, int r1, mvlists *m) {
    const pvr_rlist *rl = tg->rl;
    m->n = 0;
    m->r0 = r0;
    m->r1 = r1;
    for (size_t i = 0; i < (size_t)(r1 - r0) * tg->w; i++) m->head[i] = -1;
    for (uint32_t k = tg->nvols; k-- > 0;) {
        const mvol *v = &tg->vols[k];
        if (v->list != 3 || v->y1 < r0 || v->y0 >= r1) continue;
        for (uint32_t i = v->end; i-- > v->first;)
            if (!rl->mvtris[i].culled) mv_raster(tg, &rl->mvtris[i], (int)k, r0, r1, m);
    }
}

/* volumes of the render list: runs of one list closed by a mode 1/2
 * triangle (unclosed ones are dropped), with their target bounding boxes */
static void find_volumes(target *tg) {
    const pvr_rlist *rl = tg->rl;
    tg->nvols = 0;
    tg->vols = NULL;
    if (!rl->nmvtris) return;
    tg->vols = (mvol *)malloc(rl->nmvtris * sizeof *tg->vols);
    if (!tg->vols) return;
    uint32_t start[4] = {0, 0, 0, 0};
    int open[4] = {0, 0, 0, 0};
    for (uint32_t i = 0; i < rl->nmvtris; i++) {
        const pvr_mvtri *t = &rl->mvtris[i];
        uint32_t li = t->list & 3;
        if (!open[li]) { start[li] = i; open[li] = 1; }
        if (!t->mode) continue;
        open[li] = 0;
        mvol *v = &tg->vols[tg->nvols];
        v->first = start[li];
        v->end = i + 1;
        v->list = t->list;
        v->mode = t->mode;
        float minx = 1e30f, maxx = -1e30f, miny = 1e30f, maxy = -1e30f;
        int any = 0;
        for (uint32_t k = v->first; k < v->end; k++) {
            const pvr_mvtri *u = &rl->mvtris[k];
            if (u->list != t->list || u->culled) continue;
            for (int j = 0; j < 3; j++) {
                float x = u->x[j] * tg->xa3d + tg->xb3d, y = u->y[j] * tg->scale;
                if (!(x == x) || !(y == y)) continue;
                minx = smin(minx, x); maxx = smax(maxx, x);
                miny = smin(miny, y); maxy = smax(maxy, y);
                any = 1;
            }
        }
        if (!any) continue;
        v->x0 = minx < 0 ? 0 : minx > (float)tg->w ? (int)tg->w : (int)floorf(minx);
        v->x1 = maxx > (float)tg->w - 1 ? (int)tg->w - 1 : maxx < 0 ? -1 : (int)ceilf(maxx);
        v->y0 = miny < 0 ? 0 : miny > (float)tg->h ? (int)tg->h : (int)floorf(miny);
        v->y1 = maxy > (float)tg->h - 1 ? (int)tg->h - 1 : maxy < 0 ? -1 : (int)ceilf(maxy);
        if (v->x0 > v->x1 || v->y0 > v->y1) continue;
        tg->nvols++;
    }
}

/* ---- row chunks over threads ---- */
#define CHUNK 16
typedef struct { target *tg; int first_chunk, step; } job;

static void blend_frag(target *tg, const frag *f) {
    uint32_t *px = &tg->color[f->pix];
    const pvr_draw *d = &tg->rl->draws[f->draw];
    *px = blend_px(tg->hw, f->alt ? &d->st2 : &d->st, f->c, *px);
}

static int grow_u32(uint32_t **p, size_t *cap, size_t need) {
    if (need <= *cap) return 1;
    uint32_t *np = (uint32_t *)realloc(*p, need * sizeof *np);
    if (!np) return 0;
    *p = np;
    *cap = need;
    return 1;
}

/* Blends the kept fragments in per-pixel order: by pixel, then farthest
 * first (smaller 1/w), then submission (seq).  A stable counting sort by
 * pixel, then a stable insertion sort of each pixel's run by 1/w: fragments
 * are kept in submission order and a triangle leaves at most one per pixel,
 * so each run starts in seq order and ends in (1/w, seq) order.  That order
 * is total (no NaN 1/w passes the >= test; -0 and +0 compare equal), so it
 * is exactly the order of the qsort this replaces (review 7 P-1).  Without
 * memory for the sort: list order. */
static void resolve_frags(target *tg, fragbuf *fb) {
    const size_t n = fb->n;
    if (!n) return;
    fb->n = 0;
    const frag *f = fb->f;
    uint32_t lo = f[0].pix, hi = lo;
    for (size_t i = 1; i < n; i++) {
        if (f[i].pix < lo) lo = f[i].pix;
        if (f[i].pix > hi) hi = f[i].pix;
    }
    const size_t span = (size_t)(hi - lo) + 1;
    if (!grow_u32(&fb->idx, &fb->idx_cap, n) || !grow_u32(&fb->cnt, &fb->cnt_cap, span + 1)) {
        for (size_t i = 0; i < n; i++) blend_frag(tg, &f[i]);
        return;
    }
    uint32_t *idx = fb->idx, *cnt = fb->cnt;
    memset(cnt, 0, (span + 1) * sizeof *cnt);
    for (size_t i = 0; i < n; i++) cnt[f[i].pix - lo + 1]++;
    for (size_t k = 1; k <= span; k++) cnt[k] += cnt[k - 1];
    for (size_t i = 0; i < n; i++) idx[cnt[f[i].pix - lo]++] = (uint32_t)i;   /* now cnt[k] = end of pixel lo + k */
    size_t start = 0;
    for (size_t k = 0; k < span; k++) {
        const size_t end = cnt[k];
        for (size_t a = start + 1; a < end; a++) {
            const uint32_t t = idx[a];
            const float z = f[t].z;
            size_t b = a;
            while (b > start && f[idx[b - 1]].z > z) {
                idx[b] = idx[b - 1];
                b--;
            }
            idx[b] = t;
        }
        for (size_t i = start; i < end; i++) blend_frag(tg, &f[idx[i]]);
        start = end;
    }
}

/* the buffers of worker slot i (draw_all's thread i), kept across renders:
 * only the game thread renders, and each slot runs on one thread at a time */
typedef struct {
    fragbuf fb;
    mvlists ml;
    size_t head_cap;
} slot_bufs;
static slot_bufs g_slot[16];

static void run_chunks(target *tg, int first, int step) {
    const pvr_rlist *rl = tg->rl;
    slot_bufs *sb = &g_slot[first];
    fragbuf *fbp = &sb->fb;
    mvlists *mlp = &sb->ml;
    fbp->n = 0;
    mlp->n = 0;
    if (tg->mv_tr) {   /* without memory for the lists, this thread's translucent volumes are left out */
        size_t need = (size_t)CHUNK * tg->w;
        if (need > sb->head_cap) {
            int32_t *nh = (int32_t *)realloc(mlp->head, need * sizeof *nh);
            if (nh) {
                mlp->head = nh;
                sb->head_cap = need;
            }
        }
    }
    const int have_heads = sb->head_cap >= (size_t)CHUNK * tg->w;
    mvlists no_lists;   /* tr_inside: not inside any volume */
    memset(&no_lists, 0, sizeof no_lists);
    int chunks = (int)((tg->h + CHUNK - 1) / CHUNK);
    for (int ch = first; ch < chunks; ch += step) {
        int r0 = ch * CHUNK, r1 = r0 + CHUNK > (int)tg->h ? (int)tg->h : r0 + CHUNK;
        uint32_t seq = 0;   /* translucent triangles so far */
        int volumes_done = 0;
        for (uint32_t di = 0; di <= rl->ndraws; di++) {
            const pvr_draw *d = di < rl->ndraws ? &rl->draws[di] : NULL;
            if (!volumes_done && (!d || d->st.list == 2)) {   /* opaque and punch-through done */
                volumes_done = 1;
                if (tg->mv_op) opaque_volumes(tg, r0, r1);
                if (tg->mv_tr && have_heads) translucent_volumes(tg, r0, r1, mlp);
            }
            if (!d) break;
            for (uint32_t i = 0; i + 2 < d->count; i += 3) {
                raster_tri(tg, d, d->first + i, r0, r1, seq, fbp, have_heads ? mlp : &no_lists);
                if (d->st.list == 2) seq++;
            }
        }
        resolve_frags(tg, fbp);
    }
    /* bounded between renders */
    if (fbp->cap > FRAG_KEEP) {
        free(fbp->f);
        free(fbp->idx);
        fbp->f = NULL;
        fbp->idx = NULL;
        fbp->cap = fbp->idx_cap = 0;
    }
    if (mlp->cap > FRAG_KEEP) {
        free(mlp->e);
        mlp->e = NULL;
        mlp->cap = 0;
    }
}

static int g_threads;
void pvr_soft_set_threads(int n) { g_threads = n; }

#ifdef _WIN32
static DWORD WINAPI soft_worker(LPVOID p) {
    job *j = (job *)p;
    SOFT_FP_ENTER(csr);
    run_chunks(j->tg, j->first_chunk, j->step);
    SOFT_FP_LEAVE(csr);
    return 0;
}
#else
/* host_pool_run: worker i draws chunks i, i + n, ... (i = 0 on this thread) */
typedef struct { target *tg; int n; } pool_job;
static void soft_pool_job(void *ctx, int i) {
    pool_job *p = (pool_job *)ctx;
    SOFT_FP_ENTER(csr);
    run_chunks(p->tg, i, p->n);
    SOFT_FP_LEAVE(csr);
}
#endif

static void draw_all(target *tg) {
    int n = g_threads;
#ifdef _WIN32
    if (n <= 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        n = (int)si.dwNumberOfProcessors;
        const char *e = getenv("ILLBLEED_PVR_THREADS");
        if (e && atoi(e) > 0) n = atoi(e);
        if (n > 16) n = 16;
        g_threads = n;
    }
    int chunks = (int)((tg->h + CHUNK - 1) / CHUNK);
    if (n > chunks) n = chunks;
    if (n > 1) {
        HANDLE th[16];
        job jobs[16];
        int started = 0;
        for (int i = 1; i < n; i++) {
            jobs[i].tg = tg; jobs[i].first_chunk = i; jobs[i].step = n;
            th[started] = CreateThread(NULL, 0, soft_worker, &jobs[i], 0, NULL);
            if (!th[started]) run_chunks(tg, i, n);
            else started++;
        }
        run_chunks(tg, 0, n);
        if (started) WaitForMultipleObjects((DWORD)started, th, TRUE, INFINITE);
        for (int i = 0; i < started; i++) CloseHandle(th[i]);
        return;
    }
#else
    if (n <= 0) {
        n = host_cpu_count();
        const char *e = getenv("ILLBLEED_PVR_THREADS");
        if (e && atoi(e) > 0) n = atoi(e);
        if (n > 16) n = 16;
        g_threads = n;
    }
    int chunks = (int)((tg->h + CHUNK - 1) / CHUNK);
    if (n > chunks) n = chunks;
    if (n > 1) {
        pool_job p = {tg, n};
        host_pool_run(n, soft_pool_job, &p);
        return;
    }
#endif
    (void)n;
    run_chunks(tg, 0, 1);
}

/* the whole picture at scale: (w * scale + 2 * pad) x (h * scale) */
static int render_at(const pvr_rlist *rl, unsigned scale, uint32_t *out) {
    target tg;
    tg.rl = rl;
    tg.scale = (float)scale;
    uint32_t pad = pvr_wide_pad(rl->frame.width, rl->frame.wide, scale);
    tg.w = rl->frame.width * scale + 2 * pad;
    tg.h = rl->frame.height * scale;
    tg.xa2d = (float)scale;
    tg.xb2d = (float)pad;
    tg.xa3d = pad ? (float)tg.w / (float)rl->frame.width : (float)scale;
    tg.xb3d = 0.f;
    tg.log2_scale = log2f(tg.scale);
    tg.hw = rl->frame.hw;
    {   /* HALF_OFFSET bit 0: coverage at the pixel centre, else its corner; bit 1
         * the same for texture coordinates; bit 2: bilinear u - 0.5, else u
         * (native pixels: at scale s the corner is (0.5 - 0.5 * s) off the
         * target pixel's centre) */
        const uint32_t ho = (tg.hw & PVR_HW_HALF_OFFSET) ? rl->frame.half_offset : 7u;
        const double hc = (ho & 1) ? 0.5 : 0.0, ht = (ho & 2) ? 0.5 : 0.0;
        tg.cpos = 0.5 + (hc - 0.5) * scale;
        tg.tdelta = (ht - hc) * scale;
        tg.bil_half = (ho & 4) ? 0.5f : 0.f;
    }
    tg.fog_ram = unpack_argb(rl->frame.fog_col_table);
    tg.fog_vtx = unpack_argb(rl->frame.fog_col_vertex);
    tg.collect = rl->frame.autosort != 0;
    tg.color = out;
    tg.depth = (float *)calloc((size_t)tg.w * tg.h, sizeof(float));
    if (!tg.depth) return 0;
    memset(out, 0, (size_t)tg.w * tg.h * 4);
    /* modifier volumes: only when a phase has both volumes and affected draws */
    tg.mv_op = tg.mv_tr = 0;
    tg.mvst = NULL;
    tg.alt = NULL;
    find_volumes(&tg);
    int vol_op = 0, vol_tr = 0;
    for (uint32_t i = 0; i < tg.nvols; i++) {
        if (tg.vols[i].list == 1) vol_op = 1;
        else vol_tr = 1;
    }
    for (uint32_t i = 0; i < rl->ndraws; i++) {
        if (rl->draws[i].mod == PVR_MOD_NONE) continue;
        if (rl->draws[i].st.list == 2) tg.mv_tr |= vol_tr;
        else tg.mv_op |= vol_op;
    }
    if (tg.mv_op) {
        tg.mvst = (uint8_t *)calloc((size_t)tg.w * tg.h, 1);
        tg.alt = (uint32_t *)malloc((size_t)tg.w * tg.h * 4);
        if (!tg.mvst || !tg.alt) tg.mv_op = 0;
    }
    draw_all(&tg);
    free(tg.depth);
    free(tg.mvst);
    free(tg.alt);
    free(tg.vols);
    return 1;
}

/* rgba = the centre w x h of the scale x picture `high` (W wide), box-reduced */
static void reduce(const pvr_rlist *rl, unsigned scale, const uint32_t *high, uint32_t *rgba) {
    uint32_t w = rl->frame.width, h = rl->frame.height, pad = pvr_wide_pad(w, rl->frame.wide, scale);
    uint32_t W = w * scale + 2 * pad, n = scale * scale;
    if (scale == 1) {   /* the centre as it is (review 7 P-11) */
        for (uint32_t y = 0; y < h; y++) memcpy(rgba + (size_t)y * w, high + (size_t)y * W + pad, (size_t)w * 4);
        return;
    }
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t acc[4] = {0, 0, 0, 0};
            for (uint32_t j = 0; j < scale; j++)
                for (uint32_t i = 0; i < scale; i++) {
                    uint32_t c = high[(size_t)(y * scale + j) * W + pad + x * scale + i];
                    for (int k = 0; k < 4; k++) acc[k] += (c >> (8 * k)) & 255;
                }
            uint32_t o = 0;
            for (int k = 0; k < 4; k++) o |= ((acc[k] + n / 2) / n) << (8 * k);
            rgba[(size_t)y * w + x] = o;
        }
}

/* The displayed picture (pvr_soft_set_keep): the render's whole picture at
 * pvr_soft_scale() x, widescreen columns included, kept until the next
 * render, for pvr_display.c's software slots (presentation, ILLBLEED_DUMP_HIGH,
 * bug reports).  Kept only when it differs from the native picture. */
static int g_keep;
static unsigned g_soft_scale = 1;
static uint32_t *g_high;
static size_t g_high_cap;
static uint32_t g_high_w, g_high_h;   /* 0 x 0: the last render kept none */

void pvr_soft_set_keep(int on) { g_keep = on != 0; }
void pvr_soft_set_scale(unsigned scale) { g_soft_scale = scale < 1 ? 1 : scale > 4 ? 4 : scale; }
unsigned pvr_soft_scale(void) { return g_soft_scale; }
static unsigned g_high_scale = 1;   /* the high picture's scale and widescreen columns per side */
static uint32_t g_high_pad;
void pvr_soft_high_geom(unsigned *scale, uint32_t *pad) { *scale = g_high_scale; *pad = g_high_pad; }
const uint32_t *pvr_soft_high(uint32_t *w, uint32_t *h) {
    if (!g_high_w) return NULL;
    *w = g_high_w;
    *h = g_high_h;
    return g_high;
}

static int soft_render_in(pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba) {
    (void)b;
    unsigned s = g_keep ? g_soft_scale : 1;
    uint32_t pad = pvr_wide_pad(rl->frame.width, rl->frame.wide, s);
    g_high_w = g_high_h = 0;
    if (!pad && s == 1) return render_at(rl, 1, rgba);
    g_high_scale = s;
    g_high_pad = pad;
    uint32_t W = rl->frame.width * s + 2 * pad, H = rl->frame.height * s;
    size_t n = (size_t)W * H;
    if (n > g_high_cap) {
        uint32_t *nb = (uint32_t *)realloc(g_high, n * 4);
        if (!nb) return 0;
        g_high = nb;
        g_high_cap = n;
    }
    if (!render_at(rl, s, g_high)) return 0;
    reduce(rl, s, g_high, rgba);
    if (g_keep) { g_high_w = W; g_high_h = H; }
    return 1;
}

static int soft_render_high_in(pvr_backend *b, const pvr_rlist *rl, unsigned scale, uint32_t *rgba, uint32_t *high) {
    if (scale <= 1) return soft_render_in(b, rl, rgba);
    if (!render_at(rl, scale, high)) return 0;
    reduce(rl, scale, high, rgba);
    return 1;
}

static int soft_render(pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba) {
    SOFT_FP_ENTER(csr);
    int r = soft_render_in(b, rl, rgba);
    SOFT_FP_LEAVE(csr);
    return r;
}
static int soft_render_high(pvr_backend *b, const pvr_rlist *rl, unsigned scale, uint32_t *rgba, uint32_t *high) {
    SOFT_FP_ENTER(csr);
    int r = soft_render_high_in(b, rl, scale, rgba, high);
    SOFT_FP_LEAVE(csr);
    return r;
}

static pvr_backend g_soft = {"software", NULL, soft_render, soft_render_high};
pvr_backend *pvr_soft_backend(void) { return &g_soft; }
