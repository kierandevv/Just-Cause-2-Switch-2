// Renderer: carries out the Direct3D layer's requests with Vulkan 1.3.
//
// The game's threads only write commands into a ring; one thread of ours (or, with JC2_GFXTHREAD=0, whoever wrote them)
// carries them out. Data the game hands over is copied into the ring, so it may reuse its memory at once. Creating
// objects is the exception: that happens on the calling thread, with the first contents recorded for the next submission.
//
// Every image stays in the GENERAL layout, with one full memory barrier between passes and copies, so there is no layout
// tracking. Constants are copied into a per-frame area when a draw uses them after a change; their descriptors never change,
// only the offsets do. Sets of textures and samplers are kept and found again by what is in them.
#include "rt.h"
#include "os.h"
#include "d3d10.h"
#include "dock.h"
#include <stdlib.h>
uint32_t rt_width = 1280, rt_height = 720;
// The one place that decides sizes. The game renders at rt_width x rt_height, which it is told is the screen's size: JC2_RENDER=WxH,
// until it asks for another (its own setting). The output is the window or screen: JC2_OUTPUT=WxH, or the rendering size.
// Presenting scales one to the other.
static uint32_t out_width, out_height;
static bool size_from(const char* name, uint32_t& w, uint32_t& h) { const char* e = getenv(name); unsigned a, b; if (!e || sscanf(e, "%ux%u", &a, &b) != 2 || a < 16 || b < 16 || a > 16384 || b > 16384) return false; w = a; h = b; return true; }
static void window_size(uint32_t w, uint32_t h);
__attribute__((constructor)) static void first_size() { size_from("JC2_RENDER", rt_width, rt_height); }
void gfx_sizes(uint32_t& w, uint32_t& h) {
    if (!w) w = rt_width;
    if (!h) h = rt_height;
    rt_width = w; rt_height = h; out_width = w; out_height = h; size_from("JC2_OUTPUT", out_width, out_height); window_size(out_width, out_height);
}
#if __has_include(<vulkan/vulkan.h>)
#include "dxbc.h"
#include "plat.h"
#include "window.h"
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vma/vk_mem_alloc.h>
#include <dirent.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

// ---- the window system: all there is of it ----
// Without an instance: gives Vulkan's entry point and the instance extensions to ask for. With one: makes the surface.
// w, h: sets the output size when not 0, and gives the present one.
static bool gfx_surface(VkInstance inst, PFN_vkGetInstanceProcAddr& get, std::vector<const char*>& extensions, VkSurfaceKHR* surface, uint32_t& w, uint32_t& h) {
    if (w && h) plat_resize(w, h);
    plat_size(w, h); if (surface) return plat_vk_surface(inst, surface);
    get = (PFN_vkGetInstanceProcAddr)plat_vk_loader(); extensions = plat_vk_extensions(); return get;
}
static const size_t STACK = 8 << 20;                             // for the threads here: a driver's shader compiler nests deeply
#ifdef _WIN32                                                   // the driver may send our window a message and wait for the answer
extern "C" __declspec(dllimport) int __stdcall PeekMessageW(void*, void*, unsigned, unsigned, unsigned);
static void answer_messages() { alignas(8) char m[64]; PeekMessageW(m, nullptr, 0, 0, 0x40 << 16); }                       // PM_QS_SENDMESSAGE: takes none of the game's
#else
static void answer_messages() {}
#endif
static void window_size(uint32_t w, uint32_t h) { PFN_vkGetInstanceProcAddr g; std::vector<const char*> e; gfx_surface(nullptr, g, e, nullptr, w, h); }

#define VK_GLOBAL(X) X(vkCreateInstance)
#define VK_INSTANCE(X) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFeatures2) X(vkEnumerateDeviceExtensionProperties) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkCreateDebugUtilsMessengerEXT)
#define VK_DEVICE(X) X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandPool) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueuePresentKHR) X(vkDeviceWaitIdle) \
    X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkCreateSemaphore) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateBufferView) X(vkDestroyBufferView) X(vkCreateSampler) X(vkDestroySampler) X(vkCreateShaderModule) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines) \
    X(vkCreatePipelineCache) X(vkGetPipelineCacheData) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCmdPipelineBarrier) X(vkCmdPipelineBarrier2) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference) \
    X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) X(vkCmdResolveImage) X(vkCmdBlitImage) X(vkCmdClearColorImage) X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults)
#define X(n) static PFN_##n n;
VK_GLOBAL(X) VK_INSTANCE(X) VK_DEVICE(X)
#undef X
#define VK(call) do { VkResult r_ = call; if (r_ < 0) fail(#call, r_); } while (0)
#ifdef __SWITCH2__
static std::atomic<int> starting{1};                            // until the third frame each step is told in any case: the console ends a program that faults without a word
#else
static std::atomic<int> starting{0};
#endif
static bool steps_on() { static const bool on = getenv("JC2_STEPS") && atoi(getenv("JC2_STEPS")); return on || starting; }      // read at first use: on the console main() sets it
static bool left_out(const char* what) { return getenv(what) != nullptr; }
     // for finding faults: a line before and after each step with graphics memory
#define STEP(...) do { if (steps_on()) rt_log(__VA_ARGS__); } while (0)
[[noreturn]] static void fail(const char* what, int r) { rt_log("STOP: Vulkan: %.80s returned %d", what, r); fflush(0); os_exit(5); }
typedef std::chrono::steady_clock Clock;
static double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static uint64_t hash(const void* p, size_t n) { uint64_t h = 0x9e3779b97f4a7c15ull ^ n, v; auto* b = (const uint8_t*)p; for (; n >= 8; n -= 8, b += 8) memcpy(&v, b, 8), h = (h ^ v) * 0xff51afd7ed558ccdull, h ^= h >> 32; if (n) v = 0, memcpy(&v, b, n), h = (h ^ v) * 0xff51afd7ed558ccdull, h ^= h >> 32; return h; }

static VkInstance inst; static VkPhysicalDevice phys; static VkDevice dev; static VkQueue queue; static uint32_t family; static VmaAllocator vma; static VkSurfaceKHR surface; static VkPhysicalDeviceProperties gpu;
static bool has_d24, null_ok; static float max_aniso = 1; static VkPhysicalDeviceFeatures can; static bool can_mirror_clamp;
static uint32_t cb_align = 256, cb_dynamic = 8;                 // how many constant buffers may have their offset set by the draw

// ---- memory the CPU writes and the GPU reads ----
static std::atomic<uint32_t> last_id{0};
struct Slice { VkBuffer buf; VkDeviceSize off; uint8_t* p; uint32_t id; };          // id: of the whole buffer
struct Chunks {
    struct Chunk { VkBuffer buf; VmaAllocation mem; uint8_t* p; VkDeviceSize size, used; uint32_t id; };
    std::vector<Chunk> v; size_t at = 0; VkDeviceSize unit = 8 << 20, total = 0;
    Slice get(VkDeviceSize n, VkDeviceSize align = 256) {
        for (;; at++) {
            if (at == v.size()) {
                Chunk c{}; c.size = std::max(n, unit); c.id = ++last_id;
                VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, c.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
                VmaAllocationCreateInfo a{VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, VMA_MEMORY_USAGE_AUTO, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT}; VmaAllocationInfo i;
                VK(vmaCreateBuffer(vma, &b, &a, &c.buf, &c.mem, &i)); c.p = (uint8_t*)i.pMappedData; v.push_back(c);
            }
            Chunk& c = v[at]; VkDeviceSize o = (c.used + align - 1) & ~(align - 1);
            if (o + n <= c.size) { c.used = o + n; total += n; return {c.buf, o, c.p + o, c.id}; }
        }
    }
    void reset() {                                              // after a burst of loading, give most of it back
        for (; v.size() > 4; v.pop_back()) vmaDestroyBuffer(vma, v.back().buf, v.back().mem);
        while (!v.empty() && v.back().size > unit) vmaDestroyBuffer(vma, v.back().buf, v.back().mem), v.pop_back();
        for (auto& c : v) c.used = 0;
        at = 0; total = 0;
    }
};
// Vertices and indices the game rewrites: a new block for each version, sizes in powers of two, used again once the GPU is done
struct Block { Slice s; uint32_t size_class; };
static std::vector<Block> free_blocks[32]; static Chunks block_memory;
static Block new_block(uint32_t n) {
    uint32_t c = 8; while (1ull << c < n) c++;
    if (free_blocks[c].empty()) return {block_memory.get(1ull << c), c};
    Block b = free_blocks[c].back(); free_blocks[c].pop_back(); return b;
}

// ---- per-object state ----
struct Shader { uint32_t id = 0; uint64_t code_hash = 0; VkShaderModule mod = nullptr, dual = nullptr; ShaderInfo sh; std::vector<uint8_t> code; };       // one for each distinct code, kept for good. dual: for blending with two sources
struct Gpu {
    uint32_t id = ++last_id; VmaAllocation mem = nullptr;       // id: equal for states with equal descriptions
    VkBuffer buf = nullptr; bool streamed = false, constant = false, dirty = true; uint32_t slice_len = 0; uint64_t slice_frame = 0; Slice slice{}; Block block{};       // buffers. streamed: the game rewrites it
    std::vector<uint8_t> shadow;                                // contents of a constant or staging resource as last written
    VkImage img = nullptr; VkFormat fmt = VK_FORMAT_UNDEFINED; VkImageAspectFlags aspect = 0;                                                    // textures
    VkImageView view = nullptr; VkBufferView bview = nullptr; uint32_t w = 0, h = 0, layers = 1; VkFormat vfmt = VK_FORMAT_UNDEFINED; uint32_t samples = 1;       // views
    VkSampler samp = nullptr; Shader* shader = nullptr;
    VkBuffer back = nullptr; VmaAllocation back_mem = nullptr; void* host = nullptr;                                                              // staging resources: what the GPU wrote
};
static Gpu* g(D3dObj* o) { return o ? (Gpu*)o->gpu : nullptr; }

// ---- frames ----
struct Uploads { VkCommandPool pool; VkCommandBuffer cb; Chunks mem; };             // first contents of new objects; goes before the frame's own commands
struct Frame { VkCommandPool pool; VkCommandBuffer cmd; VkFence fence; VkSemaphore ready; Chunks mem, constants; Uploads* up = nullptr; std::vector<D3dObj*> dead; std::vector<Block> blocks; bool used = false; uint32_t draws = 0; };
static Frame frames[2]; static uint64_t frame_no = 1; static Frame* fr; static bool rendering; static uint32_t touched; // touched: T_ bits, what the next draw must look at again
static std::mutex up_mx; static Uploads* up; static std::vector<Uploads*> up_free;                                   // under up_mx
static VkQueryPool stamps; static double gpu_ms, gpu_worst, gpu_last;        // time the GPU took, for the log: two stamps a frame, null when it cannot
static VkCommandBuffer cmd() { return fr->cmd; }
// JC2_PASSES=n, for finding what costs time: every nth frame is listed in the log, pass by pass and copy by copy, with the GPU's time for each
static VkQueryPool step_stamps; static std::vector<std::string> step_text; static const uint32_t STEP_MAX = 512; static uint32_t draws; static bool step_listing;
static std::string name_of(D3dObj* o) {                         // a texture or a view of one
    if (!o || !o->gpu) return "-";
    D3dObj* t = o->parent ? o->parent : o; char b[80]; snprintf(b, sizeof b, "#%u %ux%u f%u%s", g(t)->id, t->d(0), t->height(), t->format(), g(t)->samples > 1 ? " ms" : ""); std::string r = b;
    if (o != t && o->desc.size() >= 12 && !o->whole && (o->d(1) > 4 || o->d(2))) { snprintf(b, sizeof b, " [%u %u %u]", o->d(1), o->d(2), o->desc.size() >= 16 ? o->d(3) : 0); r += b; }
    return r;
}
static void show_steps() {                                      // of the frame that has just been waited for
    uint32_t n = step_text.size(); if (!n) return;
    std::vector<uint64_t> t(n); vkGetQueryPoolResults(dev, step_stamps, 0, n, 8 * n, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT); double k = gpu.limits.timestampPeriod / 1e6;
    for (uint32_t i = 0; i < n; i++) rt_log("pass %3u %7.3f ms %s", i, i + 1 < n ? (t[i + 1] - t[i]) * k : 0, step_text[i].c_str());
    step_text.clear(); step_listing = false;
}
static void note(const char* f, ...) {
    if (!step_listing || step_text.size() >= STEP_MAX) return;
    char b[400]; int n = snprintf(b, 32, "after %u draws: ", draws); va_list v; va_start(v, f); vsnprintf(b + n, sizeof b - n, f, v); va_end(v); vkCmdWriteTimestamp(cmd(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, step_stamps, step_text.size()); step_text.push_back(b);
}

static void barrier(VkCommandBuffer c) {
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, 0, 0, 0);
}
static bool settled;                                            // nothing has been written since the last barrier in the frame's commands
static bool off(const char* name) { const char* e = getenv(name); return e && !atoi(e); }                              // for comparing: JC2_x=0 does without
static void end_pass() { if (rendering) vkCmdEndRendering(cmd()), rendering = false; }
static void all_done() { barrier(cmd()); settled = true; }      // after a copy
static void pass_done() {                                       // between passes: only what passes write, for only what draws read, so that the driver's other caches stay as they are
    static const bool plain = off("JC2_EXACT"); end_pass(); if (settled) return;
    settled = true; if (plain) return barrier(cmd());
    const VkPipelineStageFlags2 out = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT; const VkAccessFlags2 wr = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, 0, out, wr, out | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, wr | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}; d.memoryBarrierCount = 1; d.pMemoryBarriers = &b; vkCmdPipelineBarrier2(cmd(), &d);
}
static void clear_now();
static void between() { clear_now(); end_pass(); if (!settled) barrier(cmd()); settled = false; }                     // before anything that is not a draw; all_done() after it
static void begin(VkCommandPool pool, VkCommandBuffer c) { VK(vkResetCommandPool(dev, pool, 0)); VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; VK(vkBeginCommandBuffer(c, &b)); }
static void new_commands(VkCommandPool& pool, VkCommandBuffer& c) {
    VkCommandPoolCreateInfo p{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, 0, family}; VK(vkCreateCommandPool(dev, &p, 0, &pool));
    VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1}; VK(vkAllocateCommandBuffers(dev, &a, &c));
}
static Uploads& uploads() { if (!up) { if (up_free.empty()) up = new Uploads{}, new_commands(up->pool, up->cb); else up = up_free.back(), up_free.pop_back(); begin(up->pool, up->cb); } return *up; }       // under up_mx
static void open_frame() {
    if (frame_no > 3) starting = 0;
    fr = &frames[frame_no % 2];
    if (fr->used) VK(vkWaitForFences(dev, 1, &fr->fence, 1, ~0ull));
    if (fr->up) STEP("contents arrived");
    uint32_t q = (uint32_t)(fr - frames) * 2; uint64_t w[2];
    if (stamps && fr->used && vkGetQueryPoolResults(dev, stamps, q, 2, sizeof w, w, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && w[1] > w[0]) { double ms = (w[1] - w[0]) * (double)gpu.limits.timestampPeriod / 1e6; gpu_ms += ms; gpu_last = ms; gpu_worst = std::max(gpu_worst, ms); if (fr->draws > 300) rt_gpu_time(ms); }
    if (fr->up) { std::lock_guard l(up_mx); fr->up->mem.reset(); up_free.push_back(fr->up); fr->up = nullptr; }
    for (auto& b : fr->blocks) free_blocks[b.size_class].push_back(b);
    if (!fr->dead.empty()) STEP("destroying %u objects", (uint32_t)fr->dead.size());
    for (D3dObj* d : fr->dead) {
        if (Gpu* o = g(d)) {
            if (o->view) vkDestroyImageView(dev, o->view, 0);
            if (o->bview) vkDestroyBufferView(dev, o->bview, 0);
            if (o->samp) vkDestroySampler(dev, o->samp, 0);
            if (o->img) vmaDestroyImage(vma, o->img, o->mem); else if (o->buf) vmaDestroyBuffer(vma, o->buf, o->mem);
            if (o->back) vmaDestroyBuffer(vma, o->back, o->back_mem);
            if (o->block.s.buf) free_blocks[o->block.size_class].push_back(o->block);
            delete o;
        }
        delete d;
    }
    if (!fr->dead.empty()) STEP("destroyed");
    fr->dead.clear(); fr->blocks.clear(); fr->mem.reset(); fr->constants.reset();
    begin(fr->pool, fr->cmd); if (stamps) vkCmdResetQueryPool(fr->cmd, stamps, q, 2), vkCmdWriteTimestamp(fr->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, stamps, q);
    static const int list = getenv("JC2_PASSES") ? std::max(1, atoi(getenv("JC2_PASSES"))) : 0; if (list) {
        if (step_listing) { VK(vkDeviceWaitIdle(dev)); show_steps(); }
        if (!step_stamps) { VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP, STEP_MAX}; VK(vkCreateQueryPool(dev, &qi, 0, &step_stamps)); }
        if (frame_no % list == 0) vkCmdResetQueryPool(fr->cmd, step_stamps, 0, STEP_MAX), step_listing = true, note("start");
    }
    all_done(); touched = ~0u;
}
static void submit(VkSemaphore wait, VkSemaphore done) {
    clear_now(); end_pass(); barrier(fr->cmd); note("end"); if (stamps) vkCmdWriteTimestamp(fr->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, stamps, (uint32_t)(fr - frames) * 2 + 1);
    VK(vkEndCommandBuffer(fr->cmd)); { std::lock_guard l(up_mx); fr->up = up; up = nullptr; }
    VkCommandBuffer c[2]; uint32_t n = 0; if (fr->up) { barrier(fr->up->cb); VK(vkEndCommandBuffer(fr->up->cb)); c[n++] = fr->up->cb; }
    c[n++] = fr->cmd; VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo i{VK_STRUCTURE_TYPE_SUBMIT_INFO, 0, wait ? 1u : 0u, &wait, &st, n, c, done ? 1u : 0u, &done};
    STEP("frame %llu: handing over", (unsigned long long)frame_no); if (fr->up) STEP("handing over %u KB of contents, frame %llu", (uint32_t)(fr->up->mem.total >> 10), (unsigned long long)frame_no);
    VK(vkResetFences(dev, 1, &fr->fence)); VK(vkQueueSubmit(queue, 1, &i, fr->fence)); STEP("handed over"); fr->used = true; frame_no++;
}
static void finish() { Frame* f = fr; submit(nullptr, nullptr); VK(vkWaitForFences(dev, 1, &f->fence, 1, ~0ull)); open_frame(); }    // everything asked for so far has happened
static Slice upload(VkDeviceSize n) { return fr->mem.get(n); }

