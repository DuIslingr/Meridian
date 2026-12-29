// SPDX-License-Identifier: GPL-3.0-or-later
// S38: page write tracking (include/nxrt/write_watch.h).
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/memory.h"
#ifndef _WIN32
#include <unistd.h>
#endif
#include "nxrt/write_watch.h"
#include "test_framework.h"

NXTEST_GROUP(write_watch)

namespace {

namespace mem = nxrt::mem;
namespace ww = nxrt::mem::ww;
constexpr uint64_t kPg = 4096;
constexpr uint64_t kHeap = 64ull << 20;
constexpr uint64_t kPages = 64;

DWORD prot_of(uint64_t addr) {
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof mbi);
    return mbi.Protect & 0xff;
}

// A fresh heap with kPages committed pages at offset 0 and a region over them.
ww::Region* setup() {
    mem::shutdown();
    nxrt::config_set("memory", "heap_section", "1");   // alias views, under Wine too
    const bool ok = mem::init() && mem::heap_create(kHeap) && mem::heap_commit(0, kPages * kPg);
    nxrt::config_set("memory", "heap_section", "auto");
    if (!ok) return nullptr;
    return ww::region_create(mem::kHeapBase, kPages * kPg);
}

void teardown(ww::Region* r) {
    ww::region_destroy(r);
    mem::shutdown();
}

}  // namespace

NXTEST(arm_then_write_releases_the_page) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    CHECK_EQ(ww::region_pages(r), kPages);
    CHECK(ww::arm(r, 2, 4));
    CHECK(ww::all_valid(r, 2, 4));
    CHECK_EQ(prot_of(mem::kHeapBase + 3 * kPg), static_cast<DWORD>(PAGE_READONLY));
    std::vector<uint64_t> w;
    ww::take_written(r, w);
    CHECK(w.empty());
    const uint64_t before = ww::faults();
    *reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + 3 * kPg + 8) = 0x1234;   // faults once, then goes through
    CHECK_EQ(*reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + 3 * kPg + 8), 0x1234u);
    CHECK_EQ(ww::faults(), before + 1);
    CHECK(!ww::page_valid(r, 3));
    CHECK(ww::page_valid(r, 2) && ww::page_valid(r, 4) && ww::page_valid(r, 5));
    CHECK_EQ(prot_of(mem::kHeapBase + 3 * kPg), static_cast<DWORD>(PAGE_READWRITE));
    ww::take_written(r, w);
    CHECK(w.size() == 1 && w[0] == 3);
    ww::invalidate(r, 4, 1);                                  // the owner wrote it (GPU): not valid, still read-only
    CHECK(!ww::page_valid(r, 4));
    CHECK_EQ(prot_of(mem::kHeapBase + 4 * kPg), static_cast<DWORD>(PAGE_READONLY));
    CHECK(ww::arm(r, 2, 4));                                  // re-arming a mix of armed and released pages
    CHECK(ww::all_valid(r, 2, 4));
    teardown(r);
}

NXTEST(destroy_makes_pages_writable) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    CHECK(ww::arm(r, 0, kPages));
    ww::region_destroy(r);
    CHECK_EQ(prot_of(mem::kHeapBase), static_cast<DWORD>(PAGE_READWRITE));
    *reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + 10 * kPg) = 7;      // no region: a plain write
    mem::shutdown();
}

NXTEST(file_read_into_armed_pages) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    char tmp[MAX_PATH], path[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    GetTempFileNameA(tmp, "nww", 0, path);
    std::vector<uint8_t> data(3 * kPg);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7);
    FILE* f = std::fopen(path, "wb");
    REQUIRE(f != nullptr);
    std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING * 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    uint8_t* dst = reinterpret_cast<uint8_t*>(mem::kHeapBase + 8 * kPg);
    CHECK(ww::arm(r, 8, 3));
    DWORD got = 0;
    SetFilePointer(h, 0, nullptr, FILE_BEGIN);
    CHECK(!ReadFile(h, dst, static_cast<DWORD>(data.size()), &got, nullptr));   // what the scope is for: the kernel cannot write read-only pages
    {
        const ww::OsWriteScope ws(dst, data.size());
        CHECK(!ww::arm(r, 8, 3));                              // no arming while the read is in progress
        SetFilePointer(h, 0, nullptr, FILE_BEGIN);
        CHECK(ReadFile(h, dst, static_cast<DWORD>(data.size()), &got, nullptr) && got == data.size());
    }
    CHECK(std::memcmp(dst, data.data(), data.size()) == 0);
    CHECK(!ww::page_valid(r, 8));
    CHECK(ww::arm(r, 8, 3));                                   // the scope ended
    CloseHandle(h);
    DeleteFileA(path);
    teardown(r);
}

