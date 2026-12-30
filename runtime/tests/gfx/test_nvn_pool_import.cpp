// SPDX-License-Identifier: GPL-3.0-or-later
// Pool import / destruction policy and live Vulkan external-host-memory re-import tests (issues #162, #163).
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cstdlib>
#include <sys/mman.h>
#include "nxrt/win_compat.h"
#endif
#include <algorithm>

#include "nxrt/config.h"
#include "nvn_core.h"
#include "nvn_enums.h"
#include "nvn_gpu.h"
#include "nvn_gpu_internal.h"
#include "nvn_guest_read.h"
#include "nvn_pool_policy.h"
#include "nxrt/gfx.h"
#include "nxrt/memory.h"
#include "test_framework.h"

NXTEST_GROUP(gfx_nvn_pool_import)

using nxrt::gfx::Device;
using nxrt::gfx::DeviceDesc;
using nxrt::gfx::ValidationStats;
using nxrt::nvn::be::MemoryPool;
using nxrt::nvn::be::Ref;
using nxrt::nvn::be::pool_register;
using nxrt::nvn::be::pool_unregister;
namespace gpu = nxrt::nvn::be::gpu;

namespace {

constexpr uint64_t MiB = 1ull << 20;

struct Rig {
    std::unique_ptr<Device> dev;
    uint64_t baseline_allocs = 0;
};

bool bring_up(Rig& r) {
    DeviceDesc dd;
    dd.validation = 1;
    dd.headless = 1;
    std::string err;
    r.dev = Device::create(dd, &err);
    if (!r.dev) {
        std::printf("    device: %s\n", err.c_str());
        return false;
    }
    CHECK(r.dev->validation_enabled());
    r.baseline_allocs = r.dev->memory_stats().allocations;
    if (!gpu::init_for_test(*r.dev, nullptr)) {
        std::printf("    back end did not start\n");
        return false;
    }
    return true;
}

void teardown(Rig& r) {
    if (!r.dev) return;
    gpu::finish();
    gpu::run_on_render_thread([] { gpu::flush_deferred_destroys(); });
    gpu::shutdown_for_test();
    const ValidationStats v = r.dev->validation_stats();
    std::printf("    validation: %llu errors, %llu warnings\n",
                static_cast<unsigned long long>(v.errors), static_cast<unsigned long long>(v.warnings));
    if (!v.first_error.empty()) std::printf("      first error: %s\n", v.first_error.c_str());
    CHECK_EQ(v.errors, 0ull);
    CHECK_EQ(v.warnings, 0ull);
    CHECK_EQ(r.dev->memory_stats().allocations, r.baseline_allocs);
    r.dev.reset();
}

void* alloc_page_aligned(size_t bytes) {
#ifdef _WIN32
    return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void* p = nullptr;
    if (posix_memalign(&p, 4096, bytes) != 0) return nullptr;
    std::memset(p, 0, bytes);
    return p;
#endif
}

void free_page_aligned(void* p) {
    if (!p) return;
#ifdef _WIN32
    VirtualFree(p, 0, MEM_RELEASE);
#else
    std::free(p);
#endif
}

}  // namespace

NXTEST(chunk_unviewed_auto_enables_for_nvidia_and_mirror_capture) {
    // NVIDIA always allows unviewed chunking (even without mirror_capture).
    CHECK(gpu::pool_chunk_unviewed_auto(0x10DE, false));
    CHECK(gpu::pool_chunk_unviewed_auto(0x10DE, true));
    // Non-NVIDIA (AMD 0x1002, Intel 0x8086) enables disjoint unviewed chunking when mirror_capture is active,
    // staying whole-pool when mirror_capture is off.
    CHECK(!gpu::pool_chunk_unviewed_auto(0x1002, false));
    CHECK(gpu::pool_chunk_unviewed_auto(0x1002, true));
    CHECK(!gpu::pool_chunk_unviewed_auto(0x8086, false));
    CHECK(gpu::pool_chunk_unviewed_auto(0x8086, true));
}

NXTEST(span_overlap_guard_blocks_amd_when_chunk_imported) {
    const std::vector<bool> imported = {true, false, false, true};
    auto has_chunk = [&](size_t k) { return k < imported.size() && imported[k]; };
    const uint64_t stride = 32 * MiB;

    // Disjoint AMD span touching chunk 0 (imported) or chunk 3 (imported) must be skipped to avoid -1000072003.
    CHECK(gpu::pool_span_overlaps_disjoint_chunk(false, stride, stride, 0x1002, 0, 2 * stride, imported.size(), has_chunk));
    CHECK(gpu::pool_span_overlaps_disjoint_chunk(false, stride, stride, 0x1002, 2 * stride, 4 * stride, imported.size(), has_chunk));
    // Non-overlapping span across untouched chunks [1, 3) is allowed.
    CHECK(!gpu::pool_span_overlaps_disjoint_chunk(false, stride, stride, 0x1002, stride, 3 * stride, imported.size(), has_chunk));
    // Intel obeys the same disjoint guard.
    CHECK(gpu::pool_span_overlaps_disjoint_chunk(false, stride, stride, 0x8086, 0, 2 * stride, imported.size(), has_chunk));
    // NVIDIA, viewed pools (private section views), and overlapping-chunk mode do not trip the guard.
    CHECK(!gpu::pool_span_overlaps_disjoint_chunk(false, stride, stride, 0x10DE, 0, 2 * stride, imported.size(), has_chunk));
    CHECK(!gpu::pool_span_overlaps_disjoint_chunk(true, stride, stride, 0x1002, 0, 2 * stride, imported.size(), has_chunk));
    CHECK(!gpu::pool_span_overlaps_disjoint_chunk(false, stride + 8 * MiB, stride, 0x1002, 0, 2 * stride, imported.size(), has_chunk));
}

NXTEST(destroy_spread_skips_single_chunk_pool) {
    CHECK(!gpu::pool_destroy_should_spread(false, true, 0, 0));
    CHECK(!gpu::pool_destroy_should_spread(false, true, 1, 0));
    CHECK(!gpu::pool_destroy_should_spread(false, true, 0, 1));
    CHECK(gpu::pool_destroy_should_spread(false, true, 2, 0));
    CHECK(gpu::pool_destroy_should_spread(false, true, 1, 1));
    CHECK(!gpu::pool_destroy_should_spread(true, true, 4, 2));
    CHECK(!gpu::pool_destroy_should_spread(false, false, 4, 2));
}

NXTEST(range_crosses_chunk_detects_disjoint_and_film_boundaries) {
    const uint64_t stride = 32 * MiB;
    const uint64_t overlap = 8 * MiB;
    const uint64_t pool_size = 1024 * MiB;

    // Wholly inside chunk 0 or fitting inside the 8 MiB overlap tail when chunks overlap.
    CHECK(!gpu::pool_range_crosses_chunk(0, 16 * MiB, stride, stride, pool_size));
    CHECK(!gpu::pool_range_crosses_chunk(stride - 4096, 4096, stride, stride, pool_size));
    CHECK(!gpu::pool_range_crosses_chunk(stride - 4 * MiB, 8 * MiB, stride, stride + overlap, pool_size));
    // Longer than the 8 MiB overlap crosses even with overlapping chunks.
    CHECK(gpu::pool_range_crosses_chunk(stride - 4 * MiB, 16 * MiB, stride, stride + overlap, pool_size));

    // Disjoint chunks (clen == stride): crossing the 32 MiB boundary is detected, including XC2's 3840x2160
    // RGBA8 film texture storage at offset 0x0AB5A000 (+0x01FE0000 -> 0x0CB3A000 across 0x0C000000).
    CHECK(gpu::pool_range_crosses_chunk(stride - 4096, 8192, stride, stride, pool_size));
    CHECK(gpu::pool_range_crosses_chunk(0x0AB5A000ull, 0x01FE0000ull, stride, stride, pool_size));
    CHECK(!gpu::pool_range_crosses_chunk(0x0A000000ull, 0x01FE0000ull, stride, stride, pool_size));

    // Zero size, zero stride, or out-of-bounds ranges return false (handled as unresolved elsewhere).
    CHECK(!gpu::pool_range_crosses_chunk(0, 0, stride, stride, pool_size));
    CHECK(!gpu::pool_range_crosses_chunk(0, 4096, 0, 0, pool_size));
    CHECK(!gpu::pool_range_crosses_chunk(pool_size, 4096, stride, stride, pool_size));
    CHECK(!gpu::pool_range_crosses_chunk(pool_size - 4096, 8192, stride, stride, pool_size));
}