// ---- formats ----
static bool is_depth(uint32_t f) { return f == 19 || f == 20 || f == 40 || f == 44 || f == 45 || f == 55; }
static VkFormat depth_format(uint32_t f) { return f >= 19 && f <= 22 ? VK_FORMAT_D32_SFLOAT_S8_UINT : f >= 44 && f <= 47 ? has_d24 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT : f >= 53 && f <= 59 ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT; }
static VkFormat format(uint32_t f) {
#define V(n) VK_FORMAT_##n
    static const VkFormat T[100] = {V(UNDEFINED),
        V(R32G32B32A32_SFLOAT), V(R32G32B32A32_SFLOAT), V(R32G32B32A32_UINT), V(R32G32B32A32_SINT), V(R32G32B32_SFLOAT), V(R32G32B32_SFLOAT), V(R32G32B32_UINT), V(R32G32B32_SINT),
        V(R16G16B16A16_SFLOAT), V(R16G16B16A16_SFLOAT), V(R16G16B16A16_UNORM), V(R16G16B16A16_UINT), V(R16G16B16A16_SNORM), V(R16G16B16A16_SINT), V(R32G32_SFLOAT), V(R32G32_SFLOAT), V(R32G32_UINT), V(R32G32_SINT),
        V(D32_SFLOAT_S8_UINT), V(D32_SFLOAT_S8_UINT), V(D32_SFLOAT_S8_UINT), V(D32_SFLOAT_S8_UINT), V(A2B10G10R10_UNORM_PACK32), V(A2B10G10R10_UNORM_PACK32), V(A2B10G10R10_UINT_PACK32), V(B10G11R11_UFLOAT_PACK32),
        V(R8G8B8A8_UNORM), V(R8G8B8A8_UNORM), V(R8G8B8A8_SRGB), V(R8G8B8A8_UINT), V(R8G8B8A8_SNORM), V(R8G8B8A8_SINT), V(R16G16_SFLOAT), V(R16G16_SFLOAT), V(R16G16_UNORM), V(R16G16_UINT), V(R16G16_SNORM), V(R16G16_SINT),
        V(R32_SFLOAT), V(D32_SFLOAT), V(R32_SFLOAT), V(R32_UINT), V(R32_SINT), V(UNDEFINED), V(UNDEFINED), V(UNDEFINED), V(UNDEFINED), V(R8G8_UNORM), V(R8G8_UNORM), V(R8G8_UINT), V(R8G8_SNORM), V(R8G8_SINT),
        V(R16_SFLOAT), V(R16_SFLOAT), V(D16_UNORM), V(R16_UNORM), V(R16_UINT), V(R16_SNORM), V(R16_SINT), V(R8_UNORM), V(R8_UNORM), V(R8_UINT), V(R8_SNORM), V(R8_SINT), V(R8_UNORM), V(UNDEFINED), V(E5B9G9R9_UFLOAT_PACK32),
        V(G8B8G8R8_422_UNORM), V(B8G8R8G8_422_UNORM), V(BC1_RGBA_UNORM_BLOCK), V(BC1_RGBA_UNORM_BLOCK), V(BC1_RGBA_SRGB_BLOCK), V(BC2_UNORM_BLOCK), V(BC2_UNORM_BLOCK), V(BC2_SRGB_BLOCK), V(BC3_UNORM_BLOCK), V(BC3_UNORM_BLOCK), V(BC3_SRGB_BLOCK),
        V(BC4_UNORM_BLOCK), V(BC4_UNORM_BLOCK), V(BC4_SNORM_BLOCK), V(BC5_UNORM_BLOCK), V(BC5_UNORM_BLOCK), V(BC5_SNORM_BLOCK), V(R5G6B5_UNORM_PACK16), V(A1R5G5B5_UNORM_PACK16), V(B8G8R8A8_UNORM), V(B8G8R8A8_UNORM)};
#undef V
    VkFormat r = f < 100 ? T[f] : VK_FORMAT_UNDEFINED; if (f && !r) rt_log("gfx: no Vulkan format for %u", f);
    return r;
}

// ---- resources ----
static uint32_t mip(uint32_t v, uint32_t m) { return std::max(1u, v >> m); }
static VkBuffer new_buffer(VkDeviceSize n, VkBufferUsageFlags use, bool host, VmaAllocation& mem, void** p = nullptr) {
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, std::max<VkDeviceSize>(n, 16), use}; VkBuffer r;
    VmaAllocationCreateInfo a{host ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT : 0u, VMA_MEMORY_USAGE_AUTO, host ? (VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0u}; VmaAllocationInfo i;
    VK(vmaCreateBuffer(vma, &b, &a, &r, &mem, &i)); if (p) *p = i.pMappedData;
    return r;
}
static VkImageSubresourceLayers layers(D3dObj* o, uint32_t sub, VkImageAspectFlags a = 0) { return {a ? a : g(o)->aspect, sub % o->mips(), sub / o->mips(), 1}; }
// (Part of) a subresource as rows: where it is, how big, and copying it together from guest memory
struct Rows { VkOffset3D at; VkExtent3D e; uint32_t row, rows; size_t bytes() const { return (size_t)row * rows * e.depth; } };
static bool rows_of(D3dObj* o, uint32_t sub, const uint32_t* box, Rows& r) {
    Sub l = d3d_sub(o, sub); uint32_t f = o->format(), blk = d3d_format(f).block; r.at = {}; r.e = {l.w, l.h, l.d};
    if (box) { r.at = {(int)box[0], (int)box[1], (int)box[2]}; r.e = {box[3] - box[0], box[4] - box[1], box[5] - box[2]}; if (box[3] <= box[0] || box[4] <= box[1] || box[5] <= box[2]) return false; }
    r.row = d3d_pitch(f, r.e.width); r.rows = (r.e.height + blk - 1) / blk; return true;
}
static void pack(uint8_t* to, const Rows& r, SubData d) {
    if (!d.pitch) d.pitch = r.row;
    if (!d.slice) d.slice = d.pitch * r.rows;
    for (uint32_t z = 0; z < r.e.depth; z++) for (uint32_t y = 0; y < r.rows; y++) memcpy(to + (size_t)r.row * (z * r.rows + y), G(d.data + z * d.slice + y * d.pitch), r.row);
}
static void fill(VkCommandBuffer c, D3dObj* o, uint32_t sub, const Rows& r, const Slice& s) { VkBufferImageCopy b{s.off, 0, 0, layers(o, sub), r.at, r.e}; vkCmdCopyBufferToImage(c, s.buf, g(o)->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b); }
static bool fillable(D3dObj* o) { if (g(o)->aspect == VK_IMAGE_ASPECT_COLOR_BIT) return true; rt_log("gfx: depth texture filled by the game: ignored"); return false; }
static size_t guest_bytes(D3dObj* o) { if (o->bytes) return o->bytes; Sub l = d3d_sub(o, o->mips() * o->layers() - 1); return l.offset + (size_t)l.slice * l.d; }     // of its guest copy
static void make_staging(D3dObj* o) { Gpu* t = g(o); t->back = new_buffer(guest_bytes(o), VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, t->back_mem, &t->host); }
static void make_texture(D3dObj* o, const SubData* init) {
    Gpu* t = g(o); uint32_t f = o->format(), bind = o->is("ID3D10Texture2D") ? o->d(8) : o->is("ID3D10Texture3D") ? o->d(6) : o->d(5), misc = o->is("ID3D10Texture2D") ? o->d(10) : 0, usage = o->is("ID3D10Texture2D") ? o->d(7) : o->is("ID3D10Texture3D") ? o->d(5) : o->d(4);
    bool depth = (bind & 0x40) || is_depth(f); t->fmt = depth ? depth_format(f) : format(f); t->samples = o->is("ID3D10Texture2D") ? std::max(1u, o->d(5)) : 1;
    t->aspect = !depth ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT | (t->fmt == VK_FORMAT_D24_UNORM_S8_UINT || t->fmt == VK_FORMAT_D32_SFLOAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    STEP("texture: %ux%ux%u format %u, %u mips, %u layers, usage %u, bind %x, data %d", o->d(0), o->height(), o->depth(), f, o->mips(), o->layers(), usage, bind, init != nullptr);
    static const bool none = left_out("JC2_NOTEX"); if (none && init && usage == 1) return;      // for finding faults: reads as black
    if (usage == 3) return make_staging(o);                     // the CPU's copy, filled from the GPU through one buffer
    // The Switch 2's driver keeps its table for rejecting hidden pixels in blocks (ZCULL) only for depth images that nothing but drawing can write to. The game never copies into one.
    static const bool cull = !off("JC2_ZCULL");
    VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; i.imageType = o->is("ID3D10Texture3D") ? VK_IMAGE_TYPE_3D : o->is("ID3D10Texture1D") ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D;
    i.flags = (misc & 4 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0) | (depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT); i.format = t->fmt; i.extent = {o->d(0), o->height(), o->depth()}; i.mipLevels = o->mips(); i.arrayLayers = o->layers(); i.samples = (VkSampleCountFlagBits)t->samples;
    i.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | (depth && cull ? 0 : VK_IMAGE_USAGE_TRANSFER_DST_BIT) | VK_IMAGE_USAGE_SAMPLED_BIT | (bind & 0x20 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0) | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0);
    VmaAllocationCreateInfo a{0, VMA_MEMORY_USAGE_AUTO}; VK(vmaCreateImage(vma, &i, &a, &t->img, &t->mem, 0)); STEP("texture made");
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, t->img, {t->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    std::lock_guard l(up_mx); Uploads& u = uploads(); vkCmdPipelineBarrier(u.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &b);
    static const bool empty = getenv("JC2_NOFILL");             // for finding faults
    if (init && !empty && fillable(o)) for (uint32_t k = 0; k < o->mips() * o->layers(); k++) { Rows r; rows_of(o, k, nullptr, r); Slice s = u.mem.get(r.bytes()); pack(s.p, r, init[k]); fill(u.cb, o, k, r, s); }
    STEP("texture filled");
}
static void make_view(D3dObj* o) {
    Gpu *v = g(o), *t = g(o->parent); D3dObj* r = o->parent; if (!r || !t) return;
    bool srv = o->is("ID3D10ShaderResourceView"); uint32_t f = o->d(0), dim = o->whole ? 0 : o->d(1), m = 0, nm = 1, first = 0, n = 1;
    if (r->is("ID3D10Buffer")) {
        if (!srv) return rt_log("gfx: a buffer as render target is not supported");
        FormatInfo i = d3d_format(f); VkBufferViewCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, 0, 0, t->buf, format(f), (VkDeviceSize)o->d(2) * i.bytes, (VkDeviceSize)o->d(3) * i.bytes};
        if (t->buf) VK(vkCreateBufferView(dev, &b, 0, &v->bview)); else rt_log("gfx: view of a dynamic buffer is not supported");
        return;
    }
    if (!t->img) return rt_log("gfx: view of a staging texture");
    if (!f) f = r->format();
    bool is3d = r->is("ID3D10Texture3D"), cube = false, array = false;
    if (o->whole) { nm = srv ? r->mips() : 1; n = r->layers(); cube = srv && r->is("ID3D10Texture2D") && (r->d(10) & 4); array = !cube && n > 1; }
    else if (srv) { cube = dim == 9; array = dim == 3 || dim == 5 || dim == 7; if (dim == 7) first = o->d(2), n = o->d(3); else if (dim != 6) { m = o->d(2); nm = o->d(3); if (array) first = o->d(4), n = o->d(5); } if (cube) n = 6; if (nm == ~0u) nm = r->mips() - m; }
    else { bool ds = o->is("ID3D10DepthStencilView"); int d = ds ? dim + 1 : dim; array = d == 3 || d == 5 || d == 7; if (d == 7) first = o->d(2), n = o->d(3); else if (d != 6) { m = o->d(2); if (array) first = o->d(3), n = o->d(4); } if (is3d) n = 1; }
    n = std::min(n, r->layers() - std::min(first, r->layers())); if (is3d) n = 1;
    VkImageViewCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; i.image = t->img; i.viewType = is3d ? VK_IMAGE_VIEW_TYPE_3D : cube ? VK_IMAGE_VIEW_TYPE_CUBE : r->is("ID3D10Texture1D") ? array ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D : array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    bool color = t->aspect == VK_IMAGE_ASPECT_COLOR_BIT; i.format = v->vfmt = color ? format(f) : t->fmt; if (f == 65) i.components = {VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_R};
    i.subresourceRange = {!color && srv ? f == 47 || f == 22 ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT : t->aspect, m, nm, first, n};
    STEP("view"); VK(vkCreateImageView(dev, &i, 0, &v->view)); STEP("view made"); v->w = mip(r->d(0), m); v->h = mip(r->height(), m); v->layers = n; v->samples = t->samples;
}
static void make_sampler(D3dObj* o) {
    uint32_t f = o->d(0); auto F = [&](int k) { float x; memcpy(&x, &o->desc[4 * k], 4); return x; };
    static const VkSamplerAddressMode A[6] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE};
    auto mode = [&](int k) { VkSamplerAddressMode m = A[std::min(o->d(k), 5u)]; return m == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE && !can_mirror_clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : m; };
    VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; bool aniso = (f & 0x7f) == 0x55;
    i.minFilter = f >> 4 & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; i.magFilter = f >> 2 & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; i.mipmapMode = f & 1 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    i.addressModeU = mode(1); i.addressModeV = mode(2); i.addressModeW = mode(3); i.mipLodBias = F(4); i.anisotropyEnable = aniso && max_aniso > 1; i.maxAnisotropy = std::clamp((float)o->d(5), 1.f, max_aniso);
    i.compareEnable = f >> 7 & 1; i.compareOp = (VkCompareOp)(std::clamp(o->d(6), 1u, 8u) - 1); i.minLod = std::max(0.f, F(11)); i.maxLod = std::max(i.minLod, F(12));
    i.borderColor = F(10) < .5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK : F(7) < .5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    VK(vkCreateSampler(dev, &i, 0, &g(o)->samp));
}
// Shaders and states with equal contents share one id, so that pipelines are found again however often the game makes them
static std::mutex pipe_mx; static std::unordered_map<uint64_t, Shader*> shaders;         // under pipe_mx, as all that has to do with making pipelines
static void shader_ready(Shader* s);
static VkShaderModule module(const std::vector<uint8_t>& code, ShaderInfo& sh) {
    std::vector<uint32_t> w; std::string e; if (!dxbc_to_spirv(code.data(), code.size(), sh, w, e)) return rt_log("gfx: shader not translated: %s", e.c_str()), VkShaderModule();
    VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, 4 * w.size(), w.data()}; VkShaderModule m; VK(vkCreateShaderModule(dev, &i, 0, &m)); return m;
}
static Shader* shader_of(const std::vector<uint8_t>& code);
static Shader* make_shader(D3dObj* o) {
    if (getenv("JC2_STATES")) { static std::atomic<int> n; if (FILE* f = fopen((rt_user + "/shader_" + std::to_string(n++) + ".dxbc").c_str(), "wb")) fwrite(o->code.data(), 1, o->code.size(), f), fclose(f); }     // for tools/shaders.py
    return shader_of(o->code);
}
static Shader* shader_of(const std::vector<uint8_t>& code) {
    uint64_t h = hash(code.data(), code.size()); { std::lock_guard l(pipe_mx); auto i = shaders.find(h); if (i != shaders.end()) return i->second; }
    Shader* s = new Shader; s->code_hash = h; s->code = code; s->id = ++last_id; s->mod = module(s->code, s->sh); if (!s->mod) { delete s; return nullptr; }
    std::lock_guard l(pipe_mx); auto [i, fresh] = shaders.try_emplace(h, s); if (fresh) shader_ready(s); return i->second;
}
static uint32_t state_id(D3dObj* o) {
    std::string k = o->iface; k.append((const char*)o->desc.data(), o->desc.size()); for (auto& e : o->elements) { uint32_t v[6] = {e.index, e.format, e.slot, e.offset, e.per_instance, e.step}; k += e.semantic; k += '/'; k.append((const char*)v, 24); }
    static std::map<std::string, uint32_t> ids; std::lock_guard l(pipe_mx); uint32_t& r = ids[k]; if (!r) r = ++last_id; return r;
}
static void submit_soon();
void gfx_created(D3dObj* o, const SubData* init) {
    if (!dev) return;
    Gpu* t = new Gpu; o->gpu = t; bool much = false;
    if (o->is("ID3D10Buffer")) {
        if (o->d(1) == 3) make_staging(o);
        else if (o->d(1) == 2 || (o->d(2) & 4)) {               // dynamic, or constants
            t->streamed = true; t->constant = o->d(2) & 4; if (t->constant || init) { t->shadow.resize(o->bytes); if (init) memcpy(t->shadow.data(), G(init->data), o->bytes); }
            if (o->d(1) == 2 && init) if (uint32_t p = d3d_backing(o)) memcpy(G(p), G(init->data), o->bytes);
        } else {
            t->buf = new_buffer(o->bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT, false, t->mem);
            if (init && o->bytes) { std::lock_guard l(up_mx); Uploads& u = uploads(); Slice s = u.mem.get(o->bytes); memcpy(s.p, G(init->data), o->bytes); VkBufferCopy c{s.off, 0, o->bytes}; vkCmdCopyBuffer(u.cb, s.buf, t->buf, 1, &c); }
        }
    } else if (!strncmp(o->iface, "ID3D10Texture", 13)) make_texture(o, init);
    else if (o->is("ID3D10ShaderResourceView") || o->is("ID3D10RenderTargetView") || o->is("ID3D10DepthStencilView")) make_view(o);
    else if (o->is("ID3D10SamplerState")) make_sampler(o);
    else if (!o->code.empty()) t->shader = make_shader(o);
    else t->id = state_id(o);
    if (init) { std::lock_guard l(up_mx); if (up && up->mem.total > 96 << 20) much = true, up->mem.total = 0; }
    if (much) submit_soon();                                    // a long load without a frame: hand it over in parts
}

