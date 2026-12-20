/* Vulkan backend for the PowerVR2 render list, plus presentation of its
 * pictures in the host window.
 *
 * Ported from IllbleedRecomp (MIT License, Copyright (c) 2026 Illbleed
 * Recompiled): native/vulkan_backend.cpp (device and pipeline set-up, blend
 * factor / address mode / compare op tables, content-keyed texture cache,
 * per-draw descriptor sets, readback), native/vulkan_present.cpp (swapchain
 * on a Win32 window, present-mode choice, blit to the swapchain image) and
 * native/vk_loader.cpp (vulkan-1.dll loaded at run time); see
 * THIRD_PARTY_NOTICES.md.  Changes: C11; function pointers via
 * vkGet*ProcAddr; one device for rendering and presenting; a ring of
 * high-resolution colour images ("slots") that stay on the GPU and are
 * presented directly, so only the native-size picture is read back (box
 * reduction in a compute shader, the same arithmetic as the software
 * backend's render_high); depth is 1/w scaled by a power of two (exact) and
 * interpolated by the rasteriser, so the hardware's eight compare modes map
 * one to one; the user clip (scissor / discard), bump mapping, the software
 * sampler's LOD bias; presentation (acquire, blit, vkQueuePresentKHR) on a
 * presenter thread with its own queue, fed by non-blocking copies, so the
 * display never paces the guest (mailbox or immediate unless vsync is asked
 * for).
 *
 * Widescreen (frame.wide, pvr.h): slots are wider than w * scale; per draw,
 * the push-constant view maps 3D over the whole width and 2D at its native
 * size into the centre; the native readback is the centre.
 *
 * Per-pixel translucency sorting (frame.autosort) is ported from
 * BlueStingerRecomp (MIT License, Copyright (c) 2026 Blue Stinger Recompiled
 * contributors), native/render/vulkan/vk_device.cpp (per-pixel fragment
 * lists built by the translucent pass with an atomic counter and atomic
 * head exchange, a compute resolve, regrowing the fragment buffer and
 * drawing the frame again on overflow); see THIRD_PARTY_NOTICES.md.
 * Changes: C; one dynamic-rendering pass whose translucent draws use a
 * list-building pipeline (no colour writes, early depth test >= with no
 * depth write) instead of a second subpass with the depth as input
 * attachment; the resolve runs on the slot image as a storage image.
 *
 * Semantics follow pvr_soft.c, the reference: see pvr_gpu.frag.
 * Threading: rendering and the hand-over copies run on the emulation thread
 * (queue 0, command pool g.pool); the presenter thread owns queue 1, its
 * own pool and the swapchain.  With a single-queue family both share the
 * queue under a lock.
 */
#include "pvr.h"
#include "gamedesc.h"
#include "sh4rt.h"
#include "hostopt.h"
#include "display.h"
#include "game.h"
#include "pipecache.h"
#include "aica.h"   /* audio_out_hold: pvr_vk_warmup_wait */
#include "host.h"
#include "picstrip.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "pvr_vk_spv.h"

/* ------------------------------------------------------------------------
 * Function pointers
 * ---------------------------------------------------------------------- */
#define VK_GLOBAL_FUNCS(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceVersion)
#define VK_INSTANCE_FUNCS(X)                                                                                      \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                            \
    X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceQueueFamilyProperties)    \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice)              \
    X(vkGetDeviceProcAddr) X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceImageFormatProperties)
#define VK_SURFACE_FUNCS(X)                                                                                       \
    X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)   \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkCreateWin32SurfaceKHR)
#define VK_DEVICE_FUNCS(X)                                                                                        \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueWaitIdle) X(vkCreateCommandPool) X(vkDestroyCommandPool)     \
    X(vkAllocateCommandBuffers) X(vkResetCommandBuffer) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)            \
    X(vkQueueSubmit) X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences) X(vkGetFenceStatus)  \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateBuffer) X(vkDestroyBuffer)                               \
    X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage)                     \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView)               \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkInvalidateMappedMemoryRanges)        \
    X(vkCreateSampler) X(vkDestroySampler) X(vkCreateShaderModule) X(vkDestroyShaderModule)                       \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout)                      \
    X(vkDestroyPipelineLayout) X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkDestroyPipeline)      \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets)     \
    X(vkUpdateDescriptorSets) X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer)         \
    X(vkCmdBlitImage) X(vkCmdCopyImage) X(vkCmdClearColorImage) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdSetViewport)     \
    X(vkCmdSetScissor) X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers) X(vkCmdBindDescriptorSets)                  \
    X(vkCmdPushConstants) X(vkCmdDraw) X(vkCmdDispatch) X(vkCmdSetDepthCompareOp) X(vkCmdSetDepthWriteEnable)    \
    X(vkCmdFillBuffer) X(vkCmdUpdateBuffer) X(vkCmdCopyBuffer) X(vkCmdSetStencilReference)                          \
    X(vkCreatePipelineCache) X(vkGetPipelineCacheData)                                                            \
    X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults)
#define VK_SWAPCHAIN_FUNCS(X)                                                                                   \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR)          \
    X(vkQueuePresentKHR)

#define DECL(n) static PFN_##n n;
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
VK_GLOBAL_FUNCS(DECL)
VK_INSTANCE_FUNCS(DECL)
VK_SURFACE_FUNCS(DECL)
VK_DEVICE_FUNCS(DECL)
VK_SWAPCHAIN_FUNCS(DECL)
#undef DECL

/* ------------------------------------------------------------------------
 * State
 * ---------------------------------------------------------------------- */
#define COLOR_FMT VK_FORMAT_R8G8B8A8_UNORM
#define DEPTH_FMT VK_FORMAT_D32_SFLOAT
#define TEXEL_FMT VK_FORMAT_B8G8R8A8_UNORM   /* ARGB8888 little endian */

typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize size; void *map; int coherent; } vbuf;
typedef struct {
    VkImage img;
    VkDeviceMemory mem;   /* its own allocation; VK_NULL_HANDLE when it lives in a texture pool block */
    VkImageView view;
    VkImageLayout layout;
    uint32_t w, h;
    uint32_t pool;        /* 1 + the pool block it lives in, 0 = its own allocation */
    VkDeviceSize poff, psize;
} vimg;

typedef struct { float x, y, depth, w, z, u, v; uint32_t base, offset; float u2, v2; uint32_t base2, offset2; } gpu_vtx;
/* flags2 / mv: frames with modifier volumes (pvr_mv.frag): the second set's
 * flags; PVR_MOD_* [1:0], shadow scale [15:8], second set's blend [21:16] */
typedef struct { float view[4]; float clip[4]; uint32_t flags, blend, flags2, mv; } push_draw;
typedef struct {
    float fog_col_table[4], fog_col_vertex[4];
    float fog_density, alpha_ref, lod_bias, pad;
    uint32_t fog_table[128];
    uint32_t hw;   /* frame.hw (pvr.h PVR_HW_*): the shaders' frame.hw */
} frame_ubo;
/* frame.hw of the frame being recorded (pvr.h PVR_HW_*; 0 for Illbleed) */
static uint32_t g_frame_hw;
typedef struct { uint32_t w, h, scale, x0; } push_down;
/* per-pixel translucency: a fragment (pvr_gpu.frag -DOIT) and the list header */
/* A fragment is OIT_FRAG_BYTES, or half that in frames blended with the
 * console's 8-bit arithmetic (PVR_HW_BLEND: header word 5 set, pvr_gpu.frag
 * FragsP): g.oit_cap and every size here count full fragments, so such a frame
 * has room for twice as many (oit_units: its count in full ones). */
enum { OIT_FRAG_BYTES = 32, OIT_HEADER_BYTES = 32, OIT_PACKED_TRIS = 1 << 17 };
static int g_test_oit_full;   /* tests: the 32-byte fragments in every frame (pvr_vk_test_oit_full) */
static uint32_t oit_units(const uint32_t *hd) { return hd[5] ? (uint32_t)(((uint64_t)hd[0] + 1) / 2) : hd[0]; }
#define OIT_PIPE 65                  /* g.pipes index of the list-building pipeline */
#define DS_FMT VK_FORMAT_D32_SFLOAT_S8_UINT   /* frames with modifier volumes: depth + stencil */
/* modifier volume frames: pipeline kinds (mv_pipeline) */
enum { MVP_OP, MVP_TOGGLE, MVP_CLOSE_INCL, MVP_CLOSE_EXCL, MVP_APPLY, MVP_TR, MVP_LIST };
enum { MV_HEADER_BYTES = 32, MV_ENTRY_BYTES = 12 };

/* ready: its upload was submitted (an image made by a render that then
 * failed before its submission holds no texels: it is uploaded again) */
typedef struct { uint64_t key, last_use; vimg im; int ready; } gtex;
/* smooth_textures (hostopt.h): a texture the game sends without mipmaps gets
 * a generated chain (linear blits, a 2x2 box per level), under its own cache
 * key; 3D draws with linear filtering then sample it trilinear and
 * anisotropic, every other draw (screen-space 2D, point filtering) level 0
 * only, so those look as before. */
#define SMP_LEVEL0 27
#define GENMIP_SALT 0x9E3779B97F4A7C15ull

typedef struct {
    vimg im;                 /* W x H colour */
    uint32_t w, h;           /* native size of the picture */
    unsigned scale;
    uint32_t pad;            /* widescreen columns on each side (im.w = w * scale + 2 * pad) */
    int valid;
    int dither;              /* pvr_present_dither_mode of its render: the dither option's mode, -1 none */
} slot_t;

/* a render's GPU timestamps (ts_write) */
enum { TS_START, TS_UPLOADED, TS_DRAWN, TS_RESOLVED, TS_END, TS_N };

static struct {
    int tried, ready;
    char name[256];
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    uint32_t family;
    int has_surface_ext, has_swapchain_ext, depth_clamp;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkQueue pqueue;           /* presenter thread's queue (== queue if the family has one) */
    int shared_queue;         /* then submissions take qlock */
    VkDescriptorSetLayout tex_layout, ubo_layout, down_layout, oit_layout, resolve_layout;
    VkPipelineLayout layout, down_pl_layout, resolve_pl_layout;
    VkShaderModule vs, fs, cs, fs_oit, cs_resolve;
    VkShaderModule vs_noseq;  /* pvr_gpu.vert without the triangle number: for fs (no lists) */
    VkPipeline pipes[66];     /* 0 = no blend, 1 + src * 8 + dst, OIT_PIPE */
    VkPipeline down_pipe, resolve_pipe;
    /* per-pixel translucency lists (device local): fragments, header + heads */
    VkBuffer oit_frags, oit_heads;
    VkDeviceMemory oit_frags_mem, oit_heads_mem;
    uint32_t oit_cap;         /* fragments the buffer holds */
    uint64_t oit_fail_px, oit_fail_frags;   /* a fragment buffer that could not be made: W * H and its size (not tried again) */
    uint32_t oit_pre_w, oit_pre_h;   /* the picture size the lists were last pre-sized for (render_into) */
    uint32_t oit_ahead;       /* a completed frame filled 3/4 of it: grow to this before the next (0 = no) */
    uint32_t tex_trim_left;   /* stale textures still to free (tex_trim, a few a render) */
    VkDeviceSize oit_heads_size;
    vbuf oit_hdr;             /* host copy of the header (overflow check) */
    uint64_t oit_frames, oit_frags_total, oit_retries, tr_order_frames;
    uint32_t oit_max_list;
    int oit_ok;               /* the device can build the lists (fragmentStoresAndAtomics) */
    /* modifier volumes (frames whose render list has affected draws and volumes) */
    int mv_ok;                /* D32_SFLOAT_S8_UINT attachments and fragment atomics */
    VkDescriptorSetLayout mvtex_layout, mvset_layout;
    VkPipelineLayout mv_layout;
    VkShaderModule mv_vs, mv_op_fs, mv_tr_fs, mv_tr_oit_fs, mv_list_fs, mv_apply_fs;
    VkShaderModule mv_vs_noseq, mv_vs_z, mv_vs_pos;   /* pvr_mv.vert writing only what a kind reads */
    VkPipeline mv_op_pipes[65], mv_tr_pipes[66], mv_misc[7];   /* by blend key; by MVP_* */
    vimg depth_mv, alt;       /* depth + stencil, inside colour (W x H) */
    VkBuffer mv_ent, mv_heads;
    VkDeviceMemory mv_ent_mem, mv_heads_mem;
    uint32_t mv_cap;          /* translucent volume list entries the buffer holds */
    VkDeviceSize mv_heads_size;
    vbuf mv_hdr;
    uint64_t mv_frames, mv_retries;
    VkSampler samplers[45];   /* filter * 9 + u * 3 + v; 18.. linear + anisotropic (hostopt.h TEXF_ANISO);
                               27.. linear, 36.. point, level 0 only (generated mipmaps: SMP_LEVEL0) */
    int genmip_ok;            /* smooth_textures: the texel format can be blitted with linear filtering */
    int tex_filter;           /* TEXF_*: host override of the game's filtering */
    VkSampler point;
    VkDescriptorPool dpool;
    uint32_t dpool_sets;
    VkDescriptorSet ubo_set;
    vbuf vertices, ubo, staging, readback, readhigh;
    vimg depth, white;
    int white_ready;
    slot_t slots[PVR_VK_SLOTS];
    int cur_slot;
    unsigned scale;
    uint64_t frame, uploads;
    gtex *tex;
    uint32_t ntex, cap_tex;
    int32_t *tidx;
    uint32_t tidx_cap;
    /* presentation (see the Presentation section) */
    void *hwnd;
    VkSurfaceKHR surface;
    int present_ok;          /* -1 unknown, 0 no, 1 yes */
    int profile;            /* ILLBLEED_VK_PROFILE */
    double prof[3], prof_max;
    unsigned prof_n;
    double prof_gpu[TS_N - 1];   /* GPU time per phase (ts_write's marks), summed over prof_gpu_n renders */
    unsigned prof_gpu_n;
    /* auto scale (scale 0) and anti-aliasing (display.h; see "Anti-aliasing") */
    uint32_t out_w, out_h;    /* the output the picture is shown at (pvr_vk_set_output) */
    unsigned last_scale;      /* the scale of the last frame without SSAA */
    uint32_t max_dim;         /* maxImageDimension2D */
    int aa;                   /* AA_* asked for */
    unsigned ms_counts;       /* sample counts usable for every MSAA attachment and read */
    int sample_shading;       /* sampleRateShading */
    int pdc;                  /* VK_EXT_post_depth_coverage */
    int fms;                  /* MSAA samples of the frame being recorded (1 = none) */
    int ms_failed;            /* MSAA images could not be allocated at this size with this many samples (0: none failed) */
    uint32_t ms_fail_w, ms_fail_h;
    char aa_status[96];
    VkShaderModule fs_oit_ms, cs_resolve_ms, mv_tr_oit_ms_fs, mv_apply_ms_fs, cs_present;
    VkDescriptorSetLayout pd_dlayout;   /* presentation area filter (pvr_present_down.comp) */
    VkPipelineLayout pd_playout;
    VkPipeline pd_pipe;
    VkShaderModule cs_gamma;            /* presentation gamma (pvr_present_gamma.comp) */
    VkDescriptorSetLayout pg_dlayout;
    VkPipelineLayout pg_playout;
    VkPipeline pg_pipe;
    VkShaderModule cs_dither;           /* the console dither option (pvr_present_dither.comp) */
    VkDescriptorSetLayout pt_dlayout;
    VkPipelineLayout pt_playout;
    VkPipeline pt_pipe;
    VkDescriptorSetLayout resolve_ms_layout;
    VkPipelineLayout resolve_ms_pl_layout;
    VkPipeline resolve_ms_pipe;
    int ms_built;             /* the sample count of the ms_* pipelines */
    VkPipeline ms_pipes[2][66];   /* [sample shading][key] as g.pipes */
    VkPipeline ms_mv_op[2][65], ms_mv_tr[2][66], ms_mv_misc[7], mv_list_noatt;
    vimg ms_color, ms_depth, ms_ds, ms_alt;   /* W x H x samples */
    int ts_ok;                /* GPU timestamps around each render (timestampValidBits of the queue) */
    double ts_period;         /* ns per timestamp tick */
    uint64_t ts_mask;
} g ={.cur_slot = PVR_VK_SCRATCH, .scale = 1, .present_ok = -1, .fms = 1};

/* ------------------------------------------------------------------------
 * Renders in flight.  A deferred render (render_into, defer = 1) is
 * submitted and left running; pvr_vk_finish completes the oldest one.  Up to
 * PVR_VK_INFLIGHT_MAX of them can be in flight (pvr_display.c decides how
 * many it lets run ahead), so each has its own copy of everything the host
 * writes for it or reads back from it: command buffer, fence, vertices,
 * uniforms, descriptor pool, readbacks, list headers, timestamp queries, and
 * its part of the shared texture staging ring.  Those are swapped into g
 * (rf_load) while the render is recorded or completed, so the recording code
 * keeps using g.cmd, g.vertices, ...  Device-local images and buffers (slots,
 * depth, MSAA, per-pixel lists) are shared: renders run one after another on
 * the one queue, and every render's transitions are full barriers.  Freeing
 * one of those on a resize waits for the idle queue first; a per-pixel list
 * buffer replaced by a larger one is retired instead (retire_buffer: freed on
 * a worker thread once the renders in flight that use it have finished).
 * ---------------------------------------------------------------------- */
#define RF_MAX PVR_VK_INFLIGHT_MAX
typedef struct {
    VkCommandBuffer cmd;
    VkFence fence;
    vbuf vertices, ubo, readback, readhigh, oit_hdr, mv_hdr;
    VkDescriptorPool dpool;
    uint32_t dpool_sets;
    VkQueryPool qpool;                 /* timestamps: 0 = start, 1 = end */
    VkDeviceSize stage_lo, stage_hi;   /* its texture uploads in g.staging (lo == hi: none) */
    /* the render while it is in flight */
    int active;
    const pvr_rlist *rl;
    int si;
    unsigned scale;
    uint32_t *rgba, *high;
    int oit, mv, mv_tr;
    int rtt;                           /* the capture it keeps (pvr_vk_select_rtt), -1 none */
    uint32_t w, h, W, H;
    double t_start, t_rec;
    uint64_t seq;                      /* its number among the deferred renders (g_sub_seq; retired buffers) */
} rframe;
static rframe RF[RF_MAX];
static int rf_cur;               /* whose resources are in g */
static int rf_head, rf_n;        /* in flight: RF[(rf_head + i) % RF_MAX], oldest first */
static VkDeviceSize g_stage_at;  /* where the next render's uploads start in g.staging */
static void rf_store(int k) {
    rframe *f = &RF[k];
    f->cmd = g.cmd;
    f->fence = g.fence;
    f->vertices = g.vertices;
    f->ubo = g.ubo;
    f->readback = g.readback;
    f->readhigh = g.readhigh;
    f->oit_hdr = g.oit_hdr;
    f->mv_hdr = g.mv_hdr;
    f->dpool = g.dpool;
    f->dpool_sets = g.dpool_sets;
}
static void rf_load(int k) {
    if (k == rf_cur) return;
    rf_store(rf_cur);
    const rframe *f = &RF[k];
    g.cmd = f->cmd;
    g.fence = f->fence;
    g.vertices = f->vertices;
    g.ubo = f->ubo;
    g.readback = f->readback;
    g.readhigh = f->readhigh;
    g.oit_hdr = f->oit_hdr;
    g.mv_hdr = f->mv_hdr;
    g.dpool = f->dpool;
    g.dpool_sets = f->dpool_sets;
    rf_cur = k;
}
/* the frame the next render records into (free while rf_n < RF_MAX) */
static int rf_next(void) { return (rf_head + rf_n) % RF_MAX; }

/* ------------------------------------------------------------------------
 * Helpers
 * ---------------------------------------------------------------------- */
static double now_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    return 0;
#endif
}

/* host time of the render's parts for the [stallwatch] / [stall] lines
 * (sh4rt.h HOSTPROF_VK_*): counted on the thread that renders only (spg.c's
 * totals are that thread's; the presenter and the warm-up thread make their
 * own images and pipelines).  Nested parts count once (the outermost). */
static unsigned long g_render_tid;   /* the thread of the last render_into */
static int g_vkprof_depth;
typedef struct { int64_t t0; int on; } vkprof;
static vkprof vkprof_begin(void) {
    vkprof p = {0, 0};
#ifdef _WIN32
    if (g_render_tid && GetCurrentThreadId() == g_render_tid) {
        p.on = 1;
        if (g_vkprof_depth++ == 0) p.t0 = hostprof_ticks();
    }
#endif
    return p;
}
static void vkprof_end(int kind, vkprof p) {
    if (p.on && --g_vkprof_depth == 0) hostprof_add(kind, hostprof_ticks() - p.t0);
}

/* vkAllocateMemory; when it fails on the render thread while retired buffers
 * are held for a quiet moment (retire_held_free), those are freed first and
 * the allocation tried again */
static int retire_held_free(void);
static VkResult mem_alloc(const VkMemoryAllocateInfo *ai, VkDeviceMemory *m) {
    VkResult r = vkAllocateMemory(g.dev, ai, NULL, m);
#ifdef _WIN32
    if (r != VK_SUCCESS && g_render_tid && GetCurrentThreadId() == g_render_tid && retire_held_free())
        r = vkAllocateMemory(g.dev, ai, NULL, m);
#endif
    if (r != VK_SUCCESS) *m = VK_NULL_HANDLE;
    return r;
}

static int mem_type(uint32_t bits, VkMemoryPropertyFlags want, uint32_t *out) {
    VkPhysicalDeviceMemoryProperties p;
    vkGetPhysicalDeviceMemoryProperties(g.phys, &p);
    for (uint32_t i = 0; i < p.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (p.memoryTypes[i].propertyFlags & want) == want) { *out = i; return 1; }
    return 0;
}

static void buf_free(vbuf *b) {
    vkprof pf = vkprof_begin();
    if (pf.on && b->mem) hostprof_count(HOSTCNT_GPU_FREE, 1);
    if (b->map) vkUnmapMemory(g.dev, b->mem);
    if (b->buf) vkDestroyBuffer(g.dev, b->buf, NULL);
    if (b->mem) vkFreeMemory(g.dev, b->mem, NULL);
    memset(b, 0, sizeof *b);
    vkprof_end(HOSTPROF_VK_MEM, pf);
}
/* host-visible, persistently mapped; readback buffers prefer cached memory
 * (CPU reads from write-combined memory are very slow) */
static int buf_make_(vbuf *b, VkDeviceSize size, VkBufferUsageFlags usage, int readback);
static int buf_make(vbuf *b, VkDeviceSize size, VkBufferUsageFlags usage, int readback) {
    vkprof pf = vkprof_begin();
    if (pf.on) hostprof_count(HOSTCNT_GPU_REALLOC, 1);
    int ok = buf_make_(b, size, usage, readback);
    vkprof_end(HOSTPROF_VK_MEM, pf);
    return ok;
}
static int buf_make_(vbuf *b, VkDeviceSize size, VkBufferUsageFlags usage, int readback) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    if (vkCreateBuffer(g.dev, &bi, NULL, &b->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g.dev, b->buf, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    const VkMemoryPropertyFlags vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, coh = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                cac = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    int found = 0;
    b->coherent = 1;
    if (readback) {
        found = mem_type(req.memoryTypeBits, vis | coh | cac, &ai.memoryTypeIndex);
        if (!found && mem_type(req.memoryTypeBits, vis | cac, &ai.memoryTypeIndex)) { found = 1; b->coherent = 0; }
    }
    if (!found && !mem_type(req.memoryTypeBits, vis | coh, &ai.memoryTypeIndex)) return 0;
    if (mem_alloc(&ai, &b->mem) != VK_SUCCESS) return 0;
    if (vkBindBufferMemory(g.dev, b->buf, b->mem, 0) != VK_SUCCESS) return 0;
    if (vkMapMemory(g.dev, b->mem, 0, VK_WHOLE_SIZE, 0, &b->map) != VK_SUCCESS) return 0;
    b->size = size;
    return 1;
}
static int buf_ensure(vbuf *b, VkDeviceSize size, VkBufferUsageFlags usage, int readback) {
    if (b->buf && b->size >= size) return 1;
    buf_free(b);
    VkDeviceSize n = size + size / 2;
    if (n < 64 * 1024) n = 64 * 1024;
    if (buf_make(b, n, usage, readback)) return 1;
    buf_free(b);
    return 0;
}
static void buf_invalidate(const vbuf *b) {
    if (b->coherent) return;
    VkMappedMemoryRange r = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    r.memory = b->mem;
    r.size = VK_WHOLE_SIZE;
    vkInvalidateMappedMemoryRanges(g.dev, 1, &r);
}

/* Texture memory pool.  Each texture used to be its own vkAllocateMemory and
 * vkFreeMemory, and those are kernel calls: an area change's 170-220 new
 * textures held a render 41-49 ms in allocations, and freeing a scene's worth
 * held one 20-45 ms (more on a loaded machine; the D2 0.3.0 play-test stalls
 * with win32u!NtGdiDdDDIDestroyAllocation2 on the stack).  Textures are now
 * slices of TP_BLOCK device-local blocks (first fit, freed ranges merged), so
 * a texture costs the driver only its image and view; blocks are kept for the
 * session.  Images that need more than a quarter of a block, or when blocks
 * run out, get their own allocation as before.  Emulation thread only. */
#define TP_BLOCK ((VkDeviceSize)64 << 20)
#define TP_BLOCKS 48
typedef struct { VkDeviceSize off, size; } tp_range;
typedef struct {
    VkDeviceMemory mem;
    uint32_t type;
    tp_range *fr;     /* free ranges, sorted by offset, never touching */
    uint32_t nfr, cap;
} tp_block;
static tp_block g_tp[TP_BLOCKS];
static uint32_t g_ntp;

static int tp_insert(tp_block *b, uint32_t at, VkDeviceSize off, VkDeviceSize size) {
    if (b->nfr == b->cap) {
        uint32_t n = b->cap ? b->cap * 2 : 32;
        tp_range *nr = (tp_range *)realloc(b->fr, n * sizeof *nr);
        if (!nr) return 0;
        b->fr = nr;
        b->cap = n;
    }
    memmove(&b->fr[at + 1], &b->fr[at], (b->nfr - at) * sizeof *b->fr);
    b->fr[at].off = off;
    b->fr[at].size = size;
    b->nfr++;
    return 1;
}
/* a slice of block b for req, or 0 */
static int tp_take(uint32_t bi, const VkMemoryRequirements *req, VkDeviceSize *off) {
    tp_block *b = &g_tp[bi];
    const VkDeviceSize al = req->alignment ? req->alignment : 1;
    for (uint32_t i = 0; i < b->nfr; i++) {
        const VkDeviceSize r0 = b->fr[i].off, r1 = r0 + b->fr[i].size, a = (r0 + al - 1) / al * al;
        if (a + req->size > r1) continue;
        const VkDeviceSize e = a + req->size;
        if (a > r0) {   /* the gap before stays free; the rest after it */
            b->fr[i].size = a - r0;
            if (e < r1 && !tp_insert(b, i + 1, e, r1 - e)) { b->fr[i].size = r1 - r0; return 0; }
        } else if (e < r1) {
            b->fr[i].off = e;
            b->fr[i].size = r1 - e;
        } else {
            memmove(&b->fr[i], &b->fr[i + 1], (b->nfr - i - 1) * sizeof *b->fr);
            b->nfr--;
        }
        *off = a;
        return 1;
    }
    return 0;
}
static void tp_give(uint32_t bi, VkDeviceSize off, VkDeviceSize size) {
    tp_block *b = &g_tp[bi];
    uint32_t i = 0;
    while (i < b->nfr && b->fr[i].off < off) i++;
    const int prev = i > 0 && b->fr[i - 1].off + b->fr[i - 1].size == off;
    const int next = i < b->nfr && off + size == b->fr[i].off;
    if (prev && next) {
        b->fr[i - 1].size += size + b->fr[i].size;
        memmove(&b->fr[i], &b->fr[i + 1], (b->nfr - i - 1) * sizeof *b->fr);
        b->nfr--;
    } else if (prev) b->fr[i - 1].size += size;
    else if (next) { b->fr[i].off = off; b->fr[i].size += size; }
    else if (!tp_insert(b, i, off, size)) {}   /* no memory for the list: the range is lost, not reused */
}
static int mem_type(uint32_t bits, VkMemoryPropertyFlags want, uint32_t *out);
/* binds im->img into a pool block: 1 when done */
static int tp_bind(vimg *im, const VkMemoryRequirements *req) {
    if (req->size > TP_BLOCK / 4) return 0;
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t bi = 0; bi < g_ntp; bi++) {
            VkDeviceSize off;
            if (!((req->memoryTypeBits >> g_tp[bi].type) & 1) || !tp_take(bi, req, &off)) continue;
            if (vkBindImageMemory(g.dev, im->img, g_tp[bi].mem, off) != VK_SUCCESS) { tp_give(bi, off, req->size); return 0; }
            im->pool = bi + 1;
            im->poff = off;
            im->psize = req->size;
            return 1;
        }
        if (pass || g_ntp == TP_BLOCKS) return 0;
        tp_block nb = {0};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = TP_BLOCK;
        if (!mem_type(req->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &ai.memoryTypeIndex) ||
            mem_alloc(&ai, &nb.mem) != VK_SUCCESS)
            return 0;
        hostprof_count(HOSTCNT_GPU_REALLOC, 1);
        nb.type = ai.memoryTypeIndex;
        g_tp[g_ntp] = nb;
        if (!tp_insert(&g_tp[g_ntp], 0, 0, TP_BLOCK)) { vkFreeMemory(g.dev, nb.mem, NULL); g_tp[g_ntp].mem = VK_NULL_HANDLE; return 0; }
        g_ntp++;
    }
    return 0;
}
/* img_make: the next image may live in a pool block (textures).  Set and
 * taken on the render thread only: the presenter makes images on its own
 * thread, and the pool has no lock */
static int g_img_pooled;
static int img_take_pooled(void) {
#ifdef _WIN32
    if (!g_render_tid || GetCurrentThreadId() != g_render_tid) return 0;
#endif
    const int p = g_img_pooled;
    g_img_pooled = 0;
    return p;
}

static void img_free(vimg *im) {
    vkprof pf = vkprof_begin();
    if (pf.on && im->mem) hostprof_count(HOSTCNT_GPU_FREE, 1);
    if (im->view) vkDestroyImageView(g.dev, im->view, NULL);
    if (im->img) vkDestroyImage(g.dev, im->img, NULL);
    if (im->mem) vkFreeMemory(g.dev, im->mem, NULL);
    if (im->pool) tp_give(im->pool - 1, im->poff, im->psize);   /* after the image is gone */
    memset(im, 0, sizeof *im);
    vkprof_end(HOSTPROF_VK_MEM, pf);
}
static int img_make_ms(vimg *im, uint32_t w, uint32_t h, uint32_t levels, VkFormat fmt, VkImageUsageFlags usage,
                       VkImageAspectFlags aspect, int samples);
static int img_make(vimg *im, uint32_t w, uint32_t h, uint32_t levels, VkFormat fmt, VkImageUsageFlags usage,
                    VkImageAspectFlags aspect) {
    return img_make_ms(im, w, h, levels, fmt, usage, aspect, 1);
}
static int img_make_ms_(vimg *im, uint32_t w, uint32_t h, uint32_t levels, VkFormat fmt, VkImageUsageFlags usage,
                        VkImageAspectFlags aspect, int samples);
/* samples > 1: a multisampled image (one level) */
static int img_make_ms(vimg *im, uint32_t w, uint32_t h, uint32_t levels, VkFormat fmt, VkImageUsageFlags usage,
                       VkImageAspectFlags aspect, int samples) {
    vkprof pf = vkprof_begin();
    int ok = img_make_ms_(im, w, h, levels, fmt, usage, aspect, samples);
    if (pf.on && !im->pool) hostprof_count(HOSTCNT_GPU_REALLOC, 1);   /* pool slices are no driver allocation */
    vkprof_end(HOSTPROF_VK_MEM, pf);
    return ok;
}
static int img_make_ms_(vimg *im, uint32_t w, uint32_t h, uint32_t levels, VkFormat fmt, VkImageUsageFlags usage,
                        VkImageAspectFlags aspect, int samples) {
    memset(im, 0, sizeof *im);
    const int pooled = img_take_pooled() && samples <= 1;   /* taken first: a failed create does not leave it set */
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = fmt;
    ii.extent.width = w;
    ii.extent.height = h;
    ii.extent.depth = 1;
    ii.mipLevels = levels;
    ii.arrayLayers = 1;
    ii.samples = (VkSampleCountFlagBits)(samples > 1 ? samples : 1);
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g.dev, &ii, NULL, &im->img) != VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(g.dev, im->img, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    if (pooled && tp_bind(im, &req)) {}
    else if (!mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &ai.memoryTypeIndex) ||
        mem_alloc(&ai, &im->mem) != VK_SUCCESS ||
        vkBindImageMemory(g.dev, im->img, im->mem, 0) != VK_SUCCESS) {
        img_free(im);
        return 0;
    }
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im->img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.levelCount = levels;
    vi.subresourceRange.layerCount = 1;
    if (vkCreateImageView(g.dev, &vi, NULL, &im->view) != VK_SUCCESS) { img_free(im); return 0; }
    im->w = w;
    im->h = h;
    im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return 1;
}

/* layout transition with a full execution + memory dependency on earlier
 * work (cheap at our command counts, and correct across submissions) */
static void transition(VkCommandBuffer cmd, vimg *im, VkImageAspectFlags aspect, uint32_t levels, VkImageLayout to,
                       int discard) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : im->layout;
    b.newLayout = to;
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = im->img;
    b.subresourceRange.aspectMask = aspect;
    b.subresourceRange.levelCount = levels;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                         NULL, 1, &b);
    im->layout = to;
}
static void raw_transition(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                         NULL, 1, &b);
}
/* smooth_textures: generated mipmap chains (see gtex) */
static uint32_t genmip_levels(uint32_t w, uint32_t h) {
    uint32_t m = w > h ? w : h, l = 1;
    while (m > 1) { m >>= 1; l++; }
    return l;
}
static void level_barrier(VkCommandBuffer cmd, VkImage img, uint32_t level, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.baseMipLevel = level;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                         NULL, 1, &b);
}
/* level 0 from the staging buffer at `at`, then each level a linear blit
 * (a 2x2 box) of the one above; the image ends shader-readable */
