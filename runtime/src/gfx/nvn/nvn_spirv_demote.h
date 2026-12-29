// SPDX-License-Identifier: GPL-3.0-or-later
// What a fragment shader does with pixels it cuts out. Pure functions over SPIR-V words.
#pragma once
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

namespace nxrt::nvn {

struct FragmentFacts {
    bool fragment = false;
    bool kills = false;       // it can cut pixels out
    bool stores = false;      // it writes a buffer or an image
    bool colour = false;      // it has an output at a location
};
inline FragmentFacts fragment_facts(const std::vector<uint32_t>& w) {
    FragmentFacts f;
    std::map<uint32_t, uint32_t> storage;                    // variable or pointer into it -> storage class
    std::map<uint32_t, bool> located;
    for (size_t i = 5; i < w.size();) {
        const uint32_t len = w[i] >> 16, op = w[i] & 0xffffu;
        if (!len || len > w.size() - i) return {};
        if (op == 15 && w[i + 1] == 4) f.fragment = true;                                      // OpEntryPoint Fragment
        else if (op == 71 && len >= 4 && w[i + 2] == 30) located[w[i + 1]] = true;             // Location
        else if (op == 59 && len >= 4) {                                                       // OpVariable
            storage[w[i + 2]] = w[i + 3];
            if (w[i + 3] == 3 && located.count(w[i + 2])) f.colour = true;                     // Output
        } else if ((op == 65 || op == 66) && len >= 4) {                                       // OpAccessChain, OpInBoundsAccessChain
            const auto s = storage.find(w[i + 3]);
            if (s != storage.end()) storage[w[i + 2]] = s->second;
        } else if (op == 62 && len >= 3) {                                                     // OpStore
            const auto s = storage.find(w[i + 1]);
            if (s != storage.end() && s->second == 12) f.stores = true;                        // StorageBuffer
        } else if (op == 99 || (op >= 228 && op <= 242)) f.stores = true;                      // OpImageWrite, OpAtomicStore .. OpAtomicXor
        else if (op == 252 || op == 4416 || op == 5380) f.kills = true;                        // OpKill, OpTerminateInvocation, OpDemoteToHelperInvocation
        i += len;
    }
    return f;
}

// [nvn] demote_discards: OpKill ends a pixel at once, and the slopes that its neighbours in the same 2x2 block work out after it (the detail level
// of a texture above all) are then undefined: specks along the edges of leaves, hair and fences. The console lets a pixel that is cut out
// run on for its neighbours. So every OpKill becomes OpDemoteToHelperInvocation and a branch to the end of the `if` it stands in. Only shaders
// that take slopes after a kill are changed; false: `words` are untouched. Runs after every other patch, as those look for OpKill.
// (After smrpg-recompiled 56a16106da, MIT, and Affogato 7ec2ec37cc, GPL-3.0.)
inline bool demote_discards(std::vector<uint32_t>& words) {
    enum : uint32_t { kKill = 252, kTerminate = 4416, kDemote = 5380, kDemoteCapability = 5379 };
    const std::vector<uint32_t>& in = words;
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    const auto slopes = [](uint32_t op) {                    // samples at a detail level of its own, OpImageQueryLod, dFdx .. fwidthCoarse, reads of the neighbours
        return op == 87 || op == 89 || op == 91 || op == 93 || op == 105 || (op >= 207 && op <= 215) || op == 305 || op == 307 || op == 309 ||
               op == 311 || op == 313 || op == 315 || op == 345 || op == 365 || op == 366;
    };
    struct Block { uint32_t merge = 0, loop_merge = 0, pred = 0, last = 0; bool phi = false; };
    std::map<uint32_t, Block> blocks;
    std::map<uint32_t, uint32_t> header_of;                  // merge block -> the block its construct starts with
    struct Kill { size_t at; uint32_t block, function; };
    std::vector<Kill> kills;
    std::map<uint32_t, bool> returns_nothing;                // function -> its type is void
    uint32_t label = 0, function = 0, void_type = 0;
    size_t after_caps = 5, after_exts = 0;
    bool fragment = false, after = false, loops = false, slope = false, has_cap = false, has_ext = false;
    const auto edge = [&](uint32_t to) { if (Block& b = blocks[to]; !b.pred) b.pred = label; };
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffffu;
        if (!len || len > in.size() - i) return false;
        const uint32_t* w = &in[i];
        if (op == 17) { after_caps = i + len; has_cap |= w[1] == kDemoteCapability; }
        else if (op == 10) { after_exts = i + len; has_ext |= len > 1 && std::strncmp(reinterpret_cast<const char*>(w + 1), "SPV_EXT_demote_to_helper_invocation", (len - 1) * 4) == 0; }
        else if (op == 15 && w[1] == 4) fragment = true;
        else if (op == 19) void_type = w[1];
        else if (op == 54) { function = w[2]; returns_nothing[function] = w[1] == void_type; }
        else if (op == 248) label = w[1], blocks[label];
        else if (op == 245) blocks[label].phi = true;
        else if (op == 247) { blocks[label].merge = w[1]; header_of[w[1]] = label; }
        else if (op == 246) { blocks[label].loop_merge = w[1]; header_of[w[1]] = label; loops = true; }
        else if (op == 249) edge(w[1]);
        else if (op == 250) { edge(w[2]); edge(w[3]); }
        else if (op == 251) { edge(w[2]); for (uint32_t k = 4; k < len; k += 2) edge(w[k]); }
        else if (op == kKill || op == kTerminate) kills.push_back({i, label, function});
        else if (slopes(op)) { slope = true; after |= !kills.empty(); }
        if (op >= 249 && op <= 255) blocks[label].last = op;
        i += len;
    }
    if (!fragment || kills.empty() || !(after || (loops && slope))) return false;

