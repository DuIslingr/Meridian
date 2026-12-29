// SPDX-License-Identifier: GPL-3.0-or-later
// Where the program lies: fonts, button pictures and pictures taken are looked up and kept beside it.
#include "nxrt/config.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace nxrt {

std::filesystem::path program_dir() {
#ifdef _WIN32
    std::wstring name(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (n == 0 || n >= name.size()) return {};
    name.resize(n);
    return std::filesystem::path(name).parent_path();
#else
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path() : p.parent_path();
#endif
}

}  // namespace nxrt
