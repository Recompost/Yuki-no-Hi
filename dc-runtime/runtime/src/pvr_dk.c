/* pvr_dk.c -- deko3d on the Switch (docs/PORTABILITY.md, step 6).
 *
 * The presenter (6a): the scanned-out picture (0xAARRGGBB) is copied into a
 * CPU-visible buffer, from there into a BGRA8 image by the copy engine, and
 * the 2D engine scales it (linear filter, 4:3, centred, black bars) into the
 * swapchain's RGBA8 image, presented at the next vsync.  The swapchain is
 * 1920x1080 docked and 1280x720 handheld, made again when the operation mode
 * changes.
 *
 * The renderer (6c, pvr_vk.c's non-MSAA path without per-pixel lists or
 * modifier volumes): a render list drawn at native size into an RGBA8 target
 * with a 32-bit float depth buffer (cleared to 0: 1/w larger = nearer), the
 * same shaders as Vulkan (tools/gen_dksh.py), the same vertex layout, push
 * constants (uniform buffer 0, updated in the command stream), frame uniform
 * buffer (1), samplers (point / linear x repeat / mirror / clamp per axis)
 * and textures (BGRA8, the render list's levels, cached by content key).
 * Translucent draws blend in list order (per-pixel sorting is 6d); frames
 * with modifier volumes draw without them.  Synchronous: submitted, waited
 * for and read back.
 *
 * Check mode (ILLBLEED_DK_CHECK=n): every n-th render the software
 * renderer's picture is compared with this one's (pvr_render.c), and the
 * difference is logged; with ILLBLEED_DUMP_FRAMES both are written there.
 *
 * One device, queue and command buffer; every use waits for the previous
 * submission first. */
#ifdef __SWITCH__
#include <switch.h>
#include <deko3d.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pvr.h"
#include "pvr_dk.h"
#include "pvr_dk_dksh.h"

#define NUM_SC 2
#define CMDMEM_SIZE (4u << 20)
#define ALIGN_UP(v, a) (((v) + (a) - 1) & ~((uint64_t)(a) - 1))

static struct {
    int state;   /* 0 not made, 1 ready, -1 failed */
    DkDevice dev;
    DkQueue queue;
    DkMemBlock cmdmem;
    DkCmdBuf cmd;
    DkFence fence;
    int fence_used;
} D;

static void dk_debug(void *user, const char *context, DkResult result, const char *message) {
    (void)user;
    fprintf(stderr, "[dk] %s: %s (result %d)\n", context, message, (int)result);
}

static DkMemBlock memblock(uint32_t size, uint32_t flags) {
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, D.dev, (uint32_t)ALIGN_UP(size, DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    return dkMemBlockCreate(&m);
}

/* the previous submission done; a wait over 5 s is logged (once) and given up */
static void wait_idle(void) {
    if (D.fence_used) {
        DkResult r = dkFenceWait(&D.fence, 5000000000ll);
        if (r != DkResult_Success) {
            static int warned;
            if (!warned++) {
                fprintf(stderr, "[dk] fence wait: result %d after 5 s (the GPU did not finish)\n", (int)r);
                fflush(stderr);
            }
        }
        D.fence_used = 0;
    }
}

#define DK_STEP(s) do { if (getenv("ILLBLEED_DK_TRACE")) { fprintf(stderr, "[dk] %s\n", s); fflush(stderr); } } while (0)

/* the command buffer, emptied (the previous submission done) */
static DkCmdBuf cmd_begin(void) {
    wait_idle();
    dkCmdBufClear(D.cmd);
    dkCmdBufAddMemory(D.cmd, D.cmdmem, 0, CMDMEM_SIZE);
    return D.cmd;
}

static void cmd_submit(void) {
    dkCmdBufSignalFence(D.cmd, &D.fence, false);
    dkQueueSubmitCommands(D.queue, dkCmdBufFinishList(D.cmd));
    dkQueueFlush(D.queue);   /* submitted lists reach the GPU only when flushed (presenting flushes too) */
    D.fence_used = 1;
}

static int device_ready(void) {
    if (D.state) return D.state > 0;
    D.state = -1;
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.cbDebug = dk_debug;
    D.dev = dkDeviceCreate(&dm);
    if (!D.dev) return 0;
    D.cmdmem = memblock(CMDMEM_SIZE, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    DkCmdBufMaker cm;
    dkCmdBufMakerDefaults(&cm, D.dev);
    D.cmd = D.cmdmem ? dkCmdBufCreate(&cm) : NULL;
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, D.dev);
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_Compute;
    D.queue = D.cmd ? dkQueueCreate(&qm) : NULL;
    if (!D.queue) return 0;
    D.state = 1;
    return 1;
}

/* ======================================================================
 * Presenter
 * ==================================================================== */
static struct {
    int state;   /* 0 not made, 1 ready, -1 failed */
    DkMemBlock scmem;
    DkImage sc_img[NUM_SC];
    DkSwapchain sc;
    uint32_t out_w, out_h;
    DkMemBlock upmem, srcmem;
    DkImage src;
    uint32_t src_w, src_h, up_size;
} P;

static void swapchain_free(void) {
    if (P.sc) {
        wait_idle();
        dkQueueWaitIdle(D.queue);
        dkSwapchainDestroy(P.sc);
        P.sc = NULL;
    }
    if (P.scmem) {
        dkMemBlockDestroy(P.scmem);
        P.scmem = NULL;
    }
}

static int swapchain_make(uint32_t w, uint32_t h) {
    swapchain_free();
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, D.dev);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine |
               DkImageFlags_HwCompression;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    uint64_t size = ALIGN_UP(dkImageLayoutGetSize(&layout), dkImageLayoutGetAlignment(&layout));
    P.scmem = memblock((uint32_t)(size * NUM_SC), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!P.scmem) return 0;
    const DkImage *imgs[NUM_SC];
    for (int i = 0; i < NUM_SC; i++) {
        dkImageInitialize(&P.sc_img[i], &layout, P.scmem, (uint32_t)(size * i));
        imgs[i] = &P.sc_img[i];
    }
    NWindow *win = nwindowGetDefault();
    nwindowSetDimensions(win, w, h);
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, D.dev, win, imgs, NUM_SC);
    P.sc = dkSwapchainCreate(&sm);
    if (!P.sc) return 0;
    P.out_w = w;
    P.out_h = h;
    fprintf(stderr, "[dk] swapchain %ux%u (%s)\n", w, h, w == 1920 ? "docked" : "handheld");
    return 1;
}