    // The end of the innermost `if` or `switch` around a block; 0: none, or a loop is nearer.
    const auto way_out = [&](uint32_t b) -> uint32_t {
        for (size_t steps = 0; b && steps <= blocks.size(); ++steps) {
            if (const auto h = header_of.find(b); h != header_of.end()) { b = h->second; continue; }      // behind a construct: where that one stands
            const uint32_t p = blocks[b].pred;
            if (!p || blocks[p].loop_merge) return 0;
            if (blocks[p].merge) return blocks[p].merge;
            b = p;
        }
        return 0;
    };
    std::map<size_t, uint32_t> to;                           // the kill at a word -> where it goes on (0: it returns)
    for (const Kill& k : kills) {
        uint32_t m = way_out(k.block);
        if (m && blocks[m].phi) return false;
        if (m && blocks[m].last == 255) m = 0;               // OpUnreachable: every way through the `if` ended in it
        if (!m && !returns_nothing[k.function]) return false;
        to[k.at] = m;
    }
    std::vector<uint32_t> out;
    out.reserve(in.size() + kills.size() * 2 + 16);
    static const char kExt[] = "SPV_EXT_demote_to_helper_invocation";
    const auto add_ext = [&] {
        std::vector<uint32_t> e((sizeof kExt + 3) / 4 + 1, 0);
        e[0] = static_cast<uint32_t>(e.size()) << 16 | 10u;
        std::memcpy(&e[1], kExt, sizeof kExt);
        out.insert(out.end(), e.begin(), e.end());
    };
    const bool want_ext = !has_ext && in[1] < 0x00010600u;
    out.insert(out.end(), in.begin(), in.begin() + 5);
    if (after_exts < after_caps) after_exts = after_caps;
    for (size_t i = 5; i <= in.size();) {
        if (i == after_caps && !has_cap) out.insert(out.end(), {2u << 16 | 17u, kDemoteCapability});
        if (i == after_exts && want_ext) add_ext();
        if (i == in.size()) break;
        const uint32_t len = in[i] >> 16;
        if (const auto k = to.find(i); k != to.end()) {
            out.push_back(1u << 16 | kDemote);
            if (k->second) out.insert(out.end(), {2u << 16 | 249u, k->second});
            else out.push_back(1u << 16 | 253u);
        } else {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i), in.begin() + static_cast<std::ptrdiff_t>(i + len));
        }
        i += len;
    }
    words = std::move(out);
    return true;
}

}  // namespace nxrt::nvn