// ---- what the worker does with buffers and textures (from here on, unless said otherwise, only the worker runs) ----
enum { T_VB = 1, T_IB = 2, T_PROGRAM = 4, T_PIPE = 8, T_CONSTANTS = 16, T_VIEWS = 32, T_TARGETS = 64, T_VIEWPORT = 128, T_SCISSOR = 256, T_FACTOR = 512, T_STENCIL = 1024 };
static void do_write(D3dObj* o, uint32_t at, uint32_t n, const uint8_t* p) {
    Gpu* t = g(o); if (!t || at >= o->bytes) return;
    n = std::min(n, o->bytes - at);
    if (t->back) { t->shadow.resize(o->bytes); memcpy(t->shadow.data() + at, p, n); return; }                              // staging, about to be copied from
    if (t->constant) { memcpy(t->shadow.data() + at, p, n); t->dirty = true; touched |= T_CONSTANTS; return; }
    if (t->streamed) {                                                                                                    // always all of it
        if (t->block.s.buf) fr->blocks.push_back(t->block);
        t->block = new_block(o->bytes); memcpy(t->block.s.p + at, p, n); touched |= T_VB | T_IB; return;
    }
    if (step_listing) note("write buffer #%u, %u bytes", t->id, n);
    Slice s = upload(n); memcpy(s.p, p, n); between(); VkBufferCopy c{s.off, at, n}; vkCmdCopyBuffer(cmd(), s.buf, t->buf, 1, &c); all_done();
}
static void do_fill(D3dObj* o, uint32_t sub, const Rows& r, const uint8_t* p) { if (!g(o)->img || !fillable(o)) return; Slice s = upload(r.bytes()); memcpy(s.p, p, r.bytes()); if (step_listing) note("fill %s", name_of(o).c_str()); between(); fill(cmd(), o, sub, r, s); all_done(); }
static void do_shadow(D3dObj* o, const uint8_t* p, size_t n) { if (Gpu* t = g(o); t && t->back) t->shadow.assign(p, p + n); }   // a staging texture, whole
static Slice contents(D3dObj* o) {                              // where a buffer's present contents are, for drawing or copying from it
    Gpu* t = g(o);
    if (t->back || t->constant) { if (t->shadow.empty()) return {t->back, 0, nullptr, 0}; Slice s = upload(t->shadow.size()); memcpy(s.p, t->shadow.data(), t->shadow.size()); return s; }
    if (!t->streamed) return {t->buf, 0, nullptr, 0};
    if (!t->block.s.buf) { t->block = new_block(o->bytes); if (t->shadow.empty()) memset(t->block.s.p, 0, o->bytes); else memcpy(t->block.s.p, t->shadow.data(), o->bytes), t->shadow = {}; }
    return t->block.s;
}
static void do_copy(D3dObj* a, uint32_t as, const uint32_t at[3], D3dObj* b, uint32_t bs, const uint32_t* box) {
    Gpu *x = g(a), *y = g(b); if (!x || !y) return;
    if (a->is("ID3D10Buffer")) {
        uint32_t o = box ? box[0] : 0, n = (box ? box[3] : b->bytes) - o; if (at[0] >= a->bytes) return;
        n = std::min(n, a->bytes - at[0]);
        if (x->constant && y->constant) { memmove(x->shadow.data() + at[0], y->shadow.data() + o, n); x->dirty = true; touched |= T_CONSTANTS; return; }
        if (x->streamed) return rt_log("gfx: GPU copy into a dynamic buffer: ignored");
        Slice f = contents(b); if (x->back) x->shadow.clear();
        between(); VkBufferCopy c{f.off + o, at[0], n}; vkCmdCopyBuffer(cmd(), f.buf, x->back ? x->back : x->buf, 1, &c); return all_done();
    }
    Sub l = d3d_sub(b, bs); VkOffset3D from{}; VkExtent3D e{l.w, l.h, l.d}; if (box) from = {(int)box[0], (int)box[1], (int)box[2]}, e = {box[3] - box[0], box[4] - box[1], box[5] - box[2]};
    VkOffset3D to{(int)at[0], (int)at[1], (int)at[2]}; FormatInfo fi = d3d_format(a->format());
    if (x->img && x->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { static int told; if (told++ < 5) rt_log("gfx: copy into a depth texture: it needs JC2_ZCULL=0"); }
    auto place = [&](D3dObj* o, uint32_t sub, VkOffset3D p, VkDeviceSize base) { Sub q = d3d_sub(o, sub); return VkBufferImageCopy{base + q.offset + p.z * q.slice + p.y / fi.block * q.pitch + p.x / fi.block * fi.bytes, q.pitch / fi.bytes * fi.block, 0, {}, {}, e}; };
    if (step_listing) note("copy %s <- %s, %ux%ux%u%s", name_of(a).c_str(), name_of(b).c_str(), e.width, e.height, e.depth, x->back ? ", to the CPU" : "");
    auto one = [](VkImageAspectFlags f) { return f & VK_IMAGE_ASPECT_DEPTH_BIT ? (VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT : f; };
    if (x->back && y->back) return rt_log("gfx: staging to staging copy: ignored");
    if ((!x->back && !x->img) || (!y->back && !y->img)) return;       // left out by JC2_NOTEX
    if (x->back) { between(); x->shadow.clear(); VkBufferImageCopy c = place(a, as, to, 0); c.imageSubresource = layers(b, bs, one(y->aspect)); c.imageOffset = from; vkCmdCopyImageToBuffer(cmd(), y->img, VK_IMAGE_LAYOUT_GENERAL, x->back, 1, &c); }
    else if (y->back) { Slice s = contents(b); between(); VkBufferImageCopy c = place(b, bs, from, s.off); c.imageSubresource = layers(a, as, one(x->aspect)); c.imageOffset = to; vkCmdCopyBufferToImage(cmd(), s.buf, x->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c); }
    else { between(); VkImageCopy c{layers(b, bs), from, layers(a, as), to, e}; vkCmdCopyImage(cmd(), y->img, VK_IMAGE_LAYOUT_GENERAL, x->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c); }
    all_done();
}
static void do_read(D3dObj* o, uint8_t* to) { Gpu* t = g(o); finish(); memcpy(to, t->host, guest_bytes(o)); }
static void do_resolve(D3dObj* a, uint32_t as, D3dObj* b, uint32_t bs) {
    if (!g(a) || !g(b)) return;
    if (g(b)->samples == 1) { uint32_t z[3] = {}; return do_copy(a, as, z, b, bs, nullptr); }
    if (step_listing) note("resolve %s <- %s", name_of(a).c_str(), name_of(b).c_str());
    between(); Sub l = d3d_sub(b, bs); VkImageResolve r{layers(b, bs), {}, layers(a, as), {}, {l.w, l.h, 1}}; vkCmdResolveImage(cmd(), g(b)->img, VK_IMAGE_LAYOUT_GENERAL, g(a)->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r); all_done();
}
static void do_mips(D3dObj* v) {
    D3dObj* o = v ? v->parent : nullptr; if (!o || !g(o) || !g(o)->img) return;
    if (step_listing) note("mips %s", name_of(o).c_str());
    between();
    for (uint32_t m = 1; m < o->mips(); m++) {
        auto e = [&](uint32_t k) { return VkOffset3D{(int)mip(o->d(0), k), (int)mip(o->height(), k), (int)mip(o->depth(), k)}; };
        VkImageBlit b{{g(o)->aspect, m - 1, 0, o->layers()}, {{}, e(m - 1)}, {g(o)->aspect, m, 0, o->layers()}, {{}, e(m)}};
        vkCmdBlitImage(cmd(), g(o)->img, VK_IMAGE_LAYOUT_GENERAL, g(o)->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR); all_done();
    }
}

// ---- the device's state as the worker knows it, and passes ----
static struct { D3dObj* obj[S_OBJECTS]; uint32_t val[V_VALUES]; } S;
static uint32_t pass_w, pass_h, pass_samples;
struct Targets { D3dObj *rtv[8], *dsv; };
// A clear waits for the pass that draws there next and becomes its start: a pass less, and on the Switch 2 the driver then has its
// table for rejecting hidden pixels early from the first draw on. Whatever else could see the image first carries it out (clear_now).
struct Clear { D3dObj* v; uint32_t what; VkClearValue x; };    // what: 1 depth, 2 stencil, 0 color
static std::vector<Clear> clears;
static bool begin_pass(const Targets& t, const Clear* only = nullptr) {
    uint32_t n = 0, w = ~0u, h = ~0u, ly = ~0u; auto size = [&](D3dObj* o) { if (Gpu* v = g(o); v && v->view) w = std::min(w, v->w), h = std::min(h, v->h), ly = std::min(ly, v->layers); };
    for (uint32_t k = 0; k < 8; k++) { size(t.rtv[k]); if (t.rtv[k]) n = k + 1; }
    size(t.dsv); if (w == ~0u) return false;
    Clear mine[9]; uint32_t m = 0; if (only) mine[m++] = *only;
    else if (!clears.empty()) {                                // those that cover just what this pass draws on
        std::erase_if(clears, [&](Clear& c) { Gpu* v = g(c.v); bool here = v->w == w && v->h == h && v->layers == ly && m < 9 && (c.v == t.dsv || std::count(t.rtv, t.rtv + 8, c.v)); if (here) mine[m++] = c; return here; });
        clear_now();
    }
    VkRenderingAttachmentInfo c[8], d; auto fill_ = [&](VkRenderingAttachmentInfo& a, D3dObj* o, uint32_t what) {
        a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE; if (Gpu* v = g(o); v && v->view) a.imageView = v->view, a.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        for (uint32_t k = 0; k < m; k++) if (mine[k].v == o && (mine[k].what & what) == what) a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, a.clearValue = mine[k].x; };
    for (uint32_t k = 0; k < n; k++) fill_(c[k], t.rtv[k], 0);
    fill_(d, t.dsv, 1); VkRenderingAttachmentInfo st; fill_(st, t.dsv, 2);
    pass_done(); settled = false;
    bool stencil = t.dsv && g(t.dsv->parent) && g(t.dsv->parent)->aspect & VK_IMAGE_ASPECT_STENCIL_BIT;
    VkRenderingInfo i{VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, {{}, {w, h}}, ly, 0, n, c, t.dsv ? &d : nullptr, stencil ? &st : nullptr};
    if (step_listing) { std::string l; for (uint32_t k = 0; k < n; k++) l += name_of(t.rtv[k]) + (c[k].loadOp ? " cleared, " : ", "); note("pass %sdepth %s%s%s", l.c_str(), name_of(t.dsv).c_str(), t.dsv && d.loadOp ? " cleared" : "", t.dsv && st.loadOp ? " stencil cleared" : ""); }
    vkCmdBeginRendering(cmd(), &i); rendering = true; pass_w = w; pass_h = h; return true;
}
static void clear_now() {
    std::vector<Clear> l; l.swap(clears); for (auto& c : l) { Targets t{}; (c.what ? t.dsv : t.rtv[0]) = c.v; begin_pass(t, &c); end_pass(); }
}
static void clear_later(D3dObj* v, uint32_t what, const VkClearValue& x) {
    static const bool wait = !off("JC2_MERGE"); if (!g(v) || !g(v)->view) return;
    end_pass(); Clear* c = nullptr; for (auto& e : clears) if (e.v == v) c = &e;
    if (!c) clears.push_back({v, what, x}); else if (!what) c->x = x; else { c->what |= what; if (what & 1) c->x.depthStencil.depth = x.depthStencil.depth; if (what & 2) c->x.depthStencil.stencil = x.depthStencil.stencil; }
    if (!wait) clear_now();
}
static void do_clear(D3dObj* v, const float* c) { VkClearValue x; memcpy(x.color.float32, c, 16); clear_later(v, 0, x); }
static void do_clear_depth(D3dObj* v, uint32_t what, float z, uint8_t s) { if (what & 3) clear_later(v, what & 3, {.depthStencil = {z, s}}); }

// ---- pipelines: described by contents only, so that they can be noted in a file and made ahead of time in the next run ----
struct PipeDesc {
    uint64_t vs, ps; uint32_t topology, mask, samples, attributes, bindings, colors, depth_format, dual, has_raster, has_depth, has_blend, pad;
    struct { uint32_t loc, slot, format, off; } at[16]; struct { uint32_t slot, stride, inst; } bi[16]; uint32_t cf[8], r[10], d[13], b[17];
};
// Two sets: 0 holds the constant buffers, whose offsets each draw sets; 1 the textures and samplers
struct Layout { uint32_t id; VkDescriptorSetLayout set; uint32_t n; };
struct Bind { uint32_t binding, slot, stage, kind, dim, type, range; VkDescriptorType t; };         // kind: 0 constants, 1 resource, 2 sampler; slot: in S.obj
struct Program { Layout *l0, *l1; VkPipelineLayout layout; std::vector<Bind> cb, tex; };          // cb: the first cb_dynamic have dynamic offsets
struct Pipe { PipeDesc d; VkPipeline p = nullptr; enum { IDLE, MAKING, DONE } state = IDLE; uint32_t order = 0; };         // order: place in the list, the likeliest first
static std::map<std::pair<uint32_t, uint32_t>, Program*> programs; static std::map<std::string, Layout*> layouts; static std::map<std::pair<uint32_t, uint32_t>, VkPipelineLayout> pipe_layouts;     // these and the next under pipe_mx
static std::unordered_map<std::string, Pipe*> pipes; static std::unordered_multimap<uint64_t, Pipe*> waiting; static std::vector<Pipe*> to_make; static std::condition_variable pipe_cv, make_cv; static VkPipelineCache vk_cache; static uint32_t pipes_new; static Clock::time_point pipes_last;
static Layout* layout_of(const std::vector<Bind>& b) {
    std::vector<VkDescriptorSetLayoutBinding> l; for (auto& x : b) l.push_back({x.binding, x.t, 1, (VkShaderStageFlags)(x.stage ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT), 0});
    std::string k; for (auto& x : b) { uint32_t v[4] = {x.binding, (uint32_t)x.t, x.stage, x.range}; k.append((char*)v, 16); }
    Layout*& r = layouts[k]; if (r) return r;
    r = new Layout{++last_id, nullptr, (uint32_t)b.size()}; VkDescriptorSetLayoutCreateInfo c{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, (uint32_t)l.size(), l.data()}; VK(vkCreateDescriptorSetLayout(dev, &c, 0, &r->set)); return r;
}
static Program* program(Shader* vs, Shader* ps) {               // under pipe_mx
    Program*& p = programs[{vs->id, ps ? ps->id : 0}]; if (p) return p;
    p = new Program;
    for (uint32_t st = 0; st < 2; st++) if (Shader* o = st ? ps : vs) {
        const ShaderInfo& s = o->sh; uint32_t base = st ? BIND_STAGE : 0;
        for (uint32_t k = 0; k < 14; k++) if (s.cb_size[k]) p->cb.push_back({base + BIND_CB + k, S_CB + 14 * st + k, st, 0, 0, 0, std::min(s.cb_size[k] * 16, 65536u), p->cb.size() < cb_dynamic ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER});
        for (uint32_t k = 0; k < 128; k++) if (s.srv[k]) p->tex.push_back({base + BIND_SRV + k, S_SRV + 128 * st + k, st, 1, s.srv[k], s.srv_type[k], 0, s.srv[k] == 1 ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE});
        for (uint32_t k = 0; k < 16; k++) if (s.samp[k]) p->tex.push_back({base + BIND_SAMP + k, S_SAMP + 16 * st + k, st, 2, s.samp[k], 0, 0, VK_DESCRIPTOR_TYPE_SAMPLER});
    }
    p->l0 = layout_of(p->cb); p->l1 = layout_of(p->tex); VkPipelineLayout& l = pipe_layouts[{p->l0->id, p->l1->id}];
    if (!l) { VkDescriptorSetLayout s[2] = {p->l0->set, p->l1->set}; VkPipelineLayoutCreateInfo q{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 2, s}; VK(vkCreatePipelineLayout(dev, &q, 0, &l)); }
    p->layout = l; return p;
}
static void describe(PipeDesc& p) {                             // the present state
    memset(&p, 0, sizeof p); Shader *vs = g(S.obj[S_VS])->shader, *ps = S.obj[S_PS] ? g(S.obj[S_PS])->shader : nullptr; p.vs = vs->code_hash; p.ps = ps ? ps->code_hash : 0; p.topology = S.val[V_TOPOLOGY]; p.mask = S.val[V_MASK]; p.samples = pass_samples;
    uint32_t off[16] = {}, seen = 0;
    if (D3dObj* l = S.obj[S_LAYOUT]) for (auto& e : l->elements) {
        if (e.slot >= 16) continue;
        uint32_t o = e.offset == ~0u ? off[e.slot] : e.offset, n = d3d_format(e.format).bytes; if (e.offset == ~0u) { uint32_t a = std::min(n, 4u); o = (o + a - 1) / a * a; } off[e.slot] = o + n;
        if (!(seen >> e.slot & 1)) { seen |= 1u << e.slot; p.bi[p.bindings++] = {e.slot, S.val[V_STRIDE + e.slot], e.per_instance}; if (e.per_instance && e.step != 1) rt_log("gfx: instance step %u", e.step); }
        for (auto& i : vs->sh.in) if (!i.sysval && i.index == e.index && !strcasecmp(i.name.c_str(), e.semantic.c_str()) && p.attributes < 16) p.at[p.attributes++] = {i.reg, e.slot, (uint32_t)format(e.format), o};
    }
    auto words = [](uint32_t* to, D3dObj* o, uint32_t n) { if (o) memcpy(to, o->desc.data(), n * 4); return o ? 1u : 0u; };
    p.has_raster = words(p.r, S.obj[S_RASTER], 10); p.has_depth = words(p.d, S.obj[S_DEPTH], 13); p.has_blend = words(p.b, S.obj[S_BLEND], 17);
    for (uint32_t k = 0; k < 8; k++) if (D3dObj* v = S.obj[S_RTV + k]) p.cf[k] = g(v) ? g(v)->vfmt : 0, p.colors = k + 1;
    if (D3dObj* v = S.obj[S_DSV]) p.depth_format = g(v) ? g(v)->vfmt : 0;
    // what makes no difference is left out, or the same pipeline would be made many times over (make_sd.py does the same to its lists)
    p.r[7] = p.r[8] = p.r[9] = 0; if (!p.depth_format) p.has_depth = 0, memset(p.d, 0, sizeof p.d), p.r[3] = p.r[4] = p.r[5] = 0;
    if (!p.d[0]) p.d[1] = p.d[2] = 0;
    if (!p.d[3]) memset(p.d + 4, 0, 36);
    bool blends = false; for (uint32_t k = 0; k < 8; k++) if (k >= p.colors) p.b[1 + k] = 0, ((uint8_t*)p.b)[60 + k] = 0; else blends |= p.b[1 + k] != 0;
    if (!blends) memset(p.b + 9, 0, 24);
}
static VkPipeline make_pipe(const PipeDesc& p) {                // on any thread, without pipe_mx
    Shader *vs, *ps; Program* pr; { std::lock_guard l(pipe_mx); vs = shaders.at(p.vs); ps = p.ps ? shaders.at(p.ps) : nullptr; pr = program(vs, ps); }
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, vs->mod, "main"}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps ? ps->mod : nullptr, "main"}};
    VkVertexInputAttributeDescription at[16]; VkVertexInputBindingDescription bi[16]; for (uint32_t k = 0; k < p.attributes; k++) at[k] = {p.at[k].loc, p.at[k].slot, (VkFormat)p.at[k].format, p.at[k].off};
    for (uint32_t k = 0; k < p.bindings; k++) bi[k] = {p.bi[k].slot, p.bi[k].stride, p.bi[k].inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, 0, 0, p.bindings, bi, p.attributes, at};
    static const VkPrimitiveTopology TP[6] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, TP[p.topology < 6 ? p.topology : 0], p.topology == 3 || p.topology == 5};
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, 0, 1, 0};
    auto fl = [](uint32_t v) { float x; memcpy(&x, &v, 4); return x; };
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.cullMode = VK_CULL_MODE_BACK_BIT; rs.frontFace = VK_FRONT_FACE_CLOCKWISE; rs.lineWidth = 1;
    if (p.has_raster) { rs.polygonMode = p.r[0] == 2 && can.fillModeNonSolid ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; rs.cullMode = p.r[1] == 2 ? VK_CULL_MODE_FRONT_BIT : p.r[1] == 3 ? VK_CULL_MODE_BACK_BIT : 0; if (p.r[2]) rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.depthBiasConstantFactor = (float)(int)p.r[3]; rs.depthBiasClamp = can.depthBiasClamp ? fl(p.r[4]) : 0; rs.depthBiasSlopeFactor = fl(p.r[5]); rs.depthBiasEnable = p.r[3] || rs.depthBiasSlopeFactor != 0;
         rs.depthClampEnable = !p.r[6] && can.depthClamp; }
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = (VkSampleCountFlagBits)p.samples; VkSampleMask sm = p.mask; ms.pSampleMask = &sm;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO}; ds.depthTestEnable = ds.depthWriteEnable = true; ds.depthCompareOp = VK_COMPARE_OP_LESS;
    if (p.has_depth) {
        ds.depthTestEnable = p.d[0] != 0; ds.depthWriteEnable = p.d[1] != 0; ds.depthCompareOp = (VkCompareOp)(std::clamp(p.d[2], 1u, 8u) - 1); ds.stencilTestEnable = p.d[3] != 0;
        auto face = [&](int k) { auto o = [&](int j) { return (VkStencilOp)(std::clamp(p.d[k + j], 1u, 8u) - 1); }; return VkStencilOpState{o(0), o(2), o(1), (VkCompareOp)(std::clamp(p.d[k + 3], 1u, 8u) - 1), p.d[4] & 255, p.d[4] >> 8 & 255, 0}; };
        ds.front = face(5); ds.back = face(9);
    }
    if (!p.depth_format) ds.depthTestEnable = ds.depthWriteEnable = ds.stencilTestEnable = false;
    VkPipelineColorBlendAttachmentState ba[8] = {}; uint32_t n = p.colors; for (auto& b : ba) b.colorWriteMask = 15;
    if (p.has_blend) {
        static const uint8_t BF[20] = {0, 0, 1, 2, 3, 6, 7, 8, 9, 4, 5, 14, 0, 0, 10, 11, 15, 16, 17, 18}; auto f = [&](int k) { uint32_t v = p.b[k]; return (VkBlendFactor)(v < 20 ? BF[v] : 0); }; auto o = [&](int k) { return (VkBlendOp)(std::clamp(p.b[k], 1u, 5u) - 1); };
        ms.alphaToCoverageEnable = p.b[0] != 0; for (int k = 0; k < 8; k++) ba[k] = {p.b[1 + k] != 0, f(9), f(10), o(11), f(12), f(13), o(14), (VkColorComponentFlags)(((const uint8_t*)p.b)[60 + k] & 15)};
        if (!can.independentBlend) for (auto& b : ba) b = ba[0];
    }
    if (ba[0].blendEnable && ps && can.dualSrcBlend) for (auto x : {ba[0].srcColorBlendFactor, ba[0].dstColorBlendFactor, ba[0].srcAlphaBlendFactor, ba[0].dstAlphaBlendFactor}) if (x >= VK_BLEND_FACTOR_SRC1_COLOR) {
        n = 1; std::lock_guard l(pipe_mx); if (!ps->dual) { ShaderInfo sh; sh.dual = true; ps->dual = module(ps->code, sh); }
        if (ps->dual) st[1].module = ps->dual;
        break;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = n; cb.pAttachments = ba;
    static const VkDynamicState DY[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE}; VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, 0, 0, 4, DY};
    VkFormat df = (VkFormat)p.depth_format; bool sten = df == VK_FORMAT_D24_UNORM_S8_UINT || df == VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, n, (const VkFormat*)p.cf, df, sten ? df : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, ps ? 2u : 1u, st, &vi, &ia, 0, &vp, &rs, &ms, &ds, &cb, &dy, pr->layout};
    static bool verbose = getenv("JC2_STATES"); if (verbose && df) rt_log("pipeline: depth format %d, bias %g clamp %g slope %g, cull %d, clamp %d, compare %d, write %d, colors %u, ps %d", df, rs.depthBiasConstantFactor, rs.depthBiasClamp, rs.depthBiasSlopeFactor, rs.cullMode, rs.depthClampEnable, ds.depthCompareOp, ds.depthWriteEnable, n, ps != nullptr);
    VkPipeline r; VK(vkCreateGraphicsPipelines(dev, vk_cache, 1, &pi, 0, &r)); return r;
}
static void run_pipe(std::unique_lock<std::mutex>& l, Pipe* p) { p->state = Pipe::MAKING; l.unlock(); const uint32_t who = (uint32_t)(p->d.vs ^ p->d.ps); rt_mark("making the pipeline of shaders", who); VkPipeline v = make_pipe(p->d); rt_mark("made the pipeline of shaders", who); l.lock(); p->p = v; p->state = Pipe::DONE; pipe_cv.notify_all(); }
static uint32_t stalls; static double stall_ms, stall_all;                 // pipelines a draw had to wait for
static bool later(Pipe* a, Pipe* b) { return a->order > b->order; }                                                   // to_make is a heap
static VkPipeline pipeline(const PipeDesc& d) {
    std::unique_lock l(pipe_mx); Pipe*& p = pipes[std::string((const char*)&d, sizeof d)]; bool fresh = !p; if (!p) p = new Pipe{d}, pipes_new++, pipes_last = Clock::now();
    Pipe* q = p; if (q->state == Pipe::DONE) return q->p;
    auto t = Clock::now(); if (q->state == Pipe::IDLE) run_pipe(l, q); else pipe_cv.wait(l, [&] { return q->state == Pipe::DONE; });
    double ms = ms_since(t); stalls++; stall_ms += ms; stall_all += ms; if (ms > 3) { static uint32_t told; if (told++ < 300) rt_log("pipeline made late in %.0f ms, %s: %016llx %016llx", ms, fresh ? "not in the list" : "not ready yet", (unsigned long long)d.vs, (unsigned long long)d.ps); }
    return q->p;
}
// Two files in the user folder: the driver's own cache, and the descriptions of all pipelines used so far. Each is
// {magic, size, hash, bytes}; one that is damaged is left out, and so is a cache from another GPU or driver. The descriptions
// are good for every GPU: tools/make_sd.py puts a list made on the PC on the SD card.
static const uint32_t PIPES_VERSION = 2;
static uint64_t file_magic(uint32_t kind) {
    if (kind) { uint32_t v[4] = {0x3243504a, PIPES_VERSION * 16 + kind, has_d24, (uint32_t)sizeof(PipeDesc)}; return hash(v, sizeof v); }
    uint32_t v[6] = {0x3243504a, PIPES_VERSION * 16 + kind, gpu.vendorID, gpu.deviceID, gpu.driverVersion, (uint32_t)sizeof(PipeDesc)}; return hash(v, sizeof v) ^ hash(gpu.pipelineCacheUUID, VK_UUID_SIZE);
}
static std::vector<uint8_t> load_file(const std::string& name, uint32_t kind) {
    std::vector<uint8_t> r; FILE* f = fopen(name.c_str(), "rb"); if (!f) return r;
    uint64_t h[3]; if (fread(h, 8, 3, f) == 3 && h[0] == file_magic(kind) && h[1] < 1u << 30) { r.resize(h[1]); if (fread(r.data(), 1, r.size(), f) != r.size() || hash(r.data(), r.size()) != h[2]) r.clear(); }
    fclose(f); if (r.empty()) rt_log("gfx: %s is not usable, starting afresh", name.c_str() + name.rfind('/') + 1);
    return r;
}
static void save_file(const char* name, uint32_t kind, const std::vector<uint8_t>& d) {
    std::string to = rt_user + name, t = to + ".tmp"; FILE* f = fopen(t.c_str(), "wb"); if (!f) return;
    uint64_t h[3] = {file_magic(kind), d.size(), hash(d.data(), d.size())}; bool ok = fwrite(h, 8, 3, f) == 3 && fwrite(d.data(), 1, d.size(), f) == d.size(); ok &= !fflush(f); ok &= !fclose(f); if (ok) os_replace(t.c_str(), to.c_str());
}
static void shader_ready(Shader* s) { for (auto [i, e] = waiting.equal_range(s->code_hash); i != e; ++i) { Pipe* p = i->second; if (shaders.count(p->d.vs) && (!p->d.ps || shaders.count(p->d.ps))) to_make.push_back(p), std::push_heap(to_make.begin(), to_make.end(), later); } waiting.erase(s->code_hash); make_cv.notify_all(); }
static std::atomic<bool> playing{false};                        // the last picture was one of play, not a menu or a loading screen
static void maker(bool saves, bool helps) {                     // a background thread: makes noted pipelines as soon as their shaders exist, and saves. helps: only while there is no play to disturb
    std::unique_lock l(pipe_mx); uint32_t saved = 0;
    for (;;) {
        if (helps && playing) { l.unlock(); std::this_thread::sleep_for(std::chrono::milliseconds(100)); l.lock(); continue; }
        make_cv.wait_for(l, std::chrono::seconds(saves ? 2 : 60), [] { return !to_make.empty(); });
        if (!to_make.empty()) { std::pop_heap(to_make.begin(), to_make.end(), later); Pipe* p = to_make.back(); to_make.pop_back(); if (p->state == Pipe::IDLE) run_pipe(l, p); continue; }
        if (!saves || saved == pipes_new || ms_since(pipes_last) < 3000) continue;                                       // when nothing new has come for a while
        saved = pipes_new; std::vector<uint8_t> d, c; std::vector<Pipe*> all; for (auto& p : pipes) all.push_back(p.second); std::sort(all.begin(), all.end(), [](Pipe* a, Pipe* b) { return a->order < b->order; }); for (Pipe* p : all) d.insert(d.end(), (uint8_t*)&p->d, (uint8_t*)(&p->d + 1));
        l.unlock(); rt_mark("saving the pipelines"); size_t n = 0;
#ifndef __SWITCH2__                                            // its driver keeps a cache of its own
        if (vkGetPipelineCacheData(dev, vk_cache, &n, nullptr) == VK_SUCCESS) { c.resize(n); if (vkGetPipelineCacheData(dev, vk_cache, &n, c.data()) == VK_SUCCESS) c.resize(n), save_file("/vulkan_cache.bin", 0, c); }
#endif
        (void)n; save_file("/pipelines.bin", 1, d); rt_mark("saved the pipelines"); l.lock();
    }
}
static void early_shaders();
static void start_pipelines() {
    std::vector<uint8_t> c = load_file(rt_user + "/vulkan_cache.bin", 0), d = load_file(rt_user + "/pipelines.bin", 1), more;
    const char* foreseen = getenv("JC2_FORESEEN");              // a list of pipelines that no run has needed yet (make_sd.py). jc2.ini turns it on
    for (const char* e : {(const char*)getenv("JC2_PIPELINES"), foreseen}) if (e) more = load_file(e, 1), d.insert(d.end(), more.begin(), more.end());      // the lists that came with the program, after the one that play has made here
    VkPipelineCacheCreateInfo i{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, 0, 0, c.size(), c.data()};
    if (vkCreatePipelineCache(dev, &i, 0, &vk_cache) != VK_SUCCESS) { i.initialDataSize = 0; VK(vkCreatePipelineCache(dev, &i, 0, &vk_cache)); }
    std::lock_guard l(pipe_mx);
    for (size_t k = 0; k + sizeof(PipeDesc) <= d.size(); k += sizeof(PipeDesc)) { Pipe* p = new Pipe; p->order = k / sizeof(PipeDesc) + 1; memcpy(&p->d, &d[k], sizeof(PipeDesc)); if (!pipes.try_emplace(std::string((char*)&d[k], sizeof(PipeDesc)), p).second) { delete p; continue; } waiting.insert({p->d.vs, p}); if (p->d.ps) waiting.insert({p->d.ps, p}); }
    // Docking may change the number of samples. The same pipelines for the other mode are prepared after all others, so that the change does not wait for them;
    // of those with one sample only what draws colours with depth is the scene
    if (int a = dock_samples(0), b = dock_samples(1); a && b && a != b) {
        std::vector<PipeDesc> twins; for (auto& x : pipes) { const PipeDesc& t = x.second->d; for (auto [from, to] : {std::pair<int, int>{a, b}, {b, a}}) if ((int)t.samples == from && (from > 1 || (t.colors && t.depth_format))) twins.push_back(t), twins.back().samples = to; }
        uint32_t n = 0; for (auto& t : twins) { Pipe* p = new Pipe{t}; p->order = 1000000; if (!pipes.try_emplace(std::string((char*)&t, sizeof t), p).second) { delete p; continue; } n++; waiting.insert({t.vs, p}); if (t.ps) waiting.insert({t.ps, p}); }
        rt_log("gfx: the modes have %d and %d samples, %u more pipelines for docking", a, b, n);
    }
    rt_log("gfx: %u pipelines known, %u KB of driver cache", (uint32_t)pipes.size(), (uint32_t)(c.size() >> 10));
    // the validation layer (1.4, MSYS2) corrupts the heap now and then when several threads make pipelines at once
    const uint32_t n = getenv("JC2_VALIDATE") ? 1 : getenv("JC2_NOMAKERS") ? 0 : std::clamp(os_cores() / 4, 1, 4), all = n && foreseen && !getenv("JC2_VALIDATE") ? std::max<uint32_t>(n, std::clamp(os_cores() / 2, 1, 4)) : n;
    for (uint32_t k = 0; k < all; k++) os_thread([k, n] { maker(k == 0, k >= n); }, STACK);
    if (n) rt_thread(early_shaders);
}
// Some shaders the game makes only when an option is turned on: soft shading's, which are within the program, and those compiled from source. What known
// pipelines need of them is made now, so that docking does not have to wait for it
static void early_shaders() {
    auto want = [](const uint8_t* p, size_t n) { std::vector<uint8_t> c(p, p + n); uint64_t h = hash(c.data(), n); { std::lock_guard l(pipe_mx); if (!waiting.count(h) || shaders.count(h)) return 0; } return shader_of(c) ? 1 : 0; };
    int n = 0; const uint32_t lo = 0x401000, hi = lo + 10035200 - 32;                                 // the program's code
    for (uint32_t a = lo; a < hi; a++) {
        const uint8_t* p = (const uint8_t*)memchr(G(a), 'D', hi - a); if (!p) break; a += p - (const uint8_t*)G(a); if (memcmp(p, "DXBC", 4)) continue;
        uint32_t size = ld<uint32_t>(a + 24); if (size > 32 && size < 200000 && size < hi - a) n += want(p, size);
    }
    if (DIR* d = opendir(rt_user.c_str())) { while (dirent* e = readdir(d)) if (!strncmp(e->d_name, "hlsl_", 5) && strstr(e->d_name, ".dxbc") && !strstr(e->d_name, ".tmp")) if (FILE* f = fopen((rt_user + "/" + e->d_name).c_str(), "rb")) {
        std::vector<uint8_t> c; uint8_t b[4096]; for (size_t k; (k = fread(b, 1, sizeof b, f));) c.insert(c.end(), b, b + k); fclose(f); if (c.size() > 32 && !memcmp(c.data(), "DXBC", 4)) n += want(c.data(), c.size()); } closedir(d); }
    rt_log("gfx: %d shaders made early", n);
}