static int src_make(uint32_t w, uint32_t h) {
    if (P.srcmem && P.src_w == w && P.src_h == h) return 1;
    wait_idle();
    if (P.srcmem) dkMemBlockDestroy(P.srcmem);
    if (P.upmem) dkMemBlockDestroy(P.upmem);
    P.srcmem = P.upmem = NULL;
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, D.dev);
    lm.flags = DkImageFlags_Usage2DEngine;
    lm.format = DkImageFormat_BGRA8_Unorm;   /* 0xAARRGGBB in memory: B, G, R, A */
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    P.srcmem = memblock((uint32_t)ALIGN_UP(dkImageLayoutGetSize(&layout), dkImageLayoutGetAlignment(&layout)),
                        DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    P.up_size = w * h * 4;
    P.upmem = memblock(P.up_size, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
    if (!P.srcmem || !P.upmem) return 0;
    dkImageInitialize(&P.src, &layout, P.srcmem, 0);
    P.src_w = w;
    P.src_h = h;
    return 1;
}

static uint32_t want_height(void) {
    return appletGetOperationMode() == AppletOperationMode_Console ? 1080 : 720;
}

int pvr_dk_present(const uint32_t *argb, int w, int h) {
    if (P.state == 0) {
        uint32_t oh = want_height();
        P.state = device_ready() && swapchain_make(oh == 1080 ? 1920 : 1280, oh) ? 1 : -1;
        fprintf(stderr, "[dk] presenter: %s\n", P.state > 0 ? "deko3d" : "failed (the libnx framebuffer instead)");
    }
    if (P.state < 0) return 0;
    if (!argb || w <= 0 || h <= 0) return 1;
    uint32_t oh = want_height();
    if (oh != P.out_h && !swapchain_make(oh == 1080 ? 1920 : 1280, oh)) {   /* docked <-> handheld */
        P.state = -1;
        return 0;
    }
    if (!src_make((uint32_t)w, (uint32_t)h)) {
        P.state = -1;
        return 0;
    }
    DkCmdBuf cmd = cmd_begin();   /* the buffer and the command memory are free again */
    memcpy(dkMemBlockGetCpuAddr(P.upmem), argb, P.up_size);
    dkMemBlockFlushCpuCache(P.upmem, 0, P.up_size);
    int slot = dkQueueAcquireImage(D.queue, P.sc);
    DkImageView src_view, dst_view;
    dkImageViewDefaults(&src_view, &P.src);
    dkImageViewDefaults(&dst_view, &P.sc_img[slot]);
    DkCopyBuf cb = {dkMemBlockGetGpuAddr(P.upmem), 0, 0};
    DkImageRect sr = {0, 0, 0, (uint32_t)w, (uint32_t)h, 1};
    dkCmdBufCopyBufferToImage(cmd, &cb, &src_view, &sr, 0);
    /* 4:3 at the output height, centred; the bars cleared black */
    uint32_t dw = P.out_h * 4 / 3, x0 = (P.out_w - dw) / 2;
    dkCmdBufBindRenderTarget(cmd, &dst_view, NULL);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.f, 0.f, 0.f, 1.f);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
    DkImageRect dr = {x0, 0, 0, dw, P.out_h, 1};
    dkCmdBufBlitImage(cmd, &src_view, &sr, &dst_view, &dr, DkBlitFlag_FilterLinear | DkBlitFlag_ModeBlit, 0);
    cmd_submit();
    dkQueuePresentImage(D.queue, P.sc, slot);
    return 1;
}

/* ======================================================================
 * Renderer
 * ==================================================================== */
/* the vertex layout of pvr_gpu.vert (pvr_vk.c gpu_vtx without the second set) */
typedef struct { float x, y, depth, w, z, u, v; uint32_t base, offset; } dk_vtx;
static inline uint32_t argb_to_rgba(uint32_t c) { return (c & 0xFF00FF00u) | ((c >> 16) & 0xFFu) | ((c & 0xFFu) << 16); }
/* push constants (uniform buffer 0) and the frame (uniform buffer 1), std140 */
typedef struct { float view[4]; float clip[4]; uint32_t flags, blend, flags2, mv; } dk_push;
typedef struct {
    float fog_col_table[4], fog_col_vertex[4];
    float fog_density, alpha_ref, lod_bias, scale;
    uint32_t fog_table[128];
} dk_frame;

#define MAX_TEX 2048        /* textures kept (image descriptors 1..); 0 is white */
#define NUM_SMP 18          /* point 0-8, linear 9-17: + wrap u * 3 + wrap v */
#define TEX_SLOTS 4096      /* the key -> texture table (open addressing) */

