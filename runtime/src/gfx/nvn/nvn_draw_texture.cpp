// SPDX-License-Identifier: GPL-3.0-or-later
// The pipelines of nvnCommandBufferDrawTexture (nvn_draw_texture.h). The shaders are made by scripts/gen_draw_texture_shaders.py.
#include "nvn_draw_texture.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>

#include "nvn_gpu_internal.h"
#include "nxrt/log.h"

namespace nxrt::nvn::be::gpu {
namespace {

#include "draw_texture_shaders.inc"

struct Push { float dst[4], src[4]; int32_t alpha_func; float alpha_ref; };

VkDescriptorSetLayout g_sets = VK_NULL_HANDLE;
VkPipelineLayout g_layout = VK_NULL_HANDLE;
VkShaderModule g_vert = VK_NULL_HANDLE, g_frag = VK_NULL_HANDLE;
std::unordered_map<std::string, VkPipeline> g_pipes;
bool g_tried = false;

bool init() {
    if (g_tried) return g_frag != VK_NULL_HANDLE;
    g_tried = true;
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo si = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.bindingCount = 1;
    si.pBindings = &b;
    const VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    bool ok = vkCreateDescriptorSetLayout(vkdev(), &si, nullptr, &g_sets) == VK_SUCCESS;
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &g_sets;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pr;
    ok = ok && vkCreatePipelineLayout(vkdev(), &li, nullptr, &g_layout) == VK_SUCCESS;
    const auto module = [](const uint32_t* words, size_t bytes, VkShaderModule* out) {
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = bytes;
        mi.pCode = words;
        return vkCreateShaderModule(vkdev(), &mi, nullptr, out) == VK_SUCCESS;
    };
    ok = ok && module(kDrawTextureVert, sizeof kDrawTextureVert, &g_vert) && module(kDrawTextureFrag, sizeof kDrawTextureFrag, &g_frag);
    if (!ok) NXLOG_E("nvn.gpu", "DrawTexture: its shaders could not be made, what it draws is missing");
    return ok;
}

VkPipeline pipeline_for(const DrawTexture& d) {
    std::string key(reinterpret_cast<const char*>(d.color_formats), d.color_count * sizeof(VkFormat));
    const uint32_t rest[] = {static_cast<uint32_t>(d.depth_format), d.has_stencil ? 1u : 0u, d.samples};
    key.append(reinterpret_cast<const char*>(rest), sizeof rest).append(reinterpret_cast<const char*>(&d.blend), sizeof d.blend);
    if (const auto it = g_pipes.find(key); it != g_pipes.end()) return it->second;

    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = g_vert;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = g_frag;
    stages[0].pName = stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(d.samples);
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState att[8] = {};
    att[0] = d.blend;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = d.color_count;
    cb.pAttachments = att;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 3;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = d.color_count;
    ri.pColorAttachmentFormats = d.color_formats;
    ri.depthAttachmentFormat = d.depth_format != VK_FORMAT_S8_UINT ? d.depth_format : VK_FORMAT_UNDEFINED;
    ri.stencilAttachmentFormat = d.has_stencil ? d.depth_format : VK_FORMAT_UNDEFINED;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    gi.stageCount = 2;
    gi.pStages = stages;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &dy;
    gi.layout = g_layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(vkdev(), VK_NULL_HANDLE, 1, &gi, nullptr, &p) != VK_SUCCESS) {
        NXLOG_E("nvn.gpu", "DrawTexture: no pipeline for format %d", static_cast<int>(d.color_formats[0]));
        p = VK_NULL_HANDLE;
    }
    g_pipes.emplace(std::move(key), p);
    return p;
}

}  // namespace

bool record_draw_texture(Frame& f, const DrawTexture& d) {
    if (!d.view || !d.sampler || !d.color_count || d.color_count > 8 || !d.scissor.extent.width || !d.scissor.extent.height || !init()) return false;
    const VkPipeline pipe = pipeline_for(d);
    const VkDescriptorSet set = pipe ? f.alloc_set(g_sets) : VK_NULL_HANDLE;
    if (!set) return false;
    const VkDescriptorImageInfo ii = {d.sampler, d.view, d.layout};
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(vkdev(), 1, &w, 0, nullptr);
    Push p = {};
    std::memcpy(p.dst, d.dst, sizeof p.dst);
    std::memcpy(p.src, d.src, sizeof p.src);
    p.alpha_func = d.alpha_func;
    p.alpha_ref = d.alpha_ref;
    vkCmdBindPipeline(f.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdSetViewport(f.cb, 0, 1, &d.viewport);
    vkCmdSetScissor(f.cb, 0, 1, &d.scissor);
    vkCmdSetBlendConstants(f.cb, d.blend_color);
    vkCmdBindDescriptorSets(f.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(f.cb, g_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
    vkCmdDraw(f.cb, 4, 1, 0, 0);
    return true;
}

void draw_texture_shutdown() {
    for (auto& [key, p] : g_pipes)
        if (p) vkDestroyPipeline(vkdev(), p, nullptr);
    g_pipes.clear();
    if (g_vert) vkDestroyShaderModule(vkdev(), g_vert, nullptr);
    if (g_frag) vkDestroyShaderModule(vkdev(), g_frag, nullptr);
    if (g_layout) vkDestroyPipelineLayout(vkdev(), g_layout, nullptr);
    if (g_sets) vkDestroyDescriptorSetLayout(vkdev(), g_sets, nullptr);
    g_vert = g_frag = VK_NULL_HANDLE;
    g_layout = VK_NULL_HANDLE;
    g_sets = VK_NULL_HANDLE;
    g_tried = false;
}

}  // namespace nxrt::nvn::be::gpu
