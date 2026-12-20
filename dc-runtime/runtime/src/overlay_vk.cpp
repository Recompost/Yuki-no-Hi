/* Overlay drawing with Dear ImGui's Vulkan backend (third_party/imgui,
 * MIT) on pvr_vk.c's device.
 *
 * Presenter thread: overlay_vk_present() is called after the picture has
 * been blitted into the swapchain image (TRANSFER_DST_OPTIMAL); it moves
 * the image to COLOR_ATTACHMENT_OPTIMAL, draws the newest handed-over draw
 * data with dynamic rendering (load, store) and moves it back.  The backend
 * is initialised there on first use, once overlay.cpp has built the font
 * atlas, and uploads the font texture through the presenter's queue (under
 * pvr_vk.c's queue lock when the queue is shared); overlay.cpp builds ImGui
 * frames for Vulkan only after that (overlay_vk_ready), so the draw data
 * always carry the real font descriptor.
 *
 * Headless test (emulation thread, no presenter): overlay_vk_offscreen()
 * draws the same way into an offscreen image and reads it back.
 */
#include "overlay_internal.h"

extern "C" {
#include "hostopt.h"
}

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "backends/imgui_impl_vulkan.h"

#include <atomic>
#include <map>
#include <stdio.h>
#include <string.h>

#define VKFN(X)                                                                                                  \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCmdPipelineBarrier) X(vkCmdBeginRendering)                  \
    X(vkCmdEndRendering) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory)  \
    X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)  \
    X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkGetPhysicalDeviceMemoryProperties)                 \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer)          \
    X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences)                 \
    X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkDeviceWaitIdle)
#define DECL(n) static PFN_##n n##_;
VKFN(DECL)
#undef DECL

static pvr_vk_handles H;
static bool g_loaded;
static std::atomic<int> g_ready{0};       /* backend initialised with its font texture */
static VkFormat g_fmt = VK_FORMAT_UNDEFINED;
static VkFormat g_fmt_static;             /* PipelineRenderingCreateInfo points here */
static std::map<VkImage, VkImageView> g_views;
static bool g_failed;

static PFN_vkVoidFunction loader(const char *name, void *) {
    return (PFN_vkVoidFunction)H.get_instance_proc(H.instance, name);
}

static bool ovk_load() {
    if (g_loaded) return true;
    if (!pvr_vk_get_handles(&H)) return false;
#define LOAD(n) n##_ = (PFN_##n)loader(#n, nullptr); if (!n##_) { fprintf(stderr, "[overlay] missing %s\n", #n); return false; }
    VKFN(LOAD)
#undef LOAD
    if (!ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, loader, nullptr)) return false;
    g_loaded = true;
    return true;
}

static void ovk_check(VkResult r) {
    if (r != VK_SUCCESS) fprintf(stderr, "[overlay] Vulkan error %d\n", (int)r);
}

/* backend for colour format fmt, submitting on queue q */
static bool backend_init(VkQueue q, VkFormat fmt) {
    if (g_ready.load() && g_fmt == fmt) return true;
    if (!ovk_load()) return false;
    if (g_ready.load()) {   /* another format: rebuild */
        vkDeviceWaitIdle_((VkDevice)H.device);
        ImGui_ImplVulkan_Shutdown();
        g_ready.store(0);
    }
    g_fmt_static = fmt;
    ImGui_ImplVulkan_InitInfo ii;
    memset(&ii, 0, sizeof ii);
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = (VkInstance)H.instance;
    ii.PhysicalDevice = (VkPhysicalDevice)H.phys;
    ii.Device = (VkDevice)H.device;
    ii.QueueFamily = H.family;
    ii.Queue = q;
    ii.DescriptorPoolSize = 8;
    ii.MinImageCount = 2;
    ii.ImageCount = 3;
    ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.UseDynamicRendering = true;
    ii.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &g_fmt_static;
    ii.CheckVkResultFn = ovk_check;
    if (!ImGui_ImplVulkan_Init(&ii)) return false;
    H.qlock();
    bool ok = ImGui_ImplVulkan_CreateFontsTexture();
    H.qunlock();
    if (!ok) { ImGui_ImplVulkan_Shutdown(); return false; }
    g_fmt = fmt;
    g_ready.store(1);
    fprintf(stderr, "[overlay] Dear ImGui Vulkan backend ready (format %d)\n", (int)fmt);
    return true;
}