typedef struct {
    uint64_t key;
    DkMemBlock mem;
    DkImage img;
    uint32_t desc;   /* image descriptor index */
    int used;
} dk_tex;

static struct {
    int state;
    DkMemBlock codemem;
    DkShader vs, fs;
    DkMemBlock descmem;   /* image descriptors [MAX_TEX + 1], then sampler descriptors [NUM_SMP] */
    DkMemBlock ubomem;    /* push (256), frame (1024) */
    DkMemBlock vtxmem, stagemem, readmem;
    uint32_t vtx_cap, stage_cap, read_cap;
    DkMemBlock rtmem;     /* colour + depth */
    DkImage color, depth;
    uint32_t rt_w, rt_h;
    DkMemBlock whitemem;
    DkImage white;
    dk_tex tex[TEX_SLOTS];
    uint32_t ntex, next_desc;
} R;

#define UBO_PUSH 0
#define UBO_FRAME 256
#define UBO_SIZE 2048

typedef struct { uint32_t magic, header_sz, control_sz, code_sz, programs_off, num_programs; } dksh_header;

/* a .dksh (pvr_dk_dksh.h): the control part stays where it is, the code is
 * copied into the code block at *at */
static int shader_load(DkShader *sh, const uint8_t *dksh, uint32_t *at) {
    const dksh_header *h = (const dksh_header *)dksh;
    if (h->magic != 0x48534B44u) return 0;   /* "DKSH" */
    uint32_t off = (uint32_t)ALIGN_UP(*at, DK_SHADER_CODE_ALIGNMENT);
    memcpy((uint8_t *)dkMemBlockGetCpuAddr(R.codemem) + off, dksh + h->control_sz, h->code_sz);
    DkShaderMaker m;
    dkShaderMakerDefaults(&m, R.codemem, off);
    m.control = dksh;
    m.programId = 0;
    dkShaderInitialize(sh, &m);
    *at = off + h->code_sz;
    return 1;
}

static int image_make(DkMemBlock *mem, DkImage *img, uint32_t w, uint32_t h, uint32_t levels, DkImageFormat fmt,
                      uint32_t flags) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, D.dev);
    lm.flags = flags;
    lm.format = fmt;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    lm.mipLevels = levels;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    *mem = memblock((uint32_t)ALIGN_UP(dkImageLayoutGetSize(&layout), dkImageLayoutGetAlignment(&layout)),
                    DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!*mem) return 0;
    dkImageInitialize(img, &layout, *mem, 0);
    return 1;
}

static void image_desc(uint32_t index, const DkImage *img) {
    DkImageView v;
    dkImageViewDefaults(&v, img);
    DkImageDescriptor *d = (DkImageDescriptor *)dkMemBlockGetCpuAddr(R.descmem) + index;
    dkImageDescriptorInitialize(d, &v, false, false);
}

/* a CPU-visible block of at least n bytes (made again, larger, when needed) */
static int block_ensure(DkMemBlock *mem, uint32_t *cap, uint32_t n, uint32_t flags) {
    if (*mem && *cap >= n) return 1;
    wait_idle();
    if (*mem) dkMemBlockDestroy(*mem);
    uint32_t c = *cap ? *cap : 1u << 20;
    while (c < n) c *= 2;
    *mem = memblock(c, flags);
    *cap = *mem ? c : 0;
    return *mem != NULL;
}

