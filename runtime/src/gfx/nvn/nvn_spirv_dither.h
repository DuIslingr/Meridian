// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace nxrt::nvn {
// [nvn] dither_per_pixel: Xenoblade Chronicles 3 swaps the detail models of its scenery through a dither. The fragment shader discards by a
// pattern texture of 64 tiles, 4 x 8 dots each, looked up at
//     p = position on the screen (0..1) * c3[23].xy;  uv = (fract(p.x) * c3[23].z + floor(level * c3[23].w) * c3[23].z, fract(p.y))
// with c3[23].xy = the console's picture size / (4, 8), so one dot covers one of the console's pixels. At a higher render scale a dot covers
// several pixels: clumps of holes instead of a fine screen, which the half-size passes after it (ambient occlusion, shadow mask) no longer
// average away. Both products are multiplied by render_scale[0] of the support buffer, which makes a dot one pixel at every scale.
// Only shaders that show the whole pattern are touched: a discard, factors .x, .y, .z and .w of c3[23], and every .x and .y product going
// into a floor(). Returns true if the words were changed; the support buffer is then used by the shader. Same result at scale 1.
inline bool dither_per_pixel(std::vector<uint32_t>& words) {
    enum : uint32_t {
        OpExtInstImportOp = 11, OpExtInstOp = 12, OpEntryPointOp = 15, OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeArrayOp = 28,
        OpTypeStructOp = 30, OpTypePointerOp = 32, OpConstantOp = 43, OpFunctionOp = 54, OpVariableOp = 59, OpLoadOp = 61, OpStoreOp = 62,
        OpAccessChainOp = 65, OpDecorateOp = 71, OpFMulOp = 133, OpKillOp = 252,
        ModelFragment = 4, DecorationBinding = 33, DecorationDescriptorSet = 34, GlslFloor = 8,
        kCommonBinding = 22, kPatternSize = 23, kRenderScaleMember = 5,   // uniform block c3; its member [23]; SupportBuffer::render_scale
    };
    const std::vector<uint32_t>& in = words;
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    bool fragment = false, discards = false;
    uint32_t f32 = 0, glsl = 0;
    size_t first_function_at = 0;
    std::map<uint32_t, uint32_t> set_of, binding_of, int_const, int_ty_of, load_of, var_ty, pointee, array_elem;
    std::map<uint32_t, std::vector<uint32_t>> members, stored;
    struct Chain { uint32_t type; const uint32_t* w; uint32_t n; };          // base and indices
    std::map<uint32_t, Chain> chain;
    std::set<uint32_t> int_ty, floored;
    std::vector<size_t> products;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffffu;
        if (!len || len > in.size() - i) return false;
        const uint32_t* w = &in[i];
        if (op == OpEntryPointOp && len >= 3) {
            if (w[1] != ModelFragment) return false;
            fragment = true;
        } else if (op == OpExtInstImportOp && len >= 6 && std::memcmp(w + 2, "GLSL.std.450", 13) == 0) glsl = w[1];
        else if (op == OpDecorateOp && len >= 4) {
            if (w[2] == DecorationDescriptorSet) set_of[w[1]] = w[3];
            else if (w[2] == DecorationBinding) binding_of[w[1]] = w[3];
        } else if (op == OpTypeIntOp && len >= 4 && w[2] == 32) int_ty.insert(w[1]);
        else if (op == OpTypeFloatOp && len >= 3 && w[2] == 32) f32 = w[1];
        else if (op == OpTypeArrayOp && len == 4) array_elem[w[1]] = w[2];
        else if (op == OpTypeStructOp) members[w[1]].assign(w + 2, w + len);
        else if (op == OpTypePointerOp && len == 4) pointee[w[1]] = w[3];
        else if (op == OpConstantOp && len == 4 && int_ty.count(w[1])) { int_const[w[2]] = w[3]; int_ty_of[w[2]] = w[1]; }
        else if (op == OpVariableOp && len >= 4) var_ty[w[2]] = w[1];
        else if (op == OpFunctionOp && !first_function_at) first_function_at = i;
        else if (op == OpAccessChainOp && len >= 5) chain[w[2]] = {w[1], w + 3, len - 3};
        else if (op == OpLoadOp && len >= 4) load_of[w[2]] = w[3];
        else if (op == OpStoreOp && len >= 3) stored[w[1]].push_back(w[2]);
        else if (op == OpFMulOp && len == 5 && f32 && w[1] == f32) products.push_back(i);
        else if (op == OpExtInstOp && len == 6 && glsl && w[3] == glsl && w[4] == GlslFloor) floored.insert(w[5]);
        else if (op == OpKillOp) discards = true;
        i += len;
    }
    if (!fragment || !discards || floored.empty() || !first_function_at) return false;
    auto at_binding = [&](uint32_t var, uint32_t binding) {   // set 0
        const auto s = set_of.find(var), b = binding_of.find(var);
        return s != set_of.end() && b != binding_of.end() && s->second == 0 && b->second == binding;
    };
    auto value_is = [&](uint32_t id, uint32_t v) { const auto c = int_const.find(id); return c != int_const.end() && c->second == v; };
    auto pattern_factor = [&](uint32_t id) -> const Chain* {  // a load of c3[23].x, .y, .z or .w
        const auto l = load_of.find(id);
        const auto c = l == load_of.end() ? chain.end() : chain.find(l->second);
        if (c == chain.end() || c->second.n != 4) return nullptr;
        const uint32_t* w = c->second.w;
        return at_binding(w[0], kCommonBinding) && value_is(w[1], 0) && value_is(w[2], kPatternSize) && int_const.count(w[3]) ? &c->second : nullptr;
    };
    for (const uint32_t id : std::vector<uint32_t>(floored.begin(), floored.end())) {   // through a local variable
        const auto l = load_of.find(id);
        const auto s = l == load_of.end() ? stored.end() : stored.find(l->second);
        if (s != stored.end()) floored.insert(s->second.begin(), s->second.end());
    }
    uint32_t seen = 0;
    struct Hit { int operand; const Chain* c; };
    std::map<size_t, Hit> hits;
    for (const size_t at : products)
        for (int k = 3; k <= 4; ++k) {
            const Chain* c = pattern_factor(in[at + k]);
            if (!c) continue;
            const uint32_t comp = int_const[c->w[3]];
            if (comp > 3) return false;
            seen |= 1u << comp;
            if (comp > 1) continue;
            if (!floored.count(in[at + 2])) return false;
            hits[at] = {k, c};
        }
    if (seen != 15u) return false;
    uint32_t support = 0;                                     // the support buffer, with render_scale as an array of floats
    for (const auto& [var, type] : var_ty)
        if (at_binding(var, 0)) {
            const auto m = members.find(pointee[type]);
            if (m != members.end() && m->second.size() > kRenderScaleMember && array_elem[m->second[kRenderScaleMember]] == f32) support = var;
        }
    if (!support) return false;

    const uint32_t zero = hits.begin()->second.c->w[1];
    uint32_t bound = in[3], five = 0;
    for (const auto& [id, v] : int_const)
        if (v == kRenderScaleMember && !five) five = id;
    const bool add_five = five == 0;
    if (add_five) five = bound++;
    std::vector<uint32_t> out;
    out.reserve(in.size() + 4 + hits.size() * 16);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (add_five && i == first_function_at) out.insert(out.end(), {(4u << 16) | OpConstantOp, int_ty_of[zero], five, uint32_t(kRenderScaleMember)});
        const auto h = hits.find(i);
        const size_t start = out.size();
        if (h != hits.end()) {
            const uint32_t ptr = bound++, scale = bound++, factor = bound++;
            out.insert(out.end(), {(6u << 16) | OpAccessChainOp, h->second.c->type, ptr, support, five, zero});
            out.insert(out.end(), {(4u << 16) | OpLoadOp, f32, scale, ptr});
            out.insert(out.end(), {(5u << 16) | OpFMulOp, f32, factor, in[i + h->second.operand], scale});
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i), in.begin() + static_cast<std::ptrdiff_t>(i + len));
            out[start + 15 + h->second.operand] = factor;
        } else {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i), in.begin() + static_cast<std::ptrdiff_t>(i + len));
        }
        i += len;
    }
    out[3] = bound;
    words = std::move(out);
    return true;
}
// The same for the pattern of Xenoblade Chronicles 2 (fur, hair, leaves): the place on the screen comes from the clip position,
// fma(x, 0.5, 0.5) * factor and fma(y, -0.5, 0.5) * factor, each followed by x - floor(x), in a shader that discards. Both products are
// multiplied by render_scale[0]. From Puddz/Aionios-Native 5fdc0aae3 (GPL-3.0). `in` is untouched and the result false when the shader
// does not look like that.
inline bool clip_dither_per_pixel(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t {
        OpExtInstImportOp = 11, OpExtInstOp = 12, OpEntryPointOp = 15,
        OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeArrayOp = 28, OpTypeStructOp = 30, OpTypePointerOp = 32,
        OpConstantOp = 43, OpConstantNullOp = 46, OpFunctionOp = 54,
        OpVariableOp = 59, OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpDecorateOp = 71,
        OpFNegateOp = 127, OpFAddOp = 129, OpFMulOp = 133,
        OpKillOp = 252, OpTerminateInvocationOp = 4416, OpDemoteToHelperInvocationOp = 5380,
        ModelFragment = 4, StorageUniform = 2, StorageFunction = 7,
        DecBinding = 33, DecDescriptorSet = 34,
        GlslFloor = 8, GlslFma = 50,
    };
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    static const char kGlsl[] = "GLSL.std.450";

    bool is_fragment = false;
    bool has_kill = false;
    uint32_t glsl_ext = 0;
    uint32_t f32_ty = 0;
    uint32_t i32_ty = 0;
    uint32_t ptr_uniform_f32_ty = 0;
    uint32_t const_i32_0 = 0;
    uint32_t const_i32_5 = 0;
    size_t first_function = 0;

    std::map<uint32_t, uint32_t> var_set;
    std::map<uint32_t, uint32_t> var_binding;
    std::map<uint32_t, uint32_t> arr_elem;                  // array_ty -> elem_ty
    std::map<uint32_t, std::vector<uint32_t>> struct_mems;  // struct_ty -> member types
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_ty; // ptr_ty -> (storage_class, pointee)
    std::map<uint32_t, uint32_t> uniform_var_ty;            // var_id -> ptr_ty (StorageUniform)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> consts; // id -> (ty, raw_word)
    std::map<uint32_t, uint32_t> const_null_ty;             // id -> ty
    std::set<uint32_t> func_vars;

    // Tag values for matching fma(ndc, ±0.5, 0.5) * uniform_float -> x + (-floor(x))
    struct Tag {
        enum Kind : uint8_t { None = 0, FmaPos, FmaNeg, MulPos, MulNeg } kind = None;
        size_t mul_at = 0;
        bool operator==(const Tag& o) const { return kind == o.kind && mul_at == o.mul_at; }
    };
    std::map<uint32_t, uint32_t> ac_base_var;               // ptr_id -> base var_id (for Uniform AccessChains)
    std::map<uint32_t, uint32_t> load_uniform_base;         // res_id -> base var_id
    std::map<uint32_t, Tag> id_tag;
    std::map<uint32_t, Tag> var_tag;
    std::map<uint32_t, Tag> floor_tag;
    std::map<uint32_t, uint32_t> neg_of;
    std::set<size_t> pos_sites;
    std::set<size_t> neg_sites;

    uint32_t sb_var = 0;
    // First find support_buffer variable & scan instructions in one pass.
    // Note: OpDecorate always precedes OpType*/OpVariable/OpFunction in valid SPIR-V.
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffffu;
        if (!len || i + len > in.size()) return false;
        if (op == OpEntryPointOp && len >= 3 && in[i + 1] == ModelFragment) {
            is_fragment = true;
        } else if (op == OpExtInstImportOp && len >= 6 && std::memcmp(&in[i + 2], kGlsl, sizeof(kGlsl)) == 0) {
            glsl_ext = in[i + 1];
        } else if (op == OpDecorateOp && len >= 4) {
            if (in[i + 2] == DecDescriptorSet) var_set[in[i + 1]] = in[i + 3];
            else if (in[i + 2] == DecBinding) var_binding[in[i + 1]] = in[i + 3];
        } else if (op == OpTypeFloatOp && len >= 3 && in[i + 2] == 32u) {
            f32_ty = in[i + 1];
        } else if (op == OpTypeIntOp && len >= 4 && in[i + 2] == 32u && in[i + 3] == 1u) {
            if (!i32_ty) i32_ty = in[i + 1];
        } else if (op == OpTypeArrayOp && len >= 4) {
            arr_elem[in[i + 1]] = in[i + 2];
        } else if (op == OpTypeStructOp && len >= 2) {
            struct_mems[in[i + 1]].assign(in.begin() + static_cast<std::ptrdiff_t>(i + 2),
                                          in.begin() + static_cast<std::ptrdiff_t>(i + len));
        } else if (op == OpTypePointerOp && len >= 4) {
            ptr_ty[in[i + 1]] = {in[i + 2], in[i + 3]};
            if (in[i + 2] == StorageUniform && f32_ty && in[i + 3] == f32_ty && !ptr_uniform_f32_ty)
                ptr_uniform_f32_ty = in[i + 1];
        } else if (op == OpConstantOp && len == 4) {
            consts[in[i + 2]] = {in[i + 1], in[i + 3]};
            if (i32_ty && in[i + 1] == i32_ty) {
                if (in[i + 3] == 0u && !const_i32_0) const_i32_0 = in[i + 2];
                else if (in[i + 3] == 5u && !const_i32_5) const_i32_5 = in[i + 2];
            }
        } else if (op == OpConstantNullOp && len == 3) {
            const_null_ty[in[i + 2]] = in[i + 1];
            if (i32_ty && in[i + 1] == i32_ty && !const_i32_0) const_i32_0 = in[i + 2];
        } else if (op == OpFunctionOp && !first_function) {
            first_function = i;
        } else if (op == OpVariableOp && len >= 4) {
            if (in[i + 3] == StorageUniform) {
                uniform_var_ty[in[i + 2]] = in[i + 1];
                auto bs = var_binding.find(in[i + 2]);
                auto ds = var_set.find(in[i + 2]);
                const uint32_t set_val = (ds == var_set.end()) ? 0u : ds->second;
                if (bs != var_binding.end() && bs->second == 0u && set_val == 0u) sb_var = in[i + 2];
            } else if (in[i + 3] == StorageFunction) {
                func_vars.insert(in[i + 2]);
            }
        } else if (op == OpAccessChainOp && len >= 5) {
            if (uniform_var_ty.count(in[i + 3])) ac_base_var[in[i + 2]] = in[i + 3];
        } else if (op == OpStoreOp && len >= 3) {
            const uint32_t ptr = in[i + 1], val = in[i + 2];
            if (func_vars.count(ptr)) {
                auto it = id_tag.find(val);
                if (it != id_tag.end()) var_tag[ptr] = it->second;
                else var_tag.erase(ptr);
            }
        } else if (op == OpLoadOp && len >= 4) {
            const uint32_t res = in[i + 2], ptr = in[i + 3];
            auto ac = ac_base_var.find(ptr);
            if (ac != ac_base_var.end()) load_uniform_base[res] = ac->second;
            auto vt = var_tag.find(ptr);
            if (vt != var_tag.end()) id_tag[res] = vt->second;
        } else if (op == OpExtInstOp && len >= 6 && glsl_ext && in[i + 3] == glsl_ext) {
            const uint32_t inst = in[i + 4];
            if (inst == GlslFma && len == 8 && f32_ty && in[i + 1] == f32_ty) {
                auto cb = consts.find(in[i + 6]);
                auto cc = consts.find(in[i + 7]);
                if (cb != consts.end() && cc != consts.end() && cb->second.first == f32_ty && cc->second.first == f32_ty) {
                    if (cb->second.second == 0x3f000000u && cc->second.second == 0x3f000000u)
                        id_tag[in[i + 2]] = {Tag::FmaPos, 0};
                    else if (cb->second.second == 0xbf000000u && cc->second.second == 0x3f000000u)
                        id_tag[in[i + 2]] = {Tag::FmaNeg, 0};
                }
            } else if (inst == GlslFloor && len == 6) {
                auto it = id_tag.find(in[i + 5]);
                if (it != id_tag.end() && (it->second.kind == Tag::MulPos || it->second.kind == Tag::MulNeg))
                    floor_tag[in[i + 2]] = it->second;
            }
        } else if (op == OpFMulOp && len == 5 && f32_ty && in[i + 1] == f32_ty) {
            const uint32_t res = in[i + 2], a = in[i + 3], b = in[i + 4];
            auto is_other_ubo = [&](uint32_t id) {
                auto it = load_uniform_base.find(id);
                return it != load_uniform_base.end() && it->second != sb_var;
            };
            auto ta = id_tag.find(a), tb = id_tag.find(b);
            if (ta != id_tag.end() && ta->second.kind == Tag::FmaPos && is_other_ubo(b))
                id_tag[res] = {Tag::MulPos, i};
            else if (tb != id_tag.end() && tb->second.kind == Tag::FmaPos && is_other_ubo(a))
                id_tag[res] = {Tag::MulPos, i};
            else if (ta != id_tag.end() && ta->second.kind == Tag::FmaNeg && is_other_ubo(b))
                id_tag[res] = {Tag::MulNeg, i};
            else if (tb != id_tag.end() && tb->second.kind == Tag::FmaNeg && is_other_ubo(a))
                id_tag[res] = {Tag::MulNeg, i};
        } else if (op == OpFNegateOp && len == 4) {
            neg_of[in[i + 2]] = in[i + 3];
        } else if (op == OpFAddOp && len == 5) {
            const uint32_t a = in[i + 3], b = in[i + 4];
            auto check_pair = [&](uint32_t x, uint32_t y) {
                auto nit = neg_of.find(y);
                if (nit == neg_of.end()) return;
                auto fit = floor_tag.find(nit->second);
                auto xit = id_tag.find(x);
                if (fit != floor_tag.end() && xit != id_tag.end() && fit->second == xit->second) {
                    if (xit->second.kind == Tag::MulPos) pos_sites.insert(xit->second.mul_at);
                    else if (xit->second.kind == Tag::MulNeg) neg_sites.insert(xit->second.mul_at);
                }
            };
            check_pair(a, b);
            check_pair(b, a);
        } else if (op == OpKillOp || op == OpTerminateInvocationOp || op == OpDemoteToHelperInvocationOp) {
            has_kill = true;
        }
        i += len;
    }

    if (!is_fragment || !has_kill || !sb_var || !f32_ty || !first_function || pos_sites.empty() || neg_sites.empty())
        return false;

    // Verify support_buffer (set 0, binding 0) has member 5 = float[N] (render_scale[]).
    auto sb_vt = uniform_var_ty.find(sb_var);
    if (sb_vt == uniform_var_ty.end()) return false;
    auto sb_pt = ptr_ty.find(sb_vt->second);
    if (sb_pt == ptr_ty.end() || sb_pt->second.first != StorageUniform) return false;
    auto sb_st = struct_mems.find(sb_pt->second.second);
    if (sb_st == struct_mems.end() || sb_st->second.size() <= 5) return false;
    auto rs_arr = arr_elem.find(sb_st->second[5]);
    if (rs_arr == arr_elem.end() || rs_arr->second != f32_ty) return false;

    std::set<size_t> all_sites = pos_sites;
    all_sites.insert(neg_sites.begin(), neg_sites.end());

    uint32_t bound = in[3];
    std::vector<uint32_t> extra_decls;
    if (!i32_ty) {
        i32_ty = bound++;
        extra_decls.insert(extra_decls.end(), {(4u << 16) | OpTypeIntOp, i32_ty, 32u, 1u});
    }
    if (!ptr_uniform_f32_ty) {
        ptr_uniform_f32_ty = bound++;
        extra_decls.insert(extra_decls.end(), {(4u << 16) | OpTypePointerOp, ptr_uniform_f32_ty, StorageUniform, f32_ty});
    }
    if (!const_i32_0) {
        const_i32_0 = bound++;
        extra_decls.insert(extra_decls.end(), {(4u << 16) | OpConstantOp, i32_ty, const_i32_0, 0u});
    }
    if (!const_i32_5) {
        const_i32_5 = bound++;
        extra_decls.insert(extra_decls.end(), {(4u << 16) | OpConstantOp, i32_ty, const_i32_5, 5u});
    }

    out.clear();
    out.reserve(in.size() + extra_decls.size() + all_sites.size() * 16);
    out.insert(out.end(), in.begin(), in.begin() + 5);

    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) { out.clear(); return false; }
        if (i == first_function && !extra_decls.empty())
            out.insert(out.end(), extra_decls.begin(), extra_decls.end());
        if (all_sites.count(i)) {
            const uint32_t orig_res = in[i + 2];
            const uint32_t op_a = in[i + 3];
            const uint32_t op_b = in[i + 4];
            const uint32_t id_ptr = bound++;
            const uint32_t id_rs = bound++;
            const uint32_t id_raw = bound++;
            out.insert(out.end(), {(6u << 16) | OpAccessChainOp, ptr_uniform_f32_ty, id_ptr, sb_var, const_i32_5, const_i32_0});
            out.insert(out.end(), {(4u << 16) | OpLoadOp, f32_ty, id_rs, id_ptr});
            out.insert(out.end(), {(5u << 16) | OpFMulOp, f32_ty, id_raw, op_a, op_b});
            out.insert(out.end(), {(5u << 16) | OpFMulOp, f32_ty, orig_res, id_raw, id_rs});
        } else {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i),
                       in.begin() + static_cast<std::ptrdiff_t>(i + len));
        }
        i += len;
    }
    out[3] = bound;
    return true;
}

}  // namespace nxrt::nvn