static void genmip_upload(VkCommandBuffer cmd, vimg *im, uint32_t w, uint32_t h, VkDeviceSize at) {
    uint32_t levels = genmip_levels(w, h);
    transition(cmd, im, VK_IMAGE_ASPECT_COLOR_BIT, levels, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.bufferOffset = at;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = w;
    c.imageExtent.height = h;
    c.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(cmd, g.staging.buf, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    for (uint32_t l = 1; l < levels; l++) {
        level_barrier(cmd, im->img, l - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkImageBlit b;
        memset(&b, 0, sizeof b);
        b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
        b.srcSubresource.mipLevel = l - 1;
        b.dstSubresource.mipLevel = l;
        b.srcOffsets[1].x = (int32_t)(w >> (l - 1) ? w >> (l - 1) : 1);
        b.srcOffsets[1].y = (int32_t)(h >> (l - 1) ? h >> (l - 1) : 1);
        b.srcOffsets[1].z = 1;
        b.dstOffsets[1].x = (int32_t)(w >> l ? w >> l : 1);
        b.dstOffsets[1].y = (int32_t)(h >> l ? h >> l : 1);
        b.dstOffsets[1].z = 1;
        vkCmdBlitImage(cmd, im->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                       VK_FILTER_LINEAR);
        level_barrier(cmd, im->img, l - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    level_barrier(cmd, im->img, levels - 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    im->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}/* device-local buffer (no host access) */
static void dbuf_free(VkBuffer *b, VkDeviceMemory *m) {
    vkprof pf = vkprof_begin();
    if (pf.on && *m) hostprof_count(HOSTCNT_GPU_FREE, 1);
    if (*b) vkDestroyBuffer(g.dev, *b, NULL);
    if (*m) vkFreeMemory(g.dev, *m, NULL);
    *b = VK_NULL_HANDLE;
    *m = VK_NULL_HANDLE;
    vkprof_end(HOSTPROF_VK_MEM, pf);
}
static int dbuf_make_(VkBuffer *b, VkDeviceMemory *m, VkDeviceSize size, VkBufferUsageFlags usage);
static int dbuf_make(VkBuffer *b, VkDeviceMemory *m, VkDeviceSize size, VkBufferUsageFlags usage) {
    vkprof pf = vkprof_begin();
    if (pf.on) hostprof_count(HOSTCNT_GPU_REALLOC, 1);
    double t0 = now_ms();
    int ok = dbuf_make_(b, m, size, usage);
    double dt = now_ms() - t0;
    vkprof_end(HOSTPROF_VK_MEM, pf);
    if (dt >= 2.0)   /* see realloc_note */
        fprintf(stderr, "[vk] device buffer of %.1f MiB made in %.1f ms%s\n", (double)size / 1048576.0, dt, ok ? "" : " (failed)");
    return ok;
}
static int dbuf_make_(VkBuffer *b, VkDeviceMemory *m, VkDeviceSize size, VkBufferUsageFlags usage) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    if (vkCreateBuffer(g.dev, &bi, NULL, b) != VK_SUCCESS) { *b = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g.dev, *b, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    if (!mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &ai.memoryTypeIndex) ||
        mem_alloc(&ai, m) != VK_SUCCESS) {
        *m = VK_NULL_HANDLE;
        dbuf_free(b, m);
        return 0;
    }
    if (vkBindBufferMemory(g.dev, *b, *m, 0) != VK_SUCCESS) { dbuf_free(b, m); return 0; }
    return 1;
}
/* full execution + memory dependency (buffers written by one stage, read by the next) */
static void mem_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    m.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    m.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}
static void host_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    m.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    m.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}

static int begin(VkCommandBuffer cmd) {
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return vkBeginCommandBuffer(cmd, &bi) == VK_SUCCESS;
}
/* Queues are externally synchronised: the emulation thread owns g.queue,
 * the presenter thread g.pqueue; when the device gives only one queue they
 * are the same and every use takes this lock. */
#ifdef _WIN32
static SRWLOCK g_qlock = SRWLOCK_INIT;
static void qlock(void) { if (g.shared_queue) AcquireSRWLockExclusive(&g_qlock); }
static void qunlock(void) { if (g.shared_queue) ReleaseSRWLockExclusive(&g_qlock); }
#else
static void qlock(void) {}
static void qunlock(void) {}
#endif
static VkResult queue_submit(VkQueue q, const VkSubmitInfo *si, VkFence f) {
    qlock();
    VkResult r = vkQueueSubmit(q, 1, si, f);
    qunlock();
    return r;
}
#ifdef _WIN32
/* the same, but never waits for the lock (the presenter holds it across
 * vkQueuePresentKHR, which can block for a display refresh): 0 = not
 * submitted, the queue was busy */
static int queue_submit_try(VkQueue q, const VkSubmitInfo *si, VkFence f, VkResult *r) {
    if (g.shared_queue && !TryAcquireSRWLockExclusive(&g_qlock)) return 0;
    *r = vkQueueSubmit(q, 1, si, f);
    qunlock();
    return 1;
}
#endif
/* deferred renders submitted (rframe.seq) and the newest known complete: a
 * fence signal covers every earlier submission on the queue, so all renders
 * up to g_done_seq have finished (render thread only) */
static uint64_t g_sub_seq, g_done_seq;
static void queue_idle(VkQueue q) {
    const uint64_t s = g_sub_seq;   /* read before the wait: those are all done after it */
    qlock();
    vkQueueWaitIdle(q);
    qunlock();
#ifdef _WIN32
    if (q == g.queue && GetCurrentThreadId() == g_render_tid && s > g_done_seq) g_done_seq = s;
#else
    if (q == g.queue && s > g_done_seq) g_done_seq = s;
#endif
}

/* ------------------------------------------------------------------------
 * Retired device buffers.  A per-pixel list buffer replaced by a larger one
 * is not freed where it is replaced: the renders in flight were recorded
 * with it (their descriptor sets point at it), and freeing it there meant
 * idling the queue and then vkFreeMemory on the emulation thread.  The
 * owner's Yuki no Hi 0.5.2 log: a 900 -> 1,184 MiB growth (the 3/4-full
 * grow-ahead, no overflow) was a 62.1 ms "GPU memory" stall at vblank 175666,
 * of which the new allocation was 5.2 ms; the rest was the queue idle (a
 * 26.3 ms frame in flight) and freeing the old 900 MiB, the sampled stack in
 * NtGdiDdDDIDestroyAllocation2.  Growing earlier only moves that stall.
 *
 * So the old buffer is kept (retire_buffer) until the deferred renders
 * submitted before the switch have finished (g_done_seq reaches the
 * g_sub_seq of the switch: pvr_vk_finish's fence waits, or a queue idle),
 * then handed to a worker thread that destroys the buffer and frees the
 * memory.  vkDestroyBuffer / vkFreeMemory need external synchronisation of
 * the buffer and the memory only (owned by the worker from then on), not of
 * the device.  The descriptor sets that point at it belong to the renders'
 * own pools, reset before those are recorded again, and are not used once
 * the renders have finished.  For a moment both buffers exist; when old + new
 * do not fit at once, oit_ensure first frees the retired ones (retire_flush)
 * and tries again, and then falls back to the wait-and-free path (logged).
 * ILLBLEED_VK_RETIRE=0: the wait-and-free path always (as up to 0.5.3).
 *
 * Held until a quiet moment (0.5.8).  Freeing on the worker still stalled the
 * emulation thread: the owner's Yuki no Hi 0.5.7 log, two growths in a cutscene
 * fast-forward (1,332 -> 1,546 -> 2,031 MiB, vblanks 841933 and 841949),
 * 71.6 and 82.3 ms frames of which the allocations were 7.7 and 10.6 ms; the
 * worker's frees took 59.3 and 68.0 ms, and for all of that the emulation
 * thread's next Vulkan call waited on a lock inside the driver (the sampled
 * stack: RtlAcquireSRWLockExclusive in nvoglv64).  vkFreeMemory of a buffer
 * that size holds a driver-wide lock, whichever thread calls it.  So a
 * retired buffer the GPU is done with is held, not freed, until the game
 * pauses (pvr_vk_retire_quiet: the Settings screen, a test pause), when the
 * worker frees it while only the menu is drawn; or at once when an allocation
 * fails (mem_alloc: retire_held_free, then the allocation again), when more
 * than RETIRE_HOLD_BYTES are held (the oldest goes), or at exit.
 * ILLBLEED_VK_RETIRE_HOLD=0: handed to the worker at once (as 0.5.4-0.5.7).
 * Never held when no render is in flight at the growth (code review D2-2 N3):
 * that is a load moment (the first translucent frame of every session grows
 * the pre-size buffer so), and holding it kept ~400 MB until the first pause.
 * A state load also frees the held ones (pvr_display_state_io: it stalls
 * anyway), since a failed allocation, the other way out, rarely happens on
 * Windows: an allocation past the dedicated budget usually goes to shared
 * memory instead of failing.
 * ---------------------------------------------------------------------- */
typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize size; uint64_t need; } retired_buf;
#define RETIRE_MAX 16
static retired_buf g_ret[RETIRE_MAX];   /* retired, maybe still in use by the GPU, or held (render thread only) */
static int g_nret;
static int g_ret_release;               /* retire_poll hands held buffers on (quiet moment, flush) */
static uint64_t vram_bytes(void);
static int retire_hold_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("ILLBLEED_VK_RETIRE_HOLD");
        on = !(e && *e == '0');
    }
    return on;
}
/* the most held at once: a quarter of the GPU's memory (1 GiB when unknown) */
static VkDeviceSize retire_hold_bytes(void) {
    const uint64_t v = vram_bytes();
    return v ? (VkDeviceSize)(v / 4) : (VkDeviceSize)1 << 30;
}
static unsigned g_ret_count, g_ret_fallbacks;   /* buffers retired; growths that took the wait-and-free path */
static unsigned g_ret_freed_here;               /* retired buffers freed on the render thread (no worker) */
static unsigned g_ret_unheld;                   /* retired with no render in flight: never held */
static double g_ret_switch_ms;                  /* the render thread's time of the last growth */
static int retire_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("ILLBLEED_VK_RETIRE");
        on = !(e && *e == '0');
    }
    return on;
}
static void retired_free_now(retired_buf *r) {
    if (r->buf) vkDestroyBuffer(g.dev, r->buf, NULL);
    if (r->mem) vkFreeMemory(g.dev, r->mem, NULL);
    r->buf = VK_NULL_HANDLE;
    r->mem = VK_NULL_HANDLE;
}
#ifdef _WIN32
static struct {
    SRWLOCK lock;
    CONDITION_VARIABLE work, idle;
    HANDLE thread;
    int started, n, busy;
    retired_buf q[RETIRE_MAX];
    unsigned freed;
    double last_ms, max_ms;
} RW = {SRWLOCK_INIT, CONDITION_VARIABLE_INIT, CONDITION_VARIABLE_INIT};
static DWORD WINAPI retire_thread(LPVOID arg) {
    (void)arg;
    AcquireSRWLockExclusive(&RW.lock);
    for (;;) {
        while (!RW.n) SleepConditionVariableSRW(&RW.work, &RW.lock, INFINITE, 0);
        retired_buf r = RW.q[0];
        memmove(RW.q, RW.q + 1, (size_t)(RW.n - 1) * sizeof *RW.q);
        RW.n--;
        RW.busy = 1;
        ReleaseSRWLockExclusive(&RW.lock);
        const double t0 = now_ms();
        retired_free_now(&r);
        const double dt = now_ms() - t0;
        fprintf(stderr, "[vk] the old device buffer of %.1f MiB freed on the retire thread in %.1f ms\n",
                (double)r.size / 1048576.0, dt);
        AcquireSRWLockExclusive(&RW.lock);
        RW.busy = 0;
        RW.freed++;
        RW.last_ms = dt;
        if (dt > RW.max_ms) RW.max_ms = dt;
        WakeAllConditionVariable(&RW.idle);
    }
}
#endif
/* a retired buffer the GPU is done with: to the worker (freed here when there
 * is none) */
static void retire_hand(retired_buf *r) {
#ifdef _WIN32
    AcquireSRWLockExclusive(&RW.lock);
    if (!RW.started) {
        RW.started = 1;
        RW.thread = CreateThread(NULL, 0, retire_thread, NULL, 0, NULL);
    }
    if (RW.thread && RW.n < RETIRE_MAX) {
        RW.q[RW.n++] = *r;
        WakeConditionVariable(&RW.work);
        ReleaseSRWLockExclusive(&RW.lock);
        return;
    }
    ReleaseSRWLockExclusive(&RW.lock);
#endif
    retired_free_now(r);
    g_ret_freed_here++;
}
static unsigned g_ret_held_max;      /* the most retired buffers held at once (pvr_vk_get_retire_stats) */
static unsigned g_ret_alloc_flushes; /* held buffers freed at once because an allocation failed */
/* hands on the retired buffers whose renders have all finished: all of them
 * when g_ret_release or ILLBLEED_VK_RETIRE_HOLD=0, else only the oldest
 * while more than retire_hold_bytes are held (the rest wait for a quiet
 * moment) */
static void retire_poll(void) {
    const int hold = retire_hold_on() && !g_ret_release;
    VkDeviceSize held = 0;
    if (hold)
        for (int i = 0; i < g_nret; i++) held += g_ret[i].size;
    const VkDeviceSize lim = hold ? retire_hold_bytes() : 0;
    int j = 0;
    unsigned nheld = 0;
    for (int i = 0; i < g_nret; i++) {   /* oldest first */
        if (g_ret[i].need <= g_done_seq && (!hold || held > lim)) {
            held -= g_ret[i].size;
            retire_hand(&g_ret[i]);
        } else {
            nheld += g_ret[i].need <= g_done_seq;
            g_ret[j++] = g_ret[i];
        }
    }
    g_nret = j;
    if (nheld > g_ret_held_max) g_ret_held_max = nheld;
}
/* *b / *m replaced: kept until the renders submitted so far have finished */
static void retire_buffer(VkBuffer *b, VkDeviceMemory *m, VkDeviceSize size) {
    if (g_nret == RETIRE_MAX) {   /* never in practice (a growth or two a session): make room */
        queue_idle(g.queue);
        g_ret_release = 1;
        retire_poll();
        g_ret_release = 0;
    }
    retired_buf r = {*b, *m, size, g_sub_seq};
    g_ret_count++;
    *b = VK_NULL_HANDLE;
    *m = VK_NULL_HANDLE;
    if (r.need <= g_done_seq) {
        /* no render in flight (code review D2-2 N3): a load moment, not
         * mid-play; the first translucent frame of every session replaces
         * the pre-size buffer this way, and holding it kept ~400 MB of GPU
         * memory until the first pause.  To the worker at once, as before
         * 0.5.8 */
        g_ret_unheld++;
        retire_hand(&r);
        return;
    }
    g_ret[g_nret++] = r;
    retire_poll();   /* held until a quiet moment (ILLBLEED_VK_RETIRE_HOLD=0: to the worker when the GPU is done) */
}
/* retired buffers waiting for the GPU or the worker (render thread) */
static int retire_pending(void) {
    int n = g_nret;
#ifdef _WIN32
    AcquireSRWLockExclusive(&RW.lock);
    n += RW.n + RW.busy;
    ReleaseSRWLockExclusive(&RW.lock);
#endif
    return n;
}
/* every retired buffer freed before this returns (the queue goes idle when
 * one is still in use): before an allocation that did not fit is tried again */
static void retire_flush(void) {
    if (g_nret) queue_idle(g.queue);
    g_ret_release = 1;
    retire_poll();
    g_ret_release = 0;
#ifdef _WIN32
    AcquireSRWLockExclusive(&RW.lock);
    while (RW.n || RW.busy) SleepConditionVariableSRW(&RW.idle, &RW.lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&RW.lock);
#endif
}
/* an allocation failed (mem_alloc): the held and retired buffers freed, 1
 * when there were any (then the allocation is worth trying again) */
static int retire_held_free(void) {
    if (!retire_pending()) return 0;
    g_ret_alloc_flushes++;
    static int logged;
    if (logged++ < 5) fprintf(stderr, "[vk] a GPU allocation failed: the retired buffers held are freed now and it is tried again\n");
    retire_flush();
    return 1;
}
/* a quiet moment (the game paused): the held buffers the GPU is done with go
 * to the worker, which frees them while only the menu is drawn */
void pvr_vk_retire_quiet(void) {
    if (!g_nret) return;
    g_ret_release = 1;
    retire_poll();
    g_ret_release = 0;
}

/* submit the render command buffer and wait for it */
static int submit_wait(void) {
    if (vkEndCommandBuffer(g.cmd) != VK_SUCCESS) return 0;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &g.cmd;
    vkResetFences(g.dev, 1, &g.fence);
    if (queue_submit(g.queue, &si, g.fence) != VK_SUCCESS) return 0;
    return vkWaitForFences(g.dev, 1, &g.fence, VK_TRUE, 5000000000ull) == VK_SUCCESS;
}

/* ------------------------------------------------------------------------
 * Initialisation
 * ---------------------------------------------------------------------- */
static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}
/* VK_EXT_full_screen_exclusive (needs VK_KHR_get_surface_capabilities2 on
 * the instance): the swapchain can tell the driver not to make a window
 * covering its monitor fullscreen exclusive (sc_make, display.h
 * dm_fse_disallow).  Enabling the extensions changes no rendering. */
static int g_fse_caps2, g_fse_ext;

static VkShaderModule shader(const uint32_t *code, size_t bytes) {
    VkShaderModuleCreateInfo si = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    si.codeSize = bytes;
    si.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(g.dev, &si, NULL, &m) != VK_SUCCESS) return VK_NULL_HANDLE;
    return m;
}

/* the frames of renders in flight (RF): frame 0 has g's, made by
 * init_device; the others get their own; then the timestamp queries */
static int rf_init(void) {
    rf_cur = 0;
    rf_store(0);
    VkCommandBufferAllocateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ci.commandPool = g.pool;
    ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ci.commandBufferCount = 1;
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (int k = 1; k < RF_MAX; k++) {
        rframe *f = &RF[k];
        if (vkAllocateCommandBuffers(g.dev, &ci, &f->cmd) != VK_SUCCESS) return 0;
        if (vkCreateFence(g.dev, &fi, NULL, &f->fence) != VK_SUCCESS) return 0;
        if (!buf_make(&f->ubo, sizeof(frame_ubo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 0)) return 0;
        if (!buf_make(&f->oit_hdr, OIT_HEADER_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) return 0;
        if (g.mv_ok && !buf_make(&f->mv_hdr, MV_HEADER_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) return 0;
    }
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, NULL);
    VkQueueFamilyProperties *qs = (VkQueueFamilyProperties *)calloc(nq ? nq : 1, sizeof *qs);
    if (!qs) return 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nq, qs);
    uint32_t bits = g.family < nq ? qs[g.family].timestampValidBits : 0;
    free(qs);
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(g.phys, &p);
    g.ts_ok = bits > 0 && p.limits.timestampPeriod > 0.f;
    g.ts_period = p.limits.timestampPeriod;
    g.ts_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qi.queryCount = TS_N;
    for (int k = 0; k < RF_MAX && g.ts_ok; k++)
        if (vkCreateQueryPool(g.dev, &qi, NULL, &RF[k].qpool) != VK_SUCCESS) g.ts_ok = 0;
    if (!g.ts_ok) fprintf(stderr, "[vk] no GPU timestamps on this queue: render GPU times not measured\n");
    return 1;
}
/* storage buffers in each per-frame set's layout (init_device): the frame's
 * descriptor pool holds the sum, the most one frame allocates (render_into:
 * down_set, oit_set, resolve_set, mv_set) */
static uint32_t g_sb_down, g_sb_oit, g_sb_resolve, g_sb_mv;
static uint32_t sb_count(const VkDescriptorSetLayoutBinding *b, uint32_t n) {
    uint32_t c = 0;
    for (uint32_t i = 0; i < n; i++)
        if (b[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) c += b[i].descriptorCount;
    return c;
}
#define DPOOL_STORAGE_BUFFERS (g_sb_down + g_sb_oit + g_sb_resolve + g_sb_mv)
static int init_device(void) {
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (!lib) { fprintf(stderr, "[vk] vulkan-1.dll not found\n"); return 0; }
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(lib, "vkGetInstanceProcAddr");
#endif
    if (!vkGetInstanceProcAddr) return 0;
#define LOADG(n) n = (PFN_##n)vkGetInstanceProcAddr(NULL, #n);
    VK_GLOBAL_FUNCS(LOADG)
#undef LOADG
    if (!vkCreateInstance || !vkEnumerateInstanceExtensionProperties) return 0;
    uint32_t ver = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&ver);
    if (ver < VK_API_VERSION_1_3) { fprintf(stderr, "[vk] Vulkan 1.3 loader required\n"); return 0; }

    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    VkExtensionProperties *ie = (VkExtensionProperties *)calloc(n ? n : 1, sizeof *ie);
    vkEnumerateInstanceExtensionProperties(NULL, &n, ie);
    const char *exts[3];
    uint32_t next = 0;
    if (has_ext(ie, n, VK_KHR_SURFACE_EXTENSION_NAME) && has_ext(ie, n, "VK_KHR_win32_surface")) {
        exts[next++] = VK_KHR_SURFACE_EXTENSION_NAME;
        exts[next++] = "VK_KHR_win32_surface";
        g.has_surface_ext = 1;
        if (has_ext(ie, n, "VK_KHR_get_surface_capabilities2")) {   /* g_fse_ext's prerequisite */
            exts[next++] = "VK_KHR_get_surface_capabilities2";
            g_fse_caps2 = 1;
        }
    }
    free(ie);
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = game_local_dir();   /* "illbleed-recomp", or the game's own */
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.pApplicationInfo = &app;
    ii.enabledExtensionCount = next;
    ii.ppEnabledExtensionNames = exts;
    if (vkCreateInstance(&ii, NULL, &g.inst) != VK_SUCCESS) { fprintf(stderr, "[vk] vkCreateInstance failed\n"); return 0; }
#define LOADI(n) n = (PFN_##n)vkGetInstanceProcAddr(g.inst, #n);
    VK_INSTANCE_FUNCS(LOADI)
    VK_SURFACE_FUNCS(LOADI)
#undef LOADI
    if (!vkEnumeratePhysicalDevices || !vkCreateDevice || !vkGetDeviceProcAddr) return 0;

    uint32_t nd = 0, nqueues = 1;
    vkEnumeratePhysicalDevices(g.inst, &nd, NULL);
    VkPhysicalDevice *devs = (VkPhysicalDevice *)calloc(nd ? nd : 1, sizeof *devs);
    vkEnumeratePhysicalDevices(g.inst, &nd, devs);
    /* a discrete GPU first, then any Vulkan 1.3 device with a graphics queue */
    const char *want = getenv("ILLBLEED_GPU_DEVICE");
    for (int pass = 0; pass < 2 && !g.phys; pass++)
        for (uint32_t i = 0; i < nd && !g.phys; i++) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(devs[i], &p);
            if (p.apiVersion < VK_API_VERSION_1_3) continue;
            if (want && want[0] && atoi(want) != (int)i) continue;
            if (pass == 0 && !(want && want[0]) && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) continue;
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, NULL);
            VkQueueFamilyProperties qs[32];
            if (qn > 32) qn = 32;
            vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, qs);
            for (uint32_t q = 0; q < qn; q++)
                if ((qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qs[q].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
                    g.phys = devs[i];
                    g.family = q;
                    nqueues = qs[q].queueCount;
                    snprintf(g.name, sizeof g.name, "%s", p.deviceName);
                    break;
                }
        }
    free(devs);
    if (!g.phys) { fprintf(stderr, "[vk] no Vulkan 1.3 device with a graphics queue\n"); return 0; }

    vkEnumerateDeviceExtensionProperties(g.phys, NULL, &n, NULL);
    VkExtensionProperties *de = (VkExtensionProperties *)calloc(n ? n : 1, sizeof *de);
    vkEnumerateDeviceExtensionProperties(g.phys, NULL, &n, de);
    g.has_swapchain_ext = g.has_surface_ext && has_ext(de, n, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    /* MSAA with per-pixel translucency: the list fragments carry the samples
     * that passed the depth test (post-depth coverage), else they run per sample */
    g.pdc = has_ext(de, n, "VK_EXT_post_depth_coverage");
    g_fse_ext = g.has_swapchain_ext && g_fse_caps2 && has_ext(de, n, "VK_EXT_full_screen_exclusive");
    free(de);
    VkPhysicalDeviceFeatures have;
    vkGetPhysicalDeviceFeatures(g.phys, &have);
    VkPhysicalDeviceFeatures feat;
    memset(&feat, 0, sizeof feat);
    feat.depthClamp = have.depthClamp;
    g.depth_clamp = have.depthClamp != 0;
    feat.samplerAnisotropy = have.samplerAnisotropy;   /* the texture filtering option */
    feat.fragmentStoresAndAtomics = have.fragmentStoresAndAtomics;   /* per-pixel translucency lists */
    g.oit_ok = have.fragmentStoresAndAtomics != 0;
    feat.sampleRateShading = have.sampleRateShading;   /* MSAA: punch-through edges, volume apply */
    g.sample_shading = have.sampleRateShading != 0;
    {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(g.phys, &p);
        g.max_dim = p.limits.maxImageDimension2D;
        /* sample counts every MSAA attachment (colour, depth, depth + stencil)
         * and the shader reads (colour) support, per format and usage too */
        unsigned m = p.limits.framebufferColorSampleCounts & p.limits.framebufferDepthSampleCounts &
                     p.limits.framebufferStencilSampleCounts & p.limits.sampledImageColorSampleCounts;
        struct { VkFormat f; VkImageUsageFlags u; } want[3] = {
            {COLOR_FMT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT},
            {DEPTH_FMT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT},
            {DS_FMT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT}};
        for (int i = 0; i < 3; i++) {
            VkImageFormatProperties ip;
            if (vkGetPhysicalDeviceImageFormatProperties(g.phys, want[i].f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                         want[i].u, 0, &ip) != VK_SUCCESS)
                m = 0;
            else m &= ip.sampleCounts;
        }
        g.ms_counts = g.sample_shading && g.oit_ok ? m & 14u : 0;   /* 2, 4, 8 */
    }
    VkPhysicalDeviceVulkan13Features v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    v13.dynamicRendering = VK_TRUE;
    /* the fragment shaders' discard compiles to OpDemoteToHelperInvocation
     * (glslang, SPIR-V 1.6 for Vulkan 1.3), whose capability needs this
     * feature enabled (VUID-VkShaderModuleCreateInfo-pCode-08740 under the
     * validation layer); required by Vulkan 1.3, enabled only if reported.
     * The other capabilities the shaders declare: SampleRateShading (the MSAA
     * modules, made only with sampleRateShading, above), SampleMaskPost-
     * DepthCoverage (only with VK_EXT_post_depth_coverage), ImageQuery and
     * Shader (no feature) */
    {
        VkPhysicalDeviceVulkan13Features h13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 h2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        h2.pNext = &h13;
        if (vkGetPhysicalDeviceFeatures2) vkGetPhysicalDeviceFeatures2(g.phys, &h2);
        v13.shaderDemoteToHelperInvocation = h13.shaderDemoteToHelperInvocation;
        if (!h13.shaderDemoteToHelperInvocation)
            fprintf(stderr, "[vk] the device does not report shaderDemoteToHelperInvocation (required by Vulkan 1.3): "
                            "not enabled; the shaders' discard may not be supported\n");
    }
    /* two queues when the family has them: rendering (emulation thread) and
     * presentation (presenter thread) then never wait on each other */
    const float prio[2] = {1.f, 1.f};
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = g.family;
    qi.queueCount = nqueues >= 2 ? 2 : 1;
    qi.pQueuePriorities = prio;
    const char *dexts[3];
    uint32_t ndext = 0;
    if (g.has_swapchain_ext) dexts[ndext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (g.pdc) dexts[ndext++] = "VK_EXT_post_depth_coverage";
    if (g_fse_ext) dexts[ndext++] = "VK_EXT_full_screen_exclusive";
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.pNext = &v13;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = ndext;
    di.ppEnabledExtensionNames = dexts;
    di.pEnabledFeatures = &feat;
    if (vkCreateDevice(g.phys, &di, NULL, &g.dev) != VK_SUCCESS) { fprintf(stderr, "[vk] vkCreateDevice failed\n"); return 0; }
    int missing = 0;
#define LOADD(n) n = (PFN_##n)vkGetDeviceProcAddr(g.dev, #n); if (!n) { fprintf(stderr, "[vk] missing %s\n", #n); missing = 1; }
    VK_DEVICE_FUNCS(LOADD)
#undef LOADD
    if (missing) return 0;
    if (g.has_swapchain_ext) {
#define LOADS(n) n = (PFN_##n)vkGetDeviceProcAddr(g.dev, #n); if (!n) g.has_swapchain_ext = 0;
        VK_SWAPCHAIN_FUNCS(LOADS)
#undef LOADS
    }
    vkGetDeviceQueue(g.dev, g.family, 0, &g.queue);
    g.shared_queue = qi.queueCount < 2;
    if (g.shared_queue) g.pqueue = g.queue;
    else vkGetDeviceQueue(g.dev, g.family, 1, &g.pqueue);

    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = g.family;
    if (vkCreateCommandPool(g.dev, &pi, NULL, &g.pool) != VK_SUCCESS) return 0;
    VkCommandBufferAllocateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ci.commandPool = g.pool;
    ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ci.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(g.dev, &ci, &g.cmd) != VK_SUCCESS) return 0;
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateFence(g.dev, &fi, NULL, &g.fence) != VK_SUCCESS) return 0;

    /* descriptor layouts: set 0 = texture, set 1 = frame uniforms; compute:
     * sampled source + output buffer */
    VkDescriptorSetLayoutBinding b0 = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutBinding b1 = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutBinding bd[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1;
    dl.pBindings = &b0;
    if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.tex_layout) != VK_SUCCESS) return 0;
    dl.pBindings = &b1;
    if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.ubo_layout) != VK_SUCCESS) return 0;
    dl.bindingCount = 2;
    dl.pBindings = bd;
    if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.down_layout) != VK_SUCCESS) return 0;
    /* set 2 of the draw layout: per-pixel lists (fragments, heads); the
     * resolve: the same two buffers and the colour image */
    VkDescriptorSetLayoutBinding bo[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    VkDescriptorSetLayoutBinding br[3] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                          {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    g_sb_down = sb_count(bd, 2);
    g_sb_oit = sb_count(bo, 2);
    g_sb_resolve = sb_count(br, 3);
    dl.bindingCount = 2;
    dl.pBindings = bo;
    if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.oit_layout) != VK_SUCCESS) return 0;
    dl.bindingCount = 3;
    dl.pBindings = br;
    if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.resolve_layout) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout sets[3] = {g.tex_layout, g.ubo_layout, g.oit_layout};
    VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push_draw)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 3;
    pl.pSetLayouts = sets;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(g.dev, &pl, NULL, &g.layout) != VK_SUCCESS) return 0;
    VkPushConstantRange prd = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push_down)};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &g.down_layout;
    pl.pPushConstantRanges = &prd;
    if (vkCreatePipelineLayout(g.dev, &pl, NULL, &g.down_pl_layout) != VK_SUCCESS) return 0;
    VkPushConstantRange prr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 2 * sizeof(uint32_t)};
    pl.pSetLayouts = &g.resolve_layout;
    pl.pPushConstantRanges = &prr;
    if (vkCreatePipelineLayout(g.dev, &pl, NULL, &g.resolve_pl_layout) != VK_SUCCESS) return 0;

    g.vs = shader(k_pvr_vert_spv, sizeof k_pvr_vert_spv);
    g.fs = shader(k_pvr_frag_spv, sizeof k_pvr_frag_spv);
    g.cs = shader(k_pvr_down_spv, sizeof k_pvr_down_spv);
    g.fs_oit = shader(k_pvr_frag_oit_spv, sizeof k_pvr_frag_oit_spv);
    g.vs_noseq = shader(k_pvr_vert_noseq_spv, sizeof k_pvr_vert_noseq_spv);
    g.cs_resolve = shader(k_pvr_oit_resolve_spv, sizeof k_pvr_oit_resolve_spv);
    if (!g.vs || !g.vs_noseq || !g.fs || !g.cs || !g.fs_oit || !g.cs_resolve) return 0;
    VkComputePipelineCreateInfo cp = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cp.stage.module = g.cs;
    cp.stage.pName = "main";
    cp.layout = g.down_pl_layout;
    if (vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &cp, NULL, &g.down_pipe) != VK_SUCCESS) return 0;
    cp.stage.module = g.cs_resolve;
    cp.layout = g.resolve_pl_layout;
    if (vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &cp, NULL, &g.resolve_pipe) != VK_SUCCESS) return 0;
    if (!buf_make(&g.oit_hdr, OIT_HEADER_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) return 0;
    /* the presenter's area filter (also pvr_vk_read_slot_scaled); optional */
    g.cs_present = shader(k_pvr_present_down_spv, sizeof k_pvr_present_down_spv);
    if (g.cs_present) {
        VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                             {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
        dl.bindingCount = 2;
        dl.pBindings = b;
        VkPushConstantRange pp = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo ppl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ppl.setLayoutCount = 1;
        ppl.pSetLayouts = &g.pd_dlayout;
        ppl.pushConstantRangeCount = 1;
        ppl.pPushConstantRanges = &pp;
        if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.pd_dlayout) == VK_SUCCESS &&
            vkCreatePipelineLayout(g.dev, &ppl, NULL, &g.pd_playout) == VK_SUCCESS) {
            cp.stage.module = g.cs_present;
            cp.layout = g.pd_playout;
            if (vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &cp, NULL, &g.pd_pipe) != VK_SUCCESS) g.pd_pipe = VK_NULL_HANDLE;
        }
    }
    /* the presenter's display gamma (also pvr_vk_read_slot_presented); optional:
     * without it the gamma option has no effect on the Vulkan picture (logged) */
    g.cs_gamma = shader(k_pvr_present_gamma_spv, sizeof k_pvr_present_gamma_spv);
    if (g.cs_gamma) {
        VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                             {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
        dl.bindingCount = 2;
        dl.pBindings = b;
        VkPushConstantRange pp = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 2 * sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo ppl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ppl.setLayoutCount = 1;
        ppl.pSetLayouts = &g.pg_dlayout;
        ppl.pushConstantRangeCount = 1;
        ppl.pPushConstantRanges = &pp;
        if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.pg_dlayout) == VK_SUCCESS &&
            vkCreatePipelineLayout(g.dev, &ppl, NULL, &g.pg_playout) == VK_SUCCESS) {
            cp.stage.module = g.cs_gamma;
            cp.layout = g.pg_playout;
            if (vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &cp, NULL, &g.pg_pipe) != VK_SUCCESS) g.pg_pipe = VK_NULL_HANDLE;
        }
    }
    if (!g.pg_pipe) fprintf(stderr, "[vk] no presentation gamma pipeline: the gamma option does not apply\n");
    /* the presenter's console dither (hostopt.h dither); optional the same way */
    g.cs_dither = shader(k_pvr_present_dither_spv, sizeof k_pvr_present_dither_spv);
    if (g.cs_dither) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
        dl.bindingCount = 1;
        dl.pBindings = &b;
        VkPushConstantRange pp = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 5 * sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo ppl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ppl.setLayoutCount = 1;
        ppl.pSetLayouts = &g.pt_dlayout;
        ppl.pushConstantRangeCount = 1;
        ppl.pPushConstantRanges = &pp;
        if (vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.pt_dlayout) == VK_SUCCESS &&
            vkCreatePipelineLayout(g.dev, &ppl, NULL, &g.pt_playout) == VK_SUCCESS) {
            cp.stage.module = g.cs_dither;
            cp.layout = g.pt_playout;
            if (vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &cp, NULL, &g.pt_pipe) != VK_SUCCESS) g.pt_pipe = VK_NULL_HANDLE;
        }
    }
    if (!g.pt_pipe) fprintf(stderr, "[vk] no console dither pipeline: the dither option does not apply\n");
    /* MSAA (see "Anti-aliasing"): list fragments with their sample mask, a
     * resolve that blends per sample, the volume apply per sample */
    if (g.ms_counts) {
        g.fs_oit_ms = g.pdc ? shader(k_pvr_frag_oit_pdc_spv, sizeof k_pvr_frag_oit_pdc_spv)
                            : shader(k_pvr_frag_oit_ms_spv, sizeof k_pvr_frag_oit_ms_spv);
        g.mv_tr_oit_ms_fs = g.pdc ? shader(k_pvr_mv_tr_oit_pdc_spv, sizeof k_pvr_mv_tr_oit_pdc_spv)
                                  : shader(k_pvr_mv_tr_oit_ms_spv, sizeof k_pvr_mv_tr_oit_ms_spv);
        g.mv_apply_ms_fs = shader(k_pvr_mv_apply_ms_spv, sizeof k_pvr_mv_apply_ms_spv);
        g.cs_resolve_ms = shader(k_pvr_oit_resolve_ms_spv, sizeof k_pvr_oit_resolve_ms_spv);
        VkDescriptorSetLayoutBinding brm[4] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                               {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                               {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
                                               {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
        if (sb_count(brm, 4) > g_sb_resolve) g_sb_resolve = sb_count(brm, 4);
        dl.bindingCount = 4;
        dl.pBindings = brm;
        VkPushConstantRange prm = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(uint32_t)};
        VkPipelineLayoutCreateInfo pm = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pm.setLayoutCount = 1;
        pm.pSetLayouts = &g.resolve_ms_layout;
        pm.pushConstantRangeCount = 1;
        pm.pPushConstantRanges = &prm;
        int ok = g.fs_oit_ms && g.mv_tr_oit_ms_fs && g.mv_apply_ms_fs && g.cs_resolve_ms &&
                 vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.resolve_ms_layout) == VK_SUCCESS &&
                 vkCreatePipelineLayout(g.dev, &pm, NULL, &g.resolve_ms_pl_layout) == VK_SUCCESS;
        if (ok) {
            cp.stage.module = g.cs_resolve_ms;
            cp.layout = g.resolve_ms_pl_layout;
            ok = vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &cp, NULL, &g.resolve_ms_pipe) == VK_SUCCESS;
        }
        if (!ok) {
            fprintf(stderr, "[vk] MSAA shaders unavailable: MSAA off on this device\n");
            g.ms_counts = 0;
        }
    }

    /* modifier volume frames (pvr_mv.frag): set 0 = the textures of both
     * parameter sets; set 2 = per-pixel lists (translucency, translucent
     * volumes) and the inside colour.  Without D32_SFLOAT_S8_UINT or fragment
     * atomics, volumes are dropped on this device. */
    {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g.phys, DS_FMT, &fp);
        int ok = g.oit_ok && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
        VkDescriptorSetLayoutBinding bt[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                              {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
        VkDescriptorSetLayoutBinding bm[5];
        for (uint32_t k = 0; k < 5; k++) {
            bm[k].binding = k;
            bm[k].descriptorType = k == 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bm[k].descriptorCount = 1;
            bm[k].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            bm[k].pImmutableSamplers = NULL;
        }
        dl.bindingCount = 2;
        dl.pBindings = bt;
        ok = ok && vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.mvtex_layout) == VK_SUCCESS;
        g_sb_mv = sb_count(bm, 5);
        dl.bindingCount = 5;
        dl.pBindings = bm;
        ok = ok && vkCreateDescriptorSetLayout(g.dev, &dl, NULL, &g.mvset_layout) == VK_SUCCESS;
        VkDescriptorSetLayout msets[3] = {g.mvtex_layout, g.ubo_layout, g.mvset_layout};
        VkPipelineLayoutCreateInfo mpl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        mpl.setLayoutCount = 3;
        mpl.pSetLayouts = msets;
        mpl.pushConstantRangeCount = 1;
        mpl.pPushConstantRanges = &pr;
        ok = ok && vkCreatePipelineLayout(g.dev, &mpl, NULL, &g.mv_layout) == VK_SUCCESS;
        if (ok) {
            g.mv_vs = shader(k_pvr_mv_vert_spv, sizeof k_pvr_mv_vert_spv);
            g.mv_op_fs = shader(k_pvr_mv_op_spv, sizeof k_pvr_mv_op_spv);
            g.mv_tr_fs = shader(k_pvr_mv_tr_spv, sizeof k_pvr_mv_tr_spv);
            g.mv_tr_oit_fs = shader(k_pvr_mv_tr_oit_spv, sizeof k_pvr_mv_tr_oit_spv);
            g.mv_list_fs = shader(k_pvr_mv_list_spv, sizeof k_pvr_mv_list_spv);
            g.mv_apply_fs = shader(k_pvr_mv_apply_spv, sizeof k_pvr_mv_apply_spv);
            g.mv_vs_noseq = shader(k_pvr_mv_vert_noseq_spv, sizeof k_pvr_mv_vert_noseq_spv);
            g.mv_vs_z = shader(k_pvr_mv_vert_z_spv, sizeof k_pvr_mv_vert_z_spv);
            g.mv_vs_pos = shader(k_pvr_mv_vert_pos_spv, sizeof k_pvr_mv_vert_pos_spv);
            ok = g.mv_vs && g.mv_vs_noseq && g.mv_vs_z && g.mv_vs_pos && g.mv_op_fs && g.mv_tr_fs && g.mv_tr_oit_fs && g.mv_list_fs && g.mv_apply_fs &&
                 buf_make(&g.mv_hdr, MV_HEADER_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1);
        }
        g.mv_ok = ok;
        if (!ok) fprintf(stderr, "[vk] modifier volumes unsupported on this device: dropped\n");
    }

    /* samplers: point / linear (trilinear between mip levels, as the
     * software sampler) x repeat / mirror / clamp per axis */
    static const VkSamplerAddressMode modes[3] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
                                                  VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    for (int f = 0; f < 2; f++)
        for (int u = 0; u < 3; u++)
            for (int v = 0; v < 3; v++) {
                VkSamplerCreateInfo s = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
                s.magFilter = s.minFilter = f ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
                s.mipmapMode = f ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
                s.addressModeU = modes[u];
                s.addressModeV = modes[v];
                s.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
                s.maxLod = VK_LOD_CLAMP_NONE;
                if (vkCreateSampler(g.dev, &s, NULL, &g.samplers[f * 9 + u * 3 + v]) != VK_SUCCESS) return 0;
                if (f && have.samplerAnisotropy) {   /* the same, anisotropic (hostopt.h) */
                    s.anisotropyEnable = VK_TRUE;
                    s.maxAnisotropy = 16.f;
                    if (vkCreateSampler(g.dev, &s, NULL, &g.samplers[18 + u * 3 + v]) != VK_SUCCESS) return 0;
                    s.anisotropyEnable = VK_FALSE;
                    s.maxAnisotropy = 0.f;
                }
                /* level 0 only: a texture with generated mipmaps (smooth_textures) as the game sees it */
                s.maxLod = 0.f;
                s.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
                if (vkCreateSampler(g.dev, &s, NULL, &g.samplers[SMP_LEVEL0 + (f ? 0 : 9) + u * 3 + v]) != VK_SUCCESS)
                    return 0;
            }
    {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g.phys, TEXEL_FMT, &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                          VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        g.genmip_ok = (fp.optimalTilingFeatures & need) == need;
        if (!g.genmip_ok) fprintf(stderr, "[vk] smooth_textures unsupported on this device (no linear blit)\n");
    }
    VkSamplerCreateInfo s = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    s.magFilter = s.minFilter = VK_FILTER_NEAREST;
    s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(g.dev, &s, NULL, &g.point) != VK_SUCCESS) return 0;
    if (!buf_make(&g.ubo, sizeof(frame_ubo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 0)) return 0;
    /* texture staging sized for a scene start's burst up front: growing it
     * later (a new host-visible allocation, mapped) took ~14 ms inside a render */
    if (!buf_ensure(&g.staging, (VkDeviceSize)32 << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0)) return 0;
    if (!img_make(&g.white, 1, 1, 1, TEXEL_FMT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                  VK_IMAGE_ASPECT_COLOR_BIT))
        return 0;
    return rf_init();
}

