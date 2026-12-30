// SPDX-License-Identifier: GPL-3.0-or-later
// SPIR-V rewrites (declarations in nvn_spirv_patch.h).
#include "nvn_spirv_patch.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace nxrt::nvn::be::gpu {
namespace {

enum : uint32_t {
    OpEntryPoint = 15, OpTypeVoid = 19, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32, OpTypeForwardPointer = 39,
    OpFunction = 54, OpVariable = 59, OpDecorate = 71,
    DecorationLocation = 30, StorageOutput = 3,
};

struct Inst {
    size_t at;
    uint32_t op, len;
};

bool is_type_or_constant(uint32_t op) { return (op >= OpTypeVoid && op <= OpTypeForwardPointer) || (op >= 41 && op <= 52); }

}  // namespace

bool spirv_add_outputs(const std::vector<uint32_t>& in, const std::vector<SpvOutputSlot>& slots, std::vector<uint32_t>& out) {
    if (slots.empty() || in.size() < 5) return false;
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }

    uint32_t bound = in[3];
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> ints;    // (width, signed) -> id
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> vecs;    // (component type, count) -> id
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> ptrs;    // (storage class, pointee) -> id
    std::map<uint32_t, uint32_t> output_location;              // variable id -> Location
    std::map<uint32_t, uint32_t> output_vars;                  // output variable id -> pointee type id
    uint32_t f32 = 0;
    size_t first_type = 0, first_function = 0, entry_at = 0;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!first_type && is_type_or_constant(n.op)) first_type = n.at;
        if (!first_function && n.op == OpFunction) first_function = n.at;
        if (n.op == OpEntryPoint && !entry_at) entry_at = n.at;
        if (n.op == OpTypeInt && n.len == 4) ints[{w[2], w[3]}] = w[1];
        else if (n.op == OpTypeFloat && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeVector && n.len == 4) vecs[{w[2], w[3]}] = w[1];
        else if (n.op == OpTypePointer && n.len == 4) ptrs[{w[2], w[3]}] = w[1];
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationLocation) output_location[w[1]] = w[3];
    }
    if (!first_type || !first_function || !entry_at || !f32) return false;
    for (const Inst& n : insts)
        if (n.op == OpVariable && n.len >= 4 && in[n.at + 3] == StorageOutput) output_vars[in[n.at + 2]] = in[n.at + 1];
    for (const SpvOutputSlot& s : slots)
        for (const auto& kv : output_location)
            if (output_vars.count(kv.first) && kv.second == s.location) return false;   // already declared (as a single variable)

    std::vector<uint32_t> decos, decls, new_vars;
    auto scalar_id = [&](SpvScalar t) -> uint32_t {
        if (t == SpvScalar::Float) return f32;
        const std::pair<uint32_t, uint32_t> k = {32, t == SpvScalar::Sint ? 1u : 0u};
        auto it = ints.find(k);
        if (it != ints.end()) return it->second;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypeInt, id, 32u, k.second});
        ints[k] = id;
        return id;
    };
    auto vec4_id = [&](uint32_t scalar) -> uint32_t {
        const std::pair<uint32_t, uint32_t> k = {scalar, 4};
        auto it = vecs.find(k);
        if (it != vecs.end()) return it->second;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypeVector, id, scalar, 4u});
        vecs[k] = id;
        return id;
    };
    auto out_ptr_id = [&](uint32_t pointee) -> uint32_t {
        const std::pair<uint32_t, uint32_t> k = {StorageOutput, pointee};
        auto it = ptrs.find(k);
        if (it != ptrs.end()) return it->second;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypePointer, id, StorageOutput, pointee});
        ptrs[k] = id;
        return id;
    };
    for (const SpvOutputSlot& s : slots) {
        const uint32_t ptr = out_ptr_id(vec4_id(scalar_id(s.type)));
        const uint32_t var = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpVariable, ptr, var, StorageOutput});
        decos.insert(decos.end(), {(4u << 16) | OpDecorate, var, DecorationLocation, s.location});
        new_vars.push_back(var);
    }

    out.clear();
    out.reserve(in.size() + decos.size() + decls.size() + new_vars.size() + 4);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    out[3] = bound;
    const Inst* entry = nullptr;
    for (const Inst& n : insts)
        if (n.at == entry_at) entry = &n;
    for (const Inst& n : insts) {
        if (n.at == first_type) out.insert(out.end(), decos.begin(), decos.end());
        if (n.at == first_function) out.insert(out.end(), decls.begin(), decls.end());
        if (&n == entry) {
            // the interface list is the tail of OpEntryPoint
            out.push_back(((n.len + static_cast<uint32_t>(new_vars.size())) << 16) | OpEntryPoint);
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at) + 1, in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
            out.insert(out.end(), new_vars.begin(), new_vars.end());
            continue;
        }
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_dual_source_output(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    if (in.size() < 5) return false;
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    std::map<uint32_t, bool> is_output;
    for (const Inst& n : insts)
        if (n.op == OpVariable && n.len >= 4 && in[n.at + 3] == StorageOutput) is_output[in[n.at + 2]] = true;
    std::vector<uint32_t> result;
    result.reserve(in.size() + 4);
    result.insert(result.end(), in.begin(), in.begin() + 5);
    bool changed = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpDecorate && n.len == 4 && w[2] == DecorationLocation && w[3] == 1 && is_output.count(w[1])) {
            result.insert(result.end(), {(4u << 16) | OpDecorate, w[1], DecorationLocation, 0u});
            result.insert(result.end(), {(4u << 16) | OpDecorate, w[1], 32u /* Index */, 1u});
            changed = true;
            continue;
        }
        result.insert(result.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    if (!changed) return false;
    out = std::move(result);
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {
namespace {
enum : uint32_t { OpCapability = 17, OpExecutionMode = 16, OpConstant = 43, OpStore = 62, OpLoad = 61, OpCopyObject = 83, OpAccessChain = 65, OpInBoundsAccessChain = 66,
                  DecOffset = 35, DecXfbBuffer = 36, DecXfbStride = 37, CapTransformFeedback = 53, ExecXfb = 11 };
}  // namespace

bool spirv_add_xfb(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, std::vector<SpvXfbOutput>* layout, uint32_t* stride) {
    if (in.size() < 5) return false;
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    uint32_t bound = in[3];
    uint32_t f32 = 0, entry_id = 0;
    size_t first_type = 0, after_entry = 0, first_cap_end = 0;
    std::map<uint32_t, uint32_t> location;                            // variable id -> Location
    std::map<uint32_t, uint32_t> output_ptr_type;                     // output variable id -> pointer type id
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> vecs, ptrs;     // (component, count) / (storage, pointee) -> id
    std::map<uint32_t, uint32_t> constants;                           // OpConstant id -> low word
    std::map<uint32_t, uint32_t> max_component;                       // variable -> highest constant component index stored (+1)
    std::map<uint32_t, bool> whole;                                   // variable used as a whole (store, load, copy)
    std::map<uint32_t, size_t> type_at;                               // existing vector / pointer type id -> its instruction
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!first_type && is_type_or_constant(n.op)) first_type = n.at;
        if (n.op == OpCapability) first_cap_end = n.at + n.len;
        if (n.op == OpEntryPoint && !entry_id) entry_id = w[2];
        if (n.op == OpEntryPoint || n.op == OpExecutionMode) after_entry = n.at + n.len;
        if (n.op == OpTypeFloat && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeVector && n.len == 4) vecs[{w[2], w[3]}] = w[1], type_at[w[1]] = n.at;
        else if (n.op == OpTypePointer && n.len == 4) ptrs[{w[2], w[3]}] = w[1], type_at[w[1]] = n.at;
        else if (n.op == OpConstant && n.len >= 4) constants[w[2]] = w[3];
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpVariable && n.len >= 4 && w[3] == StorageOutput) output_ptr_type[w[2]] = w[1];
    }
    if (!first_type || !first_cap_end || !after_entry || !f32 || !entry_id) return false;
    auto is_captured = [&](uint32_t v) { return location.count(v) && output_ptr_type.count(v); };
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if ((n.op == OpAccessChain || n.op == OpInBoundsAccessChain) && n.len >= 5) {
            const uint32_t base = w[3];
            if (!is_captured(base)) continue;
            auto c = constants.find(w[4]);
            if (c == constants.end()) whole[base] = true;
            else max_component[base] = std::max(max_component[base], c->second + 1);
        } else if (n.op == OpStore && n.len >= 3) {
            if (is_captured(w[1])) whole[w[1]] = true;
        } else if ((n.op == OpLoad || n.op == OpCopyObject) && n.len >= 4) {
            if (is_captured(w[3])) whole[w[3]] = true;
        }
    }
    // the captured variables in Location order, each narrowed to the components that are stored
    std::map<uint32_t, uint32_t> by_location;   // Location -> variable id
    for (const auto& kv : output_ptr_type)
        if (location.count(kv.first)) by_location[location[kv.first]] = kv.first;
    if (by_location.empty()) return false;
    std::vector<uint32_t> decos, decls;
    std::map<uint32_t, uint32_t> new_ptr;       // variable id -> replacement pointer type
    std::vector<uint32_t> reused;               // existing vector / pointer types the narrowed variables use
    uint32_t offset = 0;
    std::vector<SpvXfbOutput> lay;
    std::vector<std::pair<uint32_t, uint32_t>> decorate;   // variable, byte offset
    for (const auto& kv : by_location) {
        const uint32_t var = kv.second;
        uint32_t ncomp = (whole.count(var) || !max_component.count(var)) ? 4u : std::min(4u, max_component[var]);
        if (ncomp < 2) ncomp = 4;                // a lone scalar component keeps its vec4 (a scalar cannot be indexed)
        if (ncomp != 4) {
            const std::pair<uint32_t, uint32_t> vk = {f32, ncomp};
            uint32_t vid;
            auto vit = vecs.find(vk);
            if (vit != vecs.end()) {
                vid = vit->second;
                reused.push_back(vid);
            } else {
                vid = bound++;
                decls.insert(decls.end(), {(4u << 16) | OpTypeVector, vid, f32, ncomp});
                vecs[vk] = vid;
            }
            const std::pair<uint32_t, uint32_t> pk = {StorageOutput, vid};
            uint32_t pid;
            auto pit = ptrs.find(pk);
            if (pit != ptrs.end()) {
                pid = pit->second;
                reused.push_back(pid);
            } else {
                pid = bound++;
                decls.insert(decls.end(), {(4u << 16) | OpTypePointer, pid, StorageOutput, vid});
                ptrs[pk] = pid;
            }
            new_ptr[var] = pid;
        }
        decorate.push_back({var, offset});
        lay.push_back({kv.first, ncomp, offset});
        offset += 4 * ncomp;
    }
    for (const auto& d : decorate) {
        decos.insert(decos.end(), {(4u << 16) | OpDecorate, d.first, DecXfbBuffer, 0u});
        decos.insert(decos.end(), {(4u << 16) | OpDecorate, d.first, DecXfbStride, offset});
        decos.insert(decos.end(), {(4u << 16) | OpDecorate, d.first, DecOffset, d.second});
    }
    // A narrowed variable may reuse a vec3 / pointer type the module declares only further down (after the variable): the
    // new pointer would then name a type that is not defined yet (spirv-val: "requires a previous definition") and NVIDIA's
    // compiler crashes on the module. Such types move up with the new declarations (XC3 4eaa899e10febda7, 2026-12-05).
    size_t insert_at = 0;
    for (const Inst& n : insts)
        if ((n.op == OpVariable && n.len >= 4 && in[n.at + 3] == StorageOutput && new_ptr.count(in[n.at + 2])) || n.op == OpFunction) {
            insert_at = n.at;
            break;
        }
    std::set<size_t> moved;
    {
        std::vector<uint32_t> front;
        std::vector<size_t> order;
        for (uint32_t id : reused) {
            auto t = type_at.find(id);
            if (t != type_at.end() && t->second > insert_at && !moved.count(t->second)) moved.insert(t->second), order.push_back(t->second);
        }
        std::sort(order.begin(), order.end());   // a vector before the pointer to it, as in the module
        for (size_t at : order) front.insert(front.end(), in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + (in[at] >> 16)));
        decls.insert(decls.begin(), front.begin(), front.end());
    }
    std::vector<uint32_t> res;
    res.reserve(in.size() + decos.size() + decls.size() + 8);
    res.insert(res.end(), in.begin(), in.begin() + 5);
    res[3] = bound;
    bool decls_done = false;
    for (const Inst& n : insts) {
        if (n.at == first_type) res.insert(res.end(), decos.begin(), decos.end());
        // the new vector and pointer types go in front of the first variable that uses one (every type precedes its users)
        if (!decls_done && ((n.op == OpVariable && n.len >= 4 && in[n.at + 3] == StorageOutput && new_ptr.count(in[n.at + 2])) || n.op == OpFunction)) {
            res.insert(res.end(), decls.begin(), decls.end());
            decls_done = true;
        }
        if (moved.count(n.at)) continue;   // already emitted with the declarations
        std::vector<uint32_t> copy(in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.op == OpVariable && copy.size() >= 4 && copy[3] == StorageOutput) {
            auto it = new_ptr.find(copy[2]);
            if (it != new_ptr.end()) copy[1] = it->second;
        }
        res.insert(res.end(), copy.begin(), copy.end());
        if (n.at + n.len == first_cap_end) res.insert(res.end(), {(2u << 16) | OpCapability, CapTransformFeedback});
        if (n.at + n.len == after_entry) res.insert(res.end(), {(3u << 16) | OpExecutionMode, entry_id, ExecXfb});
    }
    if (!decls_done) return false;
    out = std::move(res);
    if (layout) *layout = lay;
    if (stride) *stride = offset;
    return true;
}

bool spirv_alpha_test(const std::vector<uint32_t>& in, uint32_t func, uint32_t ref_bits, std::vector<uint32_t>& out) {
    enum : uint32_t { OpTypeBool = 20, OpFunctionEnd = 56, OpCompositeExtract = 81, OpFOrdEqual = 180, OpFUnordNotEqual = 183, OpFOrdLessThan = 184, OpFOrdGreaterThan = 186,
                      OpFOrdLessThanEqual = 188, OpFOrdGreaterThanEqual = 190, OpSelectionMerge = 247, OpLabel = 248, OpBranchConditional = 250, OpKill = 252, OpReturn = 253,
                      DecorationIndex = 32 };
    static constexpr uint32_t kCompare[8] = {0, OpFOrdLessThan, OpFOrdLessThan, OpFOrdEqual, OpFOrdLessThanEqual, OpFOrdGreaterThan, OpFUnordNotEqual, OpFOrdGreaterThanEqual};
    if (in.size() < 5 || func < 1 || func > 7) return false;
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    uint32_t bound = in[3], entry = 0, f32 = 0, boolean = 0;
    std::map<uint32_t, uint32_t> vec4_f32, pointee, location, index;      // vec4 type; pointer type -> type; id -> decoration
    std::map<uint32_t, uint32_t> outputs;                                 // output variable -> its pointer type
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPoint && !entry) entry = w[2];
        else if (n.op == OpTypeFloat && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeBool) boolean = w[1];
        else if (n.op == OpTypeVector && w[3] == 4) vec4_f32[w[1]] = w[2];
        else if (n.op == OpTypePointer && w[2] == StorageOutput) pointee[w[1]] = w[3];
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationIndex) index[w[1]] = w[3];
        else if (n.op == OpVariable && n.len >= 4 && w[3] == StorageOutput) outputs[w[2]] = w[1];
    }
    uint32_t var = 0, vec4 = 0;
    for (const auto& [id, ptr] : outputs) {
        const auto loc = location.find(id);
        if (loc == location.end() || loc->second != 0 || (index.count(id) && index[id] != 0)) continue;
        const auto t = vec4_f32.find(pointee[ptr]);
        if (t != vec4_f32.end() && t->second == f32) var = id, vec4 = t->first;
    }
    if (!entry || !f32 || !var) return false;

    std::vector<uint32_t> res(in.begin(), in.begin() + 5);
    res.reserve(in.size() + 64);
    const auto copy = [&](const Inst& n) { res.insert(res.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len)); };
    uint32_t ref = 0;
    bool in_entry = false;
    for (const Inst& n : insts) {
        if (n.op == OpFunction) {
            if (!ref) {       // before the first function
                if (!boolean) {
                    boolean = bound++;
                    res.insert(res.end(), {(2u << 16) | OpTypeBool, boolean});
                }
                ref = bound++;
                res.insert(res.end(), {(4u << 16) | OpConstant, f32, ref, ref_bits});
            }
            in_entry = in[n.at + 2] == entry;
        }
        if (n.op == OpReturn && in_entry) {
            const uint32_t color = bound++, alpha = bound++, pass = bound++, keep = bound++, drop = bound++;
            res.insert(res.end(), {(4u << 16) | OpLoad, vec4, color, var});
            res.insert(res.end(), {(5u << 16) | OpCompositeExtract, f32, alpha, color, 3u});
            res.insert(res.end(), {(5u << 16) | kCompare[func], boolean, pass, alpha, func == 1 ? alpha : ref});       // never: x < x
            res.insert(res.end(), {(3u << 16) | OpSelectionMerge, keep, 0u});
            res.insert(res.end(), {(4u << 16) | OpBranchConditional, pass, keep, drop});
            res.insert(res.end(), {(2u << 16) | OpLabel, drop, (1u << 16) | OpKill});
            res.insert(res.end(), {(2u << 16) | OpLabel, keep});
        }
        copy(n);
    }
    res[3] = bound;
    out = std::move(res);
    return true;
}

