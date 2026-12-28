// SPDX-License-Identifier: GPL-3.0-or-later
// Rendering to RGB9E5 on a GPU that cannot: the texture's image becomes one it can render to, the content it had stays.
#include "nvn_app.h"

#include "nvn_core.h"
#include "nvn_gpu_internal.h"
NXTEST_GROUP(gfx_nvn_rgb9e5_target)

using namespace nvnapp;
namespace gpu = nxrt::nvn::be::gpu;

namespace {
constexpr int kW = 32, kH = 16;

nxrt::nvn::be::Texture* impl(Tex& t) { return nxrt::nvn::be::host_of<nxrt::nvn::be::Texture>(t.obj.get()); }

// An unsigned float with 5 exponent bits and `m` bits of mantissa.
float small_float(uint32_t v, int m) { return std::ldexp((v >> m ? 1.0f : 0.0f) + static_cast<float>(v & ((1u << m) - 1)) / static_cast<float>(1u << m), static_cast<int>(v >> m) - 15); }

std::vector<uint32_t> texels(App& app, Tex& t) {
    std::vector<uint32_t> px(size_t{kW} * kH);
    nxrt::gfx::Buffer rb;
    gpu::finish();
    gpu::run_frame_sync([&](gpu::Frame& f) {
        if (app.dev->create_buffer(px.size() * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, nxrt::gfx::MemoryUse::Readback, &rb, "test readback") != VK_SUCCESS) return;
        gpu::tex_transition(impl(t), f, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy c = {};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = {kW, kH, 1};
        vkCmdCopyImageToBuffer(f.cb, gpu::tex_image(impl(t)), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buffer, 1, &c);
    });
    if (rb.mapped) std::memcpy(px.data(), rb.mapped, px.size() * 4);
    app.dev->destroy_buffer(rb);
    return px;
}
struct Restore { ~Restore() { gpu::test_no_rgb9e5_targets(false); } };
}  // namespace

NXTEST(a_target_the_gpu_cannot_render_to_gets_another_format) {
    App app;
    App::Opts o;
    o.width = 64;
    o.height = 48;
    REQUIRE(app.init(o));
    gpu::test_no_rgb9e5_targets(true);
    Restore restore;
    auto color = app.make_texture_2d(NVN_FORMAT_RGB9E5F, kW, kH);
    REQUIRE(color != nullptr);
    auto cb = app.make_cmdbuf();
    REQUIRE(cb != nullptr);
    NVNcommandBuffer* c = cb->obj.get();
    const float first[4] = {0.5f, 2.0f, 8.0f, 1.0f}, second[4] = {4.0f, 0.25f, 1.0f, 1.0f};
    NVNtexture* targets[] = {color->obj.get()};
    app.api.nvnCommandBufferBeginRecording(c);
    app.api.nvnCommandBufferSetRenderTargets(c, 1, targets, nullptr, nullptr, nullptr);
    app.api.nvnCommandBufferSetViewport(c, 0, 0, kW, kH);
    app.api.nvnCommandBufferSetScissor(c, 0, 0, kW, kH);
    app.api.nvnCommandBufferClearColor(c, 0, first, NVN_CLEAR_COLOR_MASK_RGBA);
    app.api.nvnCommandBufferSetScissor(c, 0, 0, kW / 2, kH);
    app.api.nvnCommandBufferClearColor(c, 0, second, NVN_CLEAR_COLOR_MASK_RGBA);
    app.end_and_submit(*cb);
    app.finish();
    CHECK(gpu::tex_is_attachment(impl(*color)));
    CHECK_EQ(static_cast<int>(gpu::tex_attachment_format(impl(*color), VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, false)), static_cast<int>(VK_FORMAT_B10G11R11_UFLOAT_PACK32));
    const std::vector<uint32_t> px = texels(app, *color);
    int wrong = 0;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const uint32_t v = px[static_cast<size_t>(y * kW + x)];
            const float* want = x < kW / 2 ? second : first;
            wrong += small_float(v & 0x7ff, 6) != want[0] || small_float(v >> 11 & 0x7ff, 6) != want[1] || small_float(v >> 22, 5) != want[2];
        }
    CHECK_EQ(wrong, 0);
    CHECK_EQ(app.validation().errors, 0ull);
}
