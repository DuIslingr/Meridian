// SPDX-License-Identifier: GPL-3.0-or-later
// Which output device [audio] device names: the exact name, else the first name it is a part of (case ignored), as the XAudio2 sink does.
#pragma once
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace nxrt::audio {

inline std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline bool is_default_device(const std::string& want) { return want.empty() || lower_ascii(want) == "default"; }

// The index in `names`, or -1.
inline int pick_device(const std::vector<std::string>& names, const std::string& want) {
    for (size_t i = 0; i < names.size(); ++i)
        if (names[i] == want) return static_cast<int>(i);
    const std::string w = lower_ascii(want);
    for (size_t i = 0; i < names.size(); ++i)
        if (lower_ascii(names[i]).find(w) != std::string::npos) return static_cast<int>(i);
    return -1;
}

}  // namespace nxrt::audio