// ---- descriptor sets: found by what they hold. Ids are never used twice, so a set with a destroyed view is just never found again ----
struct Set { Layout* l; std::vector<uint32_t> key; VkDescriptorSet s; VkDescriptorPool pool; uint64_t last; };
static std::unordered_multimap<uint64_t, Set> sets; static std::vector<VkDescriptorPool> pools; static size_t pool_at;
static VkDescriptorSet new_set(VkDescriptorSetLayout l, VkDescriptorPool& pool) {
    for (;; pool_at++) {
        if (pool_at == pools.size()) {
            VkDescriptorPoolSize z[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 256}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192}, {VK_DESCRIPTOR_TYPE_SAMPLER, 8192}, {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 64}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16}}; VkDescriptorPool p;
            VkDescriptorPoolCreateInfo i{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, 1024, 6, z}; VK(vkCreateDescriptorPool(dev, &i, 0, &p)); pools.push_back(p);
        }
        VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, pools[pool_at], 1, &l}; VkDescriptorSet s; if (vkAllocateDescriptorSets(dev, &a, &s) == VK_SUCCESS) { pool = pools[pool_at]; return s; }
    }
}
static VkDescriptorSet find_set(Layout* l, const uint32_t* key, uint32_t n, bool& fresh) {
    uint64_t h = hash(key, n * 4) ^ l->id * 0x9e3779b97f4a7c15ull; fresh = false;
    for (auto [i, e] = sets.equal_range(h); i != e; ++i) if (Set& s = i->second; s.l == l && s.key.size() == n && !memcmp(s.key.data(), key, n * 4)) { s.last = frame_no; return s.s; }
    Set s{l, {key, key + n}, nullptr, nullptr, frame_no}; s.s = new_set(l->set, s.pool); fresh = true; sets.emplace(h, s); return s.s;
}
static void drop_old_sets() {                                   // those no draw has used for a long while; the GPU is done with them
    for (auto i = sets.begin(); i != sets.end();) if (i->second.last + 600 < frame_no) vkFreeDescriptorSets(dev, i->second.pool, 1, &i->second.s), i = sets.erase(i); else ++i;
    pool_at = 0;
}
// What an empty binding reads as, where the driver has no null descriptors: one black texel
static VkImageView no_view(uint32_t dim, uint32_t type) {
    static VkImageView v[10][3]; if (null_ok || dim > 9) return nullptr;
    VkImageView& r = v[dim][type % 3]; if (r) return r;
    static const VkFormat F[3] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_UINT}; bool ms = dim == 4 || dim == 9, cube = dim == 6;
    static const VkImageViewType V[10] = {VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY};
    VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0u, dim == 5 ? VK_IMAGE_TYPE_3D : dim == 2 || dim == 7 ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D, F[type % 3], {1, 1, 1}, 1, cube ? 6u : 1u, ms ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo a{0, VMA_MEMORY_USAGE_AUTO}; VkImage img; VmaAllocation m; VK(vmaCreateImage(vma, &i, &a, &img, &m, 0)); VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cube ? 6u : 1u};
    std::lock_guard l(up_mx); Uploads& u = uploads(); VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, all}; VkClearColorValue z{};
    vkCmdPipelineBarrier(u.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &b); vkCmdClearColorImage(u.cb, img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &all);
    VkImageViewCreateInfo w{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, img, V[dim], F[type % 3], {}, all}; VK(vkCreateImageView(dev, &w, 0, &r)); return r;
}

