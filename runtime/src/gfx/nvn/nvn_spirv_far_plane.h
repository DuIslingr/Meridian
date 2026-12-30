// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace nxrt::nvn {
// Does this vertex shader always give gl_Position.z and .w the same value? Then all it draws lies exactly on the far plane (skies do that), and the
// card's division can still come out a step beside it: on a Radeon 7900 for 7 of 8 pixels, and an "equal" or "less or equal" test drops them.
// The replay gives such a draw a viewport whose depth range is one value. (That the cards do this: Lichii 40aa593b07; it adds a depth bias.)
// The translator first stores a default to every output, so constants before the real store do not count. The real ones must be in the block the
// shader returns from, and it must return from one place only.
inline bool always_on_far_plane(const std::vector<uint32_t>& w) {
    if (w.size() < 5 || w[0] != 0x07230203u) return false;
    uint32_t entry = 0, function = 0, block = 0, returns = 0, return_block = 0;
    uint32_t position = 0, member = ~0u;                                          // the variable, or the block type and its member
    std::set<uint32_t> constants, position_vars;
    std::map<uint32_t, uint32_t> literal, pointee, chain, store_count;           // chain: pointer -> component of the position (4: all of it)
    struct Load { uint32_t from, stores; };
    std::map<uint32_t, Load> loads;
    struct Store { uint32_t value, block; bool real; } z = {}, wc = {};
    for (size_t p = 5; p < w.size();) {
        const uint32_t n = w[p] >> 16, op = w[p] & 0xffff;
        if (!n || p + n > w.size()) return false;
        const uint32_t* x = &w[p];
        switch (op) {
            case 15: if (entry || x[1] != 0) return false; entry = x[2]; break;                     // OpEntryPoint, Vertex
            case 71: if (n >= 4 && x[2] == 11 && x[3] == 0) position = x[1]; break;                 // OpDecorate BuiltIn Position
            case 72: if (n >= 5 && x[3] == 11 && x[4] == 0) { position = x[1]; member = x[2]; } break;
            case 32: pointee[x[1]] = x[3]; break;                                                   // OpTypePointer
            case 43: literal[x[2]] = x[3]; constants.insert(x[2]); break;                           // OpConstant
            case 46: constants.insert(x[2]); break;                                                 // OpConstantNull
            case 59: if (x[3] == 3 && (member == ~0u ? x[2] == position : pointee[x[1]] == position)) position_vars.insert(x[2]); break;
            case 54: function = x[2]; break;
            case 248: block = x[1]; break;
            case 253: if (function == entry) { ++returns; return_block = block; } break;            // OpReturn
            case 57: store_count.clear(); loads.clear(); break;                                     // OpFunctionCall: anything may change
            case 65: case 66: {                                                                     // OpAccessChain
                if (!position_vars.count(x[3])) break;
                uint32_t at = 4;
                if (member != ~0u) {
                    if (at >= n || !literal.count(x[at])) return false;
                    if (literal[x[at++]] != member) break;
                }
                if (at < n && !literal.count(x[at])) return false;
                chain[x[2]] = at < n ? literal[x[at]] : 4;
                break;
            }
            case 61: loads[x[2]] = {x[3], store_count[x[3]]}; break;
            case 62: {
                ++store_count[x[1]];
                if (position_vars.count(x[1])) return false;
                const auto c = chain.find(x[1]);
                if (c == chain.end() || c->second < 2) break;
                if (c->second > 3 || function != entry) return false;
                Store& s = c->second == 2 ? z : wc;
                if (s.real) return false;
                // the default, or a value; a load counts as what it was loaded from
                if (!constants.count(x[2])) s = {x[2], block, true};
                break;
            }
            default: break;
        }
        p += n;
    }
    if (!z.real || !wc.real || returns != 1 || z.block != return_block || wc.block != return_block) return false;
    if (z.value == wc.value) return true;
    const auto a = loads.find(z.value), b = loads.find(wc.value);
    return a != loads.end() && b != loads.end() && a->second.from == b->second.from && a->second.stores == b->second.stores;
}
}  // namespace nxrt::nvn