bool spirv_outputs_to_private(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, uint32_t keep_mask) {
    if (in.size() < 5) return false;
    enum : uint32_t {
        OpVariableOp = 59, OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpInBoundsAccessChainOp = 66,
        OpDecorateOp = 71, OpEntryPointOp = 15, StoragePrivate = 6, DecIndex = 32, DecComponent = 31, DecBuiltIn = 11,
    };
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    uint32_t bound = in[3];
    size_t first_function = 0;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_info;    // ptr_id -> (storage, pointee)
    std::map<uint32_t, size_t> ptr_at;
    std::map<uint32_t, uint32_t> priv_ptr;                          // pointee -> existing StoragePrivate ptr
    std::map<uint32_t, uint32_t> out_var, loc_of;
    std::set<uint32_t> builtin;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!first_function && n.op == OpFunction) first_function = n.at;
        else if (n.op == OpTypePointer && n.len == 4) {
            ptr_info[w[1]] = {w[2], w[3]};
            ptr_at[w[1]] = n.at;
            if (w[2] == StoragePrivate && !priv_ptr.count(w[3])) priv_ptr[w[3]] = w[1];
        } else if (n.op == OpVariableOp && n.len >= 4 && !first_function && w[3] == StorageOutput) out_var[w[2]] = w[1];
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecorationLocation) loc_of[w[1]] = w[3];
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecBuiltIn) builtin.insert(w[1]);
    }
    if (out_var.empty()) return false;
    std::set<uint32_t> drop_vars;
    for (const auto& kv : out_var) {
        if (builtin.count(kv.first) || !loc_of.count(kv.first)) continue;
        const uint32_t loc = loc_of[kv.first];
        if (loc < 32 && ((keep_mask >> loc) & 1u)) continue;
        drop_vars.insert(kv.first);
    }
    if (drop_vars.empty()) return false;

    std::map<uint32_t, uint32_t> drop_chains;                       // access chain result -> ptr_id
    std::set<uint32_t> needed_ptrs;
    for (uint32_t v : drop_vars) needed_ptrs.insert(out_var[v]);
    if (first_function) {
        for (const Inst& n : insts) {
            if (n.at < first_function) continue;
            const uint32_t* w = &in[n.at];
            if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 4 &&
                (drop_vars.count(w[3]) || drop_chains.count(w[3]))) {
                drop_chains[w[2]] = w[1];
                needed_ptrs.insert(w[1]);
            }
        }
        for (const Inst& n : insts) {
            if (n.at < first_function) continue;
            const uint32_t* w = &in[n.at];
            for (uint32_t k = 1; k < n.len; ++k) {
                const uint32_t id = w[k];
                if (!drop_vars.count(id) && !drop_chains.count(id)) continue;
                if (n.op == OpStoreOp && k == 1) continue;
                if (n.op == OpLoadOp && k == 3) continue;
                if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && (k == 2 || k == 3)) continue;
                return false;
            }
        }
    }

    std::map<uint32_t, uint32_t> remap_ptr;
    std::set<uint32_t> emit_after_ptr;
    for (uint32_t old_ptr : needed_ptrs) {
        auto pi = ptr_info.find(old_ptr);
        if (pi == ptr_info.end() || pi->second.first != StorageOutput) return false;
        const uint32_t pointee = pi->second.second;
        auto pp = priv_ptr.find(pointee);
        if (pp != priv_ptr.end() && ptr_at[pp->second] < ptr_at[old_ptr]) {
            remap_ptr[old_ptr] = pp->second;
        } else {
            remap_ptr[old_ptr] = bound++;
            emit_after_ptr.insert(old_ptr);
        }
    }

    const bool before_14 = in[1] < 0x10400;
    std::vector<uint32_t> res(in.begin(), in.begin() + 5);
    res.reserve(in.size() + emit_after_ptr.size() * 4);
    for (const Inst& n : insts) {
        std::vector<uint32_t> c(in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.op == OpVariableOp && n.len >= 4 && drop_vars.count(c[2])) {
            c[1] = remap_ptr[c[1]];
            c[3] = StoragePrivate;
        } else if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 4 && drop_chains.count(c[2])) {
            c[1] = remap_ptr[c[1]];
        } else if (n.op == OpDecorateOp && n.len >= 4 && drop_vars.count(c[1]) &&
                   (c[2] == DecorationLocation || c[2] == DecIndex || c[2] == DecComponent)) {
            continue;
        } else if (n.op == OpEntryPointOp && before_14) {
            // OpEntryPoint model id name... interface ids: drop the demoted output variables from the interface
            size_t name_words = 0;
            const char* nm = reinterpret_cast<const char*>(&c[3]);
            const size_t max_chars = (c.size() - 3) * 4;
            size_t chars = 0;
            while (chars < max_chars && nm[chars]) ++chars;
            name_words = chars / 4 + 1;
            const size_t iface = 3 + name_words;
            std::vector<uint32_t> d(c.begin(), c.begin() + static_cast<std::ptrdiff_t>(std::min(iface, c.size())));
            for (size_t i = iface; i < c.size(); ++i)
                if (!drop_vars.count(c[i])) d.push_back(c[i]);
            d[0] = (static_cast<uint32_t>(d.size()) << 16) | OpEntryPointOp;
            c = d;
        }
        res.insert(res.end(), c.begin(), c.end());
        if (n.op == OpTypePointer && n.len == 4 && emit_after_ptr.count(c[1])) {
            res.insert(res.end(), {(4u << 16) | OpTypePointer, remap_ptr[c[1]], StoragePrivate, c[3]});
        }
    }
    res[3] = bound;
    out = std::move(res);
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_gs_passthrough(const std::vector<uint32_t>& in, const std::vector<SpvOutputSlot>& slots, std::vector<uint32_t>& out) {
    enum : uint32_t { OpExecutionModeOp = 16, OpConstantOp = 43, OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpEmitVertexOp = 218,
                      OpTypeArrayOp = 28, StorageInput = 1, ExecInputTriangles = 22 };
    for (const SpvOutputSlot& s : slots)
        if (s.type != SpvScalar::Float) return false;
    std::vector<uint32_t> tmp;
    if (!spirv_add_outputs(in, slots, tmp)) return false;       // the outputs (never written yet) and the interface entries

    std::vector<Inst> insts;
    for (size_t i = 5; i < tmp.size();) {
        const uint32_t len = tmp[i] >> 16;
        if (!len || i + len > tmp.size()) return false;
        insts.push_back({i, tmp[i] & 0xffff, len});
        i += len;
    }
    uint32_t bound = tmp[3];
    uint32_t f32 = 0, int32 = 0, v4 = 0, ptr_in_v4 = 0, first_function = 0, input_triangles = 0;
    std::map<uint32_t, uint32_t> location, var_type, array_elem, array_len_id, int_const;   // var -> Location / pointer type; array type -> element / length id; value -> id
    std::map<uint32_t, uint32_t> ptr_pointee, const_value;
    std::map<uint32_t, uint32_t> input_var, output_var;                                     // Location -> variable id
    for (const Inst& n : insts) {
        const uint32_t* w = &tmp[n.at];
        if (!first_function && n.op == OpFunction) first_function = static_cast<uint32_t>(n.at);
        if (n.op == OpExecutionModeOp && n.len >= 3 && w[2] == ExecInputTriangles) input_triangles = 1;
        if (n.op == OpTypeFloat && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeInt && n.len == 4 && w[2] == 32 && w[3] == 1) int32 = w[1];
        else if (n.op == OpTypeVector && n.len == 4 && w[3] == 4 && f32 && w[2] == f32) v4 = w[1];
        else if (n.op == OpTypePointer && n.len == 4) { ptr_pointee[w[1]] = w[3]; if (w[2] == StorageInput && w[3] == v4) ptr_in_v4 = w[1]; }
        else if (n.op == OpTypeArrayOp && n.len == 4) { array_elem[w[1]] = w[2]; array_len_id[w[1]] = w[3]; }
        else if (n.op == OpConstantOp && n.len == 4) { const_value[w[2]] = w[3]; if (w[1] == int32) int_const[w[3]] = w[2]; }
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpVariable && n.len >= 4) var_type[w[2]] = w[1];
    }
    if (!input_triangles || !f32 || !v4 || !int32 || !first_function) return false;
    for (const Inst& n : insts) {
        const uint32_t* w = &tmp[n.at];
        if (n.op != OpVariable || n.len < 4 || !location.count(w[2])) continue;
        (w[3] == StorageInput ? input_var : output_var)[location[w[2]]] = w[2];
    }
    // every slot: an Input array [3] of vec4 and the Output variable spirv_add_outputs made
    std::vector<std::pair<uint32_t, uint32_t>> copies;   // (input var, output var)
    for (const SpvOutputSlot& s : slots) {
        if (!input_var.count(s.location) || !output_var.count(s.location)) return false;
        const uint32_t ptr = var_type[input_var[s.location]];
        const uint32_t arr = ptr_pointee.count(ptr) ? ptr_pointee[ptr] : 0;
        if (!arr || !array_elem.count(arr) || array_elem[arr] != v4 || !const_value.count(array_len_id[arr]) || const_value[array_len_id[arr]] != 3) return false;
        copies.emplace_back(input_var[s.location], output_var[s.location]);
    }
    uint32_t emits = 0;
    for (const Inst& n : insts) emits += n.op == OpEmitVertexOp;
    if (emits != 3) return false;

    std::vector<uint32_t> decls;
    if (!ptr_in_v4) { ptr_in_v4 = bound++; decls.insert(decls.end(), {(4u << 16) | OpTypePointer, ptr_in_v4, StorageInput, v4}); }
    for (uint32_t k = 0; k < 3; ++k)
        if (!int_const.count(k)) { const uint32_t id = bound++; int_const[k] = id; decls.insert(decls.end(), {(4u << 16) | OpConstantOp, int32, id, k}); }

    out.clear();
    out.reserve(tmp.size() + decls.size() + 12 * copies.size() + 8);
    out.insert(out.end(), tmp.begin(), tmp.begin() + 5);
    uint32_t emit_index = 0;
    for (const Inst& n : insts) {
        if (n.at == first_function) out.insert(out.end(), decls.begin(), decls.end());
        if (n.op == OpEmitVertexOp) {
            for (const auto& c : copies) {
                const uint32_t chain = bound++, val = bound++;
                out.insert(out.end(), {(5u << 16) | OpAccessChainOp, ptr_in_v4, chain, c.first, int_const[emit_index]});
                out.insert(out.end(), {(4u << 16) | OpLoadOp, v4, val, chain});
                out.insert(out.end(), {(3u << 16) | OpStoreOp, c.second, val});
            }
            ++emit_index;
        }
        out.insert(out.end(), tmp.begin() + static_cast<std::ptrdiff_t>(n.at), tmp.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    out[3] = bound;
    return true;
}

bool spirv_gs_input_topology(const std::vector<uint32_t>& in, uint32_t vk_topology, std::vector<uint32_t>& out) {
    enum : uint32_t {
        OpEntryPointOp = 15, OpExecutionModeOp = 16, OpTypeIntOp = 21, OpTypeArrayOp = 28, OpTypePointerOp = 32,
        OpConstantOp = 43, OpVariableOp = 59, ModelGeometry = 3, StorageInput = 1,
        ExecInputPoints = 19, ExecInputLines = 20, ExecInputLinesAdj = 21, ExecInputTriangles = 22, ExecInputTrianglesAdj = 23,
    };
    uint32_t want_mode = 0, want_len = 0;
    switch (vk_topology) {
        case 0: want_mode = ExecInputPoints; want_len = 1; break;           // VK_PRIMITIVE_TOPOLOGY_POINT_LIST
        case 1: case 2: want_mode = ExecInputLines; want_len = 2; break;    // LINE_LIST / LINE_STRIP
        case 6: case 7: want_mode = ExecInputLinesAdj; want_len = 4; break; // LINE_*_WITH_ADJACENCY
        case 3: case 4: case 5: want_mode = ExecInputTriangles; want_len = 3; break; // TRIANGLE_*
        case 8: case 9: want_mode = ExecInputTrianglesAdj; want_len = 6; break;      // TRIANGLE_*_WITH_ADJACENCY
        default: return false;
    }
    if (in.size() < 5) return false;

    uint32_t entry_id = 0, cur_mode = 0, cur_len = 0;
    size_t exec_at = 0, want_const_at = 0;
    uint32_t u32_id = 0, s32_id = 0, want_const_id = 0;
    std::map<uint32_t, uint32_t> const_val;
    std::map<uint32_t, uint32_t> arr_len;
    std::map<uint32_t, size_t> arr_at;
    std::map<uint32_t, uint32_t> ptr_sc, ptr_pointee;
    std::vector<uint32_t> input_var_ptrs;

    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffff;
        if (!len || i + len > in.size()) return false;
        const uint32_t* w = &in[i];
        if (op == OpEntryPointOp && len >= 3 && w[1] == ModelGeometry) {
            entry_id = w[2];
        } else if (op == OpExecutionModeOp && len >= 3 && entry_id && w[1] == entry_id &&
                   w[2] >= ExecInputPoints && w[2] <= ExecInputTrianglesAdj) {
            cur_mode = w[2];
            exec_at = i;
        } else if (op == OpTypeIntOp && len == 4 && w[2] == 32) {
            if (w[3] == 0) u32_id = w[1];
            else if (w[3] == 1) s32_id = w[1];
        } else if (op == OpConstantOp && len == 4 && ((u32_id && w[1] == u32_id) || (s32_id && w[1] == s32_id))) {
            const_val[w[2]] = w[3];
            if (w[3] == want_len && !want_const_id) { want_const_id = w[2]; want_const_at = i; }
        } else if (op == OpTypeArrayOp && len == 4) {
            arr_len[w[1]] = w[3];
            arr_at[w[1]] = i;
        } else if (op == OpTypePointerOp && len == 4) {
            ptr_sc[w[1]] = w[2];
            ptr_pointee[w[1]] = w[3];
        } else if (op == OpVariableOp && len >= 4 && w[3] == StorageInput) {
            input_var_ptrs.push_back(w[1]);
        }
        i += len;
    }

    if (!entry_id || !exec_at || cur_mode == want_mode) return false;
    switch (cur_mode) {
        case ExecInputPoints: cur_len = 1; break;
        case ExecInputLines: cur_len = 2; break;
        case ExecInputLinesAdj: cur_len = 4; break;
        case ExecInputTriangles: cur_len = 3; break;
        case ExecInputTrianglesAdj: cur_len = 6; break;
        default: return false;
    }

    uint32_t bound = in[3];
    std::map<uint32_t, uint32_t> ptr_to_old_arr;
    std::map<uint32_t, uint32_t> old_to_new_arr;
    size_t min_arr_at = in.size();
    for (uint32_t ptr_ty : input_var_ptrs) {
        auto sc_it = ptr_sc.find(ptr_ty);
        auto pt_it = ptr_pointee.find(ptr_ty);
        if (sc_it == ptr_sc.end() || sc_it->second != StorageInput || pt_it == ptr_pointee.end()) continue;
        const uint32_t arr_ty = pt_it->second;
        auto al_it = arr_len.find(arr_ty);
        if (al_it == arr_len.end()) continue;
        auto cv_it = const_val.find(al_it->second);
        if (cv_it == const_val.end() || cv_it->second != cur_len) continue;
        ptr_to_old_arr[ptr_ty] = arr_ty;
        if (!old_to_new_arr.count(arr_ty)) old_to_new_arr[arr_ty] = bound++;
        if (arr_at[arr_ty] < min_arr_at) min_arr_at = arr_at[arr_ty];
    }

    const uint32_t const_ty = u32_id ? u32_id : s32_id;
    const bool need_const = !old_to_new_arr.empty() && (!want_const_id || want_const_at > min_arr_at);
    if (need_const) {
        if (!const_ty) return false;
        want_const_id = bound++;
    }

    out.clear();
    out.reserve(in.size() + old_to_new_arr.size() * 4 + (need_const ? 4 : 0));
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffff;
        if (i == exec_at) {
            out.insert(out.end(), {(3u << 16) | OpExecutionModeOp, entry_id, want_mode});
        } else if (op == OpTypePointerOp && len == 4 && ptr_to_old_arr.count(in[i + 1])) {
            out.insert(out.end(), {in[i], in[i + 1], in[i + 2], old_to_new_arr[ptr_to_old_arr[in[i + 1]]]});
        } else {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i), in.begin() + static_cast<std::ptrdiff_t>(i + len));
        }
        if (need_const && op == OpTypeIntOp && len == 4 && in[i + 1] == const_ty) {
            out.insert(out.end(), {(4u << 16) | OpConstantOp, const_ty, want_const_id, want_len});
        }
        if (op == OpTypeArrayOp && len == 4) {
            auto it = old_to_new_arr.find(in[i + 1]);
            if (it != old_to_new_arr.end()) out.insert(out.end(), {(4u << 16) | OpTypeArrayOp, it->second, in[i + 2], want_const_id});
        }
        i += len;
    }
    out[3] = bound;
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_int_attributes(const std::vector<uint32_t>& in, const std::vector<SpvIntSlot>& slots, std::vector<uint32_t>& out) {
    enum : uint32_t { OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeVectorOp = 23, OpTypeArrayOp = 28, OpTypePointerOp = 32, OpConstantOp = 43, OpVariableOp = 59,
                      OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpInBoundsAccessChainOp = 66, OpDecorateOp = 71, OpCompositeConstructOp = 80,
                      OpBitcastOp = 124, OpEntryPointOp = 15, OpFunctionOp = 54, DecComponent = 31, StorageInputC = 1, StoragePrivateC = 6 };
    if (slots.empty() || in.size() < 5) return false;
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    uint32_t bound = in[3];
    uint32_t f32 = 0, v4 = 0, u32 = 0, s32 = 0, entry_id = 0;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> ptrs;      // (storage, pointee) -> pointer type id
    std::map<uint32_t, uint32_t> ptr_pointee, location, var_type;
    std::map<uint32_t, size_t> type_at;
    std::map<uint32_t, uint32_t> vec4_of;                         // scalar type id -> its vec4 id
    std::map<uint32_t, uint32_t> array_elem, array_len_id, const_value;   // array type -> element type / length constant; constant -> value
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpTypeFloatOp && n.len >= 3 && w[2] == 32) { f32 = w[1]; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeIntOp && n.len == 4 && w[2] == 32) { (w[3] ? s32 : u32) = w[1]; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeVectorOp && n.len == 4 && w[3] == 4) { vec4_of[w[2]] = w[1]; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeArrayOp && n.len == 4) { array_elem[w[1]] = w[2]; array_len_id[w[1]] = w[3]; type_at[w[1]] = n.at; }
        else if (n.op == OpConstantOp && n.len == 4) const_value[w[2]] = w[3];
        else if (n.op == OpTypePointerOp && n.len == 4) { ptrs[{w[2], w[3]}] = w[1]; ptr_pointee[w[1]] = w[3]; type_at[w[1]] = n.at; }
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpVariableOp && n.len >= 4) var_type[w[2]] = w[1];
        else if (n.op == OpEntryPointOp && !entry_id) entry_id = w[2];
    }
    if (!f32 || !vec4_of.count(f32) || !entry_id) return false;
    v4 = vec4_of[f32];
    // One piece of work per input variable that changes. A plain variable is one vec4 at its Location; the translator also declares an Input
    // array of vec4 (a shader that indexes its attributes with a computed index), which covers Locations base .. base + length - 1.
    // kind 0 float, 1 uint, 2 sint, 3 split into 16-bit halves (comps 32-bit components; high_var: the input of components 2 and 3)
    struct Elem { uint32_t location; int kind; uint32_t new_var; uint32_t comps = 0; bool int_fill = false; uint32_t high_var = 0; bool pair = false; };
    struct Work { uint32_t old_var, old_ptr, array_type; size_t var_at; std::vector<Elem> elems; };
    std::vector<Work> work;
    size_t first_var_at = SIZE_MAX;
    std::map<uint32_t, int> slot_kind;                            // Location -> 1 uint / 2 sint
    std::set<uint32_t> pairs;                                      // Locations whose third component has an input of its own
    std::map<uint32_t, const SpvIntSlot*> split_of;               // Location -> its slot, when it is fed as 16-bit halves
    for (const SpvIntSlot& sl : slots) {
        slot_kind[sl.location] = sl.split ? 3 : sl.is_float ? 0 : sl.is_signed ? 2 : 1;
        if (sl.pair) {
            if (sl.split || sl.location >= kSplitLocation) return false;
            pairs.insert(sl.location);
        }
        if (!sl.split) continue;
        if (sl.split > 4 || sl.location >= kSplitLocation) return false;
        split_of[sl.location] = &sl;
    }
    std::map<uint32_t, size_t> work_of_var;
    for (const SpvIntSlot& sl : slots) {
        uint32_t var = 0;
        size_t at = 0;
        uint32_t array_type = 0, base = 0, len = 0;
        for (const Inst& n : insts) {
            const uint32_t* w = &in[n.at];
            if (n.op != OpVariableOp || n.len < 4 || w[3] != StorageInputC || !location.count(w[2])) continue;
            const uint32_t loc = location[w[2]], ptr = w[1];
            if (loc == sl.location && ptr_pointee.count(ptr) && ptr_pointee[ptr] == v4) { var = w[2]; at = n.at; array_type = 0; }
            else if (ptr_pointee.count(ptr) && array_elem.count(ptr_pointee[ptr]) && array_elem[ptr_pointee[ptr]] == v4 &&
                     const_value.count(array_len_id[ptr_pointee[ptr]])) {
                const uint32_t n_elems = const_value[array_len_id[ptr_pointee[ptr]]];
                if (sl.location >= loc && sl.location < loc + n_elems) { var = w[2]; at = n.at; array_type = ptr_pointee[ptr]; base = loc; len = n_elems; }
            }
        }
        if (!var) return false;
        if (work_of_var.count(var)) continue;                      // the array of an earlier slot
        Work wk{var, var_type[var], array_type, at, {}};
        if (array_type) {
            for (uint32_t e = 0; e < len; ++e) wk.elems.push_back({base + e, slot_kind.count(base + e) ? slot_kind[base + e] : 0, 0});
        } else {
            wk.elems.push_back({sl.location, slot_kind[sl.location], 0});
        }
        for (Elem& el : wk.elems) el.pair = pairs.count(el.location) != 0;
        for (Elem& el : wk.elems)
            if (el.kind == 3) { el.comps = split_of[el.location]->split; el.int_fill = split_of[el.location]->int_fill; }
        work_of_var[var] = work.size();
        work.push_back(std::move(wk));
        first_var_at = std::min(first_var_at, at);
    }
    // the types the new variables need have to be declared before the first variable that changes
    std::vector<uint32_t> types;
    auto need_scalar = [&](bool is_signed) -> uint32_t {
        const uint32_t t = is_signed ? s32 : u32;
        return t && type_at.count(t) && type_at[t] < first_var_at ? t : 0;
    };
    auto vec4_for = [&](uint32_t scalar) -> uint32_t {
        auto it = vec4_of.find(scalar);
        if (it != vec4_of.end() && type_at[it->second] < first_var_at) return it->second;
        const uint32_t id = bound++;
        types.insert(types.end(), {(4u << 16) | OpTypeVectorOp, id, scalar, 4u});
        vec4_of[scalar] = id;
        type_at[id] = 0;
        return id;
    };
    auto ptr_for = [&](uint32_t storage, uint32_t pointee) -> uint32_t {
        auto it = ptrs.find({storage, pointee});
        if (it != ptrs.end() && type_at[it->second] < first_var_at) return it->second;
        const uint32_t id = bound++;
        types.insert(types.end(), {(4u << 16) | OpTypePointerOp, id, storage, pointee});
        ptrs[{storage, pointee}] = id;
        ptr_pointee[id] = pointee;
        type_at[id] = 0;
        return id;
    };
    std::map<uint32_t, uint32_t> priv_ptr_of;    // old Input pointer type -> the Private pointer type to the same pointee
    auto private_of = [&](uint32_t old_ptr) -> uint32_t {
        auto it = priv_ptr_of.find(old_ptr);
        if (it != priv_ptr_of.end()) return it->second;
        return priv_ptr_of[old_ptr] = ptr_for(StoragePrivateC, ptr_pointee[old_ptr]);
    };
    std::map<uint32_t, uint32_t> old_to_work;    // old var -> index in work
    std::vector<uint32_t> decls_after_types, decos;
    uint32_t v4u = 0, v4i = 0;
    for (size_t i = 0; i < work.size(); ++i) {
        Work& wk = work[i];
        for (Elem& el : wk.elems) {
            if (el.kind == 3) continue;                            // below, once every type the first variable needs is settled
            uint32_t vec = v4;
            if (el.kind) {
                const uint32_t sc = need_scalar(el.kind == 2);
                if (!sc) return false;
                uint32_t& vv = el.kind == 2 ? v4i : v4u;
                if (!vv) vv = vec4_for(sc);
                vec = vv;
            }
            const uint32_t in_ptr = ptr_for(StorageInputC, vec);
            el.new_var = bound++;
            decls_after_types.insert(decls_after_types.end(), {(4u << 16) | OpVariableOp, in_ptr, el.new_var, StorageInputC});
            decos.insert(decos.end(), {(4u << 16) | OpDecorateOp, el.new_var, DecorationLocation, el.location});
            if (el.pair) {
                el.high_var = bound++;
                decls_after_types.insert(decls_after_types.end(), {(4u << 16) | OpVariableOp, in_ptr, el.high_var, StorageInputC});
                decos.insert(decos.end(), {(4u << 16) | OpDecorateOp, el.high_var, DecorationLocation, el.location + kSplitLocation});
            }
        }
        private_of(wk.old_ptr);
        old_to_work[wk.old_var] = static_cast<uint32_t>(i);
    }

    // the pointer types the access chains into the old inputs get (declared before the first changed variable)
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 5 && old_to_work.count(w[3])) {
            if (!ptr_pointee.count(w[1])) return false;
            private_of(w[1]);
        }
    }

    // Split attributes. Their types go behind all global declarations, so any type the module has already can be used.
    std::vector<uint32_t> late;
    uint32_t split_v4u = 0, split_ptr = 0, c16 = 0, c0 = 0, c_one_f = 0, c_one_i = 0;
    if (!split_of.empty()) {
        if (!u32) { u32 = bound++; late.insert(late.end(), {(4u << 16) | OpTypeIntOp, u32, 32u, 0u}); }
        if (auto it = vec4_of.find(u32); it != vec4_of.end()) split_v4u = it->second;
        else { split_v4u = bound++; late.insert(late.end(), {(4u << 16) | OpTypeVectorOp, split_v4u, u32, 4u}); }
        if (auto it = ptrs.find({StorageInputC, split_v4u}); it != ptrs.end()) split_ptr = it->second;
        else { split_ptr = bound++; late.insert(late.end(), {(4u << 16) | OpTypePointerOp, split_ptr, StorageInputC, split_v4u}); }
        auto constant = [&](uint32_t v) { const uint32_t id = bound++; late.insert(late.end(), {(4u << 16) | OpConstantOp, u32, id, v}); return id; };
        c16 = constant(16);
        c0 = constant(0);
        c_one_f = constant(0x3f800000u);
        c_one_i = constant(1);
        for (Work& wk : work)
            for (Elem& el : wk.elems) {
                if (el.kind != 3) continue;
                auto input = [&](uint32_t loc) {
                    const uint32_t id = bound++;
                    decls_after_types.insert(decls_after_types.end(), {(4u << 16) | OpVariableOp, split_ptr, id, StorageInputC});
                    decos.insert(decos.end(), {(4u << 16) | OpDecorateOp, id, DecorationLocation, loc});
                    return id;
                };
                el.new_var = input(el.location);
                if (el.comps > 2) el.high_var = input(el.location + kSplitLocation);
            }
    }

    // the entry function: the new instructions go behind its leading OpVariable run
    uint32_t entry_func = 0;
    for (const Inst& n : insts)
        if (n.op == OpEntryPointOp) { entry_func = in[n.at + 2]; break; }
    size_t insert_at = 0;
    for (size_t k = 0; k < insts.size() && !insert_at; ++k) {
        if (insts[k].op == OpFunctionOp && in[insts[k].at + 2] == entry_func) {
            size_t j = k + 1;
            while (j < insts.size() && insts[j].op != 248 /* OpLabel */) ++j;
            ++j;
            while (j < insts.size() && insts[j].op == OpVariableOp) ++j;
            if (j < insts.size()) insert_at = insts[j].at;
        }
    }
    if (!insert_at) return false;
    std::vector<uint32_t> init;
    auto load_input = [&](const Elem& el, uint32_t vec) {          // its value; of a pair (a.x, a.y, b.x, b.w): b's fourth component is Vulkan's 1
        enum : uint32_t { OpVectorShuffleOp = 79 };
        const uint32_t a = bound++;
        init.insert(init.end(), {(4u << 16) | OpLoadOp, vec, a, el.new_var});
        if (!el.pair) return a;
        const uint32_t b = bound++, whole = bound++;
        init.insert(init.end(), {(4u << 16) | OpLoadOp, vec, b, el.high_var});
        init.insert(init.end(), {(9u << 16) | OpVectorShuffleOp, vec, whole, a, b, 0u, 1u, 4u, 7u});
        return whole;
    };
    for (const Work& wk : work) {
        std::vector<uint32_t> values;
        for (const Elem& el : wk.elems) {
            if (!el.kind) {                                        // a float element: the new input holds the same value
                values.push_back(load_input(el, v4));
                continue;
            }
            if (el.kind == 3) {                                    // join the halves: low | high << 16
                enum : uint32_t { OpCompositeExtractOp = 81, OpShiftLeftLogicalOp = 196, OpBitwiseOrOp = 197 };
                const uint32_t lo = bound++, hi = el.high_var ? bound++ : 0;
                init.insert(init.end(), {(4u << 16) | OpLoadOp, split_v4u, lo, el.new_var});
                if (hi) init.insert(init.end(), {(4u << 16) | OpLoadOp, split_v4u, hi, el.high_var});
                uint32_t c[4] = {c0, c0, c0, el.int_fill ? c_one_i : c_one_f};
                for (uint32_t k = 0; k < el.comps; ++k) {
                    const uint32_t src = k < 2 ? lo : hi, at = (k & 1) * 2, a = bound++, b = bound++, sh = bound++, r = bound++;
                    init.insert(init.end(), {(5u << 16) | OpCompositeExtractOp, u32, a, src, at});
                    init.insert(init.end(), {(5u << 16) | OpCompositeExtractOp, u32, b, src, at + 1});
                    init.insert(init.end(), {(5u << 16) | OpShiftLeftLogicalOp, u32, sh, b, c16});
                    init.insert(init.end(), {(5u << 16) | OpBitwiseOrOp, u32, r, a, sh});
                    c[k] = r;
                }
                const uint32_t whole = bound++, cast = bound++;
                init.insert(init.end(), {(7u << 16) | OpCompositeConstructOp, split_v4u, whole, c[0], c[1], c[2], c[3]});
                init.insert(init.end(), {(4u << 16) | OpBitcastOp, v4, cast, whole});
                values.push_back(cast);
                continue;
            }
            const uint32_t vec = el.kind == 2 ? v4i : v4u;
            const uint32_t loaded = load_input(el, vec), cast = bound++;
            init.insert(init.end(), {(4u << 16) | OpBitcastOp, v4, cast, loaded});
            values.push_back(cast);
        }
        if (!wk.array_type) {
            init.insert(init.end(), {(3u << 16) | OpStoreOp, wk.old_var, values[0]});
        } else {
            const uint32_t whole = bound++;
            init.push_back(((3u + static_cast<uint32_t>(values.size())) << 16) | OpCompositeConstructOp);
            init.push_back(wk.array_type);
            init.push_back(whole);
            init.insert(init.end(), values.begin(), values.end());
            init.insert(init.end(), {(3u << 16) | OpStoreOp, wk.old_var, whole});
        }
    }

    out.clear();
    out.reserve(in.size() + types.size() + decls_after_types.size() + decos.size() + init.size() + 16);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    size_t first_function = 0;
    for (const Inst& n : insts)
        if (n.op == OpFunctionOp) { first_function = n.at; break; }
    bool deco_done = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!deco_done && is_type_or_constant(n.op)) { out.insert(out.end(), decos.begin(), decos.end()); deco_done = true; }
        if (n.at == first_var_at) out.insert(out.end(), types.begin(), types.end());
        if (n.at == first_function) {
            out.insert(out.end(), late.begin(), late.end());
            out.insert(out.end(), decls_after_types.begin(), decls_after_types.end());
        }
        if (n.at == insert_at) out.insert(out.end(), init.begin(), init.end());
        std::vector<uint32_t> c(in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.op == OpVariableOp && n.len >= 4 && old_to_work.count(w[2])) {            // the old input becomes a private variable
            c[1] = private_of(work[old_to_work[w[2]]].old_ptr);
            c[3] = StoragePrivateC;
        } else if (n.op == OpDecorateOp && n.len >= 4 && old_to_work.count(w[1]) && (w[2] == DecorationLocation || w[2] == DecComponent)) {
            continue;
        } else if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 5 && old_to_work.count(w[3])) {
            c[1] = private_of(w[1]);                                                       // a pointer into the old input is a Private pointer now
        } else if (n.op == OpEntryPointOp) {
            // OpEntryPoint model id name... interface ids: the name is a literal string. The old input leaves the interface and its new
            // inputs join it.
            const char* nm = reinterpret_cast<const char*>(&c[3]);
            size_t chars = 0;
            while (chars < (c.size() - 3) * 4 && nm[chars]) ++chars;
            const size_t iface = 3 + chars / 4 + 1;
            std::vector<uint32_t> nc(c.begin(), c.begin() + static_cast<std::ptrdiff_t>(iface));
            for (size_t k = iface; k < c.size(); ++k) {
                if (old_to_work.count(c[k])) {
                    for (const Elem& el : work[old_to_work[c[k]]].elems) {
                        nc.push_back(el.new_var);
                        if (el.high_var) nc.push_back(el.high_var);
                    }
                    if (in[1] >= 0x00010400u) nc.push_back(c[k]);      // from SPIR-V 1.4 on a Private variable is listed too
                } else {
                    nc.push_back(c[k]);
                }
            }
            nc[0] = (static_cast<uint32_t>(nc.size()) << 16) | (nc[0] & 0xffff);
            c = std::move(nc);
        }
        out.insert(out.end(), c.begin(), c.end());
    }
    out[3] = bound;
    return true;
}


