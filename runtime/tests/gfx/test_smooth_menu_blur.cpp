// SPDX-License-Identifier: GPL-3.0-or-later
// nxrt::nvn::smooth_menu_blur (nvn_spirv_menu_blur.h): against a shader written for this test, and against the shader cache of Xenoblade
// Chronicles 3. That cache is game-derived data: it is read at run time from the folder in NXTEST_XC3_SPIRV (a cache's spirv folder) and
// never copied into the repository. The case that needs it skips when it is not set.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "test_framework.h"

#include "smooth_menu_blur_spirv.inc"
#include "nvn/nvn_spirv_menu_blur.h"

NXTEST_GROUP(smooth_menu_blur)

namespace {

namespace fs = std::filesystem;
#ifdef _WIN32
const char* kSpirvVal = "C:\\VulkanSDK\\1.4.363.0\\Bin\\spirv-val.exe";
#else
const char* kSpirvVal = "/usr/bin/spirv-val";
#endif

std::vector<uint32_t> test_shader() { return {std::begin(kSmoothMenuBlurSpv), std::end(kSmoothMenuBlurSpv)}; }

int count(const std::vector<uint32_t>& w, uint32_t op) {
    int n = 0;
    for (size_t i = 5; i < w.size() && (w[i] >> 16); i += w[i] >> 16) n += (w[i] & 0xffffu) == op;
    return n;
}

// True, or spirv-val is not on this machine.
bool valid(const std::vector<uint32_t>& w) {
    std::error_code ec;
    if (!fs::is_regular_file(kSpirvVal, ec)) return true;
    const char* temp = std::getenv("TEMP");
    const fs::path tmp = fs::path(temp ? temp : ".") / (nxtest::own_name("nxrt_smooth_menu_blur") + ".spv");
    {
        std::ofstream f(tmp, std::ios::binary);
        f.write(reinterpret_cast<const char*>(w.data()), static_cast<std::streamsize>(w.size() * 4));
    }
    const std::string cmd = std::string("\"\"") + kSpirvVal + "\" --target-env vulkan1.3 \"" + tmp.string() + "\"\"";
    const bool ok = nxtest::shell(cmd) == 0;
    fs::remove(tmp, ec);
    return ok;
}

}  // namespace

NXTEST(every_point_becomes_the_mean_of_sixteen) {
    const std::vector<uint32_t> in = test_shader();
    std::vector<uint32_t> w = in;
    REQUIRE(nxrt::nvn::smooth_menu_blur(w));
    CHECK_EQ(count(in, 87), 5);
    CHECK_EQ(count(w, 87), 5 * 16);
    CHECK_EQ(count(w, 142), count(in, 142) + 5);     // sum / 16
    CHECK_EQ(count(w, 209), 1);                      // the size of a small pixel, once
    CHECK(valid(w));
    // The places the points are moved by: symmetrical, and a picture that changes from one small pixel to the next (cos(pi x)) adds up to 0.
    std::map<uint32_t, float> value;
    std::map<uint32_t, std::vector<uint32_t>> pair;
    std::vector<uint32_t> used;
    for (size_t i = 5; i < w.size(); i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffffu;
        if (op == 43) std::memcpy(&value[w[i + 2]], &w[i + 3], 4);
        if (op == 44 && (w[i] >> 16) == 5) pair[w[i + 2]] = {w[i + 3], w[i + 4]};
        if (op == 133 && pair.count(w[i + 4])) used.push_back(w[i + 4]);
    }
    REQUIRE(used.size() == 80);
    for (int s = 0; s < 5; ++s) {
        double x = 0, y = 0, columns = 0, rows = 0;
        for (int k = 0; k < 16; ++k) {
            const float px = value[pair[used[s * 16 + k]][0]], py = value[pair[used[s * 16 + k]][1]];
            x += px;
            y += py;
            columns += std::cos(3.14159265358979 * px);
            rows += std::cos(3.14159265358979 * py);
        }
        CHECK(std::abs(x) < 1e-6 && std::abs(y) < 1e-6);
        CHECK(std::abs(columns) < 1e-6 && std::abs(rows) < 1e-6);
    }
    const std::vector<uint32_t> once = w;
    CHECK(!nxrt::nvn::smooth_menu_blur(w));          // 80 samples, not five
    CHECK(w == once);
}

