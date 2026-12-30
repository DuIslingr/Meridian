// SPDX-License-Identifier: GPL-3.0-or-later
// Registry of lifted modules (nxmodule.h) and import resolution for host_import(c, import_id).
// Pattern: smo-recomp runtime/core/hostrt.c (module tables registered at start-up, imports bound by name); the (module index, symbol)
// addressing is the lifter's ABI 2 (recomp/include/nxrecomp/ctx.h NX_IMPORT_ID).
#include "nxrt/nxmodule.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "nxrt/dispatch.h"
#include "nxrt/gauge.h"
#include "nxrt/log.h"
#include "nxrt/module.h"
#include "nxrt/tl_counts.h"

namespace nxrt {
namespace {

constexpr uint32_t kMaxModules = 1u << (32 - 20);   // NX_IMPORT_ID keeps the module index in the top 12 bits

struct FastImport {
    std::atomic<GuestFn> fn{nullptr};
    const char* name = nullptr;
};

struct Entry {
    std::atomic<uint64_t> order{0};                   // counts up with every registration
    const NxModule* nx = nullptr;
    Module* image = nullptr;
    std::unique_ptr<std::atomic<uint64_t>[]> cache;   // per DynSym: resolved target, 0 = not resolved yet
    std::unique_ptr<FastImport[]> fns;                // per DynSym: cache-line-packed (fn, name) for host_import fast path
    std::atomic<uint32_t> fns_gen{0};                 // g_fns_gen when fns was last valid
    size_t ncache = 0;
    std::vector<uint32_t> exports;                    // the defined symbols by name: open addressing, index + 1 of a DynSym, 0 = free
};

uint32_t name_hash(const char* s) {
    uint32_t h = 2166136261u;                         // FNV-1a
    for (; *s; s++) h = (h ^ static_cast<unsigned char>(*s)) * 16777619u;
    return h ^ (h >> 15);
}

void index_exports(Entry& e) {
    size_t n = 0;
    for (int i = 0; i < e.nx->nsyms; i++) n += e.nx->syms[i].defined && e.nx->syms[i].name;
    size_t size = 16;
    while (size < n * 2) size *= 2;
    e.exports.assign(size, 0);
    for (int i = 0; i < e.nx->nsyms; i++) {
        const DynSym& s = e.nx->syms[i];
        if (!s.defined || !s.name) continue;
        size_t at = name_hash(s.name) & (size - 1);
        while (e.exports[at] && std::strcmp(e.nx->syms[e.exports[at] - 1].name, s.name) != 0) at = (at + 1) & (size - 1);
        if (!e.exports[at]) e.exports[at] = static_cast<uint32_t>(i) + 1;      // the first of a name counts
    }
}

constexpr size_t kMaxListed = 256;                    // the program's 13 at most, and the 64 a game may have loaded besides at one time
std::mutex g_lock;                                    // registration and removal; lookups are lock free
std::vector<std::unique_ptr<Entry>> g_owned;          // every entry ever made: a reader may hold one of a module that has just been removed
std::atomic<Entry*> g_list[kMaxListed];               // registration order, for lock-free readers: [0, g_count), null where one was removed
std::atomic<size_t> g_count{0};
std::atomic<bool> g_out_of_order{false};              // a place in the middle was used again: Entry::order says who came first
uint64_t g_registered = 0;                            // under g_lock
std::atomic<uint64_t> g_gen{0};                       // a module came or went, or a symbol was overridden: an answer from before is not kept
std::atomic<Entry*> g_by_index[kMaxModules];
// Imports through the registry, counted per thread (tl_counts.h): every guest thread calls imports at a high rate, and one shared
// counter made each call a cache-line transfer between cores (host_import was 8.3 % of the game thread's busy samples in the plains
// flame graph, and _Atomic_integral a further 5.2 %).
struct ImportCountTag {};
TlCounts<1, ImportCountTag> g_import_counts;
std::atomic<uint32_t> g_fns_gen{1};                    // bumped when a lifted function is replaced: every Entry::fns is stale
std::mutex g_type_lock;                               // resolved imported typeinfo slots (ABI 3 NxEh.type_syms), keyed by slot address
std::unordered_map<const uint64_t*, uint64_t> g_type_cache;

// ---- gauges (include/nxrt/gauge.h) ----
// Removes its gauge when this file's statics are torn down (declared after them, so it goes first).
struct GaugeHook {
    const char* name;
    GaugeHook(const char* n, std::function<int64_t()> f) : name(n) { nxrt::gauge_register(n, std::move(f)); }
    ~GaugeHook() { nxrt::gauge_unregister(name); }
};
size_t listed() {
    size_t n = 0;
    for (size_t k = 0, end = g_count.load(std::memory_order_acquire); k < end; k++) n += g_list[k].load(std::memory_order_acquire) != nullptr;
    return n;
}
GaugeHook gauge_nx_modules("core.nx_modules", [] { return static_cast<int64_t>(listed()); });
GaugeHook gauge_import_calls("core.import_calls", [] { return static_cast<int64_t>(g_import_counts.total()); });
GaugeHook gauge_type_cache("core.type_cache", [] {   // resolved typeinfo slots (only grows)
    std::lock_guard<std::mutex> lk(g_type_lock);
    return static_cast<int64_t>(g_type_cache.size());
});

Entry* by_index(uint32_t index) { return index < kMaxModules ? g_by_index[index].load(std::memory_order_acquire) : nullptr; }

void invalidate_caches_locked() {
    g_gen.fetch_add(1, std::memory_order_acq_rel);
    for (size_t k = 0; k < g_count.load(); k++) {
        Entry* e = g_list[k].load();
        if (!e) continue;
        for (size_t i = 0; i < e->ncache; i++) e->cache[i].store(0, std::memory_order_relaxed);
        for (size_t i = 0; i < e->ncache; i++) e->fns[i].fn.store(nullptr, std::memory_order_relaxed);
    }
    std::lock_guard<std::mutex> lk(g_type_lock);
    g_type_cache.clear();
}

RegResult refuse(RegStatus st, const NxModule* nx, const char* fmt, ...) {
    char buf[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    RegResult r;
    r.status = st;
    r.message = buf;
    NXLOG_E("loader", "lifted module %s refused: %s", nx && nx->name ? nx->name : "(null)", buf);
    return r;
}

// Cheap structural checks of a descriptor (the arrays' lengths are only known for fns, syms and resume).
const char* validate(const NxModule* nx) {
    if (!nx->name) return "null name";
    if (nx->nfns < 0 || nx->nsyms < 0 || nx->nresume < 0) return "negative table length";
    if ((nx->nfns && !nx->fns) || (nx->nsyms && !nx->syms) || (nx->nresume && !nx->resume)) return "null table with a non-zero length";
    if (nx->text_end < nx->base) return "text_end below base";
    if (nx->index >= kMaxModules) return "module index does not fit an import id (12 bits)";
    for (int i = 0; i < nx->nfns; i++) {
        if (!nx->fns[i].fn) return "null function pointer in the function table";
        if (nx->fns[i].addr - nx->base >= nx->text_end - nx->base) return "function address outside [base, text_end)";
        if (i && nx->fns[i - 1].addr >= nx->fns[i].addr) return "function table not strictly sorted by address";
    }
    for (int i = 1; i < nx->nresume; i++)
        if (nx->resume[i - 1].pad > nx->resume[i].pad) return "resume table not sorted by pad";
    if (nx->eh)
        for (int i = 1; i < nx->eh->nfdes; i++)
            if (nx->eh->fdes[i - 1].start > nx->eh->fdes[i].start) return "FDE table not sorted";
    return nullptr;
}

// The first module that defines `name`, in the order they were registered, as in the console's linker. Through each module's index: with a module loaded or unloaded every
// import is looked up again (a game that loads one per scene), and reading all names of all modules for each took milliseconds.
uint64_t find_export(const char* name, const NxModule* except) {
    const uint32_t hash = name_hash(name);
    const bool look_at_all = g_out_of_order.load(std::memory_order_acquire);
    uint64_t found = 0, order = ~0ull;
    for (size_t k = 0, n = g_count.load(std::memory_order_acquire); k < n; k++) {
        Entry* e = g_list[k].load(std::memory_order_acquire);
        if (!e || e->nx == except || e->order.load(std::memory_order_acquire) > order) continue;
        const size_t mask = e->exports.size() - 1;
        for (size_t at = hash & mask; const uint32_t i = e->exports[at]; at = (at + 1) & mask)
            if (std::strcmp(e->nx->syms[i - 1].name, name) == 0) {
                found = nxmodule_symbol_address(e->nx, static_cast<int>(i - 1));
                if (!look_at_all) return found;
                order = e->order.load(std::memory_order_acquire);
                break;
            }
    }
    return found;
}

}  // namespace

std::string nxmodule_other_build(const Module& m, const NxModule& nx, const char* build_id) {
    if (!build_id || !*build_id || m.build_id().empty()) return {};
    if (m.build_id() != build_id) return "build id " + m.build_id().substr(0, 40) + " instead of " + std::string(build_id).substr(0, 40);
    const uint64_t want = nx.text_end - nx.base;
    if (m.text_end() != want) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "its code is 0x%llx bytes long instead of 0x%llx", static_cast<unsigned long long>(m.text_end()),
                      static_cast<unsigned long long>(want));
        return buf;
    }
    return {};
}

