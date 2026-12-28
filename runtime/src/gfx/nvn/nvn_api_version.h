// SPDX-License-Identifier: GPL-3.0-or-later
// The NVN version a Switch 1 game is told. NVN is part of each game's own sdk, and a game compares the driver's version with its headers' (same
// major, at least the minor); when they differ it makes no device.
#pragma once
#include <cstdio>
#include <string>
#include <string_view>

namespace nxrt::nvn {

struct ApiVersion { int major = 55, minor = 15; };

// The major SDK number in a module's data ("...NintendoSdk_nnSdk-10_4_0-Release"), 0 without one.
inline int sdk_major_in(std::string_view data) {
    constexpr std::string_view kTag = "NintendoSdk_nnSdk-";
    for (size_t at = data.find(kTag); at != std::string_view::npos; at = data.find(kTag, at + 1)) {
        int v = 0;
        for (size_t i = at + kTag.size(); i < data.size() && data[i] >= '0' && data[i] <= '9' && v < 1000; ++i) v = v * 10 + (data[i] - '0');
        if (v > 0) return v;
    }
    return 0;
}

// `setting` ("53.313") wins over the rule by SDK number: 10 and older are NVN 53, later ones (and an unknown one) NVN 55.
inline ApiVersion api_version_for(int sdk_major, const std::string& setting) {
    ApiVersion v;
    if (std::sscanf(setting.c_str(), "%d.%d", &v.major, &v.minor) == 2 && v.major > 0) return v;
    return sdk_major > 0 && sdk_major <= 10 ? ApiVersion{53, 313} : ApiVersion{};
}

}  // namespace nxrt::nvn