// ---- draws ----
static size_t pipes_used;
static struct { Program* pr; VkPipeline pipe; VkDescriptorSet s0, s1; uint32_t off[28]; VkBuffer vb[16], ib; VkDeviceSize vb_off[16], ib_off; uint32_t ib_format, slots; } B;     // what the command buffer has bound; slots: vertex buffers in use
struct PipeKey { uint32_t v[34]; bool operator==(const PipeKey& o) const { return !memcmp(v, o.v, sizeof v); } };
struct PipeKeyHash { size_t operator()(const PipeKey& k) const { return hash(k.v, sizeof k.v); } };
static Slice zeros() { static Slice z = [] { static Chunks c; c.unit = 65536; Slice s = c.get(65536); memset(s.p, 0, 65536); return s; }(); return z; }      // for missing buffers
static Slice constants(D3dObj* o, uint32_t n) {                 // at least n bytes of a constant buffer, zeros behind its end
    Gpu* t = g(o); if (!t || !t->constant) return zeros();
    if (t->dirty || t->slice_frame != frame_no || t->slice_len < n) {
        uint32_t have = std::min(n, o->bytes); t->slice = fr->constants.get(n, cb_align); memcpy(t->slice.p, t->shadow.data(), have); if (have < n) memset(t->slice.p + have, 0, n - have);
        t->slice_len = n; t->slice_frame = frame_no; t->dirty = false;
    }
    return t->slice;
}
static Program* find_program() {
    Gpu *a = g(S.obj[S_VS]), *b = g(S.obj[S_PS]); if (!a || !a->shader || (S.obj[S_PS] && (!b || !b->shader))) return nullptr;
    static std::unordered_map<uint64_t, Program*> known; Program*& p = known[(uint64_t)a->shader->id << 32 | (b ? b->shader->id : 0)]; if (!p) { std::lock_guard l(pipe_mx); p = program(a->shader, b ? b->shader : nullptr); }
    return p;
}
static VkPipeline find_pipe() {
    static std::unordered_map<PipeKey, VkPipeline, PipeKeyHash> known; PipeKey k; auto id = [](uint32_t s) { Gpu* t = g(S.obj[s]); return t ? t->shader ? t->shader->id : t->id : 0; };
    uint32_t v[] = {id(S_VS), id(S_PS), id(S_LAYOUT), id(S_BLEND), id(S_DEPTH), id(S_RASTER), S.val[V_TOPOLOGY], S.val[V_MASK], pass_samples}; memcpy(k.v, v, sizeof v);
    for (uint32_t n = 0; n < 9; n++) { Gpu* t = g(S.obj[S_RTV + n]); k.v[9 + n] = t ? t->vfmt : S.obj[S_RTV + n] ? ~0u : 0; }         // the ninth is the depth buffer
    for (uint32_t n = 0; n < 16; n++) k.v[18 + n] = B.slots >> n & 1 ? S.val[V_STRIDE + n] : 0;
    VkPipeline& p = known[k]; if (!p) { PipeDesc d; describe(d); p = pipeline(d); pipes_used = known.size(); }
    return p;
}
static void bind_constants(VkCommandBuffer q, Program* p) {
    uint32_t n = p->cb.size(), key[56], off[28], nd = 0, nk = 0; Slice x[28]; if (!n) return;
    for (uint32_t k = 0; k < n; k++) { x[k] = constants(S.obj[p->cb[k].slot], p->cb[k].range); key[nk++] = x[k].id; if (k < cb_dynamic) off[nd++] = x[k].off; else key[nk++] = x[k].off; }
    bool fresh; VkDescriptorSet s = find_set(p->l0, key, nk, fresh);
    if (fresh) {
        VkWriteDescriptorSet w[28]; VkDescriptorBufferInfo b[28];
        for (uint32_t k = 0; k < n; k++) b[k] = {x[k].buf, k < cb_dynamic ? 0 : x[k].off, p->cb[k].range}, w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, s, p->cb[k].binding, 0, 1, p->cb[k].t, nullptr, &b[k], nullptr};
        vkUpdateDescriptorSets(dev, n, w, 0, 0);
    }
    if (s == B.s0 && !memcmp(off, B.off, 4 * nd)) return;
    B.s0 = s; memcpy(B.off, off, 4 * nd); vkCmdBindDescriptorSets(q, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0, 1, &s, nd, off);
}
static void bind_views(VkCommandBuffer q, Program* p) {
    uint32_t n = p->tex.size(), key[288]; if (!n) return;
    for (uint32_t k = 0; k < n; k++) { Gpu* t = g(S.obj[p->tex[k].slot]); key[k] = t ? t->id : 0; }
    bool fresh; VkDescriptorSet s = find_set(p->l1, key, n, fresh);
    if (fresh) {
        static VkSampler plain[2]; if (!plain[0]) for (int k = 0; k < 2; k++) { VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; i.minFilter = i.magFilter = VK_FILTER_LINEAR; i.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR; i.maxLod = 1000; i.compareEnable = k; i.compareOp = VK_COMPARE_OP_LESS; VK(vkCreateSampler(dev, &i, 0, &plain[k])); }
        std::vector<VkWriteDescriptorSet> w(n); std::vector<VkDescriptorImageInfo> ii(n); std::vector<VkBufferView> bv(n); uint32_t m = 0;
        for (uint32_t k = 0; k < n; k++) {
            auto& b = p->tex[k]; Gpu* t = g(S.obj[b.slot]); w[m] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, s, b.binding, 0, 1, b.t, &ii[k], nullptr, &bv[k]};
            if (b.kind == 2) ii[k] = {t && t->samp ? t->samp : plain[b.dim == 2], nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
            else if (b.dim == 1) { bv[k] = t ? t->bview : nullptr; if (!bv[k] && !null_ok) continue; }
            else ii[k] = {nullptr, t && t->view ? t->view : no_view(b.dim, b.type), VK_IMAGE_LAYOUT_GENERAL};
            m++;
        }
        vkUpdateDescriptorSets(dev, m, w.data(), 0, 0);
    }
    if (s != B.s1) B.s1 = s, vkCmdBindDescriptorSets(q, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 1, 1, &s, 0, 0);
}
static void do_draw(const DrawCall& c) {
    static const bool none = left_out("JC2_NODRAW"); if (none) return;      // for finding faults
    VkCommandBuffer q = cmd(); if (touched >> 31) B = {}, touched &= ~(1u << 31);                                        // a new command buffer knows nothing
    if (touched & T_PROGRAM) {
        Program *p = find_program(), *old = B.pr; touched = (touched & ~T_PROGRAM) | T_PIPE; B.pr = p;
        if (p && p != old) { touched |= T_CONSTANTS | T_VIEWS; if (!old || old->l0 != p->l0) B.s0 = B.s1 = nullptr; if (!old || old->l1 != p->l1) B.s1 = nullptr; }
    }
    Program* p = B.pr; if (!p) return;
    if (!rendering || touched & T_TARGETS) {
        Targets t; memcpy(t.rtv, S.obj + S_RTV, sizeof t.rtv); t.dsv = S.obj[S_DSV]; if (!begin_pass(t)) return;
        if (touched & T_TARGETS) { pass_samples = 1; for (int k = 0; k < 9; k++) if (Gpu* v = g(S.obj[S_RTV + k])) pass_samples = v->samples; }
        if (touched & T_TARGETS) touched |= T_PIPE;
        touched = (touched & ~T_TARGETS) | T_SCISSOR;
    }
    if (touched & T_PIPE) {
        uint32_t used = 0; if (D3dObj* l = S.obj[S_LAYOUT]) for (auto& e : l->elements) used |= 1u << (e.slot & 15);
        if (used != B.slots) B.slots = used, touched |= T_VB;
        VkPipeline v = find_pipe(); if (v != B.pipe) vkCmdBindPipeline(q, VK_PIPELINE_BIND_POINT_GRAPHICS, B.pipe = v);
    }
    if (touched & T_CONSTANTS) bind_constants(q, p);
    if (touched & T_VIEWS) bind_views(q, p);
    if (touched & T_VB) for (uint32_t m = B.slots; m; m &= m - 1) {
        uint32_t k = __builtin_ctz(m); Slice x = zeros(); VkDeviceSize o = 0; if (D3dObj* b = S.obj[S_VB + k]; b && g(b)) x = contents(b), o = x.off + S.val[V_OFFSET + k];
        if (x.buf != B.vb[k] || o != B.vb_off[k]) B.vb[k] = x.buf, B.vb_off[k] = o, vkCmdBindVertexBuffers(q, k, 1, &x.buf, &o);
    }
    if (touched & T_VIEWPORT) {
        int32_t x, y; uint32_t w = S.val[V_VIEWPORT + 2], h = S.val[V_VIEWPORT + 3]; float lo, hi; memcpy(&x, &S.val[V_VIEWPORT], 4); memcpy(&y, &S.val[V_VIEWPORT + 1], 4); memcpy(&lo, &S.val[V_VIEWPORT + 4], 4); memcpy(&hi, &S.val[V_VIEWPORT + 5], 4);
        if (!w || !h) { touched &= T_VIEWPORT | T_SCISSOR | T_FACTOR | T_STENCIL | T_IB; return; }
        VkViewport v{(float)x, (float)y + h, (float)w, -(float)h, lo, hi}; vkCmdSetViewport(q, 0, 1, &v);                // upside down: Direct3D's y points up
    }
    if (touched & T_SCISSOR) {
        VkRect2D r{{}, {pass_w, pass_h}}; const int32_t* s = (const int32_t*)&S.val[V_SCISSOR];
        if (S.obj[S_RASTER] && S.obj[S_RASTER]->d(7)) { int x0 = std::clamp(s[0], 0, (int)pass_w), y0 = std::clamp(s[1], 0, (int)pass_h), x1 = std::clamp(s[2], x0, (int)pass_w), y1 = std::clamp(s[3], y0, (int)pass_h); r = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}}; }
        vkCmdSetScissor(q, 0, 1, &r);
    }
    if (touched & T_FACTOR) vkCmdSetBlendConstants(q, (const float*)&S.val[V_FACTOR]);
    if (touched & T_STENCIL) vkCmdSetStencilReference(q, VK_STENCIL_FACE_FRONT_AND_BACK, S.val[V_STENCIL]);
    touched &= T_IB; draws++;
    if (!c.indexed) return vkCmdDraw(q, c.count, c.instances, c.start, c.first_instance);
    D3dObj* i = S.obj[S_IB]; if (!g(i)) return;
    if (touched) {
        Slice x = contents(i); VkDeviceSize o = x.off + S.val[V_IBOFFSET]; uint32_t f = S.val[V_IBFORMAT]; touched = 0;
        if (x.buf != B.ib || o != B.ib_off || f != B.ib_format) B.ib = x.buf, B.ib_off = o, B.ib_format = f, vkCmdBindIndexBuffer(q, x.buf, o, f == 57 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    }
    vkCmdDrawIndexed(q, c.count, c.instances, c.start, c.base, c.first_instance);
}

