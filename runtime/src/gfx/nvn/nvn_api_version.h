// SPDX-License-Identifier: GPL-3.0-or-later
// The NVN version a Switch 1 game is told. NVN is part of each game's own sdk, and a game compares the driver's version with its headers' (same
// major, at least the minor); when they differ it makes no device.
#pragma once
#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>

namespace nxrt::nvn {

struct ApiVersion { int major = 55, minor = 15; };

// The major SDK number in a module's data ("...NintendoSdk_nnSdk-10_4_0-Release", in some "NintendoSDK_nnSdk-"), -1 without one. The first
// SDKs are 0.x.
inline int sdk_major_in(std::string_view data) {
    constexpr std::string_view kTag = "_nnSdk-";
    for (size_t at = data.find(kTag); at != std::string_view::npos; at = data.find(kTag, at + 1)) {
        int v = -1;
        for (size_t i = at + kTag.size(); i < data.size() && data[i] >= '0' && data[i] <= '9' && v < 1000; ++i) v = std::max(v, 0) * 10 + (data[i] - '0');
        if (v >= 0) return v;
    }
    return -1;
}

// `setting` ("53.313") wins over the rule by SDK number, read from the drivers in games' sdk files (after ScarletNX): 5 = 53.209, 7 = 53.311,
// 11 = 53.314, 12 = 55.8, 13 = 55.12, 19 = 55.15. An unknown one: the newest.
inline ApiVersion api_version_for(int sdk_major, const std::string& setting) {
    ApiVersion v;
    if (std::sscanf(setting.c_str(), "%d.%d", &v.major, &v.minor) == 2 && v.major > 0) return v;
    if (sdk_major < 0 || sdk_major >= 12) return ApiVersion{};
    return ApiVersion{53, sdk_major == 11 ? 314 : 313};
}

// The newest shader code (1.x) the driver of that NVN takes: a game does not load a program that is newer.
inline int gpu_code_minor_for(const ApiVersion& v) { return v.major > 53 || (v.major == 53 && v.minor >= 314) ? 16 : 15; }

}  // namespace nxrt::nvn