NXTEST(memory_module_changes_are_respected) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    CHECK(ww::arm(r, 20, 2));
    CHECK(mem::protect(mem::kHeapBase + 20 * kPg, kPg, mem::Prot::R));   // the guest's own protection wins over the tracker's
    CHECK(!ww::page_valid(r, 20));
    CHECK(ww::page_valid(r, 21));
    CHECK_EQ(prot_of(mem::kHeapBase + 20 * kPg), static_cast<DWORD>(PAGE_READONLY));
    CHECK(!ww::arm(r, 20, 1));                                 // a page the guest made read-only is not armed
    CHECK(mem::protect(mem::kHeapBase + 20 * kPg, kPg, mem::Prot::RW));
    CHECK(ww::arm(r, 20, 1));
    CHECK(mem::heap_alias(0x10000, 0x10000) != 0);             // pages 16..31 get a second view: banned
    CHECK(ww::page_banned(r, 20));
    CHECK(!ww::page_valid(r, 20) && !ww::page_valid(r, 21));
    CHECK(!ww::arm(r, 16, 1));
    CHECK_EQ(prot_of(mem::kHeapBase + 21 * kPg), static_cast<DWORD>(PAGE_READWRITE));
    CHECK(ww::arm(r, 2, 1));                                   // pages outside the alias still work
    teardown(r);
}

NXTEST(writer_thread_while_arming) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> writes{0};
    std::thread t([&] {
        uint32_t n = 0;
        while (!stop.load()) {
            for (uint64_t p = 0; p < 16; ++p) *reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + p * kPg + (n % 1024) * 4) = n;
            ++n;
            writes.fetch_add(16);
        }
    });
    int armed = 0;
    for (int i = 0; i < 3000; ++i)
        armed += ww::arm(r, static_cast<uint64_t>(i % 13), 4) ? 1 : 0;
    for (int i = 0; i < 5000 && writes.load() == 0; ++i) Sleep(1);     // the writer may start late on a loaded machine
    stop.store(true);
    t.join();
    CHECK(armed > 0);
    CHECK(writes.load() > 0);
    // Invariant: a valid page is read-only; a page that is not armed is writable.
    for (uint64_t p = 0; p < 20; ++p) {
        const DWORD pr = prot_of(mem::kHeapBase + p * kPg);
        if (ww::page_valid(r, p)) CHECK_EQ(pr, static_cast<DWORD>(PAGE_READONLY));
        CHECK(pr == PAGE_READONLY || pr == PAGE_READWRITE);
    }
    for (uint64_t p = 0; p < 16; ++p) *reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + p * kPg) = 1;   // every page still writable through faults
    for (uint64_t p = 0; p < 16; ++p) CHECK(!ww::page_valid(r, p));
    teardown(r);
}

