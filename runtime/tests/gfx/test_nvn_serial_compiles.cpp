// SPDX-License-Identifier: GPL-3.0-or-later
// [nvn] serial_compiles: pipelines made by many threads reach the driver one at a time.
#include <atomic>
#include <thread>
#include <vector>

#include "compute_cases.h"
#include "nvn_pipeline.h"
NXTEST_GROUP(gfx_nvn_serial_compiles)

using namespace nvnapp;

NXTEST(one_compile_at_a_time) {
    nxrt::config_set("nvn", "serial_compiles", "1");
    const App::ShaderBlob* any = synth("screen.vert");
    if (!any) { nxtest::skip("no synthetic shaders"); return; }
    App app;
    if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
    const VkDevice dev = app.dev->device();
    // glslangValidator: #version 450 / layout(local_size_x = 8) in; void main() {}
    static const uint32_t kEmpty[] = {0x07230203, 0x00010000, 0, 6, 0, 0x00020011, 1, 0x0003000e, 0, 1, 0x0005000f, 5, 4, 0x6e69616d, 0,
                                      0x00060010, 4, 17, 8, 1, 1, 0x00020013, 2, 0x00030021, 3, 2, 0x00050036, 2, 4, 0, 3, 0x000200f8, 5, 0x000100fd, 0x00010038};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof kEmpty;
    mi.pCode = kEmpty;
    VkShaderModule m = VK_NULL_HANDLE;
    REQUIRE(vkCreateShaderModule(dev, &mi, nullptr, &m) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    REQUIRE(vkCreatePipelineLayout(dev, &li, nullptr, &layout) == VK_SUCCESS);
    std::atomic<int> bad{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < 8; ++t)
        pool.emplace_back([&] {
            for (int i = 0; i < 50; ++i) {
                VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
                ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
                ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                ci.stage.module = m;
                ci.stage.pName = "main";
                ci.layout = layout;
                VkPipeline p = VK_NULL_HANDLE;
                if (nxrt::nvn::be::gpu::create_compute_pipeline_tracked(dev, VK_NULL_HANDLE, &ci, &p) != VK_SUCCESS) ++bad;
                vkDestroyPipeline(dev, p, nullptr);
            }
        });
    for (std::thread& t : pool) t.join();
    vkDestroyPipelineLayout(dev, layout, nullptr);
    vkDestroyShaderModule(dev, m, nullptr);
    CHECK_EQ(bad.load(), 0);
    CHECK_EQ(nxrt::nvn::be::gpu::compiles_at_driver_peak(), 1);
}