RegResult nxmodule_register(Module* image, const NxModule* nx, uint32_t abi_version) {
    if (!nx) return refuse(RegStatus::Invalid, nx, "null descriptor");
    if (abi_version != kAbiVersion)
        return refuse(RegStatus::AbiMismatch, nx, "lifted against ABI version %u, this runtime implements version %u (re-lift the module)", abi_version, kAbiVersion);
    if (const char* why = validate(nx)) return refuse(RegStatus::Invalid, nx, "%s", why);

    std::lock_guard<std::mutex> lk(g_lock);
    if (by_index(nx->index)) return refuse(RegStatus::DuplicateIndex, nx, "module index %u is already registered (%s)", nx->index, g_by_index[nx->index].load()->nx->name);
    for (size_t k = 0; k < g_count.load(); k++) {
        const Entry* other = g_list[k].load();
        if (!other) continue;
        const NxModule* o = other->nx;
        if (nx->base < o->text_end && o->base < nx->text_end)
            return refuse(RegStatus::DuplicateRange, nx, "code range 0x%llx..0x%llx overlaps module %s", static_cast<unsigned long long>(nx->base),
                          static_cast<unsigned long long>(nx->text_end), o->name);
    }
    size_t at = g_count.load();                       // behind the others, while there is room
    if (at == kMaxListed) {
        for (at = 0; at < kMaxListed && g_list[at].load(); at++) {}
        g_out_of_order.store(true, std::memory_order_release);
    }
    if (at == kMaxListed) return refuse(RegStatus::Invalid, nx, "more than %zu modules", kMaxListed);

    RegResult r;
    if (image) {
        r.functions = module_register_functions(image, nx->fns, static_cast<size_t>(nx->nfns));
    } else {
        for (int i = 0; i < nx->nfns; i++) {
            fn_register(nx->fns[i].addr, nx->fns[i].fn);
            r.functions++;
        }
    }
    Entry* e = nullptr;
    for (auto& old : g_owned)
        if (old->nx == nx) e = old.get();             // loaded before
    if (!e) {
        g_owned.push_back(std::make_unique<Entry>());
        e = g_owned.back().get();
        e->nx = nx;
        e->ncache = static_cast<size_t>(nx->nsyms);
        e->cache = std::make_unique<std::atomic<uint64_t>[]>(e->ncache ? e->ncache : 1);
        e->fns = std::make_unique<FastImport[]>(e->ncache ? e->ncache : 1);
        for (size_t i = 0; i < e->ncache; ++i) e->fns[i].name = nx->syms[i].name;
        e->fns_gen.store(g_fns_gen.load());
        index_exports(*e);
    }
    e->order.store(++g_registered, std::memory_order_release);
    g_by_index[nx->index].store(e, std::memory_order_release);
    g_list[at].store(e, std::memory_order_release);
    if (at == g_count.load()) g_count.store(at + 1, std::memory_order_release);
    invalidate_caches_locked();
    NXLOG_I("loader", "registered lifted module %s (index %u): %zu of %d functions, %d dynamic symbols, %d resume pads, unwind tables %s", nx->name, nx->index,
            r.functions, nx->nfns, nx->nsyms, nx->nresume, nx->eh ? "yes" : "no");
    return r;
}

