// SPDX-License-Identifier: GPL-3.0-or-later
// nxrt::nvn::dither_per_pixel (nvn_spirv_dither.h): against a shader written for this test, and against the shader cache of Xenoblade
// Chronicles 3. That cache is game-derived data: it is read at run time from the folder in NXTEST_XC3_SPIRV (a cache's spirv folder) and
// never copied into the repository. The case that needs it skips when it is not set.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include "test_framework.h"

#include "dither_per_pixel_spirv.inc"
#include "nvn/nvn_shaders.h"
#include "nvn/nvn_spirv_dither.h"

NXTEST_GROUP(dither_per_pixel)

namespace {

namespace fs = std::filesystem;
#ifdef _WIN32
const char* kSpirvVal = "C:\\VulkanSDK\\1.4.363.0\\Bin\\spirv-val.exe";
#else
const char* kSpirvVal = "/usr/bin/spirv-val";
#endif

std::vector<uint32_t> test_shader() { return {std::begin(kDitherSpv), std::end(kDitherSpv)}; }

int count_op(const std::vector<uint32_t>& w, uint32_t op) {
    int n = 0;
    for (size_t i = 5; i < w.size() && (w[i] >> 16); i += w[i] >> 16) n += (w[i] & 0xffffu) == op;
    return n;
}

// The products one of whose factors is read from render_scale[0]: member 5 of a block, element 0.
int products_with_scale(const std::vector<uint32_t>& w) {
    std::map<uint32_t, uint32_t> constant;
    std::set<uint32_t> scale_at, scale;
    int n = 0;
    for (size_t i = 5; i < w.size() && (w[i] >> 16); i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffffu, len = w[i] >> 16;
        const auto is = [&](uint32_t id, uint32_t v) { const auto it = constant.find(id); return it != constant.end() && it->second == v; };
        if (op == 43 && len == 4) constant[w[i + 2]] = w[i + 3];
        else if (op == 65 && len == 6 && is(w[i + 4], 5) && is(w[i + 5], 0)) scale_at.insert(w[i + 2]);
        else if (op == 61 && scale_at.count(w[i + 3])) scale.insert(w[i + 2]);
        else if (op == 133) n += scale.count(w[i + 3]) || scale.count(w[i + 4]);
    }
    return n;
}

// True, or spirv-val is not on this machine.
bool valid(const std::vector<uint32_t>& w) {
    std::error_code ec;
    if (!fs::is_regular_file(kSpirvVal, ec)) return true;
    const char* temp = std::getenv("TEMP");
    const fs::path tmp = fs::path(temp ? temp : ".") / (nxtest::own_name("nxrt_dither") + ".spv");
    {
        std::ofstream f(tmp, std::ios::binary);
        f.write(reinterpret_cast<const char*>(w.data()), static_cast<std::streamsize>(w.size() * 4));
    }
    const std::string cmd = std::string("\"\"") + kSpirvVal + "\" --target-env vulkan1.3 \"" + tmp.string() + "\"\"";
    const bool ok = nxtest::shell(cmd) == 0;
    fs::remove(tmp, ec);
    return ok;
}

bool support_buffer_used(const std::vector<uint32_t>& w) {
    nxrt::nvn::be::ShaderReflection r;
    if (!nxrt::nvn::be::reflect_spirv(w.data(), w.size(), r)) return false;
    for (const auto& b : r.bindings)
        if (b.nvn.source == nxrt::nvn::be::NvnSource::SupportBuffer) return b.used;
    return false;
}

}  // namespace

NXTEST(both_axes_follow_the_render_scale) {
    const std::vector<uint32_t> in = test_shader();
    std::vector<uint32_t> w = in;
    CHECK(!support_buffer_used(in));
    REQUIRE(nxrt::nvn::dither_per_pixel(w));
    CHECK_EQ(count_op(w, 133), count_op(in, 133) + 2);   // one more OpFMul for .x and one for .y; .z and .w stay
    CHECK_EQ(count_op(w, 65), count_op(in, 65) + 2);     // render_scale[0] read twice
    CHECK_EQ(products_with_scale(in), 0);
    CHECK_EQ(products_with_scale(w), 2);
    CHECK(support_buffer_used(w));
    CHECK(valid(w));
}

