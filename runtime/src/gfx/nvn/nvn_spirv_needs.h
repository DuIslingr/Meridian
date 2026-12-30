// SPDX-License-Identifier: GPL-3.0-or-later
// What a SPIR-V module declares to need and a graphics card does not have. Drivers take such a module without a word and then draw wrong or crash.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include <volk.h>

namespace nxrt::nvn {

struct ShaderSupport {
    VkPhysicalDeviceFeatures f = {};
    bool float16 = false, int64_atomics = false, storage16 = false, viewport_layer = false, draw_parameters = false, non_uniform = false, demote = false;
    bool interlock = false, transform_feedback = false, nv_passthrough = false, nv_viewport_mask = false;
    VkSubgroupFeatureFlags subgroup = 0;
};

// The names of the missing ones, with commas between them; empty: everything is there.
inline std::string spirv_missing(const std::vector<uint32_t>& w, const ShaderSupport& s) {
    std::string out;
    for (size_t i = 5; i + 1 < w.size() && (w[i] & 0xffff) == 17 && w[i] >> 16 >= 2; i += w[i] >> 16) {
        const char* name = nullptr;
        bool have = true;
        const auto is = [&](const char* n, bool h) { name = n, have = h; };
        switch (w[i + 1]) {
            case 2: is("geometry shaders", s.f.geometryShader); break;
            case 3: is("tessellation", s.f.tessellationShader); break;
            case 9: is("16-bit floats", s.float16); break;
            case 10: is("64-bit floats", s.f.shaderFloat64); break;
            case 11: is("64-bit integers", s.f.shaderInt64); break;
            case 12: is("64-bit atomics", s.int64_atomics); break;
            case 22: is("16-bit integers", s.f.shaderInt16); break;
            case 25: is("gather with offsets", s.f.shaderImageGatherExtended); break;
            case 27: is("multisampled storage images", s.f.shaderStorageImageMultisample); break;
            case 32: is("clip distances", s.f.shaderClipDistance); break;
            case 33: is("cull distances", s.f.shaderCullDistance); break;
            case 34: case 45: is("cube arrays", s.f.imageCubeArray); break;
            case 35: is("shading per sample", s.f.sampleRateShading); break;
            case 53: is("transform feedback", s.transform_feedback); break;
            case 55: is("reading storage images of any format", s.f.shaderStorageImageReadWithoutFormat); break;
            case 56: is("writing storage images of any format", s.f.shaderStorageImageWriteWithoutFormat); break;
            case 57: is("several viewports", s.f.multiViewport); break;
            case 61: is("subgroups", s.subgroup & VK_SUBGROUP_FEATURE_BASIC_BIT); break;
            case 62: is("subgroup votes", s.subgroup & VK_SUBGROUP_FEATURE_VOTE_BIT); break;
            case 63: is("subgroup arithmetic", s.subgroup & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT); break;
            case 64: is("subgroup ballots", s.subgroup & VK_SUBGROUP_FEATURE_BALLOT_BIT); break;
            case 65: is("subgroup shuffles", s.subgroup & VK_SUBGROUP_FEATURE_SHUFFLE_BIT); break;
            case 68: is("subgroup quads", s.subgroup & VK_SUBGROUP_FEATURE_QUAD_BIT); break;
            case 4427: is("draw parameters", s.draw_parameters); break;
            case 4433: is("16-bit storage", s.storage16); break;
            case 5251: is("NVIDIA's geometry passthrough", s.nv_passthrough); break;
            case 5254: is("viewport and layer from vertex shaders", s.viewport_layer); break;
            case 5255: is("NVIDIA's viewport masks", s.nv_viewport_mask); break;
            case 5301: is("indices that differ between pixels", s.non_uniform); break;
            case 5378: is("ordered pixels", s.interlock); break;
            case 5379: is("demoted pixels", s.demote); break;
            default: break;
        }
        if (!name || have) continue;
        if (!out.empty()) out += ", ";
        out += name;
    }
    return out;
}

}  // namespace nxrt::nvn