// The shader converter puts "a coordinate that is not a number becomes 0" in front of every sample: OpIsNan and OpSelect.
NXTEST(knows_the_converters_guard) {
    const std::vector<uint32_t> in = test_shader();
    std::vector<uint32_t> g(in.begin(), in.begin() + 5);
    uint32_t bound = in[3], flags = 0, zeros = 0, f32 = 0, vec2 = 0;
    std::map<uint32_t, uint32_t> type_of;
    bool in_code = false;
    for (size_t i = 5; i < in.size(); i += in[i] >> 16) {
        const uint32_t *w = &in[i], len = w[0] >> 16, op = w[0] & 0xffffu;
        if (op == 22) f32 = w[1];
        if (op == 23 && w[2] == f32 && w[3] == 2) vec2 = w[1];
        if (op == 80) type_of[w[2]] = w[1];
        if (op == 54 && !in_code) {
            in_code = true;
            const uint32_t flag = bound++;
            flags = bound++;
            zeros = bound++;
            g.insert(g.end(), {(2u << 16) | 20, flag, (4u << 16) | 23, flags, flag, 2, (3u << 16) | 46, vec2, zeros});
        }
        if (op != 87) { g.insert(g.end(), w, w + len); continue; }
        REQUIRE(type_of.count(w[4]) && type_of[w[4]] == vec2);
        const uint32_t nan = bound++, kept = bound++;
        g.insert(g.end(), {(4u << 16) | 156, flags, nan, w[4], (6u << 16) | 169, vec2, kept, nan, zeros, w[4]});
        const size_t at = g.size();
        g.insert(g.end(), w, w + len);
        g[at + 4] = kept;
    }
    g[3] = bound;
    CHECK(valid(g));
    CHECK(nxrt::nvn::smooth_menu_blur(g));
    CHECK_EQ(count(g, 87), 80);
    CHECK(valid(g));
}

// Another stage, or one that reads a row more: not the pass this is for.
NXTEST(leaves_other_shaders_alone) {
    std::vector<uint32_t> vertex = test_shader(), further = test_shader();
    int changed = 0;
    for (size_t i = 5; i < vertex.size(); i += vertex[i] >> 16) {
        if ((vertex[i] & 0xffffu) == 15) vertex[i + 1] = 0;
        if ((further[i] & 0xffffu) == 43 && further[i + 3] == 8) { further[i + 3] = 9; ++changed; }
    }
    REQUIRE(changed >= 1);
    for (std::vector<uint32_t>* w : {&vertex, &further}) {
        const std::vector<uint32_t> before = *w;
        CHECK(!nxrt::nvn::smooth_menu_blur(*w));
        CHECK(*w == before);
    }
}

NXTEST(refuses_broken_words) {
    std::vector<uint32_t> w = test_shader();
    w.resize(w.size() - 3);
    w.back() = 0;
    const std::vector<uint32_t> before = w;
    CHECK(!nxrt::nvn::smooth_menu_blur(w));
    CHECK(w == before);
    std::vector<uint32_t> none;
    CHECK(!nxrt::nvn::smooth_menu_blur(none));
}

NXTEST(xc3_cache_counts) {
    const char* d = std::getenv("NXTEST_XC3_SPIRV");
    std::error_code ec;
    if (!d || !*d || !fs::is_directory(d, ec)) {
        nxtest::skip("NXTEST_XC3_SPIRV not set");
        return;
    }
    int tried = 0, hits = 0, bad = 0;
    for (const auto& ent : fs::directory_iterator(d, ec)) {
        if (ent.path().extension() != ".spv") continue;
        std::ifstream f(ent.path(), std::ios::binary | std::ios::ate);
        if (!f || f.tellg() < 0) { ++bad; continue; }
        std::vector<uint32_t> w(static_cast<size_t>(f.tellg()) / 4);
        f.seekg(0);
        f.read(reinterpret_cast<char*>(w.data()), static_cast<std::streamsize>(w.size() * 4));
        ++tried;
        if (!nxrt::nvn::smooth_menu_blur(w)) continue;
        ++hits;
        bad += !valid(w);
        std::printf("  smooth_menu_blur: %s\n", ent.path().stem().string().c_str());
    }
    std::printf("  smooth_menu_blur: %d of %d shaders\n", hits, tried);
    CHECK_EQ(bad, 0);
    CHECK_EQ(hits, 1);
}