std::vector<SpvIntSlot> spirv_predict_int_inputs(const std::vector<uint32_t>& in) {
    enum : uint32_t { OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeVectorOp = 23, OpTypeArrayOp = 28, OpTypePointerOp = 32, OpConstantOp = 43, OpVariableOp = 59,
                      OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpInBoundsAccessChainOp = 66, OpDecorateOp = 71, OpBitcastOp = 124, StorageInputC = 1 };
    std::vector<SpvIntSlot> result;
    if (in.size() < 5) return result;
    uint32_t f32 = 0, v4 = 0;
    std::map<uint32_t, bool> is_int32;                               // type id -> 32-bit integer
    std::map<uint32_t, uint32_t> ptr_pointee, array_elem, array_len, const_value, location, var_ptr;
    std::map<uint32_t, uint32_t> var_elems;                          // candidate Input variable -> number of vec4 elements (1 for a plain vec4)
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return result;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpTypeFloatOp && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeIntOp && n.len == 4 && w[2] == 32) is_int32[w[1]] = true;
        else if (n.op == OpTypeVectorOp && n.len == 4 && w[3] == 4 && w[2] == f32 && f32) v4 = w[1];
        else if (n.op == OpTypeArrayOp && n.len == 4) { array_elem[w[1]] = w[2]; array_len[w[1]] = w[3]; }
        else if (n.op == OpConstantOp && n.len == 4) const_value[w[2]] = w[3];
        else if (n.op == OpTypePointerOp && n.len == 4 && w[2] == StorageInputC) ptr_pointee[w[1]] = w[3];
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpVariableOp && n.len >= 4 && w[3] == StorageInputC) var_ptr[w[2]] = w[1];
    }
    if (!f32 || !v4) return result;
    for (const auto& [var, ptr] : var_ptr) {
        if (!location.count(var) || !ptr_pointee.count(ptr)) continue;
        const uint32_t t = ptr_pointee[ptr];
        if (t == v4) var_elems[var] = 1;
        else if (array_elem.count(t) && array_elem[t] == v4 && const_value.count(array_len[t]) && const_value[array_len[t]] <= 16) var_elems[var] = const_value[array_len[t]];
    }
    if (var_elems.empty()) return result;
    // use counts per location: [0] bitcast to a 32-bit integer, [1] anything else
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> uses;
    std::map<uint32_t, uint32_t> chain_loc;                          // access chain result -> location
    std::map<uint32_t, uint32_t> load_loc;                           // load result -> location
    std::map<uint32_t, uint32_t> pvar_loc;                           // local variable that holds a loaded attribute -> location
    auto spoil_var = [&](uint32_t var) { for (uint32_t e = 0; e < var_elems[var]; ++e) ++uses[location[var] + e].second; };
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 5 && var_elems.count(w[3])) {
            const uint32_t var = w[3];
            const uint32_t indices = n.len - 4;
            const bool array = var_elems[var] > 1 || indices == 2;
            const uint32_t want = array ? 2 : 1;
            // a computed index reads whichever attribute the shader picks at run time: not counted either way
            if (indices != want || !const_value.count(w[4]) || (want == 2 && !const_value.count(w[5]))) continue;
            const uint32_t elem = array ? const_value[w[4]] : 0;
            if (elem >= var_elems[var]) continue;
            chain_loc[w[2]] = location[var] + elem;
        } else if (n.op == OpLoadOp && n.len >= 4) {
            if (chain_loc.count(w[3])) load_loc[w[2]] = chain_loc[w[3]];
            else if (pvar_loc.count(w[3])) load_loc[w[2]] = pvar_loc[w[3]];          // the value came back out of a local variable
            else if (var_elems.count(w[3])) spoil_var(w[3]);
        } else if (n.op == OpStoreOp && n.len >= 3 && load_loc.count(w[2]) && !chain_loc.count(w[1]) && !var_elems.count(w[1])) {
            auto it = pvar_loc.find(w[1]);                                            // stored into a local variable: later loads of it stand for the attribute
            if (it != pvar_loc.end() && it->second != load_loc[w[2]]) { ++uses[it->second].second; ++uses[load_loc[w[2]]].second; }
            else pvar_loc[w[1]] = load_loc[w[2]];
        }
    }
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpLoadOp || n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) continue;
        if (n.op == OpStoreOp && n.len >= 3 && pvar_loc.count(w[1])) continue;          // the store into a local variable was followed above
        for (uint32_t k = 1; k < n.len; ++k) {
            auto it = load_loc.find(w[k]);
            if (it == load_loc.end()) continue;
            if (n.op == OpBitcastOp && n.len == 4 && k == 3 && is_int32.count(w[1])) ++uses[it->second].first;
            else ++uses[it->second].second;
        }
    }
    for (const auto& [loc, u] : uses)
        if (u.first > 0 && u.second == 0) {
            SpvIntSlot sl;
            sl.location = loc;
            sl.is_signed = false;
            result.push_back(sl);
        }
    return result;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_init_outputs(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t { OpLineOp = 8, OpTypeArrayOp = 28, OpConstantOp = 43, OpConstantCompositeOp = 44, OpStoreOp = 62, OpLabelOp = 248,
                      OpNoLineOp = 317, OpEmitVertexOp = 218, OpEmitStreamVertexOp = 220, DecBuiltIn = 11, DecComponent = 31,
                      ModelVertex = 0, ModelTessEval = 2, ModelGeometry = 3 };
    if (in.size() < 5) return false;
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    uint32_t bound = in[3];
    size_t entry_at = 0, first_function = 0;
    uint32_t entries = 0;
    struct Scalar { bool is_float; uint32_t width; };
    std::map<uint32_t, Scalar> scalars;                                   // OpTypeFloat / OpTypeInt id -> kind, width
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vec_of;             // vector type -> (component type, count)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> array_of;           // array type -> (element type, length constant id)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_of;             // pointer type -> (storage class, pointee)
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> constants;          // (type, value) -> OpConstant id (one-word ones)
    std::map<uint32_t, uint32_t> const_value, location, component;
    std::map<uint32_t, bool> builtin;
    std::vector<std::pair<uint32_t, uint32_t>> output_vars;               // (variable id, pointer type) in declaration order
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPoint && n.len >= 4) { if (!entries++) entry_at = n.at; }
        else if (n.op == OpFunction) { if (!first_function) first_function = n.at; }
        else if (n.op == OpTypeFloat && n.len >= 3) scalars[w[1]] = {true, w[2]};
        else if (n.op == OpTypeInt && n.len == 4) scalars[w[1]] = {false, w[2]};
        else if (n.op == OpTypeVector && n.len == 4) vec_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpTypeArrayOp && n.len == 4) array_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpTypePointer && n.len == 4) ptr_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpConstantOp && n.len == 4) { const_value[w[2]] = w[3]; constants.emplace(std::make_pair(w[1], w[3]), w[2]); }
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecComponent) component[w[1]] = w[3];
        else if (n.op == OpDecorate && n.len >= 3 && w[2] == DecBuiltIn) builtin[w[1]] = true;
        else if (n.op == OpVariable && n.len == 4 && w[3] == StorageOutput && !first_function) output_vars.emplace_back(w[2], w[1]);   // no initializer
    }
    if (entries != 1 || !first_function) return false;
    const uint32_t* ep = &in[entry_at];
    const uint32_t ep_len = in[entry_at] >> 16, model = ep[1], entry_func = ep[2];
    if (model != ModelVertex && model != ModelTessEval && model != ModelGeometry) return false;
    // OpEntryPoint model id name... interface ids: the name is a literal string. Only a variable the entry point lists is stored to (before
    // SPIR-V 1.4 the list must hold every Output variable the entry point uses).
    std::map<uint32_t, bool> in_interface;
    {
        const char* nm = reinterpret_cast<const char*>(&ep[3]);
        size_t chars = 0;
        while (chars < (ep_len - 3) * 4 && nm[chars]) ++chars;
        for (size_t k = 3 + chars / 4 + 1; k < ep_len; ++k) in_interface[ep[k]] = true;
    }

    // The value each output starts with: component 3 is 1, the others 0 (1.0f for a float, 1 for an integer), counted from the variable's
    // Component decoration. An Output array of such vectors gets it in every element. New constants get ids from the bound.
    std::vector<uint32_t> decls;
    auto scalar_const = [&](uint32_t type, uint32_t value) -> uint32_t {
        auto it = constants.find({type, value});
        if (it != constants.end()) return it->second;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpConstantOp, type, id, value});
        constants[{type, value}] = id;
        return id;
    };
    std::map<std::vector<uint32_t>, uint32_t> composites;                 // (type, constituents...) -> OpConstantComposite id
    auto composite_const = [&](uint32_t type, const std::vector<uint32_t>& parts) -> uint32_t {
        std::vector<uint32_t> key{type};
        key.insert(key.end(), parts.begin(), parts.end());
        auto it = composites.find(key);
        if (it != composites.end()) return it->second;
        const uint32_t id = bound++;
        decls.push_back(((3u + static_cast<uint32_t>(parts.size())) << 16) | OpConstantCompositeOp);
        decls.push_back(type);
        decls.push_back(id);
        decls.insert(decls.end(), parts.begin(), parts.end());
        composites[key] = id;
        return id;
    };
    // the start value of a scalar or vector of 32-bit float / int whose first component sits in slot `first`; 0 for any other type
    auto start_value = [&](uint32_t type, uint32_t first) -> uint32_t {
        uint32_t comp = type, count = 1;
        const bool vector = vec_of.count(type) != 0;
        if (vector) { comp = vec_of[type].first; count = vec_of[type].second; }
        auto sc = scalars.find(comp);
        if (sc == scalars.end() || sc->second.width != 32 || count < 1 || count > 4) return 0;
        const uint32_t one = sc->second.is_float ? 0x3f800000u : 1u;
        std::vector<uint32_t> parts;
        for (uint32_t c = 0; c < count; ++c) parts.push_back(scalar_const(comp, first + c == 3 ? one : 0u));
        return vector ? composite_const(type, parts) : parts[0];
    };
    std::vector<uint32_t> stores;
    for (const auto& [var, ptr] : output_vars) {
        if (!location.count(var) || builtin.count(var) || !in_interface.count(var)) continue;
        auto p = ptr_of.find(ptr);
        if (p == ptr_of.end() || p->second.first != StorageOutput) continue;
        const uint32_t type = p->second.second, first = component.count(var) ? component[var] : 0u;
        uint32_t value = 0;
        if (array_of.count(type)) {
            const auto [elem, len_id] = array_of[type];
            if (!const_value.count(len_id) || const_value[len_id] == 0 || const_value[len_id] > 64) continue;
            const uint32_t e = start_value(elem, first);
            if (!e) continue;
            value = composite_const(type, std::vector<uint32_t>(const_value[len_id], e));
        } else {
            value = start_value(type, first);
        }
        if (value) stores.insert(stores.end(), {(3u << 16) | OpStoreOp, var, value});
    }
    if (stores.empty()) return false;

    // the stores open the entry function, behind the leading OpVariable run of its first block
    size_t insert_at = 0;
    for (size_t k = 0; k < insts.size() && !insert_at; ++k) {
        if (insts[k].op != OpFunction || in[insts[k].at + 2] != entry_func) continue;
        size_t j = k + 1;
        while (j < insts.size() && insts[j].op != OpLabelOp && insts[j].op != OpFunction) ++j;
        if (j >= insts.size() || insts[j].op != OpLabelOp) return false;
        ++j;
        while (j < insts.size() && (insts[j].op == OpVariable || insts[j].op == OpLineOp || insts[j].op == OpNoLineOp)) ++j;
        if (j < insts.size()) insert_at = insts[j].at;
    }
    if (!insert_at) return false;

    out.clear();
    out.reserve(in.size() + decls.size() + stores.size() * 4 + 8);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (const Inst& n : insts) {
        if (n.at == first_function) out.insert(out.end(), decls.begin(), decls.end());
        if (n.at == insert_at) out.insert(out.end(), stores.begin(), stores.end());
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        // a geometry shader's outputs are undefined again after every emitted vertex (Vulkan). Maxwell keeps them instead, so a shader that
        // wrote an output once and emitted it twice would read (0,0,0,1) the second time; every GS this game ships rewrites each output
        // before each emit, or returns right after its only one. A shader that relies on it needs Private shadow copies flushed at each emit.
        if (model == ModelGeometry && (n.op == OpEmitVertexOp || n.op == OpEmitStreamVertexOp)) out.insert(out.end(), stores.begin(), stores.end());
    }
    out[3] = bound;
    return true;
}