namespace {

// The store sits in a non-inlined callee: clang-cl's SEH only models faults at call sites (see test_memory.cpp).
__declspec(noinline) void store_word(uint64_t addr) { *reinterpret_cast<volatile uint32_t*>(addr) = 0x55aa; }

__declspec(noinline) void load_word(uint64_t addr) { (void)*reinterpret_cast<volatile uint32_t*>(addr); }

// A write that may fault; true when the fault went past the tracker to the caller's own handler. (SEH needs a function without destructors.)
__declspec(noinline) bool write_passes_or_faults(uint64_t addr) {
#ifdef _WIN32
    __try {
        store_word(addr);
        return false;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
#else
    NX_TRY {
        store_word(addr);
        return false;
    } NX_SEH_CATCH_IS(EXCEPTION_ACCESS_VIOLATION, return true);
#endif
}

// The same for a read.
__declspec(noinline) bool read_passes_or_faults(uint64_t addr) {
#ifdef _WIN32
    __try {
        load_word(addr);
        return false;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
#else
    NX_TRY {
        load_word(addr);
        return false;
    } NX_SEH_CATCH_IS(EXCEPTION_ACCESS_VIOLATION, return true);
#endif
}

}  // namespace

NXTEST(foreign_fault_passes_on_at_once) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    DWORD was = 0;
    REQUIRE(VirtualProtect(reinterpret_cast<void*>(mem::kHeapBase + 30 * kPg), kPg, PAGE_READONLY, &was));   // inside the region, not armed by us
    const uint64_t faults0 = ww::faults(), waits0 = ww::fault_waits();
    CHECK(write_passes_or_faults(mem::kHeapBase + 30 * kPg + 16));          // nobody is releasing: not ours, no waiting
    CHECK(write_passes_or_faults(mem::kHeapBase + 30 * kPg + 32));
    CHECK_EQ(ww::fault_waits(), waits0);
    CHECK_EQ(ww::faults(), faults0);
    CHECK_EQ(prot_of(mem::kHeapBase + 30 * kPg), static_cast<DWORD>(PAGE_READONLY));
    // an armed page next to it is still handled
    CHECK(ww::arm(r, 31, 1));
    CHECK(!write_passes_or_faults(mem::kHeapBase + 31 * kPg));
    CHECK_EQ(ww::faults(), faults0 + 1);
    // after a release has finished, a second fault on the same page (a late writer) finds it writable and goes on without waiting
    CHECK(!write_passes_or_faults(mem::kHeapBase + 31 * kPg + 4));
    teardown(r);
}

// One store that hits the same word again after every arm (a counter the game writes once per frame) faults at the same instruction and
// address each time, with nothing else in between. Each fault is a new one: the page was released and armed again since.
NXTEST(same_store_after_every_arm) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    const uint64_t faults0 = ww::faults();
    int failed = 0;
    for (int i = 0; i < 100; ++i) {
        CHECK(ww::arm(r, 5, 1));
        failed += write_passes_or_faults(mem::kHeapBase + 5 * kPg + 64) ? 1 : 0;
    }
    CHECK_EQ(failed, 0);
    CHECK_EQ(ww::faults(), faults0 + 100);
    teardown(r);
}

// The same for a load that hits a guarded page after every guard.
NXTEST(same_load_after_every_guard) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    const uint64_t faults0 = ww::guard_faults();
    int failed = 0;
    for (int i = 0; i < 100; ++i) {
        CHECK(ww::arm(r, 6, 1));
        CHECK(ww::guard(r, 6, 1));
        failed += read_passes_or_faults(mem::kHeapBase + 6 * kPg + 64) ? 1 : 0;
    }
    CHECK_EQ(failed, 0);
    CHECK_EQ(ww::guard_faults(), faults0 + 100);
    teardown(r);
}

#ifndef _WIN32
namespace {
uint64_t g_stuck_addr = 0;
int g_stuck_calls = 0;
LONG CALLBACK claims_without_repair(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->NumberParameters < 2 || ep->ExceptionRecord->ExceptionInformation[1] != g_stuck_addr) return EXCEPTION_CONTINUE_SEARCH;
    ++g_stuck_calls;
    return EXCEPTION_CONTINUE_EXECUTION;
}
}  // namespace

// The Linux signal layer's guard against a handler that claims a fault and repairs nothing (win_compat_sig.cpp) still ends the loop.
NXTEST(handler_without_repair_does_not_loop) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    DWORD was = 0;
    REQUIRE(VirtualProtect(reinterpret_cast<void*>(mem::kHeapBase + 30 * kPg), kPg, PAGE_READONLY, &was));
    g_stuck_addr = mem::kHeapBase + 30 * kPg + 8;
    g_stuck_calls = 0;
    PVOID h = AddVectoredExceptionHandler(1, claims_without_repair);
    CHECK(write_passes_or_faults(g_stuck_addr));
    RemoveVectoredExceptionHandler(h);
    CHECK_EQ(g_stuck_calls, 15);
    teardown(r);
}
#endif

NXTEST(writers_race_for_the_same_armed_pages) {
    ww::Region* r = setup();
    REQUIRE(r != nullptr);
    std::atomic<bool> stop{false};
    std::atomic<int> failed{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t)
        ts.emplace_back([&, t] {
            uint32_t n = static_cast<uint32_t>(t);
            while (!stop.load()) {
                for (uint64_t p = 0; p < 8; ++p)
                    if (write_passes_or_faults(mem::kHeapBase + p * kPg + (n % 1024) * 4)) failed.fetch_add(1);   // a fault the tracker did not handle
                ++n;
            }
        });
    // keep arming until the writers have really raced the arms (they start late on a loaded machine): at least 3000 arms and 20000 faults, or 5 s
    const uint64_t faults0 = ww::faults();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 3000 || (ww::faults() - faults0 < 20000 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5)); ++i) ww::arm(r, 0, 8);
    stop.store(true);
    for (auto& t : ts) t.join();
    CHECK_EQ(failed.load(), 0);
    CHECK(ww::faults() > faults0);
    teardown(r);
}

