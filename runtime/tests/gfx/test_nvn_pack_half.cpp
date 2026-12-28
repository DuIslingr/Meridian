// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_exact_pack_half on the graphics card: every half float's neighbourhood against a conversion written another way.
#include <cmath>
#include <cstring>
#include <vector>

#include "nvn_spirv_patch.h"
#include "nxrt/gfx.h"
#include "test_framework.h"
NXTEST_GROUP(gfx_nvn_pack_half)
using namespace nxrt::gfx;

namespace {

// glslangValidator -V --target-env vulkan1.1:
//   #version 450
//   layout(local_size_x = 64) in;
//   layout(set = 0, binding = 0, std430) buffer Data { uvec4 v[]; };
//   void main() { uint i = gl_GlobalInvocationID.x; v[i].z = packHalf2x16(uintBitsToFloat(v[i].xy)); }
const uint32_t kPackHalf[] = {
    0x7230203, 0x10300, 0x8000b, 0x28, 0x0, 0x20011, 0x1, 0x6000b, 0x1, 0x4c534c47, 0x6474732e, 0x3035342e,
    0x0, 0x3000e, 0x0, 0x1, 0x6000f, 0x5, 0x4, 0x6e69616d, 0x0, 0xb, 0x60010, 0x4,
    0x11, 0x40, 0x1, 0x1, 0x30003, 0x2, 0x1c2, 0x40005, 0x4, 0x6e69616d, 0x0, 0x30005,
    0x8, 0x69, 0x80005, 0xb, 0x475f6c67, 0x61626f6c, 0x766e496c, 0x7461636f, 0x496e6f69, 0x44, 0x40005, 0x12,
    0x61746144, 0x0, 0x40006, 0x12, 0x0, 0x76, 0x30005, 0x14, 0x0, 0x40047, 0xb, 0xb,
    0x1c, 0x40047, 0x11, 0x6, 0x10, 0x30047, 0x12, 0x2, 0x50048, 0x12, 0x0, 0x23,
    0x0, 0x40047, 0x14, 0x21, 0x0, 0x40047, 0x14, 0x22, 0x0, 0x40047, 0x27, 0xb,
    0x19, 0x20013, 0x2, 0x30021, 0x3, 0x2, 0x40015, 0x6, 0x20, 0x0, 0x40020, 0x7,
    0x7, 0x6, 0x40017, 0x9, 0x6, 0x3, 0x40020, 0xa, 0x1, 0x9, 0x4003b, 0xa,
    0xb, 0x1, 0x4002b, 0x6, 0xc, 0x0, 0x40020, 0xd, 0x1, 0x6, 0x40017, 0x10,
    0x6, 0x4, 0x3001d, 0x11, 0x10, 0x3001e, 0x12, 0x11, 0x40020, 0x13, 0xc, 0x12,
    0x4003b, 0x13, 0x14, 0xc, 0x40015, 0x15, 0x20, 0x1, 0x4002b, 0x15, 0x16, 0x0,
    0x40017, 0x19, 0x6, 0x2, 0x40020, 0x1a, 0xc, 0x10, 0x30016, 0x1e, 0x20, 0x40017,
    0x1f, 0x1e, 0x2, 0x4002b, 0x6, 0x22, 0x2, 0x40020, 0x23, 0xc, 0x6, 0x4002b,
    0x6, 0x25, 0x40, 0x4002b, 0x6, 0x26, 0x1, 0x6002c, 0x9, 0x27, 0x25, 0x26,
    0x26, 0x50036, 0x2, 0x4, 0x0, 0x3, 0x200f8, 0x5, 0x4003b, 0x7, 0x8, 0x7,
    0x50041, 0xd, 0xe, 0xb, 0xc, 0x4003d, 0x6, 0xf, 0xe, 0x3003e, 0x8, 0xf,
    0x4003d, 0x6, 0x17, 0x8, 0x4003d, 0x6, 0x18, 0x8, 0x60041, 0x1a, 0x1b, 0x14,
    0x16, 0x18, 0x4003d, 0x10, 0x1c, 0x1b, 0x7004f, 0x19, 0x1d, 0x1c, 0x1c, 0x0,
    0x1, 0x4007c, 0x1f, 0x20, 0x1d, 0x6000c, 0x6, 0x21, 0x1, 0x3a, 0x20, 0x70041,
    0x23, 0x24, 0x14, 0x16, 0x17, 0x22, 0x3003e, 0x24, 0x21, 0x100fd, 0x10038,
};

uint32_t half_of(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, 4);
    const uint32_t sign = bits >> 31 << 15;
    if (std::isnan(f)) return sign | 0x7e00u;
    const double a = std::fabs(static_cast<double>(f));
    if (a >= 65520.0) return sign | 0x7c00u;
    if (a < 0x1p-14) return sign | static_cast<uint32_t>(std::nearbyint(a * 0x1p24));       // a denormal half counts in 2^-24
    int e;
    const double m = std::frexp(a, &e);                                                     // a = m * 2^e, m in [0.5, 1)
    return sign | (static_cast<uint32_t>((e + 14) * 1024) + static_cast<uint32_t>(std::nearbyint(m * 2048.0)) - 1024u);
}

