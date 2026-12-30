// SPDX-License-Identifier: GPL-3.0-or-later
// Memory pools as Vulkan memory. A pool's storage is the game's own memory (a view of the runtime's pagefile-backed heap); it is
// imported with VK_EXT_external_memory_host and wrapped in one VkBuffer, so a GPU address (= host address) resolves to
// (buffer, offset) with no copy, and anything the GPU writes (compute, copies, queries, events) is visible to the CPU through
// the same pages. Measured on the RTX 3080 and the UHD 770 with MapViewOfFile views: imports work with 4096-byte alignment,
// and GPU writes are visible through every view of the section.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <new>
#include <unordered_map>
#include <unordered_set>

#include "../vk_memory.h"
#include "nxrt/config.h"
#include "nxrt/ftrace.h"
#include "nxrt/log.h"
#include "nxrt/gauge.h"
#include "nxrt/memory.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/write_watch.h"
#include "vk_gauges.h"
#include "nvn_gpu_internal.h"
#include "nvn_pool_standin.h"
#include "nvn_merge.h"
#include "nvn_bind_plan.h"
#include "nvn_guest_read.h"
#include "nvn_mirror_cap.h"
#include "nvn_range_memo.h"
#include "nvn_pool_policy.h"
#ifndef _WIN32
#include <sys/uio.h>
#include <sys/mman.h>
#include <unistd.h>
#include "nxrt/win_compat.h"
#endif