// ---- integer outputs ----------------------------------------------------------------------------------------------------------
// A pass whose colour attachment is an integer format: Vulkan wants the fragment shader's output to be that integer type, while the
// console's ROP stores whatever bits the shader hands over (the game's shaders build them and write intBitsToFloat of them). Every
// Location output is redeclared as the unsigned integer vector of the same width and each stored value is bitcast, so the image gets
// exactly the bits the shader produced - which is what a logic op (OR, into the light-probe list) then combines.
static thread_local std::string g_out_rewrite_why;
const char* spirv_outputs_to_uint_reason() { return g_out_rewrite_why.c_str(); }

bool spirv_outputs_to_uint(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, const std::vector<SpvIntOutput>* only) {
    // HANDOVER 90: a reason string, so a shader the rewrite refuses can be diagnosed without a debugger.
    g_out_rewrite_why.clear();
    auto fail = [](const char* w) { g_out_rewrite_why = w; return false; };
    enum : uint32_t {
        OpEntryPointOp = 15, OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeVectorOp = 23, OpTypePointerOp = 32, OpFunctionOp = 54,
        OpVariableOp = 59, OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpInBoundsAccessChainOp = 66, OpDecorateOp = 71,
        OpConstantOp = 43, OpBitcastOp = 124, OpImageWriteOp = 99,
        StorageOutputOp = 3, DecorationLocationOp = 30, ModelFragment = 4,
    };
    if (in.size() < 5) return false;
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }
    uint32_t bound = in[3];
    size_t entry_at = 0, first_function = 0;
    uint32_t entries = 0;
    struct ScalarDecl { int kind = 0; uint32_t width = 0; };       // kind: 0 float, 1 uint, 2 sint
    std::map<uint32_t, ScalarDecl> scalars;                         // type -> kind, width
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vecs;         // type -> (component type, count)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptrs;         // type -> (storage class, pointee)
    std::map<uint32_t, size_t> type_at;                             // type -> instruction offset
    std::map<uint32_t, uint32_t> location;                          // variable -> Location
    std::map<uint32_t, uint32_t> var_ptr;                           // variable -> pointer type
    std::map<uint32_t, uint32_t> const_ids;                         // ids of OpConstant values (the component indices)
    std::vector<uint32_t> out_vars;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPointOp) { ++entries; entry_at = n.at; }
        else if (n.op == OpFunctionOp) { if (!first_function) first_function = n.at; }
        else if (n.op == OpTypeIntOp && n.len == 4) { scalars[w[1]] = {w[3] ? 2 : 1, w[2]}; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeFloatOp && n.len >= 3) { scalars[w[1]] = {0, w[2]}; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeVectorOp && n.len == 4) { vecs[w[1]] = {w[2], w[3]}; type_at[w[1]] = n.at; }
        else if (n.op == OpTypePointerOp && n.len == 4) { ptrs[w[1]] = {w[2], w[3]}; type_at[w[1]] = n.at; }
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecorationLocationOp) location[w[1]] = w[3];
        else if (n.op == OpConstantOp && n.len >= 4) const_ids[w[2]] = w[3];
        else if (n.op == OpVariableOp && n.len == 4 && w[3] == StorageOutputOp && !first_function) {
            out_vars.push_back(w[2]);
            var_ptr[w[2]] = w[1];
        }
    }
    if (entries != 1 || !first_function || out_vars.empty()) return false;
    if (in[entry_at + 1] != ModelFragment) return false;

    uint32_t uint_scalar = 0, float_scalar = 0;
    for (const auto& kv : scalars) {
        if (kv.second.width != 32) continue;
        if (kv.second.kind == 0) float_scalar = kv.first;
        else if (kv.second.kind == 1) uint_scalar = kv.first;
    }
    std::vector<uint32_t> decls;
    if (!uint_scalar) {
        uint_scalar = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypeIntOp, uint_scalar, 32, 0});
        scalars[uint_scalar] = {1, 32};
        type_at[uint_scalar] = 0;
    }
    uint32_t int_scalar = 0;
    for (const auto& kv : scalars)
        if (kv.second.width == 32 && kv.second.kind == 2) int_scalar = kv.first;
    auto signed_scalar = [&] {
        if (!int_scalar) {
            int_scalar = bound++;
            decls.insert(decls.end(), {(4u << 16) | OpTypeIntOp, int_scalar, 32, 1});
            scalars[int_scalar] = {2, 32};
        }
        return int_scalar;
    };
    auto uint_vec = [&](uint32_t count, uint32_t scalar = 0) -> uint32_t {
        if (!scalar) scalar = uint_scalar;
        for (const auto& kv : vecs)
            if (kv.second.first == scalar && kv.second.second == count) return kv.first;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypeVectorOp, id, scalar, count});
        vecs[id] = {scalar, count};
        type_at[id] = 0;
        return id;
    };
    auto out_ptr = [&](uint32_t pointee) -> uint32_t {
        for (const auto& kv : ptrs)
            if (kv.second.first == StorageOutputOp && kv.second.second == pointee) return kv.first;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypePointerOp, id, StorageOutputOp, pointee});
        ptrs[id] = {StorageOutputOp, pointee};
        type_at[id] = 0;
        return id;
    };

    std::map<uint32_t, uint32_t> new_var_type;                      // output variable -> new pointer type (vector of integers)
    std::map<uint32_t, uint32_t> new_value_type;                    // output variable -> new integer vector type
    std::map<uint32_t, const SpvIntOutput*> narrow;                 // output variable -> its target (`only`)
    std::map<std::vector<uint32_t>, uint32_t> consts;               // of uint_scalar, or a vector of them
    auto uint_const = [&](const std::vector<uint32_t>& v) -> uint32_t {
        if (auto it = consts.find(v); it != consts.end()) return it->second;
        std::vector<uint32_t> parts;
        for (uint32_t x : v) {
            uint32_t& id = consts[{x}];
            if (!id) {
                id = bound++;
                decls.insert(decls.end(), {(4u << 16) | OpConstantOp, uint_scalar, id, x});
            }
            parts.push_back(id);
        }
        if (v.size() == 1) return parts[0];
        const uint32_t type = uint_vec(static_cast<uint32_t>(v.size())), id = bound++;
        decls.insert(decls.end(), {static_cast<uint32_t>(3 + v.size()) << 16 | 44u, type, id});      // OpConstantComposite
        decls.insert(decls.end(), parts.begin(), parts.end());
        return consts[v] = id;
    };
    for (uint32_t var : out_vars) {
        if (!location.count(var)) continue;
        const SpvIntOutput* to = nullptr;
        if (only) {
            for (const SpvIntOutput& o : *only)
                if (o.location == location[var]) to = &o;
            if (!to) continue;
        }
        auto p = ptrs.find(var_ptr[var]);
        if (p == ptrs.end() || p->second.first != StorageOutputOp) return fail("output variable without a pointer type");
        auto v = vecs.find(p->second.second);
        if (v == vecs.end()) return fail("scalar or array output");
        auto sc = scalars.find(v->second.first);
        if (sc == scalars.end() || sc->second.kind != 0 || sc->second.width != 32) return fail("output component is not f32");
        const uint32_t n = v->second.second;
        if (n < 1 || n > 4) return fail("output vector width");
        new_value_type[var] = uint_vec(n, to && to->is_signed ? signed_scalar() : 0);
        if (to) narrow[var] = to;
        new_var_type[var] = out_ptr(new_value_type[var]);
    }
    if (new_var_type.empty()) return fail("no output variable with a Location");

    // Component writes go through an access chain per component (spirv-cross prints them as out.x = ...). A chain this patch rewrites
    // must only ever be a store target: a load through it would hand integer bits to the shader's float math.
    std::map<uint32_t, uint32_t> chain_var;                         // chain result -> output variable
    std::map<uint32_t, uint32_t> chain_comp;                        // chain result -> component
    std::map<size_t, uint32_t> chain_type;                          // chain instruction at -> its new pointer type
    for (const Inst& n : insts) {
        if (n.op != OpAccessChainOp && n.op != OpInBoundsAccessChainOp) continue;
        if (n.len != 5) continue;
        const uint32_t var = in[n.at + 3];
        if (!new_value_type.count(var)) continue;
        if (!const_ids.count(in[n.at + 4])) return fail("access chain index is not a constant");
        chain_var[in[n.at + 2]] = var;
        chain_comp[in[n.at + 2]] = const_ids[in[n.at + 4]];
        chain_type[n.at] = out_ptr(vecs[new_value_type[var]].first);
    }
    if (chain_var.empty() && new_var_type.empty()) return fail("no component chain");

    std::vector<std::pair<size_t, std::vector<uint32_t>>> inserts;  // words to put in front of the instruction at
    std::map<size_t, uint32_t> store_value;                         // store at -> the bitcast that replaces its object
    std::map<size_t, uint32_t> var_type_patch;                      // OpVariable at -> new pointer type
    // A shader that reads back what it wrote (read-modify-write, e.g. the light-probe list's writers) loads through the chain.
    // That is fine: the load then produces the target's integer type and gets a bitcast back to the shader's float type, so the
    // shader's own arithmetic sees the same bits. Anything else a chain is used for (a function argument, a copy) still refuses
    // the variant, because then the pointer would escape into code this patch cannot retype.
    std::map<uint32_t, uint32_t> load_bc;                           // load result id -> the bitcast that replaces it
    std::map<uint32_t, uint32_t> load_ty;                           // load result id -> its float type
    std::map<uint32_t, uint32_t> load_int;                          // load result id -> the integer type it has now
    // Where the target has fewer bits (`only`) the output is cut to them, but on the console the shader still reads the whole register: what
    // it reads back is kept in variables of its own.
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> kept;         // output variable, component -> the variable
    std::map<size_t, uint32_t> load_kept;                           // load at -> the variable it reads instead
    std::vector<uint32_t> private_vars;
    const auto private_var = [&](uint32_t type) {
        enum : uint32_t { Private = 6 };
        uint32_t ptr = 0;
        for (const auto& kv : ptrs)
            if (kv.second.first == Private && kv.second.second == type) ptr = kv.first;
        if (!ptr) {
            ptr = bound++;
            private_vars.insert(private_vars.end(), {(4u << 16) | OpTypePointerOp, ptr, Private, type});
            ptrs[ptr] = {Private, type};
        }
        const uint32_t id = bound++;
        private_vars.insert(private_vars.end(), {(4u << 16) | OpVariableOp, ptr, id, Private});
        return id;
    };
    // Only instructions whose operands are all ids can carry the pointer, and only inside a function body: the type and
    // decoration sections hold literals that collide with chain ids (an OpMemberDecorate Offset of 192 read as id 192 is how
    // the first version of this scan refused 14 shaders that were fine).
    enum : uint32_t { OpFunctionCallOp = 57, OpCopyMemoryOp = 63, OpCopyMemorySizedOp = 64, OpSelectOp = 169, OpPhiOp = 245 };
    for (const Inst& n : insts) {
        if (n.at < first_function) continue;
        if (n.op != OpStoreOp && n.op != OpLoadOp && n.op != OpFunctionCallOp && n.op != OpCopyMemoryOp &&
            n.op != OpCopyMemorySizedOp && n.op != OpSelectOp && n.op != OpPhiOp) continue;
        const uint32_t* w = &in[n.at];
        if (n.op == OpLoadOp && new_value_type.count(w[3])) return fail("an output is read as a whole");
        for (uint32_t k = 1; k < n.len; ++k) {
            if (!chain_var.count(w[k])) continue;
            if (n.op == OpStoreOp && k == 1) continue;              // the store target
            if (n.op == OpLoadOp && k == 3 && n.len == 4 && narrow.count(chain_var[w[k]])) {
                uint32_t& id = kept[{chain_var[w[k]], chain_comp[w[k]]}];
                if (!id) id = private_var(w[1]);
                load_kept[n.at] = id;
                continue;
            }
            if (n.op == OpLoadOp && k == 3 && n.len == 4) {         // a read through the chain
                load_bc[w[2]] = bound++;
                load_ty[w[2]] = w[1];
                load_int[w[2]] = vecs[new_value_type[chain_var[w[k]]]].first;
                continue;
            }
            return fail("an output access chain escapes into code this patch cannot retype");
        }
    }
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpVariableOp && n.len == 4 && new_var_type.count(w[2])) var_type_patch[n.at] = new_var_type[w[2]];
        if (n.op != OpStoreOp || n.len < 3) continue;
        uint32_t type = 0;
        auto c = chain_var.find(w[1]);
        if (c != chain_var.end()) type = uint_scalar;               // one component
        else if (new_value_type.count(w[1])) type = new_value_type[w[1]];
        else continue;
        uint32_t tmp = bound++;
        std::vector<uint32_t> code = {(4u << 16) | OpBitcastOp, type, tmp, w[2]};
        const uint32_t var = c != chain_var.end() ? c->second : w[1];
        for (const auto& [of, id] : kept) {
            if (of.first != var) continue;
            uint32_t value = w[2];
            if (c == chain_var.end()) {
                value = bound++;                                    // OpCompositeExtract
                code.insert(code.end(), {(5u << 16) | 81u, vecs[ptrs[var_ptr[var]].second].first, value, w[2], of.second});
            } else if (chain_comp[w[1]] != of.second) {
                continue;
            }
            code.insert(code.end(), {(3u << 16) | OpStoreOp, id, value});
        }
        if (auto nv = narrow.find(var); nv != narrow.end()) {
            const SpvIntOutput& o = *nv->second;
            std::vector<uint32_t> comps;                            // the components stored
            if (c != chain_var.end()) comps.push_back(chain_comp[w[1]]);
            else for (uint32_t k = 0; k < vecs[new_value_type[var]].second; ++k) comps.push_back(k);
            const uint32_t utype = comps.size() == 1 ? uint_scalar : uint_vec(static_cast<uint32_t>(comps.size()));
            code[1] = utype;
            std::vector<uint32_t> mask;
            bool cut = false;
            for (uint32_t k : comps) {
                const uint32_t b = k < 4 ? o.bits[k] : 32;
                mask.push_back(b && b < 32 ? (1u << b) - 1u : ~0u);
                cut |= b && b < 32;
            }
            if (cut && o.is_signed) {                               // up and back down again, each component by its own number of bits
                std::vector<uint32_t> shift;
                for (uint32_t k : comps) shift.push_back(k < 4 && o.bits[k] && o.bits[k] < 32 ? 32u - o.bits[k] : 0u);
                const uint32_t by = uint_const(shift), up = bound++, id = bound++;
                code.insert(code.end(), {(5u << 16) | 196u, utype, up, tmp, by, (5u << 16) | 195u, utype, id, up, by});      // OpShiftLeftLogical, OpShiftRightArithmetic
                tmp = id;
            } else if (cut) {                                       // OpBitwiseAnd
                const uint32_t id = bound++;
                code.insert(code.end(), {(5u << 16) | 199u, utype, id, tmp, uint_const(mask)});
                tmp = id;
            }
            if (o.is_signed) {
                const uint32_t id = bound++;
                code.insert(code.end(), {(4u << 16) | OpBitcastOp, comps.size() == 1 ? signed_scalar() : new_value_type[var], id, tmp});
                tmp = id;
            }
        }
        inserts.emplace_back(n.at, std::move(code));
        store_value[n.at] = tmp;
    }
    if (store_value.empty()) return fail("no store to rewrite");
    std::sort(inserts.begin(), inserts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<uint32_t> moved_vars;
    for (const Inst& n : insts) {
        auto vt = var_type_patch.find(n.at);
        if (vt == var_type_patch.end()) continue;
        moved_vars.push_back(in[n.at]);
        moved_vars.push_back(vt->second);
        moved_vars.push_back(in[n.at + 2]);
        moved_vars.push_back(in[n.at + 3]);
    }
    (void)type_at;
    out.clear();
    out.reserve(in.size() + decls.size() + inserts.size() * 4 + 8);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    size_t next_insert = 0;
    for (const Inst& n : insts) {
        if (n.at == first_function) {
            out.insert(out.end(), decls.begin(), decls.end());
            out.insert(out.end(), moved_vars.begin(), moved_vars.end());
            out.insert(out.end(), private_vars.begin(), private_vars.end());
        }
        if (var_type_patch.count(n.at)) continue;
        while (next_insert < inserts.size() && inserts[next_insert].first == n.at) {
            out.insert(out.end(), inserts[next_insert].second.begin(), inserts[next_insert].second.end());
            ++next_insert;
        }
        const size_t at = out.size();
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.at == entry_at && in[1] >= 0x00010400u && !kept.empty()) {      // from 1.4 on the entry point names every variable
            for (const auto& [of, id] : kept) out.push_back(id);
            out[at] = static_cast<uint32_t>(out.size() - at) << 16 | n.op;
        }
        if (auto lk = load_kept.find(n.at); lk != load_kept.end()) out[at + 3] = lk->second;
        auto ct = chain_type.find(n.at);
        if (ct != chain_type.end()) out[at + 1] = ct->second;
        auto sv = store_value.find(n.at);
        if (sv != store_value.end() && n.len > 2) out[at + 2] = sv->second;
        // a load through a rewritten chain yields the integer type; every user goes through the bitcast that follows it
        if (!load_bc.empty()) {
            const bool has_result = !(n.op == OpStoreOp || n.op == OpImageWriteOp || (n.op >= 246 && n.op <= 255));
            for (uint32_t k = 1; k < n.len; ++k) {
                if (has_result && k == 2) continue;                 // the instruction's own result id
                auto b = load_bc.find(out[at + k]);
                if (b != load_bc.end()) out[at + k] = b->second;
            }
            auto lb = load_ty.find(in[n.at + 2]);
            if (n.op == OpLoadOp && lb != load_ty.end()) {
                out.insert(out.end(), {(4u << 16) | OpBitcastOp, lb->second, load_bc[in[n.at + 2]], in[n.at + 2]});
                out[at + 1] = load_int[in[n.at + 2]];               // the load itself now yields the integer
            }
        }
    }
    (void)float_scalar;
    out[3] = bound;
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