/* Pipeline cache (see "Pipeline cache and warm-up" below): pipelines are
 * built through it, on the emulation thread when a frame first needs one or
 * on the warm-up thread from the list of an earlier run; a slot is filled
 * once (compare-exchange) and the loser of a race destroys its copy. */
static VkPipelineCache pc_cache(void);
static void pc_note(int kind, int idx);   /* a pipeline the emulation thread had to create */
/* MSAA kinds: the ms_* slots, per sample shading (_SS), at the sample count of
 * the setting; the warm-up builds them at the count asked for at start */
enum { PCK_MAIN, PCK_MV_OP, PCK_MV_TR, PCK_MV_MISC, PCK_MS_MAIN, PCK_MS_MAIN_SS, PCK_MS_MV_OP, PCK_MS_MV_OP_SS, PCK_MS_MV_TR,
       PCK_MS_MV_TR_SS, PCK_MS_MV_MISC, PCK_KINDS };
#ifdef _WIN32
static SRWLOCK g_ms_lock = SRWLOCK_INIT;   /* the warm-up thread publishing into ms_* against ms_pipes_free */
#endif
static VkPipeline slot_get(VkPipeline *slot) {
#ifdef _WIN32
    return (VkPipeline)InterlockedCompareExchangePointer((PVOID volatile *)slot, NULL, NULL);
#else
    return *slot;
#endif
}
static VkPipeline slot_publish(VkPipeline *slot, VkPipeline p) {
    if (!p) return slot_get(slot);
#ifdef _WIN32
    VkPipeline old = (VkPipeline)InterlockedCompareExchangePointer((PVOID volatile *)slot, (PVOID)p, NULL);
#else
    VkPipeline old = *slot ? *slot : (*slot = p, VK_NULL_HANDLE);
#endif
    if (!old) return p;
    vkDestroyPipeline(g.dev, p, NULL);
    return old;
}

static VkPipeline build_pipeline(int key);
static VkPipeline build_pipeline_ex(int key, int samples, int ss);
/* blend: 0 none, 1 hardware blend src/dst, 2 per-pixel list building (OIT_PIPE);
 * ss: punch-through under MSAA, shaded per sample (its alpha test per sample) */
static VkPipeline pipeline(int blend, unsigned src, unsigned dst, int ss) {
    int key = blend == 2 ? OIT_PIPE : blend ? 1 + (int)(src & 7) * 8 + (int)(dst & 7) : 0;
    if (g.fms > 1) {   /* MSAA: built on first use for this sample count (the emulation thread only) */
        VkPipeline *s = &g.ms_pipes[ss ? 1 : 0][key], p = slot_get(s);
        if (!p) {
            hostprof_count(HOSTCNT_PIPELINE, 1);
            pc_note(ss ? PCK_MS_MAIN_SS : PCK_MS_MAIN, key);
            vkprof pf = vkprof_begin();
            p = slot_publish(s, build_pipeline_ex(key, g.fms, ss));
            vkprof_end(HOSTPROF_VK_PIPE, pf);
        }
        return p;
    }
    VkPipeline p = slot_get(&g.pipes[key]);
    if (p) return p;
    hostprof_count(HOSTCNT_PIPELINE, 1);
    pc_note(PCK_MAIN, key);
    vkprof pf = vkprof_begin();
    p = slot_publish(&g.pipes[key], build_pipeline(key));
    vkprof_end(HOSTPROF_VK_PIPE, pf);
    return p;
}
/* the pipeline of g.pipes[key] (any thread) */
static VkPipeline build_pipeline(int key) { return build_pipeline_ex(key, 1, 0); }
static VkPipeline build_pipeline_ex(int key, int samples, int ss) {
    const int blend = key == OIT_PIPE ? 2 : key ? 1 : 0;
    const unsigned src = key && key != OIT_PIPE ? (unsigned)(key - 1) / 8 : 0, dst = key && key != OIT_PIPE ? (unsigned)(key - 1) % 8 : 0;
    static const VkBlendFactor fsrc[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_DST_COLOR,
                                          VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    static const VkBlendFactor fdst[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR,
                                          VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = blend == 2 ? g.vs : g.vs_noseq;   /* the triangle number for the lists only */
    st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = blend == 2 ? (samples > 1 ? g.fs_oit_ms : g.fs_oit) : g.fs;
    st[1].pName = "main";
    VkVertexInputBindingDescription bind = {0, sizeof(gpu_vtx), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription at[6] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu_vtx, x)},  {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu_vtx, depth)},
        {2, 0, VK_FORMAT_R32_SFLOAT, offsetof(gpu_vtx, z)},     {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu_vtx, u)},
        {4, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(gpu_vtx, base)}, {5, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(gpu_vtx, offset)}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &bind;
    vi.vertexAttributeDescriptionCount = 6;
    vi.pVertexAttributeDescriptions = at;
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.depthClampEnable = g.depth_clamp ? VK_TRUE : VK_FALSE;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;   /* culling is resolved in the render list */
    rs.lineWidth = 1.f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = (VkSampleCountFlagBits)(samples > 1 ? samples : 1);
    if (samples > 1 && ss) {
        ms.sampleShadingEnable = VK_TRUE;
        ms.minSampleShading = 1.f;
    }
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendAttachmentState att;
    memset(&att, 0, sizeof att);
    att.colorWriteMask = blend == 2 ? 0 : 0xF;   /* list building writes no colour */
    if (blend == 1) {
        att.blendEnable = VK_TRUE;
        att.srcColorBlendFactor = att.srcAlphaBlendFactor = fsrc[src & 7];
        att.dstColorBlendFactor = att.dstAlphaBlendFactor = fdst[dst & 7];
        att.colorBlendOp = att.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &att;
    static const VkDynamicState dyn[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                          VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 4;
    dy.pDynamicStates = dyn;
    VkFormat cf = COLOR_FMT;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &cf;
    ri.depthAttachmentFormat = DEPTH_FMT;
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.pNext = &ri;
    gp.stageCount = 2;
    gp.pStages = st;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pDepthStencilState = &ds;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = g.layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g.dev, pc_cache(), 1, &gp, NULL, &p) != VK_SUCCESS) return VK_NULL_HANDLE;
    return p;
}

/* Pipelines of frames with modifier volumes (pvr_mv.vert / .frag, vertex
 * layout with the second parameter set, D32_SFLOAT_S8_UINT).  First
 * rendering (colour, inside colour, depth + stencil): MVP_OP draws opaque /
 * punch-through polygons and writes stencil bit 7 = affected (reference per
 * draw); MVP_TOGGLE inverts bit 1 (parity) where a volume triangle is in
 * front of the depth (GREATER, no depth write); MVP_CLOSE_INCL / _EXCL fold
 * bit 1 into bit 0 (inside) over the volume's bounding box and clear it.
 * Second rendering (colour, depth + stencil): MVP_APPLY copies the inside
 * colour where the stencil is 0x81, MVP_TR draws translucent polygons
 * (blend 2 = per-pixel lists).  MVP_LIST (no attachments) builds the
 * translucent volume lists. */
static VkPipeline build_mv_pipeline(int kind, int blend, unsigned src, unsigned dst);
static VkPipeline build_mv_pipeline_ex(int kind, int blend, unsigned src, unsigned dst, int samples, int ss);
static VkPipeline mv_pipeline_ss(int kind, int blend, unsigned src, unsigned dst, int ss) {
    if (g.fms > 1) {   /* MSAA (see pipeline()); the translucent volume lists are drawn 1x without attachments */
        int k = ss ? 1 : 0;
        VkPipeline *s = kind == MVP_OP ? &g.ms_mv_op[k][blend ? 1 + (int)(src & 7) * 8 + (int)(dst & 7) : 0]
                      : kind == MVP_TR ? &g.ms_mv_tr[k][blend == 2 ? OIT_PIPE : blend ? 1 + (int)(src & 7) * 8 + (int)(dst & 7) : 0]
                      : kind == MVP_LIST ? &g.mv_list_noatt : &g.ms_mv_misc[kind];
        VkPipeline p = slot_get(s);
        if (!p) {
            hostprof_count(HOSTCNT_PIPELINE, 1);
            pc_note(kind == MVP_OP ? PCK_MS_MV_OP + k : kind == MVP_TR ? PCK_MS_MV_TR + k : PCK_MS_MV_MISC,
                    kind == MVP_OP ? (blend ? 1 + (int)(src & 7) * 8 + (int)(dst & 7) : 0)
                    : kind == MVP_TR ? (blend == 2 ? OIT_PIPE : blend ? 1 + (int)(src & 7) * 8 + (int)(dst & 7) : 0)
                                     : kind);
            vkprof pf = vkprof_begin();
            p = slot_publish(s, build_mv_pipeline_ex(kind, blend, src, dst, g.fms, ss));
            vkprof_end(HOSTPROF_VK_PIPE, pf);
        }
        return p;
    }
    VkPipeline *slot;
    int pk, idx;
    if (kind == MVP_OP) { pk = PCK_MV_OP; idx = blend ? 1 + (int)(src & 7) * 8 + (int)(dst & 7) : 0; slot = &g.mv_op_pipes[idx]; }
    else if (kind == MVP_TR) {
        pk = PCK_MV_TR;
        idx = blend == 2 ? OIT_PIPE : blend ? 1 + (int)(src & 7) * 8 + (int)(dst & 7) : 0;
        slot = &g.mv_tr_pipes[idx];
    } else { pk = PCK_MV_MISC; idx = kind; slot = &g.mv_misc[kind]; }
    VkPipeline p = slot_get(slot);
    if (p) return p;
    hostprof_count(HOSTCNT_PIPELINE, 1);
    pc_note(pk, idx);
    vkprof pf = vkprof_begin();
    p = slot_publish(slot, build_mv_pipeline(kind, blend, src, dst));
    vkprof_end(HOSTPROF_VK_PIPE, pf);
    return p;
}
static VkPipeline mv_pipeline(int kind, int blend, unsigned src, unsigned dst) {
    return mv_pipeline_ss(kind, blend, src, dst, 0);
}
/* a modifier volume frame pipeline (any thread) */
static VkPipeline build_mv_pipeline(int kind, int blend, unsigned src, unsigned dst) {
    return build_mv_pipeline_ex(kind, blend, src, dst, 1, 0);
}
/* samples > 1: MSAA; MVP_LIST then has no attachments and rasterises 1x
 * (pixel centres, as without MSAA: a pixel's parity must not count both
 * triangles of a shared edge) */
static VkPipeline build_mv_pipeline_ex(int kind, int blend, unsigned src, unsigned dst, int samples, int ss) {
    static const VkBlendFactor fsrc[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_DST_COLOR,
                                          VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    static const VkBlendFactor fdst[8] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR,
                                          VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
                                          VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    VkShaderModule fs = VK_NULL_HANDLE;
    const int ms = samples > 1, noatt = ms && kind == MVP_LIST;
    switch (kind) {
    case MVP_OP: fs = g.mv_op_fs; break;
    case MVP_APPLY: fs = ms ? g.mv_apply_ms_fs : g.mv_apply_fs; break;
    case MVP_TR: fs = blend == 2 ? (ms ? g.mv_tr_oit_ms_fs : g.mv_tr_oit_fs) : g.mv_tr_fs; break;
    case MVP_LIST: fs = g.mv_list_fs; break;
    default: break;   /* toggle / close: no fragment shader */
    }
    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    /* each kind's vertex shader writes only what its fragment shader reads
     * (pvr_mv.vert's variants): the triangle number for the lists, 1/w
     * alone for the volume lists, the position alone for the apply and the
     * stencil-only kinds */
    st[0].module = kind == MVP_TR ? (blend == 2 ? g.mv_vs : g.mv_vs_noseq)
                 : kind == MVP_OP ? g.mv_vs_noseq
                 : kind == MVP_LIST ? g.mv_vs_z
                                    : g.mv_vs_pos;
    st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = fs;
    st[1].pName = "main";
    VkVertexInputBindingDescription bind = {0, sizeof(gpu_vtx), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription at[9] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu_vtx, x)},  {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu_vtx, depth)},
        {2, 0, VK_FORMAT_R32_SFLOAT, offsetof(gpu_vtx, z)},     {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu_vtx, u)},
        {4, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(gpu_vtx, base)}, {5, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(gpu_vtx, offset)},
        {6, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(gpu_vtx, u2)}, {7, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(gpu_vtx, base2)},
        {8, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(gpu_vtx, offset2)}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &bind;
    /* the attributes the kind's vertex shader reads (in location order):
     * all 9, inPos + inDepthW + inZ (MVP_LIST), inPos + inDepthW (the rest) */
    vi.vertexAttributeDescriptionCount = st[0].module == g.mv_vs_z ? 3 : st[0].module == g.mv_vs_pos ? 2 : 9;
    vi.pVertexAttributeDescriptions = at;
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.depthClampEnable = g.depth_clamp ? VK_TRUE : VK_FALSE;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.f;
    VkPipelineMultisampleStateCreateInfo mss = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    mss.rasterizationSamples = (VkSampleCountFlagBits)(ms && !noatt ? samples : 1);
    if (ms && ss && (kind == MVP_OP || kind == MVP_TR)) {
        mss.sampleShadingEnable = VK_TRUE;
        mss.minSampleShading = 1.f;
    }
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = kind != MVP_APPLY && kind != MVP_LIST;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    ds.stencilTestEnable = kind != MVP_TR && kind != MVP_LIST;
    VkStencilOpState so;
    memset(&so, 0, sizeof so);
    so.failOp = so.depthFailOp = so.passOp = VK_STENCIL_OP_KEEP;
    so.compareOp = VK_COMPARE_OP_ALWAYS;
    switch (kind) {
    case MVP_OP: so.passOp = VK_STENCIL_OP_REPLACE; so.writeMask = 0x80; break;   /* reference: affected */
    case MVP_TOGGLE: so.passOp = VK_STENCIL_OP_INVERT; so.writeMask = 0x02; break;
    case MVP_CLOSE_INCL:   /* where bit 1: bits 1:0 = 01 */
        so.compareOp = VK_COMPARE_OP_NOT_EQUAL; so.compareMask = 0x02; so.passOp = VK_STENCIL_OP_REPLACE;
        so.writeMask = 0x03; so.reference = 0x01;
        break;
    case MVP_CLOSE_EXCL:   /* where bit 1: bits 1:0 = 00 */
        so.compareOp = VK_COMPARE_OP_NOT_EQUAL; so.compareMask = 0x02; so.passOp = VK_STENCIL_OP_ZERO;
        so.writeMask = 0x03; so.reference = 0x00;
        break;
    case MVP_APPLY:
        so.compareOp = VK_COMPARE_OP_EQUAL; so.compareMask = 0x81; so.reference = 0x81;
        break;
    default: break;
    }
    ds.front = ds.back = so;
    VkPipelineColorBlendAttachmentState att[2];
    memset(att, 0, sizeof att);
    uint32_t ncol = noatt ? 0 : (kind == MVP_APPLY || kind == MVP_TR || kind == MVP_LIST) ? 1 : 2;
    att[0].colorWriteMask = (kind == MVP_TOGGLE || kind == MVP_CLOSE_INCL || kind == MVP_CLOSE_EXCL || kind == MVP_LIST ||
                             (kind == MVP_TR && blend == 2)) ? 0 : 0xF;
    att[1].colorWriteMask = kind == MVP_OP ? 0xF : 0;
    if (blend == 1) {
        att[0].blendEnable = VK_TRUE;
        att[0].srcColorBlendFactor = att[0].srcAlphaBlendFactor = fsrc[src & 7];
        att[0].dstColorBlendFactor = att[0].dstAlphaBlendFactor = fdst[dst & 7];
        att[0].colorBlendOp = att[0].alphaBlendOp = VK_BLEND_OP_ADD;
        if (kind == MVP_OP) {   /* the inside colour blends as the colour would */
            VkColorComponentFlags m = att[1].colorWriteMask;
            att[1] = att[0];
            att[1].colorWriteMask = m;
        }
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = ncol;
    cb.pAttachments = att;
    VkDynamicState dyn[5] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
                             VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = kind == MVP_LIST ? 2 : kind == MVP_OP ? 5 : 4;
    dy.pDynamicStates = dyn;
    VkFormat cf[2] = {COLOR_FMT, COLOR_FMT};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = ncol;
    ri.pColorAttachmentFormats = cf;
    ri.depthAttachmentFormat = kind == MVP_LIST ? VK_FORMAT_UNDEFINED : DS_FMT;
    ri.stencilAttachmentFormat = kind == MVP_LIST ? VK_FORMAT_UNDEFINED : DS_FMT;
    VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.pNext = &ri;
    gp.stageCount = fs ? 2 : 1;
    gp.pStages = st;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &mss;
    gp.pDepthStencilState = kind == MVP_LIST ? NULL : &ds;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = g.mv_layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g.dev, pc_cache(), 1, &gp, NULL, &p) != VK_SUCCESS) return VK_NULL_HANDLE;
    return p;
}

/* ------------------------------------------------------------------------
 * Pipeline cache and warm-up
 *
 * A pipeline is otherwise built the first time a frame needs it, inside the
 * render (milliseconds each on a cold driver, at scene starts).  One file
 * keeps the VkPipelineCache data and the pipeline keys used so far (a bit
 * per slot of g.pipes / g.mv_*_pipes / g.mv_misc): at start a background
 * thread builds every listed pipeline through the cache before the game
 * asks for it, and the file is rewritten (temporary file + rename) a few
 * seconds after the emulation thread had to build a new one, and at exit.
 * ILLBLEED_PIPELINE_CACHE=<file> (0: off); default illbleed_pipelines.bin
 * beside the executable, or %LOCALAPPDATA%\illbleed-recomp if that folder is
 * not writable.  The header (pipecache.h) holds the vendor and device IDs,
 * the driver version, the pipelineCacheUUID, a digest of our SPIR-V and a
 * digest of the pipeline key layout.  The key list is kept whenever the key
 * layout matches, even when the shaders changed (an update): the warm-up
 * then builds every listed pipeline at start instead of the emulation
 * thread meeting them one by one in play.  The cache data is kept for the
 * same device and driver, shaders changed or not (the driver validates it
 * and looks entries up by its own hashes: unchanged shaders hit); another
 * key layout drops the whole file, another device or driver the data.
 * ---------------------------------------------------------------------- */
#define PC_LAYOUT 2u   /* bump when the meaning of a key (slot index) changes (2: MSAA kinds) */
_Static_assert(PC_KEY_KINDS == PCK_KINDS, "pipecache.h PC_KEY_KINDS");
_Static_assert(PC_UUID_SIZE == VK_UUID_SIZE, "pipecache.h PC_UUID_SIZE");
#define PC_LOAD_WAIT_MS 2000.0   /* a state load waits at most this long for the warm-up */
static struct {
    int state;                /* 0 not set up, 1 on, -1 off */
    VkPipelineCache cache;
    char path[1024];
    uint64_t keys[PCK_KINDS][2];
    volatile long dirty;
    uint32_t loaded_keys;
    volatile long warmed;
    int ms_s;                 /* MSAA sample count the warm-up builds the MSAA kinds at (1: none) */
    int had_data;             /* the cache started from the file's data */
    int rewrite;              /* the file is from other shaders or the old format: rewrite after the warm-up */
    int shaders_changed;      /* the file is from other shaders */
    double warm_ms;
#ifdef _WIN32
    HANDLE thread, event, done;   /* done: set when the warm-up has finished (manual reset) */
    SRWLOCK lock;
#endif
} PC;

static VkPipelineCache pc_cache(void) { return PC.state > 0 ? PC.cache : VK_NULL_HANDLE; }
#define pvk_fnv64 pc_fnv64
static uint64_t pc_shader_digest(void) {
    uint64_t h = PC_FNV_BASIS;
#define D(a) h = pvk_fnv64(h, a, sizeof a);
    D(k_pvr_vert_spv) D(k_pvr_frag_spv) D(k_pvr_frag_oit_spv) D(k_pvr_down_spv) D(k_pvr_oit_resolve_spv)
    D(k_pvr_mv_vert_spv) D(k_pvr_mv_op_spv) D(k_pvr_mv_tr_spv) D(k_pvr_mv_tr_oit_spv) D(k_pvr_mv_list_spv)
    D(k_pvr_mv_apply_spv) D(k_pvr_vert_noseq_spv) D(k_pvr_mv_vert_noseq_spv) D(k_pvr_mv_vert_z_spv) D(k_pvr_mv_vert_pos_spv)
#undef D
    return h;
}
/* the key layout: what a key (slot index) means */
static const uint32_t k_pc_layout[4] = {PC_LAYOUT, (uint32_t)sizeof(gpu_vtx), (uint32_t)sizeof(push_draw), OIT_PIPE};
/* "ILBPIPE1" files' digest: the shaders, then the key layout, in one hash */
static uint64_t pc_v1_digest(void) { return pvk_fnv64(pc_shader_digest(), k_pc_layout, sizeof k_pc_layout); }
static void pc_ident(pc_header *h) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(g.phys, &p);
    memset(h, 0, sizeof *h);
    memcpy(h->magic, PC_MAGIC, 8);
    h->layout = PC_LAYOUT;
    h->vendor = p.vendorID;
    h->device = p.deviceID;
    h->driver = p.driverVersion;
    memcpy(h->uuid, p.pipelineCacheUUID, VK_UUID_SIZE);
    h->shader_digest = pc_shader_digest();
    h->key_digest = pvk_fnv64(PC_FNV_BASIS, k_pc_layout, sizeof k_pc_layout);
}

#ifdef _WIN32
/* default location: beside the executable if that folder takes a file, else %LOCALAPPDATA% */
static int pc_default_path(char *out, size_t n) {
    char exe[1024];
    DWORD len = GetModuleFileNameA(NULL, exe, sizeof exe);
    if (len && len < sizeof exe) {
        char *slash = strrchr(exe, '\\');
        if (slash) {
            slash[1] = 0;
            snprintf(out, n, "%s%s", exe, game_pipelines_name());
            if (strcmp(game_pipelines_name(), GAME_FIRST_PIPELINES)) {
                char old[1100];
                snprintf(old, sizeof old, "%s" GAME_FIRST_PIPELINES, exe);
                oldname_copy(out, old);
            }
            if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return 1;   /* there already */
            char probe[1100];
            snprintf(probe, sizeof probe, "%s%s.probe", exe, game_pipelines_name());
            HANDLE f = CreateFileA(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
            if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); return 1; }
        }
    }
    const char *la = getenv("LOCALAPPDATA");
    if (!la || !*la) return 0;
    char dir[1024];
    snprintf(dir, sizeof dir, "%s\\%s", la, game_local_dir());
    CreateDirectoryA(dir, NULL);
    snprintf(out, n, "%s\\%s", dir, game_pipelines_name());
    if (strcmp(game_pipelines_name(), GAME_FIRST_PIPELINES)) {
        char old[1200];
        snprintf(old, sizeof old, "%s\\" GAME_FIRST_LOCAL_DIR "\\" GAME_FIRST_PIPELINES, la);
        oldname_copy(out, old);
    }
    return 1;
}

static void pc_save(void) {
    AcquireSRWLockExclusive(&PC.lock);
    if (!InterlockedExchange(&PC.dirty, 0)) { ReleaseSRWLockExclusive(&PC.lock); return; }
    size_t size = 0;
    void *data = NULL;
    if (vkGetPipelineCacheData(g.dev, PC.cache, &size, NULL) == VK_SUCCESS && size) {
        if ((uint64_t)size >= PC_DATA_CAP) {
            /* kept across versions, the driver's data grows with old
             * shaders' entries: past the cap, the keys alone (the warm-up
             * rebuilds the data once, off the emulation thread) */
            static int noted;
            if (!noted++) fprintf(stderr, "[vk] pipeline cache data %.0f MiB: over the cap, written without it\n",
                                  (double)size / (1024.0 * 1024.0));
            size = 0;
        } else {
            data = malloc(size);
            if (data && vkGetPipelineCacheData(g.dev, PC.cache, &size, data) != VK_SUCCESS) size = 0;
        }
    }
    pc_header h;
    pc_ident(&h);
    memcpy(h.keys, PC.keys, sizeof h.keys);
    h.data_size = data ? size : 0;
    h.data_hash = pvk_fnv64(0xCBF29CE484222325ull, data, (size_t)h.data_size);
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", PC.path);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(&h, sizeof h, 1, f) == 1 && (!h.data_size || fwrite(data, (size_t)h.data_size, 1, f) == 1);
    if (f && fclose(f)) ok = 0;
    if (ok) ok = MoveFileExA(tmp, PC.path, MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) {
        DeleteFileA(tmp);
        static int warned;
        if (!warned++) fprintf(stderr, "[vk] cannot write the pipeline cache %s\n", PC.path);
    }
    free(data);
    ReleaseSRWLockExclusive(&PC.lock);
}
static void pc_atexit(void) {
    if (PC.state > 0 && PC.dirty) pc_save();
}

/* warm-up: every listed pipeline; then write the file a few seconds after
 * the emulation thread created a new one */
static DWORD WINAPI pc_thread(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    double t0 = now_ms();
    /* tests: a slow warm-up (a cold driver), for pvr_vk_warmup_wait */
    const char *slow = getenv("ILLBLEED_TEST_WARMUP_SLEEP_MS");
    if (slow && atoi(slow) > 0) Sleep((DWORD)atoi(slow));
    for (int k = 0; k < PCK_KINDS; k++)
        for (int i = 0; i < 128; i++) {
            if (!((PC.keys[k][i >> 6] >> (i & 63)) & 1)) continue;
            VkPipeline p = VK_NULL_HANDLE, *slot = NULL;
            switch (k) {
            case PCK_MAIN:
                if (i > OIT_PIPE || (i == OIT_PIPE && !g.oit_ok)) break;
                if (!slot_get(&g.pipes[i])) { slot = &g.pipes[i]; p = build_pipeline(i); }
                break;
            case PCK_MV_OP:
            case PCK_MV_TR: {
                if (!g.mv_ok || i > (k == PCK_MV_OP ? 64 : OIT_PIPE)) break;
                VkPipeline *s = k == PCK_MV_OP ? &g.mv_op_pipes[i] : &g.mv_tr_pipes[i];
                if (slot_get(s)) break;
                int blend = i == OIT_PIPE ? 2 : i ? 1 : 0;
                unsigned src = blend == 1 ? (unsigned)(i - 1) / 8 : 0, dst = blend == 1 ? (unsigned)(i - 1) % 8 : 0;
                slot = s;
                p = build_mv_pipeline(k == PCK_MV_OP ? MVP_OP : MVP_TR, blend, src, dst);
                break;
            }
            case PCK_MV_MISC:
                if (!g.mv_ok || i >= 7 || i == MVP_OP || i == MVP_TR || slot_get(&g.mv_misc[i])) break;
                slot = &g.mv_misc[i];
                p = build_mv_pipeline(i, 0, 0, 0);
                break;
            default: {   /* MSAA, at the sample count asked for at start (PC.ms_s) */
                const int s = PC.ms_s, ss = k == PCK_MS_MAIN_SS || k == PCK_MS_MV_OP_SS || k == PCK_MS_MV_TR_SS;
                if (s <= 1) break;
                if (k == PCK_MS_MAIN || k == PCK_MS_MAIN_SS) {
                    if (i > OIT_PIPE || (i == OIT_PIPE && !g.oit_ok)) break;
                    slot = &g.ms_pipes[ss][i];
                    if (slot_get(slot)) { slot = NULL; break; }
                    p = build_pipeline_ex(i, s, ss);
                } else if (k == PCK_MS_MV_MISC) {
                    if (!g.mv_ok || i >= 7 || i == MVP_OP || i == MVP_TR) break;
                    slot = i == MVP_LIST ? &g.mv_list_noatt : &g.ms_mv_misc[i];
                    if (slot_get(slot)) { slot = NULL; break; }
                    p = build_mv_pipeline_ex(i, 0, 0, 0, s, 0);
                } else {
                    const int op = k == PCK_MS_MV_OP || k == PCK_MS_MV_OP_SS;
                    if (!g.mv_ok || i > (op ? 64 : OIT_PIPE)) break;
                    slot = op ? &g.ms_mv_op[ss][i] : &g.ms_mv_tr[ss][i];
                    if (slot_get(slot)) { slot = NULL; break; }
                    int blend = i == OIT_PIPE ? 2 : i ? 1 : 0;
                    unsigned src = blend == 1 ? (unsigned)(i - 1) / 8 : 0, dst = blend == 1 ? (unsigned)(i - 1) % 8 : 0;
                    p = build_mv_pipeline_ex(op ? MVP_OP : MVP_TR, blend, src, dst, s, ss);
                }
                /* published only while the ms_* slots are still for s (the
                 * emulation thread empties them under the lock when the count changes) */
                AcquireSRWLockExclusive(&g_ms_lock);
                if (p && g.ms_built == s) {
                    slot_publish(slot, p);
                    PC.warmed++;
                } else if (p) vkDestroyPipeline(g.dev, p, NULL);
                ReleaseSRWLockExclusive(&g_ms_lock);
                slot = NULL;
                break;
            }
            }
            if (slot && p) {
                slot_publish(slot, p);
                PC.warmed++;
            }
        }
    PC.warm_ms = now_ms() - t0;
    /* built without the data, or from another build's file (other shaders,
     * the old format): write what the driver made, with this build's header */
    if ((PC.warmed && !PC.had_data) || PC.rewrite) {
        InterlockedExchange(&PC.dirty, 1);
        SetEvent(PC.event);
    }
    if (PC.loaded_keys)
        fprintf(stderr, "[vk] pipeline warm-up: %u of %u listed pipelines built in %.1f ms (%s)\n", (unsigned)PC.warmed,
                PC.loaded_keys, PC.warm_ms,
                PC.had_data ? (PC.shaders_changed ? "with the earlier cache data: only the changed shaders compiled"
                                                  : "from the cache data")
                            : "compiled: no usable cache data");
    SetEvent(PC.done);
    for (;;) {
        WaitForSingleObject(PC.event, INFINITE);
        Sleep(3000);   /* let a scene's new pipelines gather */
        pc_save();
    }
    return 0;
}

/* pvr_vk_build_pipelines: every pipeline this device can be asked for is
 * listed before the warm-up starts (the slots the warm-up loop above builds):
 * the main pipelines (no blend, the 64 blend pairs, the list-building one
 * with OIT), the modifier-volume ones (opaque: no blend and the 64 pairs;
 * translucent: as the main; the five others), and with MSAA the same at the
 * setting's sample count, with and without per-sample shading */
static int g_pc_all;
static void pc_key_set(int kind, int i) { PC.keys[kind][i >> 6] |= 1ull << (i & 63); }
static void pc_list_all(void) {
    const int ms = PC.ms_s > 1;
    for (int i = 0; i <= OIT_PIPE; i++) {
        if (i == OIT_PIPE && !g.oit_ok) continue;
        pc_key_set(PCK_MAIN, i);
        if (ms) { pc_key_set(PCK_MS_MAIN, i); pc_key_set(PCK_MS_MAIN_SS, i); }
        if (!g.mv_ok) continue;
        pc_key_set(PCK_MV_TR, i);
        if (ms) { pc_key_set(PCK_MS_MV_TR, i); pc_key_set(PCK_MS_MV_TR_SS, i); }
        if (i == OIT_PIPE) continue;
        pc_key_set(PCK_MV_OP, i);
        if (ms) { pc_key_set(PCK_MS_MV_OP, i); pc_key_set(PCK_MS_MV_OP_SS, i); }
    }
    for (int i = 0; g.mv_ok && i <= MVP_LIST; i++) {
        if (i == MVP_OP || i == MVP_TR) continue;
        pc_key_set(PCK_MV_MISC, i);
        if (ms) pc_key_set(PCK_MS_MV_MISC, i);
    }
}

static void pc_start(void) {
    if (PC.state) return;
    PC.state = -1;
    InitializeSRWLock(&PC.lock);
    const char *e = getenv("ILLBLEED_PIPELINE_CACHE");
    if (e && !strcmp(e, "0")) return;
    if (e && *e) snprintf(PC.path, sizeof PC.path, "%s", e);
    else if (!pc_default_path(PC.path, sizeof PC.path)) return;
    pc_header want, h;
    pc_ident(&want);
    void *data = NULL;
    size_t size = 0;
    const char *why = "none yet";
    FILE *f = fopen(PC.path, "rb");
    if (f) {
        why = "unreadable";
        unsigned char buf[sizeof(pc_header)];
        size_t got = fread(buf, 1, sizeof buf, f);
        int v1 = 0;
        size_t hsize = pc_header_parse(buf, got, &h, &v1);
        if (!hsize) why = got ? "not a pipeline cache: ignored" : "unreadable";
        else {
            pc_verdict v = pc_judge(&h, v1, &want, pc_v1_digest(), PC_DATA_CAP);
            why = v.why;
            if (v.keys) {
                memcpy(PC.keys, h.keys, sizeof PC.keys);
                PC.rewrite = v.shaders_changed || v.old_format;
                PC.shaders_changed = v.shaders_changed;
            }
            if (v.data) {
                data = malloc((size_t)h.data_size);
                if (data && fseek(f, (long)hsize, SEEK_SET) == 0 && fread(data, (size_t)h.data_size, 1, f) == 1 &&
                    pvk_fnv64(PC_FNV_BASIS, data, (size_t)h.data_size) == h.data_hash) {
                    size = (size_t)h.data_size;
                    PC.had_data = 1;
                } else why = "keys only (damaged cache data)";
            }
        }
        fclose(f);
    }
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    ci.initialDataSize = size;
    ci.pInitialData = size ? data : NULL;
    if (vkCreatePipelineCache(g.dev, &ci, NULL, &PC.cache) != VK_SUCCESS) {
        ci.initialDataSize = 0;
        ci.pInitialData = NULL;
        if (vkCreatePipelineCache(g.dev, &ci, NULL, &PC.cache) != VK_SUCCESS) { free(data); return; }
        why = "keys only (driver refused the cache data)";
        PC.had_data = 0;
    }
    free(data);
    /* the MSAA kinds are built at the setting's sample count (g.aa: settings.c
     * hostopt_init sets it before the renderer starts); the ms_* slots start
     * as being for it, so the first frame's ms_ensure keeps them */
    {
        const int want = dm_aa_samples(g.aa), s = want > 1 ? dm_clamp_samples(want, g.ms_counts) : 1;
        PC.ms_s = s > 1 ? s : 1;
        if (PC.ms_s > 1 && !g.ms_built) g.ms_built = PC.ms_s;
    }
    if (g_pc_all) pc_list_all();
    PC.loaded_keys = pc_count_keys(PC.keys);
    fprintf(stderr, "[vk] pipeline cache %s: %s, %u pipelines listed\n", PC.path, why, PC.loaded_keys);
    PC.event = CreateEventA(NULL, FALSE, FALSE, NULL);
    PC.done = CreateEventA(NULL, TRUE, FALSE, NULL);
    PC.state = 1;
    atexit(pc_atexit);
    PC.thread = CreateThread(NULL, 0, pc_thread, NULL, 0, NULL);
    if (!PC.thread && PC.done) SetEvent(PC.done);
}

/* pvr.h: a state load waits for the warm-up (at most PC_LOAD_WAIT_MS), so
 * the loaded scene's pipelines are built off the emulation thread before it
 * runs: a load in the first seconds of a session (a quick load, a load at
 * start) otherwise met them one by one in play, each a stall (281 / 285 ms
 * in the owner's first 0.5.2 session).  The load is a discontinuity with the
 * sound faded anyway; the hold keeps a queue that runs dry meanwhile from
 * counting as an underrun. */
void pvr_vk_warmup_wait(void) {
    if (PC.state <= 0 || !PC.done || WaitForSingleObject(PC.done, 0) == WAIT_OBJECT_0) return;
    int held = audio_out_hold_get();
    if (!held) audio_out_hold(1);
    double t0 = now_ms();
    DWORD r = WaitForSingleObject(PC.done, (DWORD)PC_LOAD_WAIT_MS);
    double ms = now_ms() - t0;
    if (!held) audio_out_hold(0);
    if (r == WAIT_OBJECT_0)
        fprintf(stderr, "[vk] state load: waited %.0f ms for the pipeline warm-up to finish (%u of %u built)\n", ms,
                (unsigned)PC.warmed, PC.loaded_keys);
    else
        fprintf(stderr, "[vk] state load: the pipeline warm-up still running after %.0f ms (%u of %u built): going on\n", ms,
                (unsigned)PC.warmed, PC.loaded_keys);
}

/* pvr.h: --build-pipelines (setup, at install) */
static int available(void);
int pvr_vk_build_pipelines(char *out, size_t cap) {
    const char *e = getenv("ILLBLEED_AA");
    int aa = AA_MSAA4;   /* the Enhanced preset's */
    if (e && *e) {
        if (!strcmp(e, "0")) aa = AA_OFF;
        for (int i = 0; i < AA_COUNT; i++)
            if (!strcmp(e, dm_aa_names[i])) aa = i;
    }
    g_pc_all = 1;
    pvr_vk_set_aa(aa);   /* before the start: the warm-up builds the MSAA kinds at its sample count */
    const double t0 = now_ms();
    if (!available()) { snprintf(out, cap, "no Vulkan device: nothing built"); return 2; }
    if (PC.state <= 0 || !PC.done) { snprintf(out, cap, "the pipeline cache is off (ILLBLEED_PIPELINE_CACHE=0) or has no place"); return 3; }
    const double t1 = now_ms();
    WaitForSingleObject(PC.done, INFINITE);
    InterlockedExchange(&PC.dirty, 1);
    pc_save();
    WIN32_FILE_ATTRIBUTE_DATA fa;
    unsigned long long size = GetFileAttributesExA(PC.path, GetFileExInfoStandard, &fa)
                                  ? ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow : 0;
    snprintf(out, cap, "%u of %u pipelines built in %.0f ms (%s; MSAA at %dx; the device opened in %.0f ms), %s: %llu bytes",
             (unsigned)PC.warmed, PC.loaded_keys, PC.warm_ms, PC.had_data ? "with the file's cache data" : "compiled",
             PC.ms_s, t1 - t0, PC.path, size);
    return size && (unsigned)PC.warmed == PC.loaded_keys ? 0 : 1;
}

