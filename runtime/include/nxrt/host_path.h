// SPDX-License-Identifier: GPL-3.0-or-later
// Folders and files the player brings (a dump, mods) under names of fixed spelling, on file systems that tell upper from lower case.
#pragma once
#include <algorithm>
#include <filesystem>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace nxrt {

#ifndef _WIN32
// host_path_any_case from `part` on, below `at`. A folder can be there in two spellings with the file in only one of them: each is looked into.
inline bool host_path_find(const std::filesystem::path& at, std::filesystem::path::const_iterator part, const std::filesystem::path::const_iterator& end,
                           std::filesystem::path* out) {
    if (part == end) {
        *out = at;
        return true;
    }
    const auto after = std::next(part);
    std::error_code ec;
    const std::filesystem::path same = at / *part;
    if ((part->empty() || std::filesystem::exists(same, ec)) && host_path_find(same, after, end, out)) return true;
    const auto fold = [](std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        return s;
    };
    const std::string want = fold(part->string());
    std::vector<std::string> names;
    for (std::filesystem::directory_iterator it(at.empty() ? std::filesystem::path(".") : at, ec), last; !ec && it != last; it.increment(ec)) {
        std::string name = it->path().filename().string();
        if (name != part->string() && fold(name) == want) names.push_back(std::move(name));
    }
    std::sort(names.begin(), names.end());
    for (const std::string& name : names)
        if (host_path_find(at / name, after, end, out)) return true;
    return false;
}
#endif

// `p` as it is stored: the path itself when it exists, else the one that differs from it only in the case of ASCII letters ("RomFS" for
// "romfs"; of several, the first in byte order). `p` unchanged when there is none. Windows' file systems do this themselves.
inline std::filesystem::path host_path_any_case(const std::filesystem::path& p) {
#ifdef _WIN32
    return p;
#else
    std::error_code ec;
    if (p.empty() || std::filesystem::exists(p, ec)) return p;
    std::filesystem::path at;
    return host_path_find({}, p.begin(), p.end(), &at) ? at : p;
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
