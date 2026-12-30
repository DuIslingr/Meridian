// SPDX-License-Identifier: GPL-3.0-or-later
// Memory of our own in the place of a part of a pool that the driver does not take: amdgpu shares at most half of the RAM, and some drivers have no
// VK_EXT_external_memory_host. The GPU works on a buffer; `last` holds the bytes on which the buffer and the pool agreed last. A word of the pool that
// differs from it was written by the CPU, a word of the buffer that does was written by the GPU, so no write has to be announced.
// (The refusal and what it costs: SavageWindRecomp fork da55731240, MIT; no code taken.)
#include "nvn_pool_standin.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

#include "nvn_gpu_internal.h"

namespace nxrt::nvn::be::gpu {

constexpr uint64_t kPage = 4096;

struct StandIn {
    uint8_t* pool = nullptr;
    uint64_t size = 0;
    gfx::Buffer buf;
    uint8_t* last = nullptr;             // calloc: only the pages in use take memory
    std::vector<uint64_t> used_at;       // per page: the submission that used it last (0: never, the buffer holds nothing yet)
};

namespace {
struct Used { uint64_t serial; StandIn* s; uint64_t first, end; };   // pages
std::mutex g_mu;                          // everything here
std::deque<Used> g_used;                  // in serial order
std::atomic<uint64_t> g_first{UINT64_MAX};     // serial of the first of them

// Words of `now` that differ from `last` go into `last` and `to`.
void take(const uint8_t* now, uint8_t* last, uint8_t* to) {
    if (std::memcmp(now, last, kPage) == 0) return;
    for (uint64_t i = 0; i < kPage;) {
        if (std::memcmp(now + i, last + i, 4) == 0) { i += 4; continue; }
        uint64_t e = i + 4;
        while (e < kPage && std::memcmp(now + e, last + e, 4) != 0) e += 4;
        std::memcpy(last + i, now + i, e - i);
        std::memcpy(to + i, now + i, e - i);
        i = e;
    }
}
}  // namespace

StandIn* standin_create(uint8_t* at, uint64_t size, VkBufferUsageFlags usage) {
    auto* s = new StandIn;
    s->pool = at;
    s->size = size;
    s->last = static_cast<uint8_t*>(std::calloc(size / kPage, kPage));
    if (!s->last || device().create_buffer(size, usage, gfx::MemoryUse::Readback, &s->buf, "nvn pool stand-in") != VK_SUCCESS || !s->buf.mapped) {
        standin_destroy(s);
        return nullptr;
    }
    s->used_at.assign(static_cast<size_t>(size / kPage), 0);
    return s;
}

void standin_destroy(StandIn* s) {
    if (!s) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        std::erase_if(g_used, [s](const Used& u) { return u.s == s; });
        g_first.store(g_used.empty() ? UINT64_MAX : g_used.front().serial, std::memory_order_release);
    }
    if (s->buf.buffer) device().destroy_buffer(s->buf);
    std::free(s->last);
    delete s;
}

VkBuffer standin_buffer(const StandIn* s) { return s->buf.buffer; }

void standin_use(StandIn* s, uint64_t off, uint64_t size, uint64_t serial, bool recording) {
    if (off >= s->size) return;
    const uint64_t first = off / kPage, end = (std::min(off + std::max<uint64_t>(size, 1), s->size) + kPage - 1) / kPage;
    uint8_t* mapped = static_cast<uint8_t*>(s->buf.mapped);
    bool added = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        alignas(16) uint8_t now[kPage];
        for (uint64_t p = first; p < end; ++p) {
            uint64_t& at = s->used_at[static_cast<size_t>(p)];
            if (recording && at == serial) continue;
            const uint64_t o = p * kPage;
            pool_bytes_read(now, s->pool + o, kPage);           // zeros where the memory is gone
            if (at) take(now, s->last + o, mapped + o);
            else {
                std::memcpy(s->last + o, now, kPage);
                std::memcpy(mapped + o, now, kPage);
            }
            at = std::max<uint64_t>(serial, 1);
            if (!g_used.empty() && g_used.back().s == s && g_used.back().serial == serial && g_used.back().end == p) g_used.back().end = p + 1;
            else g_used.push_back({serial, s, p, p + 1});
            added = true;
        }
        if (added && g_first.load(std::memory_order_relaxed) == UINT64_MAX) g_first.store(serial, std::memory_order_release);
    }
    if (added) writeback_expect(serial);
}

bool standin_in_use(const StandIn* s) {
    std::lock_guard<std::mutex> lk(g_mu);
    return std::any_of(g_used.begin(), g_used.end(), [s](const Used& u) { return u.s == s; });
}

void standin_apply(uint64_t done) {
    if (g_first.load(std::memory_order_acquire) > done) return;
    std::lock_guard<std::mutex> lk(g_mu);
    while (!g_used.empty() && g_used.front().serial <= done) {
        const Used u = g_used.front();
        g_used.pop_front();
        const uint8_t* mapped = static_cast<const uint8_t*>(u.s->buf.mapped);
        for (uint64_t o = u.first * kPage; o < u.end * kPage; o += kPage) {
            uint8_t* last = u.s->last + o;
            if (std::memcmp(mapped + o, last, kPage) == 0) continue;
            for (uint64_t i = 0; i < kPage;) {
                if (std::memcmp(mapped + o + i, last + i, 4) == 0) { i += 4; continue; }
                uint64_t e = i + 4;
                while (e < kPage && std::memcmp(mapped + o + e, last + e, 4) != 0) e += 4;
                std::memcpy(last + i, mapped + o + i, e - i);
                pool_bytes_write(u.s->pool + o + i, last + i, static_cast<size_t>(e - i));
                i = e;
            }
        }
    }
    g_first.store(g_used.empty() ? UINT64_MAX : g_used.front().serial, std::memory_order_release);
}

}  // namespace nxrt::nvn::be::gpu