bool nxmodule_unregister(const NxModule* nx) {
    std::lock_guard<std::mutex> lk(g_lock);
    size_t at = 0;
    const size_t n = g_count.load();
    while (at < n && !(g_list[at].load() && g_list[at].load()->nx == nx)) at++;
    if (!nx || at == n) return false;
    Entry* e = g_list[at].load();
    g_list[at].store(nullptr, std::memory_order_release);
    size_t end = n;
    while (end && !g_list[end - 1].load()) end--;         // no empty places behind the last one
    g_count.store(end, std::memory_order_release);
    g_by_index[nx->index].store(nullptr, std::memory_order_release);
    fn_unregister(nx->fns, static_cast<size_t>(nx->nfns));
    for (size_t i = 0; i < e->ncache; i++) {          // it is not in the list any more, which invalidate_caches_locked walks
        e->cache[i].store(0, std::memory_order_relaxed);
        e->fns[i].fn.store(nullptr, std::memory_order_relaxed);
    }
    invalidate_caches_locked();
    NXLOG_I("loader", "lifted module %s (index %u) is gone", nx->name, nx->index);
    return true;
}

size_t module_register_nxmodule(Module* m, const NxModule* nx) { return nxmodule_register(m, nx, kAbiVersion).functions; }

const NxModule* nxmodule_by_index(uint32_t index) {
    Entry* e = by_index(index);
    return e ? e->nx : nullptr;
}

