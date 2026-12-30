// SPDX-License-Identifier: GPL-3.0-or-later
// Guest/host object binding and the memory pool registry (GPU address -> pool).
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "../../core/guest_word.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nvn_cmd.h"
#include "nvn_core.h"

namespace nxrt::nvn::be {

namespace {
// Which guest object holds the reference of a host object. Never destroyed: games finalize things while the process ends.
struct Owners {
    std::mutex mu;
    std::unordered_map<const Obj*, void*> at;
};
Owners& owners() {
    static Owners* const o = new Owners;
    return *o;
}

// Whether the memory at `guest` (which may be gone) still names this host object.
bool still_names(const void* guest, const Obj* host) {
    const uint64_t a = reinterpret_cast<uint64_t>(guest);
    uint64_t p = 0;
    uint32_t mark = 0;
    return guest_word::load64(a + offsetof(GuestHeader, host), &p) && guest_word::load32(a + offsetof(GuestHeader, magic), &mark) &&
           p == reinterpret_cast<uint64_t>(host) && mark == guest_mark(host);
}

void wipe(GuestHeader* h) {
    h->host = nullptr;
    h->magic = 0;
    h->kind = 0;
}

// The host object whose reference the guest object holds, taken out of it.
Obj* take_owned(void* guest) {
    if (!owns_host(guest)) return nullptr;
    GuestHeader* h = static_cast<GuestHeader*>(guest);
    Obj* const old = h->host;
    {
        std::lock_guard<std::mutex> lk(owners().mu);
        owners().at.erase(old);
    }
    wipe(h);
    return old;
}
}  // namespace

bool owns_host(void* guest) {
    GuestHeader* h = static_cast<GuestHeader*>(guest);
    if (!h || !h->host || h->magic != guest_mark(h->host)) return false;
    void* first = nullptr;
    {
        std::lock_guard<std::mutex> lk(owners().mu);
        const auto it = owners().at.find(h->host);
        if (it != owners().at.end()) {
            if (it->second == guest) return true;
            first = it->second;
            if (!still_names(first, h->host)) {         // moved here
                it->second = guest;
                return true;
            }
        }
    }
    // A copy of an object that is still there, or (first == null) of one that was finalized.
    static std::atomic<int> told{0};
    if (told.fetch_add(1, std::memory_order_relaxed) < 5)
        NXLOG_I("nvn", "the game finalized or made anew a copy (%p) of the object of kind %u at %p: only the copy goes", guest, h->kind, first);
    wipe(h);
    return false;
}

bool holds_host(const void* guest) {
    const GuestHeader* h = static_cast<const GuestHeader*>(guest);
    if (!h || !h->host || h->magic != guest_mark(h->host)) return false;
    std::lock_guard<std::mutex> lk(owners().mu);
    const auto it = owners().at.find(h->host);
    return it != owners().at.end() && (it->second == guest || !still_names(it->second, h->host));
}

void bind_guest(void* guest, Obj* obj) {
    GuestHeader* h = static_cast<GuestHeader*>(guest);
    Obj* const old = take_owned(guest);
    {
        std::lock_guard<std::mutex> lk(owners().mu);
        owners().at[obj] = guest;
    }
    h->host = obj;
    h->kind = static_cast<uint32_t>(obj->kind);
    h->magic = guest_mark(obj);
    if (old) old->unref();
}

void unbind_guest(void* guest) {
    if (Obj* const old = take_owned(guest)) old->unref();
}

namespace {
std::shared_mutex g_pool_mu;
std::map<uint64_t, MemoryPool*> g_pools;   // gpu_base -> pool
std::atomic<uint64_t> g_pool_gen{0};       // moves with every registration and removal (pool_lookup's per-thread cache)

// Gauge (nxrt/gauge.h). The callback takes g_pool_mu; it is removed before the map is destroyed.
struct PoolGauges {
    PoolGauges() {
        nxrt::gauge_register("nvn.pool_registry", [] {
            std::shared_lock<std::shared_mutex> lk(g_pool_mu);
            return static_cast<int64_t>(g_pools.size());
        });
    }
    ~PoolGauges() { nxrt::gauge_unregister("nvn.pool_registry"); }
};
PoolGauges g_pool_gauges;
}  // namespace

namespace {
std::atomic<int> g_virtual_pools{0};
std::map<uint64_t, MemoryPool::VirtualMap>::iterator vmap_from(MemoryPool& vp, uint64_t off) {      // the first that ends after off
    auto it = vp.vmaps.upper_bound(off);
    if (it != vp.vmaps.begin() && std::prev(it)->first + std::prev(it)->second.size > off) --it;
    return it;
}
}  // namespace

bool virtual_map(MemoryPool& vp, uint64_t voff, uint64_t size, MemoryPool* phys, int64_t poff) {
    const uint64_t end = voff + std::min(size, ~uint64_t{0} - voff);
    std::lock_guard<std::mutex> lk(vp.vmu);
    auto it = vmap_from(vp, voff);
    if (!phys && (it == vp.vmaps.end() || it->first >= end)) return false;
    if (phys && it != vp.vmaps.end() && it->first <= voff && it->first + it->second.size >= end && it->second.phys.get() == phys &&
        it->second.poff + static_cast<int64_t>(voff - it->first) == poff)
        return false;
    while (it != vp.vmaps.end() && it->first < end) {
        const uint64_t m0 = it->first, m1 = m0 + it->second.size;
        const MemoryPool::VirtualMap m = it->second;
        it = vp.vmaps.erase(it);
        if (m0 < voff) vp.vmaps[m0] = {voff - m0, m.phys, m.poff};
        if (m1 > end) it = vp.vmaps.insert_or_assign(end, MemoryPool::VirtualMap{m1 - end, m.phys, m.poff + static_cast<int64_t>(end - m0)}).first;
    }
    if (!phys) return true;
    it = vp.vmaps.insert_or_assign(voff, MemoryPool::VirtualMap{end - voff, Ref<MemoryPool>::share(phys), poff}).first;
    const auto continues = [](const auto& a, const auto& b) {
        return a.first + a.second.size == b.first && a.second.phys.get() == b.second.phys.get() && a.second.poff + static_cast<int64_t>(a.second.size) == b.second.poff;
    };
    if (auto next = std::next(it); next != vp.vmaps.end() && continues(*it, *next)) {
        it->second.size += next->second.size;
        vp.vmaps.erase(next);
    }
    if (it != vp.vmaps.begin())
        if (auto before = std::prev(it); continues(*before, *it)) {
            before->second.size += it->second.size;
            vp.vmaps.erase(it);
        }
    const uint64_t at = reinterpret_cast<uint64_t>(phys->base) + static_cast<uint64_t>(poff);
    vp.vphys_lo = std::min(vp.vphys_lo, at);
    vp.vphys_hi = std::max(vp.vphys_hi, at + (end - voff));
    return true;
}

void virtual_pieces(MemoryPool& vp, uint64_t lo, uint64_t hi, std::vector<VirtualPiece>& out) {
    std::lock_guard<std::mutex> lk(vp.vmu);
    for (auto it = vmap_from(vp, lo); it != vp.vmaps.end() && it->first < hi; ++it) {
        const MemoryPool::VirtualMap& m = it->second;
        const uint64_t a = std::max(lo, it->first), b = std::min(hi, it->first + m.size);
        if (a >= b || !m.phys || !m.phys->base) continue;
        const int64_t src = m.poff + static_cast<int64_t>(a - it->first);
        if (src < 0 || static_cast<uint64_t>(src) + (b - a) > m.phys->size) continue;
        out.push_back({a, b - a, m.phys->base + src, m.phys});
    }
}

bool virtual_pool_at(uint64_t address) {
    return g_virtual_pools.load(std::memory_order_acquire) > 0 && pool_lookup(address).pool != nullptr;
}

uint64_t physical_address(uint64_t virtual_address, uint64_t* avail) {
    *avail = 0;
    const PoolHit hit = pool_lookup(virtual_address);
    if (!hit.pool || !hit.pool->is_virtual) return 0;
    {
        std::lock_guard<std::mutex> lk(hit.pool->vmu);
        auto it = vmap_from(*hit.pool, hit.offset);
        if (it == hit.pool->vmaps.end() || it->first > hit.offset) return 0;
        const MemoryPool::VirtualMap& m = it->second;
        const int64_t src = m.poff + static_cast<int64_t>(hit.offset - it->first);
        if (!m.phys || !m.phys->base || src < 0 || static_cast<uint64_t>(src) >= m.phys->size) return 0;
        *avail = std::min(it->first + m.size - hit.offset, m.phys->size - static_cast<uint64_t>(src));
        return m.phys->gpu_base + static_cast<uint64_t>(src);
    }
}

bool any_virtual_pool() { return g_virtual_pools.load(std::memory_order_relaxed) > 0; }
namespace {
// size 0: whatever the memory there has. A range bound to a slot is cut at the end of its piece; other commands need all of it.
bool one_piece(uint64_t& address, uint64_t size, uint64_t* cut = nullptr) {
    if (!is_virtual_address(address)) return false;
    uint64_t avail = 0;
    const uint64_t p = physical_address(address, &avail);
    if (!p || (avail < size && !cut)) return false;
    address = p;
    if (cut) *cut = std::min(size, avail);
    return true;
}
}  // namespace
void addresses_to_physical(NVNbufferRange& r) {
    uint64_t n = r.size;
    const uint64_t was = r.address;
    uint64_t a = r.address;
    if (!one_piece(a, r.size, &n)) return;
    if (n < r.size) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) < 8)
            NXLOG_W("nvn", "a buffer of %llu bytes at 0x%llx of a virtual pool is mapped to memory in several pieces: only the first %llu bytes are bound",
                    static_cast<unsigned long long>(r.size), static_cast<unsigned long long>(was), static_cast<unsigned long long>(n));
    }
    r.address = a;
    r.size = static_cast<decltype(r.size)>(n);
}
void addresses_to_physical(P_RenderEnableCond& p) { one_piece(p.address, 32); }
void addresses_to_physical(P_DrawElements& p) { one_piece(p.index_address, static_cast<uint64_t>(p.count) << std::min(p.type, 2u)); }
void addresses_to_physical(P_DrawIndirect& p) {
    const uint64_t n = p.multi && p.max_count ? p.max_count : 1;
    one_piece(p.index_address, 0);
    one_piece(p.indirect_address, (p.stride > 0 ? static_cast<uint64_t>(p.stride) : 20) * (n - 1) + 20);
    one_piece(p.count_address, 4);
}
void addresses_to_physical(P_ClearBuffer& p) { one_piece(p.address, p.size); }
void addresses_to_physical(P_CopyBufferToBuffer& p) {
    one_piece(p.src, p.size);
    one_piece(p.dst, p.size);
}
void addresses_to_physical(P_UpdateUniformBuffer& p) {
    uint64_t a = p.address + static_cast<uint64_t>(p.offset);
    if (one_piece(a, p.size)) p.address = a - static_cast<uint64_t>(p.offset);
}
void addresses_to_physical(P_DispatchIndirect& p) { one_piece(p.address, 12); }
void addresses_to_physical(P_Counter& p) { one_piece(p.address, 16); }
void addresses_to_physical(P_ReportValue& p) { one_piece(p.address, 16); }
void addresses_to_physical(P_DrawXfb& p) { one_piece(p.control, 32); }
void addresses_to_physical(P_PushConstants& p) { one_piece(p.address, p.size); }