// Without a section the pages are imported by the GPU where they are: no page may lose its protection to the tracker, and a GPU import's
// pages stay writable for the driver whatever the program does with them.
NXTEST(private_heap_is_tracked_without_protection) {
#ifndef _WIN32
    if (!nxrt_ww_fast()) return;            // Linux before 6.7: no tracking there (region_create gives none)
#endif
    mem::shutdown();
    nxrt::config_set("memory", "heap_section", "0");
    const bool ok = mem::init() && mem::heap_create(kHeap) && mem::heap_commit(0, kPages * kPg);
    nxrt::config_set("memory", "heap_section", "auto");
    REQUIRE(ok);
    CHECK(!mem::heap_has_section() && mem::heap_write_watched());
    ww::Region* r = ww::region_create(mem::kHeapBase, kPages * kPg);
    REQUIRE(r != nullptr);
    std::memset(reinterpret_cast<void*>(mem::kHeapBase), 1, kPages * kPg);
    ww::set_capture_owns_vamm(true);        // the submit-time capture reads the alias window's record only
    CHECK(ww::arm(r, 2, 4));
    CHECK_EQ(prot_of(mem::kHeapBase + 3 * kPg), static_cast<DWORD>(PAGE_READWRITE));
    std::vector<uint64_t> w;
    ww::take_written(r, w);
    CHECK(w.empty());
    const uint64_t before = ww::faults();
    *reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + 3 * kPg + 8) = 0x1234;
    *reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + 9 * kPg) = 1;    // not armed
    CHECK_EQ(ww::faults(), before);
    ww::take_written(r, w);
    CHECK(w.size() == 1 && w[0] == 3);
    CHECK(!ww::page_valid(r, 3) && ww::page_valid(r, 2));
    w.clear();
    CHECK(ww::arm(r, 2, 4));
    ww::Region* other = ww::region_create(mem::kHeapBase, kPages * kPg);
    REQUIRE(other != nullptr);
    CHECK(!ww::arm(other, 5, 2));           // one record, one reader
    ww::region_destroy(other);
    // the program changes a protection and back: the record goes on
    CHECK(mem::protect(mem::kHeapBase + 4 * kPg, kPg, mem::Prot::R));
    CHECK(mem::protect(mem::kHeapBase + 4 * kPg, kPg, mem::Prot::RW));
    ww::take_written(r, w);
    w.clear();
    CHECK(ww::arm(r, 2, 4));
    *reinterpret_cast<volatile uint32_t*>(mem::kHeapBase + 4 * kPg) = 7;
    ww::take_written(r, w);
    CHECK(w.size() == 1 && w[0] == 4);
    ww::set_capture_owns_vamm(false);
    teardown(r);
}

#ifndef _WIN32
NXTEST(imported_pages_stay_writable_for_the_driver) {
    auto* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 8 * kPg, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    REQUIRE(p != nullptr);
    const auto kernel_writes = [&](int page) {      // as the driver's: refused without a signal when the page is not writable
        int fd[2];
        if (pipe(fd) != 0) return false;
        const char c = 'x';
        bool ok = write(fd[1], &c, 1) == 1 && read(fd[0], p + page * kPg, 1) == 1;
        close(fd[0]);
        close(fd[1]);
        return ok;
    };
    DWORD old = 0;
    CHECK(VirtualProtect(p + 3 * kPg, kPg, PAGE_READONLY, &old));
    nxrt_gpu_hold(p + 2 * kPg, 3 * kPg);                          // pages 2 to 4
    CHECK(kernel_writes(3));                                      // read-only before the import
    CHECK(VirtualProtect(p, 8 * kPg, PAGE_NOACCESS, &old));
    CHECK(!kernel_writes(1) && kernel_writes(2) && kernel_writes(4) && !kernel_writes(5));
    CHECK_EQ(prot_of(reinterpret_cast<uint64_t>(p) + 2 * kPg), static_cast<DWORD>(PAGE_NOACCESS));   // what the program sees
    nxrt_gpu_drop(p + 2 * kPg, 3 * kPg);
    CHECK(!kernel_writes(2) && !kernel_writes(4));
    CHECK(VirtualFree(p, 0, MEM_RELEASE));
}
#endif
