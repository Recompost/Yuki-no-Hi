/* PowerVR2 (CLX2): Tile Accelerator input decoder, software renderer, frame
 * scan-out and the host window.
 *
 * Data flow:
 *   store queues / CH2 DMA -> TA FIFO (dma.c ta_fifo_input) -> pvr_ta_write()
 *     decodes parameters into a display list and returns the end-of-list
 *     ISTNRM bits (7 opaque, 8 opaque MV, 9 translucent, 10 translucent MV,
 *     21 punch-through).
 *   STARTRENDER (spg.c) -> pvr_start_render(): renders the decoded list plus
 *     the ISP_BACKGND_T background plane into VRAM at FB_W_SOF1 (FB_W_CTRL
 *     format; bit 24 of FB_W_SOF1 = texture target, for render-to-texture).
 *   vblank-in (spg.c) -> pvr_vblank(): scans out FB_R_SOF1/FB_R_SIZE/FB_R_CTRL,
 *     presents it in the window and optionally dumps it.
 *
 * The render list types are ported from IllbleedRecomp (MIT License,
 * Copyright (c) 2026 Illbleed Recompiled), native/include/ib/render_list.hpp;
 * see THIRD_PARTY_NOTICES.md.
 *
 * Environment:
 *   ILLBLEED_WINDOW=0          headless (no window)
 *   ILLBLEED_DUMP_FRAMES=dir   write every Nth scanned-out frame as BMP
 *   ILLBLEED_DUMP_EVERY=N      N for the above (default 30 vblanks)
 *   ILLBLEED_DUMP_FROM=a, ILLBLEED_DUMP_TO=b  only vblanks a..b (the dump's own numbering, the
 *                              frame_NNNNNN names; a loaded state carries its count on)
 *   ILLBLEED_PVR_LOG=n         log the first n renders (default 3), then every 600th
 *   ILLBLEED_PVR_THREADS=n     rasteriser threads (default: CPU count, max 16)
 *   ILLBLEED_TA_TRACE=n        log the first n TA global params / list resets
 *   ILLBLEED_RENDERER=auto|vulkan|software (soft)  backend, over the ini's renderer key (rendersel.h)
 *   ILLBLEED_VK_GUARD=1|0      the Vulkan start-up crash guard headless / off (default: with a window)
 *   ILLBLEED_TEST_VK_NO_SWAPCHAIN=1  tests: act as if the Vulkan swapchain cannot present
 *   ILLBLEED_SCALE=N           GPU internal resolution, N x native (default 2, 1..8; auto: from the output size)
 *   ILLBLEED_SOFT_SCALE=N      software renderer's internal resolution for the displayed picture
 *                              (default 1, 1..4; costs about N*N times the render time)
 *   ILLBLEED_AA=mode           off, msaa2, msaa4, msaa8, ssaa2 (default off; README "Display modes")
 *   ILLBLEED_OUTPUT_SIZE=WxH   output size for scale auto before the window exists / headless
 *                              (default: the window's client area, else the primary display's mode)
 *   ILLBLEED_PRESENT_FILTER=linear  bilinear blit also when shrinking (default: area filter)
 *   ILLBLEED_DISPLAY_MODE=m    windowed, borderless, exclusive (with ILLBLEED_FULLSCREEN_RESOLUTION
 *                              =WxH|desktop, ILLBLEED_FULLSCREEN_REFRESH=Hz|0; settings.c)
 *   ILLBLEED_VSYNC=1           FIFO presentation (default: mailbox/immediate, never blocks)
 *   ILLBLEED_DUMP_HIGH=1       with ILLBLEED_DUMP_FRAMES, also dump the GPU's high-res picture
 *   ILLBLEED_RLIST_DUMP=dir    save render lists (.rlist) for tests/test_gpu comparisons
 *   ILLBLEED_RLIST_EVERY=N     every Nth render for the above (default 60)
 *   ILLBLEED_GPU_DEVICE=i      Vulkan physical device index
 *   ILLBLEED_PRESENT=vulkan|d3d11|gdi  force a presenter (d3d11 / gdi: the software renderer)
 *   ILLBLEED_D3D11_DRIVER=hardware|warp  the Direct3D 11 presenter's device (default: hardware, else WARP)
 *   ILLBLEED_VK_PROFILE=1      log GPU render / presenter timings
 *   ILLBLEED_GPU_INFLIGHT=N    GPU renders that may be in flight before a render waits (1..6,
 *                              default 6; 1 = one at a time; pvr_display.c "Deferred renders")
 *   ILLBLEED_GPU_SYNC=1        wait for every GPU render at once (A/B)
 *   ILLBLEED_RTT_HIRES=0|1|crop  a texture that is one of our renders to texture, sampled
 *                              from that render's GPU picture (default: every game but
 *                              Illbleed); 0 = the native copy in VRAM (A/B); crop = 3D draws
 *                              too map the native picture's columns (pvr_display.c)
 *   ILLBLEED_RTT_LOG=N         log the first N draws sampled that way (pvr_vk.c rtt_apply)
 *   ILLBLEED_ASPECT=W:H        display aspect (default 4:3 = the original); e.g. 16:9, 16:10,
 *                              21:9, 32:9 or a number (1.7778), or auto (the output's own
 *                              aspect within 4:3..32:9; pvr_wide_auto).  Wider than 4:3 widens
 *                              the game's 3D projection (Ninja's _nj_scr_aspect_x_) and the
 *                              displayed picture; see "Widescreen" below
 *   ILLBLEED_OIT=0             sort autosorted translucent polygons per triangle instead of
 *                              per pixel (default 1: per pixel, as the hardware)
 *   ILLBLEED_OIT_ORDER=0       Vulkan: build the per-pixel lists even when every translucent
 *                              triangle is flat (default 1: such frames are drawn in the
 *                              per-pixel order with hardware blending, no lists)
 *   ILLBLEED_MODVOL=0          drop modifier volumes (default 1: applied; see "Modifier volumes")
 *   ILLBLEED_MV_LOG=n          log modifier volume use (triangles, instructions, affected
 *                              polygons, FPU_SHAD_SCALE) for the first n renders that have any
 *   ILLBLEED_PIPELINE_CACHE=f  Vulkan pipeline cache + warm-up list file (0: off; default
 *                              illbleed_pipelines.bin beside the exe, else %LOCALAPPDATA%)
 *   ILLBLEED_TEX_THREADS=n     texture decode threads for a frame's misses (default CPUs - 1,
 *                              at most 8; 1: decode inline)
 *   ILLBLEED_TEXDECODE=ref     decode textures with the per-texel reference decoder
 *   ILLBLEED_TEXHASH_CHECK=1   recompute every reused texture hash, report stale ones (a VRAM
 *                              writer that does not stamp its pages; sh4rt.h)
 *
 * Widescreen (ILLBLEED_ASPECT wider than 4:3; wide = aspect / (4/3)):
 *   - guest: pvr_display.c multiplies _nj_scr_aspect_x_ (0x8C1C8A98, set by the
 *     game's njSetAspect(1.0, 0.9) at start-up) by 1/wide at every vblank, so
 *     Ninja projects (and frustum-culls) a 3D view `wide` times as wide into
 *     the same 640 columns: 3D is squeezed horizontally by 1/wide.
 *   - policy: widescreen only shows more of what the engine projects (Hor+
 *     3D); no image or screen-space quad is ever scaled non-uniformly.
 *   - render list: each draw is classified as screen-space 2D or 3D
 *     (st.screen2d, pvr_rlist.c): a strip is 2D when all its vertices share
 *     one 1/w (exactly) and that 1/w is at least 0.5, or at least 0.05 with
 *     1000/(1/w) within 0.02 of an integer (the game's 2D layers sit at 1/w = 1/p for
 *     priorities p <= 20: HUD 1.106..1.115, glyphs of system text
 *     1.01473..1.01498, menus 10..12.7, title 2.0..10.006); everything else
 *     (3D, billboards) is 3D.  Camera-attached 3D (models at a fixed
 *     distance facing the camera: the story intro's name cards at 1/w 0.6667,
 *     a flashback's black frame at 0.9524) is projected, so squeezed like 3D,
 *     yet nearly flat: a strip whose 1/w differs between vertices by
 *     rounding only (relative spread > 0, <= 1e-4) is 3D, and so are the
 *     exact-flat strips of the same frame with the same list, texture word
 *     and 1/w within 1e-3 (otherwise such a card flips between 3D and a
 *     squeezed 2D on the frames where its corners round alike).  A full-width
 *     2D strip that is untextured with one colour at every vertex (a fade, a
 *     cover or a solid bar) is extended over the wide picture, in 2D-only
 *     frames too (an intro skip's full-screen white or black cover, with the
 *     flat-colour background plane extended behind it); textured or shaded
 *     full-screen quads (the title's backdrop picture and fog layers,
 *     vignettes) stay at 4:3.
 *   - screen-space frames (pvr_set_screen_frame): a screen the game draws
 *     entirely in screen space with depth-varying 1/w, without Ninja's
 *     projection (Illbleed's in-game map: its explored-area pieces are
 *     exact-flat at 1/w 0.222 and 0.223..0.234, at the same 640x480 positions
 *     at any aspect).  The 1/w test cannot tell those from 3D, so pvr_display.c
 *     flags the frame from the game's state, and if no strip of the render has
 *     perspective (1/w spread beyond rounding: the world still fading out
 *     after the state has turned to the map) every strip of it is 2D
 *     (full-width flat-colour ones still extended).
 *   - background plane (ISP_BACKGND_T): extended when untextured and one
 *     colour; otherwise drawn at 4:3 in the centre over opaque black at its
 *     depth across the whole width.
 *   - backends (frame.wide): the picture covers the logical columns
 *     -pad/scale .. w + pad/scale (pvr_wide_pad), 3D stretched by `wide` about
 *     the centre (undoing the squeeze), 2D at its native size, centred and
 *     scissored to the 4:3 area (a pillarbox inside the wide picture: 2D
 *     that the game draws past the screen edges, e.g. a sliding menu page,
 *     stays out of the side bars); user clips follow their draw.  The
 *     native picture written to VRAM (and render to texture) is the centre
 *     w x h of that, so it stays 640x480 and matches the 4:3 view.
 *   - presentation: the wide picture is kept beside VRAM, by framebuffer
 *     address with a hash of the VRAM written (pvr_display.c slots), and shown
 *     while the display scans out that framebuffer unchanged; CPU drawing over
 *     it falls back to the native scan-out.  Vulkan keeps it on the GPU; the
 *     software renderer (pvr_soft_high) in memory for the Direct3D 11 and GDI
 *     presenters, so every renderer shows the same composition at any aspect.
 */