// ---- presenting ----
static VkSwapchainKHR chain; static std::vector<VkImage> chain_img; static std::vector<VkImageView> chain_view; static std::vector<VkSemaphore> chain_done; static VkExtent2D chain_size; static VkFormat chain_format; static uint32_t chain_interval = 1; static double waited;
static bool headless;                                           // no screen: the output is a picture of our own, for screenshots
static void make_picture() {
    static VmaAllocation mem; vkDeviceWaitIdle(dev); if (!chain_img.empty()) vkDestroyImageView(dev, chain_view[0], 0), vmaDestroyImage(vma, chain_img[0], mem);
    chain_size = {out_width, out_height}; chain_format = VK_FORMAT_R8G8B8A8_UNORM; chain_img.resize(1); chain_view.resize(1);
    VkImageCreateInfo i{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, 0, VK_IMAGE_TYPE_2D, chain_format, {out_width, out_height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo a{}; a.usage = VMA_MEMORY_USAGE_AUTO; VK(vmaCreateImage(vma, &i, &a, &chain_img[0], &mem, 0));
    VkImageViewCreateInfo w{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, chain_img[0], VK_IMAGE_VIEW_TYPE_2D, chain_format, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}; VK(vkCreateImageView(dev, &w, 0, &chain_view[0]));
    rt_log("output: %ux%u, no screen; the game renders at %ux%u", out_width, out_height, rt_width, rt_height);
}
static void make_chain() {
    STEP("making the pictures for the screen");
    VkSurfaceCapabilitiesKHR c; VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &c)); vkDeviceWaitIdle(dev);
    chain_size = c.currentExtent; if (chain_size.width == ~0u) { PFN_vkGetInstanceProcAddr g_; std::vector<const char*> e; uint32_t w = 0, h = 0; gfx_surface(nullptr, g_, e, nullptr, w, h); chain_size = {w ? w : out_width, h ? h : out_height}; }
    if (!chain_size.width || !chain_size.height) return;
    uint32_t n = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, 0); std::vector<VkSurfaceFormatKHR> f(n); vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, f.data()); VkSurfaceFormatKHR use = f.at(0);
    for (auto want : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) for (auto& x : f) if (x.format == want && x.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) use = x;                    // the last one found wins: RGBA
    if (use.format == VK_FORMAT_UNDEFINED) use.format = VK_FORMAT_R8G8B8A8_UNORM;
    vkGetPhysicalDeviceSurfacePresentModesKHR(phys, surface, &n, 0); std::vector<VkPresentModeKHR> pm(n); vkGetPhysicalDeviceSurfacePresentModesKHR(phys, surface, &n, pm.data()); VkPresentModeKHR mode = !chain_interval && std::count(pm.begin(), pm.end(), VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
    VkSwapchainCreateInfoKHR i{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR}; i.surface = surface; i.minImageCount = std::max(c.minImageCount, c.maxImageCount ? std::min(3u, c.maxImageCount) : 3u); i.imageFormat = chain_format = use.format; i.imageColorSpace = use.colorSpace; i.imageExtent = chain_size; i.imageArrayLayers = 1;
    i.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | ((VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) & c.supportedUsageFlags); i.preTransform = c.currentTransform; i.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR; i.presentMode = mode; i.clipped = true; i.oldSwapchain = chain; VkSwapchainKHR old = chain;
    VK(vkCreateSwapchainKHR(dev, &i, 0, &chain)); for (auto v : chain_view) vkDestroyImageView(dev, v, 0);
    if (old) vkDestroySwapchainKHR(dev, old, 0);
    vkGetSwapchainImagesKHR(dev, chain, &n, 0); chain_img.resize(n); chain_view.resize(n); vkGetSwapchainImagesKHR(dev, chain, &n, chain_img.data());
    for (uint32_t k = 0; k < n; k++) { VkImageViewCreateInfo w{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, chain_img[k], VK_IMAGE_VIEW_TYPE_2D, chain_format, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}; VK(vkCreateImageView(dev, &w, 0, &chain_view[k])); }
    while (chain_done.size() < n) { VkSemaphoreCreateInfo q{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VkSemaphore x; VK(vkCreateSemaphore(dev, &q, 0, &x)); chain_done.push_back(x); }
    rt_log("output: %ux%u, format %d, %u images, %s; the game renders at %ux%u", chain_size.width, chain_size.height, chain_format, n, mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : "mailbox", rt_width, rt_height);
}
static void save_bmp(const char* path, const uint8_t* p, uint32_t w, uint32_t h, bool bgr = false) {
    FILE* f = fopen(path, "wb"); if (!f) return;
    uint32_t n = w * h * 4; uint8_t head[54] = {'B', 'M'}; uint32_t v[] = {54 + n, 0, 54, 40, w, (uint32_t)-(int)h, 1 | 32 << 16, 0, n, 0, 0, 0, 0}; memcpy(head + 2, v, 52); fwrite(head, 1, 54, f);
    std::vector<uint8_t> o(p, p + n); for (uint32_t k = 0; k < n; k += 4) { if (!bgr) std::swap(o[k], o[k + 2]); o[k + 3] = 255; }
    fwrite(o.data(), 1, n, f); fclose(f);
}
/* Scaling to the output, made with glslangValidator -V and spirv-opt -O. Larger: Catmull-Rom from nine samples, held within the four nearest
   texels so that edges do not ring. Smaller: four samples spread over the output pixel.
   Vertices: layout(location = 0) out vec2 u;
     void main() { u = vec2(gl_VertexIndex << 1 & 2, gl_VertexIndex & 2); gl_Position = vec4(u * 2 - 1, 0, 1); }
   Pixels: layout(binding = 0) uniform sampler2D t; layout(location = 0) in vec2 u; layout(location = 0) out vec4 o;
     void main() {
         vec2 n = textureSize(t, 0), x = u * n, step_ = vec2(dFdx(x.x), dFdy(x.y)); vec3 r;
         if (max(abs(step_.x), abs(step_.y)) > 1.01) { vec2 q = step_ / n * .25; r = (textureLod(t, u + q, 0).rgb + textureLod(t, u - q, 0).rgb + textureLod(t, u + vec2(q.x, -q.y), 0).rgb + textureLod(t, u + vec2(-q.x, q.y), 0).rgb) * .25; }
         else {
             vec2 c = floor(x - .5) + .5, f = x - c;
             vec2 a = f * (-.5 + f * (1 - .5 * f)), b = 1 + f * f * (1.5 * f - 2.5), d = f * (.5 + f * (2 - 1.5 * f)), e = f * f * (.5 * f - .5), m = b + d;
             vec2 p0 = (c - 1) / n, p1 = (c + d / m) / n, p2 = (c + 2) / n;
             r = textureLod(t, p1, 0).rgb * m.x * m.y + (textureLod(t, vec2(p1.x, p0.y), 0).rgb * a.y + textureLod(t, vec2(p1.x, p2.y), 0).rgb * e.y) * m.x + (textureLod(t, vec2(p0.x, p1.y), 0).rgb * a.x + textureLod(t, vec2(p2.x, p1.y), 0).rgb * e.x) * m.y;
             r += textureLod(t, p0, 0).rgb * a.x * a.y + textureLod(t, vec2(p2.x, p0.y), 0).rgb * e.x * a.y + textureLod(t, vec2(p0.x, p2.y), 0).rgb * a.x * e.y + textureLod(t, p2, 0).rgb * e.x * e.y;
             vec3 k0 = textureLod(t, c / n, 0).rgb, k1 = textureLod(t, (c + vec2(1, 0)) / n, 0).rgb, k2 = textureLod(t, (c + vec2(0, 1)) / n, 0).rgb, k3 = textureLod(t, (c + 1) / n, 0).rgb;
             r = clamp(r, min(min(k0, k1), min(k2, k3)), max(max(k0, k1), max(k2, k3)));
         }
         o = vec4(r, 1);
     }
*/
static const uint32_t SCALE_VS[] = {
    0x7230203,65536,0x8000b,44,0,0x20011,1,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,0x3000e,0,1,0x8000f,0,4,0x6e69616d,0,9,12,29,0x40047,9,30,0,0x40047,12,11,42,0x30047,27,2,0x50048,27,0,11,0,0x50048,
    27,1,11,1,0x50048,27,2,11,3,0x50048,27,3,11,4,0x20013,2,0x30021,3,2,0x30016,6,32,0x40017,7,6,2,0x40020,8,3,7,0x4003b,8,9,3,0x40015,10,32,1,0x40020,11,1,10,0x4003b,11,12,1,0x4002b,10,14,1,0x4002b,10,16,
    2,0x40017,23,6,4,0x40015,24,32,0,0x4002b,24,25,1,0x4001c,26,6,25,0x6001e,27,23,6,26,26,0x40020,28,3,27,0x4003b,28,29,3,0x4002b,10,30,0,0x4002b,6,32,0x40000000,0x4002b,6,34,0x3f800000,0x4002b,6,37,0,
    0x40020,41,3,23,0x5002c,7,43,34,34,0x50036,2,4,0,3,0x200f8,5,0x4003d,10,13,12,0x500c4,10,15,13,14,0x500c7,10,17,15,16,0x4006f,6,18,17,0x500c7,10,20,13,16,0x4006f,6,21,20,0x50050,7,22,18,21,0x3003e,9,
    22,0x4003d,7,31,9,0x5008e,7,33,31,32,0x50083,7,36,33,43,0x50051,6,38,36,0,0x50051,6,39,36,1,0x70050,23,40,38,39,37,34,0x50041,41,42,29,30,0x3003e,42,40,65789,65592};
static const uint32_t SCALE_PS[] = {
    0x7230203,65536,0x8000b,403,0,0x20011,1,0x20011,50,0x6000b,1,0x4c534c47,0x6474732e,0x3035342e,0,0x3000e,0,1,0x7000f,4,4,0x6e69616d,0,23,352,0x30010,4,7,0x40047,13,33,0,0x40047,13,34,0,0x40047,23,30,0,
    0x40047,352,30,0,0x20013,2,0x30021,3,2,0x30016,6,32,0x40017,7,6,2,0x90019,10,6,1,0,0,0,1,0,0x3001b,11,10,0x40020,12,0,11,0x4003b,12,13,0,0x40015,15,32,1,0x4002b,15,16,0,0x40017,18,15,2,0x40020,22,1,7,
    0x4003b,22,23,1,0x4002b,6,46,0x3f8147ae,0x20014,47,0x4002b,6,55,0x3e800000,0x40017,57,6,3,0x4002b,6,64,0,0x40017,65,6,4,0x4002b,6,103,0x3f000000,0x4002b,6,115,0xbf000000,0x4002b,6,117,0x3f800000,
    0x4002b,6,130,0x3fc00000,0x4002b,6,133,0x40200000,0x4002b,6,142,0x40000000,0x40020,351,3,65,0x4003b,351,352,3,0x5002c,7,395,103,103,0x5002c,7,396,117,117,0x5002c,7,397,115,115,0x5002c,7,398,133,133,
    0x5002c,7,399,142,142,0x5002c,7,400,130,103,0x5002c,7,401,103,130,0x5002c,7,402,130,130,0x50036,2,4,0,3,0x200f8,5,0x4003d,11,14,13,0x40064,10,17,14,0x50067,18,19,17,16,0x4006f,7,20,19,0x4003d,7,24,23,
    0x50085,7,26,24,20,0x50051,6,32,26,0,0x400cf,6,33,32,0x50051,6,36,26,1,0x400d0,6,37,36,0x50050,7,38,33,37,0x6000c,6,41,1,4,33,0x6000c,6,44,1,4,37,0x7000c,6,45,1,40,41,44,0x500ba,47,48,45,46,0x300f7,50,
    0,0x400fa,48,49,100,0x200f8,49,0x50088,7,54,38,20,0x5008e,7,56,54,55,0x4003d,11,60,13,0x50081,7,63,24,56,0x70058,65,66,60,63,2,64,0x8004f,57,67,66,66,0,1,2,0x4003d,11,68,13,0x50083,7,71,24,56,0x70058,
    65,72,68,71,2,64,0x8004f,57,73,72,72,0,1,2,0x50081,57,74,67,73,0x4003d,11,75,13,0x50051,6,78,56,0,0x50051,6,80,56,1,0x4007f,6,81,80,0x50050,7,82,78,81,0x50081,7,83,24,82,0x70058,65,84,75,83,2,64,
    0x8004f,57,85,84,84,0,1,2,0x50081,57,86,74,85,0x4003d,11,87,13,0x4007f,6,91,78,0x50050,7,94,91,80,0x50081,7,95,24,94,0x70058,65,96,87,95,2,64,0x8004f,57,97,96,96,0,1,2,0x50081,57,98,86,97,0x5008e,57,
    99,98,55,0x200f9,50,0x200f8,100,0x50083,7,105,26,395,0x6000c,7,106,1,8,105,0x50081,7,108,106,395,0x50083,7,112,26,108,0x5008e,7,119,112,103,0x50083,7,121,396,119,0x50085,7,122,112,121,0x50081,7,124,
    397,122,0x50085,7,125,112,124,0x50085,7,129,112,112,0x5008e,7,132,112,130,0x50083,7,135,132,398,0x50085,7,136,129,135,0x50081,7,138,396,136,0x50083,7,146,399,132,0x50085,7,147,112,146,0x50081,7,149,
    395,147,0x50085,7,150,112,149,0x50083,7,158,119,395,0x50085,7,159,129,158,0x50081,7,163,138,150,0x50081,7,167,106,397,0x50088,7,169,167,20,0x50088,7,174,150,163,0x50081,7,175,108,174,0x50088,7,177,175,
    20,0x50081,7,181,106,398,0x50088,7,183,181,20,0x4003d,11,184,13,0x70058,65,186,184,177,2,64,0x8004f,57,187,186,186,0,1,2,0x50051,6,189,163,0,0x5008e,57,190,187,189,0x50051,6,192,163,1,0x5008e,57,193,
    190,192,0x4003d,11,194,13,0x50051,6,196,177,0,0x50051,6,198,169,1,0x50050,7,199,196,198,0x70058,65,200,194,199,2,64,0x8004f,57,201,200,200,0,1,2,0x50051,6,203,125,1,0x5008e,57,204,201,203,0x4003d,11,
    205,13,0x50051,6,209,183,1,0x50050,7,210,196,209,0x70058,65,211,205,210,2,64,0x8004f,57,212,211,211,0,1,2,0x50051,6,214,159,1,0x5008e,57,215,212,214,0x50081,57,216,204,215,0x5008e,57,219,216,189,
    0x50081,57,220,193,219,0x4003d,11,221,13,0x50051,6,223,169,0,0x50051,6,225,177,1,0x50050,7,226,223,225,0x70058,65,227,221,226,2,64,0x8004f,57,228,227,227,0,1,2,0x50051,6,230,125,0,0x5008e,57,231,228,
    230,0x4003d,11,232,13,0x50051,6,234,183,0,0x50050,7,237,234,225,0x70058,65,238,232,237,2,64,0x8004f,57,239,238,238,0,1,2,0x50051,6,241,159,0,0x5008e,57,242,239,241,0x50081,57,243,231,242,0x5008e,57,
    246,243,192,0x50081,57,247,220,246,0x4003d,11,248,13,0x70058,65,250,248,169,2,64,0x8004f,57,251,250,250,0,1,2,0x5008e,57,254,251,230,0x5008e,57,257,254,203,0x4003d,11,258,13,0x50050,7,263,234,198,
    0x70058,65,264,258,263,2,64,0x8004f,57,265,264,264,0,1,2,0x5008e,57,268,265,241,0x5008e,57,271,268,203,0x50081,57,272,257,271,0x4003d,11,273,13,0x50050,7,278,223,209,0x70058,65,279,273,278,2,64,
    0x8004f,57,280,279,279,0,1,2,0x5008e,57,283,280,230,0x5008e,57,286,283,214,0x50081,57,287,272,286,0x4003d,11,288,13,0x70058,65,290,288,183,2,64,0x8004f,57,291,290,290,0,1,2,0x5008e,57,294,291,241,
    0x5008e,57,297,294,214,0x50081,57,298,287,297,0x50081,57,300,247,298,0x4003d,11,302,13,0x50088,7,305,108,20,0x70058,65,306,302,305,2,64,0x8004f,57,307,306,306,0,1,2,0x4003d,11,309,13,0x50081,7,312,106,
    400,0x50088,7,314,312,20,0x70058,65,315,309,314,2,64,0x8004f,57,316,315,315,0,1,2,0x4003d,11,318,13,0x50081,7,321,106,401,0x50088,7,323,321,20,0x70058,65,324,318,323,2,64,0x8004f,57,325,324,324,0,1,2,
    0x4003d,11,327,13,0x50081,7,330,106,402,0x50088,7,332,330,20,0x70058,65,333,327,332,2,64,0x8004f,57,334,333,333,0,1,2,0x7000c,57,338,1,37,307,316,0x7000c,57,341,1,37,325,334,0x7000c,57,342,1,37,338,
    341,0x7000c,57,345,1,40,307,316,0x7000c,57,348,1,40,325,334,0x7000c,57,349,1,40,345,348,0x8000c,57,350,1,43,300,342,349,0x200f9,50,0x200f8,50,0x700f5,57,394,99,49,350,100,0x50051,6,354,394,0,0x50051,6,
    355,394,1,0x50051,6,356,394,2,0x70050,65,357,354,355,356,117,0x3003e,352,357,65789,65592};
static void scale(VkCommandBuffer q, D3dObj* bb, VkImageView to) {
    static VkDescriptorSetLayout sl; static VkPipelineLayout pl; static VkPipeline pipe; static VkFormat made; static VkSampler samp; static VkDescriptorSet set; static uint32_t set_id;
    if (!sl) {
        VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; i.minFilter = i.magFilter = VK_FILTER_LINEAR; i.addressModeU = i.addressModeV = i.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; VK(vkCreateSampler(dev, &i, 0, &samp));
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &samp}; VkDescriptorSetLayoutCreateInfo c{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 1, &b}; VK(vkCreateDescriptorSetLayout(dev, &c, 0, &sl));
        VkPipelineLayoutCreateInfo l{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &sl}; VK(vkCreatePipelineLayout(dev, &l, 0, &pl));
    }
    if (made != chain_format) {
        VkShaderModuleCreateInfo a{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof SCALE_VS, SCALE_VS}, b{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof SCALE_PS, SCALE_PS}; VkShaderModule x, y; VK(vkCreateShaderModule(dev, &a, 0, &x)); VK(vkCreateShaderModule(dev, &b, 0, &y));
        VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, x, "main"}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, y, "main"}};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, 0, 1, 0}; VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.lineWidth = 1; VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba{}; ba.colorWriteMask = 15; VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = 1; cb.pAttachments = &ba;
        static const VkDynamicState DY[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, 0, 0, 2, DY}; VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, 1, &chain_format};
        VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vi, &ia, 0, &vp, &rs, &ms, nullptr, &cb, &dy, pl}; VK(vkCreateGraphicsPipelines(dev, vk_cache, 1, &pi, 0, &pipe)); made = chain_format;
    }
    Gpu* t = g(bb);
    if (!t->view) { VkImageViewCreateInfo w{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, t->img, VK_IMAGE_VIEW_TYPE_2D, t->fmt, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}; VK(vkCreateImageView(dev, &w, 0, &t->view)); }
    if (set_id != t->id) { VkDescriptorPool p; set = new_set(sl, p); set_id = t->id; VkDescriptorImageInfo ii{samp, t->view, VK_IMAGE_LAYOUT_GENERAL}; VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii}; vkUpdateDescriptorSets(dev, 1, &w, 0, 0); }
    VkRenderingAttachmentInfo c{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; c.imageView = to; c.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; c.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRect2D r{{}, chain_size}; VkRenderingInfo i{VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, r, 1, 0, 1, &c}; VkViewport v{0, 0, (float)r.extent.width, (float)r.extent.height, 0, 1};
    vkCmdBeginRendering(q, &i); vkCmdBindPipeline(q, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); vkCmdBindDescriptorSets(q, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &set, 0, 0); vkCmdSetViewport(q, 0, 1, &v); vkCmdSetScissor(q, 0, 1, &r); vkCmdDraw(q, 3, 1, 0, 0); vkCmdEndRendering(q);
}
static double busy_ms;                                          // the worker's time, waits included
// Where the time of each frame went, for the log. A long one missed at least one turn of a 60 Hz display; it counts for what took most of it.
static struct Pace {
    enum { GAME, RENDERER, PIPELINES, GPU, DISPLAY, CAUSES }; float ms[300], worst = 0; uint32_t n = 0, late[CAUSES] = {}; char why[160] = "";
    Clock::time_point last; double busy = 0, wait = 0, pipes = 0; bool on = false;
    void frame() {
        auto now = Clock::now(); double all = std::chrono::duration<double, std::milli>(now - last).count(), b = busy_ms - busy, w = waited - wait, p = stall_all - pipes; last = now; busy = busy_ms; wait = waited; pipes = stall_all;
        if (!on) { on = true; return; }
        if (n < 300) ms[n++] = all;
        if (all < 25) return;
        double t[CAUSES] = {all - b, b - w - p, p, gpu_last > 15.5 ? w : 0, gpu_last > 15.5 ? 0 : w}; int c = std::max_element(t, t + CAUSES) - t; late[c]++;
        if (all > worst) worst = all, snprintf(why, sizeof why, "; the worst: game %.0f, renderer %.0f, pipelines %.0f, waiting %.0f, GPU %.1f, %u draws%s", t[GAME], t[RENDERER], p, w, gpu_last, draws, rt_loading() ? ", reading files" : "");
    }
    std::string text() {                                       // and starts afresh
        if (!n) return ""; std::sort(ms, ms + n); char b[400];
        snprintf(b, sizeof b, "; frames of %.1f ms, 95%% in %.1f, 99%% in %.1f, all in %.1f; long: %u game, %u renderer, %u pipelines, %u GPU, %u display%s", ms[n / 2], ms[n * 95 / 100], ms[n * 99 / 100], ms[n - 1], late[0], late[1], late[2], late[3], late[4], why);
        n = 0; worst = 0; *why = 0; memset(late, 0, sizeof late); return b;
    }
    void afresh() { busy = wait = 0; }                         // the sums it reads start at 0 again
} pace;
static void do_present(D3dObj* bb, uint32_t interval) {
    rt_alive(); rt_first_picture();
    if (!g(bb)) return;
    STEP("frame %u: %u clears waiting", (uint32_t)frame_no, (uint32_t)clears.size()); pace.frame();
    static uint32_t no; static uint32_t shot = getenv("JC2_SHOT") ? atoi(getenv("JC2_SHOT")) : 0; static bool shot_out = getenv("JC2_SHOTOUT"); static auto t0 = Clock::now(); no++;       // JC2_SHOT=n: save every nth frame as frame_<number>.bmp; JC2_SHOTOUT=1: screenshots of the scaled output
    static uint64_t all_draws; all_draws += draws;
    if (no % 300 == 0) {
        VmaBudget bu[VK_MAX_MEMORY_HEAPS]; vmaGetHeapBudgets(vma, bu); const VkPhysicalDeviceMemoryProperties* mp; vmaGetMemoryProperties(vma, &mp); uint32_t blocks = 0; uint64_t bytes = 0; for (uint32_t k = 0; k < mp->memoryHeapCount; k++) blocks += bu[k].statistics.blockCount, bytes += bu[k].statistics.blockBytes;
        std::unique_lock l(pipe_mx); uint32_t st = stalls; double sm = stall_ms; stalls = 0; stall_ms = 0; uint32_t left = to_make.size(); l.unlock();
        rt_log("frame %u: %u draws, %.1f ms, %u pipelines; %.0f draws and %.2f ms of renderer a frame, %.2f waiting; GPU %.2f ms, %.2f at worst; %u pipelines made late in %.0f ms; %u sets, %u memory blocks, %llu MB%s; %u pipelines still to make", no, draws, ms_since(t0) / 300, (uint32_t)pipes_used, all_draws / 300., (busy_ms - waited) / 300, waited / 300, gpu_ms / 300, gpu_worst, st, sm, (uint32_t)sets.size(), blocks, (unsigned long long)(bytes >> 20), pace.text().c_str(), left); t0 = Clock::now(); busy_ms = waited = gpu_ms = gpu_worst = 0; pace.afresh(); all_draws = 0;
    }
    static Clock::time_point shown_at; bool few = draws < 60; playing = draws > 300 && !rt_loading(); fr->draws = draws; draws = 0; if (no % 600 == 0) drop_old_sets();
    std::string want = win_shot(); if (want.empty() && shot && no % shot == 0) want = "frame_" + std::to_string(no);
    VmaAllocation shot_mem; void* shot_p; VkBuffer shot_buf = nullptr; auto name = [&] { return rt_user + "/" + want + ".bmp"; };
    if (!want.empty() && !shot_out) {
        uint32_t w = bb->d(0), h = bb->d(1); VkBuffer b = new_buffer(w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, shot_mem, &shot_p); between();
        VkBufferImageCopy c{0, 0, 0, layers(bb, 0), {}, {w, h, 1}}; vkCmdCopyImageToBuffer(cmd(), g(bb)->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &c); finish(); save_bmp(name().c_str(), (uint8_t*)shot_p, w, h); vmaDestroyBuffer(vma, b, shot_mem);
    }
    static bool free_run = getenv("JC2_NOVSYNC"); interval = interval && !free_run ? 1 : 0;
    static const bool blind = left_out("JC2_NOPRESENT"); if (blind) { submit(nullptr, nullptr); std::this_thread::sleep_for(std::chrono::milliseconds(16)); open_frame(); return; }      // for finding faults
    // The game loads a little with every frame: a loading screen shows only the frames the display has time for, so it runs as fast as it can
    if (few && chain && !(shot_out && !want.empty()) && rt_loading() && ms_since(shown_at) < 16) { submit(nullptr, nullptr); auto t = Clock::now(); open_frame(); waited += ms_since(t); return; }
    if (headless) { if (chain_size.width != out_width || chain_size.height != out_height) make_picture(); }
    else if (!chain || interval != chain_interval) chain_interval = interval, make_chain();
    uint32_t i = 0; VkResult r = headless ? VK_SUCCESS : VK_ERROR_OUT_OF_DATE_KHR; auto t = Clock::now();
    for (int n = 0; n < 2 && r == VK_ERROR_OUT_OF_DATE_KHR; n++) { if (n) make_chain(); if (chain && chain_size.width && chain_size.height) r = vkAcquireNextImageKHR(dev, chain, ~0ull, fr->ready, 0, &i); }                // resized: make it anew and go on
    if (r < 0 && r != VK_ERROR_OUT_OF_DATE_KHR) fail("acquire", r);
    waited += ms_since(t); if (r == VK_ERROR_OUT_OF_DATE_KHR) { submit(nullptr, nullptr); open_frame(); return; }          // minimised: nothing to show it on
    STEP("to the screen"); note("to the screen"); bool stale = r == VK_SUBOPTIMAL_KHR; between();
    auto turn = [&](VkImageLayout a, VkImageLayout b) { VkImageMemoryBarrier x{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, a, b, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, chain_img[i], {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}; vkCmdPipelineBarrier(cmd(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &x); };
    VkExtent2D from{bb->d(0), bb->d(1)}; VkImageLayout l = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (from.width == chain_size.width && from.height == chain_size.height && g(bb)->samples == 1) {
        VkOffset3D e{(int)from.width, (int)from.height, 1}; VkImageBlit b{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{}, e}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{}, e}};
        turn(VK_IMAGE_LAYOUT_UNDEFINED, l); vkCmdBlitImage(cmd(), g(bb)->img, VK_IMAGE_LAYOUT_GENERAL, chain_img[i], l, 1, &b, VK_FILTER_NEAREST);
    } else l = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, turn(VK_IMAGE_LAYOUT_UNDEFINED, l), scale(cmd(), bb, chain_view[i]);
    if (!want.empty() && shot_out) {
        shot_buf = new_buffer(chain_size.width * chain_size.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, shot_mem, &shot_p); turn(l, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); l = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkBufferImageCopy c{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {chain_size.width, chain_size.height, 1}}; vkCmdCopyImageToBuffer(cmd(), chain_img[i], l, shot_buf, 1, &c);
    }
    if (!headless) turn(l, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    VkExtent2D size = chain_size; Frame* f = fr; if (headless) submit(nullptr, nullptr); else submit(fr->ready, chain_done[i]);
    t = Clock::now();
    if (!headless) { STEP("showing"); VkPresentInfoKHR p{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, 0, 1, &chain_done[i], 1, &chain, &i}; r = vkQueuePresentKHR(queue, &p); if (r < 0 && r != VK_ERROR_OUT_OF_DATE_KHR) fail("present", r); STEP("shown"); }
    shown_at = Clock::now();
    if (shot_buf) { VK(vkWaitForFences(dev, 1, &f->fence, 1, ~0ull)); save_bmp(name().c_str(), (uint8_t*)shot_p, size.width, size.height, chain_format == VK_FORMAT_B8G8R8A8_UNORM); vmaDestroyBuffer(vma, shot_buf, shot_mem); }
    if (r || stale) make_chain();
    waited += ms_since(t); Frame& next = frames[frame_no % 2]; t = Clock::now(); if (next.used) VK(vkWaitForFences(dev, 1, &next.fence, 1, ~0ull)); waited += ms_since(t); open_frame();
}

// ---- the ring of commands. Each starts with a word: what << 48 | object or value; data follows, or is on the heap if large ----
// State: 0 .. S_OBJECTS - 1 set an object, OP_VALUE + n a value. Only changes are sent, just before the draw that needs them.
enum : uint64_t { OP_VALUE = 0x400, OP_DRAW = 0x800, OP_WRITE, OP_SHADOW, OP_FILL, OP_COPY, OP_RESOLVE, OP_MIPS, OP_CLEAR, OP_CLEAR_DEPTH, OP_DEAD, OP_READ, OP_PRESENT, OP_SUBMIT, OP_WRAP };
static const uint64_t RING = 1 << 20;                           // words
static uint64_t ring[RING]; static bool threaded;
static uint64_t sent, shown, frame_end; static std::atomic<bool> writing{false};                                          // the writers' side, under Hold: written, and handed over
static std::atomic<uint64_t> ready_to{0}, done_to{0}, heap_bytes{0}; static std::atomic<bool> asleep{false}; static std::atomic<int> waiters{0};
static std::mutex ring_mx; static std::condition_variable ring_cv, done_cv;                                              // only for sleeping
static uint16_t obj_touch[S_OBJECTS], val_touch[V_VALUES];
static uint64_t at;                                             // the worker's place
static void done(uint64_t to) { os_shake(); done_to.store(to); if (waiters.load()) { std::lock_guard l(ring_mx); done_cv.notify_all(); } }
static void run(uint64_t to) {                                  // carry out what has been written up to there
    auto t = Clock::now(); const uint64_t PTR = (1ull << 48) - 1; uint64_t told = at;
    while (at != to) {
        uint64_t* q = ring + (at & (RING - 1)); uint64_t h = *q, op = h >> 48, v = h & PTR; D3dObj* o = (D3dObj*)v;
        if (op < S_OBJECTS) { if (S.obj[op] != o) S.obj[op] = o, touched |= obj_touch[op]; at++; continue; }
        if (op < OP_DRAW) { op -= OP_VALUE; if (S.val[op] != (uint32_t)v) S.val[op] = (uint32_t)v, touched |= val_touch[op]; at++; continue; }
        if (op == OP_DRAW) { at += 3; do_draw({(uint32_t)v, (uint32_t)q[2], (uint32_t)q[1], (int32_t)(q[1] >> 32), (uint32_t)(q[2] >> 32), (v >> 32 & 1) != 0}); if (at - told > 32768) done(told = at); continue; }
        uint32_t* w = (uint32_t*)(q + 1);
        switch (op) {
        case OP_WRITE: case OP_SHADOW: case OP_FILL: {
            uint32_t extra = op == OP_WRITE ? 1 : op == OP_FILL ? 5 : 0; size_t n = q[1]; uint8_t *big = (uint8_t*)q[2], *p = big ? big : (uint8_t*)(q + 3 + extra);
            if (op == OP_WRITE) do_write(o, q[3], n, p); else if (op == OP_SHADOW) do_shadow(o, p, n); else { Rows r; memcpy(&r, q + 3, sizeof r); do_fill(o, q[7], r, p); }
            if (big) { free(big); heap_bytes -= n; }
            at += 3 + extra + (big ? 0 : (n + 7) / 8); break;
        }
        case OP_COPY: do_copy(o, w[2], w + 4, (D3dObj*)q[1], w[3], w[7] ? w + 8 : nullptr); at += 8; break;
        case OP_RESOLVE: do_resolve(o, w[2], (D3dObj*)q[1], w[3]); at += 3; break;
        case OP_MIPS: do_mips(o); at++; break;
        case OP_CLEAR: { float c[4]; memcpy(c, w, 16); do_clear(o, c); at += 3; break; }
        case OP_CLEAR_DEPTH: { float z; memcpy(&z, w, 4); do_clear_depth(o, w[1], z, w[2]); at += 3; break; }
        case OP_DEAD: fr->dead.push_back(o); if (Gpu* x = g(o); x && x->block.s.buf) fr->blocks.push_back(x->block), x->block = {}; at++; break;
        case OP_READ: do_read(o, (uint8_t*)q[1]); at += 2; break;
        case OP_PRESENT: { auto t2 = Clock::now(); busy_ms += std::chrono::duration<double, std::milli>(t2 - t).count(); t = t2; do_present(o, w[0]); at += 2; done(told = at); break; }
        case OP_SUBMIT: submit(nullptr, nullptr); open_frame(); at++; break;
        case OP_WRAP: at += RING - (at & (RING - 1)); break;
        }
    }
    busy_ms += ms_since(t); done(at);
}
static void worker() {
    for (;;) {
        uint64_t to = ready_to.load();
        for (int k = 0; k < 50 && to == at; k++) std::this_thread::yield(), to = ready_to.load();
        if (to == at) { std::unique_lock l(ring_mx); asleep = true; os_shake(); ring_cv.wait(l, [&] { return ready_to.load() != at; }); asleep = false; to = ready_to.load(); }
        os_shake(); rt_mark("drawing", (uint32_t)to); run(to); rt_mark("drawn", (uint32_t)to);
    }
}
struct Hold {                                                   // one writer at a time; hardly ever contended, as the game draws from one thread at a time
    Hold() { for (int n = 0; writing.exchange(true, std::memory_order_acquire); n++) if (n > 50) std::this_thread::yield(); }
    ~Hold() { writing.store(false, std::memory_order_release); }
};
static void show() {                                            // hand over what has been written
    if (shown == sent) return;
    shown = sent; if (!threaded) return run(sent);
    os_shake(); ready_to.store(sent); os_shake(); if (asleep.load()) { std::lock_guard l(ring_mx); ring_cv.notify_one(); }
}
template <class F> static void wait_until(F ready) {
    for (int k = 0; k < 20; k++) { if (ready()) return; std::this_thread::yield(); }
    waiters++; { std::unique_lock l(ring_mx); while (!ready()) { done_cv.wait_for(l, std::chrono::milliseconds(2)); if (ready()) break; l.unlock(); answer_messages(); l.lock(); } } waiters--;
}
static uint64_t* need(uint32_t n) {                             // room for a command of n words, in one piece
    uint64_t i = sent & (RING - 1), all = i + n > RING ? n + RING - i : n; static uint64_t seen;
    if (sent + all - seen > RING && sent + all - (seen = done_to.load()) > RING) { show(); wait_until([&] { return sent + all - (seen = done_to.load()) <= RING; }); }
    if (all != n) ring[i] = OP_WRAP << 48, sent += RING - i;
    uint64_t* q = ring + (sent & (RING - 1)); sent += n; return q;
}
static uint64_t word(uint64_t op, const void* o) { return op << 48 | (uint64_t)o; }
static uint8_t* data(uint64_t op, D3dObj* o, uint32_t extra, size_t n, uint64_t*& more) {                                // a command with n bytes of data; returns where they go
    bool big = n > 1 << 16; uint64_t* q = need(3 + extra + (big ? 0 : (n + 7) / 8)); q[0] = word(op, o); q[1] = n; q[2] = 0; more = q + 3; if (!big) return (uint8_t*)(q + 3 + extra);
    heap_bytes += n; uint8_t* p = (uint8_t*)malloc(n); q[2] = (uint64_t)p; return p;
}
static void large() { if (heap_bytes > 256 << 20) { show(); wait_until([] { return heap_bytes < 128 << 20; }); } }       // after a command with data
static void write(D3dObj* o, uint32_t to, uint32_t n, const void* p) { uint64_t* m; uint8_t* d = data(OP_WRITE, o, 1, n, m); *m = to; memcpy(d, p, n); large(); }
static void send_state(GfxState& s) {
    for (uint32_t k = 0; k < sizeof s.obj_new / 8; k++) for (uint64_t m = std::exchange(s.obj_new[k], 0); m; m &= m - 1) {
        uint32_t n = 64 * k + __builtin_ctzll(m); ObjEntry* e = d3d_entry(s.obj[n]); if (e && e->dirty) e->dirty = 0, write(e->o, 0, e->o->bytes, G(e->o->data));
        *need(1) = word(n, e ? e->o : nullptr);
    }
    for (uint64_t m = std::exchange(s.val_new, 0); m; m &= m - 1) { uint32_t n = __builtin_ctzll(m); *need(1) = (OP_VALUE + n) << 48 | s.val[n]; }
}
void gfx_draw(GfxState& s, const DrawCall& c) {
    if (!dev || !c.count || !c.instances) return;
    Hold h; send_state(s); uint64_t* q = need(3); q[0] = OP_DRAW << 48 | (uint64_t)c.indexed << 32 | c.count; q[1] = (uint64_t)(uint32_t)c.base << 32 | c.start; q[2] = (uint64_t)c.first_instance << 32 | c.instances;
    if (sent - shown > 4096) show();
}
void gfx_written(GfxState& s, D3dObj* o, uint32_t sub) {
    Gpu* t = g(o); if (!t || !o->data) return;
    Hold h; uint64_t* m;
    if (t->back) { size_t n = guest_bytes(o); o->gpu_wrote = false; memcpy(data(OP_SHADOW, o, 0, n, m), G(o->data), n); return large(); }
    if (o->bytes) {                                             // sent when a draw is about to use it
        d3d_entry(o->p)->dirty = 1; for (uint32_t k = 0; k < S_SRV; k++) if (s.obj[k] == o->p) s.obj_new[k >> 6] |= 1ull << (k & 63);
        return;
    }
    Rows r; Sub l = d3d_sub(o, sub); if (!rows_of(o, sub, nullptr, r)) return;
    uint8_t* d = data(OP_FILL, o, 5, r.bytes(), m); memcpy(m, &r, sizeof r); m[4] = sub; pack(d, r, {o->data + l.offset, l.pitch, l.slice}); large();
}
void gfx_update(D3dObj* o, uint32_t sub, const uint32_t* box, SubData d) {
    if (!g(o)) return;
    Hold h; if (o->bytes) { uint32_t a = box ? box[0] : 0, e = std::min(box ? box[3] : o->bytes, o->bytes); if (e > a) write(o, a, e - a, G(d.data)); return; }
    Rows r; uint64_t* m; if (!rows_of(o, sub, box, r)) return;
    uint8_t* p = data(OP_FILL, o, 5, r.bytes(), m); memcpy(m, &r, sizeof r); m[4] = sub; pack(p, r, d); large();
}
static void send_dirty(D3dObj* o) { if (!o->bytes) return; ObjEntry* e = d3d_entry(o->p); if (e && e->dirty) e->dirty = 0, write(o, 0, o->bytes, G(o->data)); }     // before anything but a draw uses a buffer
void gfx_copy(D3dObj* a, uint32_t as, const uint32_t at_[3], D3dObj* b, uint32_t bs, const uint32_t* box) {
    if (!g(a) || !g(b)) return;
    Hold h; send_dirty(b); send_dirty(a); if (g(a)->back) a->gpu_wrote = true;
    uint64_t* q = need(8); q[0] = word(OP_COPY, a); q[1] = (uint64_t)b; uint32_t* w = (uint32_t*)(q + 1); w[2] = as; w[3] = bs; memcpy(w + 4, at_, 12); w[7] = box != nullptr; if (box) memcpy(w + 8, box, 24);
}
void gfx_resolve(D3dObj* a, uint32_t as, D3dObj* b, uint32_t bs) { if (!g(a) || !g(b)) return; Hold h; uint64_t* q = need(3); q[0] = word(OP_RESOLVE, a); q[1] = (uint64_t)b; q[2] = (uint64_t)bs << 32 | as; }
void gfx_mips(D3dObj* v) { if (!g(v)) return; Hold h; *need(1) = word(OP_MIPS, v); }
void gfx_clear(D3dObj* v, const float* c) { if (!g(v)) return; Hold h; uint64_t* q = need(3); q[0] = word(OP_CLEAR, v); memcpy(q + 1, c, 16); }
void gfx_clear_depth(D3dObj* v, uint32_t what, float z, uint8_t s) { if (!g(v)) return; Hold h; uint64_t* q = need(3); q[0] = word(OP_CLEAR_DEPTH, v); uint32_t* w = (uint32_t*)(q + 1); memcpy(w, &z, 4); w[1] = what; w[2] = s; }
void gfx_destroyed(GfxState& s, D3dObj* const* o, size_t n) {
    if (!dev) { for (size_t k = 0; k < n; k++) delete o[k]; return; }
    Hold h; send_state(s); for (size_t k = 0; k < n; k++) *need(1) = word(OP_DEAD, o[k]);                                 // first the state, so that the worker has none of them bound
}
void gfx_read(D3dObj* o, uint32_t) {                            // waits for the GPU, if it has written there since the last time
    Gpu* t = g(o); if (!t || !t->back || !o->gpu_wrote) return;
    uint64_t end; { Hold h; o->gpu_wrote = false; uint64_t* q = need(2); q[0] = word(OP_READ, o); q[1] = (uint64_t)G(o->data); show(); end = sent; }
    wait_until([&] { return done_to.load() >= end; });
}
static void submit_soon() { Hold h; *need(1) = OP_SUBMIT << 48; show(); }
void gfx_present(D3dObj* bb, uint32_t interval) {               // returns when the frame before this one is on its way: at most two are in the making
    if (!dev || !g(bb)) return;
    uint64_t before; { Hold h; uint64_t* q = need(2); q[0] = word(OP_PRESENT, bb); q[1] = interval; show(); before = std::exchange(frame_end, sent); }
    wait_until([&] { return done_to.load() >= before; });
}
#ifdef GFX_TIMING                                               // for tests: says where things stand when no frame has come for 3 s
static const char* place = "";
static void watchdog() { uint64_t last = 0; for (int n = 0;;) { std::this_thread::sleep_for(std::chrono::seconds(1)); uint64_t d = done_to.load(); if (d != last) { last = d; n = 0; } else if (++n == 3) rt_log("HANG: sent %llu shown %llu ready %llu done %llu at %llu op %llx asleep %d waiters %d writing %d heap %llu place %s", (unsigned long long)sent, (unsigned long long)shown, (unsigned long long)ready_to.load(), (unsigned long long)d, (unsigned long long)at, (unsigned long long)(ring[at & (RING - 1)] >> 48), (int)asleep.load(), waiters.load(), (int)writing.load(), (unsigned long long)heap_bytes.load(), place); } }
#endif

// ---- start ----
static VKAPI_ATTR VkBool32 VKAPI_CALL message(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
    static std::mutex m; std::lock_guard l(m); static std::map<std::string, int> n; int k = ++n[d->pMessageIdName ? d->pMessageIdName : "?"]; if (k <= 2) rt_log("vulkan: %.1500s", d->pMessage); return 0;
}
bool gfx_init() {
    if (dev) return true;
    PFN_vkGetInstanceProcAddr get = nullptr; std::vector<const char*> ex; uint32_t w0 = 0, h0 = 0, n; if (!gfx_surface(nullptr, get, ex, nullptr, w0, h0)) return rt_log("gfx: no Vulkan driver"), false;
#define X(n) n = (PFN_##n)get(nullptr, #n);
    VK_GLOBAL(X)
#undef X
    bool check = getenv("JC2_VALIDATE") != nullptr; if (check) ex.push_back("VK_EXT_debug_utils");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "jc2", 1, "jc2", 1, VK_API_VERSION_1_3}; const char* layer = "VK_LAYER_KHRONOS_validation";
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app, check ? 1u : 0u, &layer, (uint32_t)ex.size(), ex.data()}; VK(vkCreateInstance(&ii, 0, &inst));
#define X(n) n = (PFN_##n)get(inst, #n);
    VK_INSTANCE(X)
