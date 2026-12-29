// SPDX-License-Identifier: GPL-3.0-or-later
// Win32 behaviour the runtime relies on. On Linux this is the compatibility layer (src/core/win_compat_*.cpp), on Windows the system itself.
#include "test_framework.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

NXTEST_GROUP(win_compat)

namespace {

constexpr size_t kPg = 0x1000;

DWORD state_at(const uint8_t* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    return VirtualQuery(p, &mbi, sizeof mbi) ? mbi.State : 0;
}

std::filesystem::path temp_file(const char* name, size_t bytes) {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / name;
    std::ofstream(p, std::ios::binary | std::ios::trunc) << std::string(bytes, 'x');
    return p;
}

constexpr DWORD kCode = 0xE0001234;
std::atomic<int> g_a{0}, g_b{0}, g_c{0};
bool ours(EXCEPTION_POINTERS* ep) { return ep->ExceptionRecord->ExceptionCode == kCode; }
LONG CALLBACK count_a(EXCEPTION_POINTERS* ep) { if (ours(ep)) ++g_a; return EXCEPTION_CONTINUE_SEARCH; }
LONG CALLBACK count_b(EXCEPTION_POINTERS* ep) { if (ours(ep)) ++g_b; return EXCEPTION_CONTINUE_SEARCH; }
LONG CALLBACK count_c(EXCEPTION_POINTERS* ep) { if (!ours(ep)) return EXCEPTION_CONTINUE_SEARCH; ++g_c; return EXCEPTION_CONTINUE_EXECUTION; }

}  // namespace

NXTEST(commit_over_pages_that_are_partly_committed) {
    uint8_t* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, 16 * kPg, MEM_RESERVE, PAGE_READWRITE));
    REQUIRE(p != nullptr);
    REQUIRE(VirtualAlloc(p + 5 * kPg, kPg, MEM_COMMIT, PAGE_READWRITE) == p + 5 * kPg);
    p[5 * kPg] = 7;
    REQUIRE(VirtualAlloc(p, 16 * kPg, MEM_COMMIT, PAGE_READWRITE) == p);
    for (int i = 0; i < 16; ++i) {
        CHECK_EQ(state_at(p + i * kPg), static_cast<DWORD>(MEM_COMMIT));
        p[i * kPg + 1] = 1;
    }
    CHECK_EQ(p[5 * kPg], 7);
    CHECK(VirtualAlloc(p + 8 * kPg, 16 * kPg, MEM_COMMIT, PAGE_READWRITE) == nullptr);   // past the reservation
    CHECK(VirtualFree(p, 0, MEM_RELEASE));
}

// Pages of a reserved section committed through one view are committed in every other view of it.
NXTEST(commits_of_a_reserved_section_reach_its_other_views) {
    constexpr size_t kPages = 256;
    HANDLE s = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, kPages * kPg, nullptr);
    REQUIRE(s != nullptr);
    uint8_t* v[4];
    for (uint8_t*& x : v) {
        x = static_cast<uint8_t*>(MapViewOfFile(s, FILE_MAP_ALL_ACCESS, 0, 0, 0));
        REQUIRE(x != nullptr);
    }
    std::vector<uint8_t> want(kPages, 0);
    uint32_t rng = 1;
    for (int step = 0; step < 120; ++step) {
        rng = rng * 1664525u + 1013904223u;
        const size_t first = (rng >> 8) % kPages, n = std::min<size_t>(1 + (rng >> 20) % 5, kPages - first);
        uint8_t* view = v[(rng >> 28) % 4];
        REQUIRE(VirtualAlloc(view + first * kPg, n * kPg, MEM_COMMIT, PAGE_READWRITE) != nullptr);
        for (size_t i = first; i < first + n; ++i) want[i] = 1;
        view[first * kPg + 8] = static_cast<uint8_t>(step);
        int wrong = 0;
        for (const uint8_t* x : v) {
            for (size_t i = 0; i < kPages; ++i) wrong += (state_at(x + i * kPg) == MEM_COMMIT) != (want[i] != 0);
            wrong += state_at(x + first * kPg) == MEM_COMMIT && x[first * kPg + 8] != static_cast<uint8_t>(step);
        }
        REQUIRE(wrong == 0);
    }
    for (uint8_t* x : v) CHECK(UnmapViewOfFile(x));
    CHECK(CloseHandle(s));
}

// A section longer than its file makes the file longer, and is refused where it must not write.
NXTEST(a_section_larger_than_its_file) {
    const std::filesystem::path p = temp_file("nxrt_wc_section.bin", 100);
    const std::string name = p.string();
    HANDLE f = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(f != INVALID_HANDLE_VALUE);
    CHECK(CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 3 * kPg, nullptr) == nullptr);
    CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_NOT_ENOUGH_MEMORY));
    CHECK_EQ(std::filesystem::file_size(p), 100u);
    HANDLE s = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, 3 * kPg, nullptr);
    REQUIRE(s != nullptr);
    CHECK_EQ(std::filesystem::file_size(p), 3 * kPg);
    if (std::filesystem::file_size(p) == 3 * kPg) {      // else the write is a bus error
        uint8_t* v = static_cast<uint8_t*>(MapViewOfFile(s, FILE_MAP_WRITE, 0, 0, 0));
        REQUIRE(v != nullptr);
        CHECK_EQ(v[0], 'x');
        v[3 * kPg - 1] = 9;
        CHECK(UnmapViewOfFile(v));
    }
    CHECK(CloseHandle(s));
    CHECK(CloseHandle(f));
    std::filesystem::remove(p);
}

// Removing one handler leaves the tokens of the others good.
NXTEST(vectored_handlers_are_removed_by_their_own_token) {
    g_a = g_b = g_c = 0;
    PVOID a = AddVectoredExceptionHandler(0, count_a), b = AddVectoredExceptionHandler(0, count_b), c = AddVectoredExceptionHandler(0, count_c);
    REQUIRE(a && b && c);
    RaiseException(kCode, 0, 0, nullptr);
    CHECK(g_a == 1 && g_b == 1 && g_c == 1);
    CHECK(RemoveVectoredExceptionHandler(b));
    RaiseException(kCode, 0, 0, nullptr);
    CHECK(g_a == 2 && g_b == 1 && g_c == 2);
    CHECK(RemoveVectoredExceptionHandler(a));
    RaiseException(kCode, 0, 0, nullptr);
    CHECK(g_a == 2 && g_b == 1 && g_c == 3);
    CHECK(!RemoveVectoredExceptionHandler(b));
    CHECK(RemoveVectoredExceptionHandler(c));
}

NXTEST(wide_environment_values_keep_their_characters) {
    const wchar_t* value = L"caf\u00e9 \u6f22\u5b57";
    REQUIRE(SetEnvironmentVariableW(L"NXRT_TEST_WIDE", value));
    wchar_t back[64] = {};
    CHECK_EQ(GetEnvironmentVariableW(L"NXRT_TEST_WIDE", back, 64), static_cast<DWORD>(wcslen(value)));
    CHECK(wcscmp(back, value) == 0);
    SetEnvironmentVariableW(L"NXRT_TEST_WIDE", nullptr);
}