static int renderer_ready(void) {
    if (R.state) return R.state > 0;
    R.state = -1;
    DK_STEP("renderer: device");
    if (!device_ready()) return 0;
    DK_STEP("renderer: shaders");
    uint32_t code = sizeof k_pvr_vert_dksh + sizeof k_pvr_frag_dksh + 4 * DK_SHADER_CODE_ALIGNMENT + DK_SHADER_CODE_UNUSABLE_SIZE;
    R.codemem = memblock(code, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
    uint32_t at = 0;
    if (!R.codemem || !shader_load(&R.vs, k_pvr_vert_dksh, &at) || !shader_load(&R.fs, k_pvr_frag_dksh, &at)) return 0;
    R.descmem = memblock((MAX_TEX + 1) * sizeof(DkImageDescriptor) + NUM_SMP * sizeof(DkSamplerDescriptor),
                         DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    R.ubomem = memblock(UBO_SIZE, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    if (!R.descmem || !R.ubomem) return 0;
    DK_STEP("renderer: samplers");
    /* samplers: as pvr_vk.c's (filter, then wrap u, wrap v: repeat, mirrored repeat, clamp to edge) */
    static const DkWrapMode modes[3] = {DkWrapMode_Repeat, DkWrapMode_MirroredRepeat, DkWrapMode_ClampToEdge};
    DkSamplerDescriptor *sd = (DkSamplerDescriptor *)((DkImageDescriptor *)dkMemBlockGetCpuAddr(R.descmem) + MAX_TEX + 1);
    for (int f = 0; f < 2; f++)
        for (int u = 0; u < 3; u++)
            for (int v = 0; v < 3; v++) {
                DkSampler s;
                dkSamplerDefaults(&s);
                s.minFilter = s.magFilter = f ? DkFilter_Linear : DkFilter_Nearest;
                s.mipFilter = f ? DkMipFilter_Linear : DkMipFilter_Nearest;
                s.wrapMode[0] = modes[u];
                s.wrapMode[1] = modes[v];
                s.wrapMode[2] = DkWrapMode_Repeat;
                dkSamplerDescriptorInitialize(&sd[f * 9 + u * 3 + v], &s);
            }
    DK_STEP("renderer: white texture");
    /* the white texture (untextured draws), descriptor 0 */
    if (!image_make(&R.whitemem, &R.white, 1, 1, 1, DkImageFormat_BGRA8_Unorm, 0)) return 0;
    image_desc(0, &R.white);
    if (!block_ensure(&R.stagemem, &R.stage_cap, 16, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)) return 0;
    *(uint32_t *)dkMemBlockGetCpuAddr(R.stagemem) = 0xFFFFFFFFu;
    DkCmdBuf cmd = cmd_begin();
    DkImageView wv;
    dkImageViewDefaults(&wv, &R.white);
    DkCopyBuf cb = {dkMemBlockGetGpuAddr(R.stagemem), 0, 0};
    DkImageRect r1 = {0, 0, 0, 1, 1, 1};
    dkCmdBufCopyBufferToImage(cmd, &cb, &wv, &r1, 0);
    DK_STEP("renderer: white texture submitted");
    cmd_submit();
    wait_idle();
    DK_STEP("renderer: white texture done");
    R.next_desc = 1;
    R.state = 1;
    fprintf(stderr, "[dk] renderer ready (shaders %u + %u bytes)\n", (unsigned)sizeof k_pvr_vert_dksh,
            (unsigned)sizeof k_pvr_frag_dksh);
    return 1;
}

static void tex_flush_all(void) {
    wait_idle();
    for (uint32_t i = 0; i < TEX_SLOTS; i++)
        if (R.tex[i].used) {
            dkMemBlockDestroy(R.tex[i].mem);
            R.tex[i].used = 0;
        }
    R.ntex = 0;
    R.next_desc = 1;
}

static dk_tex *tex_slot(uint64_t key) {
    uint32_t h = (uint32_t)(key * 0x9E3779B97F4A7C15ull >> 52) & (TEX_SLOTS - 1);
    while (R.tex[h].used && R.tex[h].key != key) h = (h + 1) & (TEX_SLOTS - 1);
    return &R.tex[h];
}

static const DkCompareOp k_ops[8] = {DkCompareOp_Never,   DkCompareOp_Less,     DkCompareOp_Equal,
                                     DkCompareOp_Lequal,  DkCompareOp_Greater,  DkCompareOp_NotEqual,
                                     DkCompareOp_Gequal,  DkCompareOp_Always};
static const DkBlendFactor k_src[8] = {DkBlendFactor_Zero,     DkBlendFactor_One,         DkBlendFactor_DstColor,
                                       DkBlendFactor_InvDstColor, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha,
                                       DkBlendFactor_DstAlpha, DkBlendFactor_InvDstAlpha};
static const DkBlendFactor k_dst[8] = {DkBlendFactor_Zero,     DkBlendFactor_One,         DkBlendFactor_SrcColor,
                                       DkBlendFactor_InvSrcColor, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha,
                                       DkBlendFactor_DstAlpha, DkBlendFactor_InvDstAlpha};

static int dk_pos_finite(float z) { return z > 0.f && z < 3.0e38f; }
static int g_dk_last_ordered;   /* the last render drew ordered runs (the check's log) */

static void dk_argb_vec(uint32_t c, float *o) {
    o[0] = (float)((c >> 16) & 255) / 255.f;
    o[1] = (float)((c >> 8) & 255) / 255.f;
    o[2] = (float)(c & 255) / 255.f;
    o[3] = (float)(c >> 24) / 255.f;
}

/* Per-pixel-sorted frames whose translucent triangles each lie at one 1/w
 * (2D layers: titles, menus): drawn as runs of triangles in (1/w, first
 * triangle) order with hardware blending, as pvr_vk.c's dk_tr_order (the same
 * rules; 0 = not possible: a sloped or unusable 1/w, a non-translucent draw
 * after a translucent one, or too many runs).  Others keep list order until
 * the per-pixel lists (6d). */
typedef struct { float z; uint32_t draw, first, count; } dk_run;
#define DK_RUNS_MAX 8192u
static dk_run *g_runs;
static uint32_t g_runs_cap;
static int cmp_run(const void *pa, const void *pb) {
    const dk_run *a = (const dk_run *)pa, *b = (const dk_run *)pb;
    if (a->z != b->z) return a->z < b->z ? -1 : 1;
    return a->first < b->first ? -1 : a->first > b->first;
}
static uint32_t dk_tr_order(const pvr_rlist *rl, uint32_t *first_tr) {
    uint32_t i0 = rl->ndraws, n = 0;
    for (uint32_t i = 0; i < rl->ndraws; i++)
        if (rl->draws[i].st.list == 2) { i0 = i; break; }
    for (uint32_t i = i0; i < rl->ndraws; i++) {
        const pvr_draw *d = &rl->draws[i];
        if (d->st.list != 2) return 0;
        for (uint32_t t = d->first; t + 2 < d->first + d->count; t += 3) {
            const pvr_vertex *v = &rl->verts[t];
            const float z = v[0].z;
            if (!dk_pos_finite(z) || v[1].z != z || v[2].z != z) return 0;
            if (n && g_runs[n - 1].draw == i && g_runs[n - 1].z == z) {
                g_runs[n - 1].count += 3;
                continue;
            }
            if (n == DK_RUNS_MAX) return 0;
            if (n == g_runs_cap) {
                uint32_t nc = g_runs_cap ? g_runs_cap * 2 : 256;
                dk_run *nr = (dk_run *)realloc(g_runs, nc * sizeof *nr);
                if (!nr) return 0;
                g_runs = nr;
                g_runs_cap = nc;
            }
            g_runs[n].z = z;
            g_runs[n].draw = i;
            g_runs[n].first = t;
            g_runs[n].count = 3;
            n++;
        }
    }
    if (!n) return 0;
    qsort(g_runs, n, sizeof *g_runs, cmp_run);
    uint32_t m = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (m && g_runs[m - 1].draw == g_runs[k].draw && g_runs[m - 1].first + g_runs[m - 1].count == g_runs[k].first)
            g_runs[m - 1].count += g_runs[k].count;
        else
            g_runs[m++] = g_runs[k];
    }
    *first_tr = i0;
    return m;
}
int pvr_dk_render(const pvr_rlist *rl, uint32_t *rgba) {
    if (!renderer_ready()) return 0;
    const uint32_t w = rl->frame.width, h = rl->frame.height;
    if (!w || !h || w > 2048 || h > 2048) return 0;
    const uint32_t pad = pvr_wide_pad(w, rl->frame.wide, 1), W = w + 2 * pad, H = h;

    /* the target */
    if (!R.rtmem || R.rt_w != W || R.rt_h != H) {
        wait_idle();
        if (R.rtmem) dkMemBlockDestroy(R.rtmem);
        R.rtmem = NULL;
        DkImageLayoutMaker lm;
        dkImageLayoutMakerDefaults(&lm, D.dev);
        lm.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = W;
        lm.dimensions[1] = H;
        DkImageLayout lc, ld;
        dkImageLayoutInitialize(&lc, &lm);
        lm.flags = DkImageFlags_UsageRender | DkImageFlags_HwCompression;
        lm.format = DkImageFormat_ZF32;
        dkImageLayoutInitialize(&ld, &lm);
        uint64_t cs = ALIGN_UP(dkImageLayoutGetSize(&lc), dkImageLayoutGetAlignment(&ld));
        R.rtmem = memblock((uint32_t)(cs + dkImageLayoutGetSize(&ld)), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
        if (!R.rtmem) return 0;
        dkImageInitialize(&R.color, &lc, R.rtmem, 0);
        dkImageInitialize(&R.depth, &ld, R.rtmem, (uint32_t)cs);
        R.rt_w = W;
        R.rt_h = H;
    }

    /* textures: look up by key; the new ones are staged */
    if (R.ntex + rl->ntex > MAX_TEX || R.ntex * 2 > TEX_SLOTS) tex_flush_all();
    static uint32_t *descs;
    static uint32_t cap_descs;
    if (rl->ntex > cap_descs) {
        uint32_t *nd = (uint32_t *)realloc(descs, rl->ntex * sizeof *nd);
        if (!nd) return 0;
        descs = nd;
        cap_descs = rl->ntex;
    }
    uint64_t stage_bytes = 0;
    for (uint32_t i = 0; i < rl->ntex; i++) {
        const pvr_texture *t = rl->textures[i];
        dk_tex *dt = tex_slot(t->key);
        if (!dt->used) stage_bytes += (uint64_t)t->level_off[t->levels] * 4 + 64 * t->levels;
    }
    const uint32_t nv = rl->nverts ? rl->nverts : 3;
    wait_idle();
    if (!block_ensure(&R.vtxmem, &R.vtx_cap, nv * (uint32_t)sizeof(dk_vtx), DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached) ||
        !block_ensure(&R.stagemem, &R.stage_cap, (uint32_t)stage_bytes + 16, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached) ||
        !block_ensure(&R.readmem, &R.read_cap, w * h * 4, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached))
        return 0;
    DK_STEP("render: recording");
    DkCmdBuf cmd = cmd_begin();
    uint8_t *stage = (uint8_t *)dkMemBlockGetCpuAddr(R.stagemem);
    DkGpuAddr stage_gpu = dkMemBlockGetGpuAddr(R.stagemem);
    uint32_t at = 0;
    for (uint32_t i = 0; i < rl->ntex; i++) {
        const pvr_texture *t = rl->textures[i];
        dk_tex *dt = tex_slot(t->key);
        if (!dt->used) {
            if (!image_make(&dt->mem, &dt->img, t->width, t->height, t->levels, DkImageFormat_BGRA8_Unorm, 0)) return 0;
            dt->used = 1;
            dt->key = t->key;
            dt->desc = R.next_desc++;
            R.ntex++;
            image_desc(dt->desc, &dt->img);
            for (uint32_t l = 0; l < t->levels; l++) {
                uint32_t lw = t->width >> l, lh = t->height >> l, n = t->level_off[l + 1] - t->level_off[l];
                at = (uint32_t)ALIGN_UP(at, 64);
                memcpy(stage + at, t->texels + t->level_off[l], (size_t)n * 4);
                DkImageView v;
                dkImageViewDefaults(&v, &dt->img);
                v.mipLevelOffset = (uint8_t)l;
                v.mipLevelCount = 1;
                DkCopyBuf cb = {stage_gpu + at, 0, 0};
                DkImageRect r = {0, 0, 0, lw ? lw : 1, lh ? lh : 1, 1};
                dkCmdBufCopyBufferToImage(cmd, &cb, &v, &r, 0);
                at += n * 4;
            }
        }
        descs[i] = dt->desc;
    }

    /* vertices: as pvr_vk.c (depth = 1/w x 2^-k, w = 1/(1/w); affine when 1/w is not usable) */
    float maxz = 0.f;
    for (uint32_t i = 0; i < rl->nverts; i++)
        if (dk_pos_finite(rl->verts[i].z) && rl->verts[i].z > maxz) maxz = rl->verts[i].z;
    int e = 0;
    if (maxz > 0.f) frexpf(maxz, &e);
    const float k = ldexpf(1.f, -(e + 1));
    dk_vtx *gv = (dk_vtx *)dkMemBlockGetCpuAddr(R.vtxmem);
    memset(gv, 0, sizeof(dk_vtx) * 3);
    for (uint32_t i = 0; i + 2 < rl->nverts; i += 3) {
        const pvr_vertex *v = &rl->verts[i];
        int affine = !dk_pos_finite(v[0].z) || !dk_pos_finite(v[1].z) || !dk_pos_finite(v[2].z);
        for (int j = 0; j < 3; j++) {
            dk_vtx *o = &gv[i + (uint32_t)j];
            float z = v[j].z, d = z * k;
            o->x = v[j].x;
            o->y = v[j].y;
            o->depth = d > 0.f ? (d < 1.f ? d : 1.f) : 0.f;
            o->w = affine ? 1.f : 1.f / z;
            o->z = z;
            o->u = v[j].u;
            o->v = v[j].v;
            o->base = argb_to_rgba(v[j].base);   /* in memory R, G, B, A: no reliance on the BGRA attribute bit */
            o->offset = argb_to_rgba(v[j].offset);
        }
    }
    /* the frame's uniforms */
    dk_frame *fu = (dk_frame *)((uint8_t *)dkMemBlockGetCpuAddr(R.ubomem) + UBO_FRAME);
    dk_argb_vec(rl->frame.fog_col_table, fu->fog_col_table);
    dk_argb_vec(rl->frame.fog_col_vertex, fu->fog_col_vertex);
    fu->fog_density = rl->frame.fog_density;
    fu->alpha_ref = rl->frame.alpha_ref;
    fu->lod_bias = -1.5f;   /* + log2(scale), scale 1 */
    fu->scale = 1.f;
    for (int i = 0; i < 128; i++) fu->fog_table[i] = rl->frame.fog_table[i];

    /* record */
    const DkGpuAddr ubo = dkMemBlockGetGpuAddr(R.ubomem), descs_gpu = dkMemBlockGetGpuAddr(R.descmem);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_Shader);
    DkImageView cv, dv;
    dkImageViewDefaults(&cv, &R.color);
    dkImageViewDefaults(&dv, &R.depth);
    dkCmdBufBindRenderTarget(cmd, &cv, &dv);
    /* the shaders are Vulkan's (clip-space +Y down); deko3d's is OpenGL's
     * (+Y up): a negative height maps it as Vulkan does.  The window origin
     * stays upper left, so gl_FragCoord (clip mode 3) is in target pixels. */
    DkViewport vp = {0.f, (float)H, (float)W, -(float)H, 0.f, 1.f};
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    DkScissor full = {0, 0, W, H};
    dkCmdBufSetScissors(cmd, 0, &full, 1);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.f, 0.f, 0.f, 0.f);
    dkCmdBufClearDepthStencil(cmd, true, 0.f, 0, 0);   /* 1/w = 0: infinitely far */
    const DkShader *shaders[2] = {&R.vs, &R.fs};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
    dkCmdBufBindImageDescriptorSet(cmd, descs_gpu, MAX_TEX + 1);
    dkCmdBufBindSamplerDescriptorSet(cmd, descs_gpu + (MAX_TEX + 1) * sizeof(DkImageDescriptor), NUM_SMP);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, ubo + UBO_PUSH, 256);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, ubo + UBO_PUSH, 256);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 1, ubo + UBO_FRAME, (uint32_t)ALIGN_UP(sizeof(dk_frame), 256));
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;   /* culling is resolved in the render list */
    rs.depthClampEnable = 1;
    dkCmdBufBindRasterizerState(cmd, &rs);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkCmdBufBindColorWriteState(cmd, &cw);
    static const DkVtxAttribState attrs[6] = {
        {0, 0, offsetof(dk_vtx, x), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
        {0, 0, offsetof(dk_vtx, depth), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
        {0, 0, offsetof(dk_vtx, z), DkVtxAttribSize_1x32, DkVtxAttribType_Float, 0},
        {0, 0, offsetof(dk_vtx, u), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
        {0, 0, offsetof(dk_vtx, base), DkVtxAttribSize_4x8, DkVtxAttribType_Unorm, 0},     /* R8G8B8A8 (swapped when written) */
        {0, 0, offsetof(dk_vtx, offset), DkVtxAttribSize_4x8, DkVtxAttribType_Unorm, 0}};
    static const DkVtxBufferState vbs = {sizeof(dk_vtx), 0};
    dkCmdBufBindVtxAttribState(cmd, attrs, 6);
    dkCmdBufBindVtxBufferState(cmd, &vbs, 1);
    dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(R.vtxmem), nv * (uint32_t)sizeof(dk_vtx));

    int last_blend = -1, last_op = -1, last_zw = -1;
    uint32_t last_tex = 0xFFFFFFFFu;
    uint32_t nruns = 0, tr_first = rl->ndraws;
    int autosort = 0;
    for (uint32_t i = 0; i < rl->ndraws && !autosort; i++) autosort = rl->frame.autosort && rl->draws[i].st.list == 2;
    if (autosort) nruns = dk_tr_order(rl, &tr_first);
    g_dk_last_ordered = nruns != 0;
    const uint32_t nitems = nruns ? tr_first + nruns : rl->ndraws;
    for (uint32_t it = 0; it < nitems; it++) {
        const int run = nruns && it >= tr_first;
        const uint32_t i = run ? g_runs[it - tr_first].draw : it;
        const pvr_draw *d = &rl->draws[i];
        const uint32_t vfirst = run ? g_runs[it - tr_first].first : d->first;
        const uint32_t vcount = run ? g_runs[it - tr_first].count : d->count;
        const pvr_draw_state *st = &d->st;
        const int is2d = pad && st->screen2d;
        const float xa = is2d ? 1.f : (pad ? (float)W / (float)w : 1.f), xb = is2d ? (float)pad : 0.f;
        DkScissor sc = {0, 0, W, H};
        if (is2d) {   /* widescreen: 2D stays inside the 4:3 area */
            sc.x = pad;
            sc.width = w;
        }
        dk_push pc;
        memset(&pc, 0, sizeof pc);
        pc.view[0] = is2d ? -(float)pad : 0.f;
        pc.view[2] = is2d ? (float)W : (float)w;
        pc.view[3] = (float)h;
        if (st->clip_mode >= 2) {
            int x0 = (int)(st->clip[0] * xa + xb), y0 = (int)st->clip[1];
            int x1 = (int)(st->clip[2] * xa + xb), y1 = (int)st->clip[3];
            if (st->clip_mode == 2) {
                if (x1 > (int)W) x1 = (int)W;
                if (y1 > (int)H) y1 = (int)H;
                if (x0 >= x1 || y0 >= y1) continue;
                sc.x = (uint32_t)x0;
                sc.y = (uint32_t)y0;
                sc.width = (uint32_t)(x1 - x0);
                sc.height = (uint32_t)(y1 - y0);
            } else {
                pc.clip[0] = (float)x0; pc.clip[1] = (float)y0; pc.clip[2] = (float)x1; pc.clip[3] = (float)y1;
            }
        }
        /* a run: always blended with the draw's factors (as the lists blend) */
        int blend = st->blend || run ? 1 + (st->src_factor & 7) * 8 + (st->dst_factor & 7) : 0;
        if (blend != last_blend) {
            DkColorState cs;
            dkColorStateDefaults(&cs);
            cs.blendEnableMask = blend ? 1 : 0;
            dkCmdBufBindColorState(cmd, &cs);
            if (blend) {
                DkBlendState bs;
                dkBlendStateDefaults(&bs);
                bs.colorBlendOp = bs.alphaBlendOp = DkBlendOp_Add;
                bs.srcColorBlendFactor = bs.srcAlphaBlendFactor = k_src[st->src_factor & 7];
                bs.dstColorBlendFactor = bs.dstAlphaBlendFactor = k_dst[st->dst_factor & 7];
                dkCmdBufBindBlendStates(cmd, 0, &bs, 1);
            }
            last_blend = blend;
        }
        /* per-pixel-sorted frames: translucent draws test >= against the
         * opaque depth and write none, as pvr_vk.c's lists and ordered runs */
        const int sorted = rl->frame.autosort && st->list == 2;
        const int op = sorted ? 6 : st->depth_mode & 7, zw = sorted ? 0 : st->depth_write != 0;
        if (op != last_op || zw != last_zw) {
            DkDepthStencilState ds;
            dkDepthStencilStateDefaults(&ds);
            ds.depthTestEnable = 1;
            ds.depthWriteEnable = zw;
            ds.depthCompareOp = k_ops[op];
            dkCmdBufBindDepthStencilState(cmd, &ds);
            last_op = op;
            last_zw = zw;
        }
        const int textured = st->textured && st->texture >= 0 && (uint32_t)st->texture < rl->ntex;
        uint32_t smp = textured ? (uint32_t)((st->linear ? 9 : 0) + (st->clamp_u ? 2 : st->flip_u ? 1 : 0) * 3 +
                                             (st->clamp_v ? 2 : st->flip_v ? 1 : 0))
                                : 0;
        uint32_t tex = dkMakeTextureHandle(textured ? descs[st->texture] : 0, smp);
        if (tex != last_tex) {
            dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, tex);
            last_tex = tex;
        }
        dkCmdBufSetScissors(cmd, 0, &sc, 1);
        pc.flags = (uint32_t)textured | (uint32_t)(st->offset != 0) << 1 | (uint32_t)(st->use_alpha != 0) << 2 |
                   (uint32_t)(st->ignore_tex_alpha != 0) << 3 | (uint32_t)(st->shading & 3) << 4 |
                   (uint32_t)(st->fog & 3) << 6 | (uint32_t)(st->list & 7) << 8 | (uint32_t)(st->bumpmap != 0) << 11 |
                   (uint32_t)(st->clip_mode == 3) << 12;
        pc.blend = (uint32_t)(st->src_factor & 7) << 3 | (uint32_t)(st->dst_factor & 7);
        dkCmdBufPushConstants(cmd, ubo + UBO_PUSH, 256, 0, sizeof pc, &pc);
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, vcount, 1, vfirst, 0);
    }
    /* the native picture (the centre of a widescreen one) into the read-back buffer */
    dkCmdBufBarrier(cmd, DkBarrier_Fragments, 0);
    DkImageRect rr = {pad, 0, 0, w, h, 1};
    DkCopyBuf rb = {dkMemBlockGetGpuAddr(R.readmem), 0, 0};
    dkCmdBufCopyImageToBuffer(cmd, &cv, &rr, &rb, 0);
    DK_STEP("render: submitted");
    cmd_submit();
    wait_idle();
    DK_STEP("render: done");
    if (dkQueueIsInErrorState(D.queue)) {
        fprintf(stderr, "[dk] the queue is in an error state after a render\n");
        R.state = -1;
        return 0;
    }
    memcpy(rgba, dkMemBlockGetCpuAddr(R.readmem), (size_t)w * h * 4);
    return 1;
}