namespace {
// The game gives memory back (nxrt/memory.h, set_release_watch).
void note_pools_in(uint64_t addr, uint64_t size) {
    static std::atomic<int> told{0};
    if (told.load(std::memory_order_relaxed) >= 10) return;
    std::shared_lock<std::shared_mutex> lk(g_pool_mu);
    for (const auto& [base, p] : g_pools) {
        if (base >= addr + size) break;
        if (p->is_virtual || p->dead.load() || base + p->size <= addr) continue;
        if (told.fetch_add(1, std::memory_order_relaxed) < 10)
            NXLOG_W("nvn", "the game gives back memory %llx (+%llx) with the live memory pool %llx (+%llx) in it: late results of the card can land there",
                    static_cast<unsigned long long>(addr), static_cast<unsigned long long>(size), static_cast<unsigned long long>(base),
                    static_cast<unsigned long long>(p->size));
    }
}
}  // namespace

void pool_register(MemoryPool* p) {
    static const bool watching = (nxrt::mem::set_release_watch(note_pools_in), true);
    (void)watching;
    if (p->is_virtual) g_virtual_pools.fetch_add(1);
    std::unique_lock<std::shared_mutex> lk(g_pool_mu);
    g_pools[p->gpu_base] = p;
    g_pool_gen.fetch_add(1, std::memory_order_release);
}