NXTEST(flush_deferred_destroys_drains_chained_closures_and_is_noop_off_render_thread) {
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    std::atomic<int> stage1{0};
    std::atomic<int> stage2{0};
    gpu::defer_destroy([&] {
        stage1.fetch_add(1);
        gpu::defer_destroy([&] { stage2.fetch_add(1); });
    });

    // Calling outside the render thread must safely no-op without deadlocking.
    gpu::flush_deferred_destroys();
    CHECK_EQ(stage1.load(), 0);
    CHECK_EQ(stage2.load(), 0);

    // Calling on the render thread drains both the outer closure and the closure it chained.
    gpu::run_on_render_thread([&] { gpu::flush_deferred_destroys(); });
    CHECK_EQ(stage1.load(), 1);
    CHECK_EQ(stage2.load(), 1);
    teardown(r);
}

NXTEST(import_retry_keeps_the_current_recording_alive) {
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    std::atomic<int> released{0};
    int during_recording = -1;
    gpu::run_frame_sync([&](gpu::Frame& f) {
        f.defer([&] { ++released; });
        gpu::defer_destroy([&] { ++released; });
        // The host import retry idles the device before recording has ended.
        gpu::flush_deferred_destroys();
        during_recording = released.load();
    });
    CHECK_EQ(during_recording, 0);
    CHECK_EQ(released.load(), 2);
    teardown(r);
}

NXTEST(separate_present_protects_deferred_resources_until_its_own_signal) {
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    // No swapchain or driver fault needed. Hold the signal for one present
    // while empty render work completes on the independent render timeline.
    std::vector<VkCommandBuffer> cmds;
    nxrt::gfx::Renderer::SubmitPrefix pre;
    std::atomic<int> released{0};
    gpu::run_frame_sync([](gpu::Frame&) {});
    gpu::run_on_render_thread([&] {
        const bool merged = gpu::take_batch_for_present(&cmds, &pre);
        pre.submitted = true;
        gpu::present_batch_done(pre, merged, VK_NULL_HANDLE);
        gpu::defer_destroy([&] { ++released; });
    });
    gpu::run_frame_sync([](gpu::Frame&) {});
    CHECK_EQ(released.load(), 0);
    VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
    signal.semaphore = pre.extra_signal;
    signal.value = pre.extra_signal_value;
    const VkResult result = vkSignalSemaphore(r.dev->device(), &signal);
    r.dev->note_device_lost(result, "test present signal");
    CHECK_EQ(result, VK_SUCCESS);
    gpu::finish();
    CHECK_EQ(released.load(), 1);

    // A refused submission must not publish a wait for a nonexistent signal.
    nxrt::gfx::Renderer::SubmitPrefix refused, retry;
    gpu::run_on_render_thread([&] {
        for (auto* next : {&refused, &retry}) {
            const bool merged = gpu::take_batch_for_present(&cmds, next);
            gpu::present_batch_done(*next, merged, VK_NULL_HANDLE);
        }
    });
    CHECK_EQ(refused.extra_signal_value, pre.extra_signal_value + 1);
    CHECK_EQ(retry.extra_signal_value, refused.extra_signal_value);
    teardown(r);
}

NXTEST(same_host_va_pool_reimport_succeeds_without_dummy_fallback) {
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    if (!r.dev->features().external_memory_host) {
        teardown(r);
        nxtest::skip("VK_EXT_external_memory_host is not available on this GPU");
        return;
    }

    constexpr size_t kBytes = 64 * 1024;
    void* mem = alloc_page_aligned(kBytes);
    CHECK(mem != nullptr);
    if (!mem) {
        teardown(r);
        return;
    }

    const uint64_t addr = reinterpret_cast<uint64_t>(mem);
    for (int iter = 0; iter < 3; ++iter) {
        Ref<MemoryPool> p(new MemoryPool());
        p->base = static_cast<uint8_t*>(mem);
        p->gpu_base = addr;
        p->size = kBytes;
        p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
        pool_register(p.get());

        gpu::BufRef resolved;
        VkBuffer dummy = VK_NULL_HANDLE;
        gpu::run_on_render_thread([&] {
            dummy = gpu::dummy_buffer();
            resolved = gpu::resolve_buffer(addr, 4096);
        });
        CHECK(resolved.ok);
        CHECK(resolved.buffer != VK_NULL_HANDLE);
        CHECK(resolved.buffer != dummy);
        CHECK_EQ(resolved.offset, 0ull);
        CHECK_EQ(resolved.avail, static_cast<VkDeviceSize>(kBytes));

        pool_unregister(p.get());
        p->dead.store(true);
        // Drop the pool immediately before the next same-VA iteration without manually calling gpu::finish()
        // so deferred pool teardown + render-thread flush/retry paths are exercised cleanly.
        p = Ref<MemoryPool>();
    }

    teardown(r);
    free_page_aligned(mem);
}

