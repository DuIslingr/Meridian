// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <vector>

namespace nxrt::nvn {
// A shadow lookup in a fixed-point depth texture first brings its reference depth into 0..1; in a float texture it does not. Where the driver keeps the
// console's 24-bit depth as 32-bit floats (AMD has no 24-bit depth) a point behind the far plane of the shadow map is then darker than the cleared 1.0:
// shadow where the console shows none. So the reference is limited in the shader, but only when the texture bound there is such a one, as real float
// depth is not limited on the console either: bit i of SupportBuffer::tfe_offset (support_for_draw), i = the texture's number in the shader; the
// first 64 bits are the fragment or compute shader's, the others the vertex shader's. (The fault: RPCS3 463b1b220, DXVK a9bdea72.)
// True if the words were changed; the support buffer is then used by the shader.
inline bool limit_depth_refs(std::vector<uint32_t>& words) {
    enum : uint32_t { kMember = 6 };                  // SupportBuffer::tfe_offset as the translators declare it, an ivec4
    const std::vector<uint32_t>& w = words;
    if (w.size() < 5 || w[0] != 0x07230203u) return false;
    uint32_t model = ~0u, t_float = 0, t_int = 0, t_bool = 0, support = 0;
    size_t first_function = 0;
    std::map<uint32_t, uint32_t> set_of, binding_of, var_of, var_type, pointee, vec4_of;      // var_of: loaded value -> variable
    std::map<uint32_t, std::vector<uint32_t>> members;
    struct Use { size_t at; uint32_t image, ref; };
    std::vector<Use> uses;
    for (size_t p = 5; p < w.size();) {
        const uint32_t n = w[p] >> 16, op = w[p] & 0xffff;
        if (!n || n > w.size() - p) return false;
        const uint32_t* x = &w[p];
        if (op == 15 && n >= 3) model = x[1];                                                 // OpEntryPoint
        else if (op == 20) t_bool = x[1];
        else if (op == 21 && x[2] == 32 && x[3] == 1) t_int = x[1];
        else if (op == 22 && x[2] == 32) t_float = x[1];
        else if (op == 23 && n == 4 && x[3] == 4) vec4_of[x[1]] = x[2];
        else if (op == 30) members[x[1]].assign(x + 2, x + n);
        else if (op == 32 && n == 4) pointee[x[1]] = x[3];
        else if (op == 59 && n >= 4) var_type[x[2]] = x[1];
        else if (op == 61 && n >= 4) var_of[x[2]] = x[3];
        else if (op == 71 && n >= 4 && x[2] == 34) set_of[x[1]] = x[3];
        else if (op == 71 && n >= 4 && x[2] == 33) binding_of[x[1]] = x[3];
        else if ((op == 89 || op == 90 || op == 97) && n >= 6) uses.push_back({p, x[3], x[5]});     // OpImageSampleDref{Implicit,Explicit}Lod, OpImageDrefGather
        if (!first_function && op == 54) first_function = p;
        p += n;
    }
    if (uses.empty() || !t_float || !t_int || !first_function || (model != 0 && model != 4 && model != 5)) return false;
    for (const auto& [var, type] : var_type) {
        if (!set_of.count(var) || !binding_of.count(var) || set_of[var] || binding_of[var]) continue;
        const std::vector<uint32_t>& m = members[pointee[type]];
        if (m.size() > kMember && vec4_of.count(m[kMember]) && vec4_of[m[kMember]] == t_int) support = var;
    }
    if (!support) return false;
    uint32_t bound = w[3], ptr = 0;
    std::vector<uint32_t> decls;
    std::map<uint32_t, uint32_t> ints;
    const auto k = [&](uint32_t v) {
        uint32_t& id = ints[v];
        if (!id) decls.insert(decls.end(), {4u << 16 | 43u, t_int, id = bound++, v});
        return id;
    };
    uint32_t zero = 0, one = 0;
    std::vector<uint32_t> out(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(first_function)), body;
    size_t copied = first_function;
    for (const Use& u : uses) {
        const auto v = var_of.find(u.image);
        if (v == var_of.end() || !binding_of.count(v->second)) continue;                      // out of an array: a pool's, which holds no depth
        const uint32_t slot = binding_of[v->second] % 64u;
        if (!ptr) {
            decls.insert(decls.end(), {4u << 16 | 32u, ptr = bound++, 2u, t_int});            // pointer to an int in a uniform block
            if (!t_bool) decls.insert(decls.end(), {2u << 16 | 20u, t_bool = bound++});
            decls.insert(decls.end(), {4u << 16 | 43u, t_float, zero = bound++, 0u, 4u << 16 | 43u, t_float, one = bound++, 0x3f800000u});
        }
        body.insert(body.end(), w.begin() + static_cast<std::ptrdiff_t>(copied), w.begin() + static_cast<std::ptrdiff_t>(u.at));
        const auto op = [&](uint32_t type, uint32_t code, std::initializer_list<uint32_t> args) {
            const uint32_t id = bound++;
            body.insert(body.end(), {static_cast<uint32_t>(args.size() + 3) << 16 | code, type, id});
            body.insert(body.end(), args);
            return id;
        };
        enum : uint32_t { AccessChain = 65, Load = 61, Select = 169, IntNotEqual = 171, Less = 184, Greater = 186, And = 199 };
        const uint32_t bits = op(t_int, Load, {op(ptr, AccessChain, {support, k(kMember), k((model == 0 ? 2u : 0u) + slot / 32u)})});
        const uint32_t on = op(t_bool, IntNotEqual, {op(t_int, And, {bits, k(1u << slot % 32u)}), k(0)});
        const uint32_t low = op(t_float, Select, {op(t_bool, Less, {u.ref, zero}), zero, u.ref});
        const uint32_t in = op(t_float, Select, {op(t_bool, Greater, {low, one}), one, low});
        const uint32_t ref = op(t_float, Select, {on, in, u.ref});
        const uint32_t n = w[u.at] >> 16;
        body.insert(body.end(), w.begin() + static_cast<std::ptrdiff_t>(u.at), w.begin() + static_cast<std::ptrdiff_t>(u.at + n));
        body[body.size() - n + 5] = ref;
        copied = u.at + n;
    }
    if (body.empty()) return false;
    body.insert(body.end(), w.begin() + static_cast<std::ptrdiff_t>(copied), w.end());
    out.insert(out.end(), decls.begin(), decls.end());
    out.insert(out.end(), body.begin(), body.end());
    out[3] = bound;
    words = std::move(out);
    return true;
}
}  // namespace nxrt::nvn
