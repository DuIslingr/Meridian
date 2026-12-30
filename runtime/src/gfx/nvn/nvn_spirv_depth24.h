// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <bit>
#include <cstdint>
#include <map>
#include <vector>

namespace nxrt::nvn {
// A pixel shader's own depth, rounded to the 2^24 - 1 steps of the console's 24-bit formats: for a target of such a format that the driver keeps as 32-bit
// floats (AMD has no 24-bit depth). Two passes that work out the same depth a little differently store the same step there, and an "equal" test between
// them passes. A depth that is gl_FragCoord.z unchanged is left alone, as what the card works out itself is not rounded. (The need, and how the right
// step is found with exact float operations: Lichii 047de9468d.) True if the words were changed.
inline bool round_frag_depth_24(std::vector<uint32_t>& words) {
    const std::vector<uint32_t>& w = words;
    if (w.size() < 5 || w[0] != 0x07230203u) return false;
    uint32_t t_float = 0, t_bool = 0, t_uint = 0, t_ptr_in = 0, depth = 0, coord = 0, coord_type = 0, glsl = 0;
    size_t first_function = 0, first_type = 0, after_ext = 0;
    std::vector<size_t> stores;
    for (size_t p = 5; p < w.size();) {
        const uint32_t n = w[p] >> 16, op = w[p] & 0xffff;
        if (!n || p + n > w.size()) return false;
        const uint32_t* x = &w[p];
        if (op == 17 || op == 10 || op == 11) after_ext = p + n;                              // OpCapability, OpExtension, OpExtInstImport
        if (op == 11 && n >= 6 && x[2] == 0x4c534c47u && x[3] == 0x6474732eu) glsl = x[1];    // "GLSL.std.450"
        else if (op == 71 && n >= 4 && x[2] == 11 && x[3] == 22) depth = x[1];                // BuiltIn FragDepth
        else if (op == 71 && n >= 4 && x[2] == 11 && x[3] == 15) coord = x[1];                // BuiltIn FragCoord
        else if (op == 20) t_bool = x[1];
        else if (op == 21 && x[2] == 32 && x[3] == 0) t_uint = x[1];
        else if (op == 22 && x[2] == 32) t_float = x[1];
        else if (op == 32 && x[2] == 1 && t_float && x[3] == t_float) t_ptr_in = x[1];
        else if (op == 59 && coord && x[2] == coord) coord_type = x[1];
        else if (op == 62 && depth && x[1] == depth) stores.push_back(p);
        if (!first_type && op >= 19 && op <= 39) first_type = p;
        if (!first_function && op == 54) first_function = p;
        p += n;
    }
    if (stores.empty() || !t_float || !first_function || !first_type) return false;
    uint32_t bound = w[3];
    std::vector<uint32_t> import, marks, decls;
    if (!glsl) import = {6u << 16 | 11u, glsl = bound++, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0u};
    if (!t_bool) decls.insert(decls.end(), {2u << 16 | 20u, t_bool = bound++});
    std::map<uint32_t, uint32_t> consts;
    const auto k = [&](float v) {
        uint32_t& id = consts[std::bit_cast<uint32_t>(v)];
        if (!id) decls.insert(decls.end(), {4u << 16 | 43u, t_float, id = bound++, std::bit_cast<uint32_t>(v)});
        return id;
    };
    uint32_t two = 0;
    if (coord_type) {
        if (!t_uint) decls.insert(decls.end(), {4u << 16 | 21u, t_uint = bound++, 32u, 0u});
        if (!t_ptr_in) decls.insert(decls.end(), {4u << 16 | 32u, t_ptr_in = bound++, 1u, t_float});
        decls.insert(decls.end(), {4u << 16 | 43u, t_uint, two = bound++, 2u});
    }
    std::vector<std::vector<uint32_t>> code(stores.size());
    std::vector<uint32_t> value(stores.size());
    for (size_t i = 0; i < stores.size(); ++i) {
        std::vector<uint32_t>& c = code[i];
        const uint32_t d = w[stores[i] + 2];
        const auto op = [&](uint32_t type, uint32_t code_, std::initializer_list<uint32_t> args, bool exact = false) {
            const uint32_t id = bound++;
            c.insert(c.end(), {static_cast<uint32_t>(args.size() + 3) << 16 | code_, type, id});
            c.insert(c.end(), args);
            if (exact) marks.insert(marks.end(), {3u << 16 | 71u, id, 42u});                  // NoContraction
            return id;
        };
        enum : uint32_t { ExtInst = 12, AccessChain = 65, Load = 61, Negate = 127, Add = 129, Sub = 131, Mul = 133, Select = 169, Equal = 180, Less = 184, Greater = 186 };
        const uint32_t in = op(t_float, ExtInst, {glsl, 79u, op(t_float, ExtInst, {glsl, 80u, d, k(0.0f)}), k(1.0f)});      // NMin(NMax(d, 0), 1)
        // d * (2^24 - 1) can round to the wrong side of a half. d * 2^24 - guess and that plus or minus a half are exact, and comparing them with d
        // says whether the next step up or down is nearer.
        const uint32_t guess = op(t_float, ExtInst, {glsl, 2u, op(t_float, Mul, {in, k(16777215.0f)}, true)});               // RoundEven
        const uint32_t rest = op(t_float, Sub, {op(t_float, Mul, {in, k(16777216.0f)}, true), guess}, true);
        const uint32_t up = op(t_bool, Greater, {op(t_float, Sub, {rest, k(0.5f)}, true), in});
        const uint32_t down = op(t_bool, Less, {op(t_float, Add, {rest, k(0.5f)}, true), in});
        const uint32_t step = op(t_float, Add, {guess, op(t_float, Select, {up, k(1.0f), op(t_float, Select, {down, k(-1.0f), k(0.0f)})})}, true);
        // step / (2^24 - 1) without a division, which drivers may round: 1 / (2^24 - 1) = 2^-24 + 2^-48 + ..., and both products are exact.
        const uint32_t q = op(t_float, Mul, {step, k(0x1p-24f)}, true);
        uint32_t r = op(t_float, Add, {q, op(t_float, Mul, {q, k(0x1p-24f)}, true)}, true);
        if (coord_type) {
            const uint32_t z = op(t_float, Load, {op(t_ptr_in, AccessChain, {coord, two})});
            r = op(t_float, Select, {op(t_bool, Equal, {d, z}), d, r});
        }
        value[i] = r;
    }
    std::vector<uint32_t> out(w.begin(), w.begin() + 5);
    out.reserve(w.size() + 128 * stores.size() + decls.size());
    size_t from = 5;
    const auto put = [&](size_t to, const std::vector<uint32_t>& more) {
        out.insert(out.end(), w.begin() + static_cast<std::ptrdiff_t>(from), w.begin() + static_cast<std::ptrdiff_t>(to));
        out.insert(out.end(), more.begin(), more.end());
        from = to;
    };
    put(after_ext, import);
    put(first_type, marks);
    put(first_function, decls);
    for (size_t i = 0; i < stores.size(); ++i) {
        put(stores[i], code[i]);
        put(stores[i] + (w[stores[i]] >> 16), {});
        out[out.size() - (w[stores[i]] >> 16) + 2] = value[i];
    }
    put(w.size(), {});
    out[3] = bound;
    words = std::move(out);
    return true;
}
}  // namespace nxrt::nvn