#ifndef PVR_H
#define PVR_H

#include "sh4.h"

#ifdef __cplusplus
extern "C" {
#endif

/* list types (PCW bits 26:24) */
enum { PVR_LIST_OPAQUE = 0, PVR_LIST_OPAQUE_MV = 1, PVR_LIST_TRANS = 2, PVR_LIST_TRANS_MV = 3,
       PVR_LIST_PUNCH = 4 };

/* One vertex after colour resolution: z is 1/w as sent to the TA, colours ARGB8888. */
typedef struct {
    float x, y, z, u, v;
    uint32_t base, offset;
} pvr_vertex;

/* A triangle strip (a sprite is a 4-vertex strip A, B, D, C). The ISP word
 * already carries PCW bits 3:0 in bits 25:22 (texture, offset, Gouraud, UV16).
 * PCW bit 7 ("shadow") marks a polygon affected by modifier volumes; PCW
 * bit 6 ("volume") makes it carry two parameter sets: tsp2/tcw2 and, per
 * vertex, pvr_list.verts2 (same index as verts; x, y, z equal). */
typedef struct {
    uint32_t list, pcw, isp, tsp, tcw;
    uint32_t first, count;          /* range in pvr_list.verts */
    uint32_t clip_mode;             /* PCW user clip: 0/1 off, 2 inside, 3 outside */
    uint16_t clip[4];               /* user tile clip xmin, ymin, xmax, ymax (tiles) */
    uint32_t two;                   /* two parameter sets (PCW bit 6 on a polygon) */
    uint32_t tsp2, tcw2;            /* the second ("inside the volume") set */
} pvr_strip;

/* A modifier volume triangle (lists 1 and 3).  In a render list (pvr_rlist)
 * x/y/z are as for draws and culled marks a triangle that only ends its
 * volume (culled by its cull mode, or degenerate).  A volume is a run of
 * triangles of one list ending with a mode 1 (inside last: inclusion) or 2
 * (outside last: exclusion) triangle. */
typedef struct {
    float x[3], y[3], z[3];
    uint8_t list;                   /* 1 opaque modifier volume list, 3 translucent */
    uint8_t mode;                   /* volume instruction, ISP [31:29]: 0 normal, 1 inside last, 2 outside last */
    uint8_t cull;                   /* ISP [28:27] */
    uint8_t culled;                 /* render list: does not toggle */
} pvr_mvtri;

typedef struct {
    pvr_strip *strips;
    uint32_t nstrips, cap_strips;
    pvr_vertex *verts;
    uint32_t nverts, cap_verts;
    pvr_vertex *verts2;             /* second parameter set per vertex (NULL until a two-volume polygon) */
    uint32_t cap_verts2;
    pvr_mvtri *mv;                  /* modifier volume triangles, in submission order */
    uint32_t nmv, cap_mv;
    uint64_t modvol_tris;           /* modifier volume triangles received */
    uint64_t ignored;               /* units with nothing to do (vertex without header, reserved) */
    uint32_t list_ends[5];          /* end-of-list count per list type */
    uint32_t mv_pcw6;               /* modifier volume headers with PCW bit 6 (survey) */
} pvr_list;

typedef struct {
    uint32_t width, height, triangles, culled, unsupported, translucent, modvol_tris;
    uint32_t fb_addr, fb_mode;
    double ms;
} pvr_render_stats;

/* ---- TA (pvr_ta.c) ---- */
uint32_t pvr_ta_write(const uint32_t unit[8]);   /* one 32-byte unit; returns ISTNRM bits */
void pvr_ta_reset(void);                         /* TA_LIST_INIT / SOFTRESET: drop the list */
/* bytes of ISP/TSP parameters the console's TA would have stored since
 * pvr_ta_param_reset (TA_LIST_INIT): what TA_ITP_CURRENT advances by (spg.c).
 * Not in save states: 0 after a load until the next list */
uint64_t pvr_ta_param_bytes(void);
void pvr_ta_param_reset(void);
/* the console's render times for the list being built, in SH-4 cycles from
 * STARTRENDER: ISP done (ISTNRM bit 1) and TSP done (bit 2; bit 0 follows),
 * for a target of tiles_x x tiles_y tiles (a fitted model, pvr_ta.c); geometry 0:
 * from the tile count alone (D2, whose widescreen changes the list) */
void pvr_ta_render_times(uint32_t tiles_x, uint32_t tiles_y, int geometry, uint32_t *t_isp, uint32_t *t_tsp);
const pvr_list *pvr_ta_list(void);               /* the list being built */
void pvr_list_free(pvr_list *l);
/* YUV converter (TA FIFO 0x10800000-0x10FFFFFF): 4:2:0 macroblocks -> YUV422 texture */
void pvr_yuv_input(sh4_ctx *c, const uint8_t *data, uint32_t len);
void pvr_yuv_init(void);                         /* TA_YUV_TEX_BASE/CTRL written, or STARTRENDER */

/* ---- render list (pvr_rlist.c): backend-neutral frame description ----
 * Modelled on IllbleedRecomp's native/include/ib/render_list.hpp.  Triangles
 * are in draw order (background, opaque, punch-through, translucent), three
 * vertices each, wound so the signed area (x1-x0)(y2-y0)-(x2-x0)(y1-y0) is
 * positive, flat shading already resolved (all three take the last vertex's
 * colours).  Coordinates stay float screen space (a backend may scale them).
 *
 * Translucent ordering: when the ISP auto-sorts (ISP_FEED_CFG bit 0 = 0) and
 * per-pixel sorting is on (ILLBLEED_OIT, default), the translucent triangles
 * stay in submission order and frame.autosort = 1: the backend sorts them
 * per pixel (all list-2 fragments that pass a forced greater-or-equal depth
 * test against the opaque depth are blended farthest first, i.e. by
 * increasing 1/w, ties in submission order, each with its own blend
 * factors).  Otherwise frame.autosort = 0 and they are blended in list order
 * (sorted per triangle back to front by their nearest vertex for ILLBLEED_OIT=0,
 * submission order in presort mode). */
typedef struct {
    uint32_t width, height;        /* level 0 */
    uint32_t levels;               /* 1, or log2(width)+1 for mipmaps */
    uint32_t *texels;              /* ARGB8888, level 0 first, then 1/2, 1/4, ... */
    uint32_t level_off[12];        /* start of each level in texels; [levels] = total */
    uint64_t key;                  /* content identity (equal key = equal texels) */
    uint64_t last_use;             /* cache bookkeeping */
} pvr_texture;

typedef struct {
    uint8_t list;          /* 0 opaque, 2 translucent, 4 punch-through */
    uint8_t depth_mode;    /* 0 never .. 7 always: new <op> stored, larger 1/w is nearer */
    uint8_t depth_write, blend, src_factor, dst_factor;   /* blend instructions 0-7 */
    uint8_t textured, offset, use_alpha, ignore_tex_alpha;
    uint8_t shading;       /* texture/shading instruction 0-3 */
    uint8_t fog;           /* 0 table, 1 vertex, 2 none, 3 table mode 2 */
    uint8_t linear, clamp_u, clamp_v, flip_u, flip_v;
    uint8_t bumpmap;       /* texels hold S (R channel) and R (G channel) angles */
    uint8_t clip_mode;     /* 0 none, 2 draw inside clip, 3 draw outside clip */
    uint8_t screen2d;      /* screen-space 2D (widescreen keeps it at 4:3 size; see the top) */
    uint16_t clip[4];      /* pixels: x0, y0, x1, y1 (exclusive) */
    int32_t texture;       /* index in pvr_rlist.textures, -1 = none */
} pvr_draw_state;

/* Modifier volumes (see "Modifier volumes" below): mod says how a draw is
 * affected where its pixel is inside the volumes of its phase. */
enum { PVR_MOD_NONE = 0, PVR_MOD_SHADOW = 1, PVR_MOD_TWO = 2 };

typedef struct {
    pvr_draw_state st;
    uint32_t first, count; /* vertices, three per triangle */
    /* modifier volumes (render list version 3) */
    uint8_t mod;           /* PVR_MOD_*: SHADOW = colour scaled by frame.shadow_scale inside;
                              TWO = shaded inside with st2 and pvr_rlist.verts2 */
    uint8_t mod_pad[3];
    pvr_draw_state st2;    /* PVR_MOD_TWO: the inside parameter set (else zero) */
} pvr_draw;

typedef struct {
    uint32_t width, height;
    float alpha_ref;                       /* 0..255 */
    uint32_t fog_col_table, fog_col_vertex;  /* ARGB, A = 0xFF */
    float fog_density;
    uint16_t fog_table[128];
    uint32_t autosort;                     /* 1: translucent draws sorted per pixel by the backend */
    float wide;                            /* widescreen factor (aspect / (4/3)), 1 = 4:3 */
    uint32_t shadow_scale;                 /* FPU_SHAD_SCALE: [8] cheap shadow, [7:0] scale (version 3) */
    uint32_t hw;                           /* PVR_HW_*: the console's pixel rules in use (version 4) */
    uint32_t half_offset;                  /* HALF_OFFSET [2:0] (version 4; read with PVR_HW_HALF_OFFSET) */
} pvr_frame_params;

/* frame.hw: the console's pixel arithmetic, measured with probe discs 6-9 on
 * a Dreamcast (findings d2.md "final fix list").  The render list sets these
 * for every game but Illbleed (STILLBLEED is maintenance-only: its released
 * arithmetic stays, hw = 0); render list files older than version 4 load
 * with 0.  The software backend is the reference; pvr_gpu.frag / pvr_mv.frag
 * follow where a shader can. */
enum {
    /* fog: f = (hi * (64 - k) + lo * k) >> 6 between the table entry's bytes
     * (k: 6 fraction bits), out = (c * (256 - f) + F * f) >> 8 (f not
     * promoted: full fog keeps 1/256 of c); fog-only alpha (255 * f) >> 8 */
    PVR_HW_FOG = 1u << 0,
    /* texture shading on 8-bit values: modulate (t * c) >> 8; decal alpha
     * ((t * A) >> 8) + ((c * (256 - A)) >> 8) with A = t.a + (t.a == 255);
     * modulate alpha's alpha min(255, A(t.a) * A(c.a) >> 8); offset
     * min(255, rgb + o).  Bump maps keep the float arithmetic (unmeasured). */
    PVR_HW_SHADE = 1u << 1,
    /* blending on 8-bit values: factors 0, 256, A(other channel), 256 -
     * A(other), A(src.a), 256 - A(src.a), A(dst.a), 256 - A(dst.a) with
     * A(a) = a + (a == 255); out = min(255, ((src * Fs) >> 8) + ((dst * Fd)
     * >> 8)) per channel, alpha included */
    PVR_HW_BLEND = 1u << 2,
    /* point sampling: texel floor(u - 1/1024) (not below 0 for u >= 0): at
     * exact texel boundaries the lower texel */
    PVR_HW_POINT = 1u << 3,
    /* bilinear: texel coordinate u - 0.5 - 1/128, weights floor(frac * 32),
     * u pass then v pass, each (a * (32 - w) + b * w) >> 5 */
    PVR_HW_BILINEAR = 1u << 4,
    /* frame.half_offset (HALF_OFFSET): bit 0 coverage at the pixel centre,
     * else at its top-left corner; bit 1 the same for texture coordinates;
     * bit 2 bilinear texel centres at u - 0.5, else u.  7 (the boot value,
     * kept by D2 and Illbleed) is what the renderers always did. */
    PVR_HW_HALF_OFFSET = 1u << 5,
};

/* Modifier volumes.  Triangles of the opaque modifier volume list (1) act
 * on opaque and punch-through draws, those of the translucent one (3) on
 * translucent draws.  Per pixel, a volume's parity is the number of its
 * (not culled) triangles in front of the depth (strictly larger 1/w; drawn
 * with the 3D mapping), mod 2; volumes fold in submission order into the
 * pixel's "inside" flag, which starts 0: inclusion (mode 1) inside |= parity,
 * exclusion (mode 2) inside &= !parity.  The depth is the stored opaque
 * depth after all opaque and punch-through draws (the pixel's visible
 * fragment is affected when its draw has mod), or each translucent
 * fragment's own 1/w.  Inside: PVR_MOD_SHADOW scales R, G, B (the stored
 * 8-bit opaque colour: c * s >> 8; a translucent fragment's colour before
 * blending: c * s / 256), PVR_MOD_TWO shades with the second set (its blend
 * factors too).  Punch-through alpha tests use the first set. */
/* High-resolution render to texture (pvr_display.c, pvr_vk.c).  A texture
 * that is the picture of one of our own render-to-texture renders (FB_W_SOF1
 * bit 24), with nothing else written to that VRAM since, can be sampled from
 * the GPU picture of that render (its internal resolution, widescreen
 * columns included) instead of the native 16-bit copy in VRAM.  The render
 * list keeps, per texture, where its texels are in that render's target: */
#define PVR_RTT_MAX 2
typedef struct {
    int32_t id;                  /* the capture (0..PVR_RTT_MAX-1); -1: none, the texture as decoded */
    uint32_t serial;             /* the capture the GPU holds for it (pvr_vk_rtt_serial) */
    float x0, y0;                /* target pixel of texel (0, 0) */
    uint32_t tw, th;             /* the texture's size: target pixel = x0 + u * tw, y0 + v * th */
    uint16_t cx0, cy0, cx1, cy1; /* target pixels the render wrote: [cx0, cx1) x [cy0, cy1) */
    /* a 3D-mapped draw may use the whole wide picture: PVR_RTT_WIDE_FRAME
     * the render wrote its whole frame (any such draw); PVR_RTT_WIDE_CORNER
     * it wrote a part from the frame's corner (only a draw that covers the
     * frame: D2's final boss afterimage, [0,512)x[0,480) of 640x480; a
     * monitor in the 3D world keeps the native picture's columns) */
    uint8_t wide3d;
    uint8_t pad_[3];
} pvr_rtt_ref;
enum { PVR_RTT_WIDE_FRAME = 1, PVR_RTT_WIDE_CORNER = 2 };

typedef struct {
    pvr_frame_params frame;
    pvr_vertex *verts;
    uint32_t nverts, cap_verts;
    pvr_draw *draws;
    uint32_t ndraws, cap_draws;
    const pvr_texture **textures;          /* owned by the texture cache */
    uint32_t ntex, cap_tex;
    /* parallel to textures when has_rtt (else unused): pvr_rtt_ref */
    pvr_rtt_ref *rtt;
    uint32_t cap_rtt, has_rtt;
    /* statistics */
    uint32_t triangles, culled, unsupported, translucent_sorted;
    /* modifier volumes: verts2 parallels verts (NULL when no draw has PVR_MOD_TWO) */
    pvr_vertex *verts2;
    uint32_t cap_verts2;
    pvr_mvtri *mvtris;
    uint32_t nmvtris, cap_mvtris;
} pvr_rlist;

/* Build the frame's render list. regs: snapshot of 0x005F8000-0x005F9FFF
 * (0x800 words, index (addr-0x005F8000)/4); vram: 8 MiB in 64-bit-path
 * (texture) order, as memory.c stores it.  Textures come from a cache keyed
 * by content; they stay valid until the next build. */
void pvr_rlist_build(pvr_rlist *out, const pvr_list *l, const uint32_t *regs, const uint8_t *vram);
void pvr_rlist_free(pvr_rlist *rl);
void pvr_texcache_stats(uint64_t *decodes, uint32_t *entries, size_t *bytes);
/* Decodes the texture of (tsp, tcw) from vram into out (every mip level,
 * level 0 first; NULL: size only) with the render list's decoder, or with
 * the per-texel reference decoder when reference != 0 (test_texdecode
 * compares them); returns the texel count.  ILLBLEED_TEXDECODE=ref makes the
 * render list use the reference. */
uint32_t pvr_texture_decode(uint32_t tsp, uint32_t tcw, const uint32_t *regs, const uint8_t *vram, uint32_t *out,
                            int reference);
/* Settings the builder applies (defaults from ILLBLEED_ASPECT / ILLBLEED_OIT,
 * read on first use; the setters override them, e.g. for tests). */
float pvr_wide_factor(void);                 /* aspect / (4/3), >= 1; 1 = 4:3 */
void pvr_set_wide_factor(float wide);
/* Aspect "auto" (ILLBLEED_ASPECT=auto, the menu's Auto): the factor follows
 * the output, dm_auto_wide (display.h).  pvr_display.c passes the output
 * size: ILLBLEED_OUTPUT_SIZE (else the primary display's mode) at start-up,
 * then with a window its client area (the monitor's mode in fullscreen)
 * once it has held still for a few vblanks.  pvr_wide_auto_output returns 1
 * (and logs it) when the factor changed. */
int pvr_wide_auto(void);
void pvr_set_wide_auto(int on);
int pvr_wide_auto_output(int w, int h);
int pvr_oit_enabled(void);                   /* per-pixel translucency sorting */
void pvr_set_oit(int on);
int pvr_modvol_enabled(void);                /* modifier volumes (ILLBLEED_MODVOL=0: dropped) */
void pvr_set_modvol(int on);
/* The next builds are of a screen-space frame (see "Widescreen" above):
 * every strip is 2D, unless the render has perspective.  Only used when
 * wide > 1, so 4:3 output is unchanged. */
void pvr_set_screen_frame(int on);
/* The next builds are zoomed (D2's cutscene zoom, d2_wide.c): with wide > 1
 * every strip is 3D and the whole 4:3 picture is scaled by z about the
 * frame's centre (x by z / wide, which the backends' 3D stretch makes z);
 * what falls outside the wide picture is cut.  1 = off; nothing changes at
 * 4:3. */
void pvr_set_zoom(float z);
/* The next builds are pillarboxed (D2's rifle scope, d2_wide.c): with wide > 1
 * and no zoom, two opaque black quads cover everything outside the 4:3
 * centre, drawn last, in front of everything.  Nothing changes at 4:3. */
void pvr_set_pillar(int on);
/* Widescreen picture geometry: the columns added on each side of the native
 * w * scale ones (0 for wide <= 1).  A backend's large picture is
 * (w * scale + 2 * pad) x (h * scale); 2D maps native x to x * scale + pad,
 * 3D maps native x to x * (w * scale + 2 * pad) / w. */
uint32_t pvr_wide_pad(uint32_t w, float wide, unsigned scale);

/* Modifier volumes near the camera (pvr_rlist.c mv_nearclip): a game whose
 * projection clamps a vertex behind the camera to 1/w = 1e5 (Ninja's
 * njCnkModVertex) but keeps its true w may report it here: the vertex as sent
 * (screen x, y), its view X, Y such that x = X / w + 320 and y = Y / w + 240,
 * and its w (<= 1e-5).  The volume is then cut at the camera with that true
 * position instead of a reconstruction (D2's flashlight beam). */
void pvr_mv_note_clamped(float x, float y, double X, double Y, double w);

/* Backend: executes a render list into RGBA8 pixels (byte order R, G, B, A,
 * i.e. 0xAABBGGRR as uint32), frame.width x frame.height.  Returns 0 if it
 * could not run.  render_high (optional, may be NULL) draws at scale x the
 * size: rgba gets the native-size pixels, high the large picture
 * ((w * scale + 2 * pvr_wide_pad) x h * scale with frame.wide > 1; then rgba
 * is its centre, reduced).  Both honour frame.autosort and frame.wide. */
typedef struct pvr_backend {
    const char *name;
    void *user;
    int (*render)(struct pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba);
    int (*render_high)(struct pvr_backend *b, const pvr_rlist *rl, unsigned scale, uint32_t *rgba,
                       uint32_t *high);
    /* optional (may be NULL): render_async submits and returns 2 with the
     * work in flight (rgba, rl and the backend's resources stay in use until
     * finish), 1 when it completed at once, 0 on failure; finish waits and
     * fills rgba (0 = failed).  Any other call finishes a pending render
     * first. */
    int (*render_async)(struct pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba);
    int (*finish)(struct pvr_backend *b);
} pvr_backend;

/* software rasteriser (pvr_soft.c), the reference backend */
pvr_backend *pvr_soft_backend(void);
void pvr_soft_set_threads(int n);
/* The displayed picture (pvr_display.c's software slots): with keep on, a
 * render draws at pvr_soft_scale() x (ILLBLEED_SOFT_SCALE, 1..4, default 1)
 * and keeps its whole picture, widescreen columns included ((w * scale + 2 *
 * pvr_wide_pad) x h * scale, RGBA8 as render's), until the next render;
 * pvr_soft_high returns it, or NULL when the last render kept none (keep off,
 * or the picture is the native one: 4:3 at 1x).  The native picture the
 * render returns is its centre, box-reduced (at 1x the same pixels as
 * without keep).  pvr_display.c sets keep for framebuffer targets only. */
void pvr_soft_set_keep(int on);
void pvr_soft_set_scale(unsigned scale);
unsigned pvr_soft_scale(void);
const uint32_t *pvr_soft_high(uint32_t *w, uint32_t *h);
void pvr_soft_high_geom(unsigned *scale, uint32_t *pad);   /* its scale and widescreen columns per side */

/* Vulkan backend (pvr_vk.c): renders at pvr_vk_scale() x the native size
 * into one of PVR_VK_SLOTS colour images that stay on the GPU (for
 * presentation); render() returns the box-reduced native picture.
 * pvr_vk_backend() initialises on first call and returns NULL without a
 * usable Vulkan 1.3 device (vulkan-1.dll is loaded at run time). */
enum { PVR_VK_SLOTS = 4, PVR_VK_SCRATCH = 3 };
pvr_backend *pvr_vk_backend(void);
/* deferred renders (render_async) in flight at most; pvr_display.c lets
 * fewer run ahead (ILLBLEED_GPU_INFLIGHT) */
#define PVR_VK_INFLIGHT_MAX 12
int pvr_vk_pending(void);                    /* deferred renders in flight */
int pvr_vk_unfinished(void);                 /* ... of them the GPU has not finished yet (fences not signalled) */
int pvr_vk_finish(void);                     /* waits for the oldest and completes it (1 = ok or none) */
const char *pvr_vk_device_name(void);
/* 1..8, or 0 = auto: dm_auto_scale (display.h) of the output size given to
 * pvr_vk_set_output and the frame's aspect */
void pvr_vk_set_scale(unsigned scale);
/* the scale renders use (auto resolved for the last frame's aspect), without SSAA */
unsigned pvr_vk_scale(void);
unsigned pvr_vk_scale_setting(void);         /* 0 = auto */
void pvr_vk_set_output(uint32_t w, uint32_t h);   /* the presented picture's output size (auto scale) */
/* anti-aliasing (AA_* in display.h): MSAA sample count clamped to what the
 * device supports for every attachment it needs, SSAA 2x = twice the scale
 * (clamped to the image size limit); pvr_vk_aa_status says what is in effect */
void pvr_vk_set_aa(int aa);
const char *pvr_vk_aa_status(void);
void pvr_vk_set_vsync(int on);               /* FIFO presentation from the next swapchain */
void pvr_vk_select_slot(int slot);           /* the image the next render draws into */
int pvr_vk_dither_selftest(int mode, unsigned scale, uint32_t pad);   /* test_gpu --present */
void pvr_vk_slot_dither(int si, int mode);   /* slot si's render: pvr_present_dither_mode (the dither option) */
/* autosort frames whose translucent triangles are all flat (one 1/w each):
 * 1 (default; ILLBLEED_OIT_ORDER=0 turns it off) draws them in the per-pixel
 * order with hardware blending, 0 always builds the per-pixel lists */
void pvr_vk_set_tr_order(int on);
uint64_t pvr_vk_tr_order_frames(void);       /* frames drawn that way so far */
/* per-pixel list growth (test_gpu --oit-grow): the next translucent frame
 * grows the fragment buffer to `frags` (as the 3/4-full grow-ahead does);
 * its capacity; the growths so far: buffers retired (freed off the render
 * thread), how many the worker has freed, growths that took the wait-and-free
 * path, the render thread's time of the last growth and the worker's longest
 * free; pvr_vk_retire_flush frees every retired buffer before it returns */
void pvr_vk_test_oit_grow(uint32_t frags);
uint32_t pvr_vk_oit_capacity(void);
typedef struct {
    unsigned retired, freed, fallbacks;
    double last_switch_ms, max_free_ms;
    unsigned held_max;        /* the most retired buffers held (done with, not yet freed) at once */
    unsigned alloc_flushes;   /* times the held ones were freed at once because an allocation failed */
    unsigned unheld;          /* retired with no render in flight: to the worker at once, never held */
    unsigned held_now;        /* retired buffers held now (done with, waiting for a quiet moment) */
    double held_now_mib;      /* their size */
} pvr_vk_retire_stats;
void pvr_vk_get_retire_stats(pvr_vk_retire_stats *s);
void pvr_vk_retire_flush(void);
/* a quiet moment (the game paused): the retired buffers held since their
 * growth are freed on the worker now (pvr_vk.c "Held until a quiet moment") */
void pvr_vk_retire_quiet(void);
/* overflow redraws (test_gpu --oit-redo): the next n renders with per-pixel
 * lists are treated as overflowed when they complete (no growth needed: each
 * is only drawn again); the redraws so far and how many of them went into
 * the scratch slot (a later render in flight drew into its own slot) */
void pvr_vk_test_oit_overflow(unsigned n);
/* tests: 32-byte list fragments in every frame (frames with PVR_HW_BLEND use
 * 16-byte ones); the fragments and the longest list of the last completed
 * render that used per-pixel lists */
void pvr_vk_test_oit_full(int on);
void pvr_vk_last_lists(uint32_t *frags, uint32_t *longest);
void pvr_vk_test_redo_stats(unsigned *redos, unsigned *into_scratch);
float pvr_vk_slot_wide(int slot);            /* its width over the 4:3 width (widescreen; 1 = 4:3) */
/* the slot's high-resolution picture as RGBA8 (*rgba reallocated) */
int pvr_vk_read_slot(int slot, uint32_t **rgba, uint32_t *w, uint32_t *h);
int pvr_vk_slot_size(int slot, uint32_t *w, uint32_t *h);   /* its size, without reading it */
/* ... reduced to w x h (at most the slot's size) with the presenter's area filter */
int pvr_vk_read_slot_scaled(int slot, uint32_t **rgba, uint32_t w, uint32_t h);
/* ... and with the display gamma after it, as the presenter shows it
 * (gamma_x100 < 0: the one in effect; 100: the same as _scaled).  Bug-report
 * screenshots use the raw _scaled / read_slot; frame dumps' _out.bmp this */
int pvr_vk_read_slot_presented(int slot, uint32_t **rgba, uint32_t w, uint32_t h, int gamma_x100);
/* test_gpu --present: the gamma pass on every 8-bit value against
 * hostopt_gamma_lut (forced at 100 too); wrong values, -1 if it cannot run */
int pvr_vk_gamma_selftest(int gamma_x100);
/* Present slot `slot` (>= 0) or else the 0xAARRGGBB picture argb (w x h) in
 * the window, letterboxed to `aspect`; never waits for the display.  Returns
 * 0 if Vulkan cannot present to this window (use GDI). */
int pvr_vk_present(void *hwnd, int slot, const uint32_t *argb, int w, int h, float aspect, int vsync);
/* the picture strip's numbers for the next pvr_vk_present (picstrip.h): the
 * guest vblank, the guest render it shows (0: none) and its slot */
void pvr_vk_present_tag(uint64_t vblank, uint64_t render, int slot);
/* test_gpu --present: the strip's GPU reduction and readback on a w x h
 * picture; wrong pixels, -1 if it cannot run (picstrip_test_reset first) */
int pvr_vk_strip_selftest(uint32_t w, uint32_t h);
void pvr_vk_window_resized(void);
/* 1: the swapchain tells the driver not to use full-screen exclusive
 * (display.h dm_fse_disallow; the default), 0: the driver's choice.  A change
 * makes the swapchain again.  Call before pvr_vk_present. */
void pvr_vk_set_fse_disallow(int on);
/* After a pause (pvr_display.c), before guest time resumes: GPU work of its
 * own, timed batch by batch, until the GPU runs at the speed it had before
 * the pause or budget_ms is spent (idle clocks made the first renders after
 * a long Settings visit 25-56 ms).  tick (may be NULL) is called about every
 * 50 ms meanwhile; out gets a one-line summary.  Host-only.  Returns the
 * batches run (0: not run). */
int pvr_vk_warm_up(double budget_ms, void (*tick)(void), char *out, size_t cap);
/* A state load (savestate.c, on the emulation thread): while the pipeline
 * cache's start-up warm-up (every pipeline an earlier run listed) is still
 * building, wait for it, at most about 2 s, so the loaded scene does not
 * build its pipelines in play; logged.  Nothing once it has finished, or
 * without Vulkan. */
void pvr_vk_warmup_wait(void);
/* `<exe> --build-pipelines` (main.c; setup runs it at install): opens the
 * Vulkan device headless, lists every pipeline the renderer can ask for
 * (pvr_vk.c pc_list_all; the MSAA ones at ILLBLEED_AA's sample count, msaa4
 * when unset), builds them all through the pipeline cache and writes the
 * file (illbleed_pipelines.bin beside the exe, or ILLBLEED_PIPELINE_CACHE).
 * No game runs.  out gets a one-line summary.  Returns 0 when every listed
 * pipeline was built and the file written, 1 when some were not, 2 without
 * a Vulkan device, 3 without a cache file. */
int pvr_vk_build_pipelines(char *out, size_t cap);

/* Direct3D 11 presenter (pvr_d3d11.c): the picture argb (0xAARRGGBB,
 * w x h; NULL: the last one again, e.g. WM_PAINT) letterboxed to `aspect` in
 * the window, with the overlay layer; never waits for the display.  Returns
 * 0 when D3D11 cannot present to this window (use GDI). */
int pvr_d3d11_present(void *hwnd, const uint32_t *argb, int w, int h, float aspect, int vsync);
void pvr_d3d11_resized(void);
const char *pvr_d3d11_device(void);          /* "<adapter>, hardware|WARP, feature level 11_1"; "" if none */
/* runtime/tests/test_d3d11: on a hidden window (never shown) of cw x ch with a
 * hardware (warp 0) or WARP device, one frame as presented (layer: a
 * premultiplied cw x ch overlay or NULL) read back into out (cw x ch,
 * 0xAARRGGBB); dev gets the device's description.  1 on success. */
int pvr_d3d11_selftest(int warp, int cw, int ch, const uint32_t *argb, int w, int h, float aspect, int gamma,
                       const uint32_t *layer, uint32_t *out, char *dev, size_t cap);

/* What pvr_display.c chose (rendersel.h): the Vulkan renderer in use (never
 * initialises Vulkan, unlike pvr_vk_backend), the reason (RSEL_*), the
 * presenter (PRESENT_*: 0 not yet known) and one line for logs, Settings
 * and bug reports ("Direct3D 11 (NVIDIA ..., hardware, feature level 11_1)") */
int pvr_renderer_is_vulkan(void);
int pvr_renderer_why(void);
int pvr_presenter(void);
const char *pvr_presenter_text(void);

/* render list files (pvr_rlist_io.c), for offline backend comparisons */
int pvr_rlist_save(const pvr_rlist *rl, const char *path);
int pvr_rlist_load(pvr_rlist *rl, const char *path);   /* free with pvr_rlist_free_loaded */
void pvr_rlist_free_loaded(pvr_rlist *rl);

/* ---- renderer glue (pvr_render.c) ---- */
/* Render a decoded list with the given backend (NULL = software) and write
 * the frame into VRAM per FB_W_*. */
void pvr_render(const pvr_list *l, const uint32_t *regs, uint8_t *vram, pvr_backend *be,
                pvr_render_stats *st);
/* the same in two halves: begin returns 1 when the backend took the render
 * asynchronously (allow_defer and render_async), and end must then be called
 * (before anything reads or writes the target in VRAM).  Up to
 * PVR_VK_INFLIGHT_MAX renders can be begun before their ends; each end
 * completes the oldest (regs: the registers that render began with), so
 * pictures reach VRAM in order.  A render begun synchronously with others
 * in flight completes those first (pvr_render_sync). */
int pvr_render_begin(const pvr_list *l, const uint32_t *regs, uint8_t *vram, pvr_backend *be, pvr_render_stats *st,
                     int allow_defer);
int pvr_render_end(const uint32_t *regs, uint8_t *vram);
int pvr_render_in_flight(void);                  /* begun, not yet ended */
/* pvr_display.c: completes every deferred render in flight, oldest first
 * (cheap when none).  pvr_render_pending: how many; [lo, hi): the 64-bit-path
 * VRAM offsets they may write, all of them together (0 = none pending) */
void pvr_render_sync(void);
extern int pvr_render_pending;
extern uint32_t pvr_render_pending_lo, pvr_render_pending_hi;
/* an access to 64-bit-path VRAM offsets [o0, o1] (phys: the address, for its
 * bank) inside [lo, hi): completes the renders in flight if one of them
 * writes there (memory.c) */
void pvr_render_pending_access(uint32_t phys, uint32_t o0, uint32_t o1);
/* pvr_rlist.c, before the render list build reads VRAM [lo, hi) (64-bit-path
 * offsets: textures, the background plane): renders in flight that write
 * there are completed first (pvr_display.c) */
void pvr_render_pending_read(uint32_t lo, uint32_t hi);
/* pvr_rlist.c, for a texture of the live VRAM (after the read above): 1 and
 * *out when it is the picture of a completed render to texture whose GPU
 * picture can stand in for it (pvr_rtt_ref; ILLBLEED_RTT_HIRES).  start: its
 * 64-bit-path offset; fmt: the texture format; linear: not twiddled, no VQ,
 * no mipmaps; stride: texels per row; tw, th: its size.  pvr_rtt_live: any
 * render's picture is held (else no need to ask). */
extern int pvr_rtt_live;
int pvr_rtt_lookup(uint32_t start, uint32_t fmt, int linear, uint32_t stride, uint32_t tw, uint32_t th,
                   pvr_rtt_ref *out);
/* 1: start is in such a picture, written from its frame's corner (so its GPU
 * picture holds the widescreen columns) and unwritten since: a full-frame 2D
 * copy of it is stretched with the world in widescreen (pvr_rlist.c).  Only
 * when that draw will sample the GPU picture (code review D2-3 #3): fmt /
 * linear / stride / tw / th as for pvr_rtt_lookup, [u0,u1] x [v0,v1] the
 * draw's texture coordinates within an eighth of what was written, and the
 * picture taken at widescreen factor wide (this frame's) */
int pvr_rtt_wide_copy(uint32_t start, uint32_t fmt, int linear, uint32_t stride, uint32_t tw, uint32_t th, float u0,
                      float u1, float v0, float v1, float wide);
/* pvr_rlist.c: draw dr of rl, in a widescreen picture (wide), maps its render
 * to texture r onto the capture's whole width: r's render wrote its whole
 * frame (PVR_RTT_WIDE_FRAME), or a part from the corner (PVR_RTT_WIDE_CORNER)
 * and the draw covers the frame (a full-frame copy back, as D2's final boss
 * afterimage; a surface in the 3D world is not: code review D2-3 #2) */
int pvr_rtt_wide_draw(const pvr_rlist *rl, const pvr_draw *dr, const pvr_rtt_ref *r, int wide);
/* pvr_vk.c: the next render (pvr_vk_select_slot's) also keeps its picture as
 * capture id (-1: no); captures recorded into id so far (0: none) */
void pvr_vk_select_rtt(int id);
uint32_t pvr_vk_rtt_serial(int id);
/* counts for the exit line: textures sampled from captures, draws remapped,
 * textures left as decoded because a draw sampled outside what the render
 * wrote / used them as a second parameter set / found no capture */
typedef struct { uint64_t textures, draws, outside, second, missing; } pvr_vk_rtt_stats;
void pvr_vk_get_rtt_stats(pvr_vk_rtt_stats *s);
const pvr_rlist *pvr_render_last_rlist(void);    /* the list pvr_render last built */
/* the dither option (hostopt.h dither; pvr_render.c): the 16-bit pack mode
 * (0..3) when FB_W_CTRL asks for the console's dither and the game is not
 * Illbleed, else -1; pvr_present_dither applies it to a presented 0xAARRGGBB
 * picture rendered at `scale` with `pad` widescreen columns each side */
int pvr_present_dither_mode(uint32_t fb_w_ctrl);
void pvr_present_dither(uint32_t *argb, uint32_t w, uint32_t h, unsigned scale, uint32_t pad, int mode);/* write RGBA8 pixels (w x h) to VRAM per FB_W_CTRL/SOF1/LINESTRIDE/X_CLIP/Y_CLIP */
void pvr_write_framebuffer(const uint32_t *regs, uint8_t *vram, const uint32_t *rgba, uint32_t w,
                           uint32_t h);
/* 8 MiB, 1 for every VRAM byte (64-bit-path order) pvr_write_framebuffer has
 * written, or NULL (kept only when ILLBLEED_HASH_* or ILLBLEED_INPUT_SCRIPT is
 * set; runtime/src/statehash.c) */
const uint8_t *pvr_fb_written_mask(void);
/* Displayed framebuffer as 0xAARRGGBB (A = 0xFF); returns 0 if output is off.
 * *pixels is (re)allocated by the callee. */
int pvr_scanout(const uint32_t *regs, const uint8_t *vram, int odd, uint32_t **pixels,
                int *w, int *h);
/* VRAM offset (64-bit-path storage) of a 32-bit-path (framebuffer) address */
uint32_t pvr_vram32_off(uint32_t a);
static inline uint32_t pvr_v32(uint32_t a) {   /* the same, inline */
    a &= 0x7FFFFFu;
    return ((a & 0x3FFFFCu) << 1) | ((a & 0x400000u) ? 4u : 0u) | (a & 3u);
}
/* scan-out geometry (pvr_render.c): 0 when video is off or the size is odd */
typedef struct { uint32_t addr; int width, height, modulus, bpp; uint32_t depth, concat; } pvr_scan_geom;
int pvr_scanout_geom(const uint32_t *regs, int odd, pvr_scan_geom *g);

/* ---- device glue (pvr_display.c) ---- */
void pvr_init(sh4_ctx *c);                       /* called from spg_init */
void pvr_start_render(sh4_ctx *c);               /* STARTRENDER */
void pvr_vblank(sh4_ctx *c, int odd);            /* vblank-in: scan-out, window, dumps */
void pvr_snapshot_regs(uint32_t *regs);          /* 0x800 words from the register file */
int pvr_write_bmp(const char *path, const uint32_t *argb, int w, int h);

#ifdef __cplusplus
}
#endif
#endif