// ---- early fragment tests -------------------------------------------------------------------------------------------------------
// A fragment shader that writes a storage image has a side effect, so a driver may run it for fragments that the depth or stencil test
// then rejects (late tests). The console does not: NVN's ROP tests first, so a rejected fragment leaves no trace. The light-probe list
// depends on that - its OR shaders register the tile in t51 and write the index in the same branch, and a registration that comes from a
// fragment the depth test rejects fills the per-tile slot with nothing (HANDOVER 42.21: the black rectangle). EarlyFragmentTests makes
// the tests run before the fragment shader, which is the console's order.
bool spirv_add_early_fragment_tests(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, bool amd, bool only_light_list, bool asked) {
    enum : uint32_t {
        OpExtensionOp = 10, OpEntryPointOp = 15, OpExecutionModeOp = 16, OpCapabilityOp = 17, OpDecorateOp = 71,
        OpImageTexelPointerOp = 60, OpImageWriteOp = 99, OpBitCountOp = 205, OpAtomicOrOp = 241,
        OpKillOp = 252, OpTerminateInvocationOp = 4416, OpDemoteToHelperInvocationOp = 5380,
        ModelFragment = 4, ExecutionModeEarlyFragmentTests = 9, ExecutionModeDepthReplacing = 10, DecorationBuiltIn = 11, BuiltInFragDepth = 22,
        ExecutionModeEarlyAndLateFragmentTestsAMD = 5017,
    };
    if (in.size() < 5) return false;
    bool fragment = false, image_write = false, has_texel_ptr = false, has_atomic_or = false, has_bitcount = false;
    bool writes_depth = false, has_discard = false, already = false, has_amd_ext = false;
    uint32_t main_id = 0;
    size_t entry_at = 0, after_caps = 5;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffff;
        if (!len || i + len > in.size()) return false;
        if (op == OpCapabilityOp) after_caps = i + len;
        if (op == OpExtensionOp) {
            std::string s;
            for (uint32_t k = i + 1; k < i + len; ++k) {
                const char* c = reinterpret_cast<const char*>(&in[k]);
                for (int b = 0; b < 4; ++b) { if (c[b]) s.push_back(c[b]); else b = 4; }
            }
            if (s == "SPV_AMD_shader_early_and_late_fragment_tests") has_amd_ext = true;
        }
        if (op == OpEntryPointOp && in[i + 1] == ModelFragment) { fragment = true; main_id = in[i + 2]; entry_at = i; }
        if (op == OpImageTexelPointerOp) { image_write = true; has_texel_ptr = true; }
        if (op == OpImageWriteOp) image_write = true;
        if (op == OpAtomicOrOp) has_atomic_or = true;
        if (op == OpBitCountOp) has_bitcount = true;
        if (op == OpKillOp || op == OpTerminateInvocationOp || op == OpDemoteToHelperInvocationOp) has_discard = true;
        if (op == OpExecutionModeOp && main_id && in[i + 1] == main_id &&
            (in[i + 2] == ExecutionModeEarlyFragmentTests || in[i + 2] == ExecutionModeEarlyAndLateFragmentTestsAMD || in[i + 2] == ExecutionModeDepthReplacing))
            already = true;
        if (op == OpDecorateOp && len >= 4 && in[i + 2] == DecorationBuiltIn && in[i + 3] == BuiltInFragDepth) writes_depth = true;
        i += len;
    }
    const bool is_light_list = has_texel_ptr && has_atomic_or && has_bitcount;
    if (!fragment || (!image_write && !asked) || writes_depth || already || !entry_at) return false;
    if (only_light_list) {
        if (!is_light_list) return false;
    } else if (has_discard && !is_light_list && !asked) {
        return false;
    }
    // AMD's mode also wants the extension declared: a null-terminated literal, padded to whole words, after the capabilities
    std::vector<uint32_t> ext;
    if (amd && !has_amd_ext) {
        static const char kNm[] = "SPV_AMD_shader_early_and_late_fragment_tests";
        const size_t bytes = sizeof kNm;                       // includes the terminator
        const size_t words = (bytes + 3) / 4;
        std::vector<char> lit(words * 4, 0);
        std::memcpy(lit.data(), kNm, sizeof kNm);
        ext.reserve(words + 1);
        ext.push_back(static_cast<uint32_t>(((words + 1) << 16) | OpExtensionOp));
        for (size_t k = 0; k < words; ++k) {
            uint32_t v;
            std::memcpy(&v, lit.data() + k * 4, 4);
            ext.push_back(v);
        }
    }
    const uint32_t mode = amd ? ExecutionModeEarlyAndLateFragmentTestsAMD : ExecutionModeEarlyFragmentTests;
    const size_t len = in[entry_at] >> 16;
    out.clear();
    out.reserve(in.size() + ext.size() + 3);
    if (!ext.empty()) {
        out.insert(out.end(), in.begin(), in.begin() + static_cast<std::ptrdiff_t>(after_caps));
        out.insert(out.end(), ext.begin(), ext.end());
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(after_caps), in.begin() + static_cast<std::ptrdiff_t>(entry_at + len));
    } else {
        out.insert(out.end(), in.begin(), in.begin() + static_cast<std::ptrdiff_t>(entry_at + len));
    }
    out.insert(out.end(), {static_cast<uint32_t>((3u << 16) | OpExecutionModeOp), main_id, mode});
    out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(entry_at + len), in.end());
    return true;
}

bool spirv_uint_samplers(const std::vector<uint32_t>& in, const std::vector<SpvSamplerSlot>& slots, std::vector<uint32_t>& out) {
    if (slots.empty() || in.size() < 5) return false;
    enum : uint32_t {
        OpTypeImageOp = 25, OpTypeSampledImageOp = 27, OpCopyObjectOp = 83, OpSampledImageOp = 86, OpImageOp = 100,
        OpLoadOp = 61, OpStoreOp = 62, OpCopyMemoryOp = 63, OpCopyMemorySizedOp = 64, OpImageWriteOp = 99,
        OpBitcastOp = 124, DecorationBindingOp = 33, DecorationDescriptorSetOp = 34, StorageUniformConstant = 0,
    };
    auto is_sample_op = [](uint32_t op) { return (op >= 87 && op <= 98) || (op >= 305 && op <= 314); };
    std::vector<Inst> insts;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }

    uint32_t bound = in[3];
    size_t first_function = 0, first_img_at = 0, u32_at = 0;
    std::map<uint32_t, uint32_t> sets, bindings;
    std::map<uint32_t, size_t> img_at, simg_at, ptr_at, var_at;
    std::map<uint32_t, uint32_t> simg_to_img;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptrs;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vecs;
    std::map<uint32_t, uint32_t> var_ptr;
    uint32_t f32 = 0, u32 = 0, v4u = 0;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!first_function && n.op == OpFunction) first_function = n.at;
        else if (n.op == OpDecorate && n.len >= 4) {
            if (w[2] == DecorationDescriptorSetOp) sets[w[1]] = w[3];
            else if (w[2] == DecorationBindingOp) bindings[w[1]] = w[3];
        } else if (n.op == OpTypeFloat && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeInt && n.len == 4 && w[2] == 32 && w[3] == 0) {
            u32 = w[1];
            u32_at = n.at;
        } else if (n.op == OpTypeVector && n.len == 4) vecs[w[1]] = {w[2], w[3]};
        else if (n.op == OpTypeImageOp && n.len >= 9) {
            img_at[w[1]] = n.at;
            if (!first_img_at) first_img_at = n.at;
        } else if (n.op == OpTypeSampledImageOp && n.len == 3) {
            simg_to_img[w[1]] = w[2];
            simg_at[w[1]] = n.at;
        } else if (n.op == OpTypePointer && n.len == 4) {
            ptrs[w[1]] = {w[2], w[3]};
            ptr_at[w[1]] = n.at;
        } else if (n.op == OpVariable && n.len >= 4 && w[3] == StorageUniformConstant && !first_function) {
            var_ptr[w[2]] = w[1];
            var_at[w[2]] = n.at;
        }
    }
    if (!first_function || !first_img_at || !f32) return false;
    if (u32) {
        for (const auto& kv : vecs)
            if (kv.second.first == u32 && kv.second.second == 4) { v4u = kv.first; break; }
    }

    auto wanted_slot = [&](uint32_t vid) {
        auto bs = bindings.find(vid);
        if (bs == bindings.end()) return false;
        const uint32_t s = sets.count(vid) ? sets[vid] : 0;
        for (const SpvSamplerSlot& sl : slots)
            if (sl.set == s && sl.binding == bs->second) return true;
        return false;
    };

    std::map<size_t, std::vector<uint32_t>> after_type_decls;
    std::vector<uint32_t> pre_types;
    if (!u32) {
        u32 = bound++;
        pre_types.insert(pre_types.end(), {(4u << 16) | OpTypeInt, u32, 32u, 0u});
        u32_at = first_img_at;
    }
    if (!v4u) {
        v4u = bound++;
        if (u32_at > first_img_at) {
            auto& ins = after_type_decls[u32_at];
            ins.insert(ins.end(), {(4u << 16) | OpTypeVector, v4u, u32, 4u});
        } else {
            pre_types.insert(pre_types.end(), {(4u << 16) | OpTypeVector, v4u, u32, 4u});
        }
        vecs[v4u] = {u32, 4u};
    }

    std::map<std::vector<uint32_t>, std::pair<uint32_t, size_t>> created_images;
    std::map<uint32_t, std::pair<uint32_t, size_t>> created_simgs;
    std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, size_t>> created_ptrs;
    std::map<uint32_t, uint32_t> var_new_ptr, var_load_ty, var_img_ty;
    std::set<uint32_t> relocated_vars;

    for (const auto& kv : var_ptr) {
        const uint32_t vid = kv.first;
        if (!wanted_slot(vid)) continue;
        auto pit = ptrs.find(kv.second);
        if (pit == ptrs.end()) continue;
        const uint32_t storage = pit->second.first, pointee = pit->second.second;
        bool sampled = false;
        uint32_t old_img = 0;
        if (simg_to_img.count(pointee)) { sampled = true; old_img = simg_to_img[pointee]; }
        else if (img_at.count(pointee)) { old_img = pointee; }
        else continue;
        const size_t iat = img_at[old_img];
        const uint32_t ilen = in[iat] >> 16;
        if (in[iat + 2] != f32) continue;   // already integer or non-float

        const std::vector<uint32_t> tail(in.begin() + static_cast<std::ptrdiff_t>(iat + 3),
                                         in.begin() + static_cast<std::ptrdiff_t>(iat + ilen));
        uint32_t new_img = 0;
        size_t img_def_at = std::max(iat, u32_at);
        if (auto ci = created_images.find(tail); ci != created_images.end()) {
            new_img = ci->second.first;
            img_def_at = ci->second.second;
        } else {
            for (const auto& ex : img_at) {
                const uint32_t ex_len = in[ex.second] >> 16;
                if (in[ex.second + 2] == u32 && ex_len == ilen &&
                    std::equal(in.begin() + static_cast<std::ptrdiff_t>(ex.second + 3),
                               in.begin() + static_cast<std::ptrdiff_t>(ex.second + ex_len), tail.begin())) {
                    new_img = ex.first;
                    img_def_at = ex.second;
                    break;
                }
            }
            if (!new_img) {
                new_img = bound++;
                auto& ins = after_type_decls[img_def_at];
                ins.push_back((ilen << 16) | OpTypeImageOp);
                ins.push_back(new_img);
                ins.push_back(u32);
                ins.insert(ins.end(), tail.begin(), tail.end());
                created_images[tail] = {new_img, img_def_at};
            }
        }

        uint32_t new_pointee = new_img;
        size_t pointee_def_at = img_def_at;
        if (sampled) {
            uint32_t new_simg = 0;
            if (auto cs = created_simgs.find(new_img); cs != created_simgs.end()) {
                new_simg = cs->second.first;
                pointee_def_at = cs->second.second;
            } else {
                for (const auto& ex : simg_to_img) {
                    if (ex.second == new_img) {
                        new_simg = ex.first;
                        pointee_def_at = std::max(pointee_def_at, simg_at[ex.first]);
                        break;
                    }
                }
                if (!new_simg) {
                    new_simg = bound++;
                    auto& ins = after_type_decls[pointee_def_at];
                    ins.insert(ins.end(), {(3u << 16) | OpTypeSampledImageOp, new_simg, new_img});
                    created_simgs[new_img] = {new_simg, pointee_def_at};
                }
            }
            new_pointee = new_simg;
        }

        uint32_t new_ptr = 0;
        size_t ptr_def_at = pointee_def_at;
        const std::pair<uint32_t, uint32_t> pk = {storage, new_pointee};
        if (auto cp = created_ptrs.find(pk); cp != created_ptrs.end()) {
            new_ptr = cp->second.first;
            ptr_def_at = cp->second.second;
        } else {
            for (const auto& ex : ptrs) {
                if (ex.second == pk) {
                    new_ptr = ex.first;
                    ptr_def_at = std::max(ptr_def_at, ptr_at[ex.first]);
                    break;
                }
            }
            if (!new_ptr) {
                new_ptr = bound++;
                auto& ins = after_type_decls[ptr_def_at];
                ins.insert(ins.end(), {(4u << 16) | OpTypePointer, new_ptr, storage, new_pointee});
                created_ptrs[pk] = {new_ptr, ptr_def_at};
            }
        }
        var_new_ptr[vid] = new_ptr;
        var_load_ty[vid] = new_pointee;
        var_img_ty[vid] = new_img;
        const size_t vat = var_at[vid];
        if (vat <= ptr_def_at) {
            relocated_vars.insert(vid);
            const uint32_t vlen = in[vat] >> 16;
            auto& ins = after_type_decls[ptr_def_at];
            ins.push_back(in[vat]);
            ins.push_back(new_ptr);
            ins.insert(ins.end(),
                       in.begin() + static_cast<std::ptrdiff_t>(vat + 2),
                       in.begin() + static_cast<std::ptrdiff_t>(vat + vlen));
        }
    }
    if (var_new_ptr.empty()) return false;

    std::map<uint32_t, uint32_t> target_ssa;   // SSA value id -> variable id
    std::map<size_t, uint32_t> op_retype;      // inst.at -> new result type id
    struct BitcastAfter { uint32_t back_type, old_res, new_res; };
    std::map<size_t, BitcastAfter> bc_after;
    std::map<uint32_t, uint32_t> remap;

    for (const Inst& n : insts) {
        if (n.at < first_function || n.len < 4) continue;
        const uint32_t* w = &in[n.at];
        if (n.op == OpLoadOp && var_load_ty.count(w[3])) {
            target_ssa[w[2]] = w[3];
            op_retype[n.at] = var_load_ty[w[3]];
        } else if (n.op == OpCopyObjectOp && target_ssa.count(w[3])) {
            const uint32_t vid = target_ssa[w[3]];
            target_ssa[w[2]] = vid;
            op_retype[n.at] = var_load_ty[vid];
        } else if (n.op == OpSampledImageOp && target_ssa.count(w[3])) {
            const uint32_t vid = target_ssa[w[3]];
            target_ssa[w[2]] = vid;
            op_retype[n.at] = var_load_ty[vid];
        } else if (n.op == OpImageOp && target_ssa.count(w[3])) {
            const uint32_t vid = target_ssa[w[3]];
            target_ssa[w[2]] = vid;
            op_retype[n.at] = var_img_ty[vid];
        } else if (is_sample_op(n.op) && target_ssa.count(w[3])) {
            const uint32_t res_ty = w[1];
            uint32_t u_res_ty = 0;
            if (res_ty == f32) u_res_ty = u32;
            else if (auto vit = vecs.find(res_ty); vit != vecs.end() && vit->second.first == f32 && vit->second.second == 4) u_res_ty = v4u;
            if (!u_res_ty) continue;
            op_retype[n.at] = u_res_ty;
            const uint32_t bc_id = bound++;
            bc_after[n.at] = {res_ty, w[2], bc_id};
            remap[w[2]] = bc_id;
        }
    }
    if (bc_after.empty()) return false;

    out.clear();
    out.reserve(in.size() + pre_types.size() + bc_after.size() * 4 + 32);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    out[3] = bound;

    for (const Inst& n : insts) {
        if (n.at == first_img_at && !pre_types.empty()) out.insert(out.end(), pre_types.begin(), pre_types.end());
        if (n.op == OpVariable && n.len >= 4 && relocated_vars.count(in[n.at + 2])) {
            if (auto dt = after_type_decls.find(n.at); dt != after_type_decls.end()) {
                out.insert(out.end(), dt->second.begin(), dt->second.end());
            }
            continue;
        }
        const size_t at = out.size();
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.op == OpVariable && n.len >= 4) {
            if (auto vt = var_new_ptr.find(in[n.at + 2]); vt != var_new_ptr.end()) out[at + 1] = vt->second;
        }
        if (auto rt = op_retype.find(n.at); rt != op_retype.end()) out[at + 1] = rt->second;
        if (n.at >= first_function && !remap.empty()) {
            const bool no_res = (n.op == OpStoreOp || n.op == OpCopyMemoryOp || n.op == OpCopyMemorySizedOp ||
                                 n.op == OpImageWriteOp || (n.op >= 218 && n.op <= 225) || (n.op >= 246 && n.op <= 255) || n.op == 4416);
            const uint32_t first_op = no_res ? 1u : 3u;
            for (uint32_t k = first_op; k < n.len; ++k) {
                if (auto r = remap.find(out[at + k]); r != remap.end()) out[at + k] = r->second;
            }
        }
        if (auto dt = after_type_decls.find(n.at); dt != after_type_decls.end()) {
            out.insert(out.end(), dt->second.begin(), dt->second.end());
        }
        if (auto ba = bc_after.find(n.at); ba != bc_after.end()) {
            out.insert(out.end(), {(4u << 16) | OpBitcastOp, ba->second.back_type, ba->second.new_res, ba->second.old_res});
        }
    }
    return true;
}