void pool_unregister(MemoryPool* p) {
    std::unique_lock<std::shared_mutex> lk(g_pool_mu);
    auto it = g_pools.find(p->gpu_base);
    if (it != g_pools.end() && it->second == p) {
        g_pools.erase(it);
        if (p->is_virtual) g_virtual_pools.fetch_sub(1);
    }
    g_pool_gen.fetch_add(1, std::memory_order_release);
}

// Each thread keeps the pools it found (64 slots by the address's MiB), valid while no pool was registered or removed (g_pool_gen): the render thread looks up
// the same few pools thousands of times a frame, and the map walk under the shared lock was ~7 % of its time (rt agent, notes/rt.md).
// A pool's gpu_base and size are set before it is registered and never change. [nvn] pool_cache (default on).
PoolHit pool_lookup(uint64_t gpu_address) {
    // direct mapped by the address's MiB (the survey's page-keyed cache, notes/survey-perf.md #6): one compare on a hit
    struct Hit { uint64_t lo = 0, len = 0; MemoryPool* p = nullptr; };
    constexpr size_t kWays = 64;
    thread_local uint64_t c_gen = ~0ull;
    thread_local Hit c_hit[kWays];
    static const bool cache_on = nxrt::config_get_bool("nvn", "pool_cache", true);
    static const bool check = nxrt::config_get_bool("nvn", "rt_check", false);   // [nvn] rt_check: the map gives the same pool
    Hit& slot = c_hit[(gpu_address >> 20) % kWays];
    if (cache_on && c_gen == g_pool_gen.load(std::memory_order_acquire))
        if (const Hit& h = slot; gpu_address - h.lo < h.len) {
            if (check) {
                std::shared_lock<std::shared_mutex> lk(g_pool_mu);
                auto it = g_pools.upper_bound(gpu_address);
                MemoryPool* m = nullptr;
                if (it != g_pools.begin() && gpu_address < std::prev(it)->second->gpu_base + std::prev(it)->second->size) m = std::prev(it)->second;
                if (m != h.p && c_gen == g_pool_gen.load()) NXLOG_W("nvn.rtcheck", "mismatch: pool_lookup cache");
            }
            return {h.p, gpu_address - h.lo};
        }
    std::shared_lock<std::shared_mutex> lk(g_pool_mu);
    auto it = g_pools.upper_bound(gpu_address);
    if (it == g_pools.begin()) return {};
    --it;
    MemoryPool* p = it->second;
    if (gpu_address >= p->gpu_base + p->size) return {};
    if (cache_on) {
        const uint64_t gen = g_pool_gen.load(std::memory_order_relaxed);   // under the lock: the map as of this generation
        if (gen != c_gen) {
            for (Hit& h : c_hit) h = Hit();
            c_gen = gen;
        }
        slot = {p->gpu_base, p->size, p};
    }
    return {p, gpu_address - p->gpu_base};
}

}  // namespace nxrt::nvn::be