bool overlay_vk_ready() { return g_ready.load() != 0; }

static void barrier(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src_a,
                    VkAccessFlags dst_a, VkPipelineStageFlags src_s, VkPipelineStageFlags dst_s) {
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof b);
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_a;
    b.dstAccessMask = dst_a;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier_(cmd, src_s, dst_s, 0, 0, nullptr, 0, nullptr, 1, &b);
}

static VkImageView make_view(VkImage img, VkFormat fmt) {
    VkImageViewCreateInfo vi;
    memset(&vi, 0, sizeof vi);
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    VkImageView v = VK_NULL_HANDLE;
    if (vkCreateImageView_((VkDevice)H.device, &vi, nullptr, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    return v;
}

/* record: img in TRANSFER_DST_OPTIMAL before and after */
static void draw(VkCommandBuffer cmd, VkImage img, VkImageView view, uint32_t w, uint32_t h, ImDrawData *dd) {
    barrier(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VkRenderingAttachmentInfo ca;
    memset(&ca, 0, sizeof ca);
    ca.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    ca.imageView = view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri;
    memset(&ri, 0, sizeof ri);
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.extent.width = w;
    ri.renderArea.extent.height = h;
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering_(cmd, &ri);
    ImGui_ImplVulkan_RenderDrawData(dd, cmd);
    vkCmdEndRendering_(cmd);
    barrier(cmd, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

extern "C" void overlay_vk_present(void *cmd, void *image, uint32_t w, uint32_t h, int format) {
    if (g_failed) return;
    if (!g_ready.load() || g_fmt != (VkFormat)format) {
        if (!overlay_ctx_ready()) return;
        if (!ovk_load() || !backend_init((VkQueue)H.pqueue, (VkFormat)format)) {
            g_failed = true;
            fprintf(stderr, "[overlay] Vulkan backend unavailable: the menu is not drawn\n");
        }
        return;   /* frames are built for Vulkan from now on */
    }
    std::shared_ptr<OverlaySnap> s = overlay_snap_latest();
    if (!s || s->dd.CmdListsCount == 0) return;
    VkImage img = (VkImage)image;
    VkImageView &v = g_views[img];
    if (!v) v = make_view(img, (VkFormat)format);
    if (!v) return;
    draw((VkCommandBuffer)cmd, img, v, w, h, &s->dd);
}

extern "C" void overlay_vk_swapchain_reset(void) {
    if (!g_loaded) { g_views.clear(); return; }
    for (auto &kv : g_views)
        if (kv.second) vkDestroyImageView_((VkDevice)H.device, kv.second, nullptr);
    g_views.clear();
}

/* ---- headless test: offscreen image ---- */
static int ovk_mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties_((VkPhysicalDevice)H.phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

bool overlay_vk_offscreen(ImDrawData *dd, const uint32_t *rgba, int W, int H_, uint32_t *out) {
    if (!ovk_load()) return false;
    if (!backend_init((VkQueue)H.queue, VK_FORMAT_R8G8B8A8_UNORM)) return false;
    VkDevice dev = (VkDevice)H.device;
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory imem = VK_NULL_HANDLE, bmem = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool ok = false;
    VkDeviceSize bytes = (VkDeviceSize)W * H_ * 4;
    do {
        VkImageCreateInfo ic;
        memset(&ic, 0, sizeof ic);
        ic.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = VK_FORMAT_R8G8B8A8_UNORM;
        ic.extent.width = (uint32_t)W;
        ic.extent.height = (uint32_t)H_;
        ic.extent.depth = 1;
        ic.mipLevels = ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (vkCreateImage_(dev, &ic, nullptr, &img) != VK_SUCCESS) break;
        VkMemoryRequirements mr;
        vkGetImageMemoryRequirements_(dev, img, &mr);
        VkMemoryAllocateInfo ai;
        memset(&ai, 0, sizeof ai);
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = mr.size;
        int t = ovk_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (t < 0) break;
        ai.memoryTypeIndex = (uint32_t)t;
        if (vkAllocateMemory_(dev, &ai, nullptr, &imem) != VK_SUCCESS) break;
        vkBindImageMemory_(dev, img, imem, 0);
        view = make_view(img, VK_FORMAT_R8G8B8A8_UNORM);
        if (!view) break;
        VkBufferCreateInfo bc;
        memset(&bc, 0, sizeof bc);
        bc.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bc.size = bytes;
        bc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer_(dev, &bc, nullptr, &buf) != VK_SUCCESS) break;
        vkGetBufferMemoryRequirements_(dev, buf, &mr);
        ai.allocationSize = mr.size;
        t = ovk_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (t < 0) break;
        ai.memoryTypeIndex = (uint32_t)t;
        if (vkAllocateMemory_(dev, &ai, nullptr, &bmem) != VK_SUCCESS) break;
        vkBindBufferMemory_(dev, buf, bmem, 0);
        void *map = nullptr;
        if (vkMapMemory_(dev, bmem, 0, bytes, 0, &map) != VK_SUCCESS) break;
        memcpy(map, rgba, (size_t)bytes);
        VkCommandPoolCreateInfo pc;
        memset(&pc, 0, sizeof pc);
        pc.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pc.queueFamilyIndex = H.family;
        if (vkCreateCommandPool_(dev, &pc, nullptr, &pool) != VK_SUCCESS) break;
        VkCommandBufferAllocateInfo ca;
        memset(&ca, 0, sizeof ca);
        ca.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ca.commandPool = pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        VkCommandBuffer cmd;
        if (vkAllocateCommandBuffers_(dev, &ca, &cmd) != VK_SUCCESS) break;
        VkCommandBufferBeginInfo bi;
        memset(&bi, 0, sizeof bi);
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer_(cmd, &bi);
        barrier(cmd, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy cp;
        memset(&cp, 0, sizeof cp);
        cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        cp.imageSubresource.layerCount = 1;
        cp.imageExtent.width = (uint32_t)W;
        cp.imageExtent.height = (uint32_t)H_;
        cp.imageExtent.depth = 1;
        vkCmdCopyBufferToImage_(cmd, buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
        draw(cmd, img, view, (uint32_t)W, (uint32_t)H_, dd);   /* the presenter's path */
        barrier(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        vkCmdCopyImageToBuffer_(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &cp);
        vkEndCommandBuffer_(cmd);
        VkFenceCreateInfo fi;
        memset(&fi, 0, sizeof fi);
        fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (vkCreateFence_(dev, &fi, nullptr, &fence) != VK_SUCCESS) break;
        VkSubmitInfo si;
        memset(&si, 0, sizeof si);
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        H.qlock();
        VkResult r = vkQueueSubmit_((VkQueue)H.queue, 1, &si, fence);
        H.qunlock();
        if (r != VK_SUCCESS) break;
        vkWaitForFences_(dev, 1, &fence, VK_TRUE, 5000000000ull);
        memcpy(out, map, (size_t)bytes);
        ok = true;
    } while (0);
    if (fence) vkDestroyFence_(dev, fence, nullptr);
    if (pool) vkDestroyCommandPool_(dev, pool, nullptr);
    if (view) vkDestroyImageView_(dev, view, nullptr);
    if (buf) vkDestroyBuffer_(dev, buf, nullptr);
    if (bmem) vkFreeMemory_(dev, bmem, nullptr);
    if (img) vkDestroyImage_(dev, img, nullptr);
    if (imem) vkFreeMemory_(dev, imem, nullptr);
    return ok;
}