// ---- fragment storage-image atomic coordinate scaling (issue #94) ---------------------------------------------------------------
// Ryujinx divides gl_FragCoord.xy by support_buffer.render_scale[0] so guest pixel math stays in 1x coordinates, which leaves
// OpImageTexelPointer coordinates unscaled (1x) and forces the runtime to drop the storage image + every render target in the
// same pass (and every pass sharing its depth buffer) back to 1x. When a fragment shader only indexes a 2D non-arrayed non-MS
// storage image via OpImageTexelPointer with an ivec2/uvec2 constructed from scalars (e.g. XC2's light-list mask shaders),
// replacing the OpImageTexelPointer coordinate with raw ivec2(gl_FragCoord.xy) keeps the storage image 1:1 with the scaled
// render targets at every scale (and is bit-identical at scale 1.0).
namespace {

struct FragAtomicPlan {
    bool ok = false;
    uint32_t frag_var = 0;
    uint32_t f32_ty = 0;
    uint32_t v4f_ty = 0;
    size_t v4f_end = 0;
    uint32_t v2f_ty = 0;
    struct Site {
        size_t at = 0;
        uint32_t coord_ty = 0;
        bool is_unsigned = false;
    };
    std::vector<Site> sites;
};

FragAtomicPlan analyze_frag_image_atomic(const std::vector<uint32_t>& in) {
    FragAtomicPlan plan;
    enum : uint32_t {
        OpEntryPointOp = 15, OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeVectorOp = 23, OpTypeImageOp = 25,
        OpTypePointerOp = 32, OpVariableOp = 59, OpImageTexelPointerOp = 60, OpDecorateOp = 71,
        OpCompositeConstructOp = 80, OpImageWriteOp = 99, OpFDivOp = 136,
        ModelFragment = 4, StorageClassInput = 1, DecorationBuiltIn = 11, BuiltInFragCoord = 15,
    };
    if (in.size() < 5) return plan;
    bool is_fragment = false, has_fdiv = false;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> int_ty;          // id -> (width, signedness)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vec_ty;          // id -> (comp_ty, count)
    std::map<uint32_t, bool> img2d_ty;                                 // id -> 2D non-arrayed non-MS
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_ty;          // id -> (storage_class, pointee)
    std::map<uint32_t, uint32_t> var_ty;                               // var_id -> ptr_type
    std::map<uint32_t, uint32_t> composite2_ty;                        // res_id -> vec2 type
    uint32_t frag_var = 0;
    size_t v4f_end = 0;

    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffff;
        if (!len || i + len > in.size()) return plan;
        if (op == OpEntryPointOp && len >= 3 && in[i + 1] == ModelFragment) is_fragment = true;
        else if (op == OpImageWriteOp) return plan;   // do not touch shaders with explicit OpImageWrite
        else if (op == OpFDivOp) has_fdiv = true;
        else if (op == OpDecorateOp && len >= 4 && in[i + 2] == DecorationBuiltIn && in[i + 3] == BuiltInFragCoord)
            frag_var = in[i + 1];
        else if (op == OpTypeIntOp && len >= 4) int_ty[in[i + 1]] = {in[i + 2], in[i + 3]};
        else if (op == OpTypeFloatOp && len >= 3 && in[i + 2] == 32) plan.f32_ty = in[i + 1];
        else if (op == OpTypeVectorOp && len >= 4) {
            vec_ty[in[i + 1]] = {in[i + 2], in[i + 3]};
            if (plan.f32_ty && in[i + 2] == plan.f32_ty) {
                if (in[i + 3] == 4) { plan.v4f_ty = in[i + 1]; v4f_end = i + len; }
                else if (in[i + 3] == 2) plan.v2f_ty = in[i + 1];
            }
        } else if (op == OpTypeImageOp && len >= 9) {
            img2d_ty[in[i + 1]] = (in[i + 3] == 1 && in[i + 5] == 0 && in[i + 6] == 0);   // Dim2D, !Arrayed, !MS
        } else if (op == OpTypePointerOp && len >= 4) {
            ptr_ty[in[i + 1]] = {in[i + 2], in[i + 3]};
        } else if (op == OpVariableOp && len >= 4) {
            var_ty[in[i + 2]] = in[i + 1];
        } else if (op == OpCompositeConstructOp && len == 5) {
            composite2_ty[in[i + 2]] = in[i + 1];
        } else if (op == OpImageTexelPointerOp && len == 6) {
            const uint32_t img_var = in[i + 3], coord = in[i + 4];
            auto iv = var_ty.find(img_var);
            if (iv == var_ty.end()) return plan;
            auto ip = ptr_ty.find(iv->second);
            if (ip == ptr_ty.end()) return plan;
            auto it = img2d_ty.find(ip->second.second);
            if (it == img2d_ty.end() || !it->second) return plan;
            auto ct = composite2_ty.find(coord);
            if (ct == composite2_ty.end()) return plan;
            auto vt = vec_ty.find(ct->second);
            if (vt == vec_ty.end() || vt->second.second != 2) return plan;
            auto nt = int_ty.find(vt->second.first);
            if (nt == int_ty.end() || nt->second.first != 32) return plan;
            plan.sites.push_back({i, ct->second, nt->second.second == 0});
        }
        i += len;
    }
    if (!is_fragment || !has_fdiv || !frag_var || !plan.f32_ty || !plan.v4f_ty || plan.sites.empty()) return plan;
    auto fv = var_ty.find(frag_var);
    if (fv == var_ty.end()) return plan;
    auto fp = ptr_ty.find(fv->second);
    if (fp == ptr_ty.end() || fp->second.first != StorageClassInput || fp->second.second != plan.v4f_ty) return plan;
    plan.frag_var = frag_var;
    plan.v4f_end = v4f_end;
    plan.ok = true;
    return plan;
}

}  // namespace

bool spirv_can_scale_frag_image_atomic(const std::vector<uint32_t>& in) {
    return analyze_frag_image_atomic(in).ok;
}

bool spirv_scale_frag_image_atomic(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    const FragAtomicPlan plan = analyze_frag_image_atomic(in);
    if (!plan.ok) return false;
    enum : uint32_t {
        OpTypeVectorOp = 23, OpImageTexelPointerOp = 60, OpLoadOp = 61, OpVectorShuffleOp = 79,
        OpConvertFToUOp = 109, OpConvertFToSOp = 110,
    };
    uint32_t bound = in[3];
    uint32_t v2f_ty = plan.v2f_ty;
    const bool need_v2f = (v2f_ty == 0);
    if (need_v2f) v2f_ty = bound++;

    std::map<size_t, FragAtomicPlan::Site> site_map;
    for (const FragAtomicPlan::Site& s : plan.sites) site_map[s.at] = s;

    out.clear();
    out.reserve(in.size() + (need_v2f ? 4 : 0) + plan.sites.size() * 15);
    out.insert(out.end(), in.begin(), in.begin() + 5);

    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) { out.clear(); return false; }
        auto sit = site_map.find(i);
        if (sit != site_map.end()) {
            const uint32_t id_fc = bound++;
            const uint32_t id_xy = bound++;
            const uint32_t id_ixy = bound++;
            const uint32_t cvt_op = sit->second.is_unsigned ? OpConvertFToUOp : OpConvertFToSOp;
            out.insert(out.end(), {(4u << 16) | OpLoadOp, plan.v4f_ty, id_fc, plan.frag_var});
            out.insert(out.end(), {(7u << 16) | OpVectorShuffleOp, v2f_ty, id_xy, id_fc, id_fc, 0u, 1u});
            out.insert(out.end(), {(4u << 16) | cvt_op, sit->second.coord_ty, id_ixy, id_xy});
            out.insert(out.end(), {(6u << 16) | OpImageTexelPointerOp, in[i + 1], in[i + 2], in[i + 3], id_ixy, in[i + 5]});
        } else {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i),
                       in.begin() + static_cast<std::ptrdiff_t>(i + len));
            if (need_v2f && i + len == plan.v4f_end) {
                out.insert(out.end(), {(4u << 16) | OpTypeVectorOp, v2f_ty, plan.f32_ty, 2u});
            }
        }
        i += len;
    }
    out[3] = bound;
    return true;
}

bool spirv_nan_safe_minmax(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t { OpExtInstImportOp = 11, OpExtInstOp = 12 };
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    static const char kGlsl[] = "GLSL.std.450";  // 12 characters + NUL terminator = 4 words (padded with 0)
    uint32_t glsl = 0;
    std::vector<std::pair<size_t, uint32_t>> edits;
    for (size_t at = 5; at < in.size();) {
        const uint32_t len = in[at] >> 16, op = in[at] & 0xffffu;
        if (!len || at + len > in.size()) return false;
        if (op == OpExtInstImportOp && len >= 6 && std::memcmp(&in[at + 2], kGlsl, sizeof(kGlsl)) == 0) {
            glsl = in[at + 1];
        } else if (op == OpExtInstOp && len >= 5 && glsl && in[at + 3] == glsl) {
            switch (in[at + 4]) {
                case 37u: edits.emplace_back(at + 4, 79u); break;  // FMin -> NMin
                case 40u: edits.emplace_back(at + 4, 80u); break;  // FMax -> NMax
                case 43u: edits.emplace_back(at + 4, 81u); break;  // FClamp -> NClamp
                default: break;
            }
        }
        at += len;
    }
    if (edits.empty()) return false;
    out = in;
    for (const auto& [at, value] : edits) out[at] = value;
    return true;
}

bool spirv_flush_denormals(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t { OpExtension = 10, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, DenormPreserve = 4464, DenormFlushToZero = 4465, ModeFlush = 4460 };
    static const char kExt[] = "SPV_KHR_float_controls";       // part of SPIR-V from 1.4 on
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    size_t after_caps = 5, after_entries = 0;
    bool has_ext = in[1] >= 0x00010400u;
    std::vector<uint32_t> entries;
    for (size_t at = 5; at < in.size();) {
        const uint32_t len = in[at] >> 16, op = in[at] & 0xffffu;
        if (!len || at + len > in.size()) return false;
        if (op == OpCapability) {
            if (in[at + 1] == DenormPreserve || in[at + 1] == DenormFlushToZero) return false;
            after_caps = at + len;
        } else if (op == OpExtension && (len - 1) * 4 >= sizeof kExt && std::memcmp(&in[at + 1], kExt, sizeof kExt) == 0) {
            has_ext = true;
        } else if (op == OpEntryPoint && len >= 3) {
            entries.push_back(in[at + 2]);
            after_entries = at + len;
        }
        at += len;
    }
    if (entries.empty()) return false;
    const auto from = [&](size_t a, size_t b) { out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(a), in.begin() + static_cast<std::ptrdiff_t>(b)); };
    out.clear();
    from(0, after_caps);
    out.insert(out.end(), {(2u << 16) | OpCapability, uint32_t(DenormFlushToZero)});
    if (!has_ext) {
        uint32_t text[(sizeof kExt + 3) / 4] = {};
        std::memcpy(text, kExt, sizeof kExt);
        out.push_back(static_cast<uint32_t>((std::size(text) + 1) << 16) | OpExtension);
        out.insert(out.end(), std::begin(text), std::end(text));
    }
    from(after_caps, after_entries);
    for (uint32_t id : entries) out.insert(out.end(), {(4u << 16) | OpExecutionMode, id, uint32_t(ModeFlush), 32u});
    from(after_entries, in.size());
    return true;
}

bool spirv_guard_pack_half(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    uint32_t glsl = 0, t_int = 0, t_float = 0, t_vec2 = 0, t_ivec2 = 0;
    size_t functions = 0;
    bool swaps = false, vertex = false;
    std::vector<size_t> sites;
    for (size_t at = 5; at < in.size();) {
        const uint32_t len = in[at] >> 16, op = in[at] & 0xffffu;
        if (!len || at + len > in.size()) return false;
        const uint32_t* w = &in[at];
        if (op == 15) vertex = w[1] == 0;
        else if (op == 11 && len >= 6 && !std::memcmp(w + 2, "GLSL.std.450", 13)) glsl = w[1];
        else if (op == 21 && w[2] == 32 && w[3] == 1) t_int = w[1];
        else if (op == 22 && w[2] == 32) t_float = w[1];
        else if (op == 23 && w[3] == 2 && t_float && w[2] == t_float) t_vec2 = w[1];
        else if (op == 23 && w[3] == 2 && t_int && w[2] == t_int) t_ivec2 = w[1];
        else if (op == 54 && !functions) functions = at;
        else if (op == 230) swaps = true;                                                     // OpAtomicCompareExchange
        else if (op == 12 && len == 6 && glsl && w[3] == glsl && w[4] == 58) sites.push_back(at);
        at += len;
    }
    if (!vertex || !swaps || sites.empty() || !functions || !t_vec2) return false;
    uint32_t next = in[3];
    std::vector<uint32_t> decl;
    if (!t_int) decl.insert(decl.end(), {4u << 16 | 21u, t_int = next++, 32u, 1u});
    if (!t_ivec2) decl.insert(decl.end(), {4u << 16 | 23u, t_ivec2 = next++, t_int, 2u});
    const uint32_t inf = next++, inf2 = next++;
    decl.insert(decl.end(), {4u << 16 | 43u, t_int, inf, 0x7f800000u, 5u << 16 | 44u, t_ivec2, inf2, inf, inf});
    out.assign(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(functions));
    out.insert(out.end(), decl.begin(), decl.end());
    size_t from = functions;
    for (size_t at : sites) {
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(from), in.begin() + static_cast<std::ptrdiff_t>(at));
        const uint32_t bits = next++, low = next++, back = next++;
        out.insert(out.end(), {4u << 16 | 124u, t_ivec2, bits, in[at + 5], 7u << 16 | 12u, t_ivec2, low, glsl, 39u, bits, inf2,     // OpBitcast, SMin
                               4u << 16 | 124u, t_vec2, back, low});
        out.insert(out.end(), {in[at], in[at + 1], in[at + 2], in[at + 3], in[at + 4], back});
        from = at + 6;
    }
    out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(from), in.end());
    out[3] = next;
    return true;
}