/* ILLBLEED_DK_CHECK=n: every n-th render compared with the software renderer's */
void pvr_dk_check(const pvr_rlist *rl, const uint32_t *soft_rgba) {
    static int every = -1;
    static uint64_t n;
    static uint32_t *buf;
    static size_t cap;
    static const char *dump;
    if (every < 0) {
        const char *e = getenv("ILLBLEED_DK_CHECK");
        every = e && atoi(e) > 0 ? atoi(e) : 0;
        dump = getenv("ILLBLEED_DUMP_FRAMES");
        if (every) fprintf(stderr, "[dkcheck] every %d-th render drawn with deko3d too and compared\n", every);
    }
    if (!every || (n++ % (uint64_t)every)) return;
    const uint32_t w = rl->frame.width, h = rl->frame.height;
    size_t px = (size_t)w * h;
    if (px > cap) {
        free(buf);
        buf = (uint32_t *)malloc(px * 4);
        cap = buf ? px : 0;
        if (!buf) return;
    }
    uint64_t t0 = armGetSystemTick();
    if (!pvr_dk_render(rl, buf)) {
        fprintf(stderr, "[dkcheck] render %llu: deko3d failed\n", (unsigned long long)n);
        return;
    }
    double ms = (double)(armGetSystemTick() - t0) * 1000.0 / (double)armGetSystemTickFreq();
    uint32_t maxd = 0;
    uint64_t over2 = 0, over16 = 0;
    for (size_t i = 0; i < px; i++) {
        uint32_t a = soft_rgba[i], b = buf[i], m = 0;
        for (int s = 0; s < 32; s += 8) {   /* R, G, B (alpha is not shown) */
            if (s == 24) break;
            int dd = (int)((a >> s) & 255) - (int)((b >> s) & 255);
            uint32_t ad = (uint32_t)(dd < 0 ? -dd : dd);
            if (ad > m) m = ad;
        }
        if (m > maxd) maxd = m;
        over2 += m > 2;
        over16 += m > 16;
    }
    int autosort = 0;
    for (uint32_t i = 0; i < rl->ndraws && !autosort; i++) autosort = rl->frame.autosort && rl->draws[i].st.list == 2;
    fprintf(stderr,
            "[dkcheck] render %llu %ux%u: max diff %u, pixels > 2: %llu (%.2f%%), > 16: %llu (%.2f%%); %u draws, %u textures%s%s; %.1f ms\n",
            (unsigned long long)n, w, h, maxd, (unsigned long long)over2, 100.0 * (double)over2 / (double)px,
            (unsigned long long)over16, 100.0 * (double)over16 / (double)px, rl->ndraws, rl->ntex,
            autosort ? (g_dk_last_ordered ? ", per-pixel sorted (flat: ordered runs)" : ", per-pixel sorted (not yet: list order)") : "", rl->nmvtris ? ", volumes (not yet)" : "", ms);
    if (maxd > 16) {   /* the draws, for diagnosis (the first such renders) */
        static int shown;
        if (shown++ < 4)
            for (uint32_t i = 0; i < rl->ndraws; i++) {
                const pvr_draw_state *s = &rl->draws[i].st;
                const pvr_texture *tx = s->textured && s->texture >= 0 && (uint32_t)s->texture < rl->ntex ? rl->textures[s->texture] : NULL;
                fprintf(stderr,
                        "[dkcheck]   draw %u: list %u tris %u depth %u/%u blend %u src %u dst %u tex %dx%d lv%d lin %u shading %u offset %u use_alpha %u ign_alpha %u fog %u bump %u clip %u 2d %u mod %u\n",
                        i, s->list, rl->draws[i].count / 3, s->depth_mode, s->depth_write, s->blend, s->src_factor, s->dst_factor,
                        tx ? (int)tx->width : 0, tx ? (int)tx->height : 0, tx ? (int)tx->levels : 0, s->linear, s->shading,
                        s->offset, s->use_alpha, s->ignore_tex_alpha, s->fog, s->bumpmap, s->clip_mode, s->screen2d,
                        rl->draws[i].mod);
            }
    }
    if (dump && over2) {   /* the pair as BMPs (0xAARRGGBB) */
        static uint32_t *argb;
        static size_t acap;
        if (px > acap) {
            free(argb);
            argb = (uint32_t *)malloc(px * 4);
            acap = argb ? px : 0;
            if (!argb) return;
        }
        char path[512];
        for (int k = 0; k < 2; k++) {
            const uint32_t *src = k ? buf : soft_rgba;
            for (size_t i = 0; i < px; i++) {
                uint32_t c = src[i];
                argb[i] = (c & 0xFF00FF00u) | (c >> 16 & 0xFFu) | (c & 0xFFu) << 16;
            }
            snprintf(path, sizeof path, "%s/dkcheck_%06llu_%s.bmp", dump, (unsigned long long)n, k ? "dk" : "sw");
            pvr_write_bmp(path, argb, (int)w, (int)h);
        }
    }
}
#endif /* __SWITCH__ */