#undef X
    if (check && vkCreateDebugUtilsMessengerEXT) { VkDebugUtilsMessengerCreateInfoEXT d{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT}; d.messageSeverity = atoi(getenv("JC2_VALIDATE")) > 1 ? 0x1111 : 0x1100; d.messageType = 7; d.pfnUserCallback = message; VkDebugUtilsMessengerEXT m; vkCreateDebugUtilsMessengerEXT(inst, &d, 0, &m); }
    w0 = h0 = 0; if (!gfx_surface(inst, get, ex, &surface, w0, h0)) return rt_log("gfx: no surface to draw on: %s", plat_error()), false;
    vkEnumeratePhysicalDevices(inst, &n, 0); std::vector<VkPhysicalDevice> pd(n); vkEnumeratePhysicalDevices(inst, &n, pd.data());
    for (int pass = 0; pass < 2 && !phys; pass++) for (auto d : pd) {                   // a discrete GPU first
        vkGetPhysicalDeviceProperties(d, &gpu); if (gpu.apiVersion < VK_API_VERSION_1_3 || (!pass && gpu.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) continue;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &n, 0); std::vector<VkQueueFamilyProperties> q(n); vkGetPhysicalDeviceQueueFamilyProperties(d, &n, q.data());
        for (family = 0; family < n; family++) { VkBool32 ok = !surface; if (surface) vkGetPhysicalDeviceSurfaceSupportKHR(d, family, surface, &ok); if (ok && q[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) { phys = d; break; } }
        if (phys) break;
    }
    if (!phys) return rt_log("gfx: no GPU with Vulkan 1.3"), false;
    max_aniso = gpu.limits.maxSamplerAnisotropy; cb_align = std::max<uint32_t>(16, gpu.limits.minUniformBufferOffsetAlignment); cb_dynamic = std::min(28u, gpu.limits.maxDescriptorSetUniformBuffersDynamic);
    VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp); has_d24 = fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    // Wanted beyond what every Vulkan 1.3 driver has, each with a way around it. JC2_PLAIN=1 takes those ways, for testing.
    bool plain = getenv("JC2_PLAIN"); if (plain) cb_dynamic = 2;
    VkPhysicalDeviceRobustness2FeaturesEXT rb{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT}; VkPhysicalDeviceVulkan13Features v3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES}; VkPhysicalDeviceVulkan12Features v2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v3}; VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v2};
    vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr); std::vector<VkExtensionProperties> ep(n); vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, ep.data()); bool r2 = false, sc = false; for (auto& e : ep) r2 |= !strcmp(e.extensionName, "VK_EXT_robustness2"), sc |= !strcmp(e.extensionName, "VK_KHR_swapchain");
    headless = !surface || !sc;
    r2 &= !plain; if (r2) v3.pNext = &rb;
    vkGetPhysicalDeviceFeatures2(phys, &have); null_ok = r2 && rb.nullDescriptor; can_mirror_clamp = v2.samplerMirrorClampToEdge && !plain; const VkPhysicalDeviceFeatures& h = have.features;
    can.robustBufferAccess = 1; can.independentBlend = h.independentBlend; can.samplerAnisotropy = h.samplerAnisotropy; can.depthClamp = h.depthClamp; can.depthBiasClamp = h.depthBiasClamp; can.textureCompressionBC = h.textureCompressionBC; can.fillModeNonSolid = h.fillModeNonSolid; can.dualSrcBlend = h.dualSrcBlend; can.fullDrawIndexUint32 = h.fullDrawIndexUint32; can.imageCubeArray = h.imageCubeArray;
    if (!h.samplerAnisotropy) max_aniso = 1;
    if (!h.textureCompressionBC) rt_log("gfx: this GPU cannot read the game's compressed textures");
    bool rb2 = r2 && rb.robustBufferAccess2; rb = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, 0, rb2, 0, null_ok};             // reads past a buffer give zero; unbound resources read as zero
    v3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, r2 ? &rb : nullptr}; v3.dynamicRendering = v3.synchronization2 = v3.shaderDemoteToHelperInvocation = 1; v2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v3}; v2.samplerMirrorClampToEdge = can_mirror_clamp;
    float pr = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, family, 1, &pr}; std::vector<const char*> de; if (!headless) de.push_back("VK_KHR_swapchain"); if (r2) de.push_back("VK_EXT_robustness2"); VkDevice made;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v2, 0, 1, &qi, 0, 0, (uint32_t)de.size(), de.data(), &can}; VK(vkCreateDevice(phys, &di, 0, &made));