static void pc_note(int kind, int idx) {
    if (PC.state <= 0 || idx < 0 || idx >= 128) return;
    uint64_t bit = 1ull << (idx & 63);
    if (PC.keys[kind][idx >> 6] & bit) return;
    PC.keys[kind][idx >> 6] |= bit;   /* the warm-up thread only reads keys it was given at start */
    InterlockedExchange(&PC.dirty, 1);
    if (PC.event) SetEvent(PC.event);
}
#else
static void pc_start(void) {}
static void pc_note(int kind, int idx) { (void)kind; (void)idx; }
void pvr_vk_warmup_wait(void) {}
int pvr_vk_build_pipelines(char *out, size_t cap) { snprintf(out, cap, "no pipeline cache on this platform"); return 3; }
#endif

static int available(void) {
    if (!g.tried) {
        g.tried = 1;
        const char *e = getenv("ILLBLEED_VK_PROFILE");
        g.profile = e && e[0] && e[0] != '0';
        g.ready = init_device();
        if (g.ready) pc_start();
        if (g.ready) fprintf(stderr, "[vk] Vulkan backend on %s\n", g.name);
        else fprintf(stderr, "[vk] Vulkan unavailable: software backend\n");
        if (g.ready && g.aa != AA_OFF) {
            int want = dm_aa_samples(g.aa), s = dm_clamp_samples(want, g.ms_counts);
            fprintf(stderr, "[vk] anti-aliasing %s: MSAA counts%s%s%s%s, post-depth coverage %s, image limit %u%s\n",
                    dm_aa_names[g.aa], g.ms_counts & 2 ? " 2" : "", g.ms_counts & 4 ? " 4" : "", g.ms_counts & 8 ? " 8" : "",
                    g.ms_counts ? "" : " none", g.pdc ? "yes" : "no (translucency lists per sample)", g.max_dim,
                    want > 1 && s != want ? (s > 1 ? " - clamped to the largest supported count" : " - MSAA off") : "");
        }
    }
    return g.ready;
}

/* ------------------------------------------------------------------------
 * GPU texture cache (by the render list's content key)
 * ---------------------------------------------------------------------- */
static void tidx_rebuild(void) {
    uint32_t cap = 1024;
    while (cap < g.ntex * 2 + 16) cap *= 2;
    if (cap != g.tidx_cap) {
        free(g.tidx);
        g.tidx = (int32_t *)malloc(cap * sizeof *g.tidx);
        if (!g.tidx) abort();
        g.tidx_cap = cap;
    }
    for (uint32_t i = 0; i < cap; i++) g.tidx[i] = -1;
    for (uint32_t i = 0; i < g.ntex; i++) {
        uint32_t s = (uint32_t)(g.tex[i].key ^ (g.tex[i].key >> 32)) & (cap - 1);
        while (g.tidx[s] >= 0) s = (s + 1) & (cap - 1);
        g.tidx[s] = (int32_t)i;
    }
}
static gtex *tex_find(uint64_t key) {
    if (!g.tidx_cap) return NULL;
    uint32_t s = (uint32_t)(key ^ (key >> 32)) & (g.tidx_cap - 1);
    while (g.tidx[s] >= 0) {
        if (g.tex[g.tidx[s]].key == key) return &g.tex[g.tidx[s]];
        s = (s + 1) & (g.tidx_cap - 1);
    }
    return NULL;
}
static gtex *tex_add(uint64_t key) {
    if (g.ntex + 1 > g.cap_tex) {
        uint32_t n = g.cap_tex ? g.cap_tex * 2 : 256;
        gtex *t = (gtex *)realloc(g.tex, n * sizeof *t);
        if (!t) abort();
        g.tex = t;
        g.cap_tex = n;
    }
    gtex *t = &g.tex[g.ntex++];
    memset(t, 0, sizeof *t);
    t->key = key;
    if (g.ntex * 2 + 16 > g.tidx_cap) tidx_rebuild();
    else {
        uint32_t s = (uint32_t)(key ^ (key >> 32)) & (g.tidx_cap - 1);
        while (g.tidx[s] >= 0) s = (s + 1) & (g.tidx_cap - 1);
        g.tidx[s] = (int32_t)(g.ntex - 1);
    }
    return t;
}
/* runs when a render completes: renders still in flight used their
 * textures within the last RF_MAX frames, which are kept.  Textures unused
 * for 600 frames are freed TEX_FREE_PER_RENDER a render: freeing a scene's
 * worth at once (180-260 after an area change, then each its own device
 * allocation) held a render 20-45 ms in the driver (D2 0.3.0 play-test:
 * win32u!NtGdiDdDDIDestroyAllocation2 on the stack, audio underruns); pool
 * slices (tp_bind) make a free cheap, and the spreading keeps the image
 * destroys few a frame.  Over 3000 textures, everything unused since the
 * frames in flight goes at once. */
#define TEX_FREE_PER_RENDER 4
static void tex_trim(void) {
    int over = g.ntex > 3000;   /* stay well below drivers' allocation-count limits */
    if (!over && !g.tex_trim_left && (g.frame % 64)) return;
    uint64_t keep = over ? RF_MAX + 2 : 600;
    uint32_t j = 0, freed = 0, left = 0;
    for (uint32_t i = 0; i < g.ntex; i++) {
        if (g.frame - g.tex[i].last_use > keep) {
            if (over || freed < TEX_FREE_PER_RENDER) {
                img_free(&g.tex[i].im);
                freed++;
                continue;
            }
            left++;
        }
        g.tex[j++] = g.tex[i];
    }
    g.tex_trim_left = left;
    if (j != g.ntex) { g.ntex = j; tidx_rebuild(); }
}

/* ------------------------------------------------------------------------
 * Render
 * ---------------------------------------------------------------------- */
/* A render-target image made again at a new size (a slot, the depth, the
 * MSAA images; the device buffers count in dbuf_make): counted as
 * HOSTCNT_GPU_REALLOC for the [stall] lines (ILLBLEED_STALL_LOG), and logged
 * when it took 2 ms or more, the wait for the idle queue included (light ->
 * heavy scene switches had 25-30 ms render stalls that these could not be
 * told apart from) */
static void realloc_note(const char *what, uint32_t w, uint32_t h, double t0) {
    double dt = now_ms() - t0;
    if (dt >= 2.0) fprintf(stderr, "[vk] %s made again at %ux%u: %.1f ms (the wait for the idle GPU included)\n", what, w, h, dt);
}

/* W x H: the whole (possibly widescreen) picture of a w x h frame at scale */
static int ensure_slot(slot_t *s, uint32_t w, uint32_t h, unsigned scale, uint32_t W, uint32_t H) {
    if (s->im.img && s->im.w == W && s->im.h == H) { s->w = w; s->h = h; s->scale = scale; return 1; }
    double t0 = now_ms();
    queue_idle(g.queue);
    img_free(&s->im);
    s->valid = 0;
    if (!img_make(&s->im, W, H, 1, COLOR_FMT,
                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                      (g.oit_ok ? VK_IMAGE_USAGE_STORAGE_BIT : 0),
                  VK_IMAGE_ASPECT_COLOR_BIT))
        return 0;
    s->w = w;
    s->h = h;
    s->scale = scale;
    realloc_note("picture slot", W, H, t0);
    return 1;
}

/* ------------------------------------------------------------------------
 * High-resolution render to texture (pvr.h pvr_rtt_ref; pvr_display.c has
 * the why).  A render selected with pvr_vk_select_rtt copies its finished
 * picture (the slot: the scratch slot for a texture target) into capture
 * `id` at the end of its command buffer; a later render whose list has
 * textures with an rtt reference samples that capture instead (its view
 * reads alpha as 1, as an RGB565 texture does), with the draws' texture
 * coordinates moved to the capture's pixels.  Renders run on one queue in
 * submission order with full barriers, so a render sees the capture of the
 * last render to texture submitted before it.  A texture is left as decoded
 * when a draw samples outside the pixels the render wrote, when it is a
 * second parameter set, or when the capture is not the one referenced.
 * ---------------------------------------------------------------------- */