// A shader without the discard, or one whose products are no pattern position, uses that uniform for something else.
NXTEST(leaves_other_shaders_alone) {
    std::vector<uint32_t> no_discard = test_shader(), no_floor = test_shader();
    for (size_t i = 5; i < no_discard.size(); i += no_discard[i] >> 16) {
        if ((no_discard[i] & 0xffffu) == 252) no_discard[i] = (1u << 16) | 253u;                                    // OpKill -> OpReturn
        if ((no_floor[i] & 0xffffu) == 12 && no_floor[i + 4] == 8) no_floor[i + 4] = 9;                             // floor -> ceil
    }
    for (std::vector<uint32_t>* w : {&no_discard, &no_floor}) {
        const std::vector<uint32_t> before = *w;
        CHECK(!nxrt::nvn::dither_per_pixel(*w));
        CHECK(*w == before);
    }
}

// The pattern of Xenoblade Chronicles 2, from the clip position. Test from Puddz/Aionios-Native 5fdc0aae3 (GPL-3.0).
NXTEST(clip_position_pattern_follows_the_render_scale) {
    const uint32_t magic = 0x07230203u, ver = 0x00010300u, gen = 0u;
    auto build = [&](bool with_kill, bool with_sb) {
        std::vector<uint32_t> w;
        auto push = [&](std::initializer_list<uint32_t> ws) { w.insert(w.end(), ws.begin(), ws.end()); };
        push({magic, ver, gen, 60u, 0u});
        push({(2u << 16) | 17u, 1u});                                       // OpCapability Shader
        // %1 = OpExtInstImport "GLSL.std.450"
        push({(6u << 16) | 11u, 1u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0u});
        push({(3u << 16) | 14u, 0u, 1u});                                   // OpMemoryModel Logical GLSL450
        push({(5u << 16) | 15u, 4u, 2u, 0x6e69616du, 0u});                  // OpEntryPoint Fragment %2 "main"
        push({(3u << 16) | 16u, 2u, 7u});                                   // OpExecutionMode %2 OriginUpperLeft
        if (with_sb) {
            push({(4u << 16) | 71u, 15u, 34u, 0u});                         // %15 DescriptorSet 0
            push({(4u << 16) | 71u, 15u, 33u, 0u});                         // %15 Binding 0 (support_buffer)
            push({(3u << 16) | 71u, 13u, 2u});                              // %13 Block
            push({(4u << 16) | 71u, 12u, 6u, 16u});                         // %12 ArrayStride 16 (std140)
            push({(5u << 16) | 72u, 13u, 0u, 35u, 0u});                     // member 0 Offset 0
            push({(5u << 16) | 72u, 13u, 1u, 35u, 4u});                     // member 1 Offset 4
            push({(5u << 16) | 72u, 13u, 2u, 35u, 8u});                     // member 2 Offset 8
            push({(5u << 16) | 72u, 13u, 3u, 35u, 12u});                    // member 3 Offset 12
            push({(5u << 16) | 72u, 13u, 4u, 35u, 16u});                    // member 4 Offset 16
            push({(5u << 16) | 72u, 13u, 5u, 35u, 32u});                    // member 5 Offset 32 (render_scale[], 16-byte aligned)
        }
        push({(4u << 16) | 71u, 19u, 34u, 0u});                             // %19 DescriptorSet 0
        push({(4u << 16) | 71u, 19u, 33u, 22u});                            // %19 Binding 22 (fp_c3)
        push({(3u << 16) | 71u, 17u, 2u});                                  // %17 Block
        push({(5u << 16) | 72u, 17u, 0u, 35u, 0u});                         // member 0 Offset 0
        push({(5u << 16) | 72u, 17u, 1u, 35u, 4u});                         // member 1 Offset 4

        push({(2u << 16) | 19u, 3u});                                       // %3 = OpTypeVoid
        push({(3u << 16) | 33u, 4u, 3u});                                   // %4 = OpTypeFunction %3
        push({(3u << 16) | 22u, 5u, 32u});                                  // %5 = OpTypeFloat 32
        push({(4u << 16) | 21u, 6u, 32u, 1u});                              // %6 = OpTypeInt 32 1 (int)
        push({(4u << 16) | 21u, 7u, 32u, 0u});                              // %7 = OpTypeInt 32 0 (uint)
        push({(4u << 16) | 43u, 7u, 8u, 73u});                              // %8 = uint 73
        push({(4u << 16) | 43u, 6u, 9u, 0u});                               // %9 = int 0
        push({(4u << 16) | 43u, 6u, 10u, 1u});                              // %10 = int 1
        push({(4u << 16) | 43u, 5u, 11u, 0x3f000000u});                     // %11 = float 0.5
        push({(4u << 16) | 43u, 5u, 20u, 0xbf000000u});                     // %20 = float -0.5
        push({(4u << 16) | 43u, 5u, 21u, 0u});                              // %21 = float 0.0
        push({(4u << 16) | 32u, 16u, 2u, 5u});                              // %16 = ptr Uniform %f32
        if (with_sb) {
            push({(4u << 16) | 28u, 12u, 5u, 8u});                          // %12 = float[73]
            push({(8u << 16) | 30u, 13u, 7u, 7u, 7u, 7u, 6u, 12u});         // %13 = struct { ..., float[73] }
            push({(4u << 16) | 32u, 14u, 2u, 13u});                         // %14 = ptr Uniform %13
            push({(4u << 16) | 59u, 14u, 15u, 2u});                         // %15 = support_buffer
        }
        push({(4u << 16) | 30u, 17u, 5u, 5u});                              // %17 = struct { float, float }
        push({(4u << 16) | 32u, 18u, 2u, 17u});                             // %18 = ptr Uniform %17
        push({(4u << 16) | 59u, 18u, 19u, 2u});                             // %19 = fp_c3
        push({(4u << 16) | 32u, 22u, 7u, 5u});                              // %22 = ptr Function %f32

        push({(5u << 16) | 54u, 3u, 2u, 0u, 4u});                           // %2 = OpFunction
        push({(2u << 16) | 248u, 23u});                                     // %23 = OpLabel
        push({(4u << 16) | 59u, 22u, 24u, 7u});                             // %24 = func temp x
        push({(4u << 16) | 59u, 22u, 25u, 7u});                             // %25 = func temp y
        // X: fma(0.0, 0.5, 0.5) * fp_c3.x -> store -> load -> x + (-floor(x))
        push({(8u << 16) | 12u, 5u, 26u, 1u, 50u, 21u, 11u, 11u});          // %26 = Fma(%21, 0.5, 0.5)
        push({(5u << 16) | 65u, 16u, 27u, 19u, 9u});                        // %27 = &fp_c3.x
        push({(4u << 16) | 61u, 5u, 28u, 27u});                             // %28 = fp_c3.x
        push({(5u << 16) | 133u, 5u, 29u, 26u, 28u});                       // %29 = %26 * %28
        push({(3u << 16) | 62u, 24u, 29u});                                 // store %24, %29
        push({(4u << 16) | 61u, 5u, 30u, 24u});                             // %30 = load %24
        push({(6u << 16) | 12u, 5u, 31u, 1u, 8u, 30u});                     // %31 = Floor(%30)
        push({(4u << 16) | 127u, 5u, 32u, 31u});                            // %32 = -%31
        push({(5u << 16) | 129u, 5u, 33u, 30u, 32u});                       // %33 = %30 + %32
        // Y: fma(0.0, -0.5, 0.5) * fp_c3.y -> store -> load -> y + (-floor(y))
        push({(8u << 16) | 12u, 5u, 34u, 1u, 50u, 21u, 20u, 11u});          // %34 = Fma(%21, -0.5, 0.5)
        push({(5u << 16) | 65u, 16u, 35u, 19u, 10u});                       // %35 = &fp_c3.y
        push({(4u << 16) | 61u, 5u, 36u, 35u});                             // %36 = fp_c3.y
        push({(5u << 16) | 133u, 5u, 37u, 34u, 36u});                       // %37 = %34 * %36
        push({(3u << 16) | 62u, 25u, 37u});                                 // store %25, %37
        push({(4u << 16) | 61u, 5u, 38u, 25u});                             // %38 = load %25
        push({(6u << 16) | 12u, 5u, 39u, 1u, 8u, 38u});                     // %39 = Floor(%38)
        push({(4u << 16) | 127u, 5u, 40u, 39u});                            // %40 = -%39
        push({(5u << 16) | 129u, 5u, 41u, 38u, 40u});                       // %41 = %38 + %40
        if (with_kill) push({(1u << 16) | 252u});                           // OpKill
        else push({(1u << 16) | 253u});                                     // OpReturn
        push({(1u << 16) | 56u});                                           // OpFunctionEnd
        return w;
    };

    const std::vector<uint32_t> in = build(true, true);
    std::vector<uint32_t> out, again;
    REQUIRE(nxrt::nvn::clip_dither_per_pixel(in, out));
    CHECK(out.size() > in.size());
    CHECK_EQ(products_with_scale(in), 0);
    CHECK_EQ(products_with_scale(out), 2);
    CHECK(!nxrt::nvn::clip_dither_per_pixel(out, again));                     // idempotent
    CHECK(valid(out));
    // Refusals: no OpKill, no support_buffer
    std::vector<uint32_t> rej;
    CHECK(!nxrt::nvn::clip_dither_per_pixel(build(false, true), rej));
    CHECK(!nxrt::nvn::clip_dither_per_pixel(build(true, false), rej));
}