// Runs the shader over v (xy in, z out).
void run(Device& d, const std::vector<uint32_t>& words, std::vector<uint32_t>& v) {
    const VkDevice dev = d.device();
    Buffer buffer;
    REQUIRE(d.create_buffer(v.size() * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryUse::Readback, &buffer) == VK_SUCCESS);
    std::memcpy(buffer.mapped, v.data(), v.size() * 4);
    d.flush_buffer(buffer);
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &binding;
    VkDescriptorSetLayout sl;
    REQUIRE(vkCreateDescriptorSetLayout(dev, &li, nullptr, &sl) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &sl;
    VkPipelineLayout pl;
    REQUIRE(vkCreatePipelineLayout(dev, &pli, nullptr, &pl) == VK_SUCCESS);
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    VkDescriptorPool pool;
    REQUIRE(vkCreateDescriptorPool(dev, &pi, nullptr, &pool) == VK_SUCCESS);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &sl;
    VkDescriptorSet set;
    REQUIRE(vkAllocateDescriptorSets(dev, &ai, &set) == VK_SUCCESS);
    VkDescriptorBufferInfo bi{buffer.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = set;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    wr.pBufferInfo = &bi;
    vkUpdateDescriptorSets(dev, 1, &wr, 0, nullptr);
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = words.size() * 4;
    mi.pCode = words.data();
    VkShaderModule module;
    REQUIRE(vkCreateShaderModule(dev, &mi, nullptr, &module) == VK_SUCCESS);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.layout = pl;
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module;
    ci.stage.pName = "main";
    VkPipeline pipeline;
    REQUIRE(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline) == VK_SUCCESS);
    REQUIRE(d.submit_once([&](VkCommandBuffer cmd) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(cmd, static_cast<uint32_t>(v.size() / 4 / 64), 1, 1);
        VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    }));
    d.invalidate_buffer(buffer);
    std::memcpy(v.data(), buffer.mapped, v.size() * 4);
    vkDestroyPipeline(dev, pipeline, nullptr);
    vkDestroyShaderModule(dev, module, nullptr);
    vkDestroyDescriptorPool(dev, pool, nullptr);
    vkDestroyPipelineLayout(dev, pl, nullptr);
    vkDestroyDescriptorSetLayout(dev, sl, nullptr);
    d.destroy_buffer(buffer);
}

uint32_t wrong(const std::vector<uint32_t>& v, bool print) {
    uint32_t n = 0;
    for (size_t i = 0; i < v.size(); i += 4) {
        const uint32_t want = half_of(v[i]) | half_of(v[i + 1]) << 16;
        if (v[i + 2] != want && ++n <= 5 && print) std::printf("    %08x %08x: %08x, not %08x\n", v[i], v[i + 1], v[i + 2], want);
    }
    return n;
}

}  // namespace

NXTEST(every_half_and_its_neighbours) {
    DeviceDesc desc;
    desc.headless = 1;
    desc.validation = 1;
    std::string error;
    auto d = Device::create(desc, &error);
    REQUIRE(d);
    // Each of the 65536 upper halves of a float with lower halves on, just under and just over the points where the rounding turns.
    std::vector<uint32_t> bits;
    for (uint32_t hi = 0; hi < 0x10000; ++hi)
        for (uint32_t lo : {0x0000u, 0x0001u, 0x0fffu, 0x1000u, 0x1001u, 0x2000u, 0x3000u, 0x7fffu, 0x8000u, 0xefffu, 0xf000u, 0xffffu}) bits.push_back(hi << 16 | lo);
    std::vector<uint32_t> v(bits.size() * 4);
    for (size_t i = 0; i < bits.size(); ++i) {
        v[4 * i] = bits[i];
        v[4 * i + 1] = bits[(i * 7919 + 13) % bits.size()];
    }
    const std::vector<uint32_t> plain(std::begin(kPackHalf), std::end(kPackHalf));
    std::vector<uint32_t> exact, again;
    REQUIRE(nxrt::nvn::be::gpu::spirv_exact_pack_half(plain, exact));
    CHECK(!nxrt::nvn::be::gpu::spirv_exact_pack_half(exact, again));       // none is left
    std::vector<uint32_t> a = v, b = v;
    run(*d, plain, a);
    run(*d, exact, b);
    uint32_t nan = 0, step = 0, more = 0;                      // how the driver's own differs: NaN on one side only, by one step, by more
    for (size_t i = 0; i < a.size(); i += 4) {
        const uint32_t got = a[i + 2] & 0xffffu, want = half_of(a[i]);
        const bool gn = (got & 0x7fffu) > 0x7c00u, wn = (want & 0x7fffu) > 0x7c00u;
        if (gn != wn) ++nan;
        else if (!gn && got != want) ++(got + 1 == want ? step : more);
    }
    std::printf("    in x: %u NaN on one side only, %u one step nearer to zero, %u other\n", nan, step, more);
    std::printf("    %s: the driver's own differs for %u of %zu pairs\n", d->properties().deviceName, wrong(a, true), bits.size());
    CHECK_EQ(wrong(b, true), 0u);
    CHECK_EQ(d->validation_stats().errors, 0u);
}
