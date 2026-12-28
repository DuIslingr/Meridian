// SPDX-License-Identifier: GPL-3.0-or-later
// Folders and files the player brings (a dump, mods) under names of fixed spelling, on file systems that tell upper from lower case.
#pragma once
#include <filesystem>
#include <string>
#include <system_error>

namespace nxrt {

// `p` as it is stored: the path itself when it exists, else the one that differs from it only in the case of ASCII letters ("RomFS" for
// "romfs"; of several, the first in byte order). `p` unchanged when there is none. Windows' file systems do this themselves.
inline std::filesystem::path host_path_any_case(const std::filesystem::path& p) {
#ifdef _WIN32
    return p;
#else
    std::error_code ec;
    if (p.empty() || std::filesystem::exists(p, ec)) return p;
    const auto fold = [](std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        return s;
    };
    std::filesystem::path at;
    for (const std::filesystem::path& part : p) {
        const std::filesystem::path next = at / part;
        if (part.empty() || std::filesystem::exists(next, ec)) {
            at = next;
            continue;
        }
        const std::string want = fold(part.string());
        std::string best;
        for (std::filesystem::directory_iterator it(at.empty() ? std::filesystem::path(".") : at, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (fold(name) == want && (best.empty() || name < best)) best = name;
        }
        if (best.empty()) return p;
        at /= best;
    }
    return at;
#endif
}
inline std::string host_path_any_case(const std::string& p) {
#ifdef _WIN32
    return p;
#else
    return host_path_any_case(std::filesystem::path(p)).string();
#endif
}

}  // namespace nxrt