const NxModule* nxmodule_by_name(const char* name) {
    for (size_t k = 0, n = g_count.load(std::memory_order_acquire); k < n; k++) {
        const Entry* e = g_list[k].load(std::memory_order_acquire);
        if (!e) continue;
        const NxModule* nx = e->nx;
        if (nx->name && std::strcmp(nx->name, name) == 0) return nx;
    }
    return nullptr;
}

const NxModule* nxmodule_at(uint64_t addr) {
    for (size_t k = 0, n = g_count.load(std::memory_order_acquire); k < n; k++) {
        const Entry* e = g_list[k].load(std::memory_order_acquire);
        if (!e) continue;
        const NxModule* nx = e->nx;
        if (addr - nx->base < nx->text_end - nx->base) return nx;
    }
    return nullptr;
}

std::vector<const NxModule*> nxmodules() {
    std::vector<const NxModule*> v;
    for (size_t k = 0, n = g_count.load(std::memory_order_acquire); k < n; k++)
        if (const Entry* e = g_list[k].load(std::memory_order_acquire)) v.push_back(e->nx);
    return v;
}

void nxmodules_clear() {
    std::lock_guard<std::mutex> lk(g_lock);
    for (auto& s : g_by_index) s.store(nullptr);
    g_count.store(0);
    g_out_of_order.store(false);
    for (auto& s : g_list) s.store(nullptr);
    g_owned.clear();
    g_gen.fetch_add(1);
    g_import_counts.clear();
    std::lock_guard<std::mutex> tk(g_type_lock);
    g_type_cache.clear();
}

uint64_t nxmodule_symbol_address(const NxModule* nx, int sym) {
    if (!nx || sym < 0 || sym >= nx->nsyms || !nx->syms[sym].defined) return 0;
    return nx->syms[sym].value;      // ABI 3: a guest address for every defined symbol (TLS offsets and SHN_ABS numbers stay raw)
}

bool nxmodule_type_address(const NxModule* nx, const NxFde* fde, uint32_t filter, uint64_t* out) {
    *out = 0;
    if (!nx || !nx->eh || !fde || filter == 0) return false;
    const NxEh* eh = nx->eh;
    const uint64_t* slot = eh->types + fde->type_first + filter - 1;
    if (*slot || !eh->type_syms) { *out = *slot; return true; }        // final address, or 0 = catch(...)
    const int32_t sym = eh->type_syms[fde->type_first + filter - 1];
    if (sym < 0) return true;                                          // 0 with no symbol: catch(...)
    if (sym >= nx->nsyms || !nx->syms[sym].name) return false;
    const uint64_t gen = g_gen.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lk(g_type_lock);
    auto it = g_type_cache.find(slot);
    if (it != g_type_cache.end()) { *out = it->second; return it->second != 0; }
    uint64_t a = nxmodule_find_export(nx->syms[sym].name, nx);         // the typeinfo is an import: the module that defines it
    if (!a) NXLOG_W("loader", "typeinfo %s imported by %s is defined by no registered module: the clause matches nothing", nx->syms[sym].name, nx->name);
    if (g_gen.load(std::memory_order_acquire) == gen) g_type_cache.emplace(slot, a);   // a change clears the cache after it raised the number
    *out = a;
    return a != 0;
}

uint64_t nxmodule_find_export(const char* name, const NxModule* except) { return find_export(name, except); }

const char* import_name(uint32_t import_id) {
    const NxModule* nx = nxmodule_by_index(NX_IMPORT_MODULE(import_id));
    uint32_t sym = NX_IMPORT_SYM(import_id);
    return nx && sym < static_cast<uint32_t>(nx->nsyms) && nx->syms[sym].name ? nx->syms[sym].name : "";
}

namespace {
// The answer for symbol `sym` of e, found and remembered.
uint64_t resolve_import(Entry* e, uint32_t sym) {
    const uint64_t gen = g_gen.load(std::memory_order_acquire);
    const char* name = e->nx->syms[sym].name;
    uint64_t target = 0;
    if (module_symbol_overridden(name)) {
        target = hle_address(name);                                    // the host replaces this symbol everywhere
    } else {
        target = nxmodule_find_export(name, e->nx);                    // a lifted function of another module
        if (!target) {
            uint64_t a = module_find_symbol(name);                     // an ELF symbol of another mapped image that is a registered function
            if (a && fn_lookup(a)) target = a;
        }
        if (!target) target = hle_address(name);                       // HLE handler, else a logging stub
    }
    // A module that came or went meanwhile may have made the answer wrong: then the next call looks again.
    std::lock_guard<std::mutex> lk(g_lock);
    if (g_gen.load(std::memory_order_relaxed) == gen) e->cache[sym].store(target, std::memory_order_release);
    return target;
}
}  // namespace