NXTEST(refuses_broken_words) {
    std::vector<uint32_t> w = test_shader();
    w.resize(w.size() - 3);
    w.back() = 0;
    const std::vector<uint32_t> before = w;
    CHECK(!nxrt::nvn::dither_per_pixel(w));
    CHECK(w == before);
    std::vector<uint32_t> none;
    CHECK(!nxrt::nvn::dither_per_pixel(none));
}

NXTEST(xc3_cache_counts) {
    const char* d = std::getenv("NXTEST_XC3_SPIRV");
    std::error_code ec;
    if (!d || !*d || !fs::is_directory(d, ec)) {
        nxtest::skip("NXTEST_XC3_SPIRV not set");
        return;
    }
    const char* keep = std::getenv("NXTEST_DITHER_OUT");   // a folder for the patched shaders, to validate them all elsewhere
    int tried = 0, hits = 0, bad = 0;
    for (const auto& ent : fs::directory_iterator(d, ec)) {
        if (ent.path().extension() != ".spv") continue;
        std::ifstream f(ent.path(), std::ios::binary | std::ios::ate);
        if (!f || f.tellg() < 0) { ++bad; continue; }
        std::vector<uint32_t> w(static_cast<size_t>(f.tellg()) / 4);
        f.seekg(0);
        f.read(reinterpret_cast<char*>(w.data()), static_cast<std::streamsize>(w.size() * 4));
        ++tried;
        if (!nxrt::nvn::dither_per_pixel(w)) continue;
        if (!support_buffer_used(w)) ++bad;
        if (++hits <= 5 && !valid(w)) ++bad;
        if (keep && *keep) {
            std::ofstream o(fs::path(keep) / ent.path().filename(), std::ios::binary);
            o.write(reinterpret_cast<const char*>(w.data()), static_cast<std::streamsize>(w.size() * 4));
        }
    }
    std::printf("  dither_per_pixel: %d of %d shaders\n", hits, tried);
    CHECK_EQ(bad, 0);
    CHECK(hits > 2000 && hits < 4000);
}