bool spirv_exact_pack_half(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t {
        ExtInstImport = 11, ExtInst = 12, TypeBool = 20, TypeInt = 21, TypeFloat = 22, TypeVector = 23, TypeFunction = 33, Constant = 43,
        Function = 54, FunctionParameter = 55, FunctionEnd = 56, FunctionCall = 57, CompositeExtract = 81, Bitcast = 124,
        IAdd = 128, ISub = 130, ShiftRightLogical = 194, ShiftLeftLogical = 196, BitwiseOr = 197, BitwiseAnd = 199,
        LogicalOr = 166, LogicalAnd = 167, Select = 169, IEqual = 170, INotEqual = 171, UGreaterThan = 172, UGreaterThanEqual = 174, ULessThan = 176,
        Label = 248, ReturnValue = 254, PackHalf2x16 = 58,
    };
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    uint32_t glsl = 0, t_bool = 0, t_uint = 0, t_float = 0, t_vec2 = 0, t_fn = 0;
    size_t functions = 0;
    std::vector<size_t> sites;
    for (size_t at = 5; at < in.size();) {
        const uint32_t len = in[at] >> 16, op = in[at] & 0xffffu;
        if (!len || at + len > in.size()) return false;
        const uint32_t* w = &in[at];
        if (op == ExtInstImport && len >= 6 && !std::memcmp(w + 2, "GLSL.std.450", 13)) glsl = w[1];
        else if (op == TypeBool) t_bool = w[1];
        else if (op == TypeInt && len == 4 && w[2] == 32 && w[3] == 0) t_uint = w[1];
        else if (op == TypeFloat && len >= 3 && w[2] == 32) t_float = w[1];
        else if (op == TypeVector && len == 4 && t_float && w[2] == t_float && w[3] == 2) t_vec2 = w[1];
        else if (op == TypeFunction && len == 4 && t_vec2 && w[2] == t_uint && w[3] == t_vec2) t_fn = w[1];
        else if (op == Function && !functions) functions = at;
        else if (op == ExtInst && len == 6 && glsl && w[3] == glsl && w[4] == PackHalf2x16) {
            if (w[1] != t_uint) return false;       // a signed result: not something the translator writes
            sites.push_back(at);
        }
        at += len;
    }
    if (sites.empty() || !functions || !t_uint || !t_vec2) return false;

    uint32_t next = in[3];
    std::vector<uint32_t> decl, fn;
    auto put = [](std::vector<uint32_t>& to, uint32_t op, std::initializer_list<uint32_t> args) {
        to.push_back(static_cast<uint32_t>(args.size() + 1) << 16 | op);
        to.insert(to.end(), args);
    };
    if (!t_bool) put(decl, TypeBool, {t_bool = next++});
    if (!t_fn) put(decl, TypeFunction, {t_fn = next++, t_uint, t_vec2});
    std::map<uint32_t, uint32_t> consts;
    auto k = [&](uint32_t v) {
        uint32_t& id = consts[v];
        if (!id) put(decl, Constant, {t_uint, id = next++, v});
        return id;
    };
    auto op2 = [&](uint32_t type, uint32_t op, uint32_t a, uint32_t b) {
        const uint32_t id = next++;
        put(fn, op, {type, id, a, b});
        return id;
    };
    auto u = [&](uint32_t op, uint32_t a, uint32_t b) { return op2(t_uint, op, a, b); };
    auto cmp = [&](uint32_t op, uint32_t a, uint32_t b) { return op2(t_bool, op, a, b); };
    auto select = [&](uint32_t c, uint32_t a, uint32_t b) {
        const uint32_t id = next++;
        put(fn, Select, {t_uint, id, c, a, b});
        return id;
    };
    const uint32_t func = next++, param = next++;
    put(fn, Function, {t_uint, func, 0u, t_fn});
    put(fn, FunctionParameter, {t_vec2, param});
    put(fn, Label, {next++});
    uint32_t half[2];
    for (uint32_t c = 0; c < 2; ++c) {
        const uint32_t f = next++, x = next++;
        put(fn, CompositeExtract, {t_float, f, param, c});
        put(fn, Bitcast, {t_uint, x, f});
        const uint32_t sign = u(BitwiseAnd, u(ShiftRightLogical, x, k(16)), k(0x8000));
        const uint32_t a = u(BitwiseAnd, x, k(0x7fffffff));
        const uint32_t tiny = cmp(ULessThan, a, k(0x33000001));        // rounds to zero
        const uint32_t normal = cmp(UGreaterThanEqual, a, k(0x38800000));
        // A normal half: the exponent moved, 13 bits off. A denormal one: the mantissa with its leading 1, shifted by what the exponent lacks.
        const uint32_t denorm_shift = select(tiny, k(24), u(ISub, k(126), u(ShiftRightLogical, a, k(23))));
        const uint32_t shift = select(normal, k(13), denorm_shift);
        const uint32_t m = select(normal, u(ISub, a, k(0x38000000)), u(BitwiseOr, u(BitwiseAnd, a, k(0x7fffff)), k(0x800000)));
        const uint32_t cut = u(ShiftRightLogical, m, shift);
        const uint32_t rest = u(BitwiseAnd, m, u(ISub, u(ShiftLeftLogical, k(1), shift), k(1)));
        const uint32_t middle = u(ShiftLeftLogical, k(1), u(ISub, shift, k(1)));
        const uint32_t odd = cmp(INotEqual, u(BitwiseAnd, cut, k(1)), k(0));
        const uint32_t up = cmp(LogicalOr, cmp(UGreaterThan, rest, middle), cmp(LogicalAnd, cmp(IEqual, rest, middle), odd));
        uint32_t r = u(IAdd, cut, select(up, k(1), k(0)));
        r = select(tiny, k(0), r);
        r = select(cmp(UGreaterThanEqual, a, k(0x477ff000)), k(0x7c00), r);
        r = select(cmp(UGreaterThan, a, k(0x7f800000)), k(0x7e00), r);
        half[c] = u(BitwiseOr, sign, r);
    }
    put(fn, ReturnValue, {u(BitwiseOr, half[0], u(ShiftLeftLogical, half[1], k(16)))});
    put(fn, FunctionEnd, {});

    out.clear();
    out.reserve(in.size() + decl.size() + fn.size());
    out.insert(out.end(), in.begin(), in.begin() + static_cast<std::ptrdiff_t>(functions));
    out.insert(out.end(), decl.begin(), decl.end());
    size_t from = functions;
    for (size_t at : sites) {
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(from), in.begin() + static_cast<std::ptrdiff_t>(at));
        put(out, FunctionCall, {in[at + 1], in[at + 2], func, in[at + 5]});
        from = at + 6;
    }
    out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(from), in.end());
    out.insert(out.end(), fn.begin(), fn.end());
    out[3] = next;
    return true;
}

bool spirv_exact_trig(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t {
        ExtInstImport = 11, ExtInst = 12, TypeBool = 20, TypeFloat = 22, TypeFunction = 33, Constant = 43, Function = 54, FunctionParameter = 55,
        FunctionEnd = 56, FunctionCall = 57, Decorate = 71, FNegate = 127, FAdd = 129, FSub = 131, FMul = 133, Select = 169, FOrdGreaterThan = 186,
        Label = 248, ReturnValue = 254, RoundEven = 2, FAbs = 4, FSign = 6, Sin = 13, Cos = 14, NoContraction = 42,
    };
    if (in.size() < 5 || in[0] != 0x07230203u) return false;
    uint32_t glsl = 0, t_bool = 0, t_float = 0, t_fn = 0;
    size_t first_type = 0, functions = 0;
    std::vector<size_t> sites;
    bool uses[2] = {};
    for (size_t at = 5; at < in.size();) {
        const uint32_t len = in[at] >> 16, op = in[at] & 0xffffu;
        if (!len || at + len > in.size()) return false;
        const uint32_t* w = &in[at];
        if (op == ExtInstImport && len >= 6 && !std::memcmp(w + 2, "GLSL.std.450", 13)) glsl = w[1];
        else if (op == TypeBool) t_bool = w[1];
        else if (op == TypeFloat && len >= 3 && w[2] == 32) t_float = w[1];
        else if (op == TypeFunction && len == 4 && t_float && w[2] == t_float && w[3] == t_float) t_fn = w[1];
        else if (op == Function && !functions) functions = at;
        else if (op == ExtInst && len == 6 && glsl && w[3] == glsl && (w[4] == Sin || w[4] == Cos) && w[1] == t_float) {
            sites.push_back(at);
            uses[w[4] == Cos] = true;
        }
        if (!first_type && op >= 19 && op <= 39) first_type = at;
        at += len;
    }
    if (sites.empty() || !functions || !first_type) return false;

    uint32_t next = in[3];
    std::vector<uint32_t> marks, decl, fn;
    const auto put = [](std::vector<uint32_t>& to, uint32_t op, std::initializer_list<uint32_t> args) {
        to.push_back(static_cast<uint32_t>(args.size() + 1) << 16 | op);
        to.insert(to.end(), args);
    };
    if (!t_bool) put(decl, TypeBool, {t_bool = next++});
    if (!t_fn) put(decl, TypeFunction, {t_fn = next++, t_float, t_float});
    std::map<uint32_t, uint32_t> consts;
    const auto k = [&](float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        uint32_t& id = consts[bits];
        if (!id) put(decl, Constant, {t_float, id = next++, bits});
        return id;
    };
    const auto f = [&](uint32_t op, uint32_t a, uint32_t b) {
        const uint32_t id = next++;
        put(fn, op, {t_float, id, a, b});
        put(marks, Decorate, {id, NoContraction});
        return id;
    };
    const auto ext = [&](uint32_t what, uint32_t a) {
        const uint32_t id = next++;
        put(fn, ExtInst, {t_float, id, glsl, what, a});
        return id;
    };
    // 2 pi in three parts; the first two have few enough bits that a whole number of turns times them is exact.
    constexpr double kTurn = 6.283185307179586;
    constexpr float kTurn1 = 6.28125f, kTurn2 = 16234.0f / 8388608.0f;
    constexpr float kTurn3 = static_cast<float>(kTurn - 6.28125 - 16234.0 / 8388608.0);
    uint32_t func[2] = {};
    for (uint32_t cosine = 0; cosine < 2; ++cosine) {
        if (!uses[cosine]) continue;
        func[cosine] = next++;
        const uint32_t x = next++;
        put(fn, Function, {t_float, func[cosine], 0u, t_fn});
        put(fn, FunctionParameter, {t_float, x});
        put(fn, Label, {next++});
        const uint32_t turns = ext(RoundEven, f(FMul, x, k(static_cast<float>(1.0 / kTurn))));
        uint32_t r = x;                             // the angle within half a turn of zero
        for (float part : {kTurn1, kTurn2, kTurn3}) r = f(FSub, r, f(FMul, turns, k(part)));
        if (cosine) {
            r = f(FMul, r, k(0.5f));                // cos r = 1 - 2 sin^2(r / 2)
        } else {                                    // past a quarter turn: sin r = sin(half a turn - r)
            const uint32_t past = next++, folded = f(FSub, f(FMul, ext(FSign, r), k(static_cast<float>(kTurn / 2))), r), id = next++;
            put(fn, FOrdGreaterThan, {t_bool, past, ext(FAbs, r), k(static_cast<float>(kTurn / 4))});
            put(fn, Select, {t_float, id, past, folded, r});
            r = id;
        }
        const uint32_t rr = f(FMul, r, r);          // r - r^3/3! + r^5/5! ..., good to the last bit or two up to a quarter turn
        uint32_t sum = k(-1.0f / 39916800.0f);
        for (float c : {1.0f / 362880.0f, -1.0f / 5040.0f, 1.0f / 120.0f, -1.0f / 6.0f}) sum = f(FAdd, f(FMul, sum, rr), k(c));
        uint32_t s = f(FAdd, r, f(FMul, f(FMul, r, rr), sum));
        if (cosine) s = f(FSub, k(1.0f), f(FMul, k(2.0f), f(FMul, s, s)));
        put(fn, ReturnValue, {s});
        put(fn, FunctionEnd, {});
    }
    out.clear();
    out.reserve(in.size() + marks.size() + decl.size() + fn.size());
    size_t from = 0;
    const auto copy_to = [&](size_t to) {
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(from), in.begin() + static_cast<std::ptrdiff_t>(to));
        from = to;
    };
    copy_to(first_type);
    out.insert(out.end(), marks.begin(), marks.end());
    copy_to(functions);
    out.insert(out.end(), decl.begin(), decl.end());
    for (size_t at : sites) {
        copy_to(at);
        put(out, FunctionCall, {in[at + 1], in[at + 2], func[in[at + 4] == Cos], in[at + 5]});
        from = at + 6;
    }
    copy_to(in.size());
    out.insert(out.end(), fn.begin(), fn.end());
    out[3] = next;
    return true;
}

// From xc3-ns2-recomp (MorpheusCode117) df19901, by KazimeirzOdnowiciel (GPL-3.0).
bool spirv_fix_switch_fallthrough(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t {
        OpConstantFalseOp = 42, OpFunctionEndOp = 56, OpLoadOp = 61, OpStoreOp = 62,
        OpLogicalNotOp = 168, OpINotEqualOp = 171, OpPhiOp = 245,
        OpSelectionMergeOp = 247, OpLabelOp = 248, OpBranchOp = 249, OpBranchConditionalOp = 250,
    };
    if (in.size() < 100 || in[0] != 0x07230203u) return false;
    std::vector<Inst> insts;
    insts.reserve(in.size() / 3);
    std::set<uint32_t> false_ids;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        const uint32_t op = in[i] & 0xffffu;
        insts.push_back({i, op, len});
        if (op == OpConstantFalseOp && len == 3) false_ids.insert(in[i + 2]);
        i += len;
    }
    if (false_ids.empty()) return false;

    std::map<uint32_t, std::pair<size_t, size_t>> blocks;
    std::vector<uint32_t> block_order;
    uint32_t cur_lbl = 0;
    size_t cur_start = 0;
    for (size_t idx = 0; idx < insts.size(); ++idx) {
        const Inst& n = insts[idx];
        if (n.op == OpLabelOp && n.len == 2) {
            if (cur_lbl) blocks[cur_lbl] = {cur_start, idx};
            cur_lbl = in[n.at + 1];
            cur_start = idx;
            block_order.push_back(cur_lbl);
        } else if (n.op == OpFunctionEndOp && cur_lbl) {
            blocks[cur_lbl] = {cur_start, idx};
            cur_lbl = 0;
        }
    }

    struct PatchSite {
        size_t last_br_idx;
        uint32_t pred_var;
        uint32_t flag_var;
        uint32_t bool_type;
        size_t merge_start;
        size_t merge_end;
    };
    std::vector<PatchSite> patches;

    for (uint32_t lbl : block_order) {
        const auto [s, e] = blocks[lbl];
        if (e - s < 5) continue;
        const Inst& i_bc  = insts[e - 1];
        const Inst& i_sm  = insts[e - 2];
        const Inst& i_not = insts[e - 3];
        const Inst& i_ld  = insts[e - 4];
        if (i_bc.op != OpBranchConditionalOp || i_bc.len < 4 ||
            i_sm.op != OpSelectionMergeOp || i_sm.len < 3 ||
            i_not.op != OpLogicalNotOp || i_not.len < 4 ||
            i_ld.op != OpLoadOp || i_ld.len < 4) continue;

        const uint32_t merge_lbl = in[i_sm.at + 1];
        const uint32_t cond_id = in[i_bc.at + 1], t_lbl = in[i_bc.at + 2], f_lbl = in[i_bc.at + 3];
        if (f_lbl != merge_lbl) continue;
        if (cond_id != in[i_not.at + 2] || in[i_not.at + 3] != in[i_ld.at + 2]) continue;
        const uint32_t bool_type = in[i_ld.at + 1];
        const uint32_t flag_var = in[i_ld.at + 3];

        auto mit = blocks.find(merge_lbl);
        if (mit == blocks.end()) continue;
        const auto [ms, me] = mit->second;
        if (me - ms < 4 || insts[ms + 1].op == OpPhiOp || insts[me - 1].op != OpBranchOp) continue;

        bool first_store_ok = false, merge_ok = true;
        std::set<uint32_t> m_written, m_read_before_write, m_defs;
        for (size_t k = ms + 1; k + 1 < me; ++k) {
            const Inst& nk = insts[k];
            if (nk.op == OpLoadOp && nk.len >= 4) {
                m_defs.insert(in[nk.at + 2]);
                if (!m_written.count(in[nk.at + 3])) m_read_before_write.insert(in[nk.at + 3]);
            } else if (nk.op == OpStoreOp && nk.len >= 3) {
                if (m_written.empty()) {
                    if (in[nk.at + 1] == flag_var && false_ids.count(in[nk.at + 2])) first_store_ok = true;
                    else { merge_ok = false; break; }
                }
                m_written.insert(in[nk.at + 1]);
            } else {
                merge_ok = false;
                break;
            }
        }
        if (!first_store_ok || !merge_ok) continue;

        auto bit = blocks.find(t_lbl);
        if (bit == blocks.end()) continue;
        const auto [bs, be] = bit->second;
        uint32_t pred_var = 0, ineq_id = 0;
        const size_t scan_end = std::min(be, bs + 6);
        for (size_t k = bs + 1; k < scan_end; ++k) {
            const Inst& nk = insts[k];
            if (nk.op == OpINotEqualOp && nk.len >= 5) {
                ineq_id = in[nk.at + 2];
            } else if (nk.op == OpStoreOp && nk.len >= 3 && ineq_id && in[nk.at + 2] == ineq_id) {
                pred_var = in[nk.at + 1];
                break;
            }
        }
        if (!pred_var) continue;

        std::set<uint32_t> visited, b_stores;
        std::vector<uint32_t> stack{t_lbl}, branch_to_merge;
        bool ext = false;
        while (!stack.empty() && !ext) {
            const uint32_t cur = stack.back();
            stack.pop_back();
            if (cur == merge_lbl) continue;
            if (visited.count(cur)) continue;
            if (visited.size() >= 40) { ext = true; break; }
            visited.insert(cur);
            auto cit = blocks.find(cur);
            if (cit == blocks.end()) { ext = true; break; }
            const auto [cs, ce] = cit->second;
            for (size_t k = cs + 1; k + 1 < ce; ++k) {
                if (insts[k].op == OpStoreOp && insts[k].len >= 3) b_stores.insert(in[insts[k].at + 1]);
            }
            const Inst& term = insts[ce - 1];
            if (term.op == OpBranchOp && term.len == 2) {
                const uint32_t tgt = in[term.at + 1];
                if (tgt == merge_lbl) branch_to_merge.push_back(cur);
                else stack.push_back(tgt);
            } else if (term.op == OpBranchConditionalOp && term.len >= 4) {
                const uint32_t t0 = in[term.at + 2], t1 = in[term.at + 3];
                if (t0 == merge_lbl || t1 == merge_lbl) ext = true;
                else { stack.push_back(t0); stack.push_back(t1); }
            } else {
                ext = true;
            }
        }
        if (ext || branch_to_merge.size() != 1) continue;
        for (uint32_t v : visited) {
            const auto [cs, ce] = blocks[v];
            const Inst& term = insts[ce - 1];
            if (term.op == OpBranchOp) {
                const uint32_t tgt = in[term.at + 1];
                if (tgt != merge_lbl && !visited.count(tgt)) { ext = true; break; }
            } else if (term.op == OpBranchConditionalOp) {
                const uint32_t t0 = in[term.at + 2], t1 = in[term.at + 3];
                if ((t0 != merge_lbl && !visited.count(t0)) || (t1 != merge_lbl && !visited.count(t1))) { ext = true; break; }
            }
        }
        if (ext) continue;

        uint32_t dead_overwrites = 0;
        for (uint32_t v : m_written) {
            if (v != flag_var && v != pred_var && b_stores.count(v) && !m_read_before_write.count(v)) ++dead_overwrites;
        }
        if (dead_overwrites < 2) continue;

        if (!m_defs.empty()) {
            bool used_outside = false;
            for (size_t idx = 0; idx < insts.size() && !used_outside; ++idx) {
                if (idx > ms && idx < me) continue;
                const Inst& ni = insts[idx];
                if (ni.op == OpLabelOp) continue;
                for (uint32_t p = 1; p < ni.len; ++p) {
                    if (m_defs.count(in[ni.at + p])) { used_outside = true; break; }
                }
            }
            if (used_outside) continue;
        }

        const size_t last_end = blocks[branch_to_merge[0]].second;
        patches.push_back({last_end - 1, pred_var, flag_var, bool_type, ms, me});
    }
    if (patches.empty()) return false;

    uint32_t bound = in[3];
    std::map<size_t, std::vector<uint32_t>> before_inst, after_inst, replace_inst;
    for (const PatchSite& p : patches) {
        const uint32_t pred_ld = bound++, run_def = bound++, body_lbl = bound++, end_lbl = bound++;
        auto& bef = before_inst[p.last_br_idx];
        bef.insert(bef.end(), {
            (4u << 16) | OpLoadOp, p.bool_type, pred_ld, p.pred_var,
            (3u << 16) | OpStoreOp, p.flag_var, pred_ld,
        });
        auto& aft = after_inst[p.merge_start];
        aft.insert(aft.end(), {
            (4u << 16) | OpLoadOp, p.bool_type, run_def, p.flag_var,
            (3u << 16) | OpSelectionMergeOp, end_lbl, 0u,
            (4u << 16) | OpBranchConditionalOp, run_def, body_lbl, end_lbl,
            (2u << 16) | OpLabelOp, body_lbl,
        });
        const uint32_t after_lbl = in[insts[p.merge_end - 1].at + 1];
        replace_inst[p.merge_end - 1] = {
            (2u << 16) | OpBranchOp, end_lbl,
            (2u << 16) | OpLabelOp, end_lbl,
            (2u << 16) | OpBranchOp, after_lbl,
        };
    }

    out.clear();
    out.reserve(in.size() + patches.size() * 24);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (size_t idx = 0; idx < insts.size(); ++idx) {
        if (auto it = before_inst.find(idx); it != before_inst.end())
            out.insert(out.end(), it->second.begin(), it->second.end());
        if (auto it = replace_inst.find(idx); it != replace_inst.end()) {
            out.insert(out.end(), it->second.begin(), it->second.end());
        } else {
            const Inst& n = insts[idx];
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at),
                       in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        }
        if (auto it = after_inst.find(idx); it != after_inst.end())
            out.insert(out.end(), it->second.begin(), it->second.end());
    }
    out[3] = bound;
    return true;
}