uint64_t import_resolve(uint32_t import_id) {
    Entry* e = by_index(NX_IMPORT_MODULE(import_id));
    uint32_t sym = NX_IMPORT_SYM(import_id);
    if (!e || sym >= e->ncache || !e->nx->syms[sym].name) return 0;
    const uint64_t hit = e->cache[sym].load(std::memory_order_acquire);
    return hit ? hit : resolve_import(e, sym);
}

GuestFn import_fn(uint32_t import_id, const char** name) {
    Entry* e = by_index(NX_IMPORT_MODULE(import_id));
    const uint32_t sym = NX_IMPORT_SYM(import_id);
    if (__builtin_expect(!e || sym >= e->ncache, 0)) return nullptr;
    const FastImport& fi = e->fns[sym];
    GuestFn f = fi.fn.load(std::memory_order_acquire);
    if (__builtin_expect(!f || e->fns_gen.load(std::memory_order_relaxed) != g_fns_gen.load(std::memory_order_relaxed), 0)) return nullptr;
    *name = fi.name;
    return f;
}

bool import_fast_call(Ctx* c, uint32_t import_id) {
    Entry* e = by_index(NX_IMPORT_MODULE(import_id));
    const uint32_t sym = NX_IMPORT_SYM(import_id);
    if (__builtin_expect(!e || sym >= e->ncache, 0)) return false;
    const FastImport& fi = e->fns[sym];
    GuestFn f = fi.fn.load(std::memory_order_acquire);
    if (__builtin_expect(!f || e->fns_gen.load(std::memory_order_relaxed) != g_fns_gen.load(std::memory_order_relaxed), 0)) return false;
    g_import_counts.add(0);
    const char* saved_name = c->in_import;
    const uint64_t saved_from = c->import_from;
    c->in_import = fi.name;
    c->import_from = c->x[30] - 4;
    f(c);
    c->in_import = saved_name;
    c->import_from = saved_from;
    return true;
}

void import_fn_fill(uint32_t import_id, uint64_t target) {
    Entry* e = by_index(NX_IMPORT_MODULE(import_id));
    const uint32_t sym = NX_IMPORT_SYM(import_id);
    if (!e || sym >= e->ncache || !target || hle_is_thunk(target) || !e->nx->syms[sym].name) return;
    const uint32_t gen = g_fns_gen.load(std::memory_order_acquire);
    if (e->fns_gen.load(std::memory_order_acquire) != gen) {
        std::lock_guard<std::mutex> lk(g_lock);
        if (e->fns_gen.load() != gen) {
            for (size_t i = 0; i < e->ncache; i++) e->fns[i].fn.store(nullptr, std::memory_order_relaxed);
            e->fns_gen.store(gen, std::memory_order_release);
        }
    }
    const GuestFn fn = fn_lookup(target);
    if (!fn) return;
    std::lock_guard<std::mutex> lk(g_lock);           // against a module that goes: it raises the number and then clears
    if (g_fns_gen.load(std::memory_order_acquire) == gen && e->cache[sym].load(std::memory_order_relaxed) == target)
        e->fns[sym].fn.store(fn, std::memory_order_release);
}

void import_fns_invalidate() { g_fns_gen.fetch_add(1, std::memory_order_acq_rel); }
uint64_t import_resolve_named(uint32_t import_id, const char** out_name) {
    Entry* e = by_index(NX_IMPORT_MODULE(import_id));
    uint32_t sym = NX_IMPORT_SYM(import_id);
    if (!e || sym >= e->ncache || !e->nx->syms[sym].name) {
        if (out_name) *out_name = "";
        return 0;
    }
    if (out_name) *out_name = e->nx->syms[sym].name;
    g_import_counts.add(0);
    const uint64_t hit = e->cache[sym].load(std::memory_order_acquire);
    return hit ? hit : resolve_import(e, sym);
}

void import_cache_invalidate() {
    std::lock_guard<std::mutex> lk(g_lock);
    invalidate_caches_locked();
}

uint64_t import_calls() { return g_import_counts.total(); }

namespace detail {
void count_import() { g_import_counts.add(0); }
}  // namespace detail

}  // namespace nxrt