typedef struct {
    vimg im;
    VkImageView view1;               /* alpha read as 1 */
    uint32_t w, h, scale, pad, W, H; /* the render's frame, scale, widescreen columns, picture size */
    uint32_t serial;                 /* captures recorded (pvr_vk_rtt_serial) */
} rtt_cap;
static rtt_cap g_rttc[PVR_RTT_MAX];
static int g_cur_rtt = -1;
static pvr_vk_rtt_stats g_rtt_st;
void pvr_vk_select_rtt(int id) { g_cur_rtt = id >= 0 && id < PVR_RTT_MAX ? id : -1; }
uint32_t pvr_vk_rtt_serial(int id) { return id >= 0 && id < PVR_RTT_MAX ? g_rttc[id].serial : 0; }
void pvr_vk_get_rtt_stats(pvr_vk_rtt_stats *s) { *s = g_rtt_st; }
/* records the copy of slot `slot` (w x h frame at scale, pad, W x H) into capture id */
static int rtt_capture(VkCommandBuffer cmd, slot_t *slot, int id, uint32_t w, uint32_t h, unsigned scale, uint32_t pad,
                       uint32_t W, uint32_t H) {
    rtt_cap *c = &g_rttc[id];
    if (!c->im.img || c->im.w != W || c->im.h != H) {
        double t0 = now_ms();
        /* renders in flight may sample the old one; the first one (none to replace) waits for nothing:
         * it idled the queue at the first render to texture (0.5.6) */
        if (c->im.img) queue_idle(g.queue);
        if (c->view1) vkDestroyImageView(g.dev, c->view1, NULL);
        c->view1 = VK_NULL_HANDLE;
        img_free(&c->im);
        if (!img_make(&c->im, W, H, 1, COLOR_FMT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT))
            return 0;
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = c->im.img;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = COLOR_FMT;
        vi.components.a = VK_COMPONENT_SWIZZLE_ONE;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.layerCount = 1;
        if (vkCreateImageView(g.dev, &vi, NULL, &c->view1) != VK_SUCCESS) {
            c->view1 = VK_NULL_HANDLE;
            img_free(&c->im);
            return 0;
        }
        realloc_note("render-to-texture capture", W, H, t0);
    }
    transition(cmd, &slot->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
    transition(cmd, &c->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
    VkImageCopy ic;
    memset(&ic, 0, sizeof ic);
    ic.srcSubresource.aspectMask = ic.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ic.srcSubresource.layerCount = ic.dstSubresource.layerCount = 1;
    ic.extent.width = W;
    ic.extent.height = H;
    ic.extent.depth = 1;
    vkCmdCopyImage(cmd, slot->im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c->im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &ic);
    transition(cmd, &c->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
    c->w = w;
    c->h = h;
    c->scale = scale;
    c->pad = pad;
    c->W = W;
    c->H = H;
    c->serial++;
    if (!c->serial) c->serial = 1;   /* 0 means none */
    return 1;
}
/* which of the frame's textures are sampled from a capture (use[i]: the
 * capture + 1, 0 = as decoded), and those draws' texture coordinates in gv
 * moved to it.  pad: this render's widescreen columns (a 3D draw then spans
 * the whole wide picture: so does the capture's, when the render to texture
 * wrote its whole frame and ref.wide3d) */
static void rtt_apply(const pvr_rlist *rl, gpu_vtx *gv, uint8_t *use, uint32_t pad) {
    for (uint32_t i = 0; i < rl->ntex; i++) {
        use[i] = 0;
        const pvr_rtt_ref *r = rl->has_rtt ? &rl->rtt[i] : NULL;
        if (!r || r->id < 0) continue;
        const rtt_cap *c = &g_rttc[r->id];
        if (!c->im.img || !c->view1 || c->serial != r->serial) { g_rtt_st.missing++; continue; }
        use[i] = (uint8_t)(r->id + 1);
    }
    /* a draw outside the pixels written (the native texture has other bytes
     * there), or a second parameter set (verts2 keep their coordinates):
     * that texture as decoded */
    for (uint32_t d = 0; d < rl->ndraws; d++) {
        const pvr_draw *dr = &rl->draws[d];
        if (dr->mod == PVR_MOD_TWO && dr->st2.textured && dr->st2.texture >= 0 && (uint32_t)dr->st2.texture < rl->ntex &&
            use[dr->st2.texture]) {
            use[dr->st2.texture] = 0;
            g_rtt_st.second++;
        }
        const pvr_draw_state *st = &dr->st;
        if (!st->textured || st->texture < 0 || (uint32_t)st->texture >= rl->ntex || !use[st->texture]) continue;
        const pvr_rtt_ref *r = &rl->rtt[st->texture];
        /* a widescreen draw stretched with the world (rtt_apply's whole picture)
         * may reach past the far edges by up to an eighth of what was written:
         * D2's final boss afterimage samples rows 0..510 of 480 written (a 512x512
         * texture over the frame); the wide picture has no such rows, and those
         * samples take its edge (the sampler's clamp, or the rows below) */
        const int wide = pvr_rtt_wide_draw(rl, dr, r, pad != 0);
        const float mx = wide ? (float)(r->cx1 - r->cx0) / 8.f : 0.f, my = wide ? (float)(r->cy1 - r->cy0) / 8.f : 0.f;
        for (uint32_t k = dr->first; k < dr->first + dr->count && k < rl->nverts; k++) {
            const float x = r->x0 + rl->verts[k].u * (float)r->tw, y = r->y0 + rl->verts[k].v * (float)r->th;
            if (!(x >= (float)r->cx0 - 0.5f && x <= (float)r->cx1 + 0.5f + mx && y >= (float)r->cy0 - 0.5f &&
                  y <= (float)r->cy1 + 0.5f + my)) {
                use[st->texture] = 0;
                g_rtt_st.outside++;
                break;
            }
        }
    }
    for (uint32_t i = 0; i < rl->ntex; i++) g_rtt_st.textures += use[i] != 0;
    for (uint32_t d = 0; d < rl->ndraws; d++) {
        const pvr_draw *dr = &rl->draws[d];
        const pvr_draw_state *st = &dr->st;
        if (!st->textured || st->texture < 0 || (uint32_t)st->texture >= rl->ntex || !use[st->texture]) continue;
        const pvr_rtt_ref *r = &rl->rtt[st->texture];
        const rtt_cap *c = &g_rttc[use[st->texture] - 1];
        /* target pixel x -> capture pixel: the 3D mapping (x * W / w) for a 3D
         * draw in a wide picture, else the native picture's columns (x * scale + pad) */
        const int whole = pvr_rtt_wide_draw(rl, dr, r, pad != 0);
        const float ax = whole ? (float)c->W / (float)c->w : (float)c->scale, bx = whole ? 0.f : (float)c->pad;
        float sx0 = 1e30f, sx1 = -1e30f, tx0 = 1e30f, tx1 = -1e30f;
        for (uint32_t k = dr->first; k < dr->first + dr->count && k < rl->nverts; k++) {
            const float x = r->x0 + rl->verts[k].u * (float)r->tw, y = r->y0 + rl->verts[k].v * (float)r->th;
            gv[k].u = (x * ax + bx) / (float)c->W;
            gv[k].v = y * (float)c->scale / (float)c->H;
            if (rl->verts[k].x < sx0) sx0 = rl->verts[k].x;
            if (rl->verts[k].x > sx1) sx1 = rl->verts[k].x;
            if (x < tx0) tx0 = x;
            if (x > tx1) tx1 = x;
        }
        g_rtt_st.draws++;
        static int log_left = -1;   /* ILLBLEED_RTT_LOG=n: the first n draws */
        if (log_left < 0) {
            const char *e = getenv("ILLBLEED_RTT_LOG");
            log_left = e ? atoi(e) : 0;
        }
        if (log_left > 0) {
            log_left--;
            fprintf(stderr,
                    "[vk] render to texture: draw %u (list %u, %s, %u vertices, screen x %.1f..%.1f) samples capture %d "
                    "(%ux%u at %ux, +%u columns, %ux%u) for texture %ux%u at target (%.0f, %.0f), written [%u,%u)x[%u,%u): "
                    "target x %.1f..%.1f -> %s\n",
                    d, st->list, st->screen2d ? "2D" : "3D", dr->count, sx0, sx1, use[st->texture] - 1, c->w, c->h, c->scale,
                    c->pad, c->W, c->H, r->tw, r->th, r->x0, r->y0, r->cx0, r->cx1, r->cy0, r->cy1, tx0, tx1,
                    whole ? "the whole wide picture" : "the native picture's columns");
        }
    }
}

static void argb_to_vec(uint32_t c, float *o) {
    o[0] = (float)((c >> 16) & 255) / 255.f;
    o[1] = (float)((c >> 8) & 255) / 255.f;
    o[2] = (float)(c & 255) / 255.f;
    o[3] = (float)(c >> 24) / 255.f;
}

static int pos_finite(float z) { return z > 0.f && z < 3.0e38f; }

/* per-pixel list storage for W x H pixels and at least `frags` fragments
 * (renders in flight use the old buffers).  A larger fragment buffer is made
 * while the old one still exists, and the old one is retired (retire_buffer:
 * freed on a worker thread once the renders in flight are done with it, the
 * emulation thread does not wait); the heads (a new picture size) are freed
 * after a queue idle.  When old + new do not fit at once, the retired buffers
 * are freed and the new one tried again; then the old one is freed (after a
 * queue idle) and the new size made alone; when even that fails the old size
 * is made again (0 is returned) and only then is the new size not tried again
 * at this picture size. */
static int oit_ensure(uint32_t W, uint32_t H, uint64_t frags) {
    VkDeviceSize heads = OIT_HEADER_BYTES + (VkDeviceSize)W * H * 4;
    if (frags < (uint64_t)W * H / 2) frags = (uint64_t)W * H / 2;
    if (frags > (1u << 26)) frags = 1u << 26;
    /* a size that failed at this picture size is not tried again each frame
     * (each try idled the queue), and the buffer held stays (it was freed
     * first, so the lists were off until a smaller size fit: code review S-8) */
    const uint64_t px = (uint64_t)W * H;
    const int frag_known_bad = g.oit_fail_px == px && frags >= g.oit_fail_frags;
    if (g.oit_frags && g.oit_cap < frags && frag_known_bad && !(g.oit_heads_size < heads)) return 0;
    const double t_in = now_ms();
    /* a larger fragment buffer retires the old one (retire_buffer): no wait
     * for the renders in flight; the heads (a new picture size, when the
     * slots and depth idle the queue anyway) are freed first as before */
    const int retire = retire_on();
    if (rf_n && ((g.oit_heads && g.oit_heads_size < heads) || (!retire && g.oit_frags && g.oit_cap < frags && !frag_known_bad)))
        queue_idle(g.queue);
    if (!g.oit_heads || g.oit_heads_size < heads) {
        dbuf_free(&g.oit_heads, &g.oit_heads_mem);
        g.oit_heads_size = 0;
        if (!dbuf_make(&g.oit_heads, &g.oit_heads_mem, heads,
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
            return 0;
        g.oit_heads_size = heads;
    }
    if (frags < (uint64_t)W * H / 2) frags = (uint64_t)W * H / 2;   /* first guess: half a layer */
    if (frags > (1u << 26)) frags = 1u << 26;                        /* 2 GiB of fragments */
    if (!g.oit_frags || g.oit_cap < frags) {
        if (frag_known_bad) return 0;
        VkBuffer nb = VK_NULL_HANDLE;
        VkDeviceMemory nm = VK_NULL_HANDLE;
        /* test hook (ILLBLEED_VK_TEST_OIT_GROW_FAIL, test_gpu_oit_grow_alone):
         * 1, old + new never fit at once; 2, a larger size never fits at all */
        static int grow_fail = -1;
        if (grow_fail < 0) {
            const char *e = getenv("ILLBLEED_VK_TEST_OIT_GROW_FAIL");
            grow_fail = e && (*e == '1' || *e == '2') ? *e - '0' : 0;
        }
        const double t_alloc = now_ms();
        int made = !(grow_fail && g.oit_frags) &&
                   dbuf_make(&nb, &nm, (VkDeviceSize)frags * OIT_FRAG_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        if (!made && !grow_fail && g.oit_frags && retire_pending()) {
            /* buffers retired by an earlier growth may be what is missing:
             * free them (waiting for the GPU and the worker) and try again */
            retire_flush();
            made = dbuf_make(&nb, &nm, (VkDeviceSize)frags * OIT_FRAG_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        }
        const double alloc_ms = now_ms() - t_alloc;
        if (!made) {
            const uint32_t old_cap = g.oit_frags ? g.oit_cap : 0;
            if (old_cap) {
                /* old + new did not fit at once: the wait-and-free path:
                 * wait for the renders in flight, free the old one here and
                 * make the new size alone */
                if (rf_n) queue_idle(g.queue);
                if (retire) retire_flush();
                dbuf_free(&g.oit_frags, &g.oit_frags_mem);
                g.oit_cap = 0;
                if (grow_fail != 2 && dbuf_make(&g.oit_frags, &g.oit_frags_mem, (VkDeviceSize)frags * OIT_FRAG_BYTES,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
                    g.oit_cap = (uint32_t)frags;
                    g_ret_fallbacks++;
                    g_ret_switch_ms = now_ms() - t_in;
                    fprintf(stderr, "[vk] per-pixel lists of %llu fragments made after the old %u were freed "
                                    "(old + new did not fit at once: the wait-and-free path, %.1f ms on the render thread)\n",
                            (unsigned long long)frags, old_cap, g_ret_switch_ms);
                    return 1;
                }
                /* the new size cannot be made at all: the old size again, so
                 * the scenes that fitted keep fitting */
                if (dbuf_make(&g.oit_frags, &g.oit_frags_mem, (VkDeviceSize)old_cap * OIT_FRAG_BYTES,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
                    g.oit_cap = old_cap;
                } else {   /* not even that (another program took the memory): the smallest, half a layer */
                    uint64_t lo = (uint64_t)W * H / 2;
                    if (lo > (1u << 26)) lo = 1u << 26;
                    if (lo < old_cap && dbuf_make(&g.oit_frags, &g.oit_frags_mem, (VkDeviceSize)lo * OIT_FRAG_BYTES,
                                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
                        g.oit_cap = (uint32_t)lo;
                    fprintf(stderr, "[vk] the per-pixel lists' old %u fragments could not be made again (now %u)\n", old_cap,
                            g.oit_cap);
                }
            }
            if (g.oit_fail_px != px || frags < g.oit_fail_frags) {
                g.oit_fail_px = px;
                g.oit_fail_frags = frags;
            }
            return 0;   /* the old buffer (if any) is kept */
        }
        const uint32_t old_cap = g.oit_frags ? g.oit_cap : 0;
        const int in_flight = rf_n;
        if (g.oit_frags && retire) retire_buffer(&g.oit_frags, &g.oit_frags_mem, (VkDeviceSize)old_cap * OIT_FRAG_BYTES);
        else dbuf_free(&g.oit_frags, &g.oit_frags_mem);   /* ILLBLEED_VK_RETIRE=0: the queue is idle (above) */
        g.oit_frags = nb;
        g.oit_frags_mem = nm;
        g.oit_cap = (uint32_t)frags;
        if (old_cap) {   /* a growth (not the first buffer): rare, always logged */
            g_ret_switch_ms = now_ms() - t_in;
            if (retire)
                fprintf(stderr, "[vk] per-pixel lists grown from %.1f to %.1f MiB: %.1f ms on the render thread "
                                "(allocation %.1f ms, no wait for the GPU); the old buffer is freed on the retire thread "
                                "after the %d render(s) in flight%s\n",
                        (double)old_cap * OIT_FRAG_BYTES / 1048576.0, (double)frags * OIT_FRAG_BYTES / 1048576.0,
                        g_ret_switch_ms, alloc_ms, in_flight,
                        retire_hold_on() && in_flight ? ", at the next pause or state load (or when memory runs short)" : "");
            else
                fprintf(stderr, "[vk] per-pixel lists grown from %.1f to %.1f MiB: %.1f ms on the render thread "
                                "(allocation %.1f ms; the wait for the idle GPU and the free included: ILLBLEED_VK_RETIRE=0)\n",
                        (double)old_cap * OIT_FRAG_BYTES / 1048576.0, (double)frags * OIT_FRAG_BYTES / 1048576.0,
                        g_ret_switch_ms, alloc_ms);
        }
    }
    return 1;
}

/* An upper bound on the fragments the per-pixel lists of rl can receive: a
 * triangle covers at most the target pixels of its bounding box (pixel
 * centres in [floor(min), ceil(max)), plus one pixel of margin per axis),
 * clipped to the picture; 2D draws mapped as draw_prep does.  Sizing the
 * buffer to it before recording means the frame is drawn once instead of
 * overflowing, growing and drawing again. */
#define OIT_PRESIZE_MAX (1u << 24)   /* 512 MiB of fragments: the pre-size limit up to 8.4 MP (two layers) */
/* the largest device-local heap in bytes (0 = unknown) */
static uint64_t vram_bytes(void) {
    static uint64_t v;
    static int done;
    if (!done && g.phys) {
        VkPhysicalDeviceMemoryProperties p;
        vkGetPhysicalDeviceMemoryProperties(g.phys, &p);
        for (uint32_t i = 0; i < p.memoryHeapCount; i++)
            if ((p.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && p.memoryHeaps[i].size > v) v = p.memoryHeaps[i].size;
        done = 1;
    }
    return v;
}
/* the pre-size limit for a W x H picture: OIT_PRESIZE_LAYERS layers of
 * fragments, at least OIT_PRESIZE_MAX, at most a quarter of the GPU's memory
 * and oit_ensure's 2 GiB.  A fixed 512 MiB was 0.64 of a layer at 4x + SSAA
 * 2x (6826 x 3840, 26 MP), where a corridor of HH00A puts 17-27 M fragments
 * in the lists: each new peak overflowed, regrew by 25 % and drew 2-6 frames
 * again synchronously (graphics.md "Per-pixel list overflow at 26 MP").  Two
 * layers were too few at 3x + MSAA 4x (2560 x 1440): D2's snowfield put 17.1 M
 * fragments (4.6 a pixel) into a 16.8 M buffer, and two frames were drawn
 * again (a 58 ms frame and an audio underrun, 0.3.0 play-test). */
#define OIT_PRESIZE_LAYERS 8
static uint64_t oit_presize_max(uint32_t W, uint32_t H) {
    uint64_t m = (uint64_t)W * H * OIT_PRESIZE_LAYERS;
    const uint64_t vram = vram_bytes();
    if (vram && m > vram / 4 / OIT_FRAG_BYTES) m = vram / 4 / OIT_FRAG_BYTES;
    if (m > (1u << 26)) m = 1u << 26;
    if (m < OIT_PRESIZE_MAX) m = OIT_PRESIZE_MAX;
    return m;
}
static uint64_t oit_bound(const pvr_rlist *rl, uint32_t w, unsigned scale, uint32_t pad, uint32_t W, uint32_t H, uint64_t lim) {
    const float xa3 = pad ? (float)W / (float)w : (float)scale;
    uint64_t total = 0;
    for (uint32_t i = 0; i < rl->ndraws; i++) {
        const pvr_draw *d = &rl->draws[i];
        if (d->st.list != 2) continue;
        const int is2d = pad && d->st.screen2d;
        const float xa = is2d ? (float)scale : xa3, xb = is2d ? (float)pad : 0.f;
        for (uint32_t t = d->first; t + 2 < d->first + d->count; t += 3) {
            const pvr_vertex *v = &rl->verts[t];
            float x0 = fminf(v[0].x, fminf(v[1].x, v[2].x)) * xa + xb, x1 = fmaxf(v[0].x, fmaxf(v[1].x, v[2].x)) * xa + xb;
            float y0 = fminf(v[0].y, fminf(v[1].y, v[2].y)) * (float)scale;
            float y1 = fmaxf(v[0].y, fmaxf(v[1].y, v[2].y)) * (float)scale;
            if (!(x0 == x0 && x1 == x1 && y0 == y0 && y1 == y1)) { total += (uint64_t)W * H; continue; }
            double a = floor((double)x0) - 1, b = ceil((double)x1) + 1, c = floor((double)y0) - 1, e = ceil((double)y1) + 1;
            if (a < 0) a = 0;
            if (c < 0) c = 0;
            if (b > W) b = W;
            if (e > H) e = H;
            if (b > a && e > c) total += (uint64_t)((b - a) * (e - c));
        }
        if (total >= lim) return lim;
    }
    return total;
}

/* Autosort frames whose translucent triangles each lie at a single 1/w
 * (2D screens: menus, the results screen after the credits): the per-pixel
 * order (1/w increasing, ties by triangle number; pvr_oit_resolve.comp) is
 * then the same at every pixel, so the triangles can be drawn in that order
 * with hardware blending (8-bit attachment) instead of being collected in
 * the per-pixel lists.  A full-screen stack of such layers at 3x put 34 M
 * fragments a frame into the lists (13-14 ms of GPU on an RTX 3070) and
 * overflowed the buffer; drawn in order it is 0.7 ms.  Hardware blending
 * rounds a little differently from the resolve when the colour is not a
 * multiple of 1/255 (1-3 levels on some pixels; exact for 8-bit colours).  tr_order() fills tr_runs with runs of
 * consecutive triangles of one draw at one 1/w, sorted by (1/w, first
 * triangle), adjacent runs merged where they continue each other; 0 (use
 * the lists) when a translucent triangle is not flat, its 1/w is not a
 * positive finite number, a non-translucent draw follows a translucent one,
 * or there are more than TR_RUNS_MAX runs.  ILLBLEED_OIT_ORDER=0 /
 * pvr_vk_set_tr_order(0) always use the lists (A/B, tests). */
typedef struct { float z; uint32_t draw, first, count; } tr_run;
#define TR_RUNS_MAX 8192u
static tr_run *tr_runs;
static uint32_t tr_cap;
static int tr_order_on = -1;   /* -1: from ILLBLEED_OIT_ORDER on first use */
void pvr_vk_set_tr_order(int on) { tr_order_on = on != 0; }
uint64_t pvr_vk_tr_order_frames(void) { return g.tr_order_frames; }
void pvr_vk_test_oit_grow(uint32_t frags) { g.oit_ahead = frags > (1u << 26) ? (1u << 26) : frags; }
uint32_t pvr_vk_oit_capacity(void) { return g.oit_cap; }
void pvr_vk_get_retire_stats(pvr_vk_retire_stats *s) {
    memset(s, 0, sizeof *s);
    s->retired = g_ret_count;
    s->fallbacks = g_ret_fallbacks;
    s->last_switch_ms = g_ret_switch_ms;
    s->freed = g_ret_freed_here;
    s->held_max = g_ret_held_max;
    s->alloc_flushes = g_ret_alloc_flushes;
    s->unheld = g_ret_unheld;
    for (int i = 0; i < g_nret; i++)
        if (g_ret[i].need <= g_done_seq) {
            s->held_now++;
            s->held_now_mib += (double)g_ret[i].size / 1048576.0;
        }
#ifdef _WIN32
    AcquireSRWLockExclusive(&RW.lock);
    s->freed += RW.freed;
    s->max_free_ms = RW.max_ms;
    ReleaseSRWLockExclusive(&RW.lock);
#endif
}
void pvr_vk_retire_flush(void) { retire_flush(); }
static int cmp_tr_run(const void *pa, const void *pb) {
    const tr_run *a = (const tr_run *)pa, *b = (const tr_run *)pb;
    if (a->z != b->z) return a->z < b->z ? -1 : 1;
    return a->first < b->first ? -1 : a->first > b->first;
}
static uint32_t tr_order(const pvr_rlist *rl, uint32_t *first_tr) {
    if (tr_order_on < 0) {
        const char *e = getenv("ILLBLEED_OIT_ORDER");
        tr_order_on = !(e && e[0] == '0');
    }
    if (!tr_order_on) return 0;
    uint32_t i0 = rl->ndraws, n = 0;
    for (uint32_t i = 0; i < rl->ndraws; i++)
        if (rl->draws[i].st.list == 2) { i0 = i; break; }
    for (uint32_t i = i0; i < rl->ndraws; i++) {
        const pvr_draw *d = &rl->draws[i];
        if (d->st.list != 2) return 0;   /* the translucent draws are the tail of the list (pvr_rlist.c) */
        for (uint32_t t = d->first; t + 2 < d->first + d->count; t += 3) {
            const pvr_vertex *v = &rl->verts[t];
            const float z = v[0].z;
            if (!pos_finite(z) || v[1].z != z || v[2].z != z) return 0;
            if (n && tr_runs[n - 1].draw == i && tr_runs[n - 1].z == z) {
                tr_runs[n - 1].count += 3;
                continue;
            }
            if (n == TR_RUNS_MAX) return 0;
            if (n == tr_cap) {
                uint32_t nc = tr_cap ? tr_cap * 2 : 256;
                tr_run *nr = (tr_run *)realloc(tr_runs, nc * sizeof *nr);
                if (!nr) return 0;
                tr_runs = nr;
                tr_cap = nc;
            }
            tr_runs[n].z = z;
            tr_runs[n].draw = i;
            tr_runs[n].first = t;
            tr_runs[n].count = 3;
            n++;
        }
    }
    if (!n) return 0;
    qsort(tr_runs, n, sizeof *tr_runs, cmp_tr_run);
    uint32_t m = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (m && tr_runs[m - 1].draw == tr_runs[k].draw && tr_runs[m - 1].first + tr_runs[m - 1].count == tr_runs[k].first)
            tr_runs[m - 1].count += tr_runs[k].count;
        else
            tr_runs[m++] = tr_runs[k];
    }
    *first_tr = i0;
    return m;
}

/* translucent volume list storage for W x H pixels and at least `ents`
 * entries (as oit_ensure: the queue goes idle before a buffer in use is freed) */
static int mv_ensure(uint32_t W, uint32_t H, uint64_t ents) {
    VkDeviceSize heads = MV_HEADER_BYTES + (VkDeviceSize)W * H * 4;
    {
        uint64_t e = ents < 65536 ? 65536 : ents > (1u << 26) ? (1u << 26) : ents;
        if (rf_n && ((g.mv_heads && g.mv_heads_size < heads) || (g.mv_ent && g.mv_cap < e))) queue_idle(g.queue);
    }
    if (!g.mv_heads || g.mv_heads_size < heads) {
        dbuf_free(&g.mv_heads, &g.mv_heads_mem);
        g.mv_heads_size = 0;
        if (!dbuf_make(&g.mv_heads, &g.mv_heads_mem, heads,
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
            return 0;
        g.mv_heads_size = heads;
    }
    if (ents < 65536) ents = 65536;
    if (ents > (1u << 26)) ents = 1u << 26;
    if (!g.mv_ent || g.mv_cap < ents) {
        dbuf_free(&g.mv_ent, &g.mv_ent_mem);
        g.mv_cap = 0;
        if (!dbuf_make(&g.mv_ent, &g.mv_ent_mem, (VkDeviceSize)ents * MV_ENTRY_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            return 0;
        g.mv_cap = (uint32_t)ents;
    }
    return 1;
}

/* a modifier volume of the render list (pvr_soft.c find_volumes): triangles
 * [first, end) of one list closed by the last; vertices [vfirst, vfirst +
 * vcount) of the vertex buffer; the target pixels it can cover (inclusive) */
typedef struct {
    uint32_t first, end, vfirst, vcount;
    uint8_t list, mode;
    int x0, y0, x1, y1;
} vk_mvol;

static uint32_t mv_find(const pvr_rlist *rl, float xa3, float scale, uint32_t W, uint32_t H, vk_mvol *out) {
    uint32_t n = 0, start[4] = {0, 0, 0, 0};
    int open[4] = {0, 0, 0, 0};
    for (uint32_t i = 0; i < rl->nmvtris; i++) {
        const pvr_mvtri *t = &rl->mvtris[i];
        uint32_t li = t->list & 3;
        if (!open[li]) { start[li] = i; open[li] = 1; }
        if (!t->mode) continue;
        open[li] = 0;
        vk_mvol *v = &out[n];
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
                float x = u->x[j] * xa3, y = u->y[j] * scale;
                if (!(x == x) || !(y == y)) continue;
                minx = fminf(minx, x); maxx = fmaxf(maxx, x);
                miny = fminf(miny, y); maxy = fmaxf(maxy, y);
                any = 1;
            }
        }
        if (!any) continue;
        v->x0 = minx < 0 ? 0 : minx > (float)W ? (int)W : (int)floorf(minx);
        v->x1 = maxx > (float)W - 1 ? (int)W - 1 : maxx < 0 ? -1 : (int)ceilf(maxx);
        v->y0 = miny < 0 ? 0 : miny > (float)H ? (int)H : (int)floorf(miny);
        v->y1 = maxy > (float)H - 1 ? (int)H - 1 : maxy < 0 ? -1 : (int)ceilf(maxy);
        if (v->x0 > v->x1 || v->y0 > v->y1) continue;
        n++;
    }
    return n;
}

/* scissor and push constants of draw d (0: nothing to draw) */
static int draw_prep(const pvr_draw_state *st, uint32_t w, uint32_t h, unsigned scale, uint32_t pad, uint32_t W,
                     uint32_t H, VkRect2D *scp, push_draw *pcp) {
    const int is2d = pad && st->screen2d;
    const float xa3 = pad ? (float)W / (float)w : (float)scale;
    const float xa = is2d ? (float)scale : xa3, xb = is2d ? (float)pad : 0.f;
    VkRect2D sc = {{0, 0}, {W, H}};
    if (is2d) {   /* widescreen: 2D stays inside the 4:3 area */
        sc.offset.x = (int32_t)pad;
        sc.extent.width = w * scale;
    }
    push_draw pc;
    memset(&pc, 0, sizeof pc);
    pc.view[0] = is2d ? -(float)pad / (float)scale : 0.f;
    pc.view[1] = 0.f;
    pc.view[2] = is2d ? (float)W / (float)scale : (float)w;
    pc.view[3] = (float)h;
    if (st->clip_mode >= 2) {
        int x0 = (int)(st->clip[0] * xa + xb), y0 = (int)(st->clip[1] * scale);
        int x1 = (int)(st->clip[2] * xa + xb), y1 = (int)(st->clip[3] * scale);
        if (st->clip_mode == 2) {
            if (x1 > (int)W) x1 = (int)W;
            if (y1 > (int)H) y1 = (int)H;
            if (x0 >= x1 || y0 >= y1) return 0;
            sc.offset.x = x0;
            sc.offset.y = y0;
            sc.extent.width = (uint32_t)(x1 - x0);
            sc.extent.height = (uint32_t)(y1 - y0);
        } else {
            pc.clip[0] = (float)x0; pc.clip[1] = (float)y0; pc.clip[2] = (float)x1; pc.clip[3] = (float)y1;
        }
    }
    pc.blend = (uint32_t)(st->src_factor & 7) << 3 | (uint32_t)(st->dst_factor & 7) |
                   ((g_frame_hw & PVR_HW_BLEND) ? 64u : 0u);   /* OIT resolve: the console's blend */
    *scp = sc;
    *pcp = pc;
    return 1;
}
/* flag 13: hud_filter = sharp (hostopt.h) for a textured screen-space 2D
 * draw the game filters bilinearly; the shader's sharpTexture then keeps it
 * crisp if it is drawn about 1:1 (pvr_gpu.frag).  Never set with the
 * option at smooth (Original), so those frames are drawn as before. */
static uint32_t sharp_flag(const pvr_draw_state *st, int textured) {
    /* flag 14 with it for D2: the prescale uncapped (pvr_gpu.frag), exact at 5x
     * and above under the presenter's area filter (4K: 2400 -> 2160 lines);
     * STILLBLEED keeps its released k <= 4 */
    return g_hostopt.hud_filter == HUDF_SHARP && textured && st->screen2d && st->linear && !st->bumpmap &&
                   g.tex_filter != TEXF_NEAREST
               ? 1u << 13 | (g_sh4rt_game == SH4RT_GAME_D2 ? 1u << 14 : 0u)
               : 0u;
}
/* flags 15 / 16: the console's point-sample texel and bilinear weights
 * (pvr_gpu.frag hwTexture) for a textured draw whose sampler is plain nearest
 * or plain bilinear; not with the host's anisotropic filter or sharp 2D.
 * With 16 the shader filters the four texels itself (the console's two
 * truncating passes), so it also gets the address modes: 17 / 18 clamp u / v,
 * 19 / 20 flip u / v */
static uint32_t hw_flags(const pvr_draw_state *st, int textured, uint32_t sharp) {
    if (!textured || sharp || st->bumpmap) return 0;
    if ((!st->linear || g.tex_filter == TEXF_NEAREST) && (g_frame_hw & PVR_HW_POINT)) return 1u << 15;
    if (st->linear && g.tex_filter == TEXF_GAME && (g_frame_hw & PVR_HW_BILINEAR))
        return 1u << 16 | (uint32_t)(st->clamp_u != 0) << 17 | (uint32_t)(st->clamp_v != 0) << 18 |
               (uint32_t)(st->flip_u != 0) << 19 | (uint32_t)(st->flip_v != 0) << 20;
    return 0;
}
/* flags 21 / 22 (pvr_gpu.frag edgeClamp): above 1x, a bilinear textured
 * draw whose texture coordinates all lie in [0, 1] on that axis (no wrap
 * meant) keeps its samples half a texel inside the edge.  The console at 640
 * x 480 never samples that close where the game's art depends on it; the
 * extra rows of a higher resolution did, and blended in the wrapped side:
 * D2's ending had two dark lines across the sky at 3x, where each cloud
 * quad's v reaches 0 (fc-checks FINDINGS.md item 2).  Never at 1x (the
 * console's sampling stays as it is), for point sampling, bump maps or a
 * texture sampled from a render-to-texture capture; nor (on that axis) for a
 * draw that spans the whole texture, 0 to 1, under a repeating mode (a tile
 * of a seamless floor: below).  vs: the parameter set's vertices (verts, or
 * verts2 for the second set). */
static uint32_t edge_flags(const pvr_vertex *vs, const pvr_draw *d, const pvr_draw_state *st, unsigned scale,
                           const uint8_t *rtt_use, uint32_t ntex) {
    if (scale <= 1 || !vs || !st->textured || st->texture < 0 || (uint32_t)st->texture >= ntex || rtt_use[st->texture] ||
        !st->linear || st->bumpmap || g.tex_filter == TEXF_NEAREST || !d->count)
        return 0;
    float u0 = vs[d->first].u, u1 = u0, v0 = vs[d->first].v, v1 = v0;
    for (uint32_t k = d->first + 1; k < d->first + d->count; k++) {
        const float u = vs[k].u, v = vs[k].v;
        if (u < u0) u0 = u;
        if (u > u1) u1 = u;
        if (v < v0) v0 = v;
        if (v > v1) v1 = v;
    }
    /* Not for a whole tile under a repeating mode (code review D2-2 N6): a
     * draw whose coordinates run from one edge to the other (0 to 1) is how
     * a row of quads each shows a whole seamless texture, and there the blend
     * with the wrapped side at each joint is the right one.  Clamped is only
     * a draw that the texture mode clamps on that axis, or that reaches at
     * most one edge (the ending's clouds: v 0 to 0.996) */
    const float e = 1.f / 1024.f;
    const int in_u = u0 >= 0.f && u1 <= 1.f, in_v = v0 >= 0.f && v1 <= 1.f;
    const int whole_u = u0 <= e && u1 >= 1.f - e, whole_v = v0 <= e && v1 >= 1.f - e;
    return (uint32_t)(in_u && (st->clamp_u || !whole_u)) << 21 | (uint32_t)(in_v && (st->clamp_v || !whole_v)) << 22;
}
static uint32_t draw_flags(const pvr_draw_state *st) {
    int textured = st->textured && st->texture >= 0;
    uint32_t sharp = sharp_flag(st, textured);
    return (uint32_t)textured | (uint32_t)(st->offset != 0) << 1 | (uint32_t)(st->use_alpha != 0) << 2 |
           (uint32_t)(st->ignore_tex_alpha != 0) << 3 | (uint32_t)(st->shading & 3) << 4 |
           (uint32_t)(st->fog & 3) << 6 | (uint32_t)(st->list & 7) << 8 | (uint32_t)(st->bumpmap != 0) << 11 |
           (uint32_t)(st->clip_mode == 3) << 12 | sharp | hw_flags(st, textured, sharp);
}
static uint32_t draw_sampler(const pvr_draw_state *st, int gen) {
    int textured = st->textured && st->texture >= 0;
    uint32_t f = st->linear ? 9 : 0;   /* host override (hostopt.h): nearest, or anisotropic for linear draws */
    if (g.tex_filter == TEXF_NEAREST) f = 0;
    else if (g.tex_filter == TEXF_ANISO && f && g.samplers[18]) f = 18;
    /* generated mipmaps: 3D linear draws trilinear + anisotropic, the rest
     * level 0.  Punch-through (alpha-tested) draws are level 0 too: a box-
     * filtered level averages the cut-out texels' alpha, so fences, grilles
     * and foliage would thin out or vanish at a distance under the test
     * (review round 2 N8; not observed, no such state at hand). */
    if (gen)
        f = f && !st->screen2d && st->list != PVR_LIST_PUNCH ? (g.samplers[18] ? 18 : 9) : f ? SMP_LEVEL0 : SMP_LEVEL0 + 9;
    return textured ? (uint32_t)(f + (st->clamp_u ? 2 : st->flip_u ? 1 : 0) * 3 +
                                 (st->clamp_v ? 2 : st->flip_v ? 1 : 0))
                    : 0;
}

typedef struct {
    const pvr_rlist *rl;
    slot_t *slot;
    uint32_t w, h;
    unsigned scale;
    uint32_t pad, W, H;
    int oit, mv_op, mv_tr;
    const vk_mvol *vols;
    uint32_t nvols, first_tr;
    const VkDescriptorSet *dsets;
    VkDescriptorSet mv_set;
    uint32_t vbase, nv_all;   /* first volume vertex; the full-view triangle is the last three */
    int ms;                   /* MSAA samples (1: none); then g.ms_color / ms_alt / ms_ds, resolved into the slot */
    const uint32_t *eflags;   /* per draw: edge_flags of its two parameter sets */
} mv_frame;

/* A frame with modifier volumes (pvr.h "Modifier volumes"; pvr_soft.c is
 * the reference).  Rendering 1 (colour, inside colour, depth + stencil
 * cleared): the draws before the first translucent one; the stencil's bit 7
 * is set where the visible fragment is affected.  Then each opaque volume
 * toggles bit 1 where its triangles are in front of the depth and folds it
 * into bit 0 (inside) over its bounding box.  Translucent volumes append
 * (1/w, volume) to per-pixel lists (colour only, no depth).  Rendering 2
 * (colour, depth + stencil loaded): the inside colour where the stencil is
 * 0x81, then the remaining draws; affected translucent fragments test their
 * 1/w against the lists. */
static int record_mv(VkCommandBuffer cmd, const mv_frame *f) {
    static const VkCompareOp ops[8] = {VK_COMPARE_OP_NEVER,   VK_COMPARE_OP_LESS,      VK_COMPARE_OP_EQUAL,
                                       VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL,
                                       VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
    const pvr_rlist *rl = f->rl;
    const uint32_t W = f->W, H = f->H, shadow = rl->frame.shadow_scale & 255;
    if (f->mv_tr) {   /* empty volume lists */
        const uint32_t hdr[8] = {0, g.mv_cap, 0, W, 0, 0, 0, 0};
        vkCmdUpdateBuffer(cmd, g.mv_heads, 0, MV_HEADER_BYTES, hdr);
        vkCmdFillBuffer(cmd, g.mv_heads, MV_HEADER_BYTES, (VkDeviceSize)W * H * 4, 0xFFFFFFFFu);
        mem_barrier(cmd);
    }
    const int ms = f->ms > 1;
    vimg *color = ms ? &g.ms_color : &f->slot->im, *alt = ms ? &g.ms_alt : &g.alt, *dsi = ms ? &g.ms_ds : &g.depth_mv;
    if (ms) transition(cmd, &f->slot->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1);
    transition(cmd, color, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1);
    transition(cmd, alt, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1);
    transition(cmd, dsi, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 1,
               VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 1);
    VkRenderingAttachmentInfo ca[2];
    memset(ca, 0, sizeof ca);
    for (int i = 0; i < 2; i++) {
        ca[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        ca[i].imageView = i ? alt->view : color->view;
        ca[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingAttachmentInfo dpa = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    dpa.imageView = dsi->view;
    dpa.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    dpa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    dpa.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    dpa.clearValue.depthStencil.depth = 0.f;   /* 1/w = 0: infinitely far */
    dpa.clearValue.depthStencil.stencil = 0;
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent.width = W;
    ri.renderArea.extent.height = H;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 2;
    ri.pColorAttachments = ca;
    ri.pDepthAttachment = &dpa;
    ri.pStencilAttachment = &dpa;
    vkCmdBeginRendering(cmd, &ri);
    VkViewport vp = {0, 0, (float)W, (float)H, 0.f, 1.f};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &g.vertices.buf, &zero);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.mv_layout, 1, 1, &g.ubo_set, 0, NULL);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.mv_layout, 2, 1, &f->mv_set, 0, NULL);
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet bound_set = VK_NULL_HANDLE;
    int last_op = -1, last_write = -1, last_ref = -1;
    const VkRect2D full = {{0, 0}, {W, H}};
    push_draw view3d;   /* volume triangles and the full-view triangle: 3D mapping */
    memset(&view3d, 0, sizeof view3d);
    view3d.view[2] = (float)f->w;
    view3d.view[3] = (float)f->h;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t d0 = pass ? f->first_tr : 0, d1 = pass ? rl->ndraws : f->first_tr;
        for (uint32_t i = d0; i < d1; i++) {
            const pvr_draw *d = &rl->draws[i];
            const pvr_draw_state *st = &d->st;
            VkRect2D sc;
            push_draw pc;
            if (!draw_prep(st, f->w, f->h, f->scale, f->pad, W, H, &sc, &pc)) continue;
            const int list_oit = f->oit && st->list == 2;
            const int affected = d->mod != PVR_MOD_NONE && (pass ? st->list == 2 && f->mv_tr : f->mv_op);
            const int ss = ms && st->list == PVR_LIST_PUNCH;
            VkPipeline p = pass ? mv_pipeline_ss(MVP_TR, list_oit ? 2 : st->blend, st->src_factor, st->dst_factor, ss && !list_oit)
                                : mv_pipeline_ss(MVP_OP, st->blend, st->src_factor, st->dst_factor, ss);
            if (!p) { vkCmdEndRendering(cmd); return 0; }
            if (p != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                bound = p;
                last_op = last_write = last_ref = -1;
            }
            const int op = list_oit ? 6 : st->depth_mode & 7, zw = list_oit ? 0 : st->depth_write != 0;
            if (last_op != op) { vkCmdSetDepthCompareOp(cmd, ops[op]); last_op = op; }
            if (last_write != zw) { vkCmdSetDepthWriteEnable(cmd, zw ? VK_TRUE : VK_FALSE); last_write = zw; }
            if (!pass) {
                int ref = affected ? 0x80 : 0;
                if (last_ref != ref) { vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, (uint32_t)ref); last_ref = ref; }
            }
            if (f->dsets[i] != bound_set) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.mv_layout, 0, 1, &f->dsets[i], 0, NULL);
                bound_set = f->dsets[i];
            }
            vkCmdSetScissor(cmd, 0, 1, &sc);
            pc.flags = draw_flags(st) | f->eflags[2 * i];
            if (affected) {
                pc.flags2 = draw_flags(&d->st2) | f->eflags[2 * i + 1];
                pc.mv = (uint32_t)(d->mod & 3) | shadow << 8 |
                        ((uint32_t)(d->st2.src_factor & 7) << 3 | (uint32_t)(d->st2.dst_factor & 7)) << 16;
            }
            vkCmdPushConstants(cmd, g.mv_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
            vkCmdDraw(cmd, d->count, 1, d->first, 0);
        }
        if (pass) break;
        /* opaque volumes: parity, then fold over the bounding box */
        if (f->mv_op) {
            vkCmdPushConstants(cmd, g.mv_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof view3d, &view3d);
            for (uint32_t vi = 0; vi < f->nvols; vi++) {
                const vk_mvol *v = &f->vols[vi];
                if (v->list != 1) continue;
                if (v->vcount) {
                    VkPipeline p = mv_pipeline(MVP_TOGGLE, 0, 0, 0);
                    if (!p) { vkCmdEndRendering(cmd); return 0; }
                    if (p != bound) {
                        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                        bound = p;
                        vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_GREATER);
                        vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
                    }
                    vkCmdSetScissor(cmd, 0, 1, &full);
                    vkCmdDraw(cmd, v->vcount, 1, v->vfirst, 0);
                }
                VkPipeline p = mv_pipeline(v->mode == 1 ? MVP_CLOSE_INCL : MVP_CLOSE_EXCL, 0, 0, 0);
                if (!p) { vkCmdEndRendering(cmd); return 0; }
                if (p != bound) {
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                    bound = p;
                    vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_ALWAYS);
                    vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
                }
                VkRect2D bb = {{v->x0, v->y0}, {(uint32_t)(v->x1 - v->x0 + 1), (uint32_t)(v->y1 - v->y0 + 1)}};
                vkCmdSetScissor(cmd, 0, 1, &bb);
                vkCmdDraw(cmd, 3, 1, f->nv_all - 3, 0);
            }
        }
        vkCmdEndRendering(cmd);
        transition(cmd, alt, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
        mem_barrier(cmd);
        ca[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ri.colorAttachmentCount = 1;
        if (f->mv_tr) {   /* translucent volume lists */
            ri.pDepthAttachment = ri.pStencilAttachment = NULL;
            if (ms) ri.colorAttachmentCount = 0;   /* MSAA: 1x, no attachments (pixel centres) */
            vkCmdBeginRendering(cmd, &ri);
            vkCmdSetViewport(cmd, 0, 1, &vp);
            VkPipeline p = mv_pipeline(MVP_LIST, 0, 0, 0);
            if (!p) { vkCmdEndRendering(cmd); return 0; }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            bound = p;
            vkCmdSetScissor(cmd, 0, 1, &full);
            uint32_t ord = 0;
            for (uint32_t vi = 0; vi < f->nvols; vi++) {
                const vk_mvol *v = &f->vols[vi];
                if (v->list != 3) continue;
                push_draw pc = view3d;
                pc.mv = ord++ << 1 | (v->mode == 2);
                vkCmdPushConstants(cmd, g.mv_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
                if (v->vcount) vkCmdDraw(cmd, v->vcount, 1, v->vfirst, 0);
            }
            vkCmdEndRendering(cmd);
            mem_barrier(cmd);
            ri.pDepthAttachment = ri.pStencilAttachment = &dpa;
            ri.colorAttachmentCount = 1;
        }
        dpa.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        dpa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        if (ms) {   /* the samples are averaged into the slot at the end; kept only for the per-pixel resolve */
            ca[0].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            ca[0].resolveImageView = f->slot->im.view;
            ca[0].resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca[0].storeOp = f->oit ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
        vkCmdBeginRendering(cmd, &ri);
        vkCmdSetViewport(cmd, 0, 1, &vp);
        if (f->mv_op) {   /* affected visible fragments inside: the inside colour */
            VkPipeline p = mv_pipeline(MVP_APPLY, 0, 0, 0);
            if (!p) { vkCmdEndRendering(cmd); return 0; }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
            vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_ALWAYS);
            vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
            vkCmdSetScissor(cmd, 0, 1, &full);
            vkCmdPushConstants(cmd, g.mv_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof view3d, &view3d);
            vkCmdDraw(cmd, 3, 1, f->nv_all - 3, 0);
        }
        bound = VK_NULL_HANDLE;
        last_op = last_write = -1;
    }
    vkCmdEndRendering(cmd);
    if (f->mv_tr) {
        mem_barrier(cmd);
        VkBufferCopy bc = {0, 0, MV_HEADER_BYTES};
        vkCmdCopyBuffer(cmd, g.mv_heads, g.mv_hdr.buf, 1, &bc);
    }
    return 1;
}

/* Draws rl into slot `si` at `scale`; reduces it to native size into rgba
 * (may be NULL) and copies the large picture into high (may be NULL).
 * Widescreen (frame.wide > 1): the slot is W = w * scale + 2 * pad wide, 3D
 * draws are stretched over all of it, 2D draws keep scale x their size,
 * centred (pvr.h), and rgba is the centre.  Per-pixel translucency
 * (frame.autosort): list-2 draws append their fragments to per-pixel lists
 * (pvr_gpu.frag -DOIT, early depth test >= against the opaque depth, no
 * depth write), then pvr_oit_resolve.comp blends each list in depth order
 * into the colour image; when the fragment buffer overflows, it grows and
 * the frame is drawn again. */
static int render_after(const pvr_rlist *rl, int si, unsigned scale, uint32_t *rgba, uint32_t *high, int oit, int mv,
                        int mv_tr, uint32_t w, uint32_t h, uint32_t W, uint32_t H, double t_start, double t_rec, int rtt);
/* n bytes of g.staging for the render being recorded (RF[rf_cur]): a ring
 * after the previous render's part; a part still read by a render in flight
 * is waited for (its fence only), and the buffer grows (queue idle) when n
 * does not fit at all.  *at = the offset. */
static int stage_alloc(VkDeviceSize n, VkDeviceSize *at) {
    n = (n + 15) & ~(VkDeviceSize)15;
    rframe *me = &RF[rf_cur];
    me->stage_lo = me->stage_hi = 0;
    if (!g.staging.buf || g.staging.size < n) {
        if (rf_n) queue_idle(g.queue);   /* in-flight uploads read the old buffer */
        if (!buf_ensure(&g.staging, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0)) return 0;
        g_stage_at = 0;
        for (int i = 0; i < RF_MAX; i++) RF[i].stage_lo = RF[i].stage_hi = 0;
    }
    VkDeviceSize lo = (g_stage_at + 15) & ~(VkDeviceSize)15;
    if (lo + n > g.staging.size) lo = 0;
    for (int i = 0; i < rf_n; i++) {
        rframe *f = &RF[(rf_head + i) % RF_MAX];
        if (f->stage_hi > f->stage_lo && lo < f->stage_hi && f->stage_lo < lo + n) {
            vkWaitForFences(g.dev, 1, &f->fence, VK_TRUE, 5000000000ull);
            f->stage_lo = f->stage_hi = 0;   /* its uploads are done */
        }
    }
    me->stage_lo = lo;
    me->stage_hi = lo + n;
    g_stage_at = lo + n;
    *at = lo;
    return 1;
}
/* timestamps around a render (RF[rf_cur].qpool): each written once all
 * earlier work on the queue is done, so end - start is this render's own GPU
 * time even with others queued before it; the marks between split it into
 * phases (ILLBLEED_VK_PROFILE's line): texture uploads and list clears, the
 * draws (MSAA resolve of frames without lists included), the per-pixel lists'
 * resolve, the native reduction and readback */
static void ts_write(VkCommandBuffer cmd, uint32_t q) {
    if (!g.ts_ok) return;
    if (q == TS_START) vkCmdResetQueryPool(cmd, RF[rf_cur].qpool, 0, TS_N);
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, RF[rf_cur].qpool, q);
}
/* ILLBLEED_TEST_GPU_SLOW=skip:renders:blits (tests only): after `skip`
 * renders, that many renders each get that many filtered 2048 x 2048 blits
 * at their start (about 0.09 ms each at full clocks on an RTX 3070), a GPU
 * slowed the way a clock ramp after a light screen slows it, on any machine:
 * what the renders in flight must absorb without the emulation waiting. */
static void test_gpu_slow(VkCommandBuffer cmd) {
    static int parsed, skip, left, blits;
    static vimg a, b;
    if (!parsed) {
        parsed = 1;
        const char *e = getenv("ILLBLEED_TEST_GPU_SLOW");
        if (!e || sscanf(e, "%d:%d:%d", &skip, &left, &blits) != 3 || left <= 0 || blits <= 0) left = 0;
    }
    if (left <= 0) return;
    if (skip > 0) { skip--; return; }
    const VkImageUsageFlags use = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!a.img && (!img_make(&a, 2048, 2048, 1, COLOR_FMT, use, VK_IMAGE_ASPECT_COLOR_BIT) ||
                   !img_make(&b, 2048, 2048, 1, COLOR_FMT, use, VK_IMAGE_ASPECT_COLOR_BIT))) {
        left = 0;
        return;
    }
    left--;
    raw_transition(cmd, a.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    raw_transition(cmd, b.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    for (int i = 0; i < blits; i++) {
        mem_barrier(cmd);
        VkImageBlit bl;
        memset(&bl, 0, sizeof bl);
        bl.srcSubresource.aspectMask = bl.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bl.srcSubresource.layerCount = bl.dstSubresource.layerCount = 1;
        bl.srcOffsets[1].x = bl.srcOffsets[1].y = 2048;
        bl.srcOffsets[1].z = bl.dstOffsets[1].z = 1;
        bl.dstOffsets[1].x = bl.dstOffsets[1].y = 2047 - (i & 7);
        const vimg *s = (i & 1) ? &b : &a, *d = (i & 1) ? &a : &b;
        vkCmdBlitImage(cmd, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
    }
    mem_barrier(cmd);
}
/* a render's fence wait: its GPU time goes to the interval's statistics
 * (spg.c: [stall] / [stallwatch] lines), and a wait of FENCE_NOTE_MS or more
 * is logged with the render's own GPU time (at most 10 lines in 10 s; the
 * rest are counted).  A GPU time close to the wait means the render itself
 * was slow (low clocks: graphics.md "Real-time GPU waits are inflated by GPU
 * power states"); a short one, that it queued behind other work. */
#define FENCE_NOTE_MS 8.0
static double g_ts_phase[TS_N - 1];   /* the last measured render's phases (ts_write's marks) */
static void fence_note(double waited, double gpu, int in_flight, double queued) {
    if (gpu >= 0) hostprof_gpu_ms(gpu);
    if (waited < FENCE_NOTE_MS) return;
    static double win_t0;
    static int win_n, hidden;
    double t = now_ms();
    if (t - win_t0 > 10000.0) {
        if (hidden) fprintf(stderr, "[vk] (%d more render fence waits of %.0f ms or more not logged)\n", hidden, FENCE_NOTE_MS);
        win_t0 = t;
        win_n = hidden = 0;
    }
    if (++win_n > 10) { hidden++; return; }
    char gs[160];
    if (gpu >= 0)   /* with its phases (ts_write): what in the render was slow */
        snprintf(gs, sizeof gs, "%.1f ms: uploads / clears %.1f, draws %.1f, list resolve %.1f, reduction %.1f", gpu,
                 g_ts_phase[0], g_ts_phase[1], g_ts_phase[2], g_ts_phase[3]);
    else snprintf(gs, sizeof gs, "unknown");
    if (queued > 0)
        fprintf(stderr, "[vk] render fence wait %.1f ms (GPU time %s; submitted %.1f ms before, %d more in flight)\n", waited,
                gs, queued, in_flight);
    else fprintf(stderr, "[vk] render fence wait %.1f ms (GPU time %s; synchronous)\n", waited, gs);
}
/* where an overflowed render is drawn again (synchronously, after every
 * render submitted so far).  Into its own slot only when no later render in
 * flight draws there; else into the scratch slot, as only its readbacks are
 * needed: the slot keeps the newer picture and nothing later is drawn again.
 * Up to 0.5.7 the redo went into the slot and flagged every later render in
 * flight into that slot to be drawn again at its completion, one synchronous
 * render each (code review D2-1 M1: about six for one overflow with 12 in
 * flight), and a render submitted after the flagging could be overwritten by
 * an older one's redraw.  Its render-to-texture capture likewise only when no
 * later render in flight captures the same id (that one's picture is the
 * newer).  The scratch slot is never presented; the renders in flight into it
 * have their readbacks and captures in their own command buffers, which run
 * before the redo. */
static void redo_target(int *si, int *rtt) {
    for (int i = 0; i < rf_n; i++) {
        const rframe *f = &RF[(rf_head + i) % RF_MAX];
        if (!f->active) continue;
        if (f->si == *si) *si = PVR_VK_SCRATCH;
        if (*rtt >= 0 && f->rtt == *rtt) *rtt = -1;
    }
}
static unsigned g_redo_n, g_redo_scratch;   /* redos; those drawn into the scratch slot (pvr_vk_test_redo_stats) */
static unsigned g_test_overflow;            /* pvr_vk_test_oit_overflow */
static uint32_t g_last_frags, g_last_list;  /* the last completed render's lists (pvr_vk_last_lists) */
void pvr_vk_test_oit_full(int on) { g_test_oit_full = on; }
void pvr_vk_last_lists(uint32_t *frags, uint32_t *longest) {
    if (frags) *frags = g_last_frags;
    if (longest) *longest = g_last_list;
}
void pvr_vk_test_oit_overflow(unsigned n) { g_test_overflow = n; }
void pvr_vk_test_redo_stats(unsigned *redos, unsigned *into_scratch) {
    if (redos) *redos = g_redo_n;
    if (into_scratch) *into_scratch = g_redo_scratch;
}
/* the GPU time of frame k's last render (its fence has signalled), -1 if unknown */
static double rf_gpu_ms(int k) {
    if (!g.ts_ok || !RF[k].qpool) return -1;
    uint64_t t[TS_N];
    if (vkGetQueryPoolResults(g.dev, RF[k].qpool, 0, TS_N, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
        return -1;
    for (int i = 0; i < TS_N - 1; i++) g_ts_phase[i] = (double)((t[i + 1] - t[i]) & g.ts_mask) * g.ts_period / 1e6;
    if (g.profile) {
        for (int i = 0; i < TS_N - 1; i++) g.prof_gpu[i] += g_ts_phase[i];
        g.prof_gpu_n++;
    }
    double ms = (double)((t[TS_END] - t[TS_START]) & g.ts_mask) * g.ts_period / 1e6;
    {   /* ILLBLEED_VK_GPU_LOG=ms: every render whose GPU time is ms or more, by phase, with its per-pixel lists */
        static double thr = -2;
        if (thr == -2) { const char *e = getenv("ILLBLEED_VK_GPU_LOG"); thr = e && *e ? atof(e) : -1; }
        if (thr >= 0 && ms >= thr) {
            if (RF[k].oit) buf_invalidate(&g.oit_hdr);   /* frame k's buffers are in g */
            const uint32_t *hd = RF[k].oit ? (const uint32_t *)g.oit_hdr.map : NULL;
            fprintf(stderr, "[vk] render GPU time %.2f ms (uploads / clears %.2f, draws %.2f, list resolve %.2f, reduction %.2f), %u list fragments, longest list %u, at vblank %llu\n",
                    ms, g_ts_phase[0], g_ts_phase[1], g_ts_phase[2], g_ts_phase[3], hd ? hd[0] : 0, hd ? hd[4] : 0,
                    (unsigned long long)holly_raise_count(0, 3));
            }
    }
    return ms;
}

/* ------------------------------------------------------------------------
 * Anti-aliasing (hostopt aa, display.h AA_*)
 *
 * MSAA: the frame is drawn into multisampled colour / depth (+ stencil and
 * the inside colour for modifier-volume frames) images that are resolved
 * (averaged) into the slot at the end of the last rendering, so the slot,
 * the native reduction and presentation are unchanged.  What it covers:
 *   - polygon edges of every list, and hardware-blended translucency per
 *     sample;
 *   - punch-through (alpha-tested) draws are shaded per sample (sample-rate
 *     shading), so their cut-out edges inside textures are smoothed too;
 *   - per-pixel translucency: list fragments carry the mask of the samples
 *     that passed the early depth test (VK_EXT_post_depth_coverage; without
 *     it the list pipeline runs per sample, one sample per fragment), and the
 *     resolve blends each sample's own fragments onto that sample of the
 *     opaque picture, then averages: translucent edges and the opaque edges
 *     behind them are both antialiased, with the hardware's per-pixel order;
 *   - modifier volumes: the stencil parity is counted per sample, so shadow
 *     edges are antialiased; the inside colour is applied per sample.
 *     Translucent volumes (per-pixel lists of volume faces) are rasterised at
 *     pixel centres as without MSAA: their edges stay per pixel.
 * Not covered: texture aliasing inside polygons (texture filtering's job) and
 * the edges of translucent modifier volumes.  Shading is per pixel except for
 * punch-through, so MSAA costs far less than SSAA.
 * SSAA 2x renders at twice the scale (auto or manual), clamped to the
 * device's image size; the presenter filters it down (see Presentation).
 * ---------------------------------------------------------------------- */
static void ms_pipes_free(void) {
    VkPipeline *all[] = {&g.ms_pipes[0][0], &g.ms_pipes[1][0], &g.ms_mv_op[0][0], &g.ms_mv_op[1][0], &g.ms_mv_tr[0][0],
                         &g.ms_mv_tr[1][0], &g.ms_mv_misc[0], &g.mv_list_noatt};
    const int n[] = {66, 66, 65, 65, 66, 66, 7, 1};
    for (int k = 0; k < 8; k++)
        for (int i = 0; i < n[k]; i++)
            if (all[k][i]) { vkDestroyPipeline(g.dev, all[k][i], NULL); all[k][i] = VK_NULL_HANDLE; }
}
/* MSAA samples for a W x H frame (1 = none): the setting clamped to the device */
static int ms_samples(uint32_t W, uint32_t H) {
    int want = dm_aa_samples(g.aa);
    if (want <= 1) {   /* SSAA: frame_scale wrote the status */
        if (g.aa != AA_SSAA2) snprintf(g.aa_status, sizeof g.aa_status, "off");
        return 1;
    }
    int s = dm_clamp_samples(want, g.ms_counts);
    if (s <= 1) {
        snprintf(g.aa_status, sizeof g.aa_status, "MSAA unsupported on this device: off");
        return 1;
    }
    /* the sample count that failed (or more) at this size; fewer are tried
     * (any failure turned every count off: code review S-11) */
    if (g.ms_failed && s >= g.ms_failed && g.ms_fail_w == W && g.ms_fail_h == H) {
        snprintf(g.aa_status, sizeof g.aa_status, "MSAA %dx: out of GPU memory at %ux%u: off", s, W, H);
        return 1;
    }
    if (s != want) snprintf(g.aa_status, sizeof g.aa_status, "MSAA %dx (%dx unsupported)", s, want);
    else snprintf(g.aa_status, sizeof g.aa_status, "MSAA %dx", s);
    return s;
}
/* the multisampled images for a W x H frame (mv: depth + stencil and the
 * inside colour, else depth); 0 when they cannot be allocated */
static int ms_ensure(uint32_t W, uint32_t H, int s, int mv) {
    int ok = 1;
    double t0 = now_ms();
    int made = 0;
    if (!g.ms_color.img || g.ms_color.w != W || g.ms_color.h != H || g.ms_built != s) {
        made = 1;
        queue_idle(g.queue);
        img_free(&g.ms_color);
        img_free(&g.ms_depth);
        img_free(&g.ms_ds);
        img_free(&g.ms_alt);
        if (g.ms_built != s) {
#ifdef _WIN32
            AcquireSRWLockExclusive(&g_ms_lock);
#endif
            ms_pipes_free();
            g.ms_built = s;
#ifdef _WIN32
            ReleaseSRWLockExclusive(&g_ms_lock);
#endif
        }
        ok = img_make_ms(&g.ms_color, W, H, 1, COLOR_FMT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, s);
    }
    /* D2: both depth kinds made with the colour (at start-up, a resolution or
     * MSAA change).  Made when first needed, the volumes' depth + stencil and
     * inside colour (~180 MB at 2560x1440 4x) held the first frame with
     * shadows, the first after loading a state, 22-32 ms in the driver
     * (vblank 94532 of the 0.4.1 reports: 48 ms).  Illbleed: unchanged. */
    const int both = made && g_sh4rt_game == SH4RT_GAME_D2;
    /* an image made ahead (both) that this frame does not use and that
     * cannot be allocated is left for when it is needed; it turned MSAA off
     * for frames that fit (code review S-11) */
    if (ok && (!mv || both) && !g.ms_depth.img) {
        made = 1;
        int r = img_make_ms(&g.ms_depth, W, H, 1, DEPTH_FMT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, s);
        if (!r && mv) img_free(&g.ms_depth);
        else ok = r;
    }
    if (ok && (mv || both) && !g.ms_ds.img) {
        made = 1;
        int r = img_make_ms(&g.ms_ds, W, H, 1, DS_FMT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                            VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, s) &&
                img_make_ms(&g.ms_alt, W, H, 1, COLOR_FMT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            VK_IMAGE_ASPECT_COLOR_BIT, s);
        if (!r && !mv) {
            img_free(&g.ms_ds);
            img_free(&g.ms_alt);
        } else {
            ok = r;
        }
    }
    if (ok && made) realloc_note(mv ? "multisampled images (volumes)" : "multisampled images", W, H, t0);
    if (!ok) {
        if (rf_n) queue_idle(g.queue);   /* renders in flight may use the ones that were made */
        img_free(&g.ms_color);
        img_free(&g.ms_depth);
        img_free(&g.ms_ds);
        img_free(&g.ms_alt);
        g.ms_failed = s;   /* this count and more: off at this size */
        g.ms_fail_w = W;
        g.ms_fail_h = H;
        fprintf(stderr, "[vk] cannot allocate %dx multisampled images at %ux%u: MSAA off at this size\n", s, W, H);
    }
    return ok;
}
/* integer scaling (hostopt.h integer_scale): D2 only.  The presenter shows the
 * picture at a whole multiple of 480 lines (display.h dm_present_rect) and
 * "auto" renders at that multiple, so the copy is 1:1 */
static int integer_on(void) { return g_hostopt.integer_scale && g_sh4rt_game == SH4RT_GAME_D2; }
static unsigned auto_scale(uint32_t w, uint32_t h) {
    return integer_on() ? (unsigned)dm_integer_scale((int)w, (int)h, pvr_wide_factor(), 8)
                        : (unsigned)dm_auto_scale((int)w, (int)h, pvr_wide_factor(), 8);
}
/* the picture width at a scale (widescreen columns included) */
static uint32_t frame_width(uint32_t w, float wide, unsigned s) { return w * s + 2 * pvr_wide_pad(w, wide, s); }
/* the scale a game frame renders at: the setting (0 = auto from the output
 * size and the display aspect), doubled for SSAA within the image size limit */
static unsigned frame_scale(const pvr_rlist *rl) {
    unsigned s = g.scale;
    if (!s) s = g.out_w && g.out_h ? auto_scale(g.out_w, g.out_h) : 2;
    g.last_scale = s;
    if (dm_aa_ssaa(g.aa) > 1) {
        uint32_t lim = g.max_dim ? g.max_dim : 16384;
        if (lim > 16384) lim = 16384;
        unsigned s2 = s * 2;
        while (s2 > s && (frame_width(rl->frame.width, rl->frame.wide, s2) > lim || rl->frame.height * s2 > lim)) s2--;
        if (s2 != s * 2) {
            static unsigned warned;
            if (warned != s2) { warned = s2; fprintf(stderr, "[vk] SSAA: %ux exceeds the image size limit: %ux\n", s * 2, s2); }
            snprintf(g.aa_status, sizeof g.aa_status, "SSAA (%ux of %ux: image size limit)", s2, s);
        } else snprintf(g.aa_status, sizeof g.aa_status, "SSAA 2x (%ux)", s2);
        s = s2;
    }
    return s;
}

/* records and submits one render; defer = 0 waits and reads back (returns
 * 1), defer = 1 returns 2 with the work in flight (pvr_vk_finish completes
 * it).  0 = failed. */
/* a render's uploads submitted: its new textures (and the white texel) hold
 * their texels for every later render on the queue */
static int g_white_up;   /* this render records the white texel's upload */
static void uploads_submitted(const pvr_texture *const *ups, uint32_t nup, int smooth) {
    for (uint32_t i = 0; i < nup; i++) {
        const pvr_texture *t = ups[i];
        int gen = smooth && t->levels == 1 && (t->width > 1 || t->height > 1);
        gtex *gt = tex_find(gen ? t->key ^ GENMIP_SALT : t->key);
        if (gt) gt->ready = 1;
    }
    if (g_white_up) g.white_ready = 1;
    g_white_up = 0;
}
static int render_into(const pvr_rlist *rl, int si, unsigned scale, uint32_t *rgba, uint32_t *high, int defer, int rtt) {
#ifdef _WIN32
    g_render_tid = GetCurrentThreadId();
#endif
    if (!available()) return 0;
    double t_start = g.profile ? now_ms() : 0;
    if (scale < 1) scale = 1;
    if (scale > 16) scale = 16;
    const uint32_t w = rl->frame.width, h = rl->frame.height;
    if (!w || !h || w > 2048 || h > 2048) return 0;
    const uint32_t pad = pvr_wide_pad(w, rl->frame.wide, scale), W = w * scale + 2 * pad, H = h * scale;
    if (W > 16384 || H > 16384 || (g.max_dim && (W > g.max_dim || H > g.max_dim))) return 0;
    g.fms = 1;
    int fms = ms_samples(W, H);
    /* the per-pixel lists at their full pre-size the first time a picture of
     * this size is drawn, translucent or not (a title screen, a menu): made at
     * the first translucent frame instead (450 MiB at 2560x1440 MSAA 4x, then
     * a regrow) they cost a 38.6 ms frame right after a load (D2 0.4.1
     * report, "GPU memory 38.6") */
    if (g_hostopt.oit && g.oit_ok && (W != g.oit_pre_w || H != g.oit_pre_h)) {
        g.oit_pre_w = W;
        g.oit_pre_h = H;
        uint64_t lim = oit_presize_max(W, H);
        if (lim > (uint64_t)W * H * OIT_PRESIZE_LAYERS) lim = (uint64_t)W * H * OIT_PRESIZE_LAYERS;   /* not the 512 MiB floor at 1x */
        if (g.oit_cap < lim) {
            vkprof pf_mem = vkprof_begin();
            if (!oit_ensure(W, H, lim)) oit_ensure(W, H, 0);   /* too big: the frames grow it as before */
            vkprof_end(HOSTPROF_VK_MEM, pf_mem);
        }
    }
    int oit = 0;   /* per-pixel lists this frame */
    if (rl->frame.autosort)
        for (uint32_t i = 0; i < rl->ndraws && !oit; i++) oit = rl->draws[i].st.list == 2;
    if (oit && !g.oit_ok) {
        static int warned;
        if (!warned++) fprintf(stderr, "[vk] no fragmentStoresAndAtomics: translucency blended in submission order\n");
        oit = 0;
    }
    /* every translucent triangle flat: drawn in the per-pixel order with
     * hardware blending, no lists (tr_order; frames with volumes keep them) */
    uint32_t ntr_runs = 0, tr_first = rl->ndraws;
    if (oit && !rl->nmvtris && (ntr_runs = tr_order(rl, &tr_first)) != 0) {
        oit = 0;
        g.tr_order_frames++;
    }
    const int oit_packed = oit && (rl->frame.hw & PVR_HW_BLEND) && rl->nverts / 3 < OIT_PACKED_TRIS && !g_test_oit_full;
    uint64_t oit_want = 0;   /* pre-size the lists from the CPU-side bound (never shrinks) */
    if (oit) {
        const uint64_t lim = oit_presize_max(W, H);
        uint64_t bound = oit_bound(rl, w, scale, pad, W, H, oit_packed ? 2 * lim : lim);
        if (fms > 1 && !g.pdc) bound *= (uint64_t)fms;   /* MSAA without post-depth coverage: a fragment per sample */
        if (oit_packed) bound = (bound + 1) / 2;
        if (bound > g.oit_cap) {
            oit_want = bound + bound / 4;
            /* at least four layers: the bound grows over the first scenes, and
             * each step was a reallocation whose first frame waited 20-30 ms */
            if (oit_want < (uint64_t)W * H * 4) oit_want = (uint64_t)W * H * 4;
            /* growing a buffer already made: straight to the limit (each step
             * is a queue idle, a free and an allocation: 450 -> 772 -> 900 MiB
             * at 2560x1440 MSAA 4x was a 27 ms frame in D2's 0.4.1 reports) */
            if (g.oit_cap) oit_want = lim;
            if (oit_want > lim) oit_want = lim;
        }
        /* a recent frame used over 3/4 of the buffer: grow now, before
         * recording, rather than overflow and draw a frame again */
        if (g.oit_ahead > g.oit_cap && g.oit_ahead > oit_want) oit_want = g.oit_ahead;
        g.oit_ahead = 0;
    }
    if (oit && !oit_ensure(W, H, oit_want) && !(oit_want && oit_ensure(W, H, 0))) {   /* too big: overflow + regrow */
        static int warned;
        if (!warned++) fprintf(stderr, "[vk] cannot allocate per-pixel lists: translucency blended in submission order\n");
        oit = 0;
    }
    /* modifier volumes: only when a phase has both volumes and affected draws
     * (pvr_soft.c render_at); other frames take the pipelines above */
    static vk_mvol *vols;
    static uint32_t cap_vols;
    uint32_t nvols = 0, first_tr = rl->ndraws;
    int mv_op = 0, mv_tr = 0;
    const float xa3v = pad ? (float)W / (float)w : (float)scale;
    if (rl->nmvtris && g.mv_ok) {
        if (rl->nmvtris > cap_vols) {
            vk_mvol *nv = (vk_mvol *)realloc(vols, rl->nmvtris * sizeof *nv);
            if (!nv) return 0;
            vols = nv;
            cap_vols = rl->nmvtris;
        }
        nvols = mv_find(rl, xa3v, (float)scale, W, H, vols);
        int vol_op = 0, vol_tr = 0;
        for (uint32_t i = 0; i < nvols; i++) {
            if (vols[i].list == 1) vol_op = 1;
            else vol_tr = 1;
        }
        for (uint32_t i = 0; i < rl->ndraws; i++) {
            if (rl->draws[i].mod == PVR_MOD_NONE) continue;
            if (rl->draws[i].st.list == 2) mv_tr |= vol_tr;
            else mv_op |= vol_op;
        }
        for (uint32_t i = 0; i < rl->ndraws; i++)
            if (rl->draws[i].st.list == 2) { first_tr = i; break; }
    }
    const int mv = mv_op || mv_tr;
    if (mv && !mv_ensure(W, H, 0)) return 0;   /* translucent draws bind the lists even when unused */
    if (fms > 1 && !ms_ensure(W, H, fms, mv)) fms = 1;
    if (fms == 1 && g.ms_color.img && dm_aa_samples(g.aa) <= 1) {
        /* MSAA turned off in the settings: its images go (code review D2-1
         * L5: ~180 MB at 2560x1440 4x stayed until exit).  Only when the
         * setting is off, not for a size MSAA failed at (frames of other sizes
         * still use them).  The pipelines stay (ms_built): small. */
        queue_idle(g.queue);
        img_free(&g.ms_color);
        img_free(&g.ms_depth);
        img_free(&g.ms_ds);
        img_free(&g.ms_alt);
    }
    if (mv && fms == 1) {
        /* both checked: an earlier allocation of the inside colour can have
         * failed after depth + stencil was made (code review D2-1 L4) */
        if (!g.depth_mv.img || !g.alt.img || g.depth_mv.w != W || g.depth_mv.h != H) {
            double t0 = now_ms();
            queue_idle(g.queue);
            img_free(&g.depth_mv);
            img_free(&g.alt);
            if (!img_make(&g.depth_mv, W, H, 1, DS_FMT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                          VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) ||
                !img_make(&g.alt, W, H, 1, COLOR_FMT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT))
                return 0;
            realloc_note("depth + stencil (volumes)", W, H, t0);
        }
    }
    g.fms = fms;
    slot_t *slot = &g.slots[si];
    if (!ensure_slot(slot, w, h, scale, W, H)) return 0;
    slot->valid = 0;
    slot->pad = pad;
    if (fms == 1 && !mv && (!g.depth.img || g.depth.w != W || g.depth.h != H)) {
        double t0 = now_ms();
        queue_idle(g.queue);
        img_free(&g.depth);
        if (!img_make(&g.depth, W, H, 1, DEPTH_FMT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT))
            return 0;
        realloc_note("depth", W, H, t0);
    }
    g.frame++;

    /* vertices: depth = 1/w x 2^-k with 2^k above the frame's largest 1/w
     * (exact scaling; ndc z stays in [0, 0.5)), w = 1/(1/w); a triangle with
     * a non-positive or non-finite 1/w is drawn affine (w = 1) */
    float maxz = 0.f;
    for (uint32_t i = 0; i < rl->nverts; i++)
        if (pos_finite(rl->verts[i].z) && rl->verts[i].z > maxz) maxz = rl->verts[i].z;
    if (mv)   /* volume triangles share the depth scale */
        for (uint32_t i = 0; i < rl->nmvtris; i++)
            for (int j = 0; j < 3; j++)
                if (pos_finite(rl->mvtris[i].z[j]) && rl->mvtris[i].z[j] > maxz) maxz = rl->mvtris[i].z[j];
    int e = 0;
    if (maxz > 0.f) frexpf(maxz, &e);   /* maxz < 2^e */
    float k = ldexpf(1.f, -(e + 1));
    uint32_t nv = rl->nverts ? rl->nverts : 3;
    /* frames with volumes: then each volume's triangles, then a full-view triangle */
    const uint32_t mv_vbase = nv, nv_all = mv ? nv + 3 * rl->nmvtris + 3 : nv;
    if (!buf_ensure(&g.vertices, (VkDeviceSize)nv_all * sizeof(gpu_vtx), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 0)) return 0;
    gpu_vtx *gv = (gpu_vtx *)g.vertices.map;
    memset(gv, 0, sizeof(gpu_vtx) * 3);
    if (mv) {
        const pvr_vertex *v2s = rl->verts2 ? rl->verts2 : rl->verts;
        for (uint32_t i = 0; i < rl->nverts; i++) {
            gv[i].u2 = v2s[i].u;
            gv[i].v2 = v2s[i].v;
            gv[i].base2 = v2s[i].base;
            gv[i].offset2 = v2s[i].offset;
        }
        uint32_t at = mv_vbase;
        for (uint32_t vi = 0; vi < nvols; vi++) {
            vk_mvol *v = &vols[vi];
            v->vfirst = at;
            for (uint32_t i = v->first; i < v->end; i++) {
                const pvr_mvtri *t = &rl->mvtris[i];
                if (t->culled || t->list != v->list) continue;
                int affine = !pos_finite(t->z[0]) || !pos_finite(t->z[1]) || !pos_finite(t->z[2]);
                for (int j = 0; j < 3; j++) {
                    gpu_vtx *o = &gv[at++];
                    memset(o, 0, sizeof *o);
                    float z = t->z[j], d = z * k;
                    o->x = t->x[j];
                    o->y = t->y[j];
                    o->depth = d > 0.f ? (d < 1.f ? d : 1.f) : 0.f;
                    o->w = affine ? 1.f : 1.f / z;
                    o->z = z;
                }
            }
            v->vcount = at - v->vfirst;
        }
        gpu_vtx *f = &gv[nv_all - 3];   /* covers the 3D view [0, w] x [0, h] */
        memset(f, 0, 3 * sizeof *f);
        f[0].w = f[1].w = f[2].w = 1.f;
        f[1].x = 2.f * (float)w;
        f[2].y = 2.f * (float)h;
    }
    for (uint32_t i = 0; i + 2 < rl->nverts; i += 3) {
        const pvr_vertex *v = &rl->verts[i];
        int affine = !pos_finite(v[0].z) || !pos_finite(v[1].z) || !pos_finite(v[2].z);
        for (int j = 0; j < 3; j++) {
            gpu_vtx *o = &gv[i + (uint32_t)j];
            float z = v[j].z;
            o->x = v[j].x;
            o->y = v[j].y;
            float d = z * k;
            o->depth = d > 0.f ? (d < 1.f ? d : 1.f) : 0.f;
            o->w = affine ? 1.f : 1.f / z;
            o->z = z;
            o->u = v[j].u;
            o->v = v[j].v;
            o->base = v[j].base;
            o->offset = v[j].offset;
        }
    }

    frame_ubo *u = (frame_ubo *)g.ubo.map;
    argb_to_vec(rl->frame.fog_col_table, u->fog_col_table);
    argb_to_vec(rl->frame.fog_col_vertex, u->fog_col_vertex);
    u->fog_density = rl->frame.fog_density;
    u->alpha_ref = rl->frame.alpha_ref;
    u->lod_bias = -1.5f + log2f((float)scale);
    u->pad = (float)scale;   /* the shaders' frame.scale (sharpTexture) */
    u->hw = g_frame_hw = rl->frame.hw;
    for (int i = 0; i < 128; i++) u->fog_table[i] = rl->frame.fog_table[i];

    /* textures: look up by key, stage the new ones */
    static vimg **images;
    static uint32_t cap_images;
    static uint8_t *rtt_use;   /* per texture: sampled from capture rtt_use - 1 (0: as decoded) */
    static vimg rtt_views[PVR_RTT_MAX];
    if (rl->ntex + 1 > cap_images) {
        vimg **ni = (vimg **)realloc(images, (rl->ntex + 1) * sizeof *ni);
        if (!ni) return 0;
        images = ni;
        uint8_t *nu = (uint8_t *)realloc(rtt_use, rl->ntex + 1);
        if (!nu) return 0;
        rtt_use = nu;
        cap_images = rl->ntex + 1;
    }
    if (rl->has_rtt) rtt_apply(rl, gv, rtt_use, pad);
    else memset(rtt_use, 0, rl->ntex + 1);
    static const pvr_texture **ups;
    static uint8_t *gens;      /* per texture of the frame: generated mipmaps (smooth_textures) */
    static uint32_t cap_ups, cap_gens;
    uint32_t nup = 0;
    VkDeviceSize stage_bytes = g.white_ready ? 0 : 16;
    g_white_up = 0;
    if (rl->ntex + 1 > cap_gens) {
        uint8_t *ng = (uint8_t *)realloc(gens, rl->ntex + 1);
        if (!ng) return 0;
        gens = ng;
        cap_gens = rl->ntex + 1;
    }
    int smooth = g_hostopt.smooth_tex && g.genmip_ok;
    for (uint32_t i = 0; i < rl->ntex; i++) {
        const pvr_texture *t = rl->textures[i];
        if (rtt_use[i]) {   /* a render to texture's GPU picture (rtt_apply) */
            gens[i] = 0;
            continue;
        }
        int gen = smooth && t->levels == 1 && (t->width > 1 || t->height > 1);
        gens[i] = (uint8_t)gen;
        uint64_t key = gen ? t->key ^ GENMIP_SALT : t->key;
        gtex *gt = tex_find(key);
        /* not ready: made by a render that failed before its submission (it
         * kept its garbage for ever: code review S-10); once per frame */
        if (!gt || !gt->im.img || (!gt->ready && gt->last_use != g.frame)) {
            if (!gt) gt = tex_add(key);
            uint32_t levels = gen ? genmip_levels(t->width, t->height) : t->levels;
            g_img_pooled = 1;
            if (!gt->im.img && !img_make(&gt->im, t->width, t->height, levels, TEXEL_FMT,
                                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                             (gen ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0),
                                         VK_IMAGE_ASPECT_COLOR_BIT))
                return 0;
            if (nup + 1 > cap_ups) {
                uint32_t n = cap_ups ? cap_ups * 2 : 64;
                const pvr_texture **nu = (const pvr_texture **)realloc((void *)ups, n * sizeof *nu);
                if (!nu) return 0;
                ups = nu;
                cap_ups = n;
            }
            ups[nup++] = t;
            stage_bytes += (VkDeviceSize)t->level_off[t->levels] * 4;
        }
        gt->last_use = g.frame;
        images[i] = &gt->im;   /* pointers stay valid: no adds after this loop */
    }
    /* tex_add may have reallocated g.tex: resolve pointers again */
    for (uint32_t i = 0; i < rl->ntex; i++) {
        if (rtt_use[i]) {
            vimg *v = &rtt_views[rtt_use[i] - 1];
            *v = g_rttc[rtt_use[i] - 1].im;
            v->view = g_rttc[rtt_use[i] - 1].view1;
            images[i] = v;
            continue;
        }
        images[i] = &tex_find(gens[i] ? rl->textures[i]->key ^ GENMIP_SALT : rl->textures[i]->key)->im;
    }
    /* per draw: flags 21 / 22 of its first and second parameter sets (edge_flags) */
    static uint32_t *eflags;
    static uint32_t cap_eflags;
    if (rl->ndraws * 2 > cap_eflags) {
        uint32_t *ne = (uint32_t *)realloc(eflags, (size_t)rl->ndraws * 2 * sizeof *ne);
        if (!ne) return 0;
        eflags = ne;
        cap_eflags = rl->ndraws * 2;
    }
    for (uint32_t i = 0; i < rl->ndraws; i++) {
        const pvr_draw *d = &rl->draws[i];
        eflags[2 * i] = edge_flags(rl->verts, d, &d->st, scale, rtt_use, rl->ntex);
        eflags[2 * i + 1] = mv && d->mod == PVR_MOD_TWO ? edge_flags(rl->verts2 ? rl->verts2 : rl->verts, d, &d->st2, scale, rtt_use, rl->ntex) : 0;
    }
    VkDeviceSize stage_base = 0;   /* this render's part of the staging ring */
    RF[rf_cur].stage_lo = RF[rf_cur].stage_hi = 0;
    if (stage_bytes && !stage_alloc(stage_bytes, &stage_base)) return 0;

    /* descriptor sets: one per distinct (texture, sampler) in the frame */
    uint32_t want_sets = mv ? 2 * rl->ndraws + 8 : rl->ndraws + 4;   /* volumes: two textures per set */
    if (g.dpool_sets < want_sets) {
        if (g.dpool) vkDestroyDescriptorPool(g.dev, g.dpool, NULL);
        g.dpool = VK_NULL_HANDLE;
        g.dpool_sets = want_sets * 2 > 512 ? want_sets * 2 : 512;
        /* storage buffers: down_set 1, oit_set 2, resolve_set 2, mv_set 4 = 9
         * on a volume frame with per-pixel lists (was 8: a driver that
         * enforces the per-type counts failed mv_set there, and every such
         * frame fell back to the software renderer; code review D2-1 M2) */
        VkDescriptorPoolSize sz[4] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, g.dpool_sets},
                                      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, DPOOL_STORAGE_BUFFERS},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
        VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = g.dpool_sets;
        dp.poolSizeCount = 4;
        dp.pPoolSizes = sz;
        if (vkCreateDescriptorPool(g.dev, &dp, NULL, &g.dpool) != VK_SUCCESS) { g.dpool_sets = 0; return 0; }
    } else vkResetDescriptorPool(g.dev, g.dpool, 0);
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = g.dpool;
    da.descriptorSetCount = 1;
    da.pSetLayouts = &g.ubo_layout;
    if (vkAllocateDescriptorSets(g.dev, &da, &g.ubo_set) != VK_SUCCESS) return 0;
    {
        VkDescriptorBufferInfo bi = {g.ubo.buf, 0, sizeof(frame_ubo)};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = g.ubo_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        wr.pBufferInfo = &bi;
        vkUpdateDescriptorSets(g.dev, 1, &wr, 0, NULL);
    }
    VkDescriptorSet down_set;
    da.pSetLayouts = &g.down_layout;
    if (vkAllocateDescriptorSets(g.dev, &da, &down_set) != VK_SUCCESS) return 0;
    static VkDescriptorSet *dsets;
    static uint32_t cap_dsets;
    if (rl->ndraws > cap_dsets) {
        VkDescriptorSet *nd = (VkDescriptorSet *)realloc(dsets, rl->ndraws * sizeof *nd);
        if (!nd) return 0;
        dsets = nd;
        cap_dsets = rl->ndraws;
    }
    /* memo: (texture + 1) * 64 + sampler -> set, valid for this frame
     * (volume frames: the second set's key in the high half) */
    static struct { uint64_t key; uint64_t frame; VkDescriptorSet set; } memo[4096];
    da.pSetLayouts = mv ? &g.mvtex_layout : &g.tex_layout;
    for (uint32_t i = 0; i < rl->ndraws; i++) {
        const pvr_draw_state *st = &rl->draws[i].st, *st2 = &rl->draws[i].st2;
        int textured = st->textured && st->texture >= 0;
        int textured2 = mv && rl->draws[i].mod == PVR_MOD_TWO && st2->textured && st2->texture >= 0 &&
                        (uint32_t)st2->texture < rl->ntex;
        uint32_t smp = draw_sampler(st, textured && gens[st->texture]);
        uint32_t smp2 = textured2 ? draw_sampler(st2, gens[st2->texture]) : 0;
        uint32_t key1 = (uint32_t)(textured ? st->texture + 1 : 0) * 64 + smp;
        uint64_t key = key1 | (mv ? (uint64_t)((uint32_t)(textured2 ? st2->texture + 1 : 0) * 64 + smp2 + 1) << 32 : 0);
        uint32_t h = (((uint32_t)key * 2654435761u ^ (uint32_t)(key >> 32) * 40503u) >> 20) & 4095, probes = 0;
        while (memo[h].frame == g.frame && memo[h].key != key && probes++ < 4096) h = (h + 1) & 4095;
        if (memo[h].frame == g.frame && memo[h].key == key) { dsets[i] = memo[h].set; continue; }
        if (vkAllocateDescriptorSets(g.dev, &da, &dsets[i]) != VK_SUCCESS) return 0;
        VkDescriptorImageInfo ii[2] = {{g.samplers[smp], textured ? images[st->texture]->view : g.white.view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                       {g.samplers[smp2], textured2 ? images[st2->texture]->view : g.white.view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = dsets[i];
        wr.descriptorCount = mv ? 2 : 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr.pImageInfo = ii;
        vkUpdateDescriptorSets(g.dev, 1, &wr, 0, NULL);
        memo[h].frame = g.frame;
        memo[h].key = key;
        memo[h].set = dsets[i];
    }
    /* native readback target (the compute reduction writes it directly) */
    if (!buf_ensure(&g.readback, (VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1))
        return 0;
    {
        VkDescriptorImageInfo ii = {g.point, slot->im.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo bi = {g.readback.buf, 0, (VkDeviceSize)w * h * 4};
        VkWriteDescriptorSet wr[2];
        memset(wr, 0, sizeof wr);
        wr[0].sType = wr[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[0].dstSet = wr[1].dstSet = down_set;
        wr[0].dstBinding = 0;
        wr[0].descriptorCount = 1;
        wr[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr[0].pImageInfo = &ii;
        wr[1].dstBinding = 1;
        wr[1].descriptorCount = 1;
        wr[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr[1].pBufferInfo = &bi;
        vkUpdateDescriptorSets(g.dev, 2, wr, 0, NULL);
    }
    /* per-pixel lists: set 2 of the draws, and the resolve's set */
    VkDescriptorSet oit_set = VK_NULL_HANDLE, resolve_set = VK_NULL_HANDLE;
    if (oit) {
        da.pSetLayouts = &g.oit_layout;
        if (vkAllocateDescriptorSets(g.dev, &da, &oit_set) != VK_SUCCESS) return 0;
        da.pSetLayouts = fms > 1 ? &g.resolve_ms_layout : &g.resolve_layout;
        if (vkAllocateDescriptorSets(g.dev, &da, &resolve_set) != VK_SUCCESS) return 0;
        VkDescriptorBufferInfo fbi = {g.oit_frags, 0, VK_WHOLE_SIZE}, hbi = {g.oit_heads, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo cii = {VK_NULL_HANDLE, slot->im.view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo mii = {g.point, g.ms_color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr[6];
        memset(wr, 0, sizeof wr);
        for (int k = 0; k < 6; k++) {
            wr[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr[k].descriptorCount = 1;
            wr[k].dstSet = k < 2 ? oit_set : resolve_set;
            wr[k].dstBinding = (uint32_t)(k < 2 ? k : k - 2);
            wr[k].descriptorType = k == 5 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                 : k == 4 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            if (k == 5) wr[k].pImageInfo = &mii;   /* MSAA: the multisampled picture, read per sample */
            else if (k == 4) wr[k].pImageInfo = &cii;
            else wr[k].pBufferInfo = (k & 1) ? &hbi : &fbi;
        }
        vkUpdateDescriptorSets(g.dev, fms > 1 ? 6 : 5, wr, 0, NULL);
    }
    /* volume frames: set 2 = translucency lists, translucent volume lists, inside colour */
    VkDescriptorSet mv_set = VK_NULL_HANDLE;
    if (mv) {
        da.pSetLayouts = &g.mvset_layout;
        if (vkAllocateDescriptorSets(g.dev, &da, &mv_set) != VK_SUCCESS) return 0;
        VkDescriptorBufferInfo bi[4] = {{g.oit_frags, 0, VK_WHOLE_SIZE}, {g.oit_heads, 0, VK_WHOLE_SIZE},
                                        {g.mv_ent, 0, VK_WHOLE_SIZE}, {g.mv_heads, 0, VK_WHOLE_SIZE}};
        VkDescriptorImageInfo ai = {g.point, fms > 1 ? g.ms_alt.view : g.alt.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr[5];
        uint32_t nw = 0;
        memset(wr, 0, sizeof wr);
        for (uint32_t b = 0; b < 5; b++) {
            if (b < 2 && !oit) continue;
            wr[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            wr[nw].dstSet = mv_set;
            wr[nw].dstBinding = b;
            wr[nw].descriptorCount = 1;
            wr[nw].descriptorType = b == 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            if (b == 4) wr[nw].pImageInfo = &ai;
            else wr[nw].pBufferInfo = &bi[b];
            nw++;
        }
        vkUpdateDescriptorSets(g.dev, nw, wr, 0, NULL);
    }

    /* record */
    VkCommandBuffer cmd = g.cmd;
    if (!begin(cmd)) return 0;
    ts_write(cmd, TS_START);
    test_gpu_slow(cmd);
    VkDeviceSize at = stage_base;
    uint8_t *stage = (uint8_t *)g.staging.map;
    if (!g.white_ready) {
        uint32_t white = 0xFFFFFFFFu;
        memcpy(stage + at, &white, 4);
        VkBufferImageCopy c;
        memset(&c, 0, sizeof c);
        c.bufferOffset = at;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageExtent.width = c.imageExtent.height = c.imageExtent.depth = 1;
        transition(cmd, &g.white, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
        vkCmdCopyBufferToImage(cmd, g.staging.buf, g.white.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        transition(cmd, &g.white, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
        at += 16;
        g_white_up = 1;   /* ready once submitted (uploads_submitted) */
    }
    vkprof pf_tex = vkprof_begin();
    for (uint32_t i = 0; i < nup; i++) {
        const pvr_texture *t = ups[i];
        int gen = smooth && t->levels == 1 && (t->width > 1 || t->height > 1);
        vimg *im = &tex_find(gen ? t->key ^ GENMIP_SALT : t->key)->im;
        if (gen) {   /* level 0, then each level blitted from the one above */
            memcpy(stage + at, t->texels, (size_t)t->width * t->height * 4);
            genmip_upload(cmd, im, t->width, t->height, at);
            at += (VkDeviceSize)t->width * t->height * 4;
            continue;
        }
        VkBufferImageCopy c[12];
        memset(c, 0, sizeof c);
        for (uint32_t l = 0; l < t->levels; l++) {
            uint32_t lw = t->width >> l, lh = t->height >> l;
            memcpy(stage + at, t->texels + t->level_off[l], (size_t)(t->level_off[l + 1] - t->level_off[l]) * 4);
            c[l].bufferOffset = at;
            c[l].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            c[l].imageSubresource.mipLevel = l;
            c[l].imageSubresource.layerCount = 1;
            c[l].imageExtent.width = lw ? lw : 1;
            c[l].imageExtent.height = lh ? lh : 1;
            c[l].imageExtent.depth = 1;
            at += (VkDeviceSize)(t->level_off[l + 1] - t->level_off[l]) * 4;
        }
        transition(cmd, im, VK_IMAGE_ASPECT_COLOR_BIT, t->levels, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
        vkCmdCopyBufferToImage(cmd, g.staging.buf, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, t->levels, c);
        transition(cmd, im, VK_IMAGE_ASPECT_COLOR_BIT, t->levels, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
    }
    vkprof_end(HOSTPROF_VK_TEX, pf_tex);
    g.uploads += nup;
    hostprof_count(HOSTCNT_TEX_UPLOAD, nup);
    if (oit) {   /* empty lists: count 0, capacity, overflow 0, row width; every head none */
        const uint32_t hdr[8] = {0, oit_packed ? 2 * g.oit_cap : g.oit_cap, 0, W, 0, (uint32_t)oit_packed, 0, 0};
        vkCmdUpdateBuffer(cmd, g.oit_heads, 0, OIT_HEADER_BYTES, hdr);
        vkCmdFillBuffer(cmd, g.oit_heads, OIT_HEADER_BYTES, (VkDeviceSize)W * H * 4, 0xFFFFFFFFu);
        mem_barrier(cmd);
    }
    ts_write(cmd, TS_UPLOADED);
    if (mv) {   /* frames with modifier volumes: record_mv */
        mv_frame mf = {rl, slot, w, h, scale, pad, W, H, oit, mv_op, mv_tr, vols, nvols, first_tr, dsets, mv_set, mv_vbase, nv_all, fms, eflags};
        if (!record_mv(cmd, &mf)) { vkEndCommandBuffer(cmd); return 0; }
        goto drawn;
    }
    transition(cmd, &slot->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1);
    vimg *depth = fms > 1 ? &g.ms_depth : &g.depth;
    transition(cmd, depth, VK_IMAGE_ASPECT_DEPTH_BIT, 1, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, 1);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = slot->im.view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (fms > 1) {   /* MSAA: draw the samples, average them into the slot at the end */
        transition(cmd, &g.ms_color, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1);
        ca.imageView = g.ms_color.view;
        ca.storeOp = oit ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        ca.resolveImageView = slot->im.view;
        ca.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    VkRenderingAttachmentInfo dpa = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    dpa.imageView = depth->view;
    dpa.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    dpa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    dpa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    dpa.clearValue.depthStencil.depth = 0.f;   /* 1/w = 0: infinitely far */
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent.width = W;
    ri.renderArea.extent.height = H;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    ri.pDepthAttachment = &dpa;
    vkCmdBeginRendering(cmd, &ri);
    VkViewport vp = {0, 0, (float)W, (float)H, 0.f, 1.f};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &g.vertices.buf, &zero);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 1, 1, &g.ubo_set, 0, NULL);
    static const VkCompareOp ops[8] = {VK_COMPARE_OP_NEVER,   VK_COMPARE_OP_LESS,      VK_COMPARE_OP_EQUAL,
                                       VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL,
                                       VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
    if (oit) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 2, 1, &oit_set, 0, NULL);
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet bound_set = VK_NULL_HANDLE;
    int last_op = -1, last_write = -1;
    /* native x -> target x: 2D x * scale + pad, 3D x * W / w (pvr_wide_pad) */
    const float xa3 = pad ? (float)W / (float)w : (float)scale;
    /* ordered translucency (tr_order): the draws before tr_first as they are,
     * then the runs; a run's draw state is its draw's */
    const uint32_t nitems = ntr_runs ? tr_first + ntr_runs : rl->ndraws;
    for (uint32_t it = 0; it < nitems; it++) {
        const int run = it >= tr_first && ntr_runs;
        const uint32_t i = run ? tr_runs[it - tr_first].draw : it;
        const pvr_draw *d = &rl->draws[i];
        const uint32_t vfirst = run ? tr_runs[it - tr_first].first : d->first;
        const uint32_t vcount = run ? tr_runs[it - tr_first].count : d->count;
        const pvr_draw_state *st = &d->st;
        const int list_oit = oit && st->list == 2;
        const int is2d = pad && st->screen2d;
        const float xa = is2d ? (float)scale : xa3, xb = is2d ? (float)pad : 0.f;
        VkRect2D sc = {{0, 0}, {W, H}};
        if (is2d) {   /* widescreen: 2D stays inside the 4:3 area */
            sc.offset.x = (int32_t)pad;
            sc.extent.width = w * scale;
        }
        push_draw pc;
        memset(&pc, 0, sizeof pc);
        pc.view[0] = is2d ? -(float)pad / (float)scale : 0.f;
        pc.view[1] = 0.f;
        pc.view[2] = is2d ? (float)W / (float)scale : (float)w;
        pc.view[3] = (float)h;
        if (st->clip_mode >= 2) {
            int x0 = (int)(st->clip[0] * xa + xb), y0 = (int)(st->clip[1] * scale);
            int x1 = (int)(st->clip[2] * xa + xb), y1 = (int)(st->clip[3] * scale);
            if (st->clip_mode == 2) {
                if (x1 > (int)W) x1 = (int)W;
                if (y1 > (int)H) y1 = (int)H;
                if (x0 >= x1 || y0 >= y1) continue;
                sc.offset.x = x0;
                sc.offset.y = y0;
                sc.extent.width = (uint32_t)(x1 - x0);
                sc.extent.height = (uint32_t)(y1 - y0);
            } else {
                pc.clip[0] = (float)x0; pc.clip[1] = (float)y0; pc.clip[2] = (float)x1; pc.clip[3] = (float)y1;
            }
        }
        /* run: as the lists do, always blended with the draw's factors, >=, no depth write */
        VkPipeline p = pipeline(list_oit ? 2 : run ? 1 : st->blend, st->src_factor, st->dst_factor, fms > 1 && st->list == PVR_LIST_PUNCH);
        if (!p) { vkCmdEndRendering(cmd); vkEndCommandBuffer(cmd); return 0; }
        if (p != bound) { vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); bound = p; }
        const int op = list_oit || run ? 6 : st->depth_mode & 7, zw = list_oit || run ? 0 : st->depth_write != 0;   /* autosort: >= */
        if (last_op != op) { vkCmdSetDepthCompareOp(cmd, ops[op]); last_op = op; }
        if (last_write != zw) {
            vkCmdSetDepthWriteEnable(cmd, zw ? VK_TRUE : VK_FALSE);
            last_write = zw;
        }
        pc.blend = (uint32_t)(st->src_factor & 7) << 3 | (uint32_t)(st->dst_factor & 7) |
                   ((g_frame_hw & PVR_HW_BLEND) ? 64u : 0u);   /* OIT resolve: the console's blend */
        if (dsets[i] != bound_set) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &dsets[i], 0, NULL);
            bound_set = dsets[i];
        }
        vkCmdSetScissor(cmd, 0, 1, &sc);
        int textured = st->textured && st->texture >= 0;
        pc.flags = (uint32_t)textured | (uint32_t)(st->offset != 0) << 1 | (uint32_t)(st->use_alpha != 0) << 2 |
                   (uint32_t)(st->ignore_tex_alpha != 0) << 3 | (uint32_t)(st->shading & 3) << 4 |
                   (uint32_t)(st->fog & 3) << 6 | (uint32_t)(st->list & 7) << 8 | (uint32_t)(st->bumpmap != 0) << 11 |
                   (uint32_t)(st->clip_mode == 3) << 12 | sharp_flag(st, textured) |
                   hw_flags(st, textured, sharp_flag(st, textured)) | eflags[2 * i];
        vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        vkCmdDraw(cmd, vcount, 1, vfirst, 0);
    }
    vkCmdEndRendering(cmd);
drawn:
    ts_write(cmd, TS_DRAWN);
    if (oit && fms > 1) {   /* MSAA: blend each sample's fragments onto that sample, average into the slot */
        mem_barrier(cmd);
        transition(cmd, &g.ms_color, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
        transition(cmd, &slot->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_GENERAL, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.resolve_ms_pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.resolve_ms_pl_layout, 0, 1, &resolve_set, 0, NULL);
        const uint32_t size[4] = {W, H, (uint32_t)fms, 0};
        vkCmdPushConstants(cmd, g.resolve_ms_pl_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof size, size);
        vkCmdDispatch(cmd, (W + 7) / 8, (H + 7) / 8, 1);
        mem_barrier(cmd);
        VkBufferCopy bc = {0, 0, OIT_HEADER_BYTES};
        vkCmdCopyBuffer(cmd, g.oit_heads, g.oit_hdr.buf, 1, &bc);
    } else if (oit) {   /* blend each pixel's list into the picture, then fetch the header */
        mem_barrier(cmd);
        transition(cmd, &slot->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_GENERAL, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.resolve_pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.resolve_pl_layout, 0, 1, &resolve_set, 0, NULL);
        const uint32_t size[2] = {W, H};
        vkCmdPushConstants(cmd, g.resolve_pl_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof size, size);
        vkCmdDispatch(cmd, (W + 7) / 8, (H + 7) / 8, 1);
        mem_barrier(cmd);
        VkBufferCopy bc = {0, 0, OIT_HEADER_BYTES};
        vkCmdCopyBuffer(cmd, g.oit_heads, g.oit_hdr.buf, 1, &bc);
    }
    ts_write(cmd, TS_RESOLVED);
    transition(cmd, &slot->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.down_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.down_pl_layout, 0, 1, &down_set, 0, NULL);
    push_down pd = {w, h, scale, pad};
    vkCmdPushConstants(cmd, g.down_pl_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pd, &pd);
    vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
    if (rtt >= 0 && rtt < PVR_RTT_MAX) {   /* a render to texture: its picture kept as capture rtt */
        int self = 0;   /* this render samples that capture: it cannot be made again under it */
        for (uint32_t i = 0; i < rl->ntex; i++) self |= rtt_use[i] == (uint8_t)(rtt + 1);
        if (self && (g_rttc[rtt].im.w != W || g_rttc[rtt].im.h != H)) {}
        else rtt_capture(cmd, slot, rtt, w, h, scale, pad, W, H);
    }
    if (high) {
        if (!buf_ensure(&g.readhigh, (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) {
            vkEndCommandBuffer(cmd);
            return 0;
        }
        transition(cmd, &slot->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
        VkBufferImageCopy c;
        memset(&c, 0, sizeof c);
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageExtent.width = W;
        c.imageExtent.height = H;
        c.imageExtent.depth = 1;
        vkCmdCopyImageToBuffer(cmd, slot->im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g.readhigh.buf, 1, &c);
    }
    ts_write(cmd, TS_END);
    RF[rf_cur].oit = oit;
    host_barrier(cmd);
    double t_rec = now_ms();
    if (defer) {
        /* submitted: the emulation goes on while the GPU draws;
         * pvr_vk_finish waits for it and does the rest (below) */
        if (vkEndCommandBuffer(g.cmd) != VK_SUCCESS) { fprintf(stderr, "[vk] render submission failed\n"); return 0; }
        VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        sub.commandBufferCount = 1;
        sub.pCommandBuffers = &g.cmd;
        vkResetFences(g.dev, 1, &g.fence);
        if (queue_submit(g.queue, &sub, g.fence) != VK_SUCCESS) { fprintf(stderr, "[vk] render submission failed\n"); return 0; }
        uploads_submitted(ups, nup, smooth);
        rframe *f = &RF[rf_cur];
        f->active = 1;
        f->rl = rl;
        f->si = si;
        f->scale = scale;
        f->rgba = rgba;
        f->high = high;
        f->oit = oit;
        f->mv = mv;
        f->mv_tr = mv_tr;
        f->rtt = rtt;
        f->w = w; f->h = h; f->W = W; f->H = H;
        f->t_start = t_start;
        f->t_rec = t_rec;
        slot->valid = 1;   /* presentation copies from it after this submission (same queue, in order) */
        return 2;
    }
    int64_t tq = hostprof_ticks();
    if (!submit_wait()) { fprintf(stderr, "[vk] render submission failed\n"); return 0; }
    uploads_submitted(ups, nup, smooth);
    hostprof_add(HOSTPROF_GPU, hostprof_ticks() - tq);
    fence_note(now_ms() - t_rec, rf_gpu_ms(rf_cur), 0, 0);
    return render_after(rl, si, scale, rgba, high, oit, mv, mv_tr, w, h, W, H, t_start, t_rec, rtt);
}

/* an overflow that makes the frame be drawn again (synchronously): logged,
 * as the allocation itself is only when it takes 2 ms or more (at most 20
 * lines; the profile line counts them all) */
static void regrow_note(const char *what, uint32_t used, uint32_t cap, uint32_t W, uint32_t H) {
    static int n;
    if (++n > 20) return;
    fprintf(stderr, "[vk] %s overflowed at %ux%u: %u entries, capacity now %u (%s): the frame is drawn again (synchronous)%s\n",
            what, W, H, used, cap, used <= cap ? "recorded before the last growth" : "grows", n == 20 ? "; no more of these lines" : "");
}
/* the capacity to draw an overflowed frame again with.  A frame recorded
 * before the last growth (in flight then) overflows the old capacity: when
 * the current one holds what it wrote, it is only drawn again (the 25 % rule
 * grew 643 -> 649 MiB for such a frame).  Else half as much again as it
 * wrote (was a quarter), so a scene whose peak keeps rising regrows (and
 * draws again) less often. */
/* the size a growth goes to: half as much again as the frame used, and at
 * least twice the current size up to a quarter of the GPU's memory.  Each
 * growth costs the emulation thread its allocation (7.7 / 10.6 ms for 1.5 /
 * 2 GiB on the owner's RTX 3070); half again at a time grew 1,332 -> 1,546 ->
 * 2,031 MiB within 16 vblanks of a fast-forwarded cutscene (Yuki no Hi 0.5.7),
 * where doubling is one growth.  Bounded like the pre-size (oit_presize_max),
 * by the GPU's memory and the lists' 2 GiB, not by a CPU-side estimate. */
static uint64_t oit_grow_step(uint32_t used, uint32_t cap) {
    uint64_t want = (uint64_t)used + used / 2 + 4096;
    const uint64_t vram = vram_bytes();
    uint64_t top = vram ? vram / 4 / OIT_FRAG_BYTES : (1u << 26);
    if (top > (1u << 26)) top = 1u << 26;
    uint64_t twice = (uint64_t)cap * 2;
    if (twice > top) twice = top;
    if (want < twice) want = twice;
    return want;
}
static uint64_t regrow_size(uint32_t used, uint32_t cap, int frags) {
    if (used <= cap) return cap;
    return frags ? oit_grow_step(used, cap) : (uint64_t)used + used / 2 + 4096;
}

/* an overflowed render drawn again, synchronously (redo_target: where) */
static int render_redo(const pvr_rlist *rl, int si, unsigned scale, uint32_t *rgba, uint32_t *high, int rtt) {
    const int si0 = si;
    redo_target(&si, &rtt);
    g_redo_n++;
    if (si != si0) g_redo_scratch++;
    return render_into(rl, si, scale, rgba, high, 0, rtt);
}

/* the part of a render after the GPU finished: overflow regrow (draws the
 * frame again, synchronously), slot bookkeeping, the readbacks */
static int render_after(const pvr_rlist *rl, int si, unsigned scale, uint32_t *rgba, uint32_t *high, int oit, int mv,
                        int mv_tr, uint32_t w, uint32_t h, uint32_t W, uint32_t H, double t_start, double t_rec, int rtt) {
    slot_t *slot = &g.slots[si];
    double t_gpu = now_ms();
    if (oit) {
        buf_invalidate(&g.oit_hdr);
        const uint32_t *hd = (const uint32_t *)g.oit_hdr.map;
        uint32_t used = oit_units(hd), overflow = hd[2];
        static int depth;
        if (!overflow && g_test_overflow && !depth) {   /* test hook: as if it had overflowed (pvr_vk_test_oit_overflow) */
            g_test_overflow--;
            overflow = 1;
        }
        if (overflow) {   /* some list did not fit: grow and draw the same frame again */
            g.oit_retries++;
            regrow_note("per-pixel lists", used, g.oit_cap, W, H);
            if (depth < 2 && oit_ensure(W, H, regrow_size(used, g.oit_cap, 1))) {
                depth++;
                int r = render_redo(rl, si, scale, rgba, high, rtt);
                depth--;
                return r;
            }
            {   /* the first, then one line every 5 s with how many frames it was (one a frame
                 * while the buffer cannot grow was 200,000 lines an hour) */
                static double last_ms;
                static unsigned skipped;
                double t = now_ms();
                if (last_ms == 0.0 || t - last_ms >= 5000.0) {
                    if (skipped)
                        fprintf(stderr, "[vk] per-pixel lists overflow (%u fragments): some translucency dropped "
                                        "(%u more frames since the last line)\n", used, skipped);
                    else
                        fprintf(stderr, "[vk] per-pixel lists overflow (%u fragments): some translucency dropped\n", used);
                    last_ms = t;
                    skipped = 0;
                } else {
                    skipped++;
                }
            }
        }
        if (used > g.oit_cap - g.oit_cap / 4) {   /* near full: the next frame grows first (oit_grow_step) */
            const uint64_t want = oit_grow_step(used, g.oit_cap);
            g.oit_ahead = want > (1u << 26) ? (1u << 26) : (uint32_t)want;
        }
        g.oit_frames++;
        g.oit_frags_total += hd[0];
        g_last_frags = hd[0];
        g_last_list = hd[4];
        if (hd[4] > g.oit_max_list) g.oit_max_list = hd[4];
    }
    if (mv_tr) {
        buf_invalidate(&g.mv_hdr);
        const uint32_t *hd = (const uint32_t *)g.mv_hdr.map;
        uint32_t used = hd[0], overflow = hd[2];
        if (overflow) {   /* a translucent volume list did not fit: grow and draw again */
            static int depth;
            g.mv_retries++;
            regrow_note("translucent volume lists", used, g.mv_cap, W, H);
            if (depth < 2 && mv_ensure(W, H, regrow_size(used, g.mv_cap, 0))) {
                depth++;
                int r = render_redo(rl, si, scale, rgba, high, rtt);
                depth--;
                return r;
            }
            fprintf(stderr, "[vk] translucent modifier volume lists overflow (%u entries): some dropped\n", used);
        }
    }
    if (mv) g.mv_frames++;
    slot->valid = 1;
    tex_trim();
    if (rgba) {
        buf_invalidate(&g.readback);
        memcpy(rgba, g.readback.map, (size_t)w * h * 4);
    }
    if (high) {
        buf_invalidate(&g.readhigh);
        memcpy(high, g.readhigh.map, (size_t)W * H * 4);
    }
    if (g.profile) {
        double t_end = now_ms();
        g.prof[0] += t_rec - t_start;
        g.prof[1] += t_gpu - t_rec;
        if (t_gpu - t_rec > g.prof_max) g.prof_max = t_gpu - t_rec;
        g.prof[2] += t_end - t_gpu;
        if (++g.prof_n == 300) {
            fprintf(stderr, "[vk] per render: prepare+record %.3f ms, submit+wait %.3f ms (max %.2f), readback %.3f ms (%u uploads total)\n",
                    g.prof[0] / 300, g.prof[1] / 300, g.prof_max, g.prof[2] / 300, (unsigned)g.uploads);
            if (g.oit_frames)
                fprintf(stderr, "[vk] per-pixel translucency: %llu frames, %.0f fragments/frame, longest list %u, %llu regrows (%u fragments allocated)\n",
                        (unsigned long long)g.oit_frames, (double)g.oit_frags_total / (double)g.oit_frames, g.oit_max_list,
                        (unsigned long long)g.oit_retries, g.oit_cap);
            if (g.prof_gpu_n)
                fprintf(stderr, "[vk] GPU per render (%u timed): uploads+clears %.3f, draws %.3f, list resolve %.3f, reduction+readback %.3f ms\n",
                        g.prof_gpu_n, g.prof_gpu[0] / g.prof_gpu_n, g.prof_gpu[1] / g.prof_gpu_n, g.prof_gpu[2] / g.prof_gpu_n,
                        g.prof_gpu[3] / g.prof_gpu_n);
            memset(g.prof_gpu, 0, sizeof g.prof_gpu);
            g.prof_gpu_n = 0;
            if (g.tr_order_frames)
                fprintf(stderr, "[vk] translucency drawn in per-pixel order without lists (all flat): %llu frames\n",
                        (unsigned long long)g.tr_order_frames);
            g.prof_max = 0;
            g.prof[0] = g.prof[1] = g.prof[2] = 0;
            g.prof_n = 0;
        }
    }
    return 1;
}

/* a synchronous render with renders still in flight: callers complete those
 * first (pvr_render.c, so their pictures reach VRAM in order); this only
 * keeps the frames consistent if one did not */
static void rf_drain(void) {
    if (!rf_n) return;
    static int warned;
    if (!warned++) fprintf(stderr, "[vk] a synchronous render with %d render(s) in flight: completed first\n", rf_n);
    while (rf_n) pvr_vk_finish();
}
static int vk_render(pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba) {
    (void)b;
    rf_drain();
    rf_load(rf_next());
    return render_into(rl, g.cur_slot, frame_scale(rl), rgba, NULL, 0, g_cur_rtt);
}
static int vk_render_high(pvr_backend *b, const pvr_rlist *rl, unsigned scale, uint32_t *rgba, uint32_t *high) {
    (void)b;
    rf_drain();
    rf_load(rf_next());
    return render_into(rl, g.cur_slot, scale, rgba, scale > 1 ? high : NULL, 0, g_cur_rtt);
}
/* deferred: 2 = submitted (rgba is filled by pvr_vk_finish), 0 = failed.
 * The caller keeps fewer than PVR_VK_INFLIGHT_MAX in flight. */
static int vk_render_async(pvr_backend *b, const pvr_rlist *rl, uint32_t *rgba) {
    (void)b;
    if (rf_n >= RF_MAX) return 0;
    int k = rf_next();
    rf_load(k);
    int r = render_into(rl, g.cur_slot, frame_scale(rl), rgba, NULL, 1, g_cur_rtt);
    if (r == 2) {
        RF[k].seq = ++g_sub_seq;
        rf_n++;
    }
    return r;
}
int pvr_vk_pending(void) { return rf_n; }
int pvr_vk_unfinished(void) {
    int n = 0;
    for (int i = rf_n - 1; i >= 0; i--) {   /* newest first: the queue finishes them in order */
        const rframe *f = &RF[(rf_head + i) % RF_MAX];
        if (!f->active || !f->fence) continue;
        if (vkGetFenceStatus(g.dev, f->fence) == VK_SUCCESS) break;   /* this one and the older ones are done */
        n++;
    }
    return n;
}
/* completes the oldest render in flight: waits for its fence, then the
 * readbacks (render_after) */
int pvr_vk_finish(void) {
    if (!rf_n) return 1;
    int k = rf_head;
    rframe *f = &RF[k];
    rf_head = (rf_head + 1) % RF_MAX;
    rf_n--;
    f->active = 0;
    f->stage_lo = f->stage_hi = 0;
    int64_t tq = hostprof_ticks();
    double t0 = now_ms();
    int ok = vkWaitForFences(g.dev, 1, &f->fence, VK_TRUE, 5000000000ull) == VK_SUCCESS;
    double t1 = now_ms();
    hostprof_add(HOSTPROF_GPU, hostprof_ticks() - tq);
    rf_load(k);
    fence_note(t1 - t0, ok ? rf_gpu_ms(k) : -1, rf_n, t0 - f->t_rec);
    if (!ok) {
        fprintf(stderr, "[vk] render submission failed\n");
        g.slots[f->si].valid = 0;
        return 0;
    }
    if (f->seq > g_done_seq) g_done_seq = f->seq;
    if (g_nret) retire_poll();   /* retired buffers this render was the last to use: to the worker */
    return render_after(f->rl, f->si, f->scale, f->rgba, f->high, f->oit, f->mv, f->mv_tr, f->w, f->h, f->W, f->H, f->t_start,
                        f->t_rec, f->rtt);
}
static int vk_finish(pvr_backend *b) { (void)b; return pvr_vk_finish(); }

/* ------------------------------------------------------------------------
 * GPU warm-up after a pause (pvr.h pvr_vk_warm_up).
 * While the Settings screen is open only the menu is drawn, and the GPU
 * drops to its idle clocks (an RTX 3070: P8, 210 MHz core, 405 MHz memory,
 * against 1.9 GHz / 7 GHz).  The owner's v0.7.23 session: every pause of 15 s
 * or more was followed, 3-10 vblanks after the resume, by renders of 25-56 ms
 * each (normally about 1 ms), the emulation thread waiting in
 * vkWaitForFences (pvr_vk_finish) while the clocks came back up: a hitch and
 * an audio underrun after every Settings visit.  So before guest time
 * resumes, the GPU gets real work, still inside the pause: batches of
 * linear-filtered blits between two private 2048 x 2048 images (texture,
 * memory and raster work, nothing of the game's), each waited for and timed.
 * It stops when two batches in a row ran within WU_MARGIN of the fastest
 * batch ever seen (`ref`), or at the budget.  Until one warm-up has run its
 * whole budget (calibration) `ref` is not trusted and the budget is used.
 * Host-only: no guest state, no slot, no render list is touched. */
#define WU_DIM 2048u
#define WU_BLITS 12          /* per batch: about 1 ms at full clocks on an RTX 3070 */
#define WU_MARGIN 1.35
static struct {
    VkCommandBuffer cmd;
    VkFence fence;
    vimg a, b;
    double ref;              /* the fastest batch so far (ms), 0 = none */
    int calibrated;
} WU;
static double wu_batch(void) {
    VkCommandBuffer cmd = WU.cmd;
    if (!begin(cmd)) return -1;
    raw_transition(cmd, WU.a.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    raw_transition(cmd, WU.b.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkClearColorValue c;
    memset(&c, 0, sizeof c);
    c.float32[0] = 0.25f;
    c.float32[1] = 0.5f;
    c.float32[2] = 0.75f;
    c.float32[3] = 1.f;
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, WU.a.img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &range);
    for (int i = 0; i < WU_BLITS; i++) {
        mem_barrier(cmd);
        VkImageBlit bl;
        memset(&bl, 0, sizeof bl);
        bl.srcSubresource.aspectMask = bl.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bl.srcSubresource.layerCount = bl.dstSubresource.layerCount = 1;
        bl.srcOffsets[1].x = bl.srcOffsets[1].y = (int32_t)WU_DIM;
        bl.srcOffsets[1].z = bl.dstOffsets[1].z = 1;
        bl.dstOffsets[1].x = bl.dstOffsets[1].y = (int32_t)WU_DIM - 1 - (i & 7);   /* scaled: filtered */
        const vimg *s = (i & 1) ? &WU.b : &WU.a, *d = (i & 1) ? &WU.a : &WU.b;
        vkCmdBlitImage(cmd, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
    }
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return -1;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkResetFences(g.dev, 1, &WU.fence);
    double t0 = now_ms();
    if (queue_submit(g.queue, &si, WU.fence) != VK_SUCCESS) return -1;
    if (vkWaitForFences(g.dev, 1, &WU.fence, VK_TRUE, 2000000000ull) != VK_SUCCESS) return -1;
    return now_ms() - t0;
}
int pvr_vk_warm_up(double budget_ms, void (*tick)(void), char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (!g.ready || budget_ms <= 0) return 0;
    /* deferred renders in flight (RF) are left alone: pvr_display.c
     * completes them (pvr_render_sync); the batches queue behind them on the
     * same queue and have their own fence */
    if (!WU.cmd) {
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = g.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkAllocateCommandBuffers(g.dev, &ai, &WU.cmd) != VK_SUCCESS) { WU.cmd = VK_NULL_HANDLE; return 0; }
        if (vkCreateFence(g.dev, &fi, NULL, &WU.fence) != VK_SUCCESS) { WU.fence = VK_NULL_HANDLE; return 0; }
    }
    if (!WU.fence) return 0;
    double t0 = now_ms();
    const VkImageUsageFlags use = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!img_make(&WU.a, WU_DIM, WU_DIM, 1, COLOR_FMT, use, VK_IMAGE_ASPECT_COLOR_BIT) ||
        !img_make(&WU.b, WU_DIM, WU_DIM, 1, COLOR_FMT, use, VK_IMAGE_ASPECT_COLOR_BIT)) {
        img_free(&WU.a);
        img_free(&WU.b);
        if (out) snprintf(out, cap, "no GPU memory for the warm-up images: skipped");
        return 0;
    }
    double first = -1, last = -1, best = 0, el = 0, t_tick = t0, worst = 0, worst_at = 0;
    int n = 0, warm = 0, failed = 0;
    for (;;) {
        double tb = now_ms() - t0, t = wu_batch();
        if (t < 0) { failed = 1; break; }
        if (first < 0) first = t;
        if (!best || t < best) best = t;
        if (t > worst) { worst = t; worst_at = tb; }
        double lim = WU.ref * WU_MARGIN;
        int ok = WU.calibrated && WU.ref > 0 && t <= lim && last >= 0 && last <= lim;
        last = t;
        n++;
        el = now_ms() - t0;
        if (ok) { warm = 1; break; }
        if (el >= budget_ms) break;
        if (tick && now_ms() - t_tick >= 50.0) { tick(); t_tick = now_ms(); }
    }
    img_free(&WU.a);   /* the fence was waited for: the GPU is done with them */
    img_free(&WU.b);
    const char *how = failed ? "a batch failed"
                      : warm ? "back at full speed"
                      : WU.calibrated ? "the budget ran out" : "calibration (the whole budget)";
    if (!failed && !warm && !WU.calibrated) WU.calibrated = 1;
    if (!failed && best > 0 && (!WU.ref || best < WU.ref)) WU.ref = best;
    if (out)
        snprintf(out, cap, "%d batch(es) in %.0f ms, %s: first %.2f ms, slowest %.2f ms at %.0f ms, last %.2f ms (fastest so far %.2f ms)",
                 n, el, how, first, worst, worst_at, last, WU.ref);
    return n;
}

static pvr_backend g_vk = {"vulkan", NULL, vk_render, vk_render_high, vk_render_async, vk_finish};

pvr_backend *pvr_vk_backend(void) { return available() ? &g_vk : NULL; }
const char *pvr_vk_device_name(void) { return g.name; }
void pvr_vk_set_scale(unsigned scale) { g.scale = scale > 8 ? 8 : scale; }   /* 0 = auto */
unsigned pvr_vk_scale(void) {
    if (g.scale) return g.scale;
    if (g.last_scale) return g.last_scale;
    return g.out_w && g.out_h ? auto_scale(g.out_w, g.out_h) : 2;
}
unsigned pvr_vk_scale_setting(void) { return g.scale; }
void pvr_vk_set_output(uint32_t w, uint32_t h) {
    if (!w || !h) return;   /* minimised: keep the last size */
    if (w != g.out_w || h != g.out_h) {
        g.out_w = w;
        g.out_h = h;
        if (!g.scale && g.ready)
            fprintf(stderr, "[vk] output %ux%u: auto internal resolution %ux\n", w, h,
                    auto_scale(w, h));
    }
}
void pvr_vk_set_aa(int aa) {
    g.aa = aa >= 0 && aa < AA_COUNT ? aa : AA_OFF;
    if (g.aa != AA_OFF && g.ready && dm_aa_samples(g.aa) > 1 && dm_clamp_samples(dm_aa_samples(g.aa), g.ms_counts) <= 1)
        fprintf(stderr, "[vk] %s: MSAA is not supported on this device: off\n", dm_aa_names[g.aa]);
    if (g.aa == AA_OFF) snprintf(g.aa_status, sizeof g.aa_status, "off");
}
const char *pvr_vk_aa_status(void) { return g.aa_status[0] ? g.aa_status : "off"; }
void pvr_vk_slot_dither(int si, int mode) { if (si >= 0 && si < PVR_VK_SLOTS) g.slots[si].dither = mode; }
void pvr_vk_select_slot(int slot) { g.cur_slot = slot >= 0 && slot < PVR_VK_SLOTS ? slot : PVR_VK_SCRATCH; }
float pvr_vk_slot_wide(int si) {
    if (si < 0 || si >= PVR_VK_SLOTS || !g.slots[si].im.img || !g.slots[si].w) return 1.f;
    const slot_t *s = &g.slots[si];
    return (float)s->im.w / (float)(s->w * s->scale);
}

/* the size of a slot's picture (bug-report screenshots pick a readback size) */
int pvr_vk_slot_size(int si, uint32_t *pw, uint32_t *ph) {
    if (!g.ready || si < 0 || si >= PVR_VK_SLOTS || !g.slots[si].valid) return 0;
    *pw = g.slots[si].im.w;
    *ph = g.slots[si].im.h;
    return 1;
}

int pvr_vk_read_slot(int si, uint32_t **rgba, uint32_t *pw, uint32_t *ph) {
    if (rf_n) return 0;   /* callers complete the deferred renders first (pvr_render_sync) */
    if (!g.ready || si < 0 || si >= PVR_VK_SLOTS || !g.slots[si].valid) return 0;
    slot_t *s = &g.slots[si];
    uint32_t W = s->im.w, H = s->im.h;
    if (!buf_ensure(&g.readhigh, (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) return 0;
    if (!begin(g.cmd)) return 0;
    transition(g.cmd, &s->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = W;
    c.imageExtent.height = H;
    c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(g.cmd, s->im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g.readhigh.buf, 1, &c);
    host_barrier(g.cmd);
    if (!submit_wait()) return 0;
    uint32_t *out = (uint32_t *)realloc(*rgba, (size_t)W * H * 4);
    if (!out) return 0;
    buf_invalidate(&g.readhigh);
    memcpy(out, g.readhigh.map, (size_t)W * H * 4);
    *rgba = out;
    *pw = W;
    *ph = H;
    return 1;
}

/* a descriptor pool with one set for the area filter */
static int pd_set(VkDescriptorPool *pool, VkDescriptorSet *set) {
    VkDescriptorPoolSize sz[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
    VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1;
    dp.poolSizeCount = 2;
    dp.pPoolSizes = sz;
    if (vkCreateDescriptorPool(g.dev, &dp, NULL, pool) != VK_SUCCESS) return 0;
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = *pool;
    da.descriptorSetCount = 1;
    da.pSetLayouts = &g.pd_dlayout;
    return vkAllocateDescriptorSets(g.dev, &da, set) == VK_SUCCESS;
}

/* ---- presentation gamma (pvr_present_gamma.comp; hostopt.h hostopt_gamma_lut) ----
 * The display calibration: applied in place to the picture at its output
 * size, after the area filter or the enlarging blit, before the copy into
 * the swapchain; never to a slot, VRAM or anything the guest or a bug report
 * reads.  The curve is a 256-entry table from hostopt_gamma_lut, so the GPU
 * gives exactly the CPU's values (test_gpu --present).  At gamma 1.00 the
 * pass is not recorded at all.  One gamma_ctx per user (the presenter
 * thread, the emulation thread's readbacks): each waits for its GPU work
 * before it records again, so its set and table are never rewritten in use. */
typedef struct { VkDescriptorPool pool; VkDescriptorSet set; vbuf lut; int built, failed; } gamma_ctx;

static int gamma_ctx_ready(gamma_ctx *c, int gx100) {
    if (!g.pg_pipe || c->failed) return 0;
    if (!c->pool) {
        VkDescriptorPoolSize sz[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = 1;
        dp.poolSizeCount = 2;
        dp.pPoolSizes = sz;
        VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorSetCount = 1;
        da.pSetLayouts = &g.pg_dlayout;
        if (vkCreateDescriptorPool(g.dev, &dp, NULL, &c->pool) != VK_SUCCESS) c->pool = VK_NULL_HANDLE;
        da.descriptorPool = c->pool;
        if (!c->pool || vkAllocateDescriptorSets(g.dev, &da, &c->set) != VK_SUCCESS ||
            !buf_make(&c->lut, 256 * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0)) {
            fprintf(stderr, "[vk] presentation gamma: no descriptor set or table: the gamma option does not apply\n");
            c->failed = 1;
            return 0;
        }
        c->built = -1;
    }
    if (c->built != gx100) {   /* host-coherent: the next submission sees it */
        uint8_t t[256];
        hostopt_gamma_lut(gx100, t);
        uint32_t *m = (uint32_t *)c->lut.map;
        for (int i = 0; i < 256; i++) m[i] = t[i];
        c->built = gx100;
    }
    return 1;
}

/* record the curve on an output-size image (STORAGE usage) that is in the
 * GENERAL layout; it is left there */
static void gamma_record(VkCommandBuffer cmd, gamma_ctx *c, VkImageView view, uint32_t w, uint32_t h) {
    VkDescriptorImageInfo ii = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bi = {c->lut.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr[2];
    memset(wr, 0, sizeof wr);
    wr[0].sType = wr[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wr[0].dstSet = wr[1].dstSet = c->set;
    wr[0].descriptorCount = wr[1].descriptorCount = 1;
    wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    wr[0].pImageInfo = &ii;
    wr[1].dstBinding = 1;
    wr[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    wr[1].pBufferInfo = &bi;
    vkUpdateDescriptorSets(g.dev, 2, wr, 0, NULL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pg_pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pg_playout, 0, 1, &c->set, 0, NULL);
    const uint32_t pc[2] = {w, h};
    vkCmdPushConstants(cmd, g.pg_playout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
}

/* test_gpu --present: the shader on a 256 x 3 picture holding every value in
 * every channel, at gamma_x100 (100 too: the pass forced, to show it is the
 * identity), read back and compared with hostopt_gamma_lut.  Returns the
 * number of wrong channel values, -1 if it could not run. */
int pvr_vk_gamma_selftest(int gamma_x100) {
    static gamma_ctx c;
    static vimg im;
    static vbuf sb;
    if (rf_n || !g.ready || !gamma_ctx_ready(&c, gamma_x100)) return -1;
    const uint32_t W = 256, H = 3;
    if (!im.img && !img_make(&im, W, H, 1, COLOR_FMT,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT))
        return -1;
    if (!sb.buf && !buf_make(&sb, (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0))
        return -1;   /* coherent (written and read by the host; 3 KB) */
    uint32_t src[256 * 3];
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {   /* RGBA8, R low; each row puts the ramp in another channel order */
            uint32_t r = x, gg = (x * 7 + y * 85) & 255, b = 255 - x, a = (x * 3) & 255;
            src[y * W + x] = y == 0 ? r | gg << 8 | b << 16 | a << 24 : y == 1 ? gg | b << 8 | r << 16 | a << 24 : b | r << 8 | gg << 16 | a << 24;
        }
    memcpy(sb.map, src, sizeof src);
    if (!begin(g.cmd)) return -1;
    transition(g.cmd, &im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
    VkBufferImageCopy cp;
    memset(&cp, 0, sizeof cp);
    cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    cp.imageSubresource.layerCount = 1;
    cp.imageExtent.width = W;
    cp.imageExtent.height = H;
    cp.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(g.cmd, sb.buf, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    transition(g.cmd, &im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_GENERAL, 0);
    gamma_record(g.cmd, &c, im.view, W, H);
    transition(g.cmd, &im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
    vkCmdCopyImageToBuffer(g.cmd, im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sb.buf, 1, &cp);
    host_barrier(g.cmd);
    if (!submit_wait()) return -1;
    buf_invalidate(&sb);
    const uint32_t *o = (const uint32_t *)sb.map;
    uint8_t lut[256];
    hostopt_gamma_lut(gamma_x100, lut);
    int bad = 0;
    for (uint32_t i = 0; i < W * H; i++)
        for (int k = 0; k < 32; k += 8) {
            uint32_t in = src[i] >> k & 255, want = k == 24 ? in : lut[in];
            if ((o[i] >> k & 255) != want) bad++;
        }
    return bad;
}

/* test_gpu --present: the dither option's shader on a 256 x 16 picture (every
 * value in every channel, rows shifted) at pack mode `mode`, `scale` and
 * `pad`, read back and compared with pvr_render.c pvr_present_dither.
 * Returns the number of wrong pixels, -1 if it could not run. */
int pvr_vk_dither_selftest(int mode, unsigned scale, uint32_t pad) {
    static vimg im;
    static vbuf sb;
    static VkDescriptorPool pool;
    static VkDescriptorSet set;
    if (rf_n || !g.ready || !g.pt_pipe || mode < 0 || mode > 3 || !scale) return -1;
    const uint32_t W = 256, H = 16;
    if (!im.img && !img_make(&im, W, H, 1, COLOR_FMT,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT))
        return -1;
    if (!sb.buf && !buf_make(&sb, (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0))
        return -1;
    if (!set) {
        VkDescriptorPoolSize sz = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
        VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = 1;
        dp.poolSizeCount = 1;
        dp.pPoolSizes = &sz;
        VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorSetCount = 1;
        da.pSetLayouts = &g.pt_dlayout;
        if (!pool && vkCreateDescriptorPool(g.dev, &dp, NULL, &pool) != VK_SUCCESS) return -1;
        da.descriptorPool = pool;
        if (vkAllocateDescriptorSets(g.dev, &da, &set) != VK_SUCCESS) { set = VK_NULL_HANDLE; return -1; }
        VkDescriptorImageInfo ii = {VK_NULL_HANDLE, im.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        wr.pImageInfo = &ii;
        vkUpdateDescriptorSets(g.dev, 1, &wr, 0, NULL);
    }
    static uint32_t src[256 * 16], want[256 * 16];
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {   /* RGBA8, R low */
            uint32_t r = (x + y * 17) & 255, gg = (x * 3 + y) & 255, b = (255 - x + y * 5) & 255, a = x ^ y;
            src[y * W + x] = r | gg << 8 | b << 16 | a << 24;
            want[y * W + x] = a << 24 | r << 16 | gg << 8 | b;   /* 0xAARRGGBB for the CPU */
        }
    pvr_present_dither(want, W, H, scale, pad, mode);
    memcpy(sb.map, src, sizeof src);
    if (!begin(g.cmd)) return -1;
    transition(g.cmd, &im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
    VkBufferImageCopy cp;
    memset(&cp, 0, sizeof cp);
    cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    cp.imageSubresource.layerCount = 1;
    cp.imageExtent.width = W;
    cp.imageExtent.height = H;
    cp.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(g.cmd, sb.buf, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    transition(g.cmd, &im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_GENERAL, 0);
    vkCmdBindPipeline(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pt_pipe);
    vkCmdBindDescriptorSets(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pt_playout, 0, 1, &set, 0, NULL);
    const uint32_t pc[5] = {W, H, scale, pad, (uint32_t)mode};
    vkCmdPushConstants(g.cmd, g.pt_playout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatch(g.cmd, (W + 7) / 8, (H + 7) / 8, 1);
    transition(g.cmd, &im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
    vkCmdCopyImageToBuffer(g.cmd, im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sb.buf, 1, &cp);
    host_barrier(g.cmd);
    if (!submit_wait()) return -1;
    buf_invalidate(&sb);
    const uint32_t *o = (const uint32_t *)sb.map;
    int bad = 0;
    for (uint32_t i = 0; i < W * H; i++) {
        uint32_t c = o[i], argb = (c & 0xFF00FF00u) | (c & 255) << 16 | ((c >> 16) & 255);
        if (argb != want[i]) bad++;
    }
    return bad;
}

/* the slot's picture as the presenter shows it at dw x dh: the area filter
 * when shrinking (dumps and tests of what a large output looks like); with
 * gamma_x100 other than 100 the display gamma after it, as the presenter
 * applies it (pvr_vk_read_slot_presented) */
static int read_scaled(int si, uint32_t **rgba, uint32_t dw, uint32_t dh, int gamma_x100) {
    static gamma_ctx gc;
    if (rf_n || !g.ready || !g.pd_pipe || si < 0 || si >= PVR_VK_SLOTS || !g.slots[si].valid || !dw || !dh) return 0;
    int gam = gamma_x100 != GAMMA_DEFAULT && gamma_ctx_ready(&gc, gamma_x100);
    slot_t *s = &g.slots[si];
    if (s->im.w < dw || s->im.h < dh) return 0;   /* enlarging: not what the filter is for */
    static VkDescriptorPool pool;
    static VkDescriptorSet set;
    static vimg out;
    if (!pool && !pd_set(&pool, &set)) return 0;
    if (!out.img || out.w != dw || out.h != dh) {
        img_free(&out);
        if (!img_make(&out, dw, dh, 1, COLOR_FMT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT))
            return 0;
    }
    if (!buf_ensure(&g.readhigh, (VkDeviceSize)dw * dh * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) return 0;
    VkDescriptorImageInfo si_ = {g.point, s->im.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo di = {VK_NULL_HANDLE, out.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr[2];
    memset(wr, 0, sizeof wr);
    wr[0].sType = wr[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wr[0].dstSet = wr[1].dstSet = set;
    wr[0].descriptorCount = wr[1].descriptorCount = 1;
    wr[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr[0].pImageInfo = &si_;
    wr[1].dstBinding = 1;
    wr[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    wr[1].pImageInfo = &di;
    vkUpdateDescriptorSets(g.dev, 2, wr, 0, NULL);
    if (!begin(g.cmd)) return 0;
    transition(g.cmd, &s->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
    transition(g.cmd, &out, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_GENERAL, 1);
    vkCmdBindPipeline(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pd_pipe);
    vkCmdBindDescriptorSets(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pd_playout, 0, 1, &set, 0, NULL);
    const uint32_t pc[4] = {s->im.w, s->im.h, dw, dh};
    vkCmdPushConstants(g.cmd, g.pd_playout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatch(g.cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
    if (gam) {
        transition(g.cmd, &out, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_GENERAL, 0);   /* the filter's writes first */
        gamma_record(g.cmd, &gc, out.view, dw, dh);
    }
    transition(g.cmd, &out, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = dw;
    c.imageExtent.height = dh;
    c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(g.cmd, out.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g.readhigh.buf, 1, &c);
    host_barrier(g.cmd);
    if (!submit_wait()) return 0;
    uint32_t *o = (uint32_t *)realloc(*rgba, (size_t)dw * dh * 4);
    if (!o) return 0;
    buf_invalidate(&g.readhigh);
    memcpy(o, g.readhigh.map, (size_t)dw * dh * 4);
    *rgba = o;
    return 1;
}
/* raw: what bug-report screenshots use (the game's picture, no calibration) */
int pvr_vk_read_slot_scaled(int si, uint32_t **rgba, uint32_t dw, uint32_t dh) {
    return read_scaled(si, rgba, dw, dh, GAMMA_DEFAULT);
}
/* as presented: with the display gamma (gamma_x100 < 0: the one in effect,
 * g_present_gamma); frame dumps' _out.bmp and test_gpu --present */
int pvr_vk_read_slot_presented(int si, uint32_t **rgba, uint32_t dw, uint32_t dh, int gamma_x100) {
    return read_scaled(si, rgba, dw, dh, gamma_x100 < 0 ? g_present_gamma : gamma_x100);
}


/* ------------------------------------------------------------------------
 * Presentation
 *
 * vkQueuePresentKHR and image acquisition may block for a display refresh
 * or longer (measured: ~28 ms per present with a locked session, even in
 * mailbox mode), so they run on a presenter thread with its own queue.  At
 * vblank the emulation thread only copies the picture to show (a slot, or
 * the uploaded native scan-out) into a free "present frame" on its own
 * queue, signals a semaphore and hands the frame over; it never waits.  If
 * no frame is free (the presenter is behind) the vblank is simply not shown.
 * The presenter shows the newest handed-over frame letterboxed into the
 * swapchain and frees it when the copy has completed.  A picture larger than
 * the rectangle it is shown in (internal resolution above the output, SSAA)
 * is reduced with an area filter (pvr_present_down.comp) into an image of
 * that size, then copied 1:1; a smaller one is blitted with the linear
 * filter.  ILLBLEED_PRESENT_FILTER=linear blits in both cases.
 *
 * Pacing: the guest is paced by spg.c and the presenter never slows it.
 * Mailbox (default) shows the newest frame at each display refresh; FIFO
 * (vsync = 1) queues frames, and the presenter drops the older of two ready
 * frames instead of falling behind.  When the display runs within 0.5% of a
 * multiple of the guest's field rate, spg.c paces the guest at the display's
 * rate and phase (sync to display), so each field is shown for the same
 * number of refreshes; before that a 60 Hz display repeated one refresh in
 * 1 / (60 - field rate) s (59.938 Hz VGA / 480i: 16 s), with a stretch of
 * uneven cadence around each.
 * At 120 Hz each frame is shown twice (the same 1-in-1000 repeat); at 144 Hz
 * frames alternate between 2 and 3 refreshes (144 / 59.94 = 2.4), a visible
 * judder on pans that only a 120 Hz or 59.94 Hz mode, or VRR (G-SYNC /
 * FreeSync with vsync = 1, where the display follows the 59.94 Hz
 * presents), avoids.
 * ---------------------------------------------------------------------- */
#ifdef _WIN32
#define PRING 3
enum { PF_FREE, PF_READY, PF_BUSY };
typedef struct {
    vimg im;                 /* R8G8B8A8 copy of the picture */
    vbuf stage;              /* native scan-out upload */
    VkCommandBuffer cmd;     /* emulation-thread copy */
    VkFence fence;           /* its completion */
    int fence_pending;
    VkSemaphore ready;       /* copy done -> presenter */
    /* PF_*, lock-free: only the emulation thread moves FREE -> READY (after
     * writing aspect and seq), only the presenter READY -> BUSY -> FREE
     * (interlocked; it reads aspect and seq after its READY -> BUSY) */
    volatile LONG state;
    float aspect;
    uint64_t seq;
    VkDescriptorPool dpool;  /* the dither option's set for im (written only when its copy is done) */
    VkDescriptorSet dset;
    int dfailed, storage;    /* no set could be made; im has STORAGE usage */
    /* the picture strip's numbers (picstrip.h; pvr_vk_present_tag), written with aspect and seq */
    uint64_t tag_vblank, tag_render;
    int tag_slot;
} pframe;

static struct {
    pframe f[PRING];
    uint64_t seq;
    HANDLE thread;
    HANDLE wake;             /* auto-reset: a frame was handed over */
    int started, vsync;
    volatile LONG stale;
    /* presenter thread only */
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkSemaphore acquired;
    VkSwapchainKHR swapchain;
    VkExtent2D extent;
    VkFormat format;
    VkImage images[8];
    VkSemaphore done[8];
    uint32_t count;
    /* area-filter downscale (pvr_present_down.comp) */
    int filter;              /* 1: area filter when shrinking, 0: linear blit always */
    VkPipelineLayout playout;
    VkPipeline down;
    VkDescriptorPool dpool;
    VkDescriptorSet dset;
    vimg down_im;            /* the reduced picture, output size (also the gamma's picture) */
    gamma_ctx gam;           /* display gamma (g_present_gamma) */
    int gam_warned;
    /* the picture strip (picstrip.h): the swapchain image reduced into
     * strip_im, copied to strip_buf; read after the presenter's own fence */
    int strip_src;           /* the swapchain images can be read (TRANSFER_SRC usage, BLIT_SRC format) */
    vimg strip_im;
    vbuf strip_buf;
    uint64_t strip_last_seq; /* the hand-over shown last (drops between) */
    /* statistics */
    volatile LONG presented, dropped;
} P;
/* The hand-off has no lock (it had an SRW lock the presenter also took: a
 * presenter preempted while holding it held up the emulation thread's
 * vblank). */

/* P.stale: why the swapchain must be made again (bits, logged with the rebuild) */
enum { ST_RESIZED = 1, ST_VSYNC = 2, ST_ACQ_OUT_OF_DATE = 4, ST_PRESENT_OUT_OF_DATE = 8, ST_SUBOPT_EXTENT = 16,
       ST_FIRST = 32, ST_FSE = 64 };
static void stale_set(LONG why) { InterlockedOr(&P.stale, why); }
void pvr_vk_window_resized(void) { stale_set(ST_RESIZED); }

/* Full-screen exclusive for the next swapchain (pvr.h pvr_vk_set_fse_disallow,
 * display.h dm_fse_disallow): 1 = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT,
 * 0 = the driver's choice (no structure chained, as up to v0.7.30).  Set by
 * the emulation thread before each hand-over, read by the presenter in
 * sc_make; a change makes the swapchain again. */
static volatile LONG g_fse_disallow = 1;
void pvr_vk_set_fse_disallow(int on) {
    LONG v = on != 0;
    if (g_fse_disallow == v) return;
    InterlockedExchange(&g_fse_disallow, v);
    stale_set(ST_FSE);
}

static void sc_free(void) {
    queue_idle(g.pqueue);
    for (uint32_t i = 0; i < P.count; i++)
        if (P.done[i]) vkDestroySemaphore(g.dev, P.done[i], NULL);
    memset(P.done, 0, sizeof P.done);
    overlay_vk_swapchain_reset();   /* hostopt.h: its image views */
    if (P.swapchain) vkDestroySwapchainKHR(g.dev, P.swapchain, NULL);
    P.swapchain = VK_NULL_HANDLE;
    P.count = 0;
}

static int sc_make(void) {
    sc_free();
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.phys, g.surface, &caps) != VK_SUCCESS) return 0;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) {
        RECT rc;
        GetClientRect((HWND)g.hwnd, &rc);
        ext.width = (uint32_t)(rc.right - rc.left);
        ext.height = (uint32_t)(rc.bottom - rc.top);
    }
    if (!ext.width || !ext.height) return 0;   /* minimised */
    uint32_t n = 64;
    VkSurfaceFormatKHR fm[64];
    vkGetPhysicalDeviceSurfaceFormatsKHR(g.phys, g.surface, &n, fm);
    if (!n) return 0;
    VkSurfaceFormatKHR chosen = fm[0];
    for (uint32_t i = 0; i < n; i++)
        if (fm[i].format == VK_FORMAT_B8G8R8A8_UNORM || fm[i].format == VK_FORMAT_R8G8B8A8_UNORM) { chosen = fm[i]; break; }
    VkPresentModeKHR pm[16], mode = VK_PRESENT_MODE_FIFO_KHR;
    n = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g.phys, g.surface, &n, pm);
    if (!P.vsync) {   /* lowest latency without tearing: mailbox, else immediate */
        for (uint32_t i = 0; i < n; i++) if (pm[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = pm[i];
        for (uint32_t i = 0; i < n; i++) if (pm[i] == VK_PRESENT_MODE_MAILBOX_KHR) mode = pm[i];
    }
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = g.surface;
    ci.minImageCount = caps.minImageCount > 3 ? caps.minImageCount : 3;
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount) ci.minImageCount = caps.maxImageCount;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;   /* blit + overlay */
    /* the picture strip reads the finished image (picstrip.h): a blit source */
    VkFormatProperties sfp;
    vkGetPhysicalDeviceFormatProperties(g.phys, chosen.format, &sfp);
    P.strip_src = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
                  (sfp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT);
    if (P.strip_src) ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    /* windowed / borderless: the driver must not take the display for itself
     * (g_fse_disallow).  The NVIDIA driver did so for a borderless window
     * whenever it had the focus (NtGdiDdDDISetVidPnSourceOwner, ~2160 page
     * faults) and gave it back at every focus loss: 25-60 ms on the emulation
     * thread at each Alt+Tab, in the window messages (its hook on our window)
     * or waiting on its device lock or the window manager's (owner's sessions
     * v0.7.19-v0.7.30).  Disallowed, the picture is composed by the desktop
     * as while the window is in the background. */
    VkSurfaceFullScreenExclusiveInfoEXT fse = {VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};
    fse.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    int fse_state = !g_fse_ext ? -1 : g_fse_disallow ? 1 : 0;
    if (fse_state == 1) ci.pNext = &fse;
    VkResult cr = vkCreateSwapchainKHR(g.dev, &ci, NULL, &P.swapchain);
    if (cr != VK_SUCCESS && fse_state == 1) {   /* refused with the structure: as before, without it */
        P.swapchain = VK_NULL_HANDLE;
        ci.pNext = NULL;
        fse_state = -2;
        cr = vkCreateSwapchainKHR(g.dev, &ci, NULL, &P.swapchain);
    }
    if (cr != VK_SUCCESS) { P.swapchain = VK_NULL_HANDLE; return 0; }
    static int last_fse = -3;
    if (fse_state != last_fse)
        fprintf(stderr, "[vk] swapchain: full-screen exclusive %s\n",
                fse_state == -1 ? "left to the driver (VK_EXT_full_screen_exclusive not available)"
                : fse_state == -2 ? "left to the driver (the swapchain was refused with it disallowed)"
                : fse_state ? "disallowed (windowed / borderless)"
                            : "left to the driver (exclusive mode or ILLBLEED_VK_FSE=driver)");
    last_fse = fse_state;
    P.extent = ext;
    P.format = chosen.format;
    n = 8;
    if (vkGetSwapchainImagesKHR(g.dev, P.swapchain, &n, P.images) < 0) { sc_free(); return 0; }
    P.count = n;
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < n; i++)
        if (vkCreateSemaphore(g.dev, &sci, NULL, &P.done[i]) != VK_SUCCESS) { sc_free(); return 0; }
    /* logged when the size or the present mode changes (window resize, display mode, vsync) */
    static VkExtent2D last_ext;
    static VkPresentModeKHR last_mode = VK_PRESENT_MODE_MAX_ENUM_KHR;
    if (last_ext.width != ext.width || last_ext.height != ext.height || last_mode != mode)
        fprintf(stderr, "[vk] swapchain %ux%u, %u images, %s, presenter thread on %s queue\n", ext.width, ext.height, n,
                mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "fifo",
                g.shared_queue ? "the shared" : "a second");
    last_ext = ext;
    last_mode = mode;
    return 1;
}

/* the area filter's output image at dw x dh (presenter thread; the GPU is
 * done with the old one: each frame waits for its fence) */
static int out_ready(uint32_t dw, uint32_t dh) {
    if (P.down_im.img && P.down_im.w == dw && P.down_im.h == dh) return 1;
    img_free(&P.down_im);
    /* TRANSFER_DST: with the display gamma an enlarged picture is blitted here first */
    return img_make(&P.down_im, dw, dh, 1, COLOR_FMT,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT);
}
static int down_ready(uint32_t dw, uint32_t dh) {
    if (!P.down) return 0;
    if (out_ready(dw, dh)) return 1;
    fprintf(stderr, "[vk] presenter: no %ux%u image for the area filter: linear blit\n", dw, dh);
    P.filter = 0;
    return 0;
}

/* VK_SUBOPTIMAL_KHR: the swapchain still presents correctly, only not in the
 * best way.  On Windows it comes with composition changes, such as a
 * borderless window losing or regaining the focus (independent flip on or
 * off).  Every one used to rebuild the swapchain (queue idle, destroy,
 * create): the owner's v0.7.23 session had a 28-30 ms render stall with
 * ~2160 page faults right after most focus changes.  Now it is kept unless
 * the surface's size differs from the swapchain's (OUT_OF_DATE still
 * rebuilds); a streak of them is logged once when it starts and once when it
 * ends.  Presenter thread only. */
static unsigned g_subopt_streak;
static uint64_t g_subopt_total;
static void suboptimal(const char *where) {
    VkSurfaceCapabilitiesKHR caps;
    VkExtent2D e = P.extent;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.phys, g.surface, &caps) == VK_SUCCESS) {
        e = caps.currentExtent;
        if (e.width == 0xFFFFFFFFu) {
            RECT rc;
            GetClientRect((HWND)g.hwnd, &rc);
            e.width = (uint32_t)(rc.right - rc.left);
            e.height = (uint32_t)(rc.bottom - rc.top);
        }
    }
    if (e.width && e.height && (e.width != P.extent.width || e.height != P.extent.height)) {
        stale_set(ST_SUBOPT_EXTENT);
        return;
    }
    g_subopt_total++;
    if (!g_subopt_streak++)
        fprintf(stderr, "[vk] presenter: swapchain suboptimal at %s, same size %ux%u: kept (not rebuilt)\n", where,
                P.extent.width, P.extent.height);
}
static void subopt_streak_end(void) {
    if (!g_subopt_streak) return;
    fprintf(stderr, "[vk] presenter: swapchain optimal again after %u suboptimal result(s) (%llu in all)\n",
            g_subopt_streak, (unsigned long long)g_subopt_total);
    g_subopt_streak = 0;
}
static const char *stale_why(LONG w, char *b, size_t n) {
    static const char *names[] = {"window resized or display changed", "vsync changed", "acquire: out of date",
                                  "present: out of date", "suboptimal with a new size", "first",
                                  "full-screen exclusive changed"};
    size_t k = 0;
    b[0] = 0;
    for (int i = 0; i < (int)(sizeof names / sizeof names[0]); i++)
        if (w & (1L << i)) {
            int r = snprintf(b + k, n - k, "%s%s", k ? ", " : "", names[i]);
            if (r > 0) k += (size_t)r < n - k ? (size_t)r : n - k - 1;
        }
    if (!k) snprintf(b, n, "retry");
    return b;
}
/* the swapchain made again (P.stale or none yet), logged with the reason and
 * how long it took; a failing retry (minimised) is not logged each time */
static void sc_rebuild(void) {
    LONG why = InterlockedExchange(&P.stale, 0);
    if (!why && P.swapchain) return;
    static unsigned fails;
    VkExtent2D old = P.swapchain ? P.extent : (VkExtent2D){0, 0};
    double t0 = now_ms();
    int ok = sc_make();
    double dt = now_ms() - t0;
    if (!ok) {
        if (!fails++ || why)
            fprintf(stderr, "[vk] presenter: no swapchain (%s; minimised?) after %.1f ms\n", stale_why(why, (char[160]){0}, 160), dt);
        return;
    }
    char b[160];
    fprintf(stderr, "[vk] presenter: swapchain rebuilt (%s%s) %ux%u -> %ux%u in %.1f ms\n", stale_why(why, b, sizeof b),
            fails ? ", after a failed make" : "", old.width, old.height, P.extent.width, P.extent.height, dt);
    fails = 0;
    g_subopt_streak = 0;
}

/* The picture strip (picstrip.h): the finished window picture `src` (w x h,
 * in TRANSFER_DST_OPTIMAL after the blit and the menus) reduced with the
 * linear filter into `im` at picstrip_fit's size and copied into the
 * host-visible `buf`, in the presenter's own command buffer (a few hundred
 * KB of GPU work; nothing waits for it beyond the presenter's own fence).
 * src is left in TRANSFER_SRC_OPTIMAL.  Returns 1 with the frame's size, 0
 * when nothing was recorded (src left as it was). */
static int vkstrip_record(VkCommandBuffer cmd, VkImage src, uint32_t w, uint32_t h, vimg *im, vbuf *buf, int *fw, int *fh) {
    if (!w || !h) return 0;
    picstrip_fit((float)w / (float)h, fw, fh);
    if (!im->img || im->w != (uint32_t)*fw || im->h != (uint32_t)*fh) {
        img_free(im);   /* the GPU is done with it: every use waits for its fence */
        if (!img_make(im, (uint32_t)*fw, (uint32_t)*fh, 1, COLOR_FMT, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT))
            return 0;
    }
    if (!buf_ensure(buf, (VkDeviceSize)*fw * (VkDeviceSize)*fh * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1)) return 0;
    raw_transition(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    raw_transition(cmd, im->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b;
    memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = (int32_t)w;
    b.srcOffsets[1].y = (int32_t)h;
    b.srcOffsets[1].z = 1;
    b.dstOffsets[1].x = *fw;
    b.dstOffsets[1].y = *fh;
    b.dstOffsets[1].z = 1;
    vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    raw_transition(cmd, im->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c;
    memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = (uint32_t)*fw;
    c.imageExtent.height = (uint32_t)*fh;
    c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cmd, im->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf->buf, 1, &c);
    host_barrier(cmd);
    return 1;
}
/* after the fence: the frame into the ring */
static void vkstrip_take(const vbuf *buf, int fw, int fh, const picstrip_meta *m) {
    buf_invalidate(buf);
    picstrip_put_rgba((const uint32_t *)buf->map, fw, fh, fw, m);
}

/* test_gpu --present: the strip's path on a w x h B8G8R8A8 picture (the
 * usual swapchain format) of four solid quarters, read into the ring
 * (picstrip_test_reset first); returns the wrong pixels away from the
 * quarters' edges (the linear filter blends there), -1 if it could not run */
int pvr_vk_strip_selftest(uint32_t w, uint32_t h) {
    static vimg src, im;
    static vbuf sb, rb;
    if (rf_n || !g.ready || w < 16 || h < 16) return -1;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g.phys, VK_FORMAT_B8G8R8A8_UNORM, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return -1;
    img_free(&src);
    if (!img_make(&src, w, h, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                  VK_IMAGE_ASPECT_COLOR_BIT))
        return -1;
    if (!buf_ensure(&sb, (VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0)) return -1;
    static const uint32_t q[4] = {0xFF2040E0u, 0xFF10C030u, 0xFFE0A000u, 0xFF808080u};   /* 0xAARRGGBB */
    uint32_t *o = (uint32_t *)sb.map;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) o[(size_t)y * w + x] = q[(y >= h / 2) * 2 + (x >= w / 2)];   /* BGRA bytes = ARGB words */
    if (!begin(g.cmd)) return -1;
    transition(g.cmd, &src, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
    VkBufferImageCopy cp;
    memset(&cp, 0, sizeof cp);
    cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    cp.imageSubresource.layerCount = 1;
    cp.imageExtent.width = w;
    cp.imageExtent.height = h;
    cp.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(g.cmd, sb.buf, src.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    raw_transition(g.cmd, src.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    int fw, fh;
    if (!vkstrip_record(g.cmd, src.img, w, h, &im, &rb, &fw, &fh)) { vkEndCommandBuffer(g.cmd); return -1; }
    if (!submit_wait()) return -1;
    picstrip_meta m;
    memset(&m, 0, sizeof m);
    m.src = 'S';
    m.slot = -1;
    vkstrip_take(&rb, fw, fh, &m);
    if (!picstrip_freeze()) return -1;
    picstrip_snap s;
    int bad = -1;
    if (picstrip_snapshot(&s) && s.n >= 1) {
        const picstrip_meta *mm = &s.meta[s.n - 1];
        const uint32_t *f = s.px + (size_t)(s.n - 1) * PICSTRIP_MAXW * PICSTRIP_MAXH;
        int want_w, want_h;
        picstrip_fit((float)w / (float)h, &want_w, &want_h);
        bad = mm->w != want_w || mm->h != want_h ? 1000000 : 0;
        for (int y = 0; !bad && y < mm->h; y++)
            for (int x = 0; x < mm->w; x++) {
                int ex = x * 2 + 1 - mm->w, ey = y * 2 + 1 - mm->h;   /* twice the distance from the centre lines */
                if (ex > -4 && ex < 4) continue;
                if (ey > -4 && ey < 4) continue;
                if (f[(size_t)y * (size_t)mm->w + (size_t)x] != q[(ey > 0) * 2 + (ex > 0)]) bad++;
            }
    }
    picstrip_thaw();
    return bad;
}

static DWORD WINAPI presenter(LPVOID arg) {
    (void)arg;
    for (;;) {
        /* the newest ready frame; older ready ones are dropped (their
         * semaphores are still waited on, below) */
        int take[PRING], nt = 0, show = -1;
        for (;;) {
            for (int i = 0; i < PRING; i++)
                if (InterlockedCompareExchange(&P.f[i].state, PF_BUSY, PF_READY) == PF_READY) {
                    take[nt++] = i;
                    if (show < 0 || P.f[i].seq > P.f[show].seq) show = i;
                }
            if (nt) break;
            WaitForSingleObject(P.wake, INFINITE);   /* set after each hand-over: none is missed */
        }
        if (nt > 1) InterlockedAdd(&P.dropped, nt - 1);

        VkSemaphore waits[PRING + 1];
        VkPipelineStageFlags stages[PRING + 1];
        uint32_t nw = 0;
        for (int i = 0; i < nt; i++) { waits[nw] = P.f[take[i]].ready; stages[nw++] = VK_PIPELINE_STAGE_TRANSFER_BIT; }
        uint32_t index = 0;
        int have = 0, acq_sub = 0;
        sc_rebuild();
        if (P.swapchain) {
            VkResult r = vkAcquireNextImageKHR(g.dev, P.swapchain, 1000000000ull, P.acquired, VK_NULL_HANDLE, &index);
            if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
                have = 1;
                waits[nw] = P.acquired;
                stages[nw++] = VK_PIPELINE_STAGE_TRANSFER_BIT;
                if (r == VK_SUBOPTIMAL_KHR) { suboptimal("acquire"); acq_sub = 1; }
            } else if (r == VK_ERROR_OUT_OF_DATE_KHR) stale_set(ST_ACQ_OUT_OF_DATE);
        }
        int recorded = 0, strip = 0, sfw = 0, sfh = 0;
        picstrip_meta sm;
        if (have && begin(P.cmd)) {
            pframe *f = &P.f[show];
            VkImage dst = P.images[index];
            raw_transition(P.cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkClearColorValue black;
            memset(&black, 0, sizeof black);
            VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(P.cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
            int cw = (int)P.extent.width, ch = (int)P.extent.height;
            float aspect = f->aspect > 0.f ? f->aspect : 4.f / 3.f;
            const int whole = integer_on();
            int dx, dy, dw, dh;
            dm_present_rect(cw, ch, aspect, whole, &dx, &dy, &dw, &dh);
            if (dw > 0 && dh > 0) {   /* the frame is in TRANSFER_SRC_OPTIMAL (copy_frame) */
                VkImage from = f->im.img;
                uint32_t fw = f->im.w, fh = f->im.h;
                /* integer scaling: a whole-multiple enlargement (a lower internal
                 * resolution, the native scan-out) repeats pixels */
                VkFilter filt = whole && fw && fh && (uint32_t)dw % fw == 0 && (uint32_t)dh % fh == 0 ? VK_FILTER_NEAREST
                                                                                                        : VK_FILTER_LINEAR;
                /* display gamma (calibration): on the output-size picture, before
                 * the copy into the swapchain; at 1.00 nothing below changes */
                int gx = g_present_gamma, gam = 0;
                if (gx != GAMMA_DEFAULT) {
                    gam = gamma_ctx_ready(&P.gam, gx);
                    if (!gam && !P.gam_warned) {
                        P.gam_warned = 1;
                        fprintf(stderr, "[vk] presenter: display gamma %.2f not applied (no gamma pass)\n", gx / 100.0);
                    }
                }
                if (P.filter && fw >= (uint32_t)dw && fh >= (uint32_t)dh && (fw > (uint32_t)dw || fh > (uint32_t)dh) &&
                    down_ready((uint32_t)dw, (uint32_t)dh)) {
                    /* shrinking: area filter into an output-size image, then 1:1 */
                    VkDescriptorImageInfo si = {g.point, f->im.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    VkDescriptorImageInfo di = {VK_NULL_HANDLE, P.down_im.view, VK_IMAGE_LAYOUT_GENERAL};
                    VkWriteDescriptorSet wr[2];
                    memset(wr, 0, sizeof wr);
                    wr[0].sType = wr[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                    wr[0].dstSet = wr[1].dstSet = P.dset;
                    wr[0].descriptorCount = wr[1].descriptorCount = 1;
                    wr[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    wr[0].pImageInfo = &si;
                    wr[1].dstBinding = 1;
                    wr[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                    wr[1].pImageInfo = &di;
                    vkUpdateDescriptorSets(g.dev, 2, wr, 0, NULL);
                    raw_transition(P.cmd, f->im.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    raw_transition(P.cmd, P.down_im.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                    vkCmdBindPipeline(P.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, P.down);
                    vkCmdBindDescriptorSets(P.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, P.playout, 0, 1, &P.dset, 0, NULL);
                    const uint32_t pc[4] = {fw, fh, (uint32_t)dw, (uint32_t)dh};
                    vkCmdPushConstants(P.cmd, P.playout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
                    vkCmdDispatch(P.cmd, ((uint32_t)dw + 7) / 8, ((uint32_t)dh + 7) / 8, 1);
                    if (gam) {   /* in place, after the filter's writes */
                        raw_transition(P.cmd, P.down_im.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
                        gamma_record(P.cmd, &P.gam, P.down_im.view, (uint32_t)dw, (uint32_t)dh);
                    }
                    raw_transition(P.cmd, P.down_im.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                    from = P.down_im.img;
                    fw = (uint32_t)dw;
                    fh = (uint32_t)dh;
                    filt = VK_FILTER_NEAREST;
                } else if (gam && out_ready((uint32_t)dw, (uint32_t)dh)) {
                    /* enlarging or 1:1 (or the area filter off): the same linear
                     * blit as without gamma, into the output-size image, then the
                     * curve, then 1:1 into the swapchain */
                    raw_transition(P.cmd, P.down_im.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                    VkImageBlit ub;
                    memset(&ub, 0, sizeof ub);
                    ub.srcSubresource.aspectMask = ub.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    ub.srcSubresource.layerCount = ub.dstSubresource.layerCount = 1;
                    ub.srcOffsets[1].x = (int32_t)fw;
                    ub.srcOffsets[1].y = (int32_t)fh;
                    ub.srcOffsets[1].z = 1;
                    ub.dstOffsets[1].x = dw;
                    ub.dstOffsets[1].y = dh;
                    ub.dstOffsets[1].z = 1;
                    vkCmdBlitImage(P.cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, P.down_im.img,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ub, filt);
                    raw_transition(P.cmd, P.down_im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
                    gamma_record(P.cmd, &P.gam, P.down_im.view, (uint32_t)dw, (uint32_t)dh);
                    raw_transition(P.cmd, P.down_im.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                    from = P.down_im.img;
                    fw = (uint32_t)dw;
                    fh = (uint32_t)dh;
                    filt = VK_FILTER_NEAREST;
                }
                VkImageBlit b;
                memset(&b, 0, sizeof b);
                b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
                b.srcOffsets[1].x = (int32_t)fw;
                b.srcOffsets[1].y = (int32_t)fh;
                b.srcOffsets[1].z = 1;
                b.dstOffsets[0].x = dx;
                b.dstOffsets[0].y = dy;
                b.dstOffsets[1].x = dx + dw;
                b.dstOffsets[1].y = dy + dh;
                b.dstOffsets[1].z = 1;
                vkCmdBlitImage(P.cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b,
                               filt);
            }
            overlay_vk_present(P.cmd, dst, P.extent.width, P.extent.height, (int)P.format);   /* hostopt.h: the menu */
            /* the picture strip: this finished picture, as it goes to the window */
            if (P.strip_src && picstrip_on())
                strip = vkstrip_record(P.cmd, dst, P.extent.width, P.extent.height, &P.strip_im, &P.strip_buf, &sfw, &sfh);
            if (strip) {
                memset(&sm, 0, sizeof sm);
                sm.vblank = f->tag_vblank;
                sm.render = f->tag_render;
                sm.slot = f->tag_slot;
                sm.seq = f->seq;
                sm.dropped = P.strip_last_seq && f->seq > P.strip_last_seq ? (uint32_t)(f->seq - P.strip_last_seq - 1) : 0;
                sm.src = 'S';
            }
            P.strip_last_seq = f->seq;
            raw_transition(P.cmd, dst, strip ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
            recorded = vkEndCommandBuffer(P.cmd) == VK_SUCCESS;
        }
        VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        s.waitSemaphoreCount = nw;
        s.pWaitSemaphores = waits;
        s.pWaitDstStageMask = stages;
        if (recorded) {
            s.commandBufferCount = 1;
            s.pCommandBuffers = &P.cmd;
            s.signalSemaphoreCount = 1;
            s.pSignalSemaphores = &P.done[index];
        }
        vkResetFences(g.dev, 1, &P.fence);
        int submitted = queue_submit(g.pqueue, &s, P.fence) == VK_SUCCESS;
        if (recorded && submitted) {
            VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &P.done[index];
            pi.swapchainCount = 1;
            pi.pSwapchains = &P.swapchain;
            pi.pImageIndices = &index;
            qlock();
            VkResult r = vkQueuePresentKHR(g.pqueue, &pi);
            qunlock();
            if (r == VK_ERROR_OUT_OF_DATE_KHR) stale_set(ST_PRESENT_OUT_OF_DATE);
            else if (r == VK_SUBOPTIMAL_KHR) suboptimal("present");
            else if (r == VK_SUCCESS && !acq_sub) subopt_streak_end();
            InterlockedIncrement(&P.presented);
        } else if (have && !recorded) {
            /* acquired but nothing recorded: the semaphore wait above consumed it */
        }
        if (submitted) vkWaitForFences(g.dev, 1, &P.fence, VK_TRUE, 5000000000ull);
        else queue_idle(g.pqueue);
        if (strip && recorded && submitted) {
            sm.host_ms = host_ticks_to_ms(host_ticks());   /* presented (queued to the display) */
            vkstrip_take(&P.strip_buf, sfw, sfh, &sm);
        }
        for (int i = 0; i < nt; i++) InterlockedExchange(&P.f[take[i]].state, PF_FREE);
    }
}

static int presenter_start(void) {
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = g.family;
    if (vkCreateCommandPool(g.dev, &pi, NULL, &P.pool) != VK_SUCCESS) return 0;
    VkCommandBufferAllocateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ci.commandPool = P.pool;
    ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ci.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(g.dev, &ci, &P.cmd) != VK_SUCCESS) return 0;
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (vkCreateFence(g.dev, &fi, NULL, &P.fence) != VK_SUCCESS) return 0;
    if (vkCreateSemaphore(g.dev, &sci, NULL, &P.acquired) != VK_SUCCESS) return 0;
    /* the emulation thread's copy command buffers come from its own pool */
    ci.commandPool = g.pool;
    for (int i = 0; i < PRING; i++) {
        if (vkAllocateCommandBuffers(g.dev, &ci, &P.f[i].cmd) != VK_SUCCESS) return 0;
        if (vkCreateFence(g.dev, &fi, NULL, &P.f[i].fence) != VK_SUCCESS) return 0;
        if (vkCreateSemaphore(g.dev, &sci, NULL, &P.f[i].ready) != VK_SUCCESS) return 0;
    }
    /* the area filter (optional: without it every picture is blitted) */
    const char *e = getenv("ILLBLEED_PRESENT_FILTER");
    if (g.pd_pipe && !(e && !strcmp(e, "linear")) && pd_set(&P.dpool, &P.dset)) {
        P.down = g.pd_pipe;
        P.playout = g.pd_playout;
        P.filter = 1;
    }
    fprintf(stderr, "[vk] presenter: %s when the picture is larger than shown\n",
            P.filter ? "area filter" : "linear blit");
    P.stale = ST_FIRST;
    P.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!P.wake) return 0;
    P.thread = CreateThread(NULL, 0, presenter, NULL, 0, NULL);
    return P.thread != NULL;
}

static int surface_ready(void *hwnd) {
    if (g.present_ok == 0) return 0;
    if (g.present_ok == 1) return g.hwnd == hwnd;
    g.present_ok = 0;
    if (!available() || !g.has_swapchain_ext || !vkCreateWin32SurfaceKHR) return 0;
    VkWin32SurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    si.hinstance = GetModuleHandleA(NULL);
    si.hwnd = (HWND)hwnd;
    if (vkCreateWin32SurfaceKHR(g.inst, &si, NULL, &g.surface) != VK_SUCCESS) return 0;
    VkBool32 ok = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(g.phys, g.family, g.surface, &ok);
    if (!ok) return 0;
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g.phys, g.surface, &caps) != VK_SUCCESS ||
        !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return 0;
    uint32_t n = 64;
    VkSurfaceFormatKHR fm[64];
    vkGetPhysicalDeviceSurfaceFormatsKHR(g.phys, g.surface, &n, fm);
    VkFormat f = n ? fm[0].format : VK_FORMAT_UNDEFINED;
    for (uint32_t i = 0; i < n; i++)
        if (fm[i].format == VK_FORMAT_B8G8R8A8_UNORM || fm[i].format == VK_FORMAT_R8G8B8A8_UNORM) { f = fm[i].format; break; }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g.phys, f, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) return 0;
    g.hwnd = hwnd;
    if (!presenter_start()) return 0;
    g.present_ok = 1;
    return 1;
}

void pvr_vk_set_vsync(int on) {
    if (P.started && P.vsync != (on != 0)) {   /* the next swapchain takes it */
        P.vsync = on != 0;
        stale_set(ST_VSYNC);
    }
}
/* the dither option's descriptor set of a presenter frame (made once) */
static int dither_set(pframe *f) {
    if (!g.pt_pipe || !f->storage || f->dfailed) return 0;
    if (f->dset) return 1;
    VkDescriptorPoolSize sz = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
    VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &sz;
    if (vkCreateDescriptorPool(g.dev, &dp, NULL, &f->dpool) != VK_SUCCESS) { f->dfailed = 1; return 0; }
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = f->dpool;
    da.descriptorSetCount = 1;
    da.pSetLayouts = &g.pt_dlayout;
    if (vkAllocateDescriptorSets(g.dev, &da, &f->dset) != VK_SUCCESS) { f->dset = VK_NULL_HANDLE; f->dfailed = 1; }
    return f->dset != VK_NULL_HANDLE;
}
static uint64_t g_tag_vblank, g_tag_render;   /* pvr_vk_present_tag (emulation thread) */
static int g_tag_slot = -1;
void pvr_vk_present_tag(uint64_t vblank, uint64_t render, int slot) {
    g_tag_vblank = vblank;
    g_tag_render = render;
    g_tag_slot = slot;
}
int pvr_vk_present(void *hwnd, int si, const uint32_t *argb, int w, int h, float aspect, int vsync) {
    if (!P.started) { P.vsync = vsync != 0; P.started = 1; }
    else if (P.vsync != (vsync != 0)) pvr_vk_set_vsync(vsync);
    if (!surface_ready(hwnd)) return 0;
    /* a free frame whose previous copy has completed, else drop this vblank */
    pframe *f = NULL;
    for (int i = 0; i < PRING && !f; i++)   /* FREE stays FREE until this thread hands it over */
        if (InterlockedCompareExchange(&P.f[i].state, PF_FREE, PF_FREE) == PF_FREE &&
            (!P.f[i].fence_pending || vkGetFenceStatus(g.dev, P.f[i].fence) == VK_SUCCESS))
            f = &P.f[i];
    if (!f) { InterlockedIncrement(&P.dropped); return 1; }
    f->fence_pending = 0;
    vimg *src = si >= 0 && si < PVR_VK_SLOTS && g.slots[si].valid ? &g.slots[si].im : NULL;
    uint32_t W = src ? src->w : (uint32_t)w, H = src ? src->h : (uint32_t)h;
    if (!src && (!argb || w <= 0 || h <= 0)) return 1;
    if (!f->im.img || f->im.w != W || f->im.h != H) {
        img_free(&f->im);   /* free: no GPU work uses it */
        if (!img_make(&f->im, W, H, 1, COLOR_FMT,
                      VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                          (g.pt_pipe ? VK_IMAGE_USAGE_STORAGE_BIT : 0),
                      VK_IMAGE_ASPECT_COLOR_BIT))
            return 0;
        f->storage = g.pt_pipe != VK_NULL_HANDLE;
    }
    if (!src) {
        if (!buf_ensure(&f->stage, (VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0)) return 0;
        uint32_t *o = (uint32_t *)f->stage.map;
        for (size_t i = 0; i < (size_t)W * H; i++) {   /* 0xAARRGGBB -> RGBA8 */
            uint32_t c = argb[i];
            o[i] = 0xFF000000u | (c & 0xFF00u) | (c >> 16 & 255) | (c & 255) << 16;
        }
    }
    if (!begin(f->cmd)) return 0;
    /* transition() records the layout as recorded, not as executed: when the
     * copy is not submitted (below) the slot keeps the layout it had (code
     * review D2-1 L9: its next barrier named TRANSFER_SRC as the old layout) */
    const VkImageLayout src_layout0 = src ? src->layout : VK_IMAGE_LAYOUT_UNDEFINED;
    transition(f->cmd, &f->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
    if (src) {
        transition(f->cmd, src, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
        VkImageCopy c;
        memset(&c, 0, sizeof c);
        c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
        c.extent.width = W;
        c.extent.height = H;
        c.extent.depth = 1;
        vkCmdCopyImage(f->cmd, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f->im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        const slot_t *sl = &g.slots[si];
        if (g_hostopt.dither && sl->dither >= 0 && dither_set(f)) {   /* the console's 16-bit look (hostopt.h dither) */
            VkDescriptorImageInfo ii = {VK_NULL_HANDLE, f->im.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            wr.dstSet = f->dset;
            wr.descriptorCount = 1;
            wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            wr.pImageInfo = &ii;
            vkUpdateDescriptorSets(g.dev, 1, &wr, 0, NULL);
            transition(f->cmd, &f->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_GENERAL, 0);
            vkCmdBindPipeline(f->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pt_pipe);
            vkCmdBindDescriptorSets(f->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pt_playout, 0, 1, &f->dset, 0, NULL);
            const uint32_t pc[5] = {W, H, sl->scale ? sl->scale : 1, sl->pad, (uint32_t)sl->dither};
            vkCmdPushConstants(f->cmd, g.pt_playout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vkCmdDispatch(f->cmd, (W + 7) / 8, (H + 7) / 8, 1);
        }
    } else {
        VkBufferImageCopy c;
        memset(&c, 0, sizeof c);
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageExtent.width = W;
        c.imageExtent.height = H;
        c.imageExtent.depth = 1;
        vkCmdCopyBufferToImage(f->cmd, f->stage.buf, f->im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    }
    transition(f->cmd, &f->im, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0);
    if (vkEndCommandBuffer(f->cmd) != VK_SUCCESS) {
        if (src) src->layout = src_layout0;
        return 0;
    }
    VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    s.commandBufferCount = 1;
    s.pCommandBuffers = &f->cmd;
    s.signalSemaphoreCount = 1;
    s.pSignalSemaphores = &f->ready;
    vkResetFences(g.dev, 1, &f->fence);
    VkResult sr = VK_SUCCESS;
    if (!queue_submit_try(g.queue, &s, f->fence, &sr)) {
        /* one queue for both threads and the presenter is presenting: this
         * vblank is not shown (the frame stays free, its fence unsignalled
         * and not pending), as when no frame is free */
        if (src) src->layout = src_layout0;
        InterlockedIncrement(&P.dropped);
        return 1;
    }
    if (sr != VK_SUCCESS) {
        if (src) src->layout = src_layout0;
        return 0;
    }
    f->fence_pending = 1;
    f->aspect = aspect;
    f->tag_vblank = g_tag_vblank;
    f->tag_render = g_tag_render;
    f->tag_slot = g_tag_slot;
    f->seq = ++P.seq;
    InterlockedExchange(&f->state, PF_READY);   /* a full barrier: aspect and seq first */
    SetEvent(P.wake);
    if (g.profile && (P.seq % 600) == 0)
        fprintf(stderr, "[vk] presenter: %ld presented, %ld dropped of %llu handed over\n", (long)P.presented,
                (long)P.dropped, (unsigned long long)P.seq);
    return 1;
}
#else
void pvr_vk_present_tag(uint64_t vblank, uint64_t render, int slot) { (void)vblank; (void)render; (void)slot; }
int pvr_vk_strip_selftest(uint32_t w, uint32_t h) { (void)w; (void)h; return -1; }
void pvr_vk_window_resized(void) {}
void pvr_vk_set_fse_disallow(int on) { (void)on; }
void pvr_vk_set_vsync(int on) { (void)on; }
int pvr_vk_present(void *hwnd, int si, const uint32_t *argb, int w, int h, float aspect, int vsync) {
    (void)hwnd; (void)si; (void)argb; (void)w; (void)h; (void)aspect; (void)vsync;
    return 0;
}
#endif
/* hostopt.h: the overlay (overlay_vk.cpp) draws with Dear ImGui's Vulkan
 * backend on this device; texture filtering override */
static void *gipa(void *inst, const char *name) { return (void *)vkGetInstanceProcAddr((VkInstance)inst, name); }
static void hq_lock(void) { qlock(); }
static void hq_unlock(void) { qunlock(); }
int pvr_vk_get_handles(pvr_vk_handles *h) {
    if (!g.ready || !g.dev) return 0;
    h->instance = (void *)g.inst;
    h->phys = (void *)g.phys;
    h->device = (void *)g.dev;
    h->family = g.family;
    h->queue = (void *)g.queue;
    h->pqueue = (void *)(g.pqueue ? g.pqueue : g.queue);
    h->get_instance_proc = gipa;
    h->qlock = hq_lock;
    h->qunlock = hq_unlock;
    return 1;
}
void pvr_vk_set_tex_filter(int mode) { g.tex_filter = mode; }