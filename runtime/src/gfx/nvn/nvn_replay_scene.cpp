// SPDX-License-Identifier: GPL-3.0-or-later
// HDR tone map, scene and temporal upscaling, and the scene's camera and depth, taken while the game's commands are drawn (nvn_replay.cpp).
// Render thread only.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "nxrt/extras.h"
#include "nxrt/log.h"
#include "extras/fsr1_spatial.h"
#include "extras/hdr_live.h"
#include "extras/hdr_nvn.h"
#include "extras/spatial_upscaler.h"
#include "extras/temporal.h"
#include "nvn_guest_read.h"
#include "nvn_replay_hooks.h"

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "nvn.replay";

Texture* g_su_tex = nullptr;                 // scene upscaler (S14), see replay_scene_upscale_for_draw
VkImageView g_su_view = VK_NULL_HANDLE;
Ref<Texture> g_tsr_depth;                    // temporal upscaling: G-buffer depth target that gave this frame's camera
Ref<Texture> g_scene_depth;                  // latest 3D G-buffer depth target for read-only overlay occlusion (nav ribbon)
int g_scene_depth_mode = 0;                  // 0=fwd [0,1], 1=rev [0,1], 2=fwd [-1,1], 3=rev [-1,1]
bool g_scene_vp_valid = false;               // render-thread same-frame unjittered scene VP for 3D nav overlay
bool g_scene_vp_captured = false;
uint32_t g_scene_vp_w = 0, g_scene_vp_h = 0;
float g_scene_vp[16] = {};

uint64_t g_tsr_frame = 0;                    // temporal upscaling: tone-map draws so far (the jitter phase of the frame being drawn)

// Per-submission cache for vertex UBO 0 temporal jittering: avoids re-running 4x4 Gauss-Jordan parse_camera() + F->upload() + memcpy
// thousands of times per frame on the same camera block (and keeps its upload offset stable so SetCache hits on draws 2..N).
struct TsrUboCacheEntry {
    uint64_t addr = 0;
    VkDeviceSize n = 0;
    uint32_t w = 0, h = 0;
    uint64_t tsr_frame = 0;
    bool jittered = false;
    UploadAlloc u;
};
constexpr uint32_t kTsrCacheSlots = 16;
TsrUboCacheEntry g_tsr_cache[kTsrCacheSlots];
uint32_t g_tsr_cache_n = 0;
uint32_t g_tsr_cache_next = 0;

// Parse XC2's G-buffer scene camera UBO (vp_c3: 3x4 row-major V + 4x4 row-major P + 4x4 row-major VP) into an
// unjittered column-major VP matrix matching GLSL mat4 / gf::util::getScreenPos.
bool try_extract_scene_vp(const uint32_t* words, size_t n_words, float out_vp[16]) {
    if (!words || n_words < 44) return false;
    float f[44];
    std::memcpy(f, words, sizeof f);
    for (int i = 0; i < 44; ++i) {
        if (!std::isfinite(f[i])) return false;
    }
    for (int r = 0; r < 3; ++r) {
        const double len = static_cast<double>(f[r * 4 + 0]) * f[r * 4 + 0] +
                           static_cast<double>(f[r * 4 + 1]) * f[r * 4 + 1] +
                           static_cast<double>(f[r * 4 + 2]) * f[r * 4 + 2];
        if (std::fabs(len - 1.0) > 0.02) return false;
    }
    const double d01 = static_cast<double>(f[0]) * f[4] + static_cast<double>(f[1]) * f[5] + static_cast<double>(f[2]) * f[6];
    const double d02 = static_cast<double>(f[0]) * f[8] + static_cast<double>(f[1]) * f[9] + static_cast<double>(f[2]) * f[10];
    const double d12 = static_cast<double>(f[4]) * f[8] + static_cast<double>(f[5]) * f[9] + static_cast<double>(f[6]) * f[10];
    if (std::fabs(d01) > 0.02 || std::fabs(d02) > 0.02 || std::fabs(d12) > 0.02) return false;

    const auto pat = [&](int r, int c) -> double { return static_cast<double>(f[12 + r * 4 + c]); };
    const double s32 = pat(3, 2);
    const bool proj_ok =
        std::fabs(std::fabs(s32) - 1.0) < 0.01 &&
        std::fabs(pat(0, 0)) >= 0.2 && std::fabs(pat(0, 0)) <= 8.0 &&
        std::fabs(pat(1, 1)) >= 0.2 && std::fabs(pat(1, 1)) <= 8.0 &&
        std::fabs(pat(0, 1)) < 1e-3 && std::fabs(pat(0, 3)) < 1e-3 &&
        std::fabs(pat(1, 0)) < 1e-3 && std::fabs(pat(1, 3)) < 1e-3 &&
        std::fabs(pat(2, 0)) < 1e-3 && std::fabs(pat(2, 1)) < 1e-3 &&
        std::fabs(pat(3, 0)) < 1e-3 && std::fabs(pat(3, 1)) < 1e-3 &&
        std::fabs(pat(3, 3)) < 1e-3;
    if (!proj_ok) return false;

    if (std::fabs(static_cast<double>(f[40]) - s32 * f[8])  >= 0.02 ||
        std::fabs(static_cast<double>(f[41]) - s32 * f[9])  >= 0.02 ||
        std::fabs(static_cast<double>(f[42]) - s32 * f[10]) >= 0.02 ||
        std::fabs(static_cast<double>(f[43]) - s32 * f[11]) >= 0.05) {
        return false;
    }

    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out_vp[c * 4 + r] = f[28 + r * 4 + c];
        }
    }
    const float j02 = f[14];
    const float j12 = f[18];
    if (std::fabs(j02) < 0.05f && std::fabs(j12) < 0.05f) {
        for (int c = 0; c < 4; ++c) {
            out_vp[c * 4 + 0] -= j02 * f[8 + c];
            out_vp[c * 4 + 1] -= j12 * f[8 + c];
        }
    }
    return true;
}

void temporal_gbuffer_note() {
    if (replay_host_ncolor() < 4 || !replay_host_depth_tex() || !replay_host_stage(kVertex) || extras::temporal_camera_ready()) return;
    const ReplayUboBind u = replay_host_ubo(kVertex, 0);
    if (!u.addr || u.size < 272) return;
    uint32_t w[68];
    guest_read(w, host_ptr(u.addr), sizeof w);
    replay_tsr_jitter_block(w, 68);                                       // the camera as the draw sees it (the bound copy is jittered the same way)
    extras::temporal_note_gbuffer(w, 68);
    if (extras::temporal_camera_ready()) g_tsr_depth = replay_host_depth_tex_ref();
}

// The tone-map draw with a temporal mode: the largest 2D colour input is the HDR scene; the SDK's result (target size) replaces it for this draw.
void temporal_for_draw(const ProgLayout& pl) {
    ++g_tsr_frame;                                                        // one tone-map draw per frame: the next frame's jitter phase
    replay_tsr_cache_clear();
    Frame* F = replay_host_frame();
    Texture* target = replay_host_color_tex(0);
    Texture* depth = g_tsr_depth.get();
    static bool told_intercept = false, told_input = false, told_depth = false;
    if (!told_intercept) {
        told_intercept = true;
        const ShaderInfo* fs = replay_host_stage(kFragment);
        NXLOG_I(kTag, "temporal: tone-map draw %s intercepted (target %ux%u)", fs ? fs->hash.c_str() : "-",
                target ? target->b.width : 0, target ? target->b.height : 0);
    }
    if (!extras::temporal_camera_ready()) {                              // counts the frames without a camera (warns after 120)
        extras::temporal_evaluate(nullptr, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED, {}, {}, false);
        return;
    }
    if (!tex_gpu(target) || !depth || !tex_gpu(depth)) {
        if (!told_depth) {
            told_depth = true;
            NXLOG_W(kTag, "temporal: camera found but no usable target / G-buffer depth texture at the tone-map draw");
        }
        return;
    }
    const BindingDesc* best = nullptr;
    TexResolved best_r{};
    uint64_t best_area = 0;
    for (const BindingDesc& d : pl.bindings) {
        if (d.type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) continue;
        const DescriptorBinding& b = d.shader->refl.bindings[d.index];
        if (b.nvn.source != NvnSource::SamplerBinding && b.nvn.source != NvnSource::HandleInUniform) continue;
        if (replay_host_view_type_for(b) != VK_IMAGE_VIEW_TYPE_2D) continue;
        TexResolved r = replay_host_resolve_texture(d);
        if (!r.tex || !tex_gpu(r.tex) || tex_is_depth(r.tex) || replay_host_shares_image(r.tex, depth)) continue;
        const VkExtent3D e = tex_image_extent(r.tex, 0);
        const uint64_t area = static_cast<uint64_t>(e.width) * e.height;
        if (area > best_area) { best_area = area; best = &d; best_r = r; }
    }
    if (!best) {
        if (!told_input) {
            told_input = true;
            NXLOG_W(kTag, "temporal: the tone-map draw samples no 2D colour texture to use as the scene");
        }
        return;
    }
    const DescriptorBinding& b = best->shader->refl.bindings[best->index];
    const VkExtent3D ce = tex_image_extent(best_r.tex, 0), de = tex_image_extent(depth, 0), te = tex_image_extent(target, 0);
    const VkExtent2D render{std::min(ce.width, de.width), std::min(ce.height, de.height)};
    replay_host_end_pass();                                               // compute work cannot run inside a render pass
    tex_ensure_current(best_r.tex, *F);
    tex_transition(best_r.tex, *F, tex_sampled_layout(best_r.tex));
    const VkImageView src = tex_sampled_view(best_r.tex, replay_host_make_request(b, best_r));
    tex_transition(depth, *F, tex_sampled_layout(depth));
    ViewRequest dr;
    dr.depth_aspect = true;
    VkImageView dv = tex_sampled_view(depth, dr);
    if (!src || !dv) return;
    VkImageView out = extras::temporal_evaluate(&device(), F->cb, src, dv, tex_sampled_layout(depth), render, VkExtent2D{te.width, te.height},
                                                replay_host_depth_mode() == NVN_DEPTH_MODE_NEAR_IS_MINUS_W);
    replay_host_mark_dirty(kAllDirty);                                    // the SDKs bind their own compute state
    if (out) {
        g_su_tex = best_r.tex;
        g_su_view = out;
    }
}

}  // namespace

bool replay_hdr_highlights_kept() {
    return extras::hdr_highlights_kept();
}

bool replay_hdr_sdr_tone_map(bool xfb, const ShaderInfo* fs_stage) {
    return !xfb && extras::hdr_shown_as_sdr() && fs_stage && extras::hdr_tonemap_patched(fs_stage->hash);
}

// XC3/XCX: try_temporal_upscaled_output_compute (nvn_replay.cpp) replaces a compute upscale pass with the temporal upscaler: it starts the
// frame's jitter phase as the tone-map draw does, and gets the G-buffer depth target that gave this frame's camera (null: none yet).
Texture* replay_temporal_begin_compute_frame() {
    ++g_tsr_frame;
    replay_tsr_cache_clear();
    return g_tsr_depth.get();
}

bool replay_temporal_wanted() {
    return extras::temporal_wanted();
}

void replay_tsr_cache_clear() {
    g_tsr_cache_n = 0;
    g_tsr_cache_next = 0;
}

bool replay_tsr_jitter_block(uint32_t* words, size_t n_words) {
    Texture* d = replay_host_depth_tex();
    if (!d || !tex_gpu(d)) return false;
    const VkExtent3D e = tex_image_extent(d, 0);
    return extras::temporal_jitter_block(words, n_words, e.width, e.height, g_tsr_frame);
}

bool replay_tsr_try_bind_ubo(const BindingDesc& d, int idx, const ReplayUboBind& bind, const BufRef& br,
                             VkDeviceSize want, VkDeviceSize align, float ufs, VkDescriptorBufferInfo* out_bi) {
    Texture* dtex = replay_host_depth_tex();
    const bool tsr = (d.nvn_stage == kVertex && idx == 0 && bind.size >= 272 && extras::temporal_wanted() && dtex != nullptr);
    if (!br.ok || !tsr || ufs != 1.0f) return false;
    const VkExtent3D de = tex_gpu(dtex) ? tex_image_extent(dtex, 0) : VkExtent3D{0, 0, 0};
    const VkDeviceSize n = std::min<VkDeviceSize>({want, br.avail, 65536});
    if (de.width < 16 || de.height < 16 || n < 272) return false;

    for (uint32_t ci = 0; ci < g_tsr_cache_n; ++ci) {
        const TsrUboCacheEntry& ce = g_tsr_cache[ci];
        if (ce.addr == bind.addr && ce.n == n && ce.w == de.width && ce.h == de.height && ce.tsr_frame == g_tsr_frame) {
            if (ce.jittered) {
                *out_bi = {ce.u.buffer, ce.u.offset, n};
                return true;
            }
            return false;
        }
    }

    const uint8_t* src = host_ptr(bind.addr);
    if (!src) return false;
    uint32_t hdr[68];
    guest_read(hdr, src, sizeof hdr);
    const bool did_jit = extras::temporal_jitter_block(hdr, 68, de.width, de.height, g_tsr_frame);
    UploadAlloc u;
    bool bound_tsr = false;
    if (did_jit) {
        Frame* F = replay_host_frame();
        u = F->upload(n, std::max<VkDeviceSize>(align, 256));
        if (u) {
            std::memcpy(u.ptr, hdr, sizeof hdr);
            if (n > sizeof hdr) guest_read(u.ptr + sizeof hdr, src + sizeof hdr, static_cast<size_t>(n - sizeof hdr));
            *out_bi = {u.buffer, u.offset, n};
            bound_tsr = true;
        }
    }
    if (!did_jit || bound_tsr) {
        const uint32_t slot = g_tsr_cache_n < kTsrCacheSlots ? g_tsr_cache_n++ : (g_tsr_cache_next++ & (kTsrCacheSlots - 1));
        g_tsr_cache[slot] = {bind.addr, n, de.width, de.height, g_tsr_frame, did_jit && bound_tsr, u};
    }
    return bound_tsr;
}

void replay_scene_before_draw() {
    if (extras::temporal_wanted()) temporal_gbuffer_note();

    const uint32_t ncolor = replay_host_ncolor();
    Texture* depth_tex = replay_host_depth_tex();
    const DepthStencilInfo& ds = replay_host_ds();
    if (ncolor >= 4 && depth_tex && depth_tex->b.width >= 320 && ds.depth_test && ds.depth_write) {
        g_scene_depth = replay_host_depth_tex_ref();
        const bool neg1 = (replay_host_depth_mode() == NVN_DEPTH_MODE_NEAR_IS_MINUS_W);
        const int dfn = replay_host_effective_depth_func();
        const bool rev = (dfn == NVN_DEPTH_FUNC_GREATER || dfn == NVN_DEPTH_FUNC_GEQUAL);
        g_scene_depth_mode = (neg1 ? 2 : 0) + (rev ? 1 : 0);
        const uint32_t dw = depth_tex->b.width;
        const uint32_t dh = depth_tex->b.height;
        if (!g_scene_vp_captured || dw > g_scene_vp_w || dh > g_scene_vp_h) {
            for (uint32_t bi = 0; bi < 16; ++bi) {
                const ReplayUboBind u = replay_host_ubo(kVertex, bi);
                if (u.addr && u.size >= 176) {
                    if (const void* hp = host_ptr(u.addr); hp && guest_there(hp, u.size)) {
                        if (try_extract_scene_vp(reinterpret_cast<const uint32_t*>(hp), u.size / 4, g_scene_vp)) {
                            g_scene_vp_valid = true;
                            g_scene_vp_captured = true;
                            g_scene_vp_w = dw;
                            g_scene_vp_h = dh;
                            break;
                        }
                    }
                }
            }
        }
    }
}

void replay_scene_upscale_for_draw(const ProgLayout& pl) {
    g_su_tex = nullptr;
    g_su_view = VK_NULL_HANDLE;
    if (!extras::temporal_wanted() && !extras::scene_upscale_wanted()) return;
    const ShaderInfo* fs = replay_host_stage(kFragment);
    const uint32_t ncolor = replay_host_ncolor();
    Texture* target = replay_host_color_tex(0);
    if (!fs || ncolor == 0 || !target) return;
    if (fs->tonemap_cached_gen != fs->gen) {
        fs->tonemap_cached = extras::hdr_is_tonemap(fs->spirv, fs->hash) ? 1 : 0;
        fs->tonemap_cached_gen = fs->gen;
    }
    if (!fs->tonemap_cached) return;

    Frame* F = replay_host_frame();
    Texture* cur_depth = replay_host_depth_tex();
    // A game that enlarges its picture in a compute pass behind the tone map gets the temporal upscaler there
    // (try_temporal_upscaled_output_compute): the frame's camera must be left for it.
    if (extras::temporal_at_tonemap() && extras::temporal_wanted()) {
        temporal_for_draw(pl);
        return;
    }
    if (!extras::scene_upscale_wanted()) return;
    if (!tex_gpu(target)) return;
    const VkExtent3D te = tex_extent(target, 0);
    for (const BindingDesc& d : pl.bindings) {
        if (d.type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) continue;
        const DescriptorBinding& b = d.shader->refl.bindings[d.index];
        if (b.nvn.source != NvnSource::SamplerBinding && b.nvn.source != NvnSource::HandleInUniform) continue;
        if (replay_host_view_type_for(b) != VK_IMAGE_VIEW_TYPE_2D) continue;
        TexResolved r = replay_host_resolve_texture(d);
        if (!r.tex || !tex_gpu(r.tex) || replay_host_shares_image(r.tex, cur_depth)) continue;
        const VkExtent3D se = tex_extent(r.tex, 0);
        if (se.width >= te.width && se.height >= te.height) return;          // nothing to enlarge
        extras::SpatialUpscaler* su = extras::scene_upscaler(&device(), VkExtent2D{se.width, se.height}, VkExtent2D{te.width, te.height});
        if (!su) return;
        replay_host_end_pass();                                               // compute work cannot run inside a render pass
        tex_ensure_current(r.tex, *F);
        tex_transition(r.tex, *F, tex_sampled_layout(r.tex));
        const VkImageView src = tex_sampled_view(r.tex, replay_host_make_request(b, r));
        if (!src) return;
        VkImageView up = su->upscale(F->cb, src, VkExtent2D{se.width, se.height}, VkExtent2D{se.width, se.height}, VkExtent2D{te.width, te.height}, true,
                                     extras::scene_upscale_prescale(), extras::upscale_sharpness());
        if (up) {
            g_su_tex = r.tex;
            g_su_view = up;
        }
        return;
    }
}

bool replay_scene_upscale_override(const Texture* tex, VkImageView* out_view) {
    if (tex && tex == g_su_tex && g_su_view != VK_NULL_HANDLE) {
        *out_view = g_su_view;
        return true;
    }
    return false;
}

void replay_scene_shutdown() {
    replay_tsr_cache_clear();
    g_su_tex = nullptr;
    g_su_view = VK_NULL_HANDLE;
    g_tsr_depth = Ref<Texture>{};
    g_scene_depth = Ref<Texture>{};
    g_scene_vp_valid = false;
    g_scene_vp_captured = false;
    g_scene_vp_w = 0;
    g_scene_vp_h = 0;
}

Ref<Texture> take_scene_depth(int* out_depth_mode) {
    if (out_depth_mode) *out_depth_mode = g_scene_depth_mode;
    return g_scene_depth;
}

bool take_scene_camera(float out_vp[16], bool consume) {
    if (!out_vp) return false;
    if (g_scene_vp_captured) {
        std::memcpy(out_vp, g_scene_vp, sizeof g_scene_vp);
        if (consume) {
            g_scene_vp_captured = false;
            g_scene_vp_w = 0;
            g_scene_vp_h = 0;
        }
        return true;
    }
    if (!consume && g_scene_vp_valid) {
        std::memcpy(out_vp, g_scene_vp, sizeof g_scene_vp);
        return true;
    }
    if (consume) {
        g_scene_vp_valid = false;
        g_scene_vp_w = 0;
        g_scene_vp_h = 0;
    }
    return false;
}

}  // namespace nxrt::nvn::be::gpu