#ifndef _WIN32
// The game finalizes a pool, gives its memory back and draws on. The pool's import goes a few frames later, and the driver takes no submission
// at all while an import it knows of has lost its pages ("The CS has been rejected (-14)", the device is lost): seen at New Game, black from then on.
NXTEST(memory_given_back_under_a_live_import_does_not_lose_the_device) {
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    if (!r.dev->features().external_memory_host) {
        teardown(r);
        nxtest::skip("VK_EXT_external_memory_host is not available on this GPU");
        return;
    }
    constexpr uint64_t kGranule = 64 * 1024, kBytes = 16 * kGranule;
    auto* mem = reinterpret_cast<uint8_t*>(nxrt::mem::alias_base() + 0x40000000ull);
    const auto map = [&] {   // as MapPhysicalMemory does it: a reservation per 64 KiB, then its pages
        for (uint64_t o = 0; o < kBytes; o += kGranule) {
            if (VirtualAlloc(mem + o, kGranule, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) != mem + o) return false;
            if (!VirtualAlloc(mem + o, kGranule, MEM_COMMIT, PAGE_READWRITE)) return false;
        }
        return true;
    };
    const auto draws = [&] {
        bool ok = false;
        gpu::run_on_render_thread([&] { ok = r.dev->submit_once([](VkCommandBuffer) {}); });
        return ok && !r.dev->device_lost();
    };
    for (const int how : {0, 1, 2}) {   // given back; given back and taken again; only its pages given back
        CHECK(map());
        std::memset(mem, 0x5a, kBytes);
        Ref<MemoryPool> p(new MemoryPool());
        p->base = mem;
        p->gpu_base = reinterpret_cast<uint64_t>(mem);
        p->size = kBytes;
        p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
        pool_register(p.get());
        gpu::BufRef ref;
        gpu::run_on_render_thread([&] { ref = gpu::resolve_buffer(p->gpu_base, 4096); });
        CHECK(ref.ok);
        CHECK(draws());
        for (uint64_t o = 0; o < kBytes; o += kGranule) CHECK(how == 2 ? VirtualFree(mem + o, kGranule, MEM_DECOMMIT) : VirtualFree(mem + o, 0, MEM_RELEASE));
        MEMORY_BASIC_INFORMATION mi{};
        CHECK(VirtualQuery(mem, &mi, sizeof mi) == sizeof mi);
        CHECK_EQ(mi.State, static_cast<DWORD>(how == 2 ? MEM_RESERVE : MEM_FREE));
        CHECK(draws());
        if (how == 1) {
            CHECK(map());
            CHECK(std::all_of(mem, mem + kBytes, [](uint8_t b) { return b == 0; }));
            std::memset(mem, 0x33, kBytes);
            CHECK(draws());
        }
        pool_unregister(p.get());
        p->dead.store(true);
        p = Ref<MemoryPool>();
        gpu::finish();
        gpu::run_on_render_thread([] { gpu::flush_deferred_destroys(); });
        CHECK(draws());
        if (how == 1) CHECK(std::all_of(mem, mem + kBytes, [](uint8_t b) { return b == 0x33; }));
        if (how) for (uint64_t o = 0; o < kBytes; o += kGranule) CHECK(VirtualFree(mem + o, 0, MEM_RELEASE));
        // Once the import is gone the memory is really free, to the kernel too.
        void* q = mmap(mem, kBytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        CHECK(q == mem);
        if (q != MAP_FAILED) munmap(q, kBytes);
        if (r.dev->device_lost()) break;
    }
    teardown(r);
}
#endif

// What the back end copies out of the game's memory: pages the game has given back read as zeros (nvn_guest_read.h).
NXTEST(memory_given_back_reads_as_zeros) {
    constexpr size_t kBytes = 256 * 1024, kPage = 4096;
    auto* mem = static_cast<uint8_t*>(VirtualAlloc(nullptr, kBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(mem != nullptr);
    if (!mem) return;
    std::memset(mem, 0x5a, kBytes);
    std::vector<uint8_t> to(kBytes, 0xcc);
    const auto is = [&](size_t lo, size_t hi, uint8_t v) { return std::all_of(to.begin() + static_cast<ptrdiff_t>(lo), to.begin() + static_cast<ptrdiff_t>(hi), [v](uint8_t b) { return b == v; }); };
    CHECK(gpu::guest_read(to.data(), mem, kBytes));
    CHECK(is(0, kBytes, 0x5a));
    CHECK(VirtualFree(mem + 64 * 1024, 64 * 1024, MEM_DECOMMIT));
    CHECK(VirtualFree(mem + 200 * 1024, kPage, MEM_DECOMMIT));
    const uint64_t before = gpu::guest_gone_reads();
    for (int round = 0; round < 40; ++round) {   // more often than the no-progress guard of the fault handler counts
        if (round % 2) gpu::guest_read_next_submission();
        std::fill(to.begin(), to.end(), uint8_t{0xcc});
        CHECK(!gpu::guest_read(to.data(), mem + 100, kBytes - 100));
        CHECK(is(0, 64 * 1024 - 100, 0x5a) && is(64 * 1024 - 100, 128 * 1024 - 100, 0) && is(128 * 1024 - 100, 200 * 1024 - 100, 0x5a));
        CHECK(is(200 * 1024 - 100, 204 * 1024 - 100, 0) && is(204 * 1024 - 100, kBytes - 100, 0x5a) && is(kBytes - 100, kBytes, 0xcc));
    }
    CHECK_EQ(gpu::guest_gone_reads() - before, 40ull);
    CHECK(!gpu::guest_there(mem + 60 * 1024, 5 * 1024));
    CHECK(gpu::guest_there(mem + 60 * 1024, 4 * 1024));
    // results that go back: what is there gets its part
    std::fill(to.begin(), to.end(), uint8_t{0x77});
    CHECK(!gpu::guest_write(mem + 60 * 1024, to.data(), 80 * 1024));
    CHECK(mem[60 * 1024 - 1] == 0x5a && mem[60 * 1024] == 0x77 && mem[64 * 1024 - 1] == 0x77 && mem[128 * 1024] == 0x77 && mem[140 * 1024] == 0x5a);
    // the game takes the memory again: seen from the next submission on
    CHECK(VirtualAlloc(mem + 64 * 1024, 64 * 1024, MEM_COMMIT, PAGE_READWRITE) != nullptr);
    std::memset(mem + 64 * 1024, 0x33, 64 * 1024);
    gpu::guest_read_next_submission();
    CHECK(gpu::guest_read(to.data(), mem + 64 * 1024, 64 * 1024));
    CHECK(is(0, 64 * 1024, 0x33));
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100000; ++i) gpu::guest_read(to.data(), mem + (i & 15) * 256, 256);
    std::printf("    a copy of 256 bytes: %.1f ns\n", std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / 100000);
    CHECK(VirtualFree(mem, 0, MEM_RELEASE));
}

// The settings of the tests below are read once per process: a group, which is a process, for each set of them.
namespace capture {
NXTEST_GROUP(gfx_nvn_pool_capture)

#ifndef _WIN32
// A block larger than an import chunk, in a pool whose chunks are in use already: bound where it is, not copied together for every draw.
NXTEST(block_across_imported_chunks_is_bound_in_place) {
    setenv("NXRT_NVN_MIRROR_CAPTURE", "1", 1);
    setenv("NXRT_NVN_POOL_IMPORT_GRANULE_MB", "8", 1);
    setenv("NXRT_NVN_POOL_IMPORT_CHUNK_MB", "8", 1);
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    constexpr size_t kBytes = 320 * MiB, kBlock = 100 * MiB;
    auto* mem = static_cast<uint8_t*>(r.dev->features().external_memory_host ? alloc_page_aligned(kBytes) : nullptr);
    if (!mem) {
        teardown(r);
        nxtest::skip("no host imports on this GPU");
        return;
    }
    const auto fill = [&](uint32_t seed) { for (size_t i = 0; i < kBytes; i += 4096) std::memcpy(mem + i + 0x3d0, &(seed += 7), 4); };
    fill(1);
    Ref<MemoryPool> p(new MemoryPool());
    p->base = mem;
    p->gpu_base = reinterpret_cast<uint64_t>(mem);
    p->size = kBytes;
    p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    pool_register(p.get());
    bool chunked = false;
    gpu::run_on_render_thread([&] {
        for (const uint64_t at : {0 * MiB, 16 * MiB, 104 * MiB}) chunked = gpu::resolve_buffer(p->gpu_base + at, 4096).avail < kBlock;
    });
    if (chunked) {
        nxrt::gfx::Buffer out;
        CHECK(r.dev->create_buffer(kBlock, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &out, "block") == VK_SUCCESS);
        for (const uint64_t at : {0 * MiB + 0x3d0, 0 * MiB + 0x420, 20 * MiB + 0x5d00, 200 * MiB + 0x3d0}) {
            fill(static_cast<uint32_t>(at));          // what the CPU writes after the import is there too
            bool ok = false;
            double ms = 0;
            gpu::run_on_render_thread([&] {
                const auto t0 = std::chrono::steady_clock::now();
                const gpu::BufRef b = gpu::resolve_buffer(p->gpu_base + at, kBlock);
                ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                CHECK(b.ok);
                if (!b.ok) return;
                ok = r.dev->submit_once([&](VkCommandBuffer cb) {
                    const VkBufferCopy c{b.offset, 0, kBlock};
                    vkCmdCopyBuffer(cb, b.buffer, out.buffer, 1, &c);
                });
            });
            std::printf("    block at 0x%llx: %.2f ms to bind\n", static_cast<unsigned long long>(at), ms);
            CHECK(ok);
            CHECK(ok && out.mapped && std::memcmp(out.mapped, mem + at, kBlock) == 0);
        }
        r.dev->destroy_buffer(out);
    }
    pool_unregister(p.get());
    p->dead.store(true);
    p = Ref<MemoryPool>();
    teardown(r);
    free_page_aligned(mem);
    if (!chunked) nxtest::skip("this process imports pools whole");
}
#endif

#ifndef _WIN32
// [nvn] mirror_capture: a block no chunk of the copy can hold is read from a copy of its own, so a draw sees the bytes of its submit call and
// not what the CPU writes for the next frame while the GPU still runs (the flicker of XC3's menus). Also with "Faster GPU memory" switched off.
NXTEST(large_block_keeps_the_bytes_of_its_submission) {
    setenv("NXRT_NVN_MIRROR_CAPTURE", "1", 1);
    setenv("NXRT_NVN_POOL_MIRROR", "off", 1);
    setenv("NXRT_NVN_POOL_IMPORT_GRANULE_MB", "8", 1);
    setenv("NXRT_NVN_POOL_IMPORT_CHUNK_MB", "8", 1);
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    constexpr uint64_t kGranule = 64 * 1024, kBytes = 96 * MiB, kAt = 0x3d0, kBlock = 72 * MiB;
    auto* mem = reinterpret_cast<uint8_t*>(nxrt::mem::alias_base() + 0x40000000ull);
    bool mapped = r.dev->features().external_memory_host && gpu::pool_copies_possible() && gpu::mirror_capture_on() && gpu::mirror_enabled();
    for (uint64_t o = 0; mapped && o < kBytes; o += kGranule)
        mapped = VirtualAlloc(mem + o, kGranule, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) == mem + o &&
                 VirtualAlloc(mem + o, kGranule, MEM_COMMIT, PAGE_READWRITE);
    if (!mapped) {
        teardown(r);
        nxtest::skip("needs host imports, memory of the GPU's own and mirror_capture from the start of the process");
        return;
    }
    std::memset(mem, 0x11, kBytes);
    Ref<MemoryPool> p(new MemoryPool());
    p->base = mem;
    p->gpu_base = reinterpret_cast<uint64_t>(mem);
    p->size = kBytes;
    p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    pool_register(p.get());
    nxrt::gfx::Buffer out;
    CHECK(r.dev->create_buffer(kBlock, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &out, "block") == VK_SUCCESS);
    // One submission that reads the block. late: what the CPU does after the submit call, before the GPU runs.
    const auto frame = [&](const std::function<void()>& late, const std::function<void(gpu::Frame&)>& draws = {}) {
        const auto cap = gpu::mirror_capture_take();
        late();
        gpu::run_frame_sync([&](gpu::Frame& f) {
            gpu::mirror_capture_set(cap);
            gpu::mirror_begin_submit(f, true);
            const gpu::BufRef b = gpu::mirror_capture_bind(p->gpu_base + kAt, kBlock, false);
            CHECK(b.ok && b.snapped && b.avail >= kBlock);
            if (draws) draws(f);
            gpu::memory_barrier(f.cb);
            const VkBufferCopy c{b.offset, 0, kBlock};
            if (b.ok && b.avail >= kBlock) vkCmdCopyBuffer(f.cb, b.buffer, out.buffer, 1, &c);
            gpu::mirror_capture_end(f.cb);
            gpu::mirror_end_submit();
        });
    };
    const auto all = [&](uint64_t from, uint64_t to, uint8_t v) {   // pool offsets
        const auto* o = static_cast<const uint8_t*>(out.mapped);
        return std::all_of(o + (from - kAt), o + (to - kAt), [v](uint8_t b) { return b == v; });
    };
    frame([] {});
    CHECK(all(kAt, kAt + kBlock, 0x11));
    std::memset(mem + 30 * MiB, 0x22, 3 * MiB);                                   // this frame's data ...
    frame([&] { std::memset(mem + 30 * MiB, 0x33, 3 * MiB); });                   // ... and the next frame's, before the GPU got to it
    CHECK(all(30 * MiB, 33 * MiB, 0x22));
    CHECK(all(33 * MiB, 40 * MiB, 0x11));
    const auto t0 = std::chrono::steady_clock::now();
    frame([] {});
    std::printf("    a frame with 3 MiB of new data: %.2f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    CHECK(all(30 * MiB, 33 * MiB, 0x33));
    // What the GPU writes through two neighbouring chunks reaches the pool and the block's copy, each from its own chunk.
    frame([] {}, [&](gpu::Frame& f) {
        for (const auto& [at, v] : {std::pair<uint64_t, uint32_t>{8 * MiB - 65536, 0x44444444u}, {8 * MiB, 0x55555555u}}) {
            const gpu::BufRef w = gpu::mirror_capture_bind(p->gpu_base + at, 65536, true);
            CHECK(w.ok && w.snapped);
            if (w.ok) vkCmdFillBuffer(f.cb, w.buffer, w.offset, 65536, v);
        }
    });
    CHECK(mem[8 * MiB - 1] == 0x44 && mem[8 * MiB] == 0x55 && mem[8 * MiB + 65535] == 0x55 && mem[8 * MiB + 65536] == 0x11);
    frame([] {});
    CHECK(all(8 * MiB - 65536, 8 * MiB, 0x44));
    CHECK(all(8 * MiB, 8 * MiB + 65536, 0x55));
    CHECK(all(8 * MiB + 65536, 9 * MiB, 0x11));
    // A draw writes the block (not written back), and the next one reads a part of it as vertices: the draw's bytes, not the pool's older
    // ones. They stay for the next submissions, next to what the CPU writes elsewhere in the block.
    const auto part = [&](uint64_t at, uint8_t v) {
        bool ok = false;
        frame([] {}, [&](gpu::Frame& f) {
            const gpu::BufRef b = gpu::resolve_read(p->gpu_base + at, 65536, gpu::kReadVertex);
            const gpu::BufRef w = gpu::mirror_capture_bind(p->gpu_base + kAt, kBlock, false, true);
            ok = b.ok && b.snapped && w.ok && w.snapped && b.buffer == w.buffer && b.offset - w.offset == at - kAt;
        });
        return ok && all(at, at + 65536, v);
    };
    frame([] {}, [&](gpu::Frame& f) {
        const gpu::BufRef before = gpu::resolve_read(p->gpu_base + 40 * MiB, 65536, gpu::kReadVertex);
        const gpu::BufRef w = gpu::mirror_capture_bind(p->gpu_base + kAt, kBlock, false, true);
        CHECK(w.ok && w.snapped && before.buffer == w.buffer);
        if (w.ok && w.snapped) vkCmdFillBuffer(f.cb, w.buffer, w.offset + 40 * MiB - kAt, 65536, 0x66666666u);
    });
    CHECK(all(40 * MiB, 40 * MiB + 65536, 0x66));
    CHECK(mem[40 * MiB] == 0x11);
    std::memset(mem + 50 * MiB, 0x77, 65536);
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(part(40 * MiB, 0x66));
    std::printf("    a frame whose draws write the block: %.2f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count());
    CHECK(part(50 * MiB, 0x77));
    // Transform feedback (XC3's faces): two captures in one page, each read as vertices by a draw of the same submission before and after the
    // other one. Both see the captured bytes, and the pool has them after the submission. In the block's copy and in a chunk's.
    for (const uint64_t at : {uint64_t{20 * MiB + 0x370}, uint64_t{85 * MiB + 0x370}}) {
        std::memset(mem + at, 0x99, 1024);   // the shape of an earlier frame
        bool ok = false;
        frame([] {}, [&](gpu::Frame& f) {
            const gpu::BufRef a = gpu::mirror_capture_bind(p->gpu_base + at, 512, true);
            const gpu::BufRef r1 = gpu::resolve_read(p->gpu_base + at, 512, gpu::kReadVertex);
            const gpu::BufRef b = gpu::mirror_capture_bind(p->gpu_base + at + 512, 512, true);
            const gpu::BufRef r2 = gpu::resolve_read(p->gpu_base + at, 512, gpu::kReadVertex);
            ok = a.ok && a.snapped && b.ok && b.snapped && r1.buffer == a.buffer && r1.offset == a.offset && r2.buffer == a.buffer && r2.offset == a.offset;
            if (!ok) return;
            if (r.dev->features().transform_feedback) {   // validation: the copy may be bound for it
                const VkDeviceSize size = 512;
                vkCmdBindTransformFeedbackBuffersEXT(f.cb, 0, 1, &a.buffer, &a.offset, &size);
            }
            vkCmdFillBuffer(f.cb, a.buffer, a.offset, 512, 0xaaaaaaaau);
            vkCmdFillBuffer(f.cb, b.buffer, b.offset, 512, 0xbbbbbbbbu);
        });
        CHECK(ok);
        CHECK(mem[at - 1] == 0x11 && mem[at] == 0xaa && mem[at + 511] == 0xaa && mem[at + 512] == 0xbb && mem[at + 1023] == 0xbb && mem[at + 1024] == 0x11);
    }
    // The same through a chunk made later, for a range that starts in the block's copy and ends past it, and through a larger block.
    frame([] {}, [&](gpu::Frame& f) {
        const gpu::BufRef w = gpu::mirror_capture_bind(p->gpu_base + kAt, kBlock, false, true);
        if (w.ok) vkCmdFillBuffer(f.cb, w.buffer, w.offset + 79 * MiB - kAt - 8 * MiB, 65536, 0x88888888u);
    });
    CHECK(part(71 * MiB, 0x88));
    gpu::BufRef bigger;
    frame([] {}, [&](gpu::Frame&) { bigger = gpu::mirror_capture_bind(p->gpu_base + 4 * MiB, 80 * MiB, false); });
    CHECK(bigger.ok && bigger.snapped && bigger.avail >= 80 * MiB);
    CHECK(part(40 * MiB, 0x66));
    CHECK(part(71 * MiB, 0x88));
    CHECK(part(50 * MiB, 0x77));
    // A draw writes (not written back) across the start of the next chunk, and later draws read from there on, out of that chunk: made after
    // the write the first time, there already the second time.
    for (const uint32_t v : {0xccccccccu, 0xddddddddu}) {
        gpu::BufRef w, e;
        frame([] {}, [&](gpu::Frame& f) {
            w = gpu::mirror_capture_bind(p->gpu_base + 88 * MiB - 4096, 8192, false, true);
            if (w.ok && w.snapped) vkCmdFillBuffer(f.cb, w.buffer, w.offset, 8192, v);
        });
        nxrt::gfx::Buffer seen;
        CHECK(r.dev->create_buffer(8192, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &seen, "vertices") == VK_SUCCESS);
        frame([] {}, [&](gpu::Frame& f) {
            e = gpu::resolve_read(p->gpu_base + 88 * MiB, 8192, gpu::kReadVertex);
            const VkBufferCopy c{e.offset, 0, 8192};
            gpu::memory_barrier(f.cb);
            if (e.ok && e.snapped && seen.buffer) vkCmdCopyBuffer(f.cb, e.buffer, seen.buffer, 1, &c);
        });
        CHECK(w.ok && w.snapped && e.ok && e.snapped && w.buffer != e.buffer);
        const auto* o = static_cast<const uint8_t*>(seen.mapped);
        CHECK(o && o[0] == (v & 0xff) && o[4095] == (v & 0xff) && o[4096] == 0x11 && o[8191] == 0x11);
        CHECK(mem[88 * MiB] == 0x11);
        r.dev->destroy_buffer(seen);
    }
    // A result made once ([nvn] shape_vs) in part of a page, and later a CPU write to the rest of that page: the capture takes the whole page
    // from the pool, so the result lasts only if it was written back there.
    for (const bool back : {false, true}) {
        const uint64_t at = (back ? 60 : 58) * MiB + 256;
        gpu::BufRef w, e;
        frame([] {}, [&](gpu::Frame& f) {
            w = gpu::mirror_capture_bind(p->gpu_base + at, 1536, back, !back);
            if (w.ok && w.snapped) vkCmdFillBuffer(f.cb, w.buffer, w.offset, 1536, 0xeeeeeeeeu);
        });
        gpu::finish();
        mem[at + 2048] = 0x22;
        frame([] {});
        nxrt::gfx::Buffer seen;
        CHECK(r.dev->create_buffer(4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &seen, "shape") == VK_SUCCESS);
        frame([] {}, [&](gpu::Frame& f) {
            e = gpu::resolve_read(p->gpu_base + at, 2304, gpu::kReadVertex);
            const VkBufferCopy c{e.offset, 0, 2304};
            gpu::memory_barrier(f.cb);
            if (e.ok && e.snapped && seen.buffer) vkCmdCopyBuffer(f.cb, e.buffer, seen.buffer, 1, &c);
        });
        const auto* o = static_cast<const uint8_t*>(seen.mapped);
        const uint8_t want = back ? 0xee : 0x11;
        CHECK(w.ok && w.snapped && e.ok && e.snapped && o && o[0] == want && o[1535] == want && o[1536] == 0x11 && o[2048] == 0x22);
        if (o) std::printf("    one-time result, written back %d: %02x %02x %02x %02x\n", back, o[0], o[1535], o[1536], o[2048]);
        r.dev->destroy_buffer(seen);
    }
    r.dev->destroy_buffer(out);
    pool_unregister(p.get());
    p->dead.store(true);
    p = Ref<MemoryPool>();
    gpu::finish();
    gpu::run_on_render_thread([] { gpu::flush_deferred_destroys(); });
    for (uint64_t o = 0; o < kBytes; o += kGranule) CHECK(VirtualFree(mem + o, 0, MEM_RELEASE));
    teardown(r);
}
#endif

}  // namespace capture

namespace imported {
NXTEST_GROUP(gfx_nvn_pool_merge)

#ifndef _WIN32
// A pool the GPU writes itself ([nvn] pool_unshared = 0; Windows and NVIDIA): of a binding of 64 KB the GPU changes one word a submission, and
// the game writes to the rest meanwhile. Its words stay in its memory, and arrive in the copies, also when each submission starts before the one
// before it is done.
NXTEST(an_imported_pool_keeps_the_words_of_the_game) {
    setenv("NXRT_NVN_MIRROR_CAPTURE", "1", 1);
    setenv("NXRT_NVN_POOL_UNSHARED", "0", 1);
    setenv("NXRT_NVN_POOL_IMPORT_GRANULE_MB", "8", 1);
    setenv("NXRT_NVN_POOL_IMPORT_CHUNK_MB", "8", 1);
    setenv("NXRT_NVN_POOL_MIRROR_MB", "256", 1);           // GPUs without memory of their own keep no copies unless asked to
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    constexpr uint64_t kGranule = 64 * 1024, kBytes = 32 * MiB;
    auto* mem = reinterpret_cast<uint8_t*>(nxrt::mem::alias_base() + 0x50000000ull);
    bool mapped = r.dev->features().external_memory_host && gpu::mirror_capture_on() && gpu::mirror_enabled() && !gpu::pools_unshared();
    for (uint64_t o = 0; mapped && o < kBytes; o += kGranule)
        mapped = VirtualAlloc(mem + o, kGranule, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) == mem + o &&
                 VirtualAlloc(mem + o, kGranule, MEM_COMMIT, PAGE_READWRITE);
    if (!mapped) {
        teardown(r);
        nxtest::skip("needs host imports and mirror_capture from the start of the process");
        return;
    }
    std::memset(mem, 0x11, kBytes);
    Ref<MemoryPool> p(new MemoryPool());
    p->base = mem;
    p->gpu_base = reinterpret_cast<uint64_t>(mem);
    p->size = kBytes;
    p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    pool_register(p.get());
    gpu::prefetch_pool(p.get());
    nxrt::gfx::Buffer seen;
    // The binding is in two chunks of the copies (the second from their overlap) and starts and ends inside a word.
    constexpr uint64_t at = 8 * MiB - 32768 + 2, n = 65536;
    CHECK(r.dev->create_buffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &seen, "seen") == VK_SUCCESS);
    const auto word = [&](uint32_t i) { return reinterpret_cast<volatile uint32_t*>(mem + at + 2) + i; };
    // The GPU waits before a held submission, and with it before all later ones, until the gate has reached its number. A second thread opens the gate
    // after two seconds, so that a wait of the runtime for the GPU in between ends as a failed test and not as a lost device.
    VkSemaphore gate = VK_NULL_HANDLE;
    const VkSemaphoreTypeCreateInfo gt{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    const VkSemaphoreCreateInfo gi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &gt, 0};
    CHECK(vkCreateSemaphore(r.dev->device(), &gi, nullptr, &gate) == VK_SUCCESS);
    std::mutex gate_mu;
    std::condition_variable gate_cv;
    uint64_t gate_at = 0, gate_wanted = 0;                                   // opened up to / what held submissions wait for
    bool gate_end = false, gate_late = false;
    const auto gate_to = [&](uint64_t n) {                                   // gate_mu
        if (n <= gate_at) return;
        gate_at = n;
        const VkSemaphoreSignalInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, gate, n};
        vkSignalSemaphore(r.dev->device(), &si);
        gate_cv.notify_all();
    };
    const auto open_gate = [&] {
        std::lock_guard<std::mutex> lk(gate_mu);
        gate_to(gate_wanted);
    };
    const auto shut_gate = [&] {
        std::lock_guard<std::mutex> lk(gate_mu);
        const uint64_t n = ++gate_wanted;
        VkSemaphoreSubmitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wi.semaphore = gate, wi.value = n, wi.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.waitSemaphoreInfoCount = 1, si.pWaitSemaphoreInfos = &wi;
        std::lock_guard<std::mutex> ql(r.dev->queue_mutex());
        CHECK(vkQueueSubmit2(r.dev->queue(), 1, &si, VK_NULL_HANDLE) == VK_SUCCESS);
        gate_cv.notify_all();
    };
    std::thread gate_keeper([&] {
        std::unique_lock<std::mutex> lk(gate_mu);
        while (!gate_end) {
            if (gate_at >= gate_wanted) { gate_cv.wait(lk); continue; }
            const uint64_t at = gate_at;
            if (gate_cv.wait_for(lk, std::chrono::seconds(2), [&] { return gate_at > at || gate_end; })) continue;
            gate_to(gate_wanted);
            gate_late = true;
        }
    });
    const auto submit = [&](bool held, const std::function<void(gpu::Frame&)>& draws) {
        const auto cap = gpu::mirror_capture_take();
        if (held) shut_gate();
        return gpu::submit_frame_for_test([&, cap](gpu::Frame& f) {
            gpu::mirror_capture_set(cap);
            gpu::mirror_begin_submit(f, true);
            draws(f);
            gpu::memory_barrier(f.cb);
            gpu::mirror_capture_end(f.cb);
            gpu::mirror_end_submit();
        });
    };
    const auto start = [&](uint32_t i, uint32_t v, bool held) {
        return submit(held, [&, i, v](gpu::Frame& f) {
            const gpu::BufRef b = gpu::mirror_capture_bind(p->gpu_base + at, n, true, false);
            CHECK(b.ok && b.snapped);
            if (b.ok) vkCmdFillBuffer(f.cb, b.buffer, b.offset + 2 + i * 4, 4, v);
        });
    };
    const auto look = [&](uint64_t from, uint64_t bytes) {
        const uint64_t s = submit(false, [&](gpu::Frame& f) {
            const gpu::BufRef b = gpu::mirror_capture_bind(p->gpu_base + from, bytes, false, false);
            CHECK(b.ok && b.snapped);
            const VkBufferCopy c{b.offset, 0, bytes};
            if (b.ok) vkCmdCopyBuffer(f.cb, b.buffer, seen.buffer, 1, &c);
        });
        open_gate();
        CHECK(gpu::wait_serial(s, 5000000000ull));
        r.dev->invalidate_buffer(seen);
        return static_cast<const uint8_t*>(seen.mapped);
    };
    CHECK(gpu::wait_serial(start(0, 0x99999999u, false), 5000000000ull));          // the pages are tracked
    CHECK_EQ(*word(0), 0x99999999u);
    for (uint32_t round = 0; round < 3; ++round) {
        const uint32_t v = 0xA0000000u + round * 256;
        uint64_t s = 0;
        for (uint32_t k = 0; k < 4; ++k) {                                   // each starts while the one before still runs
            s = start(5 + k, v + k, true);
            gpu::serial_done(s);
            *word(1000 + k) = 0xB0000000u + round * 16 + k;
            *word(9000) = 0xC0000000u + round * 16 + k;                      // the same word again and again
        }
        CHECK(!gpu::serial_done(s));
        const uint8_t* q = look(at + 2, 40000);                              // the copies, with the last one still running when it was captured
        uint32_t got = 0;
        for (uint32_t k = 0; k < 4; ++k) {
            std::memcpy(&got, q + (5 + k) * 4, 4);
            CHECK_EQ(got, v + k);
            std::memcpy(&got, q + (1000 + k) * 4, 4);
            CHECK_EQ(got, 0xB0000000u + round * 16 + k);
            CHECK_EQ(*word(5 + k), v + k);
            CHECK_EQ(*word(1000 + k), 0xB0000000u + round * 16 + k);
        }
        std::memcpy(&got, q + 9000 * 4, 4);
        CHECK_EQ(got, 0xC0000000u + round * 16 + 3);
        CHECK_EQ(*word(9000), 0xC0000000u + round * 16 + 3);
        CHECK_EQ(*word(12), 0x11111111u);
        q = look(8 * MiB, 8192);                                             // the same bytes from the second chunk
        std::memcpy(&got, q + (9000 * 4 - 32768 + 4), 4);
        CHECK_EQ(got, 0xC0000000u + round * 16 + 3);
    }
    CHECK(mem[at - 1] == 0x11 && mem[at + n] == 0x11 && mem[at] == 0x11 && mem[at + n - 1] == 0x11);
    open_gate();
    gpu::finish();
    {
        std::lock_guard<std::mutex> lk(gate_mu);
        gate_end = true;
        gate_cv.notify_all();
    }
    gate_keeper.join();
    CHECK(!gate_late);                                                       // nothing waited for the GPU meanwhile
    vkDestroySemaphore(r.dev->device(), gate, nullptr);
    r.dev->destroy_buffer(seen);
    pool_unregister(p.get());
    p->dead.store(true);
    p = Ref<MemoryPool>();
    gpu::finish();
    gpu::run_on_render_thread([] { gpu::flush_deferred_destroys(); });
    for (uint64_t o2 = 0; o2 < kBytes; o2 += kGranule) CHECK(VirtualFree(mem + o2, 0, MEM_RELEASE));
    teardown(r);
}
#endif
}  // namespace imported

namespace unshared {
NXTEST_GROUP(gfx_nvn_pool_unshared)

#ifndef _WIN32
// [nvn] pool_unshared: the GPU's results reach the game's memory without an import of it, the write tracking does not take them for the game's
// writes, and finding those writes at a submit does not wait for the GPU.
NXTEST(unshared_pool_gets_results_and_captures_without_waiting) {
    setenv("NXRT_NVN_MIRROR_CAPTURE", "1", 1);
    setenv("NXRT_NVN_POOL_IMPORT_GRANULE_MB", "8", 1);
    setenv("NXRT_NVN_POOL_IMPORT_CHUNK_MB", "8", 1);
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    constexpr uint64_t kGranule = 64 * 1024, kBytes = 64 * MiB;
    auto* mem = reinterpret_cast<uint8_t*>(nxrt::mem::alias_base() + 0x50000000ull);
    bool mapped = r.dev->features().external_memory_host && gpu::pool_copies_possible() && gpu::mirror_capture_on() && gpu::mirror_enabled() && gpu::pools_unshared();
    for (uint64_t o = 0; mapped && o < kBytes; o += kGranule)
        mapped = VirtualAlloc(mem + o, kGranule, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) == mem + o &&
                 VirtualAlloc(mem + o, kGranule, MEM_COMMIT, PAGE_READWRITE);
    if (!mapped) {
        teardown(r);
        nxtest::skip("needs memory of the GPU's own, mirror_capture and pool_unshared from the start of the process");
        return;
    }
    std::memset(mem, 0x11, kBytes);
    Ref<MemoryPool> p(new MemoryPool());
    p->base = mem;
    p->gpu_base = reinterpret_cast<uint64_t>(mem);
    p->size = kBytes;
    p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    pool_register(p.get());
    gpu::prefetch_pool(p.get());
    const uint64_t imports = gpu::pool_imports();
    nxrt::gfx::Buffer seen;
    CHECK(r.dev->create_buffer(65536, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &seen, "seen") == VK_SUCCESS);
    const auto frame = [&](const std::function<void(gpu::Frame&)>& draws) {
        const auto cap = gpu::mirror_capture_take();
        gpu::run_frame_sync([&](gpu::Frame& f) {
            gpu::mirror_capture_set(cap);
            gpu::mirror_begin_submit(f, true);
            draws(f);
            gpu::memory_barrier(f.cb);
            gpu::mirror_capture_end(f.cb);
            gpu::mirror_end_submit();
        });
    };
    const auto look = [&](uint64_t at, uint64_t n) {   // what a draw of the next submission sees
        frame([&](gpu::Frame& f) {
            const gpu::BufRef b = gpu::resolve_read(p->gpu_base + at, n, gpu::kReadUniform);
            CHECK(b.ok && b.snapped);
            const VkBufferCopy c{b.offset, 0, n};
            if (b.ok) vkCmdCopyBuffer(f.cb, b.buffer, seen.buffer, 1, &c);
        });
        return static_cast<const uint8_t*>(seen.mapped);
    };
    // One page: a result that goes back (at 256) and one that stays in the copy (at 1024). Twice: the second time the page is tracked already.
    for (int round = 0; round < 2; ++round) {
        const uint32_t v = round ? 0x77777777u : 0x55555555u;
        frame([&](gpu::Frame& f) {
            const gpu::BufRef back = gpu::resolve_command(p->gpu_base + 256, 512, true);
            const gpu::BufRef stay = gpu::mirror_capture_bind(p->gpu_base + 1024, 512, false, true);
            CHECK(back.ok && back.snapped && stay.ok && stay.snapped);
            if (back.ok) vkCmdFillBuffer(f.cb, back.buffer, back.offset, 512, v);
            if (stay.ok) vkCmdFillBuffer(f.cb, stay.buffer, stay.offset, 512, 0x66666666u);
        });
        const uint8_t b = static_cast<uint8_t>(v);
        CHECK(mem[255] == 0x11 && mem[256] == b && mem[767] == b && mem[768] == 0x11 && mem[1024] == 0x11);
        const uint8_t* o = look(0, 4096);
        CHECK(o[255] == 0x11 && o[256] == b && o[767] == b && o[1024] == 0x66 && o[1535] == 0x66 && o[1536] == 0x11);
        o = look(0, 4096);
        CHECK(o[256] == b && o[1024] == 0x66);
    }
    // The game writes to that page after the result came back: that is a write, and its page is captured whole.
    frame([&](gpu::Frame& f) {
        const gpu::BufRef back = gpu::resolve_command(p->gpu_base + 256, 512, true);
        if (back.ok) vkCmdFillBuffer(f.cb, back.buffer, back.offset, 512, 0x88888888u);
    });
    mem[3000] = 0x22;
    const uint8_t* o = look(0, 4096);
    CHECK(o[256] == 0x88 && o[3000] == 0x22 && o[2999] == 0x11);
    // ... and before it came back.
    frame([&](gpu::Frame& f) {
        const gpu::BufRef back = gpu::resolve_command(p->gpu_base + 256, 512, true);
        if (back.ok) vkCmdFillBuffer(f.cb, back.buffer, back.offset, 512, 0x99999999u);
        mem[3001] = 0x23;
    });
    o = look(0, 4096);
    CHECK(o[256] == 0x99 && o[3000] == 0x22 && o[3001] == 0x23);
    // A binding of 64 KB of which the GPU writes one word: what the game writes to the rest while it runs stays the game's, here and for the GPU,
    // also when the next submission is on its way before the result is back. The word itself is the GPU's.
    {
        constexpr uint64_t at = 6 * MiB + 512, n = 65536;
        auto* w = reinterpret_cast<volatile uint32_t*>(mem + at);
        nxrt::gfx::Buffer slow;
        CHECK(r.dev->create_buffer(512 * MiB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::GpuOnly, &slow, "slow") == VK_SUCCESS);
        const auto start = [&](uint32_t word, uint32_t v) {        // submitted, not waited for
            const auto cap = gpu::mirror_capture_take();
            return gpu::submit_frame_for_test([&, cap, word, v](gpu::Frame& f) {
                gpu::mirror_capture_set(cap);
                gpu::mirror_begin_submit(f, true);
                for (uint32_t k = 0; k < 12; ++k) {
                    vkCmdFillBuffer(f.cb, slow.buffer, 0, VK_WHOLE_SIZE, k);
                    gpu::memory_barrier(f.cb);
                }
                const gpu::BufRef b = gpu::resolve_command(p->gpu_base + at, n, true);
                CHECK(b.ok && b.snapped);
                if (b.ok) vkCmdFillBuffer(f.cb, b.buffer, b.offset + word * 4, 4, v);
                gpu::memory_barrier(f.cb);
                gpu::mirror_capture_end(f.cb);
                gpu::mirror_end_submit();
            });
        };
        frame([&](gpu::Frame&) { (void)gpu::resolve_command(p->gpu_base + at, n, true); });      // the pages are tracked
        for (uint32_t round = 0; round < 3; ++round) {
            const uint32_t v = 0xA0000000u + round;
            const uint64_t s1 = start(5, v);
            gpu::serial_done(s1);
            w[1000 + round] = 0xB0000000u + round;
            const uint64_t s2 = start(6, v + 16);        // its capture finds that write, in a range the first one still writes
            gpu::serial_done(s2);
            w[9000 + round] = 0xC0000000u + round;
            CHECK(gpu::wait_serial(s2, 5000000000ull));
            CHECK_EQ(w[5], v);
            CHECK_EQ(w[6], v + 16);
            CHECK_EQ(w[7], 0x11111111u);
            CHECK_EQ(w[1000 + round], 0xB0000000u + round);
            CHECK_EQ(w[9000 + round], 0xC0000000u + round);
            const auto* q = reinterpret_cast<const uint32_t*>(look(at, n - 512));
            CHECK_EQ(q[5], v);
            CHECK_EQ(q[6], v + 16);
            CHECK_EQ(q[1000 + round], 0xB0000000u + round);
            CHECK_EQ(q[9000 + round], 0xC0000000u + round);
        }
        gpu::finish();
        r.dev->destroy_buffer(slow);
    }
    // Parts of the copy given back: a draw makes them again with the game's bytes, and the one with a result that is only there stays.
    {
        constexpr uint64_t only = 16 * MiB, plain = 24 * MiB;
        mem[plain + 7] = 0x31;
        frame([&](gpu::Frame& f) {
            const gpu::BufRef stay = gpu::mirror_capture_bind(p->gpu_base + only, 512, false, true);
            CHECK(stay.ok && stay.snapped);
            if (stay.ok) vkCmdFillBuffer(f.cb, stay.buffer, stay.offset, 512, 0x44444444u);
        });
        CHECK_EQ(look(plain, 512)[7], 0x31);
        // a result still on its way to the game's memory stays in the copy as well
        {
            constexpr uint64_t coming = 32 * MiB;
            CHECK_EQ(look(coming, 512)[7], 0x11);
            nxrt::gfx::Buffer slow;
            CHECK(r.dev->create_buffer(512 * MiB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::GpuOnly, &slow, "slow") == VK_SUCCESS);
            const auto cap = gpu::mirror_capture_take();
            const uint64_t ser = gpu::submit_frame_for_test([&, cap](gpu::Frame& f) {
                gpu::mirror_capture_set(cap);
                gpu::mirror_begin_submit(f, true);
                for (uint32_t k = 0; k < 100; ++k) {
                    vkCmdFillBuffer(f.cb, slow.buffer, 0, VK_WHOLE_SIZE, k);
                    gpu::memory_barrier(f.cb);
                }
                const gpu::BufRef b = gpu::resolve_command(p->gpu_base + coming, 512, true);
                CHECK(b.ok && b.snapped);
                if (b.ok) vkCmdFillBuffer(f.cb, b.buffer, b.offset, 512, 0x55555555u);
                gpu::memory_barrier(f.cb);
                gpu::mirror_capture_end(f.cb);
                gpu::mirror_end_submit();
            });
            gpu::run_on_render_thread([&] { gpu::mirror_trim(UINT64_MAX, 0); });
            if (gpu::poll_completed() >= ser) std::printf("    the GPU was too fast for this case\n");
            CHECK_EQ(look(coming, 512)[7], 0x55);
            CHECK(gpu::wait_serial(ser, 5000000000ull));
            CHECK_EQ(mem[coming + 7], 0x55);
            gpu::finish();
            r.dev->destroy_buffer(slow);
        }
        uint64_t freed = 0;
        gpu::run_on_render_thread([&] { freed = gpu::mirror_trim(UINT64_MAX, 0); });
        CHECK(freed >= 8 * MiB);
        mem[plain + 8] = 0x32;
        const uint8_t* t = look(plain, 512);
        CHECK(t[7] == 0x31 && t[8] == 0x32 && t[9] == 0x11);
        CHECK(look(only, 512)[5] == 0x44 && mem[only + 5] == 0x11);
        // no room left: the part is made in system memory, and in video memory again once there is room
        gpu::run_on_render_thread([&] { gpu::mirror_trim(UINT64_MAX, 0); });
        const size_t before = gpu::test_mirror_host_parts();
        gpu::test_mirror_limit(0);
        t = look(plain, 512);
        CHECK(t[7] == 0x31 && t[8] == 0x32 && t[9] == 0x11);
        CHECK(gpu::test_mirror_host_parts() > before);
        gpu::run_on_render_thread([&] { CHECK(!gpu::mirror_bring_back()); });
        gpu::test_mirror_limit(-1);
        gpu::run_on_render_thread([&] { while (gpu::mirror_bring_back()) {} });
        CHECK_EQ(gpu::test_mirror_host_parts(), size_t{0});
        mem[plain + 9] = 0x33;
        t = look(plain, 512);
        CHECK(t[7] == 0x31 && t[8] == 0x32 && t[9] == 0x33);
        CHECK_EQ(gpu::test_mirror_host_parts(), size_t{0});
        CHECK(look(only, 512)[5] == 0x44 && mem[only + 5] == 0x11);
    }
    // A result over many pages and an unaligned range, read back through memory alone (nobody asks whether the submission is done).
    {
        const uint64_t at = 5 * MiB + 100, n = 300 * 1024 + 4;
        frame([&](gpu::Frame& f) {
            const gpu::BufRef w = gpu::resolve_command(p->gpu_base + at, n, true);
            CHECK(w.ok && w.snapped);
            if (w.ok) vkCmdFillBuffer(f.cb, w.buffer, w.offset, n, 0xabababab);
        });
        const auto t0 = std::chrono::steady_clock::now();
        while (reinterpret_cast<volatile uint8_t*>(mem)[at + n - 1] != 0xab && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2)) {}
        CHECK(std::all_of(mem + at, mem + at + n, [](uint8_t b) { return b == 0xab; }));
        CHECK(mem[at - 1] == 0x11 && mem[at + n] == 0x11);
    }
    // A texture's storage: the game's bytes, or the copy while a result there is on its way.
    frame([&](gpu::Frame& f) {
        const gpu::BufRef up = gpu::resolve_storage_read(f, p->gpu_base + 9 * MiB, 65536);
        const gpu::BufRef w = gpu::resolve_command(p->gpu_base + 9 * MiB + 4096, 4096, true);
        const gpu::BufRef cp = gpu::resolve_storage_read(f, p->gpu_base + 9 * MiB, 65536);
        CHECK(up.ok && w.ok && cp.ok && up.buffer != w.buffer && cp.buffer == w.buffer && cp.offset + 4096 == w.offset);
    });
    CHECK_EQ(gpu::pool_imports(), imports);
    // A busy GPU: a capture of new data takes no longer than without one.
    {
        nxrt::gfx::Buffer big;
        CHECK(r.dev->create_buffer(512 * MiB, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::GpuOnly, &big, "big") == VK_SUCCESS);
        double worst = 0, busy = 0;
        for (int i = 0; i < 6; ++i) {
            const auto cap0 = gpu::mirror_capture_take();
            const uint64_t ser = gpu::submit_frame_for_test([&](gpu::Frame& f) {
                gpu::mirror_capture_set(cap0);
                gpu::mirror_begin_submit(f, true);
                const gpu::BufRef b = gpu::mirror_capture_bind(p->gpu_base, 4 * MiB, false);
                CHECK(b.ok && b.snapped);
                for (int k = 0; k < 24; ++k) {
                    vkCmdFillBuffer(f.cb, big.buffer, 0, VK_WHOLE_SIZE, static_cast<uint32_t>(k));
                    gpu::memory_barrier(f.cb);
                }
                gpu::mirror_capture_end(f.cb);
                gpu::mirror_end_submit();
            });
            const auto t0 = std::chrono::steady_clock::now();
            gpu::serial_done(ser);   // asks for it to be handed to the GPU
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            for (uint64_t a = MiB; a < 3 * MiB; a += 8192) mem[a] = static_cast<uint8_t>(i);
            const auto t1 = std::chrono::steady_clock::now();
            const auto cap = gpu::mirror_capture_take();
            const auto t2 = std::chrono::steady_clock::now();
            CHECK(gpu::wait_serial(ser, 5000000000ull));
            const auto t3 = std::chrono::steady_clock::now();
            worst = std::max(worst, std::chrono::duration<double, std::milli>(t2 - t1).count());
            busy += std::chrono::duration<double, std::milli>(t3 - t0).count() / 6;
        }
        std::printf("    GPU busy for %.1f ms: a capture of 256 written pages took %.3f ms at worst\n", busy, worst);
        CHECK(busy < 4.0 || worst < busy / 2);
        gpu::finish();
        r.dev->destroy_buffer(big);
    }
    r.dev->destroy_buffer(seen);
    pool_unregister(p.get());
    p->dead.store(true);
    p = Ref<MemoryPool>();
    gpu::finish();
    gpu::run_on_render_thread([] { gpu::flush_deferred_destroys(); });
    for (uint64_t o2 = 0; o2 < kBytes; o2 += kGranule) CHECK(VirtualFree(mem + o2, 0, MEM_RELEASE));
    teardown(r);
}
#endif

#ifndef _WIN32
// A 64 KB binding whose tail the game has given back: the part that is there arrives, the rest reads as zeros, and a result that goes back
// over the gap does no harm.
NXTEST(a_binding_over_memory_given_back_draws_on) {
    setenv("NXRT_NVN_MIRROR_CAPTURE", "1", 1);
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    constexpr uint64_t kGranule = 64 * 1024, kBytes = 32 * MiB;
    auto* mem = reinterpret_cast<uint8_t*>(nxrt::mem::alias_base() + 0x60000000ull);
    bool mapped = r.dev->features().external_memory_host && gpu::pool_copies_possible() && gpu::mirror_capture_on() && gpu::mirror_enabled() && gpu::pools_unshared();
    for (uint64_t o = 0; mapped && o < kBytes; o += kGranule)
        mapped = VirtualAlloc(mem + o, kGranule, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) == mem + o &&
                 VirtualAlloc(mem + o, kGranule, MEM_COMMIT, PAGE_READWRITE);
    if (!mapped) {
        teardown(r);
        nxtest::skip("needs memory of the GPU's own, mirror_capture and pool_unshared from the start of the process");
        return;
    }
    std::memset(mem, 0x11, kBytes);
    Ref<MemoryPool> p(new MemoryPool());
    p->base = mem;
    p->gpu_base = reinterpret_cast<uint64_t>(mem);
    p->size = kBytes;
    p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    pool_register(p.get());
    gpu::prefetch_pool(p.get());
    nxrt::gfx::Buffer seen;
    CHECK(r.dev->create_buffer(65536, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &seen, "seen") == VK_SUCCESS);
    const auto frame = [&](const std::function<void()>& late, const std::function<void(gpu::Frame&)>& draws) {
        const auto cap = gpu::mirror_capture_take();
        gpu::run_frame_sync([&](gpu::Frame& f) {
            gpu::mirror_capture_set(cap);
            gpu::mirror_begin_submit(f, true);
            draws(f);
            gpu::memory_barrier(f.cb);
            gpu::mirror_capture_end(f.cb);
            gpu::mirror_end_submit();
            late();
        });
    };
    const uint64_t at = 4 * MiB + 32 * 1024;   // 32 KB there, 32 KB of the next granule
    CHECK(VirtualFree(mem + 4 * MiB + kGranule, kGranule, MEM_DECOMMIT));
    const uint64_t before = gpu::guest_gone_reads();
    frame([] {}, [&](gpu::Frame& f) {
        const gpu::BufRef b = gpu::resolve_storage_read(f, p->gpu_base + at, 65536);
        CHECK(b.ok);
        const VkBufferCopy c{b.offset, 0, 65536};
        if (b.ok) vkCmdCopyBuffer(f.cb, b.buffer, seen.buffer, 1, &c);
    });
    const auto* o = static_cast<const uint8_t*>(seen.mapped);
    CHECK(o[0] == 0x11 && o[32767] == 0x11 && o[32768] == 0 && o[65535] == 0);
    CHECK(gpu::guest_gone_reads() > before);
    // a result over the gap, and one whose memory goes while the GPU works
    frame([&] { CHECK(VirtualFree(mem + 8 * MiB + kGranule, kGranule, MEM_DECOMMIT)); }, [&](gpu::Frame& f) {
        const gpu::BufRef w = gpu::resolve_command(p->gpu_base + 8 * MiB + 32 * 1024, 65536, true);
        CHECK(w.ok);
        if (w.ok) vkCmdFillBuffer(f.cb, w.buffer, w.offset, 65536, 0x44444444u);
    });
    gpu::finish();
    CHECK(mem[8 * MiB + 32 * 1024 - 1] == 0x11 && mem[8 * MiB + 32 * 1024] == 0x44 && mem[8 * MiB + kGranule - 1] == 0x44);
    CHECK(mem[8 * MiB + 2 * kGranule] == 0x11);
    r.dev->destroy_buffer(seen);
    pool_unregister(p.get());
    p->dead.store(true);
    p = Ref<MemoryPool>();
    gpu::finish();
    gpu::run_on_render_thread([] { gpu::flush_deferred_destroys(); });
    for (uint64_t o2 = 0; o2 < kBytes; o2 += kGranule) CHECK(VirtualFree(mem + o2, 0, MEM_RELEASE));
    teardown(r);
}
#endif

}  // namespace unshared

#ifdef _WIN32
NXTEST(oversized_pool_copies_split_nv12_frame_to_tail) {
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    constexpr size_t bytes = 0xa031c000ull;
    constexpr size_t frame = 0xbdd800;
    constexpr size_t start = 0x1f68100;
    constexpr size_t tail = 0x80000000ull;
    const auto limit = r.dev->limits_ext().max_buffer_size;
    std::printf("    GPU %s, maxBufferSize %llu\n", r.dev->properties().deviceName, static_cast<unsigned long long>(limit));
    if (!r.dev->features().external_memory_host || !limit || limit >= bytes) {
        teardown(r);
        nxtest::skip("requires host imports and a buffer limit below the reported pool size");
        return;
    }
    auto* mem = static_cast<uint8_t*>(alloc_page_aligned(bytes));
    CHECK(mem != nullptr);
    if (!mem) {
        teardown(r);
        return;
    }
    Ref<MemoryPool> p(new MemoryPool());
    p->base = mem;
    p->size = bytes;
    p->gpu_base = reinterpret_cast<uint64_t>(mem);
    p->flags = NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED;
    pool_register(p.get());
    for (size_t i = 0; i < frame; ++i) mem[start + i] = static_cast<uint8_t>(i % 251);
    bool submitted = false;
    gpu::run_on_render_thread([&] {
        const auto addr = p->gpu_base + start;
        const auto first = gpu::resolve_buffer(addr, 4);
        const auto dst = gpu::resolve_buffer(p->gpu_base + tail, frame);
        const auto last = gpu::resolve_buffer(p->gpu_base + bytes - 4, 4);
        CHECK(first.ok && dst.ok && last.ok);
        if (!first.ok || !dst.ok || !last.ok) return;
        const auto copies = gpu::plan_pool_copy(addr, frame, first, false, [](uint64_t a, uint64_t n) { return gpu::resolve_buffer(a, n); });
        CHECK(!copies.empty());
        if (copies.empty()) return;
        std::printf("    NV12 copy regions: %zu\n", copies.size());
        const auto reverse = gpu::plan_pool_copy(addr, frame, first, true, [](uint64_t a, uint64_t n) { return gpu::resolve_buffer(a, n); });
        CHECK_EQ(reverse.size(), copies.size());
        for (size_t i = 0; i < copies.size() && i < reverse.size(); ++i) {
            CHECK_EQ(reverse[i].region.srcOffset, copies[i].region.dstOffset);
            CHECK_EQ(reverse[i].region.dstOffset, copies[i].region.srcOffset);
        }
        if (first.avail < frame) {
            CHECK(copies.size() >= 2);
            CHECK(gpu::plan_pool_copy(addr, frame, first, false,
                                      [](uint64_t, uint64_t) { return gpu::BufRef{}; }).empty());
        }
        CHECK(gpu::plan_pool_copy(p->gpu_base + bytes - 4, 8, last, true, [](uint64_t a, uint64_t n) { return gpu::resolve_buffer(a, n); }).empty());
        submitted = r.dev->submit_once([&](VkCommandBuffer cb) {
            for (const auto& copy : copies) {
                auto region = copy.region;
                region.dstOffset += dst.offset;
                vkCmdCopyBuffer(cb, copy.buffer, dst.buffer, 1, &region);
            }
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &barrier, 0, nullptr, 0, nullptr);
        });
    });
    CHECK(submitted);
    CHECK(std::memcmp(mem + start, mem + tail, frame) == 0);
    pool_unregister(p.get());
    p->dead.store(true);
    p = Ref<MemoryPool>();
    teardown(r);
    free_page_aligned(mem);
}
#endif

// A game's start code sets defaults ("auto" and the like) after the back end is up: they must still count.
namespace late {
NXTEST_GROUP(gfx_nvn_pool_late_setting)

NXTEST(a_capture_setting_made_after_the_back_end_started_counts) {
    nxtest::clear_env("NXRT_NVN_MIRROR_CAPTURE");   // it would win
    Rig r;
    if (!bring_up(r)) {
        CHECK(false);
        return;
    }
    nxrt::config_set("nvn", "mirror_capture", "1");
    CHECK(gpu::mirror_capture_on());
    teardown(r);
}
}  // namespace late