#define X(n) n = (PFN_##n)vkGetDeviceProcAddr(made, #n);
    VK_DEVICE(X)
#undef X
    vkGetDeviceQueue(made, family, 0, &queue);
    VmaVulkanFunctions vf{}; vf.vkGetInstanceProcAddr = get; vf.vkGetDeviceProcAddr = vkGetDeviceProcAddr; VmaAllocatorCreateInfo vc{}; vc.physicalDevice = phys; vc.device = made; vc.instance = inst; vc.vulkanApiVersion = VK_API_VERSION_1_3; vc.pVulkanFunctions = &vf;
    if (const char* e = getenv("JC2_MEMBLOCK")) vc.preferredLargeHeapBlockSize = (VkDeviceSize)atoi(e) << 20;      // for finding faults: MB asked of the driver at a time
    static PFN_vkAllocateMemory allocate = (PFN_vkAllocateMemory)vkGetDeviceProcAddr(made, "vkAllocateMemory"); static PFN_vkFreeMemory release = (PFN_vkFreeMemory)vkGetDeviceProcAddr(made, "vkFreeMemory");
    if (steps_on()) {
        vf.vkAllocateMemory = [](VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* c, VkDeviceMemory* m) -> VkResult { rt_log("memory: asking for %u KB of type %u", (uint32_t)(i->allocationSize >> 10), i->memoryTypeIndex); VkResult r = allocate(d, i, c, m); rt_log("memory: result %d", r); return r; };
        vf.vkFreeMemory = [](VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks* c) { rt_log("memory: giving back"); release(d, m, c); rt_log("memory: given back"); };
    }
    VK(vmaCreateAllocator(&vc, &vma)); dev = made;
    if (gpu.limits.timestampComputeAndGraphics) { VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, 0, 0, VK_QUERY_TYPE_TIMESTAMP, 4}; VK(vkCreateQueryPool(dev, &qi, 0, &stamps)); }
    for (Frame& x : frames) {
        new_commands(x.pool, x.cmd); x.constants.unit = 4 << 20;
        VkFenceCreateInfo e{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VK(vkCreateFence(dev, &e, 0, &x.fence)); VkSemaphoreCreateInfo q{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VK(vkCreateSemaphore(dev, &q, 0, &x.ready));
    }
    auto fill_ = [](uint16_t* t, uint32_t from, uint32_t n, uint16_t v) { while (n--) t[from++] = v; };
    fill_(obj_touch, S_VB, 16, T_VB); obj_touch[S_IB] = T_IB; obj_touch[S_LAYOUT] = obj_touch[S_BLEND] = obj_touch[S_DEPTH] = T_PIPE; obj_touch[S_VS] = obj_touch[S_PS] = T_PROGRAM; obj_touch[S_RASTER] = T_PIPE | T_SCISSOR; fill_(obj_touch, S_CB, 28, T_CONSTANTS); fill_(obj_touch, S_SRV, 288, T_VIEWS); fill_(obj_touch, S_RTV, 9, T_TARGETS);
    fill_(val_touch, V_STRIDE, 16, T_PIPE); fill_(val_touch, V_OFFSET, 16, T_VB); val_touch[V_IBFORMAT] = val_touch[V_IBOFFSET] = T_IB; val_touch[V_TOPOLOGY] = val_touch[V_MASK] = T_PIPE; val_touch[V_STENCIL] = T_STENCIL; fill_(val_touch, V_FACTOR, 4, T_FACTOR); fill_(val_touch, V_VIEWPORT, 6, T_VIEWPORT); fill_(val_touch, V_SCISSOR, 4, T_SCISSOR);
    start_pipelines(); open_frame(); threaded = !getenv("JC2_GFXTHREAD") || atoi(getenv("JC2_GFXTHREAD")); if (threaded) os_thread(worker, STACK);
#ifdef GFX_TIMING
    os_thread(watchdog, STACK);
#endif
    rt_log("gpu: %s; commands %s, %u dynamic constant buffers, null descriptors %d", gpu.deviceName, threaded ? "on their own thread" : "on the game's threads", cb_dynamic, null_ok); return true;
}
#else                                                           // no Vulkan headers: the game runs, nothing is drawn
static void window_size(uint32_t, uint32_t) {}
bool gfx_init() { return true; }
void gfx_created(D3dObj*, const SubData*) {}
void gfx_destroyed(GfxState&, D3dObj* const* o, size_t n) { for (size_t k = 0; k < n; k++) delete o[k]; }
void gfx_written(GfxState&, D3dObj*, uint32_t) {}
void gfx_read(D3dObj*, uint32_t) {}
void gfx_update(D3dObj*, uint32_t, const uint32_t*, SubData) {}
void gfx_copy(D3dObj*, uint32_t, const uint32_t*, D3dObj*, uint32_t, const uint32_t*) {}
void gfx_resolve(D3dObj*, uint32_t, D3dObj*, uint32_t) {}
void gfx_mips(D3dObj*) {}
void gfx_clear(D3dObj*, const float*) {}
void gfx_clear_depth(D3dObj*, uint32_t, float, uint8_t) {}
void gfx_draw(GfxState&, const DrawCall&) {}
void gfx_present(D3dObj*, uint32_t) {}
#endif