// The next ones are from Aionios Native (Puddz, GPL-3.0): aa4f857, 6d2c657.
// ---- gl_FragCoord / render_scale snapped to the console's pixel centre ([nvn] fragcoord_pixel_centre) ------------------------------
bool spirv_snap_fragcoord(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t {
        OpExtInstImportOp = 11, OpExtInstOp = 12, OpMemoryModelOp = 14, OpEntryPointOp = 15, OpTypeIntOp = 21, OpTypeFloatOp = 22,
        OpConstantOp = 43, OpFunctionOp = 54, OpLoadOp = 61, OpAccessChainOp = 65, OpDecorateOp = 71, OpFAddOp = 129, OpFDivOp = 136,
        ModelFragment = 4, DecorationBuiltIn = 11, DecorationBinding = 33, DecorationDescriptorSet = 34, BuiltInFragCoord = 15,
        GlslFloor = 8,
    };
    if (in.size() < 5) return false;
    bool fragment = false;
    uint32_t frag_var = 0, f32 = 0, glsl = 0, half = 0;
    size_t memory_model_at = 0, first_function_at = 0;
    std::map<uint32_t, uint32_t> set_of, binding_of;        // variable -> descriptor set / binding
    std::map<uint32_t, uint32_t> int_const;                 // id -> value of a 32-bit integer constant
    std::set<uint32_t> int32_ty;
    std::map<uint32_t, std::vector<uint32_t>> chain;        // access chain result -> base, indices
    std::map<uint32_t, uint32_t> load_of;                   // load result -> pointer
    std::vector<size_t> divides;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffff;
        if (!len || i + len > in.size()) return false;
        if (op == OpEntryPointOp && len >= 3 && in[i + 1] == ModelFragment) fragment = true;
        else if (op == OpExtInstImportOp && len >= 3 &&
                 std::strncmp(reinterpret_cast<const char*>(&in[i + 2]), "GLSL.std.450", (len - 2) * 4) == 0) glsl = in[i + 1];
        else if (op == OpMemoryModelOp && !memory_model_at) memory_model_at = i;
        else if (op == OpFunctionOp && !first_function_at) first_function_at = i;
        else if (op == OpDecorateOp && len >= 4) {
            if (in[i + 2] == DecorationBuiltIn && in[i + 3] == BuiltInFragCoord) frag_var = in[i + 1];
            else if (in[i + 2] == DecorationDescriptorSet) set_of[in[i + 1]] = in[i + 3];
            else if (in[i + 2] == DecorationBinding) binding_of[in[i + 1]] = in[i + 3];
        } else if (op == OpTypeIntOp && len >= 4 && in[i + 2] == 32) int32_ty.insert(in[i + 1]);
        else if (op == OpTypeFloatOp && len >= 3 && in[i + 2] == 32) f32 = in[i + 1];
        else if (op == OpConstantOp && len == 4) {
            if (int32_ty.count(in[i + 1])) int_const[in[i + 2]] = in[i + 3];
            else if (f32 && in[i + 1] == f32 && in[i + 3] == 0x3f000000u && !half) half = in[i + 2];
        } else if (op == OpAccessChainOp && len >= 5) {
            chain[in[i + 2]] = std::vector<uint32_t>(in.begin() + static_cast<std::ptrdiff_t>(i + 3), in.begin() + static_cast<std::ptrdiff_t>(i + len));
        } else if (op == OpLoadOp && len >= 4) load_of[in[i + 2]] = in[i + 3];
        else if (op == OpFDivOp && len == 5 && f32 && in[i + 1] == f32) divides.push_back(i);
        i += len;
    }
    if (!fragment || !frag_var || !f32 || !memory_model_at || !first_function_at) return false;
    auto const_is = [&](uint32_t id, uint32_t v) { auto c = int_const.find(id); return c != int_const.end() && c->second == v; };
    auto is_support = [&](uint32_t var) {   // the support buffer: set 0, binding 0
        auto s = set_of.find(var), b = binding_of.find(var);
        return s != set_of.end() && b != binding_of.end() && s->second == 0 && b->second == 0;
    };
    auto chain_of_load = [&](uint32_t id) -> const std::vector<uint32_t>* {
        auto l = load_of.find(id);
        if (l == load_of.end()) return nullptr;
        auto c = chain.find(l->second);
        return c == chain.end() ? nullptr : &c->second;
    };
    std::set<size_t> hits;
    for (size_t at : divides) {
        const std::vector<uint32_t>* a = chain_of_load(in[at + 3]);
        const std::vector<uint32_t>* b = chain_of_load(in[at + 4]);
        if (!a || !b || a->size() != 2 || b->size() != 3) continue;
        if ((*a)[0] != frag_var || !(const_is((*a)[1], 0) || const_is((*a)[1], 1))) continue;   // gl_FragCoord.x or .y
        if (!is_support((*b)[0]) || !const_is((*b)[1], 5) || !const_is((*b)[2], 0)) continue;   // render_scale[0]
        hits.insert(at);
    }
    if (hits.empty()) return false;

    uint32_t bound = in[3];
    const bool add_glsl = glsl == 0, add_half = half == 0;
    if (add_glsl) glsl = bound++;
    if (add_half) half = bound++;
    out.clear();
    out.reserve(in.size() + 10 + hits.size() * 11);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (add_glsl && i == memory_model_at) {
            uint32_t name[4] = {0, 0, 0, 0};   // "GLSL.std.450": 12 characters and the terminating zero
            std::memcpy(name, "GLSL.std.450", 12);
            out.insert(out.end(), {(6u << 16) | OpExtInstImportOp, glsl, name[0], name[1], name[2], name[3]});
        }
        if (add_half && i == first_function_at) out.insert(out.end(), {(4u << 16) | OpConstantOp, f32, half, 0x3f000000u});
        if (hits.count(i)) {
            const uint32_t q = bound++, fl = bound++;
            out.insert(out.end(), {(5u << 16) | OpFDivOp, f32, q, in[i + 3], in[i + 4]});
            out.insert(out.end(), {(6u << 16) | OpExtInstOp, f32, fl, glsl, static_cast<uint32_t>(GlslFloor), q});
            out.insert(out.end(), {(5u << 16) | OpFAddOp, f32, in[i + 2], fl, half});
        } else {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i), in.begin() + static_cast<std::ptrdiff_t>(i + len));
        }
        i += len;
    }
    out[3] = bound;
    return true;
}

// ---- hand-made bilinear weights of a textureGather taken from the texture's real size ([nvn] gather_weights_real_size) -------------
bool spirv_gather_weights_real_size(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t {
        OpExtInstImportOp = 11, OpExtInstOp = 12, OpEntryPointOp = 15, OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeVectorOp = 23,
        OpTypeSampledImageOp = 27, OpConstantOp = 43, OpLoadOp = 61, OpAccessChainOp = 65, OpCompositeExtractOp = 81,
        OpImageGatherOp = 96, OpImageOp = 100, OpImageQuerySizeLodOp = 103, OpConvertSToFOp = 111,
        ModelFragment = 4, GlslFma = 50, kWeightBias = 0x3f008000u,   // 0.501953125
    };
    if (in.size() < 5) return false;
    bool fragment = false;
    uint32_t f32 = 0, i32 = 0, v2i = 0, glsl = 0, zero = 0, bias = 0, gather_var = 0, gather_ty = 0;
    bool one_texture = true;
    std::map<uint32_t, uint32_t> int_const;                 // id -> value of a signed 32-bit constant
    std::map<uint32_t, uint32_t> image_of;                  // sampled image type -> image type
    std::map<uint32_t, std::vector<uint32_t>> chain;        // access chain result -> base, indices
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> load; // load result -> type, pointer
    std::vector<size_t> fmas;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16, op = in[i] & 0xffff;
        if (!len || i + len > in.size()) return false;
        if (op == OpEntryPointOp && len >= 3 && in[i + 1] == ModelFragment) fragment = true;
        else if (op == OpExtInstImportOp && len >= 3 &&
                 std::strncmp(reinterpret_cast<const char*>(&in[i + 2]), "GLSL.std.450", (len - 2) * 4) == 0) glsl = in[i + 1];
        else if (op == OpTypeIntOp && len >= 4 && in[i + 2] == 32 && in[i + 3] == 1 && !i32) i32 = in[i + 1];
        else if (op == OpTypeFloatOp && len >= 3 && in[i + 2] == 32 && !f32) f32 = in[i + 1];
        else if (op == OpTypeVectorOp && len == 4 && i32 && in[i + 2] == i32 && in[i + 3] == 2 && !v2i) v2i = in[i + 1];
        else if (op == OpTypeSampledImageOp && len == 3) image_of[in[i + 1]] = in[i + 2];
        else if (op == OpConstantOp && len == 4) {
            if (i32 && in[i + 1] == i32) { int_const[in[i + 2]] = in[i + 3]; if (in[i + 3] == 0 && !zero) zero = in[i + 2]; }
            else if (f32 && in[i + 1] == f32 && in[i + 3] == kWeightBias && !bias) bias = in[i + 2];
        } else if (op == OpAccessChainOp && len >= 5) {
            chain[in[i + 2]] = std::vector<uint32_t>(in.begin() + static_cast<std::ptrdiff_t>(i + 3), in.begin() + static_cast<std::ptrdiff_t>(i + len));
        } else if (op == OpLoadOp && len >= 4) load[in[i + 2]] = {in[i + 1], in[i + 3]};
        else if (op == OpImageGatherOp && len >= 5) {
            auto l = load.find(in[i + 3]);
            if (l == load.end()) one_texture = false;
            else if (!gather_var) { gather_var = l->second.second; gather_ty = l->second.first; }
            else if (gather_var != l->second.second) one_texture = false;
        } else if (op == OpExtInstOp && len == 8 && glsl && in[i + 3] == glsl && in[i + 4] == GlslFma && bias && in[i + 7] == bias) fmas.push_back(i);
        i += len;
    }
    auto img = image_of.find(gather_ty);
    if (!fragment || !f32 || !i32 || !v2i || !zero || !bias || !gather_var || !one_texture || img == image_of.end()) return false;
    std::map<size_t, uint32_t> hits;                        // the Fma -> 0 for the width, 1 for the height
    for (size_t at : fmas) {
        auto l = load.find(in[at + 6]);                     // the factor: a size the game keeps in a uniform block, .x or .y
        if (l == load.end()) continue;
        auto c = chain.find(l->second.second);
        if (c == chain.end() || c->second.size() < 2) continue;
        auto comp = int_const.find(c->second.back());
        if (comp == int_const.end() || comp->second > 1) continue;
        hits[at] = comp->second;
    }
    if (hits.empty()) return false;

    uint32_t bound = in[3];
    out.clear();
    out.reserve(in.size() + hits.size() * 22);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        auto h = hits.find(i);
        if (h != hits.end()) {
            const uint32_t ld = bound++, im = bound++, sz = bound++, c = bound++, f = bound++;
            out.insert(out.end(), {(4u << 16) | OpLoadOp, gather_ty, ld, gather_var});
            out.insert(out.end(), {(4u << 16) | OpImageOp, img->second, im, ld});
            out.insert(out.end(), {(5u << 16) | OpImageQuerySizeLodOp, v2i, sz, im, zero});
            out.insert(out.end(), {(5u << 16) | OpCompositeExtractOp, i32, c, sz, h->second});
            out.insert(out.end(), {(4u << 16) | OpConvertSToFOp, f32, f, c});
            out.insert(out.end(), {in[i], in[i + 1], in[i + 2], in[i + 3], in[i + 4], in[i + 5], f, in[i + 7]});
        } else {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i), in.begin() + static_cast<std::ptrdiff_t>(i + len));
        }
        i += len;
    }
    out[3] = bound;
    return true;
}

}  // namespace nxrt::nvn::be::gpu

// ---- spirv_output_components ------------------------------------------------------------------------------------------------------
// After runtime/spirv_out_components.c of dkb-pc-recomp (see THIRD_PARTY_NOTICES.md), rewritten for this runtime.
namespace nxrt::nvn::be::gpu {
namespace {

// How many leading operands of an instruction inside a function are ids, where the rest are literal numbers (indexes, masks, weights).
// A literal that equals a tracked id would only make that variable count as written; with small ids that would switch the scan off for
// real shaders, so the common ones are listed.
uint32_t id_operand_count(uint32_t op) {
    switch (op) {
        case 8: case 54: case 59: case 246: case 247: return 0;   // Line, Function, Variable, LoopMerge, SelectionMerge
        case 79: return 4;    // VectorShuffle: type, result, two vectors
        case 81: return 3;    // CompositeExtract: type, result, composite
        case 82: return 4;    // CompositeInsert: type, result, object, composite
        case 250: return 3;   // BranchConditional: condition, two labels
        case 251: return 2;   // Switch: selector, default
        default: break;
    }
    if (op >= 87 && op <= 99) return 0;   // image samples, reads and writes take values, never a pointer to an output
    return UINT32_MAX;
}

struct OutId {
    uint8_t comps = 0;      // types: components of a 32-bit scalar (1) or a vector of them (2-4)
    bool is_int = false;    // types: a 32-bit integer scalar
    uint8_t loc = 0;        // variables: Location + 1 when below 8
    bool odd = false;       // variables: decorated with Component or Index
    uint8_t slot = 0;       // tracked variables and chains into them: Location + 1
    uint8_t chain = 0;      // chains: the constant index + 1
    uint8_t index = 0;      // integer constants below 4: value + 1
    uint32_t pointee = 0;   // Output pointers: the type pointed to
};

}  // namespace

uint32_t spirv_output_components(const uint32_t* w, size_t n) {
    constexpr uint32_t kAll = 0xffffffffu;
    if (!w || n < 5 || w[0] != 0x07230203u) return kAll;
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 20)) return kAll;
    std::vector<OutId> id(bound);
    uint8_t n_vars[8] = {}, width[8] = {}, written[8] = {};
    bool all[8] = {};   // the scan gave up on this Location
    // Types, constants, decorations and variables: decorations come before what they name, so one pass sees them in time.
    for (size_t i = 5; i < n;) {
        const uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) return kAll;
        const uint32_t* a = w + i + 1;
        i += len;
        if (op == 71 && len >= 3 && a[0] < bound) {                                          // Decorate
            if (a[1] == 30 && len >= 4) id[a[0]].loc = a[2] < 8 ? static_cast<uint8_t>(a[2] + 1) : 0;
            else if (a[1] == 31 || a[1] == 32) id[a[0]].odd = true;
        } else if (((op == 21 && len >= 4) || (op == 22 && len >= 3)) && a[0] < bound && a[1] == 32) {   // TypeInt, TypeFloat
            id[a[0]].comps = 1;
            id[a[0]].is_int = op == 21;
        } else if (op == 23 && len >= 4 && a[0] < bound && a[1] < bound) {                   // TypeVector
            if (id[a[1]].comps == 1 && a[2] >= 2 && a[2] <= 4) id[a[0]].comps = static_cast<uint8_t>(a[2]);
        } else if (op == 32 && len >= 4 && a[0] < bound && a[1] == 3) {                      // TypePointer Output
            id[a[0]].pointee = a[2];
        } else if (op == 43 && len == 4 && a[0] < bound && a[1] < bound) {                   // Constant
            if (id[a[0]].is_int && a[2] < 4) id[a[1]].index = static_cast<uint8_t>(a[2] + 1);
        } else if (op == 59 && len >= 4 && a[0] < bound && a[1] < bound && a[2] == 3) {      // Variable Output
            OutId& v = id[a[1]];
            if (!v.loc) continue;   // a built-in, or past the eight colour targets
            const uint32_t l = v.loc - 1u, type = id[a[0]].pointee < bound ? id[a[0]].pointee : 0;
            if (n_vars[l] < 2) ++n_vars[l];
            // an initializer defines every component; the others are layouts the scan does not follow
            if (len > 4 || !id[type].comps || v.odd || n_vars[l] > 1) all[l] = true;
            else { v.slot = v.loc; width[l] = id[type].comps; }
        }
    }
    // Every use of a tracked variable, or of a chain into it, inside the functions.
    bool in_function = false;
    for (size_t i = 5; i < n;) {
        const uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        const uint32_t* a = w + i + 1;
        i += len;
        if (op == 54) in_function = true;
        else if (op == 56) in_function = false;
        if (!in_function) continue;
        uint32_t first = 0, last = len - 1;   // operands [first, last) are checked for a use the scan does not follow
        if (op == 61 && len >= 4) {           // Load: a read
            last = 0;
        } else if (op == 62 && len >= 3) {    // Store
            if (a[0] < bound && id[a[0]].slot) {
                const OutId& p = id[a[0]];
                written[p.slot - 1] |= p.chain ? static_cast<uint8_t>(1u << (p.chain - 1)) : uint8_t{0xf};
            }
            first = 1;
            last = 2;                         // the stored object; memory-access literals may follow
        } else if ((op == 65 || op == 66) && len >= 4) {   // AccessChain, InBoundsAccessChain
            const uint32_t base = a[2] < bound ? a[2] : 0;
            if (id[base].slot && !id[base].chain && a[1] < bound && !id[a[1]].slot) {
                const uint8_t slot = id[base].slot, c = len == 5 && a[3] < bound ? id[a[3]].index : uint8_t{0};
                if (c && c <= width[slot - 1]) { id[a[1]].slot = slot; id[a[1]].chain = c; }
                else all[slot - 1] = true;    // a variable index, more than one, or one past the vector
                last = 0;
            } else {
                first = 2;
            }
        } else if (op == 12 && len >= 5) {    // ExtInst: past type, result, set and number (Modf and Frexp write through a pointer)
            first = 4;
        } else {
            last = std::min(last, id_operand_count(op));
        }
        for (uint32_t k = first; k < last; ++k)
            if (a[k] < bound && id[a[k]].slot) all[id[a[k]].slot - 1] = true;
    }
    uint32_t out = kAll;
    for (uint32_t l = 0; l < 8; ++l) {
        if (!n_vars[l] || all[l] || !width[l]) continue;
        const uint32_t beyond = 0xfu & ~((1u << width[l]) - 1u);   // components the type does not have stay set
        out &= ~(0xfu << (4 * l)) | ((written[l] | beyond) << (4 * l));
    }
    return out;
}

}  // namespace nxrt::nvn::be::gpu