namespace nxrt::nvn::be {

namespace gpu { struct Mirror; }

// One Vulkan import of a byte range of a pool: its own private view, VkDeviceMemory and VkBuffer.
struct PoolChunk {
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    void* view = nullptr;             // private small view of the heap section the import goes through (nullptr: imported at its own address)
    uint64_t off = 0;                 // pool offset (from PoolGpu::base) of byte 0 of the import
    VkDeviceSize size = 0;
    bool tried = false;               // import attempted
    bool failed = false;
    bool counted = false;             // in g_imported_bytes
    bool held = false;                // the pages at held_at are kept for the driver (HostHold)
    const void* held_at = nullptr;
    gpu::StandIn* standin = nullptr;  // buffer: memory of our own, the driver did not take the pool's
};

// A pool is imported whole (one chunk; the background importer does it) or, when it is larger than one chunk ([nvn] pool_import_chunk_mb), in
// chunks imported on the render thread the first time an address in them is resolved. Chunk k covers pool bytes [k*stride, k*stride + clen):
// neighbouring chunks overlap by clen - stride bytes, so any range that short lies wholly in one chunk. Each chunk goes through its own private
// view of the section (never the same host pointer twice: the spec lets a driver refuse importing the same pointer again). A longer range
// that crosses a stride boundary gets a span: one more import over the strides it touches (rare; logged).
struct PoolGpu {
    uint8_t* base = nullptr;          // aligned start of the pool's imports
    VkDeviceSize size = 0;            // aligned size
    bool failed = false;
    bool viewed = false;              // imports go through private views of the heap section (the mirror needs that)
    int flags = 0;
    uint64_t stride = 0;              // chunk k starts at k * stride (whole import: stride = size)
    uint64_t clen = 0;                // bytes per chunk (the last one may be shorter)
    std::vector<PoolChunk> chunks;
    std::deque<PoolChunk> spans;      // imports of ranges longer than the overlap that cross a stride boundary (deque: stable addresses)
    gpu::Mirror* mirror = nullptr;  // device-local copy of the pages draws read (S38, [nvn] pool_mirror); render thread
    bool mirror_tried = false;
};

MemoryPool::~MemoryPool() {
    if (gpu) gpu::destroy_pool_gpu(gpu);
    gpu = nullptr;
    if (PoolGpu* pf = prefetched.exchange(nullptr)) gpu::destroy_pool_gpu(pf);   // imported in the background and never used
}

namespace gpu {
namespace {

constexpr const char* kTag = "nvn.pool";

VkBuffer g_dummy = VK_NULL_HANDLE;
gfx::Buffer g_dummy_buf;
std::once_flag g_dummy_once;
std::mutex g_log_mu;
std::unordered_set<uint64_t> g_logged;
std::mutex g_live_mu;
std::unordered_set<PoolGpu*> g_live;
nxrt::GaugeCounter g_gauge_pools_live("nvn.pools_live");   // pools imported and not yet destroyed (g_live)

// The memory type of a VK_EXT_external_memory_host import, from the types the driver allows for the pointer. Guest pools are CPU
// write-back RAM: a host-visible, coherent and cached type first, one without AMD's device-coherent / device-uncached flags
// before one with them, device-local at equal rank (from TwistTsai/xc2-ns2-recomp f560046). The lowest allowed index was taken
// before, which is the same type when the driver allows only one.
uint32_t pick_host_import_memory_type(const VkPhysicalDeviceMemoryProperties& mp, uint32_t type_bits) {
    uint32_t best = UINT32_MAX;
    int best_score = -1;
    const uint32_t count = mp.memoryTypeCount < VK_MAX_MEMORY_TYPES ? mp.memoryTypeCount : VK_MAX_MEMORY_TYPES;
    for (uint32_t i = 0; i < count; ++i) {
        if (!(type_bits & (1u << i))) continue;
        const VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if (f & VK_MEMORY_PROPERTY_PROTECTED_BIT) continue;
        const bool visible = (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
        const bool coherent = (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        const bool cached = (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
        int score = visible && coherent && cached ? 40 : visible && coherent ? 30 : coherent ? 20 : 10;
        if (!(f & (VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD))) score += 4;
        if (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) score += 2;
        if (score > best_score) best_score = score, best = i;
    }
    if (best != UINT32_MAX) return best;
    for (uint32_t i = 0; i < 32; ++i)
        if (type_bits & (1u << i)) return i;
    return UINT32_MAX;
}

// [nvn] pool_import_granule_mb (default 32, 4..256): the granularity of a pool import and of a device-local mirror chunk. Import strides
// are a multiple of it (so a mirror chunk always lies wholly in one import chunk). Every import pins the memory it covers in the driver
// (about a quarter of a millisecond per MiB), so a 32 MiB chunk costs ~8 ms and avoids allocating 64 MiB VRAM per sparse buffer pool.
uint64_t granule_bytes() {
    static const uint64_t s = [] {
        const int64_t mb = std::clamp<int64_t>(config_get_int("nvn", "pool_import_granule_mb", 32), 4, 256);
        return static_cast<uint64_t>(mb) << 20;
    }();
    return s;
}

// [nvn] pool_import_chunk_mb (default 32, rounded up to a multiple of pool_import_granule_mb; 0 = import every pool whole). A pool larger than one chunk is imported
// in chunks of that many MiB plus a quarter of it overlapping the next chunk, each on the render thread the first time a draw, copy or texture
// touches it. vkAllocateMemory of an import pins every page of it (about a quarter of a millisecond per MiB) and a vkQueueSubmit2 running beside
// it waits: Pokopia's 3500 MiB graphics heap took ~0.9 s as one import, while draws read only a few MiB of it.
// [nvn] pool_chunk_unviewed (default auto -> on for NVIDIA, and non-NVIDIA under mirror_capture): pools imported at their own address (not in the heap's primary
// view: XC2 NS2's MapPhysicalMemory pools of 500 MiB - 2.5 GiB) are imported in chunks too. Overlapping chunks import the same host
// pages twice, which AMD's driver refused (VK_ERROR_INVALID_EXTERNAL_HANDLE on RX 9060 XT with [memory] heap_section = 0); under
// mirror_capture_on() unviewed chunks stay strictly disjoint (0 overlap), which lets an AMD card lazily import only the touched
// 32 MiB slices instead of pinning ~5.6 GiB of whole VAMM pools (fixes #162/#163). Combined with kMirrorCaptureOverlap = 12 MiB
// (covering 4K NV12 0xBDD800 SSBOs inside one mirror chunk) and cross-chunk transfer/SSBO handling, the 4K DLC film played cleanly
// on RX 6800 XT on 2026-12-02 (0 escapes, 60.0 fps); set [nvn] pool_chunk_unviewed = false to force whole-pool imports.
bool chunk_unviewed() {
    static const bool on = [] {
        if (nxrt::config_has("nvn", "pool_chunk_unviewed"))
            return config_get_bool("nvn", "pool_chunk_unviewed", false);
        return pool_chunk_unviewed_auto(device().properties().vendorID, mirror_capture_on());
    }();
    return on;
}

uint64_t import_stride() {
    static const uint64_t s = [] {
        const int64_t mb = std::max<int64_t>(0, config_get_int("nvn", "pool_import_chunk_mb", 32));
        const uint64_t b = static_cast<uint64_t>(mb) << 20;
        const uint64_t gran = granule_bytes();
        return b ? (b + gran - 1) / gran * gran : uint64_t{0};
    }();
    return s;
}
uint64_t import_overlap() { return import_stride() / 4; }

// Pages of an import stay mapped for the driver while it exists, whatever the game does with them (nxrt_gpu_hold). Windows pins them itself.
void host_drop([[maybe_unused]] const void* at, [[maybe_unused]] uint64_t size) {
#ifndef _WIN32
    nxrt_gpu_drop(at, size);
#endif
}
struct HostHold {   // for the import that is being made; dropped again unless it is kept
    const void* at;
    uint64_t size;
    bool keep = false;
    HostHold(const void* a, uint64_t n) : at(a), size(n) {
#ifndef _WIN32
        if (at) nxrt_gpu_hold(at, size);
#endif
    }
    ~HostHold() { if (at && !keep) host_drop(at, size); }
};

// [nvn] pool_unshared (default auto: on under Linux on other GPUs than NVIDIA's, with mirror_capture): pools at their own address (the game's
// MapPhysicalMemory pools) are not imported as long as something else will do. The GPU works on the copies anyway; what it writes there goes
// back through memory of our own, copied by the CPU once the submission has run (wb_apply), and what it read from the pool directly is read
// from the copy or uploaded.
//
// amdgpu waits for the GPU to go idle each time the kernel changes the page tables of imported memory, and finding the CPU's writes for a
// capture does that at every submit (win_compat_mem.cpp, ww_scan_reset_locked): XC3's render thread lost 4-6 ms a frame to it.
}  // namespace
bool pools_unshared() {
    static const bool on = [] {
        if (!mirror_capture_on()) return false;
#ifdef _WIN32
        const bool dflt = false;
#else
        const bool dflt = nxrt_ww_fast() && device().properties().vendorID != kVendorNvidia;
#endif
        const bool v = config_get_str("nvn", "pool_unshared", "auto") == "auto" ? dflt : config_get_bool("nvn", "pool_unshared", dflt);
        NXLOG_I(kTag, "pool_unshared: %s", v ? "on (the GPU gets the game's pools through copies, not by importing their memory)" : "off");
        return v;
    }();
    return on;
}
namespace {
Frame* g_cur_frame = nullptr;           // the submission being recorded (mirror_begin_submit)
const char* g_import_why = "";   // render thread: who asked for the pool's own memory last (log only)
int g_import_line = 0;

VkBufferUsageFlags pool_buffer_usage() {
    return VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
           VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
           (device().features().transform_feedback ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT : 0u);
}

// A pool that is not imported whole after all (refused) goes in parts of this size.
constexpr uint64_t kRefusedStride = 32ull << 20;
std::atomic<uint64_t> g_imported_bytes{0};
std::atomic<bool> g_no_more_imports{false};     // the driver takes no more memory (amdgpu: half of the RAM); each refusal can take seconds
bool may_import(uint64_t size) {
    if (!device().features().external_memory_host || g_no_more_imports.load(std::memory_order_relaxed)) return false;
    static const int64_t max_mb = config_get_int("nvn", "pool_import_max_mb", -1);
    return max_mb < 0 || g_imported_bytes.load(std::memory_order_relaxed) + size <= static_cast<uint64_t>(max_mb) << 20;
}

bool import_try(PoolGpu* g, PoolChunk& c, uint64_t off, uint64_t size, const char* what, size_t index, size_t count);

// Pool bytes [off, off + size) of g for the GPU: imported, or, when that is refused, memory of our own (nvn_pool_standin.h). False (c.failed) when
// neither works, on a thread other than the render thread, and for a large pool as a whole (it is cut up first).
// `own`: how much of it memory of our own takes (chunks overlap the next one when imported; two copies of the same bytes would not agree); 0: all.
enum class Take { Any, ImportOnly, OwnOnly };
bool import_range(PoolGpu* g, PoolChunk& c, uint64_t off, uint64_t size, const char* what, size_t index, size_t count, uint64_t own = 0, Take take = Take::Any) {
    if (take != Take::OwnOnly && may_import(size)) {
        if (import_try(g, c, off, size, what, index, count)) {
            g_imported_bytes.fetch_add(size, std::memory_order_relaxed);
            c.counted = true;
            return true;
        }
    } else {
        c.tried = c.failed = true;
        c.off = off;
        c.size = size;
    }
    if (take == Take::ImportOnly || !on_render_thread() || (take == Take::Any && off == 0 && size == g->size && size > kRefusedStride)) return false;
    if (own && own < size) size = c.size = own;
    if (c.view) mem::heap_private_view_unmap(std::exchange(c.view, nullptr));
    if (c.buffer) vkDestroyBuffer(device().device(), std::exchange(c.buffer, VkBuffer{VK_NULL_HANDLE}), nullptr);     // made, but could not be bound
    if (c.mem) vkFreeMemory(device().device(), std::exchange(c.mem, VkDeviceMemory{VK_NULL_HANDLE}), nullptr);
    c.standin = standin_create(g->base + off, size, pool_buffer_usage());
    if (!c.standin) {
        NXLOG_E(kTag, "pool %p %s %zu of %zu: no memory for a stand-in of %llu MiB either; what draws read there is empty", static_cast<void*>(g->base), what, index, count,
                static_cast<unsigned long long>(size >> 20));
        return false;
    }
    c.buffer = standin_buffer(c.standin);
    c.failed = false;
    static std::atomic<int> told{0};
    if (told.fetch_add(1) < 30)
        NXLOG_I(kTag, "pool %p %s %zu of %zu (%llu MiB): not imported, its bytes are copied to and from memory of our own", static_cast<void*>(g->base), what, index, count,
                static_cast<unsigned long long>(size >> 20));
    return true;
}

// Imports pool bytes [off, off + size) of g into c. False (c.failed) when it cannot.
bool import_try(PoolGpu* g, PoolChunk& c, uint64_t off, uint64_t size, const char* what, size_t index, size_t count) {
    c.tried = true;
    c.off = off;
    c.size = size;
    ft::Scope zs(ft::zone_id("pool.import"), 0, static_cast<uint32_t>(g->flags) << 16 | static_cast<uint32_t>(std::min<uint64_t>(size >> 20, 0xffff)));
    nxrt::HitchTimer ht(nxrt::kHpPoolImport);      // the hitch line: an import running beside a slow vkQueueSubmit2 shows here
    gfx::Device& dev = device();
    const uint64_t start = reinterpret_cast<uint64_t>(g->base) + off;

    // Import through a small private view of the same section pages when the range lies in the heap's primary view (see mem::heap_private_view).
    uint8_t* import_ptr = reinterpret_cast<uint8_t*>(start);
    if (g->viewed) {
        const uint64_t soff = start - mem::kHeapBase;
        const uint64_t voff = soff & ~(mem::kAllocGranularity - 1);
        const uint64_t delta = soff - voff;
        const uint64_t vsize = (delta + size + mem::kAllocGranularity - 1) & ~(mem::kAllocGranularity - 1);
        if (void* v = mem::heap_private_view(voff, std::min<uint64_t>(vsize, mem::heap_reserved() - voff))) {
            c.view = v;
            import_ptr = static_cast<uint8_t*>(v) + delta;
        }
    }

    // From before the import until it is freed: the game can give the memory back any time (a private view of the heap is ours alone).
    HostHold hold(c.view ? nullptr : import_ptr, size);

#if !defined(_WIN32) && defined(MADV_POPULATE_WRITE)
    // amdgpu faults untouched pages in itself, one by one, and waits a whole second each time that is disturbed (1 to 10 s for a pool; Slopinator99's
    // ScarletNX fork 44e6095cad64). The import pins them all anyway. An error changes nothing.
    madvise(import_ptr, size, MADV_POPULATE_WRITE);
#endif
    VkMemoryHostPointerPropertiesEXT hp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    VkResult r;
    const auto tm0 = std::chrono::steady_clock::now();
    { NXFT("pool.hostprops"); r = vkGetMemoryHostPointerPropertiesEXT(dev.device(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, import_ptr, &hp); }
    if (r != VK_SUCCESS || !hp.memoryTypeBits) {
        NXLOG_E(kTag, "vkGetMemoryHostPointerPropertiesEXT failed (%d) for %p (%s %zu of %zu)", static_cast<int>(r), reinterpret_cast<void*>(start), what, index, count);
        c.failed = true;
        return false;
    }
    static const VkPhysicalDeviceMemoryProperties mem_props = [&] {
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(dev.physical(), &mp);
        return mp;
    }();
    const uint32_t ty = pick_host_import_memory_type(mem_props, hp.memoryTypeBits);
    static std::atomic<bool> told_type{false};
    if (!told_type.exchange(true))
        NXLOG_I(kTag, "pool imports: memory type %u (flags %#x) of allowed %#x", ty, static_cast<unsigned>(mem_props.memoryTypes[ty].propertyFlags),
                hp.memoryTypeBits);
    VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    imp.pHostPointer = import_ptr;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp};
    mai.allocationSize = size;
    mai.memoryTypeIndex = ty;
    const auto tm1 = std::chrono::steady_clock::now();
    { NXFT("pool.alloc"); r = vkAllocateMemory(dev.device(), &mai, nullptr, &c.mem); }
    const auto tm2 = std::chrono::steady_clock::now();
    if (r == VK_ERROR_INVALID_EXTERNAL_HANDLE && on_render_thread()) {
        flush_deferred_destroys();
        { NXFT("pool.alloc"); r = vkAllocateMemory(dev.device(), &mai, nullptr, &c.mem); }
        if (r == VK_SUCCESS) {
            NXLOG_I(kTag, "importing pool %p %s %zu of %zu succeeded after draining deferred destroys", static_cast<void*>(g->base), what, index, count);
        }
    }
    if (r != VK_SUCCESS) {
        if (r == VK_ERROR_INVALID_EXTERNAL_HANDLE && !on_render_thread()) {
            NXLOG_W(kTag, "deferring pool %p %s %zu of %zu import to render thread after VK_ERROR_INVALID_EXTERNAL_HANDLE",
                    static_cast<void*>(g->base), what, index, count);
        } else {
            NXLOG_E(kTag, "importing pool %p %s %zu of %zu (offset 0x%llx, 0x%llx bytes) failed (%d)", static_cast<void*>(g->base), what, index, count,
                    static_cast<unsigned long long>(off), static_cast<unsigned long long>(size), static_cast<int>(r));
        }
        if ((r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) && size <= 2 * kRefusedStride && !g_no_more_imports.exchange(true))
            NXLOG_W(kTag, "the driver takes no more of the game's memory (%llu MiB so far): the rest is copied", static_cast<unsigned long long>(g_imported_bytes.load() >> 20));
        c.mem = VK_NULL_HANDLE;
        c.failed = true;
        return false;
    }
    hold.keep = c.held = hold.at != nullptr;
    c.held_at = hold.at;
    vk_gauge_memory_allocs().add(1);
    vk_gauge_memory_bytes().add(static_cast<int64_t>(size));
    VkExternalMemoryBufferCreateInfo ebi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    ebi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &ebi};
    bci.size = size;
    bci.usage = pool_buffer_usage();
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    r = vkCreateBuffer(dev.device(), &bci, nullptr, &c.buffer);
    if (r == VK_SUCCESS) vk_gauge_buffers().add(1);
    else c.buffer = VK_NULL_HANDLE;
    if (r == VK_SUCCESS) r = vkBindBufferMemory(dev.device(), c.buffer, c.mem, 0);
    if (r != VK_SUCCESS) {
        NXLOG_E(kTag, "buffer over pool %p %s %zu of %zu failed (%d)", static_cast<void*>(g->base), what, index, count, static_cast<int>(r));
        c.failed = true;
        return false;
    }
    counters().pools_imported.fetch_add(1);
    if (pools_unshared() && !g->viewed) {   // each one makes the captures wait for the GPU when the CPU writes there: worth knowing who needs it
        static std::atomic<int> told{0};
        if (told.fetch_add(1) < 60) {
            const char* f = std::strrchr(g_import_why, '/');
            NXLOG_I(kTag, "pool_unshared: %llu KiB at %p imported all the same, for %s:%d", static_cast<unsigned long long>(size >> 10),
                    reinterpret_cast<void*>(start), f ? f + 1 : g_import_why, g_import_line);
        }
    }
    {   // a slow import stalls a vkQueueSubmit2 running beside it (the driver): size and where the time went, to tell page pinning from the rest
        const auto tm3 = std::chrono::steady_clock::now();
        auto msd = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        const double total = msd(tm0, tm3);
        if (total >= 20.0)
            NXLOG_I(kTag, "slow pool import: %p, %llu MiB (flags 0x%x, %s %zu of %zu, %s): %.1f ms (host pointer properties %.1f, vkAllocateMemory %.1f, buffer and bind %.1f) on %s",
                    reinterpret_cast<void*>(start), static_cast<unsigned long long>(size >> 20), static_cast<unsigned>(g->flags), what, index, count,
                    c.view ? "through a private view" : "at its own address", total, msd(tm0, tm1), msd(tm1, tm2), msd(tm2, tm3),
                    nxrt::hitch_on_render_thread() ? "the render thread" : "the import worker");
    }
    NXLOG_D(kTag, "pool %p %s %zu of %zu imported: offset 0x%llx, 0x%llx bytes, memory type %u", static_cast<void*>(g->base), what, index, count,
            static_cast<unsigned long long>(off), static_cast<unsigned long long>(size), ty);
    return true;
}

void destroy_chunk(PoolChunk& c) {
    gfx::Device& dev = device();
    if (c.buffer) buffer_views_forget(c.buffer);
    if (c.standin) {
        standin_destroy(c.standin);
        c.buffer = VK_NULL_HANDLE;
    } else if (c.mem) {
        if (c.counted) g_imported_bytes.fetch_sub(c.size, std::memory_order_relaxed);
    }
    if (c.buffer) { vkDestroyBuffer(dev.device(), c.buffer, nullptr); vk_gauge_buffers().sub(1); }
    if (c.mem) {
        vkFreeMemory(dev.device(), c.mem, nullptr);
        vk_gauge_memory_allocs().sub(1);
        vk_gauge_memory_bytes().sub(static_cast<int64_t>(c.size));   // the size the allocation was made with
    }
    if (c.held) host_drop(c.held_at, c.size);
    if (c.view) mem::heap_private_view_unmap(c.view);
    c = PoolChunk{};
}

// The Vulkan side of a pool. A pool no larger than one chunk (every pool, with [nvn] pool_import_chunk_mb = 0) is imported here, whole; a
// larger one only gets its chunk table here, and its chunks are imported as they are touched (pool_chunk).
PoolGpu* import_pool(MemoryPool* p) {
    auto* g = new PoolGpu();
    g->flags = p->flags;
    gfx::Device& dev = device();
    if (!p->base || !p->size) {
        g->failed = true;
        NXLOG_E(kTag, "pool at %p size 0x%llx has no storage", static_cast<void*>(p->base), static_cast<unsigned long long>(p->size));
        return g;
    }
    const uint64_t align = std::max<uint64_t>(dev.limits_ext().min_imported_host_alignment, 4096);
    const uint64_t start = reinterpret_cast<uint64_t>(p->base) & ~(align - 1);
    const uint64_t end = (reinterpret_cast<uint64_t>(p->base) + p->size + align - 1) & ~(align - 1);
    VkDeviceSize size = end - start;
    static const bool use_view = config_get_bool("nvn", "pool_view", true);      // [nvn] pool_view = 0: import the pool's own address (slow)
    const bool viewed = use_view && mem::heap_has_section() && start >= mem::kHeapBase && start + size <= mem::kHeapBase + mem::heap_reserved();
    // Whole imports cannot represent the tail beyond maxBufferSize, even with chunking disabled.
    // Use disjoint host pages for forced splits so AMD never imports the same host address twice.
    const uint64_t limit = dev.limits_ext().max_buffer_size;
    const bool oversized = limit && size > limit;
    uint64_t stride = import_stride();
    if (oversized && (!stride || stride > limit)) stride = limit & ~(align - 1);
    if (oversized && !stride) {
        NXLOG_E(kTag, "maxBufferSize is below the required host import alignment");
        g->failed = true;
        return g;
    }
    // Preserve overlap on private views and NVIDIA where it already supports cross-boundary binds.
    const bool disjoint = !viewed && (mirror_capture_on() || (oversized && dev.properties().vendorID != kVendorNvidia));
    const uint64_t ov = disjoint || (oversized && import_overlap() > limit - stride) ? 0 : import_overlap();
    const bool chunked = oversized || ((viewed || chunk_unviewed()) && stride && size > stride + ov);
    g->base = reinterpret_cast<uint8_t*>(start);
    g->size = size;
    g->viewed = viewed;
    if (chunked) {
        g->stride = stride;
        g->clen = stride + ov;
        g->chunks.resize(static_cast<size_t>((size + stride - 1) / stride));
        NXLOG_I(kTag, "pool %p, %llu MiB (flags 0x%x): imported in %zu chunks of %llu MiB (%llu MiB overlapping the next) as they are first used",
                static_cast<void*>(g->base), static_cast<unsigned long long>(size >> 20), static_cast<unsigned>(p->flags), g->chunks.size(),
                static_cast<unsigned long long>(g->clen >> 20), static_cast<unsigned long long>(ov >> 20));
    } else {
        g->stride = size;
        g->clen = size;
        g->chunks.resize(1);
        if (!viewed && pools_unshared()) {
            // imported by pool_chunk if something needs it
        } else if (!import_range(g, g->chunks[0], 0, size, "whole", 0, 1)) {
            if (!on_render_thread()) {
                destroy_chunk(g->chunks[0]);
                delete g;
                return nullptr;
            }
            if (size > kRefusedStride) {               // in parts: as many as the driver takes
                destroy_chunk(g->chunks[0]);
                g->stride = g->clen = kRefusedStride;
                g->chunks.resize(static_cast<size_t>((size + kRefusedStride - 1) / kRefusedStride));
            } else {
                g->failed = true;
                return g;
            }
        }
    }
    { std::lock_guard<std::mutex> lk(g_live_mu); g_live.insert(g); }
    g_gauge_pools_live.add(1);
    return g;
}

// The span of memory of our own that holds pool byte `off`, if there is one.
PoolChunk* own_span_at(PoolGpu* g, uint64_t off) {
    for (PoolChunk& s : g->spans)
        if (s.standin && off >= s.off && off < s.off + s.size) return &s;
    return nullptr;
}

// Chunk k of g, imported now if it was not tried yet (render thread). Null when it cannot be imported.
PoolChunk* pool_chunk(PoolGpu* g, uint64_t k) {
    if (k >= g->chunks.size()) return nullptr;
    PoolChunk& c = g->chunks[static_cast<size_t>(k)];
    if (PoolChunk* s = own_span_at(g, k * g->stride)) return s;       // what is in it is not in the chunk any more
    if (!c.tried) {
        const uint64_t off = k * g->stride;
        const uint64_t len = std::min<uint64_t>(g->clen, g->size - off);
        for (PoolChunk& s : g->spans) {
            if (!s.failed && s.buffer && off >= s.off && off < s.off + s.size && len <= s.off + s.size - off)
                return &s;
        }
        import_range(g, c, off, len, "chunk", static_cast<size_t>(k), g->chunks.size(), std::min<uint64_t>(g->stride, len));
    }
    return c.failed || !c.buffer ? nullptr : &c;
}

// An import holding pool bytes [off, off + size) when no chunk does: an existing span, or a new one over the strides the range touches.
//
// Memory of our own (nvn_pool_standin.h) agrees with the game's between submissions only, so no two pieces of it may hold the same bytes in one. A
// span over pieces that are there already is therefore made when the GPU is done with them, at the latest at the start of the next submission, and they go; until
// then the range ends with its first piece. Spans grow together rather than overlap.
struct SpanWant { PoolGpu* g; uint64_t off, size; };
std::vector<SpanWant> g_span_wants;       // g_live_mu
PoolChunk* pool_span(PoolGpu* g, uint64_t off, uint64_t size, bool pieces_done = false) {
    for (PoolChunk& s : g->spans)
        if (off >= s.off && off < s.off + s.size && size <= s.off + s.size - off) return s.failed || !s.buffer ? nullptr : &s;   // a failed span is not tried again
    uint64_t s0 = off / g->stride * g->stride;
    uint64_t s1 = std::min<uint64_t>((off + size + g->stride - 1) / g->stride * g->stride, g->size);
    bool pieces = false, own = false;
    const auto meets = [&](const PoolChunk& c) { return c.buffer && c.off < s1 && c.off + c.size > s0; };
    for (bool again = true; again;) {
        again = false;
        for (const PoolChunk& s : g->spans) {
            if (!s.standin || !meets(s) || (s.off >= s0 && s.off + s.size <= s1)) continue;
            s0 = std::min(s0, s.off);
            s1 = std::max(s1, s.off + s.size);
            again = true;
        }
    }
    standin_apply(completed_serial());
    const auto piece = [&](const PoolChunk& c) {
        if (!meets(c)) return;
        own |= c.standin != nullptr;
        pieces |= !c.standin || standin_in_use(c.standin);
    };
    for (const PoolChunk& s : g->spans) piece(s);
    for (const PoolChunk& c : g->chunks) piece(c);
    const uint64_t maxb = device().limits_ext().max_buffer_size;
    if (s1 <= s0 || (maxb && s1 - s0 > maxb)) return nullptr;
    // Disjoint unviewed chunks on non-NVIDIA GPUs must not overlap an already-imported chunk or span in host VA space (AMD returns -1000072003).
    // Without a span every read of the range is a copy of all of it: XC3 binds 100 MiB blocks a dozen times a frame, ~1 GiB over PCIe.
    if (kHostPagesImportOnce && pool_span_overlaps_disjoint_chunk(g->viewed, g->clen, g->stride, device().properties().vendorID, s0, s1,
                                          g->chunks.size(), [g](size_t k) {
                                              if (g->chunks[k].mem != VK_NULL_HANDLE) return true;
                                              const uint64_t k0 = static_cast<uint64_t>(k) * g->stride;
                                              const uint64_t k1 = k0 + g->stride;
                                              for (const PoolChunk& s : g->spans) {
                                                  if (s.mem != VK_NULL_HANDLE && s.off < k1 && s.off + s.size > k0) return true;
                                              }
                                              return false;
                                          })) {
        return nullptr;
    }
    const bool later = pieces && !pieces_done;
    if (own || !may_import(s1 - s0)) {
        if (later) {
            std::lock_guard<std::mutex> lk(g_live_mu);
            for (SpanWant& w : g_span_wants)
                if (w.g == g && w.off <= s1 && w.off + w.size >= s0) {
                    const uint64_t end = std::max(w.off + w.size, s1);
                    w.off = std::min(w.off, s0);
                    w.size = end - w.off;
                    return nullptr;
                }
            g_span_wants.push_back({g, s0, s1 - s0});
            return nullptr;
        }
    }
    NXLOG_I(kTag, "pool %p: a range of %llu KiB at offset 0x%llx crosses a chunk boundary: span import of %llu MiB at offset 0x%llx",
            static_cast<void*>(g->base), static_cast<unsigned long long>(size >> 10), static_cast<unsigned long long>(off),
            static_cast<unsigned long long>((s1 - s0) >> 20), static_cast<unsigned long long>(s0));
    g->spans.emplace_front();
    PoolChunk& s = g->spans.front();
    if (!import_range(g, s, s0, s1 - s0, "span", 0, g->spans.size(), 0, own ? Take::OwnOnly : later ? Take::ImportOnly : Take::Any)) {
        destroy_chunk(s);              // keeps nothing but the range, so the same range is not tried again
        if (later) {                   // refused: from now on with memory of our own, see above
            g->spans.pop_front();
            std::lock_guard<std::mutex> lk(g_live_mu);
            g_span_wants.push_back({g, s0, s1 - s0});
            return nullptr;
        }
        s.off = s0;
        s.size = s1 - s0;
        s.tried = s.failed = true;
        return nullptr;
    }
    if (s.standin) {
        const auto replaced = [&](PoolChunk& c) {
            if (&c == &s || !c.standin || !meets(c)) return;
            PoolChunk old = c;
            c = PoolChunk{};
            defer_destroy([old]() mutable { destroy_chunk(old); });
        };
        for (PoolChunk& c : g->chunks) replaced(c);
        for (PoolChunk& c : g->spans) replaced(c);
    }
    return &s;
}

// Start of a submission, before anything of it is recorded: the spans that had to wait for the pieces they replace.
void make_wanted_spans() {
    std::vector<SpanWant> wants;
    {
        std::lock_guard<std::mutex> lk(g_live_mu);
        wants.swap(g_span_wants);
    }
    if (wants.empty()) return;
    const uint64_t before = current_serial() - 1;
    if (!wait_serial(before, 5ull * 1000 * 1000 * 1000)) {
        std::lock_guard<std::mutex> lk(g_live_mu);
        g_span_wants.insert(g_span_wants.end(), wants.begin(), wants.end());
        return;
    }
    standin_apply(before);
    for (const SpanWant& w : wants) pool_span(w.g, w.off, w.size, true);
}

// The submission being recorded reads or writes these bytes of c (offsets from the start of the pool). Only a stand-in has to know.
void chunk_used(const PoolChunk* c, uint64_t off, uint64_t size) {
    if (c && c->standin && off >= c->off) standin_use(c->standin, off - c->off, size, current_serial(), g_cur_frame != nullptr);
}

// ---- background import --------------------------------------------------------------------------------------------------
// One worker thread imports pools as they are created. The pool is kept alive by a reference while it is queued or running; the render
// thread, when it needs a pool that is still in flight, waits for it instead of importing a second time.
std::mutex g_pf_mu;
std::condition_variable g_pf_cv;
std::deque<Ref<MemoryPool>> g_pf_queue;
std::thread g_pf_thread;
bool g_pf_stop = false;

void prefetch_loop() {
    log_set_thread_name("nvn-pool-import");
    for (;;) {
        Ref<MemoryPool> p;
        {
            std::unique_lock<std::mutex> lk(g_pf_mu);
            g_pf_cv.wait(lk, [] { return g_pf_stop || !g_pf_queue.empty(); });
            if (g_pf_stop) return;
            p = std::move(g_pf_queue.front());
            g_pf_queue.pop_front();
        }
        int expect = 1;
        if (!p->prefetch.compare_exchange_strong(expect, 3)) continue;   // the render thread needed it first and imports it itself
        PoolGpu* g = nullptr;
        if (!p->dead.load()) g = import_pool(p.get());
        {
            std::lock_guard<std::mutex> lk(g_pf_mu);
            p->prefetched.store(g);
            p->prefetch.store(2);
        }
        g_pf_cv.notify_all();
    }
}

void make_dummy() {
    gfx::Device& dev = device();
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                     VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
    if (dev.create_buffer(65536, usage, gfx::MemoryUse::Upload, &g_dummy_buf, "nvn dummy buffer") == VK_SUCCESS) {
        std::memset(g_dummy_buf.mapped, 0, 65536);
        // What the console delivers for a vertex attribute the game did not set up: (0, 0, 0, 1) in the shader's own type.
        const float f1[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        const uint32_t i1[4] = {0, 0, 0, 1};
        std::memcpy(static_cast<uint8_t*>(g_dummy_buf.mapped) + kDummyAttrFloatOffset, f1, 16);
        std::memcpy(static_cast<uint8_t*>(g_dummy_buf.mapped) + kDummyAttrIntOffset, i1, 16);
        g_dummy = g_dummy_buf.buffer;
    }
}

}  // namespace

void prefetch_pool(MemoryPool* p) {
    static const bool enabled = config_get_bool("nvn", "pool_prefetch", true);   // [nvn] pool_prefetch = false: import on first use only
    if (!enabled || !p || p->is_virtual || !p->base || !p->size || !active()) return;
    // A pool larger than one chunk is imported chunk by chunk as the render thread touches it (pool_chunk), never whole - but only a pool in
    // the heap's primary view is chunked (import_pool: unviewed pools are imported whole). XC2 NS2's 500 MiB - 2.5 GiB pools are MapPhysicalMemory
    // pages at their own address: skipped here, each was imported whole on the render thread at its first draw (65-390 ms load-in stalls).
    {
        static const bool use_view = config_get_bool("nvn", "pool_view", true);
        const uint64_t b = reinterpret_cast<uint64_t>(p->base);
        const bool viewed = use_view && mem::heap_has_section() && b >= mem::kHeapBase && b + p->size <= mem::kHeapBase + mem::heap_reserved();
        const uint64_t ov = (!viewed && mirror_capture_on()) ? 0 : import_overlap();
        const uint64_t limit = device().limits_ext().max_buffer_size;
        if (limit && p->size > limit) return;
        if ((viewed || chunk_unviewed()) && import_stride() && p->size > import_stride() + ov) return;
    }
    std::lock_guard<std::mutex> lk(g_pf_mu);
    if (g_pf_stop) return;
    int expect = 0;
    if (!p->prefetch.compare_exchange_strong(expect, 1)) return;
    if (!g_pf_thread.joinable()) g_pf_thread = std::thread(prefetch_loop);
    g_pf_queue.push_back(Ref<MemoryPool>::share(p));
    g_pf_cv.notify_all();
}

VkBuffer dummy_buffer() {
    std::call_once(g_dummy_once, make_dummy);
    return g_dummy;
}

namespace {
BufRef resolve_in_pool(uint64_t gpu_address, uint64_t size, MemoryPool** pool_out, PoolGpu** gpu_out, uint64_t* pool_off_out = nullptr, bool need_import = true);
bool g_pool_shutting_down = false;
}
void wb_shutdown();
void mirror_capture_drop_arenas();   // the capture memory kept for the next submissions

std::vector<PoolCopyRegion> plan_pool_copy(uint64_t addr, uint64_t bytes, BufRef first, bool to_pool,
                                     const std::function<BufRef(uint64_t, uint64_t)>& resolve) {
    const PoolHit hit = pool_lookup(addr);
    if (!hit.pool || hit.offset >= hit.pool->size || bytes > hit.pool->size - hit.offset) return {};
    std::vector<PoolCopyRegion> copies;
    for (uint64_t done = 0; done < bytes;) {
        const uint64_t remaining = bytes - done;
        const BufRef part = done ? resolve(addr + done, remaining) : first;
        if (!part.buffer || part.buffer == dummy_buffer() || !part.avail) return {};
        const uint64_t take = std::min<uint64_t>(remaining, part.avail);
        VkBufferCopy region{part.offset, done, take};
        if (to_pool) std::swap(region.srcOffset, region.dstOffset);
        copies.push_back({part.buffer, region, part.snapped});
        done += take;
    }
    return copies;
}

BufRef resolve_buffer(uint64_t gpu_address, uint64_t size, std::source_location from) {
    g_import_why = from.file_name();
    g_import_line = static_cast<int>(from.line());
    return resolve_in_pool(gpu_address, size, nullptr, nullptr);
}

namespace {
// out.buffer / out.offset name the chunk (or span) import holding the range; *pool_off_out receives the offset from the pool's aligned base
// (what the mirror's pages count from). out.avail is what is left of that import, at least the chunk overlap for a chunked pool.
// When need_import is false (mirror_capture_bind/update fast path), skips host-pointer vkAllocateMemory chunk imports completely.
BufRef resolve_in_pool(uint64_t gpu_address, uint64_t size, MemoryPool** pool_out, PoolGpu** gpu_out, uint64_t* pool_off_out, bool need_import) {
    BufRef out;
    if (is_virtual_address(gpu_address)) {
        uint64_t avail = 0;
        if (const uint64_t at = physical_address(gpu_address, &avail)) {
            out = resolve_in_pool(at, std::min(size, avail), pool_out, gpu_out, pool_off_out, need_import);
            out.avail = std::min<uint64_t>(out.avail, avail);
            out.ok = out.ok && size <= avail;
            return out;
        }
    }
    const PoolHit hit = pool_lookup(gpu_address);
    PoolGpu* pg = nullptr;
    if (hit.pool) {
        if (!hit.pool->gpu) {
            MemoryPool* mp = hit.pool;
            int expect = 1;
            if (mp->prefetch.load() == 1 && mp->prefetch.compare_exchange_strong(expect, 4)) {
                // still queued: import it here and now rather than behind the pools queued before it
            } else if (mp->prefetch.load() == 3) {
                NXFT("pool.wait");
                nxrt::HitchTimer ht(nxrt::kHpRenderLockWait);
                std::unique_lock<std::mutex> lk(g_pf_mu);
                g_pf_cv.wait(lk, [mp] { return mp->prefetch.load() == 2 || g_pf_stop; });
            }
            if (mp->prefetch.load() == 2) mp->gpu = mp->prefetched.exchange(nullptr);
            if (!mp->gpu) mp->gpu = import_pool(mp);
            ft::mark("pool.used", static_cast<uint32_t>(mp->flags) << 16 | static_cast<uint32_t>(std::min<uint64_t>(mp->size >> 20, 0xffff)));
        }
        pg = hit.pool->gpu;
    }
    // the import starts at the aligned base, which may be below the pool's own base
    const uint64_t off = pg ? gpu_address - reinterpret_cast<uint64_t>(pg->base) : 0;
    if (!need_import) {
        if (!pg || pg->failed || off >= pg->size) return out;
        out.offset = off;
        out.avail = pg->size - off;
        out.ok = size <= out.avail;
        if (pool_out) *pool_out = hit.pool;
        if (gpu_out) *gpu_out = pg;
        if (pool_off_out) *pool_off_out = off;
        return out;
    }
    const PoolChunk* c = nullptr;
    if (pg && !pg->failed && off < pg->size) {
        for (const PoolChunk& s : pg->spans) {
            if (!s.failed && s.buffer && off >= s.off && off < s.off + s.size && size <= s.off + s.size - off) {
                c = &s;
                break;
            }
        }
        if (!c && pool_range_crosses_chunk(off, size, pg->stride, pg->clen, pg->size)) {
            // Try span import before importing the starting chunk so untouched disjoint chunks can form one span.
            c = pool_span(pg, off, size);
            if (!c) {
                c = pool_chunk(pg, off / pg->stride);
                if (c && size > c->off + c->size - off) {
                    static std::atomic<uint32_t> trunc_logs{0};
                    if (trunc_logs.fetch_add(1, std::memory_order_relaxed) < 32) {
                        NXLOG_W(kTag, "pool %p: range [0x%llx, +0x%llx) crosses chunk boundary and cannot span-import (avail 0x%llx)",
                                static_cast<void*>(pg->base), static_cast<unsigned long long>(off),
                                static_cast<unsigned long long>(size), static_cast<unsigned long long>(c->off + c->size - off));
                    }
                }
            }
        } else if (!c) {
            c = pool_chunk(pg, off / pg->stride);
            if (c && c->standin && size > c->off + c->size - off && size <= pg->size - off)       // it holds nothing of the next chunk
                if (const PoolChunk* s = pool_span(pg, off, size)) c = s;
        }
    }
    if (!pg || pg->failed || (off < pg->size && !c)) {
        counters().unresolved_addresses.fetch_add(1);
        std::lock_guard<std::mutex> lk(g_log_mu);
        if (g_logged.insert(gpu_address >> 12).second)
            NXLOG_W(kTag, "GPU address 0x%llx (+0x%llx) is not in an importable memory pool: the dummy buffer is bound", static_cast<unsigned long long>(gpu_address),
                    static_cast<unsigned long long>(size));
        out.buffer = dummy_buffer();
        out.avail = 65536;
        return out;
    }
    if (off >= pg->size) {
        counters().unresolved_addresses.fetch_add(1);
        out.buffer = dummy_buffer();
        out.avail = 65536;
        return out;
    }
    out.buffer = c->buffer;
    out.offset = off - c->off;
    out.avail = c->off + c->size - off;
    out.ok = size <= out.avail;
    chunk_used(c, off, size);
    if (pool_out) *pool_out = hit.pool;
    if (gpu_out) *gpu_out = pg;
    if (pool_off_out) *pool_off_out = off;
    return out;
}
}  // namespace

namespace { void reserve_start(); void reserve_shutdown(); }   // [nvn] mirror_reserve, below

void pool_shutdown() {
    {   // stop the importer first: a pool it is working on finishes, queued ones are dropped
        std::unique_lock<std::mutex> lk(g_pf_mu);
        g_pf_stop = true;
        g_pf_queue.clear();
    }
    g_pf_cv.notify_all();
    if (g_pf_thread.joinable()) g_pf_thread.join();
    {
        std::lock_guard<std::mutex> lk(g_pf_mu);
        g_pf_stop = false;           // a later back end (tests bring it up and down) starts clean
    }
    reserve_shutdown();
    std::vector<PoolGpu*> left;
    {
        std::lock_guard<std::mutex> lk(g_live_mu);
        left.assign(g_live.begin(), g_live.end());
    }
    g_pool_shutting_down = true;
    for (PoolGpu* p : left) pool_gpu_destroy(p);
    g_pool_shutting_down = false;
    mirror_capture_drop_arenas();
    wb_shutdown();
    if (g_dummy_buf.buffer) buffer_views_forget(g_dummy_buf.buffer);
    if (g_dummy_buf.buffer) device().destroy_buffer(g_dummy_buf);
    g_dummy = VK_NULL_HANDLE;
    g_dummy_buf = gfx::Buffer();
    g_no_more_imports = false;
    new (&g_dummy_once) std::once_flag();
}

uint64_t pool_imports() { return counters().pools_imported.load(); }

void pool_gpu_destroy(PoolGpu* p) {
    if (!p) return;
    bool was_live = false;
    {
        std::lock_guard<std::mutex> lk(g_live_mu);
        was_live = g_live.erase(p) != 0;
        std::erase_if(g_span_wants, [p](const SpanWant& w) { return w.g == p; });
        if (!was_live && !p->failed) return;   // already destroyed by pool_shutdown
    }
    if (was_live) g_gauge_pools_live.sub(1);
    if (p->mirror) mirror_destroy(p);
    const bool spread = pool_destroy_should_spread(g_pool_shutting_down, active(), p->chunks.size(), p->spans.size());
    for (PoolChunk& c : p->chunks) {
        if (spread && (c.buffer || c.mem || c.view)) {
            PoolChunk moved = c;
            c = PoolChunk{};
            defer_destroy([moved]() mutable { destroy_chunk(moved); });
        } else {
            destroy_chunk(c);
        }
    }
    for (PoolChunk& c : p->spans) {
        if (spread && (c.buffer || c.mem || c.view)) {
            PoolChunk moved = c;
            c = PoolChunk{};
            defer_destroy([moved]() mutable { destroy_chunk(moved); });
        } else {
            destroy_chunk(c);
        }
    }
    delete p;
}


// ---- device-local copies of pool pages (S38) ---------------------------------------------------------------------
// The game's vertex, index and uniform data live in its memory pools, which are host memory: every draw read them over PCIe (S34). A pool
// that draws read from gets a device-local buffer of the same size (the mirror). A page is copied into it, in a transfer at the start of a
// submission, after some draw wanted it; from then on draws whose whole range is in valid pages read the mirror. A page stops being valid
// when the CPU writes it (the write tracker made it read-only when it was copied, nxrt/write_watch.h) or when the GPU writes it (copies,
// UpdateUniformBuffer, reports, storage buffers: the replay calls note_gpu_write). Until it is copied again, draws that touch it read the
// pool itself, as before. A page written again soon after every copy (a ring buffer the game refills each frame) is "hot": it is left in
// host memory for a while instead of faulting and being copied every frame.
//
// The copy is made of 64 MiB chunks, each created the first time a draw wants one of its pages, so a pool of gigabytes (Pokopia's 3.5 GiB
// graphics heap) costs video memory only for the parts draws read. A bind that spans two chunks reads the pool.
//
// [nvn] pool_mirror = on (default) | off.
// The copy is made of pool_import_granule_mb chunks (64 MiB by default), each created the first time a draw wants one of its pages.
struct VbRange {
    uint64_t lo = 0, hi = 0;         // byte range [lo, hi) bound as a vertex buffer (kReadVertex)
    uint64_t last_seen = 0;          // submission serial when last bound as a vertex buffer
};
// [nvn] mirror_capture: one copy of the pool bytes [lo, hi), made for a binding no chunk can hold (Mirror::spans). Spans do not overlap, and
// every binding that lies wholly in one uses it, whatever its size: a draw that writes the block and one that reads a part of it as vertices
// see the same bytes.
struct CapSpan {
    uint64_t lo = 0, hi = 0;
    gfx::Buffer buf;
};
struct Mirror {
    std::vector<gfx::Buffer> chunks;    // the copy, granule_bytes() each (plus overlap when mirror_capture is on); empty until a draw wants a page in it
    std::vector<CapSpan> spans;         // g_cap_mu for changes (render thread); a valid page is current in every chunk and span that holds it
    std::vector<uint32_t> chunk_used;   // g_chunk_clock when a binding last took chunks[i]
    std::vector<uint8_t> only_mb;       // by MiB of the pool: 1 when the copies may hold results of the GPU there that are nowhere else
    std::vector<uint8_t> chunk_host;    // 1 when chunks[i] is backed by host upload memory (VRAM budget fallback)
    PoolGpu* pg = nullptr;              // the pool (the copies read its chunk imports, mirror_src)
    mem::ww::Region* ww = nullptr;      // the CPU's writes to the pool's pages
    uint64_t npages = 0;
    std::vector<uint64_t> want;         // bitmap: a draw wanted the page while it was not valid
    std::vector<uint32_t> copied_at;    // present count of the last copy (0: never)
    std::vector<uint64_t> used;         // bitmap: a draw read the page from the copy since it was copied
    std::vector<uint64_t> touched;      // clock-sweep bitmap: page was bound while valid since last copy/sweep
    std::vector<uint8_t> score;         // copies in a row that the CPU overwrote before any draw read them
    std::vector<uint8_t> backoff;       // how often the page has been hot in a row (the hold doubles each time)
    std::vector<uint32_t> hot_until;    // present count until which the page is not copied
    bool any_want = false;
    int pool_flags = 0;
    int64_t st_written = 0, st_copied = 0;   // pages the CPU wrote after a copy, pages copied (summary line)
    uint64_t pool_bytes = 0;
    // compute out (below): pages where a compute result in the copy is newer than the pool, and pages the CPU has read compute results
    // from (any thread sets them; atomics)
    std::unique_ptr<std::atomic<uint64_t>[]> gpu_new, cpu_read;
    std::vector<uint32_t> cpu_wr_at;    // present count when a CPU write to the page was last seen (0: never): dynamic data, snapshot it
    std::vector<uint32_t> cpu_wr_blk;   // per 64-page block max of cpu_wr_at for O(N/64) interior-page skipping (REP-02)
    void set_cpu_wr(size_t page, uint32_t stamp) {
        cpu_wr_at[page] = stamp;
        const size_t blk = page >> 6;
        if (stamp > cpu_wr_blk[blk]) cpu_wr_blk[blk] = stamp;
        ++cpu_wr_gen;
    }
    uint64_t cpu_wr_gen = 0;            // goes up with every stamp above
    KnownPages known;                   // render thread, long bindings: valid and touched. forget() after a touched bit is cleared
    LateWrites late_writes;             // render thread, long bindings: cpu_wr_at
    std::vector<uint64_t> gpu_wr;       // serial of the submission that last wrote the page on the GPU (0: never): CPU snapshots wait for it
    bool unshared = false;              // [nvn] pool_unshared: results go back through wb_apply, commands use the copy
    std::unordered_map<uint64_t, uint64_t> left_out;   // g_wb_mu: pages the game wrote that a capture left bytes out of, and the last submission that was why
    std::unordered_map<uint64_t, std::array<uint8_t, 4096>> self_wr;   // g_wb_mu: pages only wb_apply wrote since the last capture, as it left them
    uint64_t cap_id = 0;                // [nvn] mirror_capture: unique id (a game-thread capture names its mirror by pointer and id)
    // [nvn] mirror_gfx_subpage: render-thread index of live vertex buffer ranges (bucketed by 1 MiB) so graphics-stage
    // written SSBOs that overlap a VB (e.g. XC2 facial morph vertex buffers) write back their unaligned < 4 KiB head/tail
    // boundary sub-pages even when [nvn] mirror_gfx_storage_writeback = 0.
    std::unordered_map<uint64_t, std::vector<VbRange>> vb_by_mb;
};
namespace { std::mutex g_cap_mu; uint64_t g_cap_next_id = 0; }   // [nvn] mirror_capture: g_mirrors changes vs game-thread captures

namespace {

enum class MirrorMode { Off, On };
constexpr uint64_t kPageBytes = 4096;
constexpr uint64_t kMaxBindPages = (64ull << 20) / kPageBytes;      // a binding over more than 64 MiB stays in the pool
constexpr size_t kMaxCapSpans = 16;                                   // spans per pool, and the largest one: what is past them is read live
constexpr uint64_t kMaxCapSpanBytes = 256ull << 20;
constexpr uint64_t kCopyBudget = 64ull << 20;                        // bytes copied per submission at most (an area load can want hundreds of MiB)
constexpr uint8_t kHotHits = 2;                                      // two copies in a row overwritten before any draw read them: the page is hot ...
constexpr uint32_t kHotHold = 600;                                   // ... and is not copied for 600 presents, twice that the next time, ...
constexpr uint8_t kHotMaxShift = 4;                                  // ... up to 16 times
constexpr uint32_t kHotWindow = 4;                                   // a write this many presents or fewer after the copy counts even when draws read it

// [nvn] mirror_cpu_snapshot (default on): copies into the mirror, and reads that stay in the pool (up to kSnapMax bytes), take the CPU's
// bytes at replay time (memcpy into this submission's upload memory) instead of having the GPU read the pool when the copy runs. A GPU
// copy from the pool reads what the CPU wrote after the draw was recorded: XC2 NS2 rewrites its per-frame data (double-buffered, one
// frame later) while the GPU still runs the frame that reads it, which made draws read the next frame's bytes (garbage indices, device
// lost). Pages a GPU submission wrote that has not completed yet keep the GPU copy (their bytes are not in memory yet).
constexpr uint64_t kSnapMax = 512ull << 10;
constexpr uint64_t kSnapBudget = 128ull << 20;                        // CPU-snapshot bytes per submission at most (the rest reads the pool)
bool cpu_snapshot_on() {
    static const bool on = config_get_bool("nvn", "mirror_cpu_snapshot", true);
    return on;
}
uint64_t g_snap_used = 0;               // its CPU-snapshot bytes so far
// Zero-allocation generation-stamped flat hash table for per-submission CPU snapshots (replaces std::unordered_map heap churn)
struct SnapMap {
    struct Entry { uint64_t key = 0, gen = 0; BufRef val; };
    std::vector<Entry> slots = std::vector<Entry>(1024);
    uint64_t gen = 1;
    size_t count = 0;
    void clear() { ++gen; count = 0; }
    static size_t h(uint64_t k) { k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; return static_cast<size_t>(k); }
    const BufRef* find(uint64_t key) const {
        const size_t mask = slots.size() - 1;
        for (size_t i = h(key) & mask; ; i = (i + 1) & mask) {
            const Entry& e = slots[i];
            if (e.gen != gen) return nullptr;
            if (e.key == key) return &e.val;
        }
    }
    const BufRef& put(uint64_t key, const BufRef& val) {
        if (count * 2 >= slots.size()) {
            std::vector<Entry> old = std::move(slots);
            slots.assign(old.size() * 2, Entry{});
            const size_t mask = slots.size() - 1;
            for (const Entry& oe : old) {
                if (oe.gen != gen) continue;
                for (size_t i = h(oe.key) & mask; ; i = (i + 1) & mask) {
                    if (slots[i].gen != gen) { slots[i] = oe; break; }
                }
            }
        }
        const size_t mask = slots.size() - 1;
        for (size_t i = h(key) & mask; ; i = (i + 1) & mask) {
            Entry& e = slots[i];
            if (e.gen != gen) {
                e.key = key; e.gen = gen; e.val = val; ++count;
                return e.val;
            }
            if (e.key == key) { e.val = val; return e.val; }
        }
    }
};
SnapMap g_snap_cache;   // (address ^ size << 40) -> the snapshot made this submission
SnapMap g_snap_blk;     // host address of a 512 KiB pool block (VB/IB) -> its snapshot this submission (ok false: none)
SnapMap g_snap_ubo_blk; // host address of a 4 KiB pool page (UBO, NS1 vk_usnap-style low bandwidth) -> its snapshot this submission
struct SnapBlkMru { uint64_t bkey = 0; BufRef val; uint64_t gen = 0; };
constexpr size_t kSnapVbMruSlots = 32;
constexpr size_t kSnapUboMruSlots = 64;
SnapBlkMru g_snap_mru[kSnapVbMruSlots];
SnapBlkMru g_snap_ubo_mru[kSnapUboMruSlots];
int64_t g_st_snap_fill = 0, g_st_snap_bind = 0, g_st_snap_gpuwr = 0, g_st_snap_over = 0, g_st_snap_static = 0, g_st_snap_blocks = 0, g_st_snap_ubo_blocks = 0;
constexpr uint32_t kSnapRecent = 16;                   // presents: a page the CPU wrote this recently is dynamic
constexpr uint64_t kSnapBlock = 512ull << 10;          // 512 KiB blocks for dynamic VB/IB (matches kSnapMax so fits_blk is always true)
constexpr uint64_t kSnapBlockUbo = 4ull << 10;         // 4 KiB page blocks for UBOs (NS1 vk_usnap-style minimal WC copy bandwidth)
bool gpu_wr_done(const Mirror& m, uint64_t first, uint64_t last) {   // no page of [first, last] has a GPU write still in flight
    const uint64_t done = completed_serial();
    for (uint64_t p = first; p <= last; ++p)
        if (m.gpu_wr[static_cast<size_t>(p)] > done) return false;
    return true;
}

// [nvn] mirror_hot_used (default on): a page the CPU rewrites within kHotWindow presents of its copy, kHotHits times in a row, goes hot even
// when draws read it (per-frame vertices, uniforms and texels). Each such rewrite was a write fault on the game's thread (a vectored exception
// and a VirtualProtect, tens of microseconds) and a copy; hot, the page stays writable and draws read it from the pool, like data the console
// streams, while geometry the game writes once stays in the device-local copy. It is tried again after the hold, like any hot page.
bool hot_used_on() {
    static const bool on = config_get_bool("nvn", "mirror_hot_used", true);
    return on;
}

std::vector<Mirror*> g_mirrors;      // render thread
uint64_t g_mirror_bytes = 0;         // video memory of the chunks made
bool g_mirror_on = false;            // this submission reads mirrors (mode on and, with [nvn] gpuperf_ab, an "on" window)
std::vector<uint64_t> g_written_tmp;
std::vector<VkBufferCopy> g_copy_tmp;

// Arming budget of one submission ([nvn] mirror_arm_ms, default 3; 0 = no limit). Each arm is a VirtualQuery walk and a VirtualProtect; while
// the game streams an area they took the render thread up to 490 ms a frame (hitch line "write-watch arming"). Past the budget no page is
// armed or copied in this submission: draws read those pages from the pool itself (always current), and the copies wait for the next
// submissions. Render thread.
int64_t g_arm_spent_ns = 0;
std::atomic<uint64_t> g_st_arm_deferred{0};
std::atomic<uint64_t> g_st_chunk_bytes_made{0};   // video memory of the copy chunks made, ever (the hitch line: new chunks during a slow frame)

int64_t arm_budget_ns() {
    static const int64_t ns = std::max<int64_t>(0, config_get_int("nvn", "mirror_arm_ms", 3)) * 1000000;
    return ns;
}

bool arm_in_budget() {
    const int64_t b = arm_budget_ns();
    if (!b || g_arm_spent_ns < b) return true;
    g_st_arm_deferred.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool arm_timed(mem::ww::Region* r, uint64_t first, uint64_t count) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = mem::ww::arm(r, first, count);
    g_arm_spent_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    return ok;
}

std::atomic<int64_t> g_st_dev_binds{0}, g_st_host_binds{0}, g_st_copied{0}, g_st_hot{0}, g_st_live_bytes{0};
int64_t g_sub_dev_binds = 0, g_sub_host_binds = 0;   // render-thread batch flushed per submission (avoids ~25k LOCK XADD/frame)
// statistics for the summary line (render thread): binds by use (to the copy / to the pool / not eligible), pages made stale by GPU writes by use
int64_t g_use_dev[3] = {}, g_use_host[3] = {}, g_use_skip[3] = {};
int64_t g_skip_why[5] = {};          // binds not eligible: outside a pool (or past its end), over 64 MiB, pool without a copy, two chunks, no chunk
int64_t g_wr_pages[6] = {}, g_wr_calls[6] = {};

MirrorMode mirror_mode() {
    static const MirrorMode m = [] {
        const std::string v = config_get_str("nvn", "pool_mirror", "on");
        if (v == "on" || v == "1" || v == "true") return MirrorMode::On;
        // mirror_capture is made of these copies, and present_ahead / acquire_wait = auto rely on it: without them every read is live
        // while the game writes its next frame, and the picture flickers. The launcher's "Faster GPU memory" switch must not do that.
        if (mirror_capture_on()) {
            NXLOG_W(kTag, "pool_mirror = %s (\"Faster GPU memory\" off) is ignored: [nvn] mirror_capture needs the copies", v.c_str());
            return MirrorMode::On;
        }
        return MirrorMode::Off;
    }();
    return m;
}

// The largest device-local heap, cached: the UI asks for it to say whether a preset fits next to the copies, and the
// budget below needs the same number.
std::atomic<uint64_t> g_device_vram{0};

uint64_t device_vram_bytes_now() {
    uint64_t vram = 0;
    if (VkPhysicalDevice pd = device().physical()) {
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(pd, &mp);
        for (uint32_t h = 0; h < mp.memoryHeapCount; ++h)
            if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) vram = std::max<uint64_t>(vram, mp.memoryHeaps[h].size);
    }
    g_device_vram.store(vram, std::memory_order_relaxed);
    return vram;
}


// The cap of the copies ([nvn] pool_mirror_mb, or from the card's video memory when it is not set; nvn_mirror_cap.h), logged once.
uint64_t mirror_budget() {
    uint64_t vram = 0;
    bool shared = false;
    if (VkPhysicalDevice pd = device().physical()) {
        VkPhysicalDeviceProperties pp{};
        vkGetPhysicalDeviceProperties(pd, &pp);
        shared = pp.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || pp.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        vram = device_vram_bytes_now();
    }
    const int64_t set_mb = config_has("nvn", "pool_mirror_mb") ? std::max<int64_t>(0, config_get_int("nvn", "pool_mirror_mb", 0)) : -1;
    const MirrorCap c = mirror_cap(vram, set_mb, shared);
    NXLOG_I(kTag, "pool copies: cap %llu MiB (%s; largest device-local heap %llu MiB)%s", static_cast<unsigned long long>(c.bytes >> 20), c.why,
            static_cast<unsigned long long>(vram >> 20), c.bytes ? "" : ": no device-local copies");
    return c.bytes;
}

uint64_t mirror_cap_bytes() {
    static const uint64_t b = mirror_budget();
    return b;
}

uint32_t presents_now() { return static_cast<uint32_t>(counters().presents.load(std::memory_order_relaxed)); }

bool bit_get(const std::vector<uint64_t>& v, uint64_t i) { return (v[static_cast<size_t>(i >> 6)] >> (i & 63)) & 1; }
void bit_put(std::vector<uint64_t>& v, uint64_t i, bool on) {
    if (on) v[static_cast<size_t>(i >> 6)] |= uint64_t{1} << (i & 63);
    else v[static_cast<size_t>(i >> 6)] &= ~(uint64_t{1} << (i & 63));
}
inline void bit_set_range(std::vector<uint64_t>& v, uint64_t first, uint64_t last) {
    const uint64_t w0 = first >> 6, w1 = last >> 6;
    if (w0 == w1) {
        const uint64_t cnt = last - first + 1;
        const uint64_t mask = (cnt == 64) ? ~uint64_t{0} : (((uint64_t{1} << cnt) - 1) << (first & 63));
        uint64_t& w = v[static_cast<size_t>(w0)];
        if ((w & mask) != mask) w |= mask;
        return;
    }
    const uint64_t lo_mask = (~uint64_t{0}) << (first & 63);
    uint64_t& w_first = v[static_cast<size_t>(w0)];
    if ((w_first & lo_mask) != lo_mask) w_first |= lo_mask;
    for (uint64_t w = w0 + 1; w < w1; ++w) {
        if (v[static_cast<size_t>(w)] != ~uint64_t{0}) v[static_cast<size_t>(w)] = ~uint64_t{0};
    }
    const uint64_t hi = last & 63;
    const uint64_t hi_mask = (hi == 63) ? ~uint64_t{0} : ((uint64_t{1} << (hi + 1)) - 1);
    uint64_t& w_last = v[static_cast<size_t>(w1)];
    if ((w_last & hi_mask) != hi_mask) w_last |= hi_mask;
}

bool page_valid(const Mirror& m, uint64_t p) { return mem::ww::page_valid(m.ww, p); }
void out_register(Mirror* m);
bool new_servable(const Mirror& m, uint64_t first, uint64_t last);
void out_written_over(uint64_t addr, uint64_t size);

bool range_valid(const Mirror& m, uint64_t first, uint64_t count) { return mem::ww::all_valid(m.ww, first, count); }

Mirror* mirror_for(PoolGpu* pg, MemoryPool* mp) {
    if (pg->mirror || pg->mirror_tried) return pg->mirror;
    pg->mirror_tried = true;
    // [nvn] pool_mirror_shader_code (default on): pools flagged SHADER_CODE get a copy too. XC2 NS2 keeps its mesh vertex and index data
    // in SHADER_CODE | GPU_CACHED | CPU_CACHED pools of 500-640 MiB; without a copy every vertex fetch of the depth and G-buffer passes
    // crossed PCIe (16 of 20 GPU ms per frame on an RTX 5090).
    static const bool code_ok = config_get_bool("nvn", "pool_mirror_shader_code", true);
    if (!mp || mp->is_virtual || (mp->is_shader_code && !code_ok) || mp->dead.load() || pg->failed) return nullptr;
    // Tracked copies change the protection of the CPU's view of the pages. With [nvn] pool_view = false the GPU import is that same view;
    // that combination is not tried: no copy.
    // [nvn] pool_mirror_vamm (default on): a pool imported at its own address in the alias window (MapPhysicalMemory pages: XC2 NS2's
    // big vertex/index pools) gets a copy too. Its pages are tracked by their write-watch record (write_watch.cpp), never by protection.
    static const bool vamm = config_get_bool("nvn", "pool_mirror_vamm", true);
    const uint64_t b0 = reinterpret_cast<uint64_t>(pg->base);
    const uint64_t ab = mem::alias_base();
    const bool in_alias = b0 >= ab && b0 + pg->size <= ab + mem::kAliasSize;
    if (!pg->viewed && !(vamm && in_alias)) return nullptr;
    const uint64_t budget = mirror_cap_bytes();
    if (budget == 0) return nullptr;

    auto m = std::make_unique<Mirror>();
    // Without tracking of the CPU's writes there is no copy: a copy that misses a write serves old vertices and indices, and after an area
    // load those can point anywhere (an untracked experiment lost the Vulkan device at the first load).
    m->ww = mem::ww::region_create(reinterpret_cast<uint64_t>(pg->base), pg->size);
    if (!m->ww) {
        NXLOG_I(kTag, "pool %p (%llu KiB) gets no device-local copy: its writes cannot be tracked (not in the heap's primary view)",
                static_cast<void*>(pg->base), static_cast<unsigned long long>(pg->size >> 10));
        return nullptr;
    }
    const size_t nchunks = static_cast<size_t>((pg->size + granule_bytes() - 1) / granule_bytes());
    m->chunks.resize(nchunks);
    m->chunk_host.assign(nchunks, 0);
    m->chunk_used.assign(nchunks, 0);
    m->pg = pg;
    m->pool_flags = mp->flags;
    m->npages = pg->size / kPageBytes;
    const size_t words = static_cast<size_t>((m->npages + 63) / 64);
    m->want.assign(words, 0);
    m->copied_at.assign(static_cast<size_t>(m->npages), 0);
    m->used.assign(words, 0);
    m->touched.assign(words, 0);
    m->score.assign(static_cast<size_t>(m->npages), 0);
    m->backoff.assign(static_cast<size_t>(m->npages), 0);
    m->hot_until.assign(static_cast<size_t>(m->npages), 0);
    m->pool_bytes = pg->size;
    m->only_mb.assign(static_cast<size_t>((m->pool_bytes >> 20) + 1), 0);
    m->gpu_wr.assign(static_cast<size_t>(m->npages), 0);
    m->cpu_wr_at.assign(static_cast<size_t>(m->npages), 0);
    m->cpu_wr_blk.assign(static_cast<size_t>((m->npages + 63) >> 6), 0);
    m->gpu_new.reset(new std::atomic<uint64_t>[words]);
    m->cpu_read.reset(new std::atomic<uint64_t>[words]);
    for (size_t i = 0; i < words; ++i) { m->gpu_new[i].store(0, std::memory_order_relaxed); m->cpu_read[i].store(0, std::memory_order_relaxed); }
    out_register(m.get());
    NXLOG_I(kTag, "pool %p: device-local copy (%llu KiB in %zu chunks made on demand, pool flags 0x%x, %s)", static_cast<void*>(pg->base),
            static_cast<unsigned long long>(pg->size >> 10), m->chunks.size(), static_cast<unsigned>(mp->flags), "writes tracked");
    m->unshared = !pg->viewed && in_alias && mem::ww::region_is_vamm(m->ww) && pools_unshared();
    std::lock_guard<std::mutex> cap_lk(g_cap_mu);
    m->cap_id = ++g_cap_next_id;
    reserve_start();
    pg->mirror = m.release();
    g_mirrors.push_back(pg->mirror);
    return pg->mirror;
}

// The CPU wrote these pages since their copy: they wait for the next draw that wants them. A copy the CPU overwrote before any draw read it
// was wasted (data the game writes for one frame, a ring buffer): after kHotHits of those in a row the page is hot and stays in the pool for
// a hold that doubles every time it comes back.
void absorb_writes(Mirror& m, uint32_t now) {
    g_written_tmp.clear();
    mem::ww::take_written(m.ww, g_written_tmp);
    m.st_written += static_cast<int64_t>(g_written_tmp.size());
    for (uint64_t p : g_written_tmp) {
        const size_t i = static_cast<size_t>(p);
        m.set_cpu_wr(i, now ? now : 1);
        bit_put(m.want, p, false);
        if (m.copied_at[i] == 0) continue;                     // never copied: nothing was wasted
        const bool soon = hot_used_on() && now - m.copied_at[i] <= kHotWindow;   // rewritten right after its copy: per-frame data
        if (bit_get(m.used, p) && !soon) {
            m.score[i] = 0;
            m.backoff[i] = 0;
            continue;
        }
        if (++m.score[i] >= kHotHits) {
            if (m.hot_until[i] <= now) g_st_hot.fetch_add(1, std::memory_order_relaxed);
            m.hot_until[i] = now + (kHotHold << m.backoff[i]);
            if (m.backoff[i] < kHotMaxShift) ++m.backoff[i];
            m.score[i] = 0;
        }
    }
}

bool new_get(const Mirror& m, uint64_t p) { return (m.gpu_new[static_cast<size_t>(p >> 6)].load(std::memory_order_acquire) >> (p & 63)) & 1; }

bool copyable(const Mirror& m, uint64_t i, uint32_t now) {
    return bit_get(m.want, i) && !page_valid(m, i) && !new_get(m, i) && m.hot_until[static_cast<size_t>(i)] <= now && !mem::ww::page_banned(m.ww, i);
}

// [nvn] mirror_valid_s (default 60; 0 = off): how long a page may stay valid without being copied again.
//
// A valid page is armed, so every write-watch poll walks it. Nothing ever released one: the pages the game uploads once (textures,
// meshes, static buffers) stay armed for the whole session, and in a long one the poll grew from 0.7 ms to 11-15 ms a frame while the
// frame rate fell from 60 to 36 (issue #115, measured over 113 minutes: "valid" went 201 MiB -> 1068 MiB with the mirror count flat at
// 15, so it was not a leak). Releasing a page costs nothing but one copy the next time a draw binds it, so the armed set follows the
// working set instead of everything ever touched. The sweep is bounded per submission so a big pool cannot stall one frame.

uint32_t valid_age_presents() {
    static const uint32_t v = [] {
        const int64_t s = config_get_int("nvn", "mirror_valid_s", 60);
        const int64_t presents = s > 0 ? s * 60 : 0;   // the counter is presents; 60 fps is the target this pool code already assumes
        return static_cast<uint32_t>(presents > 0x7fffffff ? 0x7fffffff : presents);
    }();
    return v;
}

void sweep_stale_pages(uint32_t now) {
    const uint32_t age = valid_age_presents();
    if (!age) return;
    static uint32_t last = 0;
    if (now - last < 15) return;
    last = now;
    const size_t nm = g_mirrors.size();
    if (!nm) return;
    constexpr uint64_t kSweepScanBudget = 16384;
    constexpr size_t kSweepReleaseCap = 256;
    static size_t s_mi = 0;
    static uint64_t s_pi = 0;
    if (s_mi >= nm) { s_mi = 0; s_pi = 0; }
    static std::vector<std::pair<Mirror*, uint64_t>> to_release;
    to_release.clear();
    uint64_t released = 0, scanned = 0, old = 0, valid = 0, used = 0;
    const uint32_t touch_stamp = now ? now : 1;
    bool budget_hit = false;
    for (size_t step = 0; step < nm && !budget_hit; ++step) {
        Mirror& m = *g_mirrors[s_mi];
        if (m.ww && m.npages > 0 && m.copied_at.size() >= m.npages) {
            uint64_t p = s_pi < m.npages ? s_pi : 0;
            for (; p < m.npages; ++p) {
                ++scanned;
                const uint32_t c = m.copied_at[static_cast<size_t>(p)];
                if (c && now - c > age) {
                    ++old;
                    if (!page_valid(m, p)) {
                        m.copied_at[static_cast<size_t>(p)] = 0;
                        bit_put(m.touched, p, false);
                        m.known.forget();
                    } else {
                        ++valid;
                        if (bit_get(m.touched, p)) {
                            bit_put(m.touched, p, false);
                            m.known.forget();
                            m.copied_at[static_cast<size_t>(p)] = touch_stamp;
                        } else if (bit_get(m.used, p)) {
                            ++used;
                            to_release.emplace_back(&m, p);
                        }
                    }
                }
                if (to_release.size() >= kSweepReleaseCap || scanned >= kSweepScanBudget) {
                    if (p + 1 >= m.npages) {
                        s_mi = (s_mi + 1) % nm;
                        s_pi = 0;
                    } else {
                        s_pi = p + 1;
                    }
                    budget_hit = true;
                    break;
                }
            }
            if (budget_hit) break;
        }
        s_mi = (s_mi + 1) % nm;
        s_pi = 0;
    }
    if (!to_release.empty()) {
        std::lock_guard<std::mutex> lk(g_cap_mu);      // a game-thread capture holds this while it names pages
        for (const auto& [mp, p] : to_release) {
            if (page_valid(*mp, p)) {
                mem::ww::release_written(mp->ww, p);   // not armed, not valid, written: the next bind copies it once more
                ++released;
            }
            mp->copied_at[static_cast<size_t>(p)] = 0;
            bit_put(mp->touched, p, false);
            mp->known.forget();
            bit_put(mp->used, p, false);
        }
    }
    static const bool sweep_diag = std::getenv("NXRT_MIRROR_SWEEP_DIAG") != nullptr;
    if (released || sweep_diag) {
        NXLOG_I(kTag, "pool sweep: mirrors %zu, scanned %llu, older %llu, valid %llu, used %llu, released %llu (age %u presents)",
                g_mirrors.size(), static_cast<unsigned long long>(scanned), static_cast<unsigned long long>(old),
                static_cast<unsigned long long>(valid), static_cast<unsigned long long>(used),
                static_cast<unsigned long long>(released), age);
    }
}

void log_summary(uint32_t now) {
    static uint32_t last = 0;
    if (now - last < 1200) return;
    last = now;
    uint64_t valid = 0, hot = 0;
    for (const Mirror* m : g_mirrors)
        for (uint64_t p = 0; p < m->npages; ++p) {
            valid += page_valid(*m, p) ? 1 : 0;
            hot += m->hot_until[static_cast<size_t>(p)] > now ? 1 : 0;
        }
    NXLOG_I(kTag, "pool mirrors: %zu, %llu MiB, valid %llu MiB, hot %llu KiB; binds to mirrors %lld, to pools %lld; copied %lld MiB; write faults %llu",
            g_mirrors.size(), static_cast<unsigned long long>(g_mirror_bytes >> 20), static_cast<unsigned long long>(valid * kPageBytes >> 20),
            static_cast<unsigned long long>(hot * kPageBytes >> 10), static_cast<long long>(g_st_dev_binds.load()), static_cast<long long>(g_st_host_binds.load()),
            static_cast<long long>(g_st_copied.load() >> 20), static_cast<unsigned long long>(mem::ww::faults()));
    NXLOG_I(kTag, "pool mirror binds (copy/pool/not eligible): vertex %lld/%lld/%lld index %lld/%lld/%lld uniform %lld/%lld/%lld; GPU writes (calls/pages): storage %lld/%lld "
            "stream-out %lld/%lld image copy %lld/%lld update %lld/%lld fill %lld/%lld copy %lld/%lld",
            (long long)g_use_dev[0], (long long)g_use_host[0], (long long)g_use_skip[0], (long long)g_use_dev[1], (long long)g_use_host[1], (long long)g_use_skip[1],
            (long long)g_use_dev[2], (long long)g_use_host[2], (long long)g_use_skip[2], (long long)g_wr_calls[0], (long long)g_wr_pages[0], (long long)g_wr_calls[1],
            (long long)g_wr_pages[1], (long long)g_wr_calls[2], (long long)g_wr_pages[2], (long long)g_wr_calls[3], (long long)g_wr_pages[3], (long long)g_wr_calls[4],
            (long long)g_wr_pages[4], (long long)g_wr_calls[5], (long long)g_wr_pages[5]);
    NXLOG_I(kTag, "pool mirror binds not eligible: outside a pool %lld, over 64 MiB %lld, pool without a copy %lld, across two chunks %lld, no chunk %lld",
            (long long)g_skip_why[0], (long long)g_skip_why[1], (long long)g_skip_why[2], (long long)g_skip_why[3], (long long)g_skip_why[4]);
    std::vector<const Mirror*> top(g_mirrors.begin(), g_mirrors.end());
    std::sort(top.begin(), top.end(), [](const Mirror* a, const Mirror* b) { return a->st_copied > b->st_copied; });
    for (size_t i = 0; i < top.size() && i < 6; ++i) {
        uint64_t v = 0;
        for (uint64_t p = 0; p < top[i]->npages; ++p) v += page_valid(*top[i], p) ? 1 : 0;
        NXLOG_I(kTag, "  mirror of %llu KiB (flags 0x%x): valid %llu KiB, copied %lld KiB, written by the CPU after a copy %lld KiB", (unsigned long long)(top[i]->npages * 4),
                top[i]->pool_flags, (unsigned long long)(v * 4), (long long)(top[i]->st_copied * 4), (long long)(top[i]->st_written * 4));
    }
}

struct MirrorGauges {
    MirrorGauges() {
        nxrt::gauge_register("nvn.mirror.bytes", [] { return g_st_live_bytes.load(std::memory_order_relaxed); });
        nxrt::gauge_register("nvn.mirror.copied_mb", [] { return g_st_copied.load(std::memory_order_relaxed) >> 20; });
        nxrt::gauge_register("nvn.mirror.dev_binds", [] { return g_st_dev_binds.load(std::memory_order_relaxed); });
        nxrt::gauge_register("nvn.mirror.host_binds", [] { return g_st_host_binds.load(std::memory_order_relaxed); });
        nxrt::gauge_register("nvn.mirror.hot_pages", [] { return g_st_hot.load(std::memory_order_relaxed); });
        // the hitch log (nxrt/gauge.h): growth during a slow frame
        nxrt::hitch_add_counter("pool_mirror_copied_kb", []() -> uint64_t { return static_cast<uint64_t>(g_st_copied.load(std::memory_order_relaxed)) >> 10; });
        nxrt::hitch_add_counter("write_faults", []() -> uint64_t { return mem::ww::faults(); });
        nxrt::hitch_add_counter("mirror_arms_deferred", []() -> uint64_t { return g_st_arm_deferred.load(std::memory_order_relaxed); });
        nxrt::hitch_add_counter("pool_mirror_chunks_mb", []() -> uint64_t { return g_st_chunk_bytes_made.load(std::memory_order_relaxed) >> 20; });
        nxrt::hitch_add_counter("pools_imported", []() -> uint64_t { Counters* c = counters_if(); return c ? c->pools_imported.load(std::memory_order_relaxed) : 0; });
    }
    ~MirrorGauges() {
        for (const char* n : {"nvn.mirror.bytes", "nvn.mirror.copied_mb", "nvn.mirror.dev_binds", "nvn.mirror.host_binds", "nvn.mirror.hot_pages"}) nxrt::gauge_unregister(n);
    }
};
MirrorGauges g_mirror_gauges;

}  // namespace

uint64_t device_vram_cached() {
    const uint64_t cached = g_device_vram.load(std::memory_order_relaxed);
    if (cached) return cached;
    return device_vram_bytes_now();
}

void out_unregister(Mirror* m);
void out_retire();
void out_log();

bool mirror_enabled() { return mirror_mode() != MirrorMode::Off; }
bool pool_copies_possible() { return mirror_cap_bytes() != 0; }

// 12 MiB tail overlap: 4K NV12 video frames (3840x2160x1.5 = 12,441,600 B = 0xBDD800, bound as a read-only fragment SSBO)
// cross 32 MiB granules by up to 11.87 MiB and must stay inside one mirror chunk instead of escaping to disjoint host chunks.
constexpr uint64_t kMirrorCaptureOverlap = 12ull << 20;   // > 11.87 MiB 4K NV12 video frame & 8 MiB import_overlap()

// File-local: both callers below want the same number, and it is the one thing that must not drift
// between the bounds the plan checks and the bounds the copy is actually laid out with.
static uint64_t mirror_capture_overlap() { return mirror_capture_on() ? std::max(kMirrorCaptureOverlap, import_overlap()) : 0; }

// texel buffer and transfer source usage: compute dispatches bind the copy directly as storage and texel buffers, and their results go
// back to the pool from it (nvn_replay.cpp, compute shadows)
static VkBufferUsageFlags mirror_usage() {
    return VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
           VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
           VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
           (device().features().transform_feedback ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT : 0u);
}

// ---- [nvn] mirror_reserve: device-local chunks of the copies made ahead, off the render thread -----------------------------------------
// A chunk is made when a draw first binds one of its pages, on the render thread. When the memory block VMA suballocates from is full,
// vmaCreateBuffer asks the driver for a new one, and on an RX 9070 XT that vkAllocateMemory took 85-200 ms in the middle of a cutscene
// (issue #17: the frame shows as "pool_mirror_chunks_mb +44" with the time in the replay). A few chunks of the usual size (one granule
// plus the overlap) are made ahead on this thread instead, each its own allocation (no shared block is held while the driver works), and
// mirror_chunk takes one when the size matches. Within the copies' budget: the chunks kept ready count against it.
namespace {
std::mutex g_rs_mu;
std::condition_variable g_rs_cv;
std::thread g_rs_thread;
std::vector<gfx::Buffer> g_rs_ready;
uint64_t g_rs_bytes = 0;            // the size kept ready
uint64_t g_rs_cap = 0;              // the copies' budget (mirror_cap_bytes)
size_t g_rs_want = 0;               // [nvn] mirror_reserve
bool g_rs_inited = false, g_rs_stop = false;

void reserve_main() {
    log_set_thread_name("nvn-mirror-reserve");
    std::unique_lock<std::mutex> lk(g_rs_mu);
    while (!g_rs_stop) {
        if (g_rs_ready.size() >= g_rs_want) {
            g_rs_cv.wait(lk);
            continue;
        }
        const uint64_t live = static_cast<uint64_t>(std::max<int64_t>(0, g_st_live_bytes.load(std::memory_order_relaxed)));
        if (vram_is_tight() || live + (g_rs_ready.size() + 1) * g_rs_bytes > g_rs_cap) {      // nothing more fits: wait until a copy goes or one is taken
            g_rs_cv.wait_for(lk, std::chrono::seconds(2));
            continue;
        }
        const uint64_t bytes = g_rs_bytes;
        lk.unlock();
        gfx::Buffer b;
        const VkResult r = device().create_buffer(bytes, mirror_usage(), gfx::MemoryUse::GpuOnlyDedicated, &b, "nvn pool mirror (reserve)");
        lk.lock();
        if (r != VK_SUCCESS) {     // chunks are made at the draw meanwhile; another program may give its memory back
            static bool logged = false;
            if (!logged)
                NXLOG_W(kTag, "mirror_reserve: a %llu MiB chunk could not be made ahead (VkResult %d): tried again every 30 s",
                        static_cast<unsigned long long>(bytes >> 20), static_cast<int>(r));
            logged = true;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!g_rs_stop && g_rs_cv.wait_until(lk, until) != std::cv_status::timeout) {}
            continue;
        }
        if (g_rs_stop) {
            lk.unlock();
            device().destroy_buffer(b);
            lk.lock();
            break;
        }
        g_rs_ready.push_back(b);
    }
}

// Starts the thread, the first time a pool gets a copy. [nvn] mirror_reserve: how many; an area can need several in one frame, so a card with
// room keeps more ready.
void reserve_start() {
    std::lock_guard<std::mutex> lk(g_rs_mu);
    if (g_rs_inited) return;
    g_rs_inited = true;
    g_rs_cap = mirror_cap_bytes();
    const int64_t n = config_get_int("nvn", "mirror_reserve", g_rs_cap >= (uint64_t{6} << 30) ? 8 : 2);
    g_rs_want = n > 0 ? static_cast<size_t>(std::min<int64_t>(n, 16)) : 0;
    g_rs_bytes = granule_bytes() + mirror_capture_overlap();
    g_rs_stop = false;
    if (!g_rs_want) return;
    g_rs_thread = std::thread(reserve_main);
    NXLOG_I(kTag, "mirror_reserve: %zu chunks of %llu MiB made ahead on a background thread", g_rs_want, static_cast<unsigned long long>(g_rs_bytes >> 20));
}

// A chunk of `bytes` made ahead, in *out (false: none of that size is ready; the caller makes it).
bool reserve_take(uint64_t bytes, gfx::Buffer* out) {
    std::lock_guard<std::mutex> lk(g_rs_mu);
    if (!g_rs_want || bytes != g_rs_bytes) return false;
    bool took = false;
    if (!g_rs_ready.empty()) {
        *out = g_rs_ready.back();
        g_rs_ready.pop_back();
        took = true;
    }
    g_rs_cv.notify_all();
    return took;
}

// pool_shutdown: the thread stops and the chunks still ready are freed (a later back end starts clean).
void reserve_shutdown() {
    {
        std::lock_guard<std::mutex> lk(g_rs_mu);
        g_rs_stop = true;
    }
    g_rs_cv.notify_all();
    if (g_rs_thread.joinable()) g_rs_thread.join();
    std::lock_guard<std::mutex> lk(g_rs_mu);
    for (gfx::Buffer& b : g_rs_ready) device().destroy_buffer(b);
    g_rs_ready.clear();
    g_rs_inited = false;
}
}  // namespace

std::atomic<bool> g_vram_tight{false};
std::atomic<uint64_t> g_vram_need{0};       // bytes to give back, as of the last sample (mirror_trim)
bool vram_is_tight() { return g_vram_tight.load(std::memory_order_relaxed); }

// When the driver's budget is nearly used up it starts moving memory to system RAM by its own choice, render targets included. So the copies, which
// only make reads faster, stop growing first and the chunks made ahead go back. Then the parts of the copies that no draw has used lately (mirror_trim).
void vram_sample() {
    static const bool on = config_get_bool("nvn", "vram_step_down", true);
    static std::atomic<int64_t> next_ns{0};
    if (!on || !counters_if()) return;
    const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
    int64_t due = next_ns.load(std::memory_order_relaxed);
    if (now < due || !next_ns.compare_exchange_strong(due, now + std::chrono::steady_clock::duration(std::chrono::milliseconds(500)).count())) return;
    uint64_t used = 0, budget = 0;
    if (!device().vram_usage(&used, &budget)) return;
#ifdef _WIN32
    constexpr bool charged = true;
#else
    static const bool charged = device().properties().deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;      // a card's own memory is not the PC's here
#endif
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    const bool known = charged && GlobalMemoryStatusEx(&ms);
    const uint64_t ram = known ? ms.ullAvailPageFile : 0, ram_all = known ? ms.ullTotalPageFile : 0;
    static bool ram_was = false;                  // one caller at a time (next_ns)
    ram_was = gfx::ram_tight(ram, ram_all, ram_was);
    const bool was = vram_is_tight(), full = gfx::vram_tight(used, budget, was), tight = full || ram_was;
    g_vram_need.store(full ? gfx::vram_short(used, budget) : ram_was ? 256ull << 20 : 0, std::memory_order_relaxed);
    if (tight == was) return;
    g_vram_tight.store(tight, std::memory_order_relaxed);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 20)
        NXLOG_I(kTag, "video memory: %llu of %llu MiB used, the PC has %llu of %llu MiB left: pool copies %s", static_cast<unsigned long long>(used >> 20),
                static_cast<unsigned long long>(budget >> 20), static_cast<unsigned long long>(ram >> 20), static_cast<unsigned long long>(ram_all >> 20),
                tight ? "stop growing" : "may grow again");
    if (tight) reserve_drop();
}

bool reserve_drop() {
    std::lock_guard<std::mutex> lk(g_rs_mu);
    if (g_rs_ready.empty()) return false;
    for (gfx::Buffer& b : g_rs_ready) device().destroy_buffer(b);
    g_rs_ready.clear();
    return true;
}

int64_t g_test_mirror_cap = -1;
uint64_t g_mirror_short = 0;                // render thread: bytes of parts that went to system memory since the last trim
uint64_t mirror_room() {
    const uint64_t cap = g_test_mirror_cap >= 0 ? static_cast<uint64_t>(g_test_mirror_cap) : mirror_cap_bytes();
    return vram_is_tight() || g_mirror_bytes >= cap ? 0 : cap - g_mirror_bytes;
}



void mirror_chunk_bounds(const Mirror& m, size_t ci, uint64_t* lo, uint64_t* hi) {
    bind_chunk_bounds(ci, granule_bytes(), m.pool_bytes, mirror_capture_overlap(), lo, hi);
}

bool mirror_has_any_chunk(const Mirror& m) {
    for (const gfx::Buffer& c : m.chunks)
        if (c.buffer) return true;
    return !m.spans.empty();
}

// fn(buffer, lo, hi) for every copy that holds bytes of the pool range [a, b): the copy's byte 0 is pool offset lo.
template <class Fn>
void for_each_copy(const Mirror& m, uint64_t a, uint64_t b, Fn&& fn) {
    for (size_t ci = 0; ci < m.chunks.size(); ++ci) {
        if (!m.chunks[ci].buffer) continue;
        uint64_t lo = 0, hi = 0;
        mirror_chunk_bounds(m, ci, &lo, &hi);
        if (lo < b && a < hi) fn(m.chunks[ci].buffer, lo, hi);
    }
    for (const CapSpan& s : m.spans)
        if (s.lo < b && a < s.hi) fn(s.buf.buffer, s.lo, s.hi);
}

bool mirror_has_any_copy_but(const Mirror& m, size_t ci) {
    for (size_t i = 0; i < m.chunks.size(); ++i)
        if (i != ci && m.chunks[i].buffer) return true;
    return !m.spans.empty();
}

// The span that holds the pool range [a, b) whole (null: there is none).
const CapSpan* mirror_span_of(const Mirror& m, uint64_t a, uint64_t b) {
    for (const CapSpan& s : m.spans)
        if (s.lo <= a && b <= s.hi) return &s;
    return nullptr;
}

// Makes the span for the pool range [a, b), which no span holds yet (null: too many, over the budget or out of video memory). XC3 binds
// 100 MiB blocks and 20 MiB per-frame ones: read live, the draws saw the game's writes for the next frame. Spans it overlaps become part of it.
const CapSpan* mirror_make_span(Mirror& m, uint64_t a, uint64_t b) {
    CapSpan s;
    bind_span_bounds(a, b, granule_bytes(), m.pool_bytes, &s.lo, &s.hi);
    for (bool grew = true; grew;) {
        grew = false;
        for (const CapSpan& o : m.spans)
            if (o.lo < s.hi && s.lo < o.hi && (o.lo < s.lo || o.hi > s.hi)) {
                s.lo = std::min(s.lo, o.lo);
                s.hi = std::max(s.hi, o.hi);
                grew = true;
            }
    }
    const uint64_t bytes = s.hi - s.lo;
    if (m.spans.size() >= kMaxCapSpans || bytes > kMaxCapSpanBytes || bytes > mirror_room()) return nullptr;
    const VkCommandBuffer pc = g_cur_frame ? g_cur_frame->prologue() : VK_NULL_HANDLE;
    if (!pc) return nullptr;
    const VkBufferUsageFlags usage = mirror_usage();
    if (device().create_buffer(bytes, usage, gfx::MemoryUse::GpuOnlyDedicated, &s.buf, "nvn pool mirror span") != VK_SUCCESS) return nullptr;
    g_mirror_bytes += bytes;
    g_st_chunk_bytes_made.fetch_add(bytes, std::memory_order_relaxed);
    NXLOG_I(kTag, "pool %p: a copy of %llu MiB at offset 0x%llx for a block of %llu KiB at 0x%llx", static_cast<void*>(m.pg->base),
            static_cast<unsigned long long>(bytes >> 20), static_cast<unsigned long long>(s.lo),
            static_cast<unsigned long long>((b - a) >> 10), static_cast<unsigned long long>(a));
    // What the chunks and older spans hold comes along (it may be a result the pool does not have); pages no chunk holds are read at their
    // next use.
    memory_barrier(pc);
    const uint64_t granule = granule_bytes();
    for (uint64_t lo = s.lo; lo < s.hi; lo += granule) {
        const size_t ci = static_cast<size_t>(lo / granule);
        const uint64_t hi = std::min(s.hi, lo + granule);
        if (mirror_span_of(m, lo, hi)) continue;   // spans are whole granules: copied below
        if (ci < m.chunks.size() && m.chunks[ci].buffer) {
            const VkBufferCopy c{0, lo - s.lo, hi - lo};
            vkCmdCopyBuffer(pc, m.chunks[ci].buffer, s.buf.buffer, 1, &c);
        } else {
            const uint64_t p0 = lo / kPageBytes, p1 = std::min<uint64_t>((hi + kPageBytes - 1) / kPageBytes, m.npages);
            if (p1 > p0) mem::ww::invalidate(m.ww, p0, p1 - p0);
        }
    }
    memory_barrier(pc);
    for (const CapSpan& o : m.spans) {
        if (o.lo >= s.hi || s.lo >= o.hi) continue;
        const VkBufferCopy c{0, o.lo - s.lo, o.hi - o.lo};
        vkCmdCopyBuffer(pc, o.buf.buffer, s.buf.buffer, 1, &c);
    }
    memory_barrier(pc);
    {
        std::lock_guard<std::mutex> lk(g_cap_mu);   // a game-thread capture looks at the list
        std::erase_if(m.spans, [&](const CapSpan& o) {
            if (o.lo >= s.hi || s.lo >= o.hi) return false;
            g_mirror_bytes -= std::min<uint64_t>(g_mirror_bytes, o.hi - o.lo);
            forget_buffer_views(o.buf.buffer);
            g_cur_frame->defer([buf = o.buf]() mutable { device().destroy_buffer(buf); });
            return true;
        });
        m.spans.push_back(s);
    }
    g_st_live_bytes.store(static_cast<int64_t>(g_mirror_bytes), std::memory_order_relaxed);
    return &m.spans.back();
}

uint32_t g_chunk_clock = 0;                 // render thread: seconds, as of the submission's start
constexpr uint32_t kIdleSeconds = 10;

namespace {
bool cap_write_pending(const Mirror* m, uint64_t lo, uint64_t hi);       // further down
}  // namespace

// Whether the part may hold results of the GPU that are nowhere else, or not yet.
bool chunk_only_copy(const Mirror& m, size_t ci) {
    uint64_t lo = 0, hi = 0;
    mirror_chunk_bounds(m, ci, &lo, &hi);
    if (cap_write_pending(&m, lo, hi)) return true;
    const auto a = m.only_mb.begin() + static_cast<ptrdiff_t>(lo >> 20), b = m.only_mb.begin() + static_cast<ptrdiff_t>((hi + 0xfffff) >> 20);
    return std::find(a, b, 1) != b;
}
void chunk_drop(gfx::Buffer& c) {           // under g_cap_mu
    forget_buffer_views(c.buffer);
    defer_destroy([old = c]() mutable { device().destroy_buffer(old); });
    c = gfx::Buffer{};
}

// As mirror_trim: a part in use that was put into system memory while video memory was short is dropped once there is room for it, and the next draw
// makes it in video memory. One at a time, and only with room for another one, so that a full card does not move parts to and fro.
bool mirror_bring_back() {
    const uint64_t room = mirror_room();
    for (Mirror* m : g_mirrors)
        for (size_t ci = 0; ci < m->chunks.size(); ++ci) {
            if (!m->chunks[ci].buffer || !m->chunk_host[ci] || room < 2 * m->chunks[ci].size || g_chunk_clock - m->chunk_used[ci] > 2 || chunk_only_copy(*m, ci)) continue;
            std::lock_guard<std::mutex> lk(g_cap_mu);
            chunk_drop(m->chunks[ci]);
            m->chunk_host[ci] = 0;
            return true;
        }
    return false;
}

void test_mirror_limit(int64_t bytes) { g_test_mirror_cap = bytes; }
size_t test_mirror_host_parts() {
    size_t n = 0;
    for (const Mirror* m : g_mirrors)
        for (size_t ci = 0; ci < m->chunks.size(); ++ci) n += m->chunks[ci].buffer && m->chunk_host[ci];
    return n;
}

// Render thread, at the start of a submission, before anything of it is recorded. What goes is copied from the pool again when a draw wants it.
uint64_t mirror_trim(uint64_t need, uint32_t idle_s) {
    std::vector<gfx::IdlePart> all;
    for (size_t mi = 0; mi < g_mirrors.size(); ++mi) {
        const Mirror& m = *g_mirrors[mi];
        for (size_t ci = 0; ci < m.chunks.size(); ++ci) {
            if (!m.chunks[ci].buffer || m.chunk_host[ci]) continue;
            all.push_back({mi, ci, m.chunks[ci].size, g_chunk_clock - m.chunk_used[ci], chunk_only_copy(m, ci)});
        }
    }
    uint64_t freed = 0;
    const std::vector<gfx::IdlePart> go = gfx::pick_idle(std::move(all), need, idle_s);
    if (go.empty()) return 0;
    {
        std::lock_guard<std::mutex> lk(g_cap_mu);          // a game-thread capture looks at the lists
        for (const gfx::IdlePart& p : go) {
            gfx::Buffer& c = g_mirrors[p.pool]->chunks[p.part];
            freed += c.size;
            g_mirror_bytes -= std::min<uint64_t>(g_mirror_bytes, c.size);
            chunk_drop(c);
        }
    }
    g_st_live_bytes.store(static_cast<int64_t>(g_mirror_bytes), std::memory_order_relaxed);
    static int logged = 0;
    if (logged++ < 40)
        NXLOG_I(kTag, "pool copies: %llu MiB given back in %zu parts, %llu MiB left", static_cast<unsigned long long>(freed >> 20), go.size(),
                static_cast<unsigned long long>(g_mirror_bytes >> 20));
    return freed;
}

void trim_tick() {
    static const auto t0 = std::chrono::steady_clock::now();
    const uint32_t was = std::exchange(g_chunk_clock, static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count()));
    if (was != g_chunk_clock && mirror_capture_on()) {      // once a second: our own limit, which the driver's budget says nothing about
        if (const uint64_t need = std::exchange(g_mirror_short, 0)) mirror_trim(need, kIdleSeconds);
        mirror_bring_back();
    }
    if (!g_vram_need.load(std::memory_order_relaxed)) return;
    if (const uint64_t need = g_vram_need.exchange(0, std::memory_order_relaxed)) {
        tex_drop_kept();
        if (mirror_capture_on()) mirror_trim(need, kIdleSeconds);
    }
}

// The chunk of the copy that holds page `page`, made now if it is not yet (null: over the budget or out of video memory).
VkBuffer mirror_chunk(Mirror& m, uint64_t page) {
    const size_t ci = static_cast<size_t>(page * kPageBytes / granule_bytes());
    if (ci >= m.chunks.size()) return VK_NULL_HANDLE;
    gfx::Buffer& c = m.chunks[ci];
    m.chunk_used[ci] = g_chunk_clock;
    if (c.buffer) return c.buffer;
    uint64_t c_lo = 0, c_hi = 0;
    mirror_chunk_bounds(m, ci, &c_lo, &c_hi);
    const uint64_t bytes = c_hi - c_lo;
    bool use_host = false;
    if (bytes > mirror_room()) {
        if (!mirror_capture_on()) {
            static bool logged = false;
            if (!logged) { logged = true; NXLOG_I(kTag, "pool copies: no more video memory for them (%llu MiB taken): further chunks stay in the pools", static_cast<unsigned long long>(g_mirror_bytes >> 20)); }
            return VK_NULL_HANDLE;
        }
        use_host = true;
        g_mirror_short += bytes;
    }
    const VkBufferUsageFlags usage = mirror_usage();
    // its own allocation: a chunk made here never waits for VMA to get a whole new block (up to 256 MiB) from the driver
    const gfx::MemoryUse mem_use = use_host ? gfx::MemoryUse::System : gfx::MemoryUse::GpuOnlyDedicated;
    const bool ahead = !use_host && reserve_take(bytes, &c);
    if (!ahead && device().create_buffer(bytes, usage, mem_use, &c, "nvn pool mirror") != VK_SUCCESS) {
        if (!use_host && mirror_capture_on() && device().create_buffer(bytes, usage, gfx::MemoryUse::System, &c, "nvn pool mirror (host)") == VK_SUCCESS) {
            use_host = true;
        } else {
            c = gfx::Buffer{};
            static bool logged = false;
            if (!logged) { logged = true; NXLOG_W(kTag, "a device-local chunk of %llu MiB could not be made: those pages stay in the pool", static_cast<unsigned long long>(bytes >> 20)); }
            return VK_NULL_HANDLE;
        }
    }
    m.chunk_host[ci] = use_host ? 1 : 0;
    if (mirror_capture_on()) {
        // What a span or a neighbouring chunk holds comes from it: the draws' results are there, and not in the pool before their submission has
        // run (vertex shader results never are). Read again from the pool, those pages lost them in every copy: XC3 builds a character's eyes
        // once, while its copies are still being made. The other pages are read at their next use.
        const VkCommandBuffer pc = g_cur_frame && mirror_has_any_copy_but(m, ci) ? g_cur_frame->prologue() : VK_NULL_HANDLE;
        uint64_t at = c_lo;
        const auto drop = [&](uint64_t a, uint64_t b) {
            const uint64_t p0 = a / kPageBytes, p1 = std::min<uint64_t>(b / kPageBytes, m.npages);
            if (p1 > p0) mem::ww::invalidate(m.ww, p0, p1 - p0);
        };
        while (at < c_hi) {
            VkBuffer from = VK_NULL_HANDLE;   // the copy that holds the most from `at` on, else the next one
            uint64_t f_lo = 0, f_hi = 0;
            if (pc) for_each_copy(m, at, c_hi, [&](VkBuffer b, uint64_t lo, uint64_t hi) {
                if (b == c.buffer) return;
                const bool here = lo <= at, best_here = from && f_lo <= at;
                if (!from || (here && !best_here) || (here && best_here && hi > f_hi) || (!here && !best_here && lo < f_lo)) from = b, f_lo = lo, f_hi = hi;
            });
            if (!from) break;
            const uint64_t a = std::max(at, f_lo), b = std::min(c_hi, f_hi);
            drop(at, a);
            memory_barrier(pc);
            const VkBufferCopy cp{a - f_lo, a - c_lo, b - a};
            vkCmdCopyBuffer(pc, from, c.buffer, 1, &cp);
            memory_barrier(pc);
            at = b;
        }
        drop(at, c_hi);
    }
    if (!use_host) {
        g_mirror_bytes += bytes;
        g_st_chunk_bytes_made.fetch_add(bytes, std::memory_order_relaxed);
        g_st_live_bytes.store(static_cast<int64_t>(g_mirror_bytes), std::memory_order_relaxed);
    }
    return c.buffer;
}

// The pool import the copies of mirror chunk `page` belongs to read from (imported now if it is not yet), and in *base the pool offset of its
// byte 0. A mirror chunk lies wholly in one import chunk: import strides are multiples of granule_bytes(). Null: the pool part cannot be imported.
VkBuffer mirror_src(Mirror& m, uint64_t page, uint64_t* base) {
    const PoolChunk* c = pool_chunk(m.pg, page * kPageBytes / m.pg->stride);
    if (!c) return VK_NULL_HANDLE;
    *base = c->off;
    return c->buffer;
}

// The copies recorded read these bytes of it.
void mirror_src_used(Mirror& m, uint64_t off, uint64_t size) { chunk_used(pool_chunk(m.pg, off / m.pg->stride), off, size); }

// ---- [nvn] mirror_capture: every GPU access to a mirrored pool goes through its copy --------------------------------------------------
// The model of the Switch 1 recomp of this game (github.com/AksharDP/xc2-recomp, MIT, runtime/vk_memory.c "VRAM mirror of buffer-bound
// pools"). The game rewrites per-frame data (vertices, uniforms, storage) with no fence while the GPU may still run a frame that reads it;
// any GPU read of the pool's live bytes can see the next frame's data (flashes, flicker). With the capture on:
// - a mirrored pool's copy is one buffer for the whole pool (no binding spans two chunks);
// - every read and write binding of a mirrored pool uses the copy; a page's first use arms its write tracking, reads its bytes and copies
//   them into the copy in the part's prologue;
// - the pages the CPU wrote since are found at the start of each submission (the write-watch poll, pages stay tracked) and copied into the
//   copy before anything of that submission runs: from then on the GPU reads the bytes of that moment, whatever the CPU writes later;
// - what the GPU writes into the copy goes back to the pool at the end of its submission (exact bound ranges), and the captures leave out
//   the bytes of such write-backs still in flight (the copy has the newer bytes there).
bool mirror_capture_on() {
    if (!active()) return false;   // no card yet, so no answer to keep: "auto" goes by its memory
    static const bool on = [] {
        // auto: on when the copies' budget can hold whole-pool copies (kCaptureMinBudget), else off
        const std::string s = config_get_str("nvn", "mirror_capture", "auto");
        const bool is_auto = s == "auto";
        const uint64_t budget = is_auto ? mirror_cap_bytes() : 0;
        const bool v = is_auto ? budget >= kCaptureMinBudget : config_get_bool("nvn", "mirror_capture", false);
        if (v) mem::ww::set_capture_owns_vamm(true);
        if (is_auto)
            NXLOG_I(kTag, "mirror_capture: %s (auto: the copies may take %llu MiB, %llu needed)", v ? "on" : "off",
                    static_cast<unsigned long long>(budget >> 20), static_cast<unsigned long long>(kCaptureMinBudget >> 20));
        // Lowering kCaptureMinBudget to 1536 MiB lets 8 GB NVIDIA cards (~1989 MiB quarter-VRAM budget) enable capture by default;
        // 4060 Laptop testing (2026-11-22) passed all cutscenes with capture on and no OOM.
        if (is_auto && !v)
            NXLOG_W(kTag, "mirror_capture: off - this device offers %llu MiB and the copies need %llu, so the flicker fix is not active;"
                          " [nvn] mirror_capture = 1 forces it (it may then run out of memory)",
                    static_cast<unsigned long long>(budget >> 20), static_cast<unsigned long long>(kCaptureMinBudget >> 20));
        else
            NXLOG_I(kTag, "mirror_capture: %s", v ? "on (every GPU access to a mirrored pool goes through its copy)" : "off");
        return v;
    }();
    return on;
}

namespace {
struct CapWrite {                         // pool offsets [lo, hi) the GPU writes in the copy
    Mirror* m;
    uint64_t lo, hi, serial;
    VkBuffer src = VK_NULL_HANDLE;        // g_cap_wb: the copy the range was bound from, whose byte 0 is pool offset src_lo
    uint64_t src_lo = 0, src_hi = 0;
};
std::vector<CapWrite> g_cap_wr;          // render thread: writes not known to be complete (their write-back may not have run)
bool cap_write_pending(const Mirror* m, uint64_t lo, uint64_t hi) {
    if (g_cap_wr.empty()) return false;
    const uint64_t done = poll_completed();
    return std::any_of(g_cap_wr.begin(), g_cap_wr.end(), [&](const CapWrite& w) { return w.m == m && w.serial > done && w.lo < hi && lo < w.hi; });
}
std::vector<CapWrite> g_cap_wb;          // render thread: the submission's writes, copied back to the pool at its end
VkCommandBuffer g_cap_pc = VK_NULL_HANDLE;   // the prologue the last first-use copy went into
enum CapEsc { kEscNoPool, kEscBig, kEscNoMirror, kEscNoChunk, kEscUntracked, kEscNoFrame, kEscUpload, kEscCount };
int64_t g_cap_esc[kEscCount] = {};       // render thread: bindings served from the pool's live bytes, by reason
int64_t g_cap_pool_writes = 0;
int64_t g_cap_again = 0;
std::atomic<int64_t> g_cap_take_ns{0}, g_cap_take_poll_ns{0}, g_cap_take_copy_ns{0}, g_cap_take_n{0}, g_cap_take_bytes{0};   // game thread (mirror_capture_take)
int64_t g_cap_apply_ns = 0, g_cap_ensure_ns = 0;                                // render thread                 // render thread: first-use bytes of pages that had been in the copy before          // render thread: GPU writes into a mirrored pool that did not go through the copy
int64_t g_cap_binds = 0, g_cap_wbinds = 0, g_cap_first = 0, g_cap_poll = 0, g_cap_excl = 0, g_cap_wbb = 0, g_cap_wbn = 0, g_cap_vb_subpage_wb = 0;

// ---- [nvn] pool_unshared: results of the GPU, copied into the game's memory by the CPU ------------------------------------------------
// mirror_capture_end records copies into a WbArena instead of the pool, and one WbCopy each. read_completed() applies them before it
// reports their submission as complete, so whoever sees it complete finds the bytes in the pool, as if the GPU had written them; a thread
// (nvn_gpu.cpp, writeback_loop) sees to it for a game that only looks at the memory.
//
// The write tracking cannot tell these writes from the game's. Taken for one, the whole page would be captured and put over what draws left
// in the copy next to the result (not written back, [nvn] mirror_gfx_storage_writeback = 0). So the page is remembered as it looks after the
// copy (Mirror::self_wr), unless the game had written to it already, and a capture leaves it out while it still looks like that.
constexpr uint64_t kWbArenaBytes = 1ull << 20;
struct WbArena { gfx::Buffer buf; };
// The bytes of pool range [lo, hi) as they were in the copy before the submission's first write to it.
//
// A result is a whole binding, and most of it is usually not what the shader wrote. Put back whole it lands on what the game wrote to its
// neighbours meanwhile. So words the GPU left as they were are not put back, and what the game wrote there, if the capture of its page had to leave
// the range out, goes into the copy with the next submission (WbPatch). Words, not bytes: half of a float each from two writers is a third value.
// (After LMWorks/CradleKit e3699eb2 and LuvAbyss/B3-Express 8309e6fe, GPL-3.0.) A store of the value that was there cannot be seen.
struct WbBefore { uint64_t lo, hi; const uint8_t* p; };
struct WbCopy { uint64_t serial; Mirror* m; uint64_t off, len; const uint8_t* src; std::vector<WbBefore> before; };
struct WbPatch { Mirror* m; uint64_t id, off, serial; std::vector<uint8_t> bytes; };
std::mutex g_wb_mu;                          // everything here; taken inside g_cap_mu, never around it
std::deque<WbCopy> g_wb;                     // in serial order
std::deque<std::pair<uint64_t, WbArena*>> g_wb_live;
std::vector<WbArena*> g_wb_free;
std::vector<Mirror*> g_wb_touched;           // wb_apply's own
std::vector<WbPatch> g_wb_patch;             // the game's words for the copies (mirror_capture_begin)
uint64_t g_wb_applied = 0;                   // the last submission whose results are in the pools
std::atomic<int64_t> g_wb_kept{0}, g_wb_patched{0};   // words of the game's that a result would have taken; bytes patched into the copies
struct CapBefore { const Mirror* m; VkBuffer src; uint64_t lo, hi; const uint8_t* p; };
std::vector<CapBefore> g_cap_before;         // render thread: of the submission being recorded
std::vector<WbArena*> g_cap_before_mem;
uint64_t g_cap_before_at = 0;
// The same for a pool the GPU writes itself (imported): its "before" stays on the GPU, which puts only the words it changed into the pool. Kept
// until the submission has run: the game's words a capture has to leave out meanwhile go into the copies by it (cap_patch).
constexpr uint64_t kWasBytes = 4ull << 20;
struct WasArena { gfx::Buffer buf; uint64_t at = 0; };
struct CapWas { const Mirror* m; VkBuffer src; uint64_t lo, hi, serial, off; std::shared_ptr<WasArena> mem; };      // whole words
std::vector<CapWas> g_cap_was;               // render thread: in serial order
std::vector<WasArena*> g_was_free;
std::shared_ptr<WasArena> g_was_cur;         // the one being filled, of submission g_was_serial
uint64_t g_was_serial = 0;
int64_t g_cap_merged = 0, g_cap_patches = 0;
struct CapLeft { Mirror* m; VkBuffer buf; uint64_t buf_size, src, lo, hi, done; };
std::vector<CapLeft> g_cap_left;             // render thread: captured bytes of which cap_put left some out
bool wb_merge_on() {
    static const bool on = config_get_bool("nvn", "writeback_merge", true);
    return on;
}
std::atomic<uint64_t> g_wb_first{UINT64_MAX};   // serial of the oldest one not applied yet
std::atomic<int64_t> g_wb_n{0}, g_wb_bytes{0}, g_wb_ns{0}, g_wb_self{0};

WbArena* wb_arena(uint64_t bytes) {
    if (bytes <= kWbArenaBytes) {
        std::lock_guard<std::mutex> lk(g_wb_mu);
        if (!g_wb_free.empty()) { WbArena* a = g_wb_free.back(); g_wb_free.pop_back(); return a; }
    }
    auto* a = new WbArena;
    if (device().create_buffer(std::max(bytes, kWbArenaBytes), VK_BUFFER_USAGE_TRANSFER_DST_BIT, gfx::MemoryUse::Readback, &a->buf, "nvn write-back") != VK_SUCCESS ||
        !a->buf.mapped) {
        if (a->buf.buffer) device().destroy_buffer(a->buf);
        delete a;
        return nullptr;
    }
    return a;
}

std::shared_ptr<WasArena> was_arena(uint64_t bytes) {
    WasArena* a = nullptr;
    if (bytes <= kWasBytes && !g_was_free.empty()) {
        a = g_was_free.back();
        g_was_free.pop_back();
        a->at = 0;
    } else {
        a = new WasArena;
        if (device().create_buffer(std::max(bytes, kWasBytes), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, gfx::MemoryUse::GpuOnly, &a->buf,
                                   "nvn before a write") != VK_SUCCESS) {
            delete a;
            return nullptr;
        }
    }
    return {a, [](WasArena* x) {
                if (x->buf.size == kWasBytes && g_was_free.size() < 16) { g_was_free.push_back(x); return; }
                device().destroy_buffer(x->buf);
                delete x;
            }};
}

// Memory the game has given back (it may, once it saw its fence) must not fault here. On Linux the kernel copies: no write fault, which the
// tracking would take for the game's. What it refuses (gone, or a heap page not committed yet) goes the way of nvn_guest_read.h.
bool wb_copy(void* dst, const void* src, size_t n) {
#ifndef _WIN32
    const iovec l{const_cast<void*>(src), n}, r{dst, n};
    static const pid_t pid = getpid();
    const ssize_t k = process_vm_writev(pid, &l, 1, &r, 1, 0);
    if (k == static_cast<ssize_t>(n)) return true;
#endif
    return guest_write(dst, src, n);
}
bool wb_read(void* dst, const void* src, size_t n) {
#ifndef _WIN32
    const iovec l{dst, n}, r{const_cast<void*>(src), n};
    static const pid_t pid = getpid();
    const ssize_t k = process_vm_readv(pid, &l, 1, &r, 1, 0);
    if (k == static_cast<ssize_t>(n)) return true;
#endif
    return guest_read(dst, src, n);
}

}  // namespace
bool pool_bytes_read(void* dst, const void* pool, size_t n) { return wb_read(dst, pool, n); }
bool pool_bytes_write(void* pool, const void* src, size_t n) { return wb_copy(pool, src, n); }
namespace {

// The runs [first, second) of page bytes in which `want` differs from `now`, on 4-byte bounds within [lo, hi).
void word_runs(const uint8_t* want, const uint8_t* now, uint64_t lo, uint64_t hi, std::vector<std::pair<uint32_t, uint32_t>>& runs) {
    runs.clear();
    for (uint64_t a = lo; a < hi;) {
        const uint64_t e = std::min(hi, (a & ~uint64_t{3}) + 4);
        if (std::memcmp(want + a, now + a, static_cast<size_t>(e - a)) != 0) {
            if (!runs.empty() && runs.back().second == a) runs.back().second = static_cast<uint32_t>(e);
            else runs.emplace_back(static_cast<uint32_t>(a), static_cast<uint32_t>(e));
        }
        a = e;
    }
}
void wb_put_runs(uint8_t* page, const uint8_t* want, const std::vector<std::pair<uint32_t, uint32_t>>& runs) {
#ifndef _WIN32
    static std::vector<iovec> l, r;
    l.clear();
    r.clear();
    size_t n = 0;
    for (const auto& [a, e] : runs) {        // at most 512 runs in a page, under the limit of 1024
        l.push_back({const_cast<uint8_t*>(want + a), e - a});
        r.push_back({page + a, e - a});
        n += e - a;
    }
    static const pid_t pid = getpid();
    if (process_vm_writev(pid, l.data(), l.size(), r.data(), r.size(), 0) == static_cast<ssize_t>(n)) return;
#endif
    for (const auto& [a, e] : runs) guest_write(page + a, want + a, e - a);
}

// A later submission has changed words that wait in g_wb_patch: its value is the newer one, and in the copy already.
void wb_patch_outdated(const WbCopy& c) {   // g_wb_mu
    const auto changed = [&](uint64_t a, uint64_t e) {
        if (a >= c.off + c.len || e <= c.off) return false;
        for (const WbBefore& b : c.before)
            if (b.lo <= a && e <= b.hi && a >= c.off && e <= c.off + c.len) return std::memcmp(b.p + (a - b.lo), c.src + (a - c.off), static_cast<size_t>(e - a)) != 0;
        return true;
    };
    std::vector<WbPatch> left;
    for (WbPatch& x : g_wb_patch) {
        const uint64_t end = x.off + x.bytes.size();
        if (x.m != c.m || x.serial >= c.serial || x.off >= c.off + c.len || end <= c.off) { left.push_back(std::move(x)); continue; }
        bool open = false;
        for (uint64_t a = x.off; a < end;) {
            const uint64_t e = std::min(end, (a & ~uint64_t{3}) + 4);
            if (changed(a, e)) open = false;
            else {
                if (!open) left.push_back({x.m, x.id, a, x.serial, {}});
                open = true;
                left.back().bytes.insert(left.back().bytes.end(), x.bytes.begin() + static_cast<std::ptrdiff_t>(a - x.off), x.bytes.begin() + static_cast<std::ptrdiff_t>(e - x.off));
            }
            a = e;
        }
    }
    g_wb_patch.swap(left);
}

void wb_apply_one(const WbCopy& c) {   // g_wb_mu
    Mirror& m = *c.m;
    if (!g_wb_patch.empty()) wb_patch_outdated(c);
    uint8_t* base = m.pg->base;
    static std::array<uint8_t, 4096> now, want;
    static std::vector<std::pair<uint32_t, uint32_t>> runs;
    for (uint64_t a = c.off; a < c.off + c.len;) {
        const uint64_t p = a / kPageBytes, e = std::min(c.off + c.len, (p + 1) * kPageBytes), p0 = p * kPageBytes;
        uint8_t* page = base + p0;
        const uint8_t* src = c.src + (a - c.off);
        if (!wb_read(now.data(), page, kPageBytes)) {       // partly given back: what is there gets it whole
            if (const auto it = m.self_wr.find(p); it != m.self_wr.end()) std::memcpy(it->second.data() + (a - p0), src, static_cast<size_t>(e - a));
            wb_copy(base + a, src, static_cast<size_t>(e - a));
            a = e;
            continue;
        }
        std::memcpy(want.data() + (a - p0), src, static_cast<size_t>(e - a));
        const auto out = m.left_out.find(p);
        const bool patch = out != m.left_out.end() && c.serial <= out->second;
        for (const WbBefore& b : c.before) {
            const uint64_t lo = std::max(a, b.lo), hi = std::min(e, b.hi);
            for (uint64_t w = lo; w < hi;) {
                const uint64_t we = std::min(hi, (w & ~uint64_t{3}) + 4);
                const size_t n = static_cast<size_t>(we - w);
                uint8_t* to = want.data() + (w - p0);
                if (std::memcmp(b.p + (w - b.lo), to, n) == 0 && std::memcmp(now.data() + (w - p0), to, n) != 0) {
                    // the GPU left it, and the pool has something else: the game's
                    std::memcpy(to, now.data() + (w - p0), n);
                    g_wb_kept.fetch_add(1, std::memory_order_relaxed);
                    if (patch) {
                        if (g_wb_patch.empty() || g_wb_patch.back().m != &m || g_wb_patch.back().serial != c.serial || g_wb_patch.back().off + g_wb_patch.back().bytes.size() != w)
                            g_wb_patch.push_back({&m, m.cap_id, w, c.serial, {}});
                        auto& bytes = g_wb_patch.back().bytes;
                        bytes.insert(bytes.end(), to, to + n);
                    }
                }
                w = we;
            }
        }
        // Most results are what the page holds already. Writing them would only mark it as written, for the next capture to look at.
        word_runs(want.data(), now.data(), a - p0, e - p0, runs);
        if (!runs.empty()) {
            auto it = m.self_wr.find(p);
#ifndef _WIN32
            // First the bytes (`now`), then whether the game wrote: a write in between shows in one of the two.
            if (it == m.self_wr.end() && mem::ww::all_armed(m.ww, p, 1) && !nxrt_ww_page_written(page)) it = m.self_wr.emplace(p, now).first;
#endif
            if (it != m.self_wr.end())
                for (const auto& [x, y] : runs) std::memcpy(it->second.data() + x, want.data() + x, y - x);
            wb_put_runs(page, want.data(), runs);
        }
        a = e;
    }
}

// The capture's bytes of pool range [lo, hi) go into the copies without `excl`, which submissions still running write: remember the pages.
void wb_note_left_out(Mirror& m, uint64_t lo, uint64_t hi, const std::vector<std::pair<uint64_t, uint64_t>>& excl) {
    if (!m.unshared || excl.empty() || !wb_merge_on()) return;
    const uint64_t last = current_serial() - 1;
    std::lock_guard<std::mutex> lk(g_wb_mu);
    for (const auto& x : excl) {
        const uint64_t a = std::max(lo, x.first), b = std::min(hi, x.second);
        if (a < b)
            for (uint64_t p = a / kPageBytes; p <= (b - 1) / kPageBytes; ++p) m.left_out[p] = last;
    }
}

// Render thread, before the commands that write pool range [lo, hi) through copy `src` (byte 0 is pool offset src_lo), whose pages are current in it.
void cap_take_before(Mirror* m, VkBuffer src, uint64_t src_lo, uint64_t src_hi, uint64_t lo, uint64_t hi) {
    if (!src || !g_cur_frame || !wb_merge_on()) return;
    hi = std::min(hi, src_hi);
    static std::vector<std::pair<uint64_t, uint64_t>> have, parts;
    have.clear();
    if (!m->unshared) {
        const uint64_t ser = current_serial();
        lo = (lo + 3) & ~uint64_t{3};            // the bytes of a word at the ends go back as they are
        hi &= ~uint64_t{3};
        for (size_t i = g_cap_was.size(); i-- > 0 && g_cap_was[i].serial == ser;)
            if (const CapWas& b = g_cap_was[i]; b.m == m && b.src == src && b.lo < hi && lo < b.hi) have.emplace_back(b.lo, b.hi);
        std::sort(have.begin(), have.end());
        if (lo >= hi) return;
        ranges_without(lo, hi, have, parts);
        if (parts.empty()) return;
        VkCommandBuffer pc = g_cur_frame->prologue();
        if (!pc) return;
        memory_barrier(pc);
        for (const auto& [a, e] : parts) {
            if (g_was_serial != ser) g_was_cur.reset();
            if (!g_was_cur || g_was_cur->at + (e - a) > g_was_cur->buf.size) g_was_cur = was_arena(e - a);
            g_was_serial = ser;
            if (!g_was_cur) break;               // no memory: this range is put back whole
            const VkBufferCopy c{a - src_lo, g_was_cur->at, e - a};
            vkCmdCopyBuffer(pc, src, g_was_cur->buf.buffer, 1, &c);
            g_cap_was.push_back({m, src, a, e, ser, g_was_cur->at, g_was_cur});
            g_was_cur->at += e - a;
        }
        memory_barrier(pc);
        return;
    }
    for (const CapBefore& b : g_cap_before)      // written before in this submission: the first look counts
        if (b.m == m && b.src == src && b.lo < hi && lo < b.hi) have.emplace_back(b.lo, b.hi);
    std::sort(have.begin(), have.end());
    ranges_without(lo, hi, have, parts);
    if (parts.empty()) return;
    VkCommandBuffer pc = g_cur_frame->prologue();
    if (!pc) return;
    memory_barrier(pc);                          // after what earlier parts and first uses wrote into the copy
    for (const auto& [a, e] : parts) {
        g_cap_before_at = ((g_cap_before_at + 15) & ~uint64_t{15}) + (a & 15);
        if (g_cap_before_mem.empty() || g_cap_before_at + (e - a) > g_cap_before_mem.back()->buf.size) {
            WbArena* n = wb_arena(e - a + 16);
            if (!n) return;                      // no memory: this range is put back whole
            g_cap_before_mem.push_back(n);
            g_cap_before_at = a & 15;
        }
        const WbArena* mem = g_cap_before_mem.back();
        const VkBufferCopy c{a - src_lo, g_cap_before_at, e - a};
        vkCmdCopyBuffer(pc, src, mem->buf.buffer, 1, &c);
        g_cap_before.push_back({m, src, a, e, static_cast<const uint8_t*>(mem->buf.mapped) + g_cap_before_at});
        g_cap_before_at += e - a;
    }
    memory_barrier(pc);
}

// Pages a capture found written that only wb_apply wrote: the copy has those bytes (it is where they came from). g_wb_mu.
void wb_drop_own(Mirror& m, std::vector<uint64_t>& pages) {
    if (m.self_wr.empty()) return;
    static std::array<uint8_t, kPageBytes> now;
    std::erase_if(pages, [&](uint64_t p) {
        const auto it = m.self_wr.find(p);
        if (it == m.self_wr.end() || !guest_read(now.data(), m.pg->base + p * kPageBytes, kPageBytes) || std::memcmp(it->second.data(), now.data(), kPageBytes) != 0)
            return false;
        g_wb_self.fetch_add(1, std::memory_order_relaxed);
        return true;
    });
    m.self_wr.clear();
}

// Blended shapes (mirror_note_shape) and how often the CPU wrote to their pages afterwards, with the first few in the log.
struct ShapeRange { const Mirror* m; uint64_t lo, hi, ser; };
std::vector<ShapeRange> g_shapes;
int64_t g_shape_notes = 0, g_shape_hits = 0;   // per log period
void shape_check(const Mirror& m, uint64_t lo, uint64_t hi) {
    for (const ShapeRange& s : g_shapes) {
        if (s.m != &m || s.lo >= hi || lo >= s.hi) continue;
        ++g_shape_hits;
        static int told = 0;
        if (told < 40 && s.ser != current_serial()) {
            ++told;
            NXLOG_I(kTag, "shape_vs: the CPU wrote to a page of the blended mesh at pool offset 0x%llx/%llu, %llu submissions after its last blend",
                    (unsigned long long)s.lo, (unsigned long long)(s.hi - s.lo), (unsigned long long)(current_serial() - s.ser));
        }
    }
}

void cap_log() {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(10)) return;
    last = now;
    NXLOG_I(kTag, "mirror_capture, last 10 s: binds %lld (writes %lld); first-use copies %lld KiB; CPU writes captured %lld KiB, in-flight GPU bytes left out %lld KiB; "
            "written back %lld KiB in %lld ranges (vb-subpage %lld KiB, %lld KiB only where the GPU changed it; %lld KiB looked through for the game's words); GPU writes to the pool itself %lld; LIVE reads (escapes): no pool %lld, >64 MiB %lld, no mirror %lld, no chunk %lld, untracked %lld, no frame %lld, no upload %lld",
            (long long)g_cap_binds, (long long)g_cap_wbinds, (long long)(g_cap_first >> 10), (long long)(g_cap_poll >> 10), (long long)(g_cap_excl >> 10),
            (long long)(g_cap_wbb >> 10), (long long)g_cap_wbn, (long long)(g_cap_vb_subpage_wb >> 10), (long long)(g_cap_merged >> 10), (long long)(g_cap_patches >> 10), (long long)g_cap_pool_writes, (long long)g_cap_esc[0], (long long)g_cap_esc[1], (long long)g_cap_esc[2], (long long)g_cap_esc[3],
            (long long)g_cap_esc[4], (long long)g_cap_esc[5], (long long)g_cap_esc[6]);
    if (g_shape_notes || g_shape_hits)
        NXLOG_I(kTag, "mirror_capture shapes ([nvn] shape_vs): %lld blends written back, %zu meshes; the CPU wrote to their pages %lld times", (long long)g_shape_notes,
                g_shapes.size(), (long long)g_shape_hits);
    g_shape_notes = g_shape_hits = 0;
    uint64_t forgot = 0, pollfail = 0;
    mem::ww::capture_stats(&forgot, &pollfail);
    NXLOG_I(kTag, "mirror_capture diag: first-use pages copied again %lld KiB (new %lld KiB); tracked pages dropped by Map/UnmapPhysicalMemory %llu KiB; "
            "write-watch queries failed %llu", (long long)(g_cap_again >> 10), (long long)((g_cap_first - g_cap_again) >> 10),
            (unsigned long long)(forgot * 4), (unsigned long long)pollfail);
    std::vector<Mirror*> top(g_mirrors.begin(), g_mirrors.end());
    std::sort(top.begin(), top.end(), [](const Mirror* a, const Mirror* b) { return a->st_copied > b->st_copied; });
    for (size_t i = 0; i < top.size() && i < 4 && top[i]->st_copied; ++i)
        NXLOG_I(kTag, "  pool %p (%llu KiB, flags 0x%x): copied again %lld KiB, new %lld KiB", static_cast<void*>(top[i]->pg->base),
                (unsigned long long)(top[i]->pool_bytes >> 10), top[i]->pool_flags, (long long)(top[i]->st_copied * 4), (long long)(top[i]->st_written * 4));
    for (Mirror* m : g_mirrors) m->st_copied = m->st_written = 0;
    const int64_t tn = g_cap_take_n.exchange(0), tns = g_cap_take_ns.exchange(0),
                  tpns = g_cap_take_poll_ns.exchange(0), tcns = g_cap_take_copy_ns.exchange(0),
                  tb = g_cap_take_bytes.exchange(0);
    NXLOG_I(kTag, "mirror_capture time, last 10 s: at submit (game thread) %lld captures, %.1f ms (%.3f ms each: poll %.3f + copy %.3f), %lld KiB; at replay start %.1f ms; first uses %.1f ms",
            (long long)tn, tns / 1e6, tn ? tns / 1e6 / tn : 0.0, tn ? tpns / 1e6 / tn : 0.0, tn ? tcns / 1e6 / tn : 0.0,
            (long long)(tb >> 10), g_cap_apply_ns / 1e6, g_cap_ensure_ns / 1e6);
#ifndef _WIN32
    uint64_t hn = 0, hns = 0;
    nxrt_ww_held_stats(&hn, &hns);
    NXLOG_I(kTag, "pool_unshared, last 10 s: %llu ranges (%lld KiB) copied back by the CPU in %.1f ms; %lld pages only that had written; the captures met CPU writes "
            "in imported memory %llu times (%.1f ms, waiting for the GPU); %lld words of the game's kept, %lld bytes of them patched into the copies", (unsigned long long)g_wb_n.exchange(0), (long long)(g_wb_bytes.exchange(0) >> 10),
            g_wb_ns.exchange(0) / 1e6, (long long)g_wb_self.exchange(0), (unsigned long long)hn, hns / 1e6,
            (long long)g_wb_kept.exchange(0), (long long)g_wb_patched.exchange(0));
#endif
    g_cap_apply_ns = g_cap_ensure_ns = 0;
    g_cap_again = 0;
    g_cap_pool_writes = 0;
    g_cap_merged = g_cap_patches = 0;
    g_cap_binds = g_cap_wbinds = g_cap_first = g_cap_poll = g_cap_excl = g_cap_wbb = g_cap_wbn = g_cap_vb_subpage_wb = 0;
    for (int64_t& e : g_cap_esc) e = 0;
}

// Render thread: pages [first, last] of m current in the copy. Pages not tracked yet are armed first (a CPU write from then on is seen by
// the next poll), then read now and copied in the part's prologue, which runs before every command of the part.
bool cap_ensure_slow(Mirror& m, uint64_t first, uint64_t last);
void cap_patch(VkCommandBuffer cb);

// The pool ranges of m in [lo, hi) that submissions after `done` write in the copies, sorted.
void cap_excl_for(const Mirror* m, uint64_t done, uint64_t lo, uint64_t hi, std::vector<std::pair<uint64_t, uint64_t>>& excl) {
    excl.clear();
    for (const CapWrite& w : g_cap_wr)
        if (w.m == m && w.serial > done && w.lo < hi && lo < w.hi) excl.emplace_back(w.lo, w.hi);
    std::sort(excl.begin(), excl.end());
}

// What cap_put and cap_ensure_slow left out of g_cap_left's bytes, because a submission that is still running writes there: a word that submission
// did not change is the game's to write, and its new value goes into the copies after all. Records into cb, in front of the submission.
void cap_patch(VkCommandBuffer cb) {
    if (g_cap_left.empty()) return;
    static std::vector<CapLeft> left;
    left.swap(g_cap_left);
    g_cap_left.clear();
    if (!wb_merge_on() || !g_cur_frame) return;
    struct Job { const CapLeft* l; const CapWas* w; VkBuffer dst; uint64_t d_at, d_size, a, e; const CapWas* later; };      // byte a goes to d_at of dst
    static std::vector<Job> jobs[2];             // the copy the submission wrote comes last: it brings `before` up to date too
    static std::vector<std::pair<uint64_t, uint64_t>> done, parts;
    for (auto& j : jobs) j.clear();
    const uint64_t cur = current_serial();
    for (const CapLeft& l : left) {
        done.clear();
        for (size_t i = g_cap_was.size(); i-- > 0 && g_cap_was[i].serial == cur;)     // written by this submission too: its "before" is taken already
            if (g_cap_was[i].m == l.m) done.emplace_back(g_cap_was[i].lo, g_cap_was[i].hi);
        std::sort(done.begin(), done.end());
        for (const CapWas& w : g_cap_was) {      // the first submission that writes a word has its value from before all of them
            if (w.m != l.m || w.serial <= l.done || w.serial >= cur || w.lo >= l.hi || l.lo >= w.hi) continue;
            const uint64_t lo = std::max(w.lo, l.lo), hi = std::min(w.hi, l.hi);
            ranges_without(lo, hi, done, parts);
            for (const auto& [a, e] : parts)
                for_each_copy(*l.m, a, e, [&, a = a, e = e](VkBuffer dst, uint64_t d_lo, uint64_t d_hi) {
                    const uint64_t x = std::max(a, d_lo);
                    jobs[dst == w.src].push_back({&l, &w, dst, x - d_lo, d_hi - d_lo, x, std::min(e, d_hi), nullptr});
                });
            // What later submissions that still run remember of the word moves along, unless one before them changed it. Else, once this submission
            // is done, the game's next value is held against an old one and taken for a word the GPU wrote.
            for (const CapWas& n : g_cap_was) {
                if (n.m != l.m || n.serial <= w.serial || n.serial >= cur) continue;
                for (const auto& [a, e] : parts) {
                    const uint64_t x = std::max(a, n.lo), y = std::min(e, n.hi);
                    if (x < y) jobs[0].push_back({&l, &w, n.mem->buf.buffer, n.off + (x - n.lo), n.mem->buf.size, x, y, &n});
                }
            }
            done.emplace_back(lo, hi);
            std::sort(done.begin(), done.end());
        }
    }
    for (int k = 0; k < 2; ++k) {
        if (jobs[k].empty()) continue;
        memory_barrier(cb);
        for (const Job& j : jobs[k]) {
            if (j.a >= j.e) continue;
            const bool ok = merge_words(*g_cur_frame, cb, k ? Merge::UntouchedBoth : Merge::Untouched, {j.l->buf, j.l->buf_size, j.l->src + (j.a - j.l->lo)},
                                        {j.w->mem->buf.buffer, j.w->mem->buf.size, j.w->off + (j.a - j.w->lo)}, {j.dst, j.d_size, j.d_at}, j.e - j.a);
            if (ok && k) g_cap_patches += static_cast<int64_t>(j.e - j.a);
            defer_destroy([keep = j.w->mem, also = j.later ? j.later->mem : nullptr] { (void)keep; (void)also; });
        }
        memory_barrier(cb);
    }
}

bool cap_ensure(Mirror& m, uint64_t first, uint64_t last) {
    if (last - first >= kLongPageRange) {
        const uint64_t losses = mem::ww::valid_losses(m.ww);   // before the pages
        if (m.known.all(losses, first, last, [&](uint64_t p, uint64_t n) { return range_valid(m, p, n); },
                        [&](uint64_t a, uint64_t b) { bit_set_range(m.touched, a, b); })) return true;
    } else if (range_valid(m, first, last - first + 1)) {
        bit_set_range(m.touched, first, last);
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = cap_ensure_slow(m, first, last);
    g_cap_ensure_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    return ok;
}
bool cap_ensure_slow(Mirror& m, uint64_t first, uint64_t last) {
    if (!g_cur_frame) { g_cap_esc[kEscNoFrame]++; return false; }
    m.known.forget();
    bool any_copied = false;
    // GPU writes whose submission may still run: the pool does not have their bytes yet, the copies do
    static std::vector<std::pair<uint64_t, uint64_t>> excl, parts;
    excl.clear();
    const uint64_t done = poll_completed();
    if (!g_cap_wr.empty()) cap_excl_for(&m, done, first * kPageBytes, (last + 1) * kPageBytes, excl);
    for (uint64_t p = first; p <= last;) {
        if (page_valid(m, p)) { ++p; continue; }
        uint64_t q = p + 1;
        while (q <= last && !page_valid(m, q)) ++q;
        if (mem::ww::page_banned(m.ww, p) || !arm_timed(m.ww, p, q - p)) { g_cap_esc[kEscUntracked]++; return false; }
        const uint64_t len = (q - p) * kPageBytes;
        UploadAlloc u = g_cur_frame->upload(len, 256);
        VkCommandBuffer pc = u ? g_cur_frame->prologue() : VK_NULL_HANDLE;
        if (!pc) { mem::ww::invalidate(m.ww, p, q - p); g_cap_esc[kEscUpload]++; return false; }
        if (m.unshared) {   // tracked from here on: what wb_apply left there before is no measure any more
            std::lock_guard<std::mutex> lk(g_wb_mu);
            if (!m.self_wr.empty())
                for (uint64_t i = p; i < q; ++i) m.self_wr.erase(i);
        }
        guest_read(u.ptr, m.pg->base + p * kPageBytes, static_cast<size_t>(len));
        if (pc != g_cap_pc) { memory_barrier(pc); g_cap_pc = pc; }   // earlier work on the copy (previous parts) first
        const uint64_t copy_lo = p * kPageBytes, copy_hi = q * kPageBytes;
        if (const uint64_t left = ranges_without(copy_lo, copy_hi, excl, parts)) {
            g_cap_excl += static_cast<int64_t>(left);
            wb_note_left_out(m, copy_lo, copy_hi, excl);
            if (!m.unshared) g_cap_left.push_back({&m, u.buffer, 0, u.offset, copy_lo, copy_hi, done});
        }
        for_each_copy(m, copy_lo, copy_hi, [&](VkBuffer dst, uint64_t c_lo, uint64_t c_hi) {
            for (const auto& part : parts) {
                const uint64_t sub_lo = std::max(part.first, c_lo), sub_hi = std::min(part.second, c_hi);
                if (sub_lo >= sub_hi) continue;
                const VkBufferCopy c{u.offset + (sub_lo - copy_lo), sub_lo - c_lo, sub_hi - sub_lo};
                vkCmdCopyBuffer(pc, u.buffer, dst, 1, &c);
            }
        });
        any_copied = true;
        g_cap_first += static_cast<int64_t>(len);
        const uint32_t now_p = presents_now();
        const uint32_t stamp = now_p ? now_p : 1;
        for (uint64_t i = p; i < q; ++i) {   // diag: [nvn] mirror_capture reuses `used` as "was in the copy once", st_* as page counts
            m.copied_at[static_cast<size_t>(i)] = stamp;
            bit_put(m.touched, i, false);
            if (bit_get(m.used, i)) { g_cap_again += static_cast<int64_t>(kPageBytes); ++m.st_copied; }
            else { bit_put(m.used, i, true); ++m.st_written; }
        }
        p = q;
    }
    if (any_copied && g_cap_pc) cap_patch(g_cap_pc);
    if (any_copied && g_cap_pc) memory_barrier(g_cap_pc);         // one barrier covering all copied runs before the part's commands
    return true;
}

bool cap_note_write(Mirror* m, uint64_t lo, uint64_t hi) {
    const uint64_t ser = current_serial();
    VkBuffer src = VK_NULL_HANDLE;   // the copy the range is bound from: a span that holds it, or the chunk its first byte starts in
    uint64_t src_lo = 0, src_hi = 0;
    if (const CapSpan* s = mirror_span_of(*m, lo, hi)) {
        src = s->buf.buffer, src_lo = s->lo, src_hi = s->hi;
    } else if (const size_t ci = static_cast<size_t>(lo / granule_bytes()); ci < m->chunks.size()) {
        src = m->chunks[ci].buffer;
        mirror_chunk_bounds(*m, ci, &src_lo, &src_hi);
    }
    for (size_t i = g_cap_wb.size(), k = 0; i-- > 0 && k < 32; ++k)   // draws bind the same ranges again and again
        if (g_cap_wb[i].m == m && g_cap_wb[i].src == src && g_cap_wb[i].lo <= lo && g_cap_wb[i].hi >= hi) return false;
    cap_take_before(m, src, src_lo, src_hi, lo, hi);
    g_cap_wb.push_back({m, lo, hi, ser, src, src_lo, src_hi});
    g_cap_wr.push_back({m, lo, hi, ser});
    return true;
}

// A graphics stage's storage write that stays in the copies ([nvn] mirror_gfx_storage_writeback = 0) goes to the one copy it is bound from.
// Chunks overlap: a vertex buffer that starts past the next chunk's first byte is bound from that one, and never saw it. The other copies get
// it at the end of the submission. Large blocks do not (their readers are bound from the same span).
constexpr uint64_t kMaxNoWbSpread = 1ull << 20;
std::vector<CapWrite> g_cap_nowb;
void cap_note_no_wb(Mirror* m, uint64_t lo, uint64_t hi, VkBuffer src, uint64_t src_lo, uint64_t src_hi) {
    if (lo >= hi || hi - lo > kMaxNoWbSpread) return;
    for (size_t i = g_cap_nowb.size(), k = 0; i-- > 0 && k < 32; ++k)
        if (g_cap_nowb[i].m == m && g_cap_nowb[i].src == src && g_cap_nowb[i].lo <= lo && g_cap_nowb[i].hi >= hi) return;
    bool other = false;
    for_each_copy(*m, lo, hi, [&](VkBuffer b, uint64_t, uint64_t) { other |= b != src; });
    if (other) g_cap_nowb.push_back({m, lo, hi, current_serial(), src, src_lo, src_hi});
}

// [nvn] mirror_gfx_subpage (default on): when [nvn] mirror_gfx_storage_writeback = 0 (XC2 NS2 default), graphics-stage
// SSBO writes stay in the device-local mirror without host write-back to avoid 47 MB/s write-back and CPU+GPU races on
// ~300 KiB particle buffers (4b4ac1c47435416a). However, pure-GPU facial morph vertex buffers (e.g. Mythra's 59,904 B VB)
// share their unaligned < 4 KiB head/tail pages with neighbouring per-frame CPU UBOs: CPU writes to those UBOs dirty the
// whole 4 KiB page and capture overwrites the morph vertices with stale rest-pose host memory.
// Rather than skipping capture via memcmp (which breaks CPU same-value resets such as movie draw-once gate 1c5c6103b8077dba
// resetting 16 B from 100000.0f back to 0.0f), track live per-vertex VB ranges (kReadVertex, divisor == 0) on the render thread
// and emit normal write-back + in-flight exclusion (cap_note_write) ONLY for the unaligned < 4 KiB head/tail boundary sub-pages
// of graphics-written SSBOs that overlap a live per-vertex VB and have no actively CPU-written interior full pages.
// Excluding instanced streams (kReadVertexInst, divisor > 0) and active CPU-written interior pages keeps CPU+GPU particle
// buffers (4b4ac1c47435416a, bound as instanced billboard VBs in Fonsett sky clouds) out of write-back.
struct PendingGfxSub { Mirror* m; uint64_t cap_id, lo, hi; };
uint64_t g_sub_gfx_ser = 0;
std::vector<PendingGfxSub> g_sub_gfx_partials;   // render thread: current submission's partial SSBO boundaries not yet matched to a VB
constexpr uint64_t kVbBucketShift = 20;          // 1 MiB buckets
constexpr uint64_t kVbMaxBytes = 16ull << 20;    // ignore whole-pool / huge VB binds
constexpr uint64_t kVbStaleSerials = 512;        // ~8 s at 60 fps
constexpr uint32_t kSubpageInteriorCpuWindow = 8; // presents: skip write-back if any interior full page was CPU-written recently

bool gfx_subpage_enabled() {
    static const bool on = nxrt::config_get_bool("nvn", "mirror_gfx_subpage", true);
    return on;
}

void cap_note_vb(Mirror* m, uint64_t lo, uint64_t hi) {
    if (lo >= hi || (hi - lo) > kVbMaxBytes) return;
    struct SeenSlot { uint64_t ser = 0, cap_id = 0, lo = 0, hi = 0; };
    constexpr size_t kSeenSlots = 4096;
    static SeenSlot seen_tbl[kSeenSlots];
    const uint64_t ser = current_serial();
    uint64_t h = m->cap_id * 0x9e3779b97f4a7c15ull ^ (lo * 0xbf58476d1ce4e5b9ull) ^ (hi * 0x94d049bb133111ebull);
    h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ull; h ^= h >> 27;
    const size_t idx = static_cast<size_t>(h) & (kSeenSlots - 1);
    for (size_t probe = 0; probe < 8; ++probe) {
        SeenSlot& s = seen_tbl[(idx + probe) & (kSeenSlots - 1)];
        if (s.ser == ser) {
            if (s.cap_id == m->cap_id && s.lo == lo && s.hi == hi) return;
        } else {
            s = {ser, m->cap_id, lo, hi};
            break;
        }
    }

    const uint64_t b_first = lo >> kVbBucketShift, b_last = (hi - 1) >> kVbBucketShift;
    const uint64_t cutoff = ser > kVbStaleSerials ? ser - kVbStaleSerials : 0;
    for (uint64_t b = b_first; b <= b_last; ++b) {
        auto& vec = m->vb_by_mb[b];
        if (cutoff && vec.size() > 8) {
            vec.erase(std::remove_if(vec.begin(), vec.end(),
                [cutoff](const VbRange& r) { return r.last_seen < cutoff; }), vec.end());
        }
        bool covered = false;
        for (VbRange& r : vec) {
            if (r.lo <= lo && r.hi >= hi) { r.last_seen = ser; covered = true; break; }
            if (r.lo == lo && r.hi < hi) { r.hi = hi; r.last_seen = ser; covered = true; break; }
        }
        if (!covered) vec.push_back({lo, hi, ser});
    }

    // Frame-1 ordering: if a morph SSBO already ran earlier in this submission before this VB draw, schedule its
    // boundary sub-page write-back now so even the first frame is written back cleanly.
    if (g_sub_gfx_ser == ser && !g_sub_gfx_partials.empty()) {
        for (size_t i = 0; i < g_sub_gfx_partials.size();) {
            const PendingGfxSub& p = g_sub_gfx_partials[i];
            if (p.m == m && p.cap_id == m->cap_id && lo < p.hi && p.lo < hi) {
                if (cap_note_write(m, p.lo, p.hi))
                    g_cap_vb_subpage_wb += static_cast<int64_t>(p.hi - p.lo);
                g_sub_gfx_partials.erase(g_sub_gfx_partials.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }
}

bool vb_overlaps(Mirror& m, uint64_t sub_lo, uint64_t sub_hi, uint64_t ser) {
    auto it = m.vb_by_mb.find(sub_lo >> kVbBucketShift);
    if (it == m.vb_by_mb.end()) return false;
    auto& vec = it->second;
    const uint64_t cutoff = ser > kVbStaleSerials ? ser - kVbStaleSerials : 0;
    bool hit = false;
    for (size_t i = 0; i < vec.size();) {
        if (cutoff && vec[i].last_seen < cutoff) {
            vec.erase(vec.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        if (vec[i].lo < sub_hi && sub_lo < vec[i].hi) hit = true;
        ++i;
    }
    if (vec.empty()) m.vb_by_mb.erase(it);
    return hit;
}

// True when a page of [first, end) was written by the CPU in the last kSubpageInteriorCpuWindow presents (cpu_stamp: now). A run of 64
// pages whose highest stamp is already outside the window has no page inside it and is skipped whole.
bool cpu_wrote_lately(Mirror& m, uint64_t first, uint64_t end, uint32_t cpu_stamp) {
    const auto quiet_run = [&](uint64_t p) {
        const uint32_t b = m.cpu_wr_blk[static_cast<size_t>(p >> 6)];
        return b == 0 || (cpu_stamp >= b && cpu_stamp - b > kSubpageInteriorCpuWindow);
    };
    const auto recent = [&](uint64_t p) {
        const uint32_t w = m.cpu_wr_at[static_cast<size_t>(p)];
        return w != 0 && cpu_stamp >= w && cpu_stamp - w <= kSubpageInteriorCpuWindow;
    };
    if (end - first < kLongPageRange) {
        for (uint64_t p = first; p < end;) {
            if ((p & 63) == 0 && p + 64 <= end && quiet_run(p)) { p += 64; continue; }
            if (recent(p)) return true;
            ++p;
        }
        return false;
    }
    return m.late_writes.any(m.cpu_wr_gen, cpu_stamp, first, end, quiet_run, recent);
}

void cap_note_gfx_vb_subpage(Mirror* m, uint64_t lo, uint64_t hi) {
    if (lo >= hi) return;
    const uint64_t p_first = lo / kPageBytes, p_last = (hi - 1) / kPageBytes;
    const bool head_partial = (lo % kPageBytes != 0) || (p_first == p_last && (hi - lo) < kPageBytes);
    const bool tail_partial = (p_last > p_first) && (hi % kPageBytes != 0);
    if (!head_partial && !tail_partial) return;

    const uint64_t ser = current_serial();
    static SeenRanges seen;
    if (!seen.first(ser, m->cap_id, lo, hi)) return;

    // Skip CPU+GPU hybrid buffers whose interior full pages are actively written by the CPU (e.g. particle spawn rings).
    // Check 64-page block maxima first so wide clean spans skip up to 64 pages per iteration (REP-02).
    if (p_last >= p_first + 2) {
        const uint32_t now = presents_now();
        if (cpu_wrote_lately(*m, p_first + 1, p_last, now ? now : 1)) return;
    }

    if (g_sub_gfx_ser != ser) { g_sub_gfx_ser = ser; g_sub_gfx_partials.clear(); }

    auto handle_sub = [&](uint64_t sub_lo, uint64_t sub_hi) {
        if (sub_lo >= sub_hi || (sub_hi - sub_lo) >= kPageBytes) return;
        if (vb_overlaps(*m, sub_lo, sub_hi, ser)) {
            if (cap_note_write(m, sub_lo, sub_hi))
                g_cap_vb_subpage_wb += static_cast<int64_t>(sub_hi - sub_lo);
        } else if (g_sub_gfx_partials.size() < 256) {
            g_sub_gfx_partials.push_back({m, m->cap_id, sub_lo, sub_hi});
        }
    };
    if (p_first == p_last) {
        handle_sub(lo, hi);
    } else {
        if (lo % kPageBytes != 0) handle_sub(lo, (p_first + 1) * kPageBytes);
        if (hi % kPageBytes != 0) handle_sub(p_last * kPageBytes, hi);
    }
}
}  // namespace

BufRef mirror_capture_bind(uint64_t gpu_address, uint64_t size, bool write, bool gfx_no_wb, bool is_vertex) {
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    const uint64_t req_size = size;
    BufRef out = resolve_in_pool(gpu_address, size, &mp, &pg, &poff, /*need_import=*/false);
    if (!out.ok || !pg) { g_cap_esc[kEscNoPool]++; return resolve_in_pool(gpu_address, req_size, nullptr, nullptr, nullptr, true); }
    Mirror* m = mirror_for(pg, mp);
    // A block no chunk can hold gets a span, and everything inside a span is bound from it. A dispatch that writes such a block stays in the
    // pool: writing it back whole after every submission would cost more than it saves.
    const uint64_t want = bind_plan_size(size, out.avail);
    const CapSpan* span = m && want && (poff + want - 1) / kPageBytes < m->npages ? mirror_span_of(*m, poff, poff + want) : nullptr;
    // A pool without a copy reports no pages, so plan_bind() lands on NoMirror in the same place the
    // hand-written chain did: after the page cap, before the chunk lookup.
    VkBuffer cb = VK_NULL_HANDLE;
    BindPlan plan;
    if (span) {
        plan.size = want;
        plan.first_page = poff / kPageBytes;
        plan.last_page = (poff + want - 1) / kPageBytes;
        if (write && want > kMaxBindPages * kPageBytes) { plan.escape = BindEscape::TooBig; span = nullptr; }
    } else {
        plan = plan_bind(poff, size, out.avail, m ? m->pool_bytes : 0, m ? m->npages : 0, kPageBytes,
                         granule_bytes(), mirror_capture_overlap(), kMaxBindPages,
                         [&](uint64_t first) { cb = mirror_chunk(*m, first); return cb != VK_NULL_HANDLE; });
        if (plan.escape == BindEscape::TooBig && !write && m && plan.last_page < m->npages) span = mirror_make_span(*m, poff, poff + plan.size);
    }
    if (span) {
        cb = span->buf.buffer;
        plan.offset = poff - span->lo;
        plan.avail = span->hi - poff;
        plan.escape = BindEscape::None;
    }
    if (!plan.ok()) {
        switch (plan.escape) {
            case BindEscape::NoPool: g_cap_esc[kEscNoPool]++; break;
            case BindEscape::NoMirror: g_cap_esc[kEscNoMirror]++; break;
            case BindEscape::NoChunk: g_cap_esc[kEscNoChunk]++; break;
            case BindEscape::TooBig: {
                g_cap_esc[kEscBig]++;
                // Log the first few so a steady escape can be traced to its caller.
                static uint32_t s_big_logged = 0;
                if (s_big_logged < 12) {
                    ++s_big_logged;
                    NXLOG_I(kTag, "mirror_capture: LIVE read past the bind cap: addr 0x%llx requested %llu -> %llu bytes (pool offset 0x%llx of %llu, %s%s)",
                            static_cast<unsigned long long>(gpu_address), static_cast<unsigned long long>(req_size),
                            static_cast<unsigned long long>(plan.size), static_cast<unsigned long long>(poff),
                            static_cast<unsigned long long>(m ? m->pool_bytes : 0), write || gfx_no_wb ? "write" : "read", is_vertex ? ", vertex" : "");
                }
                break;
            }
            case BindEscape::None: break;
        }
        return resolve_in_pool(gpu_address, req_size, nullptr, nullptr, nullptr, true);
    }
    if (!cap_ensure(*m, plan.first_page, plan.last_page)) return resolve_in_pool(gpu_address, req_size, nullptr, nullptr, nullptr, true);
    ++g_cap_binds;
    const uint64_t end_off = std::min<uint64_t>(poff + plan.size, m->npages * kPageBytes);
    if (gfx_no_wb && !write)
        for (uint64_t mb = poff >> 20; mb <= (end_off - 1) >> 20; ++mb) m->only_mb[static_cast<size_t>(mb)] = 1;
    if (gfx_no_wb && !write) cap_note_no_wb(m, poff, end_off, cb, poff - plan.offset, poff + plan.avail);
    if (write) { ++g_cap_wbinds; cap_note_write(m, poff, end_off); }
    else if (gfx_no_wb && gfx_subpage_enabled()) { cap_note_gfx_vb_subpage(m, poff, end_off); }
    else if (is_vertex && gfx_subpage_enabled()) { cap_note_vb(m, poff, end_off); }
    out.buffer = cb;
    out.offset = plan.offset;
    out.avail = plan.avail;
    out.snapped = true;
    return out;
}

// do_write_memory (UpdateUniformBuffer, counters, events) wrote these bytes into the pool: the same into the copy, in queue order.
void mirror_capture_update(VkCommandBuffer cb, uint64_t gpu_address, const void* data, uint32_t size) {
    if (!mirror_capture_on() || !size) return;
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    const BufRef out = resolve_in_pool(gpu_address, size, &mp, &pg, &poff, /*need_import=*/false);
    if (!out.ok || !pg || !pg->mirror) return;
    Mirror& m = *pg->mirror;
    const uint64_t first = poff / kPageBytes, last = (poff + size - 1) / kPageBytes;
    if (last >= m.npages || !range_valid(m, first, last - first + 1)) return;   // not in the copy: its first use reads the pool
    const uint64_t end_off = poff + size;
    for_each_copy(m, poff, end_off, [&](VkBuffer dst, uint64_t c_lo, uint64_t c_hi) {
        const uint64_t lo = std::max(poff, c_lo), hi = std::min(end_off, c_hi);      // a part of the copy may hold only one end of the range
        if (lo < hi) vkCmdUpdateBuffer(cb, dst, lo - c_lo, hi - lo, static_cast<const uint8_t*>(data) + (lo - poff));
    });
}

void mirror_note_shape(uint64_t gpu_address, uint64_t size) {
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    const BufRef out = resolve_in_pool(gpu_address, size, &mp, &pg, &poff, /*need_import=*/false);
    if (!out.ok || !pg || !pg->mirror) return;
    ++g_shape_notes;
    for (ShapeRange& s : g_shapes)
        if (s.m == pg->mirror && s.lo == poff && s.hi == poff + size) { s.ser = current_serial(); return; }
    if (g_shapes.size() >= 256) g_shapes.erase(g_shapes.begin());
    g_shapes.push_back({pg->mirror, poff, poff + size, current_serial()});
}

uint64_t mirror_capture_no_chunk_escapes() { return static_cast<uint64_t>(g_cap_esc[kEscNoChunk]); }

// ---- the capture itself ------------------------------------------------------------------------------------------------------------
// [nvn] mirror_capture_at = submit (default) | replay. submit: the game's submit call (its own thread, in queue order, before it can
// write the next frame) polls the write tracking and copies the written pages into host-visible arenas the submission owns; the replay
// copies them into the mirrors when it starts that submission. replay: both at the start of the submission on the render thread (only
// correct while the game waits for the replay, [nvn] present_ahead = 0).
namespace {
bool cap_at_submit() {
    static const bool on = config_get_str("nvn", "mirror_capture_at", "submit") != "replay";
    return on;
}
constexpr uint64_t kArenaBytes = 8ull << 20;
struct CapArena { gfx::Buffer buf; uint64_t used = 0; };
std::mutex g_arena_mu;
std::vector<CapArena*> g_arena_free;     // g_arena_mu: kArenaBytes arenas no submission uses any more
CapArena* arena_get(uint64_t need) {
    if (need <= kArenaBytes) {
        std::lock_guard<std::mutex> lk(g_arena_mu);
        if (!g_arena_free.empty()) { CapArena* a = g_arena_free.back(); g_arena_free.pop_back(); a->used = 0; return a; }
    }
    auto* a = new CapArena;
    const uint64_t size = std::max(need, kArenaBytes);
    if (device().create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, gfx::MemoryUse::Upload, &a->buf, "nvn mirror capture") != VK_SUCCESS || !a->buf.mapped) {
        delete a;
        return nullptr;
    }
    return a;
}
void arena_put(CapArena* a) {
    if (a->buf.size == kArenaBytes && !device().device_lost()) {
        std::lock_guard<std::mutex> lk(g_arena_mu);
        if (g_arena_free.size() < 64) { g_arena_free.push_back(a); return; }
    }
    device().destroy_buffer(a->buf);
    delete a;
}
}  // namespace
void mirror_capture_drop_arenas() {
    std::lock_guard<std::mutex> lk(g_arena_mu);
    for (CapArena* a : g_arena_free) {
        device().destroy_buffer(a->buf);
        delete a;
    }
    g_arena_free.clear();
}
namespace {
struct CapRun { Mirror* m; uint64_t id, lo, hi; CapArena* a; uint64_t src; };
struct MirrorCapture {
    uint64_t done = 0;                   // completed_serial() before the copies: GPU writes of later submissions are not in the bytes
    std::vector<CapArena*> arenas;
    std::vector<CapRun> runs;
    struct Lost { Mirror* m; uint64_t id, page; };      // by pointer and id: the mirror can be gone by the time the capture is replayed
    std::vector<Lost> lost;   // pages that did not fit: no longer current in the copy
    int64_t ns = 0;
    ~MirrorCapture() {
        for (CapArena* a : arenas) arena_put(a);
    }
};
std::shared_ptr<MirrorCapture> g_cap_next;   // render thread: the capture of the submission about to start (mirror_capture_set)
}  // namespace

std::shared_ptr<void> mirror_capture_take() {
    if (!mirror_capture_on() || !cap_at_submit() || device().device_lost()) return nullptr;
    NXFT_MIN("mirror.take", 500000);
    const auto t0 = std::chrono::steady_clock::now();
    auto cap = std::make_shared<MirrorCapture>();
    cap->done = pools_unshared() ? poll_completed() : completed_serial();   // what is complete has been copied back: before g_wb_mu
    static thread_local std::vector<uint64_t> pages;
    std::lock_guard<std::mutex> lk(g_cap_mu);
    std::unique_lock<std::mutex> wb_lk(g_wb_mu, std::defer_lock);
    if (pools_unshared()) wb_lk.lock();
    CapArena* a = nullptr;
    int64_t poll_ns = 0, copy_ns = 0, slow_ns = 0;
    uint64_t n_pages = 0, slow_bytes = 0, slow_pages = 0;
    const auto t_locked = std::chrono::steady_clock::now();
    for (Mirror* mp : g_mirrors) {
        Mirror& m = *mp;
        if (!m.ww || !mem::ww::region_is_vamm(m.ww) || !mirror_has_any_chunk(m)) continue;   // heap pools & empty mirrors skipped
        pages.clear();
        const auto tp0 = std::chrono::steady_clock::now();
        mem::ww::capture_poll(m.ww, pages);
        const auto tp1 = std::chrono::steady_clock::now();
        const int64_t one_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(tp1 - tp0).count();
        poll_ns += one_ns;
        n_pages += pages.size();
        if (one_ns > slow_ns) { slow_ns = one_ns; slow_bytes = m.pg->size; slow_pages = pages.size(); }
        if (m.unshared) wb_drop_own(m, pages);
        if (pages.empty()) continue;
        if (!std::is_sorted(pages.begin(), pages.end())) std::sort(pages.begin(), pages.end());
        for (size_t i = 0; i < pages.size();) {
            size_t j = i + 1;
            while (j < pages.size() && pages[j] == pages[j - 1] + 1) ++j;
            const uint64_t lo = pages[i] * kPageBytes, hi = (pages[j - 1] + 1) * kPageBytes, len = hi - lo;
            if (!a || a->used + len > a->buf.size) {
                a = arena_get(len);
                if (a) cap->arenas.push_back(a);
            }
            if (!a) {
                for (size_t k = i; k < j; ++k) cap->lost.push_back({mp, m.cap_id, pages[k]});
                i = j;
                continue;
            }
            guest_read(static_cast<uint8_t*>(a->buf.mapped) + a->used, m.pg->base + lo, static_cast<size_t>(len));
            cap->runs.push_back({mp, m.cap_id, lo, hi, a, a->used});
            a->used += (len + 255) & ~uint64_t{255};
            g_cap_take_bytes.fetch_add(static_cast<int64_t>(len), std::memory_order_relaxed);
            i = j;
        }
        copy_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - tp1).count();
    }
    const int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    if (ns > 8'000'000) {       // the game's thread stood here for a frame: say where
        static int logged = 0;
        if (logged++ < 100)
            NXLOG_I("nvn.pool", "capture took %.1f ms: %.1f before the scan, %.1f scan, %.1f copy; %llu pages; slowest pool: %.1f ms for %llu MB, %llu pages",
                    ns / 1e6, std::chrono::duration<double, std::milli>(t_locked - t0).count(), poll_ns / 1e6, copy_ns / 1e6,
                    static_cast<unsigned long long>(n_pages), slow_ns / 1e6, static_cast<unsigned long long>(slow_bytes >> 20),
                    static_cast<unsigned long long>(slow_pages));
    }
    g_cap_take_ns.fetch_add(ns, std::memory_order_relaxed);
    g_cap_take_poll_ns.fetch_add(poll_ns, std::memory_order_relaxed);
    g_cap_take_copy_ns.fetch_add(copy_ns, std::memory_order_relaxed);
    g_cap_take_n.fetch_add(1, std::memory_order_relaxed);
    return cap;
}

void mirror_capture_set(std::shared_ptr<void> cap) { g_cap_next = std::static_pointer_cast<MirrorCapture>(std::move(cap)); }

namespace {
bool mirror_alive(const Mirror* m, uint64_t id) {
    for (const Mirror* x : g_mirrors)
        if (x == m) return x->cap_id == id;
    return false;
}

// Records the copy of pool bytes [lo, hi) of m, at src of buf, into its copy chunks, without the bytes of GPU writes recorded after `done`.
void cap_put(VkCommandBuffer cb, bool& barrier, Mirror& m, VkBuffer buf, uint64_t buf_size, uint64_t src, uint64_t lo, uint64_t hi,
             const std::vector<std::pair<uint64_t, uint64_t>>& excl, uint64_t done) {
    static std::vector<std::pair<uint64_t, uint64_t>> spans;
    static std::vector<VkBufferCopy> copies;
    if (!g_shapes.empty()) shape_check(m, lo, hi);
    if (const uint64_t left = ranges_without(lo, hi, excl, spans)) {
        g_cap_excl += static_cast<int64_t>(left);
        wb_note_left_out(m, lo, hi, excl);
        if (!m.unshared) g_cap_left.push_back({&m, buf, buf_size, src, lo, hi, done});
    }
    if (spans.empty()) return;
    for_each_copy(m, lo, hi, [&](VkBuffer dst, uint64_t c_lo, uint64_t c_hi) {
        copies.clear();
        for (const auto& sp : spans) {
            const uint64_t sub_lo = std::max(sp.first, c_lo), sub_hi = std::min(sp.second, c_hi);
            if (sub_lo < sub_hi)
                copies.push_back(VkBufferCopy{src + (sub_lo - lo), sub_lo - c_lo, sub_hi - sub_lo});
        }
        if (copies.empty()) return;
        if (!barrier) { memory_barrier(cb); barrier = true; }
        vkCmdCopyBuffer(cb, buf, dst, static_cast<uint32_t>(copies.size()), copies.data());
    });
}

void excl_for(const Mirror* mp, uint64_t done, std::vector<std::pair<uint64_t, uint64_t>>& excl) { cap_excl_for(mp, done, 0, UINT64_MAX, excl); }
}  // namespace

// Start of a submission: the pages the CPU wrote (captured at its submit call, or polled now), copied into the copies before anything of it.
void mirror_capture_begin(Frame& f) {
    NXFT_MIN("mirror.capture", 1000000);
    const auto t0 = std::chrono::steady_clock::now();
    g_cap_pc = VK_NULL_HANDLE;
    cap_log();
    // In front of the submission, where new parts of the copies are filled from the ones there are (mirror_chunk, mirror_make_span) and results are
    // compared (cap_take_before): behind them, a new part had the bytes from before the game's write.
    const VkCommandBuffer pro = f.prologue(), cb = pro ? pro : f.cb;
    std::shared_ptr<MirrorCapture> cap = std::move(g_cap_next);
    g_cap_next.reset();
    const uint64_t done_now = poll_completed();
    const uint64_t done = cap ? std::min(cap->done, done_now) : done_now;
    const uint32_t now_p = presents_now();
    const uint32_t cpu_stamp = now_p ? now_p : 1;
    const bool track_cpu_wr = gfx_subpage_enabled();
    static std::vector<uint64_t> pages;
    static std::vector<std::pair<uint64_t, uint64_t>> excl;
    bool barrier = false;
    if (pools_unshared()) {
        std::vector<WbPatch> patches;
        uint64_t applied;
        {
            std::lock_guard<std::mutex> lk(g_wb_mu);
            patches.swap(g_wb_patch);
            applied = std::max(g_wb_applied, done_now);
        }
        for (const WbPatch& x : patches) {       // before the captures, which can have newer bytes
            if (!mirror_alive(x.m, x.id)) continue;
            UploadAlloc u = f.upload(x.bytes.size(), 16);
            if (!u) continue;
            std::memcpy(u.ptr, x.bytes.data(), x.bytes.size());
            // Not where a submission that still runs writes: it may bring something newer. If it leaves the word alone, the patch comes back then.
            cap_excl_for(x.m, applied, x.off, x.off + x.bytes.size(), excl);
            cap_put(cb, barrier, *x.m, u.buffer, 0, u.offset, x.off, x.off + x.bytes.size(), excl, applied);
            g_wb_patched.fetch_add(static_cast<int64_t>(x.bytes.size()), std::memory_order_relaxed);
        }
        if (barrier) memory_barrier(cb);
    }
    if (cap) {
        const Mirror* last = nullptr;
        bool alive = false;
        for (const CapRun& r : cap->runs) {
            if (r.m != last) { last = r.m; alive = mirror_alive(r.m, r.id) && mirror_has_any_chunk(*r.m); if (alive) excl_for(r.m, cap->done, excl); }
            if (!alive) continue;
            const uint64_t p0 = r.lo / kPageBytes, p1 = std::min<uint64_t>((r.hi + kPageBytes - 1) / kPageBytes, r.m->npages);
            for (uint64_t p = p0; p < p1; ++p) {
                r.m->copied_at[static_cast<size_t>(p)] = cpu_stamp;
                if (track_cpu_wr) r.m->set_cpu_wr(static_cast<size_t>(p), cpu_stamp);
            }
            cap_put(cb, barrier, *r.m, r.a->buf.buffer, r.a->buf.size, r.src, r.lo, r.hi, excl, cap->done);
            g_cap_poll += static_cast<int64_t>(r.hi - r.lo);
        }
        for (const auto& l : cap->lost)
            if (mirror_alive(l.m, l.id)) mem::ww::release_written(l.m->ww, l.page);
        if (!cap->arenas.empty()) {
            auto arenas = std::make_shared<std::vector<CapArena*>>(std::move(cap->arenas));
            defer_destroy([arenas] { for (CapArena* a : *arenas) arena_put(a); });
        }
    }
    g_cap_wr.erase(std::remove_if(g_cap_wr.begin(), g_cap_wr.end(), [done](const CapWrite& w) { return w.serial <= done; }), g_cap_wr.end());
    for (Mirror* mp : g_mirrors) {   // polled here: every pool without a submit-time capture, heap pools always
        Mirror& m = *mp;
        const bool vamm = mem::ww::region_is_vamm(m.ww);
        if (vamm && cap_at_submit()) continue;
        pages.clear();
        const bool any_chunk = mirror_has_any_chunk(m);
        if (vamm) {
            std::lock_guard<std::mutex> lk(g_wb_mu);
            mem::ww::capture_poll(m.ww, pages);
            if (m.unshared) wb_drop_own(m, pages);
        } else {   // heap pools: a written page faulted and lost its arm; coalesce contiguous runs before arming (fewer VirtualProtect/TLB shootdowns)
            mem::ww::take_written(m.ww, pages);
            if (!any_chunk || pages.empty()) continue;
            std::sort(pages.begin(), pages.end());
            size_t n = 0;
            for (size_t i = 0; i < pages.size();) {
                size_t j = i + 1;
                while (j < pages.size() && pages[j] == pages[j - 1] + 1) ++j;
                const uint64_t run = static_cast<uint64_t>(j - i);
                if (arm_timed(m.ww, pages[i], run)) {
                    for (size_t k = i; k < j; ++k) pages[n++] = pages[k];
                } else if (run > 1) {
                    for (size_t k = i; k < j; ++k)
                        if (arm_timed(m.ww, pages[k], 1)) pages[n++] = pages[k];
                }
                i = j;
            }
            pages.resize(n);
        }
        if (pages.empty() || !any_chunk) continue;
        std::sort(pages.begin(), pages.end());
        excl_for(mp, done_now, excl);
        for (size_t i = 0; i < pages.size();) {
            size_t j = i + 1;
            while (j < pages.size() && pages[j] == pages[j - 1] + 1) ++j;
            const uint64_t lo = pages[i] * kPageBytes, hi = (pages[j - 1] + 1) * kPageBytes;
            UploadAlloc u = f.upload(hi - lo, 256);
            if (!u) {   // no room: these pages are not current in the copy any more; their next use copies them again
                for (size_t k = i; k < j; ++k) mem::ww::release_written(m.ww, pages[k]);
                i = j;
                continue;
            }
            guest_read(u.ptr, m.pg->base + lo, static_cast<size_t>(hi - lo));
            for (size_t k = i; k < j; ++k) {
                const size_t pk = static_cast<size_t>(pages[k]);
                m.copied_at[pk] = cpu_stamp;
                if (track_cpu_wr) m.set_cpu_wr(pk, cpu_stamp);
            }
            g_cap_poll += static_cast<int64_t>(hi - lo);
            cap_put(cb, barrier, m, u.buffer, 0, u.offset, lo, hi, excl, done_now);
            i = j;
        }
    }
    cap_patch(cb);
    std::erase_if(g_cap_was, [done](const CapWas& w) { return w.serial <= done; });
    if (barrier) memory_barrier(cb);
    g_cap_apply_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
}

// End of a submission (no pass open): what its commands wrote into the copies goes back to the pools before its serial signals.
void mirror_capture_end(VkCommandBuffer cb) {
    if (g_cap_wb.empty() && g_cap_nowb.empty()) return;
    std::sort(g_cap_wb.begin(), g_cap_wb.end(), [](const CapWrite& a, const CapWrite& b) { return a.m != b.m ? a.m < b.m : a.lo < b.lo; });
    memory_barrier(cb);
    static std::vector<VkBufferCopy> wb_batch;
    wb_batch.clear();
    VkBuffer cur_src = VK_NULL_HANDLE, cur_dst = VK_NULL_HANDLE;
    auto emit_batch = [&] {
        for (size_t off = 0; off < wb_batch.size(); off += 64) {
            const uint32_t take = static_cast<uint32_t>(std::min<size_t>(64, wb_batch.size() - off));
            vkCmdCopyBuffer(cb, cur_src, cur_dst, take, wb_batch.data() + off);
        }
        wb_batch.clear();
    };
    WbArena* arena = nullptr;
    uint64_t arena_at = 0;
    std::vector<WbCopy> back;
    if (pools_unshared()) {
        uint64_t need = 0;
        for (const CapWrite& w : g_cap_wb)
            if (w.m->unshared) need += ((w.hi - w.lo + 15) & ~uint64_t{15}) + 16;
        if (need) arena = wb_arena(need);   // null: imported and written by the GPU, as without pool_unshared
    }
    static std::vector<std::pair<uint64_t, uint64_t>> merged, rest;
    struct Spread { VkBuffer src, dst; VkBufferCopy c; };
    static std::vector<Spread> spread;   // the same bytes for the other copies that hold them (chunks overlap, spans cover them)
    spread.clear();
    for (size_t i = 0; i < g_cap_wb.size();) {
        Mirror* m = g_cap_wb[i].m;
        const VkBuffer src = g_cap_wb[i].src;
        const uint64_t c_lo = g_cap_wb[i].src_lo;
        uint64_t lo = g_cap_wb[i].lo, hi = g_cap_wb[i].hi;
        const uint64_t c_hi = g_cap_wb[i].src_hi;
        size_t j = i + 1;   // ranges of one copy only: the bytes of a range bound in the next chunk are not in this one
        for (; j < g_cap_wb.size() && g_cap_wb[j].m == m && g_cap_wb[j].src == src && g_cap_wb[j].lo <= hi; ++j) hi = std::max(hi, g_cap_wb[j].hi);
        i = j;
        if (!src) continue;
        hi = std::min(hi, c_hi);
        if (arena && m->unshared && lo < hi) {
            if (src != cur_src || arena->buf.buffer != cur_dst) {
                emit_batch();
                cur_src = src;
                cur_dst = arena->buf.buffer;
            }
            arena_at = ((arena_at + 15) & ~uint64_t{15}) + (lo & 15);   // as aligned as in the pool
            wb_batch.push_back(VkBufferCopy{lo - c_lo, arena_at, hi - lo});
            back.push_back({current_serial(), m, lo, hi - lo, static_cast<const uint8_t*>(arena->buf.mapped) + arena_at, {}});
            for (const CapBefore& b : g_cap_before)
                if (b.m == m && b.src == src && b.lo < hi && lo < b.hi) back.back().before.push_back({b.lo, b.hi, b.p});
            arena_at += hi - lo;
            g_cap_wbb += static_cast<int64_t>(hi - lo);
            ++g_cap_wbn;
        } else for (uint64_t a = lo; a < hi;) {   // split at the pool's import chunks
            const PoolChunk* c = pool_chunk(m->pg, a / m->pg->stride);
            if (!c || !c->buffer || a < c->off || a >= c->off + c->size) break;
            const uint64_t e = std::min<uint64_t>(hi, c->off + c->size);
            chunk_used(c, a, e - a);
            if (src != cur_src || c->buffer != cur_dst) {
                emit_batch();
                cur_src = src;
                cur_dst = c->buffer;
            }
            merged.clear();
            for (size_t k = g_cap_was.size(); k-- > 0 && g_cap_was[k].serial == current_serial();) {      // the words the GPU changed
                const CapWas& w = g_cap_was[k];
                const uint64_t x = std::max(a, w.lo), y = std::min(e, w.hi);
                if (w.m == m && w.src == src && x < y &&
                    merge_words(*g_cur_frame, cb, Merge::Changed, {src, c_hi - c_lo, x - c_lo}, {w.mem->buf.buffer, w.mem->buf.size, w.off + (x - w.lo)}, {c->buffer, c->size, x - c->off}, y - x)) {
                    merged.emplace_back(x, y);
                    g_cap_merged += static_cast<int64_t>(y - x);
                }
            }
            std::sort(merged.begin(), merged.end());
            ranges_without(a, e, merged, rest);                                // and whole where nobody knows
            for (const auto& [x, y] : rest) wb_batch.push_back(VkBufferCopy{x - c_lo, x - c->off, y - x});
            g_cap_wbb += static_cast<int64_t>(e - a);
            ++g_cap_wbn;
            a = e;
        }
        for_each_copy(*m, lo, hi, [&](VkBuffer dst, uint64_t d_lo, uint64_t d_hi) {
            const uint64_t a = std::max(lo, d_lo), e = std::min(hi, d_hi);
            if (dst != src && a < e) spread.push_back({src, dst, VkBufferCopy{a - c_lo, a - d_lo, e - a}});
        });
    }
    emit_batch();
    for (const CapWrite& w : g_cap_nowb)
        for_each_copy(*w.m, w.lo, w.hi, [&](VkBuffer dst, uint64_t d_lo, uint64_t d_hi) {
            const uint64_t a = std::max({w.lo, d_lo, w.src_lo}), e = std::min({w.hi, d_hi, w.src_hi});
            if (dst != w.src && a < e) spread.push_back({w.src, dst, VkBufferCopy{a - w.src_lo, a - d_lo, e - a}});
        });
    g_cap_nowb.clear();
    if (!spread.empty()) {
        memory_barrier(cb);
        for (const Spread& x : spread) vkCmdCopyBuffer(cb, x.src, x.dst, 1, &x.c);
    }
    g_cap_wb.clear();
    memory_barrier(cb);
    g_cap_before.clear();
    g_cap_before_at = 0;
    std::vector<WbArena*> before_mem = std::move(g_cap_before_mem);
    g_cap_before_mem.clear();
    VkMemoryBarrier2 hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    hb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    hb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    hb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    hb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &hb;
    vkCmdPipelineBarrier2(cb, &di);          // for imported pools too: the CPU reads them once the submission has run
    if (!arena && before_mem.empty()) return;
    const uint64_t ser = current_serial();
    {
        std::lock_guard<std::mutex> lk(g_wb_mu);
        g_wb.insert(g_wb.end(), std::make_move_iterator(back.begin()), std::make_move_iterator(back.end()));
        if (arena) g_wb_live.emplace_back(ser, arena);
        for (WbArena* a : before_mem) g_wb_live.emplace_back(ser, a);
        if (g_wb_first.load(std::memory_order_relaxed) == UINT64_MAX) g_wb_first.store(ser, std::memory_order_release);
    }
    writeback_expect(ser);
}

// Any thread, before submissions up to `done` are reported as complete: their results into the pools.
void wb_apply(uint64_t done) {
    if (g_wb_first.load(std::memory_order_acquire) > done) return;
    const auto t0 = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(g_wb_mu);
    while (!g_wb.empty() && g_wb.front().serial <= done) {
        wb_apply_one(g_wb.front());
        if (Mirror* m = g_wb.front().m; !m->left_out.empty() && std::find(g_wb_touched.begin(), g_wb_touched.end(), m) == g_wb_touched.end()) g_wb_touched.push_back(m);
        g_wb_n.fetch_add(1, std::memory_order_relaxed);
        g_wb_bytes.fetch_add(static_cast<int64_t>(g_wb.front().len), std::memory_order_relaxed);
        g_wb.pop_front();
    }
    g_wb_applied = std::max(g_wb_applied, done);
    for (Mirror* m : g_wb_touched) std::erase_if(m->left_out, [done](const auto& x) { return x.second <= done; });
    g_wb_touched.clear();
    while (!g_wb_live.empty() && g_wb_live.front().first <= done) {
        WbArena* a = g_wb_live.front().second;
        g_wb_live.pop_front();
        if (a->buf.size <= kWbArenaBytes && g_wb_free.size() < 32) { g_wb_free.push_back(a); continue; }
        device().destroy_buffer(a->buf);
        delete a;
    }
    g_wb_first.store(g_wb_live.empty() ? UINT64_MAX : g_wb_live.front().first, std::memory_order_release);
    g_wb_ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), std::memory_order_relaxed);
}

namespace {
// The pool goes: its results have nowhere to go any more.
void wb_forget(Mirror* m) {
    std::lock_guard<std::mutex> lk(g_wb_mu);
    std::erase_if(g_wb, [m](const WbCopy& c) { return c.m == m; });
    std::erase_if(g_wb_patch, [m](const WbPatch& x) { return x.m == m; });
    m->left_out.clear();
    m->self_wr.clear();
}
}  // namespace
void wb_shutdown() {   // the device is idle
    g_cap_left.clear();
    g_cap_was.clear();
    g_was_cur.reset();
    for (WasArena* a : g_was_free) {
        device().destroy_buffer(a->buf);
        delete a;
    }
    g_was_free.clear();
    merge_shutdown();
    std::lock_guard<std::mutex> lk(g_wb_mu);
    g_wb_patch.clear();
    g_cap_before.clear();
    g_wb_free.insert(g_wb_free.end(), g_cap_before_mem.begin(), g_cap_before_mem.end());
    g_cap_before_mem.clear();
    g_wb.clear();
    for (const auto& [ser, a] : g_wb_live) g_wb_free.push_back(a);
    g_wb_live.clear();
    for (WbArena* a : g_wb_free) {
        device().destroy_buffer(a->buf);
        delete a;
    }
    g_wb_free.clear();
    g_wb_first.store(UINT64_MAX);
}

// Under capture a command works on the copy, whether the pool is imported or not: what a shader wrote earlier in the submission is only there until the
// submission ends, and what a copy or a fill writes has to be there for the draws after it (Eden's buffer cache: one buffer for every use of an address).
BufRef resolve_command(uint64_t gpu_address, uint64_t size, bool write, std::source_location from) {
    if (g_mirror_on && size && mirror_capture_on()) {
        MemoryPool* mp = nullptr;
        PoolGpu* pg = nullptr;
        const BufRef at = resolve_in_pool(gpu_address, size, &mp, &pg, nullptr, false);
        if (at.ok && pg)
            if (mirror_for(pg, mp)) {
                g_import_why = from.file_name();
                g_import_line = static_cast<int>(from.line());
                return mirror_capture_bind(gpu_address, size, write);
            }
    }
    return resolve_buffer(gpu_address, size, from);
}

BufRef resolve_storage_read(Frame& f, uint64_t gpu_address, uint64_t size, std::source_location from) {
    if (g_mirror_on && size && mirror_capture_on()) {
        MemoryPool* mp = nullptr;
        PoolGpu* pg = nullptr;
        uint64_t poff = 0;
        const BufRef at = resolve_in_pool(gpu_address, size, &mp, &pg, &poff, false);
        if (at.ok && pg)
            if (Mirror* m = mirror_for(pg, mp)) {
                const uint64_t done = poll_completed();
                for (const CapWrite& w : g_cap_wr)   // a result there that the pool does not have yet: the copy does
                    if (w.m == m && w.serial > done && w.lo < poff + size && poff < w.hi) return resolve_command(gpu_address, size, false, from);
                if (!m->unshared || pg->viewed) return resolve_buffer(gpu_address, size, from);
                if (const UploadAlloc u = f.staging(size)) {
                    wb_read(u.ptr, pg->base + poff, static_cast<size_t>(size));   // zeros where the memory is gone
                    return BufRef{u.buffer, u.offset, size, true, true};
                }
            }
    }
    return resolve_buffer(gpu_address, size, from);
}

uint64_t pool_bytes_from(uint64_t gpu_address) {
    const BufRef r = resolve_in_pool(gpu_address, 1, nullptr, nullptr, nullptr, /*need_import=*/false);
    return r.ok ? r.avail : 0;
}

BufRef resolve_read(uint64_t gpu_address, uint64_t size, int use) {
    if (g_mirror_on && mirror_capture_on()) return mirror_capture_bind(gpu_address, size, false, false, use == kReadVertex);
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    BufRef out = resolve_in_pool(gpu_address, size, &mp, &pg, &poff);
    if (!g_mirror_on) return out;
    if (!out.ok || !pg || !size) { g_use_skip[use % 3]++; g_skip_why[0]++; return out; }
    const uint64_t first = poff / kPageBytes, last = (poff + size - 1) / kPageBytes;
    if (last - first + 1 > kMaxBindPages) { g_use_skip[use % 3]++; g_skip_why[1]++; return out; }
    Mirror* m = mirror_for(pg, mp);
    if (!m || last >= m->npages) { g_use_skip[use % 3]++; g_skip_why[2]++; return out; }
    const uint64_t chunk_pages = granule_bytes() / kPageBytes;
    if (first / chunk_pages != last / chunk_pages) { g_use_skip[use % 3]++; g_skip_why[3]++; return out; }
    const VkBuffer cb = mirror_chunk(*m, first);
    if (!cb) { g_use_skip[use % 3]++; g_skip_why[4]++; return out; }
    if (range_valid(*m, first, last - first + 1) || (out_lazy() && new_servable(*m, first, last))) {
        out.buffer = cb;
        out.offset = poff - (first / chunk_pages) * granule_bytes();
        out.avail = std::min<uint64_t>(granule_bytes(), m->pool_bytes - (first / chunk_pages) * granule_bytes()) - out.offset;
        out.snapped = true;
        bit_set_range(m->used, first, last);
        bit_set_range(m->touched, first, last);
        ++g_sub_dev_binds;
        g_use_dev[use % 3]++;
        return out;
    }
    g_use_host[use % 3]++;
    bit_set_range(m->want, first, last);
    m->any_want = true;
    ++g_sub_host_binds;
    if (cpu_snapshot_on() && g_cur_frame && size <= kSnapMax) {   // the CPU's bytes now, not when the GPU gets to the draw
        const bool is_ubo = (use == kReadUniform);
        const uint64_t blk_sz = is_ubo ? kSnapBlockUbo : kSnapBlock;
        SnapMap& blk_map = is_ubo ? g_snap_ubo_blk : g_snap_blk;
        const uint64_t blk = poff & ~(blk_sz - 1);
        const bool fits_blk = (poff + size <= blk + blk_sz);
        const uint64_t bkey = fits_blk ? (reinterpret_cast<uint64_t>(m->pg->base) + blk) : 0;
        SnapBlkMru* mru_slot = nullptr;
        if (fits_blk) {
            const uint64_t bgen = blk_map.gen;
            mru_slot = is_ubo ? &g_snap_ubo_mru[(bkey >> 12) & (kSnapUboMruSlots - 1)]
                              : &g_snap_mru[(bkey >> 19) & (kSnapVbMruSlots - 1)];
            if (mru_slot->gen == bgen && mru_slot->bkey == bkey) {
                if (mru_slot->val.ok) {
                    g_st_snap_bind++;
                    const uint64_t d = poff - blk;
                    return BufRef{mru_slot->val.buffer, mru_slot->val.offset + d, mru_slot->val.avail - d, true, true};
                }
                goto snap_blk_failed;
            }
            if (const BufRef* bt = blk_map.find(bkey)) {
                *mru_slot = {bkey, *bt, bgen};
                if (bt->ok) {
                    g_st_snap_bind++;
                    const uint64_t d = poff - blk;
                    return BufRef{bt->buffer, bt->offset + d, bt->avail - d, true, true};
                }
                goto snap_blk_failed;
            }
        }
        snap_blk_failed:
        const uint64_t key = gpu_address ^ (size << 40);
        if (const BufRef* it = g_snap_cache.find(key)) { g_st_snap_bind++; return *it; }
        bool dynamic = false;   // only data the CPU rewrites can race; static data (not copied yet) is read in place
        const uint32_t now = presents_now();
        for (uint64_t p = first; p <= last && !dynamic; ++p)
            dynamic = m->hot_until[static_cast<size_t>(p)] > now || (m->cpu_wr_at[static_cast<size_t>(p)] && now - m->cpu_wr_at[static_cast<size_t>(p)] <= kSnapRecent);
        if (!dynamic) { g_st_snap_static++; return out; }
        // 4 KiB page for UBOs, 512 KiB block for dynamic VB/IB (larger VBs fall through to exact-size snapshot below)
        if (fits_blk && !blk_map.find(bkey)) {
            const uint64_t blen = std::min<uint64_t>(blk_sz, m->pg->size - blk);
            const uint64_t bf = blk / kPageBytes, bl = std::min<uint64_t>((blk + blen - 1) / kPageBytes, m->npages - 1);
            BufRef bref;
            if (gpu_wr_done(*m, bf, bl) && g_snap_used + blen <= kSnapBudget) {
                NXFT_MIN("snap.block", 1000000);
                UploadAlloc u = g_cur_frame->upload(blen, 256);
                if (u) {
                    guest_read(u.ptr, m->pg->base + blk, static_cast<size_t>(blen));
                    g_snap_used += blen;
                    if (is_ubo) g_st_snap_ubo_blocks++;
                    else g_st_snap_blocks++;
                    bref = BufRef{u.buffer, u.offset, blen, true, true};
                }
            }
            const BufRef& stored = blk_map.put(bkey, bref);   // a failed block (GPU writes in flight, budget) is not tried again this submission
            if (mru_slot) *mru_slot = {bkey, stored, blk_map.gen};
            if (stored.ok) {
                g_st_snap_bind++;
                const uint64_t d = poff - blk;
                return BufRef{stored.buffer, stored.offset + d, stored.avail - d, true, true};
            }
        }
        if (!gpu_wr_done(*m, first, last)) { g_st_snap_gpuwr++; return out; }
        if (g_snap_used + size > kSnapBudget) { g_st_snap_over++; return out; }
        UploadAlloc u = g_cur_frame->upload(size, 256);
        if (!u) return out;
        guest_read(u.ptr, m->pg->base + poff, static_cast<size_t>(size));
        g_snap_used += size;
        g_st_snap_bind++;
        BufRef sb{u.buffer, u.offset, size, true, true};
        g_snap_cache.put(key, sb);
        return sb;
    }
    return out;
}

MirrorSpan mirror_span(uint64_t gpu_address, uint64_t size) {
    MirrorSpan s;
    if (!g_mirror_on || !size) return s;
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    const BufRef out = resolve_in_pool(gpu_address, size, &mp, &pg, &poff);
    if (!out.ok || !pg) return s;
    const uint64_t first = poff / kPageBytes, last = (poff + size - 1) / kPageBytes;
    if (last - first + 1 > kMaxBindPages) return s;
    Mirror* m = mirror_for(pg, mp);
    if (!m || last >= m->npages) return s;
    const uint64_t chunk_pages = granule_bytes() / kPageBytes;
    const size_t ci = static_cast<size_t>(first / chunk_pages);
    uint64_t c_lo = 0, c_hi = 0;
    mirror_chunk_bounds(*m, ci, &c_lo, &c_hi);
    if (poff < c_lo || poff + size > c_hi) return s;
    const VkBuffer cb = mirror_chunk(*m, first);
    if (!cb) return s;
    s.buf = cb;
    s.offset = poff - c_lo;
    s.valid = range_valid(*m, first, last - first + 1) || (out_lazy() && new_servable(*m, first, last));
    s.avail = c_hi - poff;
    return s;
}

void mirror_span_written(uint64_t gpu_address, uint64_t size) {
    if (!g_mirror_on || !size) return;
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    const BufRef out = resolve_in_pool(gpu_address, size, &mp, &pg, &poff);
    if (!out.ok || !pg || !pg->mirror) return;
    Mirror& m = *pg->mirror;
    const uint64_t first = (poff + kPageBytes - 1) / kPageBytes, end = (poff + size) / kPageBytes;   // pages wholly inside
    if (first >= end || end > m.npages) return;
    const uint32_t now = presents_now();
    for (uint64_t p = first; p < end; ++p)
        if (m.hot_until[static_cast<size_t>(p)] > now || mem::ww::page_banned(m.ww, p)) return;     // per-frame CPU data: leave it untracked
    if (!arm_in_budget() || !arm_timed(m.ww, first, end - first)) return;   // not armed: the pages stay invalid and are read from the pool
    for (uint64_t p = first; p < end; ++p) {
        m.copied_at[static_cast<size_t>(p)] = now ? now : 1;
        bit_put(m.want, p, false);
    }
}

bool mirror_fill(VkCommandBuffer cb, uint64_t gpu_address, uint64_t size, uint64_t* bytes) {
    if (bytes) *bytes = 0;
    if (!g_mirror_on || !size) return false;
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    const BufRef out = resolve_in_pool(gpu_address, size, &mp, &pg, &poff);
    if (!out.ok || !pg || !pg->mirror) return false;
    Mirror& m = *pg->mirror;
    const uint64_t first = poff / kPageBytes, last = (poff + size - 1) / kPageBytes;
    const uint64_t chunk_pages = granule_bytes() / kPageBytes;
    if (last >= m.npages || last - first + 1 > kMaxBindPages || first / chunk_pages != last / chunk_pages) return false;
    const VkBuffer chunk = mirror_chunk(m, first);
    if (!chunk) return false;
    uint64_t src_base = 0;
    const VkBuffer src = mirror_src(m, first, &src_base);
    if (!src) return false;
    const uint32_t now = presents_now();
    for (uint64_t p = first; p <= last; ++p)      // per-frame CPU data (hot) or pages with another view (banned) stay in the pool
        if (!page_valid(m, p) && (m.hot_until[static_cast<size_t>(p)] > now || mem::ww::page_banned(m.ww, p))) return false;
    static std::vector<VkBufferCopy> copies;
    copies.clear();
    const uint64_t base = (first / chunk_pages) * granule_bytes();
    bool ok = true;
    for (uint64_t p = first; p <= last;) {
        if (page_valid(m, p) || new_get(m, p)) { ++p; continue; }
        uint64_t q = p + 1;
        while (q <= last && !page_valid(m, q) && !new_get(m, q)) ++q;
        if (arm_in_budget() && arm_timed(m.ww, p, q - p)) {   // valid from now until the CPU writes a page; the copy below reads the pool when it runs
            for (uint64_t i = p; i < q; ++i) {
                m.copied_at[static_cast<size_t>(i)] = now ? now : 1;
                bit_put(m.used, i, true);
                bit_put(m.want, i, false);
            }
            const uint64_t len = (q - p) * kPageBytes;
            UploadAlloc su;
            if (cpu_snapshot_on() && g_cur_frame && gpu_wr_done(m, p, q - 1) && g_snap_used + len <= kSnapBudget) su = g_cur_frame->upload(len, 256);
            if (su) {   // [nvn] mirror_cpu_snapshot: the CPU's bytes now (armed above, so a later write invalidates the page)
                guest_read(su.ptr, m.pg->base + p * kPageBytes, static_cast<size_t>(len));
                g_snap_used += len;
                g_st_snap_fill++;
                const VkBufferCopy c{su.offset, p * kPageBytes - base, len};
                vkCmdCopyBuffer(cb, su.buffer, chunk, 1, &c);
            } else {
                mirror_src_used(m, p * kPageBytes, len);
                copies.push_back(VkBufferCopy{p * kPageBytes - src_base, p * kPageBytes - base, (q - p) * kPageBytes});
            }
            m.st_copied += static_cast<int64_t>(q - p);
            g_st_copied.fetch_add(static_cast<int64_t>((q - p) * kPageBytes), std::memory_order_relaxed);
            if (bytes) *bytes += (q - p) * kPageBytes;
        } else {
            ok = false;
        }
        p = q;
    }
    if (!copies.empty()) vkCmdCopyBuffer(cb, src, chunk, static_cast<uint32_t>(copies.size()), copies.data());
    return ok && (range_valid(m, first, last - first + 1) || new_servable(m, first, last));
}

bool note_gpu_write(uint64_t gpu_address, uint64_t size, int use) {
    if (g_mirrors.empty() || !size) return false;
    if (mirror_capture_on()) {
        if (use == kWriteUpdate) return false;   // do_write_memory writes the copy too (mirror_capture_update)
        g_cap_pool_writes++;
    }   // a GPU write that went to the pool, not the copy: its pages are copied again on next use
    const PoolHit hit = pool_lookup(gpu_address);
    if (!hit.pool || !hit.pool->gpu || !hit.pool->gpu->mirror) return false;
    PoolGpu* pg = hit.pool->gpu;
    Mirror& m = *pg->mirror;
    const uint64_t off = gpu_address - reinterpret_cast<uint64_t>(pg->base);
    if (off >= pg->size) return false;
    const uint64_t first = off / kPageBytes, last = std::min<uint64_t>((off + size - 1) / kPageBytes, m.npages - 1);
    out_written_over(gpu_address, std::min(size, pg->size - off));
    g_wr_calls[use % 6]++;
    g_wr_pages[use % 6] += static_cast<int64_t>(last - first + 1);
    // word by word (page by page this was ~3.5 % of the render thread: draws note their storage buffers, MiBs each; notes/rt.md)
    const bool stale = mem::ww::any_valid(m.ww, first, last - first + 1);
    if (stale && !mirror_capture_on()) {
        // Pages repeatedly invalidated by GPU writes (e.g. per-frame skinning / dynamic storage outputs) cool off via the same
        // hot-page hold as CPU-written rings, instead of re-arming, barrier-flushing and copying hundreds of KiB every frame forever.
        const uint32_t now = presents_now();
        for (uint64_t p = first; p <= last;) {
            const uint64_t block = std::min<uint64_t>(64, last + 1 - p);
            if (!mem::ww::any_valid(m.ww, p, block)) { p += block; continue; }
            for (uint64_t q = p; q < p + block; ++q) {
                if (!page_valid(m, q)) continue;
                const size_t i = static_cast<size_t>(q);
                if (m.copied_at[i] == 0) continue;
                const bool soon = hot_used_on() && now - m.copied_at[i] <= kHotWindow;
                if (bit_get(m.used, q) && !soon) {
                    m.score[i] = 0;
                    m.backoff[i] = 0;
                    continue;
                }
                if (++m.score[i] >= kHotHits) {
                    if (m.hot_until[i] <= now) g_st_hot.fetch_add(1, std::memory_order_relaxed);
                    m.hot_until[i] = now + (kHotHold << m.backoff[i]);
                    if (m.backoff[i] < kHotMaxShift) ++m.backoff[i];
                    m.score[i] = 0;
                }
            }
            p += block;
        }
    }
    if (stale) mem::ww::invalidate(m.ww, first, last - first + 1);
    if (cpu_snapshot_on()) {
        // Deduplicate repeated multi-MiB storage buffer notes within the same submission serial
        // (XC3 logs 22M+ calls / 565B pages; gpu_wr is only ever consulted when cpu_snapshot_on() is active).
        struct WrSeen { const Mirror* m; uint64_t first, last, ser; };
        static WrSeen seen[16] = {};
        static uint32_t seen_next = 0;
        const uint64_t ser = current_serial();
        bool covered = false;
        for (const WrSeen& s : seen) {
            if (s.m == &m && s.ser == ser && s.first <= first && s.last >= last) { covered = true; break; }
        }
        if (!covered) {
            for (uint64_t p = first; p <= last; ++p) m.gpu_wr[static_cast<size_t>(p)] = ser;
            seen[seen_next++ & 15] = {&m, first, last, ser};
        }
    }
    for (uint64_t p = first; p <= last;) {
        const uint64_t lo = p & 63, hi = std::min<uint64_t>(64, lo + (last + 1 - p));
        const uint64_t mask = (hi - lo == 64) ? ~uint64_t{0} : (((uint64_t{1} << (hi - lo)) - 1) << lo);
        uint64_t& w = m.want[static_cast<size_t>(p >> 6)];
        if (w & mask) w &= ~mask;
        p += hi - lo;
    }
    return stale;
}

void mirror_end_submit() {
    if (g_sub_dev_binds) { g_st_dev_binds.fetch_add(g_sub_dev_binds, std::memory_order_relaxed); g_sub_dev_binds = 0; }
    if (g_sub_host_binds) { g_st_host_binds.fetch_add(g_sub_host_binds, std::memory_order_relaxed); g_sub_host_binds = 0; }
    g_cur_frame = nullptr;
    g_snap_cache.clear();
    g_snap_blk.clear();
    g_snap_ubo_blk.clear();
}

void pool_recording_dropped() {
    const uint32_t now = presents_now(), stamp = now ? now : 1;
    for (Mirror* mp : g_mirrors) {
        Mirror& m = *mp;
        m.known.forget();
        for (uint64_t p = 0; p < m.npages;) {      // by the present of their copy: a few pages of other submissions are copied once more
            if (m.copied_at[static_cast<size_t>(p)] != stamp) { ++p; continue; }
            uint64_t q = p + 1;
            while (q < m.npages && m.copied_at[static_cast<size_t>(q)] == stamp) ++q;
            mem::ww::invalidate(m.ww, p, q - p);
            p = q;
        }
    }
    g_cap_pc = VK_NULL_HANDLE;
    mirror_end_submit();
}

void mirror_begin_submit(Frame& f, bool on) {
    NXFT_MIN("mirror.begin", 2000000);   // [prof] trace: only the submissions where the copies and the write-watch poll took 2 ms or more
    g_cur_frame = nullptr;
    make_wanted_spans();
    guest_read_next_submission();
    g_mirror_on = on && mirror_mode() != MirrorMode::Off;
    trim_tick();
    out_retire();
    out_log();
    if (!g_mirror_on) {
        if (out_any()) out_flush(f.cb, 0, UINT64_MAX, kOutMirrorOff);   // draws of this submission read the pools: results go back first
        return;
    }
    const uint32_t now = presents_now();
    log_summary(now);
    sweep_stale_pages(now);
    g_cur_frame = &f;
    g_snap_used = 0;
    g_snap_cache.clear();
    g_snap_blk.clear();
    g_snap_ubo_blk.clear();
    if (mirror_capture_on()) { mirror_capture_begin(f); return; }
    {
        static uint32_t last = 0;
        if (now - last >= 1200 && cpu_snapshot_on()) {
            last = now;
            NXLOG_I(kTag, "mirror_cpu_snapshot (512KiB-VB+4KiB-UBO): vb_blocks %lld, ubo_blocks %lld, fills %lld runs, binds %lld, static %lld, kept_gpu %lld, over_budget %lld, staging_overflows %llu",
                    (long long)g_st_snap_blocks, (long long)g_st_snap_ubo_blocks, (long long)g_st_snap_fill, (long long)g_st_snap_bind, (long long)g_st_snap_static, (long long)g_st_snap_gpuwr, (long long)g_st_snap_over,
                    static_cast<unsigned long long>(staging_overflow_count()));
        }
    }
    uint64_t budget = kCopyBudget;
    bool barrier_done = false;
    struct Staged { VkBuffer src; VkDeviceSize soff; VkBuffer dst; VkDeviceSize doff, len; };
    static std::vector<Staged> staged;
    staged.clear();
    g_arm_spent_ns = 0;          // the arming budget is per submission (mirror_fill and mirror_span_written during recording count too)
    for (Mirror* mp : g_mirrors) {
        Mirror& m = *mp;
        absorb_writes(m, now);
        if (!m.any_want) continue;
        if (!arm_in_budget()) continue;   // the wanted pages wait (any_want stays set)
        m.any_want = false;
        g_copy_tmp.clear();
        uint64_t p = 0;
        while (p < m.npages) {
            if (!m.want[static_cast<size_t>(p >> 6)]) { p = (p | 63) + 1; continue; }     // a word with nothing wanted
            if (!bit_get(m.want, p)) { ++p; continue; }
            if (!copyable(m, p, now)) { bit_put(m.want, p, false); ++p; continue; }     // valid already, hot or banned: the next draw asks again
            if (budget < kPageBytes) { m.any_want = true; break; }                      // the rest waits for the next submission
            if (!arm_in_budget()) { m.any_want = true; break; }                         // arming took its time for this submission: the same
            const uint64_t chunk_pages = granule_bytes() / kPageBytes;
            const uint64_t chunk_end = (p / chunk_pages + 1) * chunk_pages;
            uint64_t src_base = 0;
            if (!mirror_chunk(m, p) || !mirror_src(m, p, &src_base)) { bit_put(m.want, p, false); ++p; continue; }
            uint64_t q = p + 1;
            while (q < m.npages && q < chunk_end && copyable(m, q, now) && (q - p + 1) * kPageBytes <= budget) ++q;
            const bool armed = arm_timed(m.ww, p, q - p);
            for (uint64_t i = p; i < q; ++i) {
                bit_put(m.want, i, false);
                if (!armed) continue;
                m.copied_at[static_cast<size_t>(i)] = now ? now : 1;
                bit_put(m.used, i, false);
            }
            const uint64_t len = (q - p) * kPageBytes;
            UploadAlloc su;
            if (armed && cpu_snapshot_on() && gpu_wr_done(m, p, q - 1) && g_snap_used + len <= kSnapBudget) su = f.upload(len, 256);
            if (armed && su) {   // armed first, then read: a CPU write after the arm faults and invalidates the page again
                guest_read(su.ptr, m.pg->base + p * kPageBytes, static_cast<size_t>(len));
                g_snap_used += len;
                g_st_snap_fill++;
                const uint64_t base = (p / chunk_pages) * granule_bytes();
                staged.push_back(Staged{su.buffer, su.offset, m.chunks[static_cast<size_t>(p / chunk_pages)].buffer, p * kPageBytes - base, len});
                budget -= len;
                m.st_copied += static_cast<int64_t>(q - p);
                g_st_copied.fetch_add(static_cast<int64_t>(len), std::memory_order_relaxed);
            } else if (armed) {
                const uint64_t base = (p / chunk_pages) * granule_bytes();
                g_copy_tmp.push_back(VkBufferCopy{p * kPageBytes, p * kPageBytes - base, (q - p) * kPageBytes});
                budget -= (q - p) * kPageBytes;
                m.st_copied += static_cast<int64_t>(q - p);
                g_st_copied.fetch_add(static_cast<int64_t>((q - p) * kPageBytes), std::memory_order_relaxed);
            }
            p = q;
        }
        if (g_copy_tmp.empty()) continue;
        if (!barrier_done) {
            memory_barrier(f.cb);      // earlier GPU writes into the pools, and draws still reading the mirrors, come first
            barrier_done = true;
        }
        // the source is the pool's own buffer: the copy reads what the CPU and earlier GPU work left in the pages. The runs are in pool
        // order and never span two chunks: one copy command per chunk.
        for (size_t i = 0; i < g_copy_tmp.size();) {
            const size_t ci = static_cast<size_t>(g_copy_tmp[i].srcOffset / granule_bytes());
            size_t j = i + 1;
            while (j < g_copy_tmp.size() && g_copy_tmp[j].srcOffset / granule_bytes() == ci) ++j;
            uint64_t src_base = 0;
            const VkBuffer src = mirror_src(m, g_copy_tmp[i].srcOffset / kPageBytes, &src_base);   // imported when the run was made
            for (size_t k = i; k < j; ++k) {
                mirror_src_used(m, g_copy_tmp[k].srcOffset, g_copy_tmp[k].size);
                g_copy_tmp[k].srcOffset -= src_base;
            }
            if (src) vkCmdCopyBuffer(f.cb, src, m.chunks[ci].buffer, static_cast<uint32_t>(j - i), g_copy_tmp.data() + i);
            i = j;
        }
    }
    if (!staged.empty()) {   // [nvn] mirror_cpu_snapshot: the runs read at replay
        if (!barrier_done) {
            memory_barrier(f.cb);
            barrier_done = true;
        }
        for (const Staged& st : staged) {
            const VkBufferCopy c{st.soff, st.doff, st.len};
            vkCmdCopyBuffer(f.cb, st.src, st.dst, 1, &c);
        }
    }
    if (barrier_done) {
        VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
        VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &b;
        vkCmdPipelineBarrier2(f.cb, &di);
        if (gpass_on()) gpass_stamp(f, "mirror", 0);      // GPU pass profiler: the copies of this submission
    }
}

void mirror_destroy(PoolGpu* p) {
    Mirror* m = p->mirror;
    if (!m) return;
    p->mirror = nullptr;
    out_unregister(m);
    std::erase_if(g_cap_nowb, [m](const CapWrite& w) { return w.m == m; });
    std::erase_if(g_cap_wr, [m](const CapWrite& w) { return w.m == m; });   // the address may be a new mirror's soon
    std::erase_if(g_cap_was, [m](const CapWas& w) { return w.m == m; });
    std::erase_if(g_cap_left, [m](const CapLeft& l) { return l.m == m; });
    std::erase_if(g_shapes, [m](const ShapeRange& s) { return s.m == m; });
    wb_forget(m);
    std::unique_lock<std::mutex> cap_lk(g_cap_mu);
    g_mirrors.erase(std::remove(g_mirrors.begin(), g_mirrors.end(), m), g_mirrors.end());
    if (m->ww) mem::ww::region_destroy(m->ww);
    m->ww = nullptr;
    cap_lk.unlock();
    const bool spread = !g_pool_shutting_down && active();
    for (size_t ci = 0; ci < m->chunks.size(); ++ci) {
        gfx::Buffer& c = m->chunks[ci];
        if (c.buffer) {
            forget_buffer_views(c.buffer);     // compute texel buffers bound to the copy
            if (ci >= m->chunk_host.size() || !m->chunk_host[ci])
                g_mirror_bytes -= std::min<uint64_t>(g_mirror_bytes, c.size);
            if (spread) {
                gfx::Buffer moved = c;
                c = gfx::Buffer{};
                defer_destroy([moved]() mutable { device().destroy_buffer(moved); });
            } else {
                device().destroy_buffer(c);
            }
        }
    }
    for (CapSpan& s : m->spans) {
        g_mirror_bytes -= std::min<uint64_t>(g_mirror_bytes, s.buf.size);
        forget_buffer_views(s.buf.buffer);
        if (spread) defer_destroy([moved = s.buf]() mutable { device().destroy_buffer(moved); });
        else device().destroy_buffer(s.buf);
    }
    g_st_live_bytes.store(static_cast<int64_t>(g_mirror_bytes), std::memory_order_relaxed);
    delete m;
}


// ---- compute out: results of direct compute bindings held in the copy (nvn_gpu_internal.h) ---------------------------------------
// The copy-back of compute results to the pool streamed ~0.8 GB/s over PCIe, while most results are only read by later GPU work. With
// [nvn] compute_out_lazy (default on) a result stays in the copy after its submission: its pages are marked newer-in-the-copy (gpu_new)
// and guarded (PAGE_NOACCESS, mem::ww::guard). Draws bind the copy for them (resolve_read); a GPU reader of the pool gets them copied back
// first, in queue order (out_flush, called by the replay before such a command); the CPU's first touch of a guarded page faults, and the
// handler waits for the submission that wrote the result and copies it back on its own small submission (out_fetch, also called for
// nvnMemoryPool/BufferInvalidateMappedRange). A page the CPU read once (cpu_read) has its later results copied back at the end of their
// submission, as before, so a result the game reads every frame costs one wait, not one per frame.
namespace {

struct OutEntry {
    uint64_t addr = 0;
    VkDeviceSize size = 0;
    Mirror* m = nullptr;
    uint64_t first = 0, last = 0;       // pool pages it touches
    VkBuffer mbuf = VK_NULL_HANDLE;     // its place in the copy
    VkDeviceSize moff = 0;
    VkBuffer hbuf = VK_NULL_HANDLE;     // its place in the pool's own buffer
    VkDeviceSize hoff = 0;
    bool pending = false;               // written by the submission being recorded
    bool guarded = false;               // its pages are guarded
    uint64_t serial = 0;                // the submission whose result the copy holds (0: only the one being recorded)
    uint64_t flushed = 0;               // a copy-back is recorded in this submission: the guard goes when it completes
    bool over = false;                  // copied back, and then the GPU wrote these pages in the pool: the copy is behind it
};

std::mutex g_out_mu;                    // g_out, g_out_mirrors; never held while touching guest memory
std::vector<OutEntry> g_out;
std::vector<Mirror*> g_out_mirrors;
std::atomic<size_t> g_out_n{0};
std::atomic<uint64_t> g_out_lo{UINT64_MAX}, g_out_hi{0};   // address bounds of the entries (render thread; a quick filter)
// Bumped (under g_out_mu, before it is released) by every function that adds, removes or re-flags entries: out_overlaps rebuilds its
// index when it moved (read without the lock).
std::atomic<uint64_t> g_out_gen{0};
struct OutChanged { ~OutChanged() { ++g_out_gen; } };
// out_add's growth of the live entries, by the generation it made (out_clear_since). Every other change of g_out keeps or drops live
// entries (copy-backs, retirement, fetches, the end of a submission), so a range clear at some generation stays clear until a range
// logged here after it overlaps it. Render thread (out_add's callers), under g_out_mu.
struct OutGrow { uint64_t gen, lo, hi; };
constexpr size_t kOutGrowLog = 256;
OutGrow g_out_grow[kOutGrowLog];
uint64_t g_out_grow_n = 0;
void out_grew(uint64_t addr, uint64_t size) {
    g_out_grow[g_out_grow_n++ % kOutGrowLog] = {g_out_gen.load(std::memory_order_relaxed), addr & ~(kPageBytes - 1),
                                                (addr + size + kPageBytes - 1) & ~(kPageBytes - 1)};
}

// statistics (bytes and counts; the 10 s line)
std::atomic<uint64_t> g_ob_end{0}, g_ob_gpu{0}, g_ob_fault{0}, g_ob_inval{0};
std::atomic<uint64_t> g_why_bytes[kOutWhyCount], g_why_n[kOutWhyCount];   // GPU-reader copy-backs by reason
std::atomic<uint64_t> g_on_fault{0}, g_on_inval{0}, g_on_deferred{0}, g_on_eager_read{0}, g_on_eager_noguard{0}, g_on_gpu_flush{0};

// A word (64 pages) at a time: page by page, one locked RMW each, it was ~6 % of the render thread in Dagsion crowds (out_add on every
// draw binding a storage buffer of hundreds of pages). A word already in the wanted state is left alone (no RMW, no cache-line write).
void bits_set(std::atomic<uint64_t>* bm, uint64_t first, uint64_t last, bool on) {
    if (first > last) return;
    for (uint64_t w = first >> 6, wl = last >> 6; w <= wl; ++w) {
        const uint64_t lo = w == (first >> 6) ? (first & 63) : 0, hi = w == wl ? (last & 63) : 63;
        const uint64_t mask = (hi == 63 ? ~uint64_t{0} : ((uint64_t{1} << (hi + 1)) - 1)) & ~((uint64_t{1} << lo) - 1);
        const uint64_t cur = bm[w].load(std::memory_order_acquire);
        if (on) {
            if ((cur & mask) != mask) bm[w].fetch_or(mask, std::memory_order_acq_rel);
        } else {
            if (cur & mask) bm[w].fetch_and(~mask, std::memory_order_acq_rel);
        }
    }
}
bool bits_any(const std::atomic<uint64_t>* bm, uint64_t first, uint64_t last) {
    if (first > last) return false;
    for (uint64_t w = first >> 6, wl = last >> 6; w <= wl; ++w) {
        const uint64_t lo = w == (first >> 6) ? (first & 63) : 0, hi = w == wl ? (last & 63) : 63;
        const uint64_t mask = (hi == 63 ? ~uint64_t{0} : ((uint64_t{1} << (hi + 1)) - 1)) & ~((uint64_t{1} << lo) - 1);
        if (bm[w].load(std::memory_order_acquire) & mask) return true;
    }
    return false;
}

void out_register(Mirror* m) {
    std::lock_guard<std::mutex> lk(g_out_mu);
    g_out_mirrors.push_back(m);
    static std::once_flag once;
    std::call_once(once, [] { mem::ww::set_guard_handler([](uint64_t addr) { out_fetch(addr, kPageBytes, true); }); });
}

// every page current in the copy, or newer there (a GPU result) and armed: the CPU has not written it since. 64 pages at a time: page by page
// it was a third of the render thread in Dagsion (notes/pacing.md)
bool new_servable(const Mirror& m, uint64_t first, uint64_t last) {
    return mem::ww::all_valid_or_armed(m.ww, first, last - first + 1, m.gpu_new.get());
}

bool overlaps(const OutEntry& e, uint64_t lo, uint64_t hi) {      // page granular: [lo, hi) of addresses
    const uint64_t a0 = e.addr & ~(kPageBytes - 1), a1 = (e.addr + e.size + kPageBytes - 1) & ~(kPageBytes - 1);
    return a0 < hi && lo < a1;
}

// After entries of m covering [first, last] were removed or changed (lock held): pages no entry covers any more are not newer in the
// copy; pages no guarded entry covers lose their guard.
void settle(Mirror* m, uint64_t first, uint64_t last) {
    const uint64_t n = last - first + 1;
    std::vector<uint8_t> cov(static_cast<size_t>(n), 0);     // 1: some entry, 2: some guarded entry
    for (const OutEntry& e : g_out) {
        if (e.m != m || e.last < first || e.first > last) continue;
        const uint64_t a = std::max(e.first, first), b = std::min(e.last, last);
        for (uint64_t p = a; p <= b; ++p) cov[static_cast<size_t>(p - first)] |= static_cast<uint8_t>(1 | (e.guarded ? 2 : 0));
    }
    for (uint64_t p = first; p <= last;) {
        const uint8_t c = cov[static_cast<size_t>(p - first)];
        if (c & 2) { ++p; continue; }
        if (!(c & 1)) bits_set(m->gpu_new.get(), p, p, false);
        uint64_t q = p + 1;
        while (q <= last && !(cov[static_cast<size_t>(q - first)] & 2)) {
            if (!(cov[static_cast<size_t>(q - first)] & 1)) bits_set(m->gpu_new.get(), q, q, false);
            ++q;
        }
        mem::ww::unguard(m->ww, p, q - p);
        p = q;
    }
}

void recompute_bounds() {
    uint64_t lo = UINT64_MAX, hi = 0;
    for (const OutEntry& e : g_out) { lo = std::min(lo, e.addr); hi = std::max(hi, e.addr + e.size); }
    g_out_lo.store(lo, std::memory_order_relaxed);
    g_out_hi.store(hi, std::memory_order_relaxed);
    g_out_n.store(g_out.size(), std::memory_order_release);
}

// Some entry may be copied back and still listed (flushed): only those can be written over in the pool (out_written_over).
std::atomic<bool> g_out_flushed{false};

// The GPU writes [addr, addr + size) of the pool: a result copied back there before is no longer what the copy holds.
void out_written_over(uint64_t addr, uint64_t size) {
    if (!g_out_flushed.load(std::memory_order_relaxed)) return;
    const uint64_t lo = addr & ~(kPageBytes - 1), hi = (addr + size + kPageBytes - 1) & ~(kPageBytes - 1);
    std::lock_guard<std::mutex> lk(g_out_mu);
    bool any = false;
    for (OutEntry& e : g_out) {
        if (!e.flushed || e.pending) continue;
        any = true;
        if (e.over || !overlaps(e, lo, hi)) continue;
        e.over = true;
        ++g_out_gen;
    }
    if (!any) { g_out_flushed.store(false, std::memory_order_relaxed); return; }
    for (Mirror* m : g_out_mirrors) {
        const uint64_t base = reinterpret_cast<uint64_t>(m->pg->base), end = base + m->npages * kPageBytes;
        if (hi <= base || lo >= end) continue;
        const uint64_t first = (std::max(lo, base) - base) / kPageBytes, last = (std::min(hi, end) - 1 - base) / kPageBytes;
        // a page that also has a live result stays newer in the copy: its flush comes before any reader of the pool
        for (uint64_t p = first; p <= last; ++p) {
            bool live = false;
            for (const OutEntry& e : g_out) live |= e.m == m && e.first <= p && p <= e.last && (!e.flushed || e.pending);
            if (!live) bits_set(m->gpu_new.get(), p, p, false);
        }
    }
}

void copy_barrier_in(VkCommandBuffer cb) { memory_barrier(cb); }   // the writes of the results (and anything earlier) before the copies

void copy_barrier_host(VkCommandBuffer cb) {                         // the copies before everything after, the host's reads included
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
}

// Its place in the pool is memory of our own (nvn_pool_standin.h). Such a result goes back at the end of its submission and is never held: that
// memory is brought up to date from the pool before it is written, which behind a guard would wait for the thread that does it.
bool in_standin(const OutEntry& e) {
    if (!e.m || !e.m->pg) return false;
    const auto is = [&](const PoolChunk& c) { return c.standin && c.buffer == e.hbuf; };
    return std::any_of(e.m->pg->chunks.begin(), e.m->pg->chunks.end(), is) || std::any_of(e.m->pg->spans.begin(), e.m->pg->spans.end(), is);
}

uint64_t record_copies(VkCommandBuffer cb, const std::vector<size_t>& idx) {
    if (idx.empty()) return 0;
    copy_barrier_in(cb);
    uint64_t bytes = 0;
    for (size_t i : idx) {
        const OutEntry& e = g_out[i];
        VkBufferCopy c = {e.moff, e.hoff, e.size};
        if (in_standin(e)) mirror_src_used(*e.m, e.addr - reinterpret_cast<uint64_t>(e.m->pg->base), e.size);
        vkCmdCopyBuffer(cb, e.mbuf, e.hbuf, 1, &c);
        bytes += e.size;
    }
    copy_barrier_host(cb);
    return bytes;
}

// Removes the entries at idx (ascending or not) and settles their pages. Lock held.
void remove_entries(std::vector<size_t> idx) {
    if (idx.empty()) return;
    std::sort(idx.begin(), idx.end());
    struct Span { Mirror* m; uint64_t first, last; };
    std::vector<Span> spans;
    for (size_t k = idx.size(); k-- > 0;) {
        const OutEntry& e = g_out[idx[k]];
        spans.push_back({e.m, e.first, e.last});
        g_out.erase(g_out.begin() + static_cast<std::ptrdiff_t>(idx[k]));
    }
    for (const Span& s : spans) settle(s.m, s.first, s.last);
    recompute_bounds();
}

uint64_t page_size_kb(uint64_t bytes) { return bytes >> 10; }

}  // namespace

bool out_lazy() {
    static const bool on = config_get_bool("nvn", "compute_out_lazy", true);
    return on;
}

bool out_any() { return g_out_n.load(std::memory_order_acquire) != 0; }

uint64_t out_bytes_total() {
    return g_ob_end.load(std::memory_order_relaxed) + g_ob_gpu.load(std::memory_order_relaxed) + g_ob_fault.load(std::memory_order_relaxed) +
           g_ob_inval.load(std::memory_order_relaxed);
}

bool out_add(uint64_t addr, VkDeviceSize size, VkBuffer mbuf, VkDeviceSize moff, const BufRef& host) {
    if (!size || !host.ok) return false;
    const PoolHit hit = pool_lookup(addr);
    Mirror* m = hit.pool && hit.pool->gpu ? hit.pool->gpu->mirror : nullptr;
    std::lock_guard<std::mutex> lk(g_out_mu);
    // Entries are unique by (addr, size, m) (only this function adds them), so a remembered index that still matches is the entry the walk
    // would find. Draws add the same ranges again and again; the walk over ~160 entries was ~3 % of the render thread (notes/rt.md).
    static size_t recent[64];                                            // direct mapped by the range
    static bool recent_init = false;
    if (!recent_init) { std::fill(std::begin(recent), std::end(recent), SIZE_MAX); recent_init = true; }
    size_t& memo = recent[((addr >> 8) ^ (size * 0x9e3779b97f4a7c15ull >> 40)) % 64];
    auto again = [&](OutEntry& e) {
        if (e.flushed && !e.pending) { ++g_out_gen; out_grew(e.addr, e.size); }   // live again (out_overlaps); a result written again changes nothing there
        e.pending = true;
        e.over = false;
        e.mbuf = mbuf; e.moff = moff; e.hbuf = host.buffer; e.hoff = host.offset;
        if (m) bits_set(m->gpu_new.get(), e.first, e.last, true);        // a copy-back recorded earlier in this submission cleared them
        return true;
    };
    if (memo < g_out.size() && g_out[memo].addr == addr && g_out[memo].size == size && g_out[memo].m == m) return again(g_out[memo]);
    for (size_t i = 0; i < g_out.size(); ++i) {
        OutEntry& e = g_out[i];
        if (e.addr == addr && e.size == size && e.m == m) {
            memo = i;
            return again(e);
        }
    }
    OutEntry e;
    e.addr = addr; e.size = size; e.m = m;
    e.mbuf = mbuf; e.moff = moff; e.hbuf = host.buffer; e.hoff = host.offset;
    e.pending = true;
    if (m) {
        const uint64_t base = reinterpret_cast<uint64_t>(m->pg->base);
        e.first = (addr - base) / kPageBytes;
        e.last = std::min<uint64_t>((addr + size - 1 - base) / kPageBytes, m->npages - 1);
        bits_set(m->gpu_new.get(), e.first, e.last, true);
    }
    g_out.push_back(e);
    memo = g_out.size() - 1;
    ++g_out_gen;
    out_grew(addr, size);
    g_out_lo.store(std::min(g_out_lo.load(std::memory_order_relaxed), addr), std::memory_order_relaxed);
    g_out_hi.store(std::max(g_out_hi.load(std::memory_order_relaxed), addr + size), std::memory_order_relaxed);
    g_out_n.store(g_out.size(), std::memory_order_release);
    return false;
}

bool out_exact(uint64_t addr, VkDeviceSize size, VkBuffer* buf, VkDeviceSize* off) {
    if (!out_any()) return false;
    std::lock_guard<std::mutex> lk(g_out_mu);
    for (const OutEntry& e : g_out)
        if (e.addr == addr && e.size == size && e.mbuf && !e.over) {
            // a copy-back recorded in this submission (flushed) leaves the copy as current as the pool: still the right place, until the GPU
            // writes there in the pool (over)
            *buf = e.mbuf;
            *off = e.moff;
            return true;
        }
    return false;
}

bool out_overlaps(uint64_t addr, uint64_t size) {
    if (!out_any() || !size) return false;
    const uint64_t lo = addr & ~(kPageBytes - 1), hi = size >= UINT64_MAX - addr ? UINT64_MAX : (addr + size + kPageBytes - 1) & ~(kPageBytes - 1);
    if (hi <= (g_out_lo.load(std::memory_order_relaxed) & ~(kPageBytes - 1)) || lo >= g_out_hi.load(std::memory_order_relaxed) + kPageBytes) return false;
    // The live entries (not copied back, or written again) as page ranges sorted by start, with the running maximum of their ends: a binary
    // search instead of a walk over every held result for every buffer a draw binds (the walk was 15 % of the render thread in Dagsion
    // with about 160 results held, notes/pacing.md). Rebuilt when g_out_gen moved. The index is per thread and searched without the lock
    // (the lock on every query was ~3 % of the render thread, notes/perf.md); a change right after the check is the same as one right after
    // the lock was released.
    thread_local uint64_t gen = ~0ull;
    thread_local std::vector<uint64_t> a0, a1max;
    thread_local std::vector<std::pair<uint64_t, uint64_t>> iv;
    // The live pages hashed into 2^15 bits: a query of a few pages whose bits are all clear holds no result (the common answer; rt agent,
    // notes/rt.md). Empty when the live entries span too many pages to say anything.
    constexpr size_t kBloomWords = 512;
    constexpr uint64_t kBloomMaxPages = 8192;
    thread_local std::vector<uint64_t> bloom;
    auto bloom_bit = [](uint64_t page_addr) { return static_cast<size_t>(((page_addr >> 12) * 0x9e3779b97f4a7c15ull) >> 49); };
    if (gen != g_out_gen.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lk(g_out_mu);
        iv.clear();
        for (const OutEntry& e : g_out)
            if (!e.flushed || e.pending) iv.emplace_back(e.addr & ~(kPageBytes - 1), (e.addr + e.size + kPageBytes - 1) & ~(kPageBytes - 1));
        std::sort(iv.begin(), iv.end());
        a0.resize(iv.size());
        a1max.resize(iv.size());
        uint64_t m = 0;
        for (size_t i = 0; i < iv.size(); ++i) {
            a0[i] = iv[i].first;
            m = std::max(m, iv[i].second);
            a1max[i] = m;
        }
        bloom.assign(kBloomWords, 0);
        uint64_t pages = 0;
        for (const auto& r : iv) {
            pages += (r.second - r.first) / kPageBytes;
            if (pages > kBloomMaxPages) { bloom.clear(); break; }
            for (uint64_t pa = r.first; pa < r.second; pa += kPageBytes) {
                const size_t h = bloom_bit(pa);
                bloom[h >> 6] |= uint64_t{1} << (h & 63);
            }
        }
        gen = g_out_gen.load(std::memory_order_relaxed);
    }
    if (!bloom.empty() && hi - lo <= 16 * kPageBytes) {
        bool any = false;
        for (uint64_t pa = lo; pa < hi && !any; pa += kPageBytes) {
            const size_t h = bloom_bit(pa);
            any = (bloom[h >> 6] >> (h & 63)) & 1;
        }
        if (!any) return false;
    }
    const size_t k = static_cast<size_t>(std::lower_bound(a0.begin(), a0.end(), hi) - a0.begin());   // the entries that start below hi
    return k > 0 && a1max[k - 1] > lo;
}

uint64_t out_gen() { return g_out_gen.load(std::memory_order_acquire); }

bool out_clear_since(uint64_t addr, uint64_t size, uint64_t gen) {
    const uint64_t lo = addr & ~(kPageBytes - 1), hi = (addr + size + kPageBytes - 1) & ~(kPageBytes - 1);
    std::lock_guard<std::mutex> lk(g_out_mu);
    const uint64_t n = g_out_grow_n;
    for (uint64_t k = 0; k < n; ++k) {
        if (k >= kOutGrowLog) return false;                  // the log does not reach back that far
        const OutGrow& g = g_out_grow[(n - 1 - k) % kOutGrowLog];
        if (g.gen <= gen) return true;                       // every growth after `gen` was looked at
        if (g.lo < hi && lo < g.hi) return false;
    }
    return true;
}

bool out_servable(uint64_t addr, uint64_t size) {
    if (!out_lazy() || !g_mirror_on || !size) return false;
    MemoryPool* mp = nullptr;
    PoolGpu* pg = nullptr;
    uint64_t poff = 0;
    const BufRef r = resolve_in_pool(addr, size, &mp, &pg, &poff);
    if (!r.ok || !pg || !pg->mirror) return false;
    const Mirror& m = *pg->mirror;
    const uint64_t first = poff / kPageBytes, last = (poff + size - 1) / kPageBytes;
    const uint64_t chunk_pages = granule_bytes() / kPageBytes;
    if (last >= m.npages || last - first + 1 > kMaxBindPages || first / chunk_pages != last / chunk_pages) return false;
    if (!m.chunks[static_cast<size_t>(first / chunk_pages)].buffer) return false;
    return range_valid(m, first, last - first + 1) || new_servable(m, first, last);
}

uint64_t out_flush(VkCommandBuffer cb, uint64_t addr, uint64_t size, int why) {
    if (!out_any()) return 0;
    const uint64_t lo = size == UINT64_MAX ? 0 : addr & ~(kPageBytes - 1);
    const uint64_t hi = size == UINT64_MAX || size >= UINT64_MAX - addr ? UINT64_MAX : (addr + size + kPageBytes - 1) & ~(kPageBytes - 1);
    const uint64_t cur = current_serial();
    std::vector<std::pair<uint64_t, uint64_t>> rearm;     // results copied back in queue order: tracked again (mirror_span_written)
    uint64_t bytes = 0;
    {
        std::lock_guard<std::mutex> lk(g_out_mu);
        const OutChanged changed;
        std::vector<size_t> idx, gone;
        for (size_t i = 0; i < g_out.size(); ++i) {
            const OutEntry& e = g_out[i];
            if (e.flushed && !e.pending) continue;          // copied back already in this submission, nothing newer since
            if (overlaps(e, lo, hi)) idx.push_back(i);
        }
        if (idx.empty()) return 0;
        bytes = record_copies(cb, idx);
        for (size_t i : idx) {
            OutEntry& e = g_out[i];
            if (e.guarded) {                                // the CPU may still read old bytes until the copy has run: guarded until then;
                e.pending = false;                          // the copy stays as current as the pool for it (gpu_new kept until retired)
                e.flushed = cur;
                g_out_flushed.store(true, std::memory_order_relaxed);
            } else {
                rearm.emplace_back(e.addr, e.size);
                gone.push_back(i);
            }
        }
        remove_entries(gone);
    }
    for (const auto& r : rearm) mirror_span_written(r.first, r.second);
    (why == kOutSubmitEnd ? g_ob_end : g_ob_gpu).fetch_add(bytes, std::memory_order_relaxed);
    if (why != kOutSubmitEnd) g_on_gpu_flush.fetch_add(1, std::memory_order_relaxed);
    const int w = why >= 0 && why < kOutWhyCount ? why : kOutGpuReader;
    g_why_bytes[w].fetch_add(bytes, std::memory_order_relaxed);
    g_why_n[w].fetch_add(1, std::memory_order_relaxed);
    return bytes;
}

void out_end_submit(VkCommandBuffer cb, uint64_t serial) {
    if (!out_any()) return;
    std::vector<std::pair<uint64_t, uint64_t>> rearm;
    {
        std::lock_guard<std::mutex> lk(g_out_mu);
        const OutChanged changed;
        std::vector<size_t> eager, gone;
        for (size_t i = 0; i < g_out.size(); ++i) {
            OutEntry& e = g_out[i];
            if (!e.pending) continue;
            bool hold = out_lazy() && e.m && e.m->ww && !in_standin(e);
            if (hold && bits_any(e.m->cpu_read.get(), e.first, e.last)) { hold = false; g_on_eager_read.fetch_add(1, std::memory_order_relaxed); }
            else if (hold && !e.guarded && !mem::ww::guard(e.m->ww, e.first, e.last - e.first + 1)) { hold = false; g_on_eager_noguard.fetch_add(1, std::memory_order_relaxed); }
            if (hold) {
                e.guarded = true;
                e.pending = false;
                e.serial = serial;
                e.flushed = 0;
                g_on_deferred.fetch_add(1, std::memory_order_relaxed);
            } else {
                eager.push_back(i);
            }
        }
        const uint64_t bytes = record_copies(cb, eager);
        g_ob_end.fetch_add(bytes, std::memory_order_relaxed);
        for (size_t i : eager) {
            OutEntry& e = g_out[i];
            e.pending = false;
            if (e.guarded) { e.flushed = serial; e.serial = serial; g_out_flushed.store(true, std::memory_order_relaxed); }   // guarded from before: the guard goes when this submission is done
            else { rearm.emplace_back(e.addr, e.size); gone.push_back(i); }
        }
        remove_entries(gone);
    }
    for (const auto& r : rearm) mirror_span_written(r.first, r.second);
}

void out_retire() {
    if (!out_any()) return;
    const uint64_t done = poll_completed();
    std::vector<std::pair<uint64_t, uint64_t>> rearm;
    {
        std::lock_guard<std::mutex> lk(g_out_mu);
        const OutChanged changed;
        std::vector<size_t> gone;
        for (size_t i = 0; i < g_out.size(); ++i) {
            OutEntry& e = g_out[i];
            if (!e.flushed || e.pending || e.flushed > done) continue;
            e.guarded = false;
            if (!e.over) rearm.emplace_back(e.addr, e.size);
            gone.push_back(i);
        }
        remove_entries(gone);
    }
    for (const auto& r : rearm) mirror_span_written(r.first, r.second);
}

void out_fetch(uint64_t addr, uint64_t size, bool by_fault) {
    if (!size || (!by_fault && !out_lazy())) return;
    const uint64_t lo = addr & ~(kPageBytes - 1), hi = (addr + size + kPageBytes - 1) & ~(kPageBytes - 1);
    std::unique_lock<std::mutex> lk(g_out_mu);
    const OutChanged changed;
    // later results in these pages go back at the end of their submission
    for (Mirror* m : g_out_mirrors) {
        const uint64_t base = reinterpret_cast<uint64_t>(m->pg->base), end = base + m->npages * kPageBytes;
        if (hi <= base || lo >= end) continue;
        bits_set(m->cpu_read.get(), (std::max(lo, base) - base) / kPageBytes, (std::min(hi, end) - 1 - base) / kPageBytes, true);
    }
    for (int waits = 0;; ) {
        // rebuilt after every wait: entries may have changed or gone while the lock was free
        std::vector<size_t> idx, copy;
        uint64_t need = 0;
        const bool rt = on_render_thread();
        const uint64_t cur = rt ? current_serial() : 0;
        for (size_t i = 0; i < g_out.size(); ++i) {
            const OutEntry& e = g_out[i];
            if (!overlaps(e, lo, hi) || !(e.guarded || e.serial)) continue;   // only in the submission being recorded: it goes back at its end
            idx.push_back(i);
            // a copy-back is recorded already (flushed): once that submission is done the pool is current, and later pool writes there
            // (a clear, a copy, an update) must not be overwritten with the held result. Only when this thread is the one recording it
            // (the render thread) can it not wait: then the result is copied now, before those later writes run.
            if (e.flushed && !e.pending && !(rt && e.flushed >= cur)) need = std::max(need, e.flushed);
            else { copy.push_back(i); need = std::max(need, e.serial); }
        }
        if (idx.empty()) return;
        if (need && !serial_done(need) && !(rt && need >= cur) && waits < 8) {
            lk.unlock();
            if (!wait_serial(need, 5ull * 1000 * 1000 * 1000)) NXLOG_W(kTag, "compute out: waited 5 s for submission %llu to read its result", static_cast<unsigned long long>(need));
            lk.lock();
            ++waits;
            continue;
        }
        uint64_t bytes = 0;
        if (!copy.empty()) device().submit_once([&](VkCommandBuffer cb) { bytes = record_copies(cb, copy); });
        (by_fault ? g_ob_fault : g_ob_inval).fetch_add(bytes, std::memory_order_relaxed);
        (by_fault ? g_on_fault : g_on_inval).fetch_add(1, std::memory_order_relaxed);
        std::vector<size_t> gone;
        struct Span { Mirror* m; uint64_t first, last; };
        std::vector<Span> spans;
        for (size_t i : idx) {
            OutEntry& e = g_out[i];
            if (e.pending) {                               // written again by the submission being recorded: it stays out, unguarded
                e.guarded = false;
                e.flushed = 0;
                e.serial = 0;
                if (e.m) spans.push_back({e.m, e.first, e.last});
            } else {
                gone.push_back(i);
            }
        }
        for (const Span& s : spans) settle(s.m, s.first, s.last);
        remove_entries(gone);
        return;
    }
}

void out_unregister(Mirror* m) {
    std::lock_guard<std::mutex> lk(g_out_mu);
    const OutChanged changed;
    g_out_mirrors.erase(std::remove(g_out_mirrors.begin(), g_out_mirrors.end(), m), g_out_mirrors.end());
    // the pool is going away: its held results with it (the region's destruction makes every page writable again)
    g_out.erase(std::remove_if(g_out.begin(), g_out.end(), [m](const OutEntry& e) { return e.m == m; }), g_out.end());
    recompute_bounds();
}

void out_reset() {
    std::lock_guard<std::mutex> lk(g_out_mu);
    const OutChanged changed;
    std::vector<size_t> all(g_out.size());
    for (size_t i = 0; i < all.size(); ++i) { all[i] = i; g_out[i].guarded = false; }
    remove_entries(all);
}

// One line every 10 s: what went back to game memory and why, and what the copies hold.
void out_log() {
    static auto last = std::chrono::steady_clock::now();
    static uint64_t p_end = 0, p_gpu = 0, p_fault = 0, p_inval = 0, pn_fault = 0, pn_inval = 0, pn_def = 0, pn_read = 0, pn_ng = 0, pn_gf = 0, p_gfaults = 0;
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - last).count();
    if (secs < 10.0) return;
    last = now;
    const uint64_t end = g_ob_end.load(), gpu = g_ob_gpu.load(), fault = g_ob_fault.load(), inval = g_ob_inval.load();
    const uint64_t nf = g_on_fault.load(), ni = g_on_inval.load(), nd = g_on_deferred.load(), nr = g_on_eager_read.load(), ng = g_on_eager_noguard.load(),
                   ngf = g_on_gpu_flush.load(), gfaults = mem::ww::guard_faults();
    const uint64_t total = (end - p_end) + (gpu - p_gpu) + (fault - p_fault) + (inval - p_inval);
    size_t held = 0;
    uint64_t held_bytes = 0;
    {
        std::lock_guard<std::mutex> lk(g_out_mu);
        for (const OutEntry& e : g_out)
            if (e.guarded && !e.flushed) { ++held; held_bytes += e.size; }
    }
    NXLOG_I(kTag, "compute out (%s): copied back %.0f KB/s over %.1f s (end of submission %llu KiB, for GPU readers %llu KiB in %llu flushes, on demand: "
            "CPU touches %llu KiB in %llu copies, invalidates %llu KiB in %llu copies; guard faults %llu); held in the copy %zu results, %llu KiB "
            "(held %llu, sent back at once %llu: CPU-read pages, %llu: not guardable)",
            out_lazy() ? "lazy" : "always", total / 1000.0 / secs, secs, (unsigned long long)page_size_kb(end - p_end), (unsigned long long)page_size_kb(gpu - p_gpu),
            (unsigned long long)(ngf - pn_gf), (unsigned long long)page_size_kb(fault - p_fault), (unsigned long long)(nf - pn_fault),
            (unsigned long long)page_size_kb(inval - p_inval), (unsigned long long)(ni - pn_inval), (unsigned long long)(gfaults - p_gfaults), held,
            (unsigned long long)(held_bytes >> 10), (unsigned long long)(nd - pn_def), (unsigned long long)(nr - pn_read), (unsigned long long)(ng - pn_ng));
    static uint64_t pw_b[kOutWhyCount] = {}, pw_n[kOutWhyCount] = {};
    static const char* const kWhyName[kOutWhyCount] = {"reader", "submit end", "copies off", "dispatch", "draw vertex/index/uniform", "draw storage/xfb",
                                                       "indirect", "buffer write", "buffer read", "texture upload", "event", "other"};
    std::string why;
    for (int w = 0; w < kOutWhyCount; ++w) {
        const uint64_t b = g_why_bytes[w].load(), n = g_why_n[w].load();
        if (b != pw_b[w] || n != pw_n[w]) {
            char t[96];
            snprintf(t, sizeof t, "%s%s %llu KiB/%llu", why.empty() ? "" : ", ", kWhyName[w], (unsigned long long)((b - pw_b[w]) >> 10), (unsigned long long)(n - pw_n[w]));
            why += t;
        }
        pw_b[w] = b; pw_n[w] = n;
    }
    if (!why.empty()) NXLOG_I(kTag, "compute out: copy-backs by reason (KiB/flushes over %.1f s): %s", secs, why.c_str());
    p_end = end; p_gpu = gpu; p_fault = fault; p_inval = inval; pn_fault = nf; pn_inval = ni; pn_def = nd; pn_read = nr; pn_ng = ng; pn_gf = ngf; p_gfaults = gfaults;
}

VramLiveInfo vram_live_info_impl() {
    VramLiveInfo out;
    if (!counters_if()) return out;
    const gfx::Device& dev = device();
    out.pool_copy_mb = static_cast<uint64_t>(std::max<int64_t>(0, g_st_live_bytes.load(std::memory_order_relaxed))) >> 20;
    out.pool_cap_mb = mirror_cap_bytes() >> 20;
    out.capture_on = mirror_capture_on();
    if (VkPhysicalDevice pd = dev.physical()) {
        if (dev.features().memory_budget) {
            VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
            VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
            props.pNext = &budget;
            vkGetPhysicalDeviceMemoryProperties2(pd, &props);
            uint64_t total = 0, used = 0;
            for (uint32_t i = 0; i < props.memoryProperties.memoryHeapCount; ++i) {
                if (props.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                    total += props.memoryProperties.memoryHeaps[i].size;
                    used += budget.heapUsage[i];
                }
            }
            if (total > 0) {
                out.vram_total_mb = total >> 20;
                out.vram_used_mb = used >> 20;
                out.budget_live = true;
            }
        }
        if (out.vram_total_mb == 0) {
            out.vram_total_mb = dev.gpu().vram_bytes >> 20;
        }
    }
    return out;
}

void vram_log_periodic() {
    if (!counters_if()) return;
    static std::atomic<int64_t> next_log_ns{0};
    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    int64_t due = next_log_ns.load(std::memory_order_relaxed);
    if (due == 0) {
        // First report 30 s after first present (after startup allocations settle), then every 15 s (was 60 s: too coarse to see
        // video memory fill up before a freeze).
        int64_t expected = 0;
        next_log_ns.compare_exchange_strong(expected, now_ns + 30'000'000'000LL, std::memory_order_relaxed);
        return;
    }
    if (now_ns < due) return;
    if (!next_log_ns.compare_exchange_strong(due, now_ns + 15'000'000'000LL, std::memory_order_relaxed)) return;
    const VramLiveInfo vi = vram_live_info_impl();
    // The budget (VK_EXT_memory_budget) is what this process may use with the rest of the desktop's video memory taken out: when the
    // usage passes it the driver starts moving allocations to system memory, which reads as a crawl or a freeze in game.
    uint64_t budget_mb = 0;
    const gfx::Device& dev = device();
    if (VkPhysicalDevice pd = dev.physical(); pd && dev.features().memory_budget) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        props.pNext = &budget;
        vkGetPhysicalDeviceMemoryProperties2(pd, &props);
        uint64_t b = 0;
        for (uint32_t i = 0; i < props.memoryProperties.memoryHeapCount; ++i)
            if (props.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) b += budget.heapBudget[i];
        budget_mb = b >> 20;
    }
    const bool tight = budget_mb > 0 && vi.vram_used_mb + 256 >= budget_mb;
    const char* fmt = "vram: %s%llu / %llu MiB, budget %llu MiB%s (pool copies %llu / %llu MiB, capture %s)";
    const char* note = tight ? ": nearly used up, the driver may move memory to system RAM (stutter or freeze); close other GPU apps" : "";
    if (tight)
        NXLOG_W(kTag, fmt, vi.budget_live ? "" : "heap ", static_cast<unsigned long long>(vi.vram_used_mb), static_cast<unsigned long long>(vi.vram_total_mb),
                static_cast<unsigned long long>(budget_mb), note, static_cast<unsigned long long>(vi.pool_copy_mb),
                static_cast<unsigned long long>(vi.pool_cap_mb), vi.capture_on ? "on" : "off");
    else
        NXLOG_I(kTag, fmt, vi.budget_live ? "" : "heap ", static_cast<unsigned long long>(vi.vram_used_mb), static_cast<unsigned long long>(vi.vram_total_mb),
                static_cast<unsigned long long>(budget_mb), note, static_cast<unsigned long long>(vi.pool_copy_mb),
                static_cast<unsigned long long>(vi.pool_cap_mb), vi.capture_on ? "on" : "off");
}

}  // namespace gpu
}  // namespace nxrt::nvn::be

namespace nxrt::nvn {
// The UI's view of the device's video memory (nvn_mirror_cap.h): the same number the capture budget is sized from.
uint64_t mirror_device_vram() { return be::gpu::device_vram_cached(); }

VramLiveInfo vram_live_info() { return be::gpu::vram_live_info_impl(); }
}  // namespace nxrt::nvn

