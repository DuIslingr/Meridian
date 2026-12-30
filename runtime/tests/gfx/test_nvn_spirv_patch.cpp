// SPDX-License-Identifier: GPL-3.0-or-later
// SPIR-V rewrites of the back end (src/gfx/nvn/nvn_spirv_patch.{h,cpp}) on the translated shaders of the shader cache. Each
// rewritten module must still pass spirv-val (vulkan1.3) and reflect to the declarations the rewrite promises. Cases skip
// when the cache or the Vulkan SDK's spirv-val is absent.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <map>
#include <string>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "nvn_pipeline.h"
#include "nvn_shaders.h"
#include "nvn_spirv_needs.h"
#include "nvn_spirv_patch.h"
#include "output_readback_spirv.inc"
#include "test_framework.h"
#include "project_root.h"
NXTEST_GROUP(gfx_nvn_spirv_patch)

using namespace nxrt::nvn::be;
namespace gpu = nxrt::nvn::be::gpu;
namespace fs = std::filesystem;

NXTEST(what_a_card_lacks_for_a_shader_is_named) {
    std::vector<uint32_t> w = {0x07230203, 0x10500, 0, 10, 0};
    for (const uint32_t cap : {1u, 9u, 10u, 53u, 64u, 5254u}) w.insert(w.end(), {2u << 16 | 17u, cap});
    w.insert(w.end(), {3u << 16 | 14u, 0, 1});                // OpMemoryModel: the capabilities are over
    w.insert(w.end(), {2u << 16 | 17u, 11u});
    nxrt::nvn::ShaderSupport s;
    CHECK(nxrt::nvn::spirv_missing(w, s) == "16-bit floats, 64-bit floats, transform feedback, subgroup ballots, viewport and layer from vertex shaders");
    s.float16 = s.transform_feedback = s.viewport_layer = true;
    s.subgroup = VK_SUBGROUP_FEATURE_BALLOT_BIT;
    CHECK(nxrt::nvn::spirv_missing(w, s) == "64-bit floats");
    s.f.shaderFloat64 = VK_TRUE;
    CHECK(nxrt::nvn::spirv_missing(w, s).empty());
    CHECK(nxrt::nvn::spirv_missing({}, s).empty());
}

namespace {

const std::string kSpvDirStr = nxtest::project_path("work/shader_cache/spirv");
const char* kSpvDir = kSpvDirStr.c_str();
#ifdef _WIN32
const char* kSpirvVal = "C:\\VulkanSDK\\1.4.363.0\\Bin\\spirv-val.exe";
#else
const char* kSpirvVal = "/usr/bin/spirv-val";
#endif
const char* kVertexHash = "a656883b0cdb8ebc";      // position only, no varyings
const char* kConstFragHash = "062cfa5657f5388d";   // constant colour fragment shader, no Location 1 output

constexpr uint32_t kOpDecorate = 71;
constexpr uint32_t kDecorationLocation = 30;
constexpr uint32_t kDecorationIndex = 32;

// nullptr when the inputs of a case are present, else the reason to skip.
const char* absent_input() {
    std::error_code ec;
    if (!fs::exists(fs::path(kSpvDir) / (std::string(kVertexHash) + ".spv"), ec))
        return "shader cache absent (a656883b0cdb8ebc.spv not under work/shader_cache/spirv)";
    if (!fs::exists(kSpirvVal, ec)) return "spirv-val not found at C:\\VulkanSDK\\1.4.363.0\\Bin";
    return nullptr;
}

bool load_words(const fs::path& p, std::vector<uint32_t>& w) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize n = f.tellg();
    if (n <= 0 || n % 4) return false;
    f.seekg(0);
    w.resize(size_t(n) / 4);
    return bool(f.read(reinterpret_cast<char*>(w.data()), n));
}

bool load_hash(const std::string& hash, std::vector<uint32_t>& w) { return load_words(fs::path(kSpvDir) / (hash + ".spv"), w); }

bool write_words(const std::string& path, const std::vector<uint32_t>& w) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(w.data()), std::streamsize(w.size() * 4));
    return bool(f);
}

// Runs spirv-val --target-env vulkan1.3 on the words (through a temp file in the working directory). Returns its exit code
// (0 = valid), or -1 when the file could not be written. `log` gets the start of its output.
int run_spirv_val(const std::vector<uint32_t>& w, const std::string& tag, std::string& log) {
    std::error_code none;
    if (!fs::exists(kSpirvVal, none)) {                        // the rest of the case still counts
        nxtest::skip("spirv-val is not installed: the modules are not checked with it");
        return 0;
    }
    const std::string own = nxtest::own_name(tag);
    const std::string spv = own + ".spv", txt = own + ".log";
    if (!write_words(spv, w)) return -1;
    const std::string cmd = std::string(kSpirvVal) + " --target-env vulkan1.3 " + spv + " > " + txt + " 2>&1";
    const int rc = std::system(cmd.c_str());
    std::ifstream f(txt);
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    log = text.substr(0, 600);
    std::error_code ec;
    fs::remove(spv, ec);
    fs::remove(txt, ec);
    return rc;
}

bool reflect(const std::vector<uint32_t>& w, ShaderReflection& r, std::string& err) {
    err.clear();
    return reflect_spirv(w.data(), w.size(), r, &err);
}

const ShaderIo* find_io(const std::vector<ShaderIo>& v, uint32_t location) {
    for (const ShaderIo& io : v)
        if (io.location == location) return &io;
    return nullptr;
}

const char* type_name(ScalarType t) {
    switch (t) {
        case ScalarType::Float: return "Float";
        case ScalarType::Sint: return "Sint";
        case ScalarType::Uint: return "Uint";
        case ScalarType::Bool: return "Bool";
        default: return "Other";
    }
}

struct Deco {
    uint32_t target, kind, value;
};

// Every OpDecorate with the 4-word form (target, decoration, one literal) of the module.
std::vector<Deco> decorations(const std::vector<uint32_t>& w) {
    std::vector<Deco> out;
    for (size_t i = 5; i < w.size();) {
        const uint32_t len = w[i] >> 16;
        if (!len || i + len > w.size()) break;
        if ((w[i] & 0xffff) == kOpDecorate && len == 4) out.push_back({w[i + 1], w[i + 2], w[i + 3]});
        i += len;
    }
    return out;
}

// The ids of the module's Output variables: OpVariable (59) with storage class 3. An input may have the same Location.
std::set<uint32_t> output_variables(const std::vector<uint32_t>& w) {
    std::set<uint32_t> out;
    for (size_t i = 5; i < w.size();) {
        const uint32_t len = w[i] >> 16;
        if (!len || i + len > w.size()) break;
        if ((w[i] & 0xffff) == 59 && len >= 4 && w[i + 3] == 3) out.insert(w[i + 2]);
        i += len;
    }
    return out;
}

std::set<uint32_t> locations(const std::vector<ShaderIo>& v) {
    std::set<uint32_t> s;
    for (const ShaderIo& io : v) s.insert(io.location);
    return s;
}

}  // namespace

NXTEST(add_outputs_to_real_vertex_shader) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    std::vector<uint32_t> in;
    REQUIRE(load_hash(kVertexHash, in));
    const std::vector<uint32_t> before = in;

    ShaderReflection r_in;
    std::string err;
    CHECK_MSG(reflect(in, r_in, err), err);
    CHECK(r_in.stage == ShaderStage::Vertex);

    const std::vector<gpu::SpvOutputSlot> slots = {
        {0, gpu::SpvScalar::Float}, {3, gpu::SpvScalar::Float}, {5, gpu::SpvScalar::Uint}, {6, gpu::SpvScalar::Sint}};
    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_add_outputs(in, slots, out));
    CHECK(in == before);
    CHECK(out.size() > in.size());
    CHECK(out[3] > in[3]);

    std::string log;
    const int rc = run_spirv_val(out, "spirv_patch_vs", log);
    CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);

    ShaderReflection r;
    CHECK_MSG(reflect(out, r, err), err);
    CHECK_EQ(r.outputs.size(), slots.size());
    struct Want {
        uint32_t loc;
        ScalarType type;
    };
    const std::vector<Want> want = {{0, ScalarType::Float}, {3, ScalarType::Float}, {5, ScalarType::Uint}, {6, ScalarType::Sint}};
    for (const Want& wv : want) {
        const ShaderIo* io = find_io(r.outputs, wv.loc);
        CHECK_MSG(io != nullptr, "no output at Location " + std::to_string(wv.loc));
        if (!io) continue;
        CHECK_MSG(io->type == wv.type, "Location " + std::to_string(wv.loc) + " is " + type_name(io->type) + ", want " + type_name(wv.type));
        CHECK_MSG(io->components == 4, "Location " + std::to_string(wv.loc) + " has " + std::to_string(io->components) + " components");
    }
}

NXTEST(add_outputs_twice_is_refused) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    std::vector<uint32_t> in;
    REQUIRE(load_hash(kVertexHash, in));
    const std::vector<gpu::SpvOutputSlot> slots = {
        {0, gpu::SpvScalar::Float}, {3, gpu::SpvScalar::Float}, {5, gpu::SpvScalar::Uint}, {6, gpu::SpvScalar::Sint}};
    std::vector<uint32_t> once;
    REQUIRE(gpu::spirv_add_outputs(in, slots, once));

    const std::vector<uint32_t> keep = {0xdeadbeefu, 7u};
    std::vector<uint32_t> out = keep;
    CHECK(!gpu::spirv_add_outputs(once, slots, out));
    CHECK(out == keep);
}

NXTEST(add_outputs_bad_input) {
    // The vertex shader when the cache is present, else a header-only stand-in: the checks below need only a module with
    // one instruction at word 5, so they run without the cache too.
    std::vector<uint32_t> base;
    if (!load_hash(kVertexHash, base)) base = {0x07230203u, 0x00010300u, 0u, 5u, 0u, 0u};
    const std::vector<gpu::SpvOutputSlot> slots = {{0, gpu::SpvScalar::Float}};
    const std::vector<uint32_t> keep = {0xdeadbeefu, 7u};

    std::vector<uint32_t> out = keep;
    CHECK(!gpu::spirv_add_outputs(base, {}, out));
    CHECK(out == keep);

    out = keep;
    CHECK(!gpu::spirv_add_outputs({}, slots, out));
    CHECK(out == keep);

    out = keep;
    CHECK(!gpu::spirv_add_outputs({0x07230203u, 0x00010300u, 0u, 5u}, slots, out));
    CHECK(out == keep);

    // First instruction word count 0: the word at index 5 keeps its opcode bits and loses its length.
    std::vector<uint32_t> zero_len = base;
    zero_len[5] &= 0xffffu;
    out = keep;
    CHECK(!gpu::spirv_add_outputs(zero_len, slots, out));
    CHECK(out == keep);
}

NXTEST(dual_source_on_real_fragment_shader) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    // Directory order; the first 400 files first, then the rest.
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::directory_iterator it(kSpvDir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".spv") files.push_back(it->path());

    std::vector<uint32_t> in;
    ShaderReflection r_in;
    fs::path chosen;
    auto try_file = [&](const fs::path& p) {
        std::vector<uint32_t> w;
        if (!load_words(p, w)) return false;
        ShaderReflection rr;
        if (!reflect_spirv(w.data(), w.size(), rr, nullptr) || rr.stage != ShaderStage::Fragment) return false;
        for (const ShaderIo& o : rr.outputs)
            if (o.location == 1) {
                in = std::move(w);
                r_in = std::move(rr);
                chosen = p;
                return true;
            }
        return false;
    };
    const size_t first = std::min<size_t>(400, files.size());
    for (size_t i = 0; i < first && chosen.empty(); i++) try_file(files[i]);
    for (size_t i = first; i < files.size() && chosen.empty(); i++) try_file(files[i]);
    if (chosen.empty()) {
        nxtest::skip("no fragment shader with a Location 1 output in the shader cache");
        return;
    }
    std::printf("    fragment shader %s: outputs at locations", chosen.filename().string().c_str());
    for (const ShaderIo& o : r_in.outputs) std::printf(" %u", o.location);
    std::printf("\n");

    // The variable that carries Location 1 in the input.
    bool have_t1 = false;
    uint32_t t1 = 0;
    const std::set<uint32_t> in_outputs = output_variables(in);
    for (const Deco& d : decorations(in))
        if (d.kind == kDecorationLocation && d.value == 1 && in_outputs.count(d.target)) {
            t1 = d.target;
            have_t1 = true;
        }
    CHECK_MSG(have_t1, "input has no OpDecorate Location 1 (4-word form)");

    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_dual_source_output(in, out));

    std::string log;
    const int rc = run_spirv_val(out, "spirv_patch_ds", log);
    CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);

    ShaderReflection r;
    std::string err;
    CHECK_MSG(reflect(out, r, err), err);
    CHECK(!r.outputs.empty());
    for (const ShaderIo& o : r.outputs)
        CHECK_MSG(o.location == 0, "output at Location " + std::to_string(o.location) + " after the patch");

    bool loc0 = false, index1 = false, loc1 = false;
    const std::set<uint32_t> out_outputs = output_variables(out);
    for (const Deco& d : decorations(out)) {
        if (d.kind == kDecorationLocation && d.value == 1 && out_outputs.count(d.target)) loc1 = true;
        if (d.target == t1 && d.kind == kDecorationLocation && d.value == 0) loc0 = true;
        if (d.target == t1 && d.kind == kDecorationIndex && d.value == 1) index1 = true;
    }
    CHECK_MSG(!loc1, "a Location 1 decoration is left");
    CHECK_MSG(loc0, "the variable has no Location 0 decoration");
    CHECK_MSG(index1, "the variable has no OpDecorate Index 1");
}

NXTEST(dual_source_without_second_output) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    std::vector<uint32_t> vs, fs_frag;
    REQUIRE(load_hash(kVertexHash, vs));
    REQUIRE(load_hash(kConstFragHash, fs_frag));

    // Precondition: the fragment shader really has no Location 1 output.
    ShaderReflection rf;
    std::string err;
    CHECK_MSG(reflect(fs_frag, rf, err), err);
    CHECK(rf.stage == ShaderStage::Fragment);
    CHECK_MSG(locations(rf.outputs).count(1) == 0, "fragment shader 062cfa5657f5388d has a Location 1 output");

    const std::vector<uint32_t> keep = {0xdeadbeefu, 7u};
    for (const std::vector<uint32_t>* m : {&vs, &fs_frag}) {
        std::vector<uint32_t> out = keep;
        CHECK(!gpu::spirv_dual_source_output(*m, out));
        CHECK(out == keep);
    }
}

NXTEST(xfb_variant_of_real_stream_out_shader) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    // the stream-out vertex shader of the game's shadow decals: one Location 0 output of which xyz are written
    std::vector<uint32_t> in;
    REQUIRE(load_hash("51242c6ad2a045f2", in));
    const std::vector<uint32_t> before = in;
    std::vector<uint32_t> out;
    std::vector<gpu::SpvXfbOutput> lay;
    uint32_t stride = 0;
    REQUIRE(gpu::spirv_add_xfb(in, out, &lay, &stride));
    CHECK(in == before);
    CHECK_EQ(stride, 12u);
    REQUIRE(lay.size() == 1);
    CHECK_EQ(lay[0].location, 0u);
    CHECK_EQ(lay[0].components, 3u);
    CHECK_EQ(lay[0].offset, 0u);

    std::string log;
    const int rc = run_spirv_val(out, "spirv_patch_xfb", log);
    CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);

    // the decorations the pipeline needs: XfbBuffer 0, XfbStride 12 and Offset 0 on the output variable
    bool buffer = false, stride_deco = false, offset = false;
    for (const Deco& dc : decorations(out)) {
        buffer |= dc.kind == 36 && dc.value == 0;
        stride_deco |= dc.kind == 37 && dc.value == 12;
        offset |= dc.kind == 35 && dc.value == 0;
    }
    CHECK(buffer);
    CHECK(stride_deco);
    CHECK(offset);
}

NXTEST(xfb_variant_without_outputs_is_refused) {
    // a module with no Location outputs: the vertex shader of an old test in this group has only a position builtin
    std::vector<uint32_t> out = {0xdeadbeefu};
    std::vector<uint32_t> bad = {0x07230203u, 0x10300u, 0, 1, 0};
    CHECK(!gpu::spirv_add_xfb(bad, out, nullptr, nullptr));
    CHECK_EQ(out.size(), size_t(1));
}

NXTEST(outputs_to_private_on_real_fragment_shader) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    std::vector<uint32_t> in;
    REQUIRE(load_hash(kConstFragHash, in));
    const std::vector<uint32_t> before = in;
    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_outputs_to_private(in, out));
    CHECK(in == before);
    std::string log;
    const int rc = run_spirv_val(out, "spirv_patch_priv", log);
    CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);
    ShaderReflection r;
    std::string err;
    CHECK_MSG(reflect(out, r, err), err);
    CHECK_MSG(r.outputs.empty(), "the module still has " + std::to_string(r.outputs.size()) + " outputs");
    // a vertex shader has built-in outputs: refused
    std::vector<uint32_t> vs, keep = {1u, 2u};
    REQUIRE(load_hash(kVertexHash, vs));
    CHECK(!gpu::spirv_outputs_to_private(vs, keep));
    CHECK(keep.size() == 2);
}

// The geometry shader 80271a63 of the environment cube blend (one cube face per layer): a console passthrough geometry shader. Its translation sets
// the position and gl_Layer only; without the passthrough rewrite the fragment shader's Location 0 (u, v, layer) was an output nobody wrote and the
// blended cube came out as garbage (the rainbow noise on the Frigate; docs/S4f.md).
NXTEST(gs_passthrough_copies_the_input_vertices) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    std::vector<uint32_t> in;
    if (!load_hash("80271a630230f99a", in)) {
        nxtest::skip("geometry shader 80271a630230f99a not in the shader cache");
        return;
    }
    auto count_op = [](const std::vector<uint32_t>& w, uint32_t op) {
        size_t n = 0;
        for (size_t i = 5; i < w.size();) {
            const uint32_t len = w[i] >> 16;
            if (!len || i + len > w.size()) break;
            n += (w[i] & 0xffff) == op;
            i += len;
        }
        return n;
    };
    const std::vector<gpu::SpvOutputSlot> slots = {{0, gpu::SpvScalar::Float}};
    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_gs_passthrough(in, slots, out));
    CHECK_EQ(count_op(out, 62), count_op(in, 62) + 3);       // OpStore: one copy per emitted vertex
    CHECK_EQ(count_op(out, 218), size_t(3));                 // OpEmitVertex untouched

    std::string log;
    const int rc = run_spirv_val(out, "spirv_patch_gs", log);
    CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);
    ShaderReflection r;
    std::string err;
    CHECK_MSG(reflect(out, r, err), err);
    CHECK(r.stage == ShaderStage::Geometry);
    const ShaderIo* o = find_io(r.outputs, 0);
    CHECK_MSG(o != nullptr, "no output at Location 0");

    // no Input at the Location: refused, output untouched; an integer slot: refused
    const std::vector<uint32_t> keep = {0xdeadbeefu, 7u};
    std::vector<uint32_t> out2 = keep;
    CHECK(!gpu::spirv_gs_passthrough(in, {{7, gpu::SpvScalar::Float}}, out2));
    CHECK(out2 == keep);
    CHECK(!gpu::spirv_gs_passthrough(in, {{0, gpu::SpvScalar::Uint}}, out2));
    CHECK(out2 == keep);
    // a vertex shader is no passthrough geometry shader
    std::vector<uint32_t> vs;
    REQUIRE(load_hash(kVertexHash, vs));
    CHECK(!gpu::spirv_gs_passthrough(vs, slots, out2));
    CHECK(out2 == keep);
}

// Skinned meshes: the vertex shader edfebf23 bitcasts its Location 1 input (RGBA8UI bone indices) to integers. The console hands it the raw bits;
// a scaled float format (3 becomes 3.0) made every bone index but 0 wrong, and with it the matrix palette lookup (the first person arm cannon
// sat out of the picture, characters were torn; docs/S4f.md). The patch makes the input an integer vector and bitcasts it back.
NXTEST(int_attributes_give_the_shader_raw_bits) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    std::vector<uint32_t> in;
    if (!load_hash("edfebf23808d2d31", in)) {
        nxtest::skip("vertex shader edfebf23808d2d31 not in the shader cache");
        return;
    }
    auto count_op = [](const std::vector<uint32_t>& w, uint32_t op) {
        size_t n = 0;
        for (size_t i = 5; i < w.size();) {
            const uint32_t len = w[i] >> 16;
            if (!len || i + len > w.size()) break;
            n += (w[i] & 0xffff) == op;
            i += len;
        }
        return n;
    };
    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_int_attributes(in, {{1, false}}, out));
    CHECK_EQ(count_op(out, 124), count_op(in, 124) + 1);     // OpBitcast: one more, the copy of the integer input
    std::string log;
    const int rc = run_spirv_val(out, "spirv_patch_intattr", log);
    CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);
    ShaderReflection r;
    std::string err;
    CHECK_MSG(reflect(out, r, err), err);
    const ShaderIo* io = find_io(r.inputs, 1);
    CHECK_MSG(io != nullptr, "no input at Location 1");
    if (io) CHECK_MSG(io->type == ScalarType::Uint, std::string("Location 1 is ") + type_name(io->type) + ", want Uint");
    const ShaderIo* other = find_io(r.inputs, 0);
    if (other) CHECK(other->type == ScalarType::Float);       // the others stay floats

    // signed variant, and refusals: no such input, and a module that is not a vertex shader with that input
    std::vector<uint32_t> outs;
    REQUIRE(gpu::spirv_int_attributes(in, {{1, true}}, outs));
    CHECK_MSG(run_spirv_val(outs, "spirv_patch_intattr_s", log) == 0, log);
    const std::vector<uint32_t> keep = {0xdeadbeefu, 7u};
    std::vector<uint32_t> out2 = keep;
    CHECK(!gpu::spirv_int_attributes(in, {{9, false}}, out2));
    CHECK(out2 == keep);
}

// Vertex data on 2-byte boundaries ([nvn] split_unaligned_attributes): a 32-bit attribute arrives as 16-bit halves in one or two uvec4 inputs. The
// module is written out by hand here, so the test needs no shader of the game: a vertex shader with one vec4 input, and no integer type at all.
NXTEST(split_attributes_join_the_halves) {
    std::error_code ec;
    if (!fs::exists(kSpirvVal, ec)) { nxtest::skip("spirv-val not found"); return; }
    const std::vector<uint32_t> in = {
        0x07230203u, 0x00010300u, 0u, 20u, 0u,
        (2u << 16) | 17, 1u,                                                      // OpCapability Shader
        (3u << 16) | 14, 0u, 1u,                                                  // OpMemoryModel Logical GLSL450
        (7u << 16) | 15, 0u, 1u, 0x6e69616du, 0u, 2u, 3u,                         // OpEntryPoint Vertex %1 "main" %2 %3
        (4u << 16) | 71, 2u, 30u, 0u,                                             // %2 Location 0
        (4u << 16) | 71, 3u, 11u, 0u,                                             // %3 BuiltIn Position
        (2u << 16) | 19, 4u, (3u << 16) | 33, 5u, 4u,                             // void, void()
        (3u << 16) | 22, 6u, 32u, (4u << 16) | 23, 7u, 6u, 4u,                    // float, vec4
        (4u << 16) | 32, 8u, 1u, 7u, (4u << 16) | 32, 9u, 3u, 7u,                 // Input / Output pointers
        (4u << 16) | 59, 8u, 2u, 1u, (4u << 16) | 59, 9u, 3u, 3u,                 // the two variables
        (5u << 16) | 54, 4u, 1u, 0u, 5u, (2u << 16) | 248, 10u,                   // the function
        (4u << 16) | 61, 7u, 11u, 2u, (3u << 16) | 62, 3u, 11u, (1u << 16) | 253, (1u << 16) | 56};
    std::string log;
    REQUIRE(run_spirv_val(in, "spirv_patch_split_in", log) == 0);
    for (uint32_t comps = 1; comps <= 4; ++comps)
        for (const bool fill : {false, true}) {
            std::vector<uint32_t> out;
            gpu::SpvIntSlot sl;
            sl.location = 0;
            sl.split = comps;
            sl.int_fill = fill;
            REQUIRE(gpu::spirv_int_attributes(in, {sl}, out));
            const int rc = run_spirv_val(out, "spirv_patch_split", log);
            CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);
            ShaderReflection r;
            std::string err;
            CHECK_MSG(reflect(out, r, err), err);
            const ShaderIo* lo = find_io(r.inputs, 0);
            const ShaderIo* hi = find_io(r.inputs, gpu::kSplitLocation);
            CHECK(lo && lo->type == ScalarType::Uint);
            CHECK_EQ(hi != nullptr, comps > 2);
        }
    std::vector<uint32_t> out;
    gpu::SpvIntSlot far_slot;
    far_slot.location = gpu::kSplitLocation;      // its second half would have no Location
    far_slot.split = 3;
    CHECK(!gpu::spirv_int_attributes(in, {far_slot}, out));
}

// Three 8 or 16-bit components in two inputs: the third comes from the second input, the fourth is that input's own (Vulkan's 1).
NXTEST(three_part_attributes_in_two_inputs) {
    CHECK(gpu::three_part_as(VK_FORMAT_R16G16B16_SFLOAT, 2) == VK_FORMAT_R16G16_SFLOAT && gpu::three_part_as(VK_FORMAT_R16G16B16_SFLOAT, 1) == VK_FORMAT_R16_SFLOAT);
    CHECK(gpu::three_part_as(VK_FORMAT_R16G16B16_SFLOAT, 4) == VK_FORMAT_R16G16B16A16_SFLOAT && gpu::three_part_as(VK_FORMAT_R8G8B8_SNORM, 4) == VK_FORMAT_R8G8B8A8_SNORM);
    CHECK(gpu::three_part_as(VK_FORMAT_R8G8B8_UINT, 2) == VK_FORMAT_R8G8_UINT && gpu::three_part_as(VK_FORMAT_R8G8B8_UINT, 1) == VK_FORMAT_R8_UINT);
    CHECK(gpu::three_part_as(VK_FORMAT_R32G32B32_SFLOAT, 2) == VK_FORMAT_R32G32B32_SFLOAT);
    CHECK_EQ(gpu::three_part_bytes(VK_FORMAT_R8G8B8_SRGB), 0u);
    gpu::GraphicsKey key;
    key.attr_count = 2;
    key.attr[0] = {static_cast<uint8_t>(0 | gpu::kAttrSplit), 1, 4, VK_FORMAT_R16G16B16_SFLOAT};
    key.attr[1] = {static_cast<uint8_t>(3 | gpu::kAttrSplit), 1, 10, VK_FORMAT_R8G8B8_UNORM};
    gpu::VertexInputDesc d;
    gpu::key_vertex_input(key, d);
    REQUIRE(d.nva == 4 && d.nvb == 1);
    CHECK(d.va[0].location == 0 && d.va[0].offset == 4 && d.va[0].format == VK_FORMAT_R16G16_SFLOAT);
    CHECK(d.va[1].location == gpu::kSplitLocation && d.va[1].offset == 8 && d.va[1].format == VK_FORMAT_R16_SFLOAT);
    CHECK(d.va[2].location == 3 && d.va[2].offset == 10 && d.va[2].format == VK_FORMAT_R8G8_UNORM);
    CHECK(d.va[3].location == 3 + gpu::kSplitLocation && d.va[3].offset == 12 && d.va[3].format == VK_FORMAT_R8_UNORM);
}

// The Vulkan vertex input of a split attribute: 16-bit formats that cover exactly the attribute's bytes, no more.
NXTEST(split_attributes_cover_their_own_bytes) {
    CHECK_EQ(gpu::components32(VK_FORMAT_R32_SFLOAT), 1u);
    CHECK_EQ(gpu::components32(VK_FORMAT_R32G32_SFLOAT), 2u);
    CHECK_EQ(gpu::components32(VK_FORMAT_R32G32B32_UINT), 3u);
    CHECK_EQ(gpu::components32(VK_FORMAT_R32G32B32A32_SFLOAT), 4u);
    CHECK_EQ(gpu::components32(VK_FORMAT_R16G16B16A16_SFLOAT), 0u);
    CHECK_EQ(gpu::components32(VK_FORMAT_R8G8B8A8_UNORM), 0u);
    CHECK_EQ(gpu::components32(VK_FORMAT_R64_SFLOAT), 0u);
    gpu::GraphicsKey key;
    key.attr_count = 3;
    key.attr[0] = {static_cast<uint8_t>(0 | gpu::kAttrSplit), 2, 0, VK_FORMAT_R32G32B32_SFLOAT};
    key.attr[1] = {static_cast<uint8_t>(1 | gpu::kAttrSplit), 2, 12, VK_FORMAT_R32G32_SFLOAT};
    key.attr[2] = {2, 2, 20, VK_FORMAT_R8G8B8A8_UNORM};
    gpu::VertexInputDesc d;
    gpu::key_vertex_input(key, d);
    REQUIRE(d.nva == 4 && d.nvb == 1);
    CHECK(d.va[0].location == 0 && d.va[0].offset == 0 && d.va[0].format == VK_FORMAT_R16G16B16A16_UINT);
    CHECK(d.va[1].location == gpu::kSplitLocation && d.va[1].offset == 8 && d.va[1].format == VK_FORMAT_R16G16_UINT);
    CHECK(d.va[2].location == 1 && d.va[2].offset == 12 && d.va[2].format == VK_FORMAT_R16G16B16A16_UINT);
    CHECK(d.va[3].location == 2 && d.va[3].offset == 20 && d.va[3].format == VK_FORMAT_R8G8B8A8_UNORM);
}

// A shader that indexes its attributes by a computed value gets one Input array of vec4 (Locations 0..15) from the translator. Its draws used to
// be skipped (sweep: ef17e15bcbcfaa67 and seven more), so the objects they draw were missing. The array becomes Private, every Location gets its own
// Input and the entry point builds the array from them.
NXTEST(int_attributes_reach_an_indexed_attribute_array) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    std::vector<uint32_t> in;
    if (!load_hash("ef17e15bcbcfaa67", in)) {
        nxtest::skip("vertex shader ef17e15bcbcfaa67 not in the shader cache");
        return;
    }
    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_int_attributes(in, {{1, false}, {5, true}}, out));
    std::string log;
    const int rc = run_spirv_val(out, "spirv_patch_intattr_array", log);
    CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);
    ShaderReflection r;
    std::string err;
    CHECK_MSG(reflect(out, r, err), err);
    const ShaderIo* a = find_io(r.inputs, 1);
    const ShaderIo* b = find_io(r.inputs, 5);
    const ShaderIo* c = find_io(r.inputs, 2);
    CHECK_MSG(a && a->type == ScalarType::Uint, "Location 1 is not Uint");
    CHECK_MSG(b && b->type == ScalarType::Sint, "Location 5 is not Sint");
    CHECK_MSG(c && c->type == ScalarType::Float, "Location 2 is not Float");
    // a slot outside the array is refused
    std::vector<uint32_t> keep = {0xdeadbeefu, 7u}, out2 = keep;
    CHECK(!gpu::spirv_int_attributes(in, {{40, false}}, out2));
    CHECK(out2 == keep);
}

// The integer inputs of a vertex shader can be told from its code: an input read only through bitcasts to integers. These are shaders of the
// Frigate route; the slots are the ones the game's draws fed with integer formats (S24), and a shader with no such input gives none.
NXTEST(predict_int_inputs_from_the_code) {
    if (const char* why = absent_input()) {
        nxtest::skip(why);
        return;
    }
    struct Case { const char* hash; std::vector<uint32_t> locations; };
    const Case cases[] = {{"edfebf23808d2d31", {1}}, {"703a0d4c57b5b6cd", {3}}, {"c439de15f8c11afe", {2}}};
    for (const Case& c : cases) {
        std::vector<uint32_t> in;
        if (!load_hash(c.hash, in)) { nxtest::skip("a vertex shader of the route is not in the shader cache"); return; }
        const std::vector<gpu::SpvIntSlot> got = gpu::spirv_predict_int_inputs(in);
        std::vector<uint32_t> locs;
        for (const gpu::SpvIntSlot& g : got) {
            locs.push_back(g.location);
            CHECK(!g.is_signed);
        }
        std::printf("    %s: predicted %zu slot(s)\n", c.hash, locs.size());
        CHECK_MSG(locs == c.locations, std::string("predicted slots differ for ") + c.hash);
    }
    std::vector<uint32_t> plain;
    REQUIRE(load_hash(kVertexHash, plain));
    CHECK(gpu::spirv_predict_int_inputs(plain).empty());
    CHECK(gpu::spirv_predict_int_inputs(std::vector<uint32_t>{1u, 2u}).empty());
}

NXTEST(uint_samplers_rewrites_float_sampler_to_uint_with_bitcast) {
    // Minimal fragment shader with two combined image samplers at set=2 binding=129 (target) and binding=128 (untouched):
    //   OpCapability Shader
    //   OpMemoryModel Logical GLSL450
    //   OpEntryPoint Fragment %main "main"
    //   OpDecorate %v0 DescriptorSet 2
    //   OpDecorate %v0 Binding 128
    //   OpDecorate %v1 DescriptorSet 2
    //   OpDecorate %v1 Binding 129
    //   %void = OpTypeVoid
    //   %fn = OpTypeFunction %void
    //   %f32 = OpTypeFloat 32
    //   %v2f = OpTypeVector %f32 2
    //   %v4f = OpTypeVector %f32 4
    //   %img = OpTypeImage %f32 2D 0 0 0 1 Unknown
    //   %simg = OpTypeSampledImage %img
    //   %ptr = OpTypePointer UniformConstant %simg
    //   %v0 = OpVariable %ptr UniformConstant
    //   %v1 = OpVariable %ptr UniformConstant
    //   %c0 = OpConstant %f32 0
    //   %uv = OpConstantComposite %v2f %c0 %c0
    //   %main = OpFunction %void None %fn
    //   %lbl = OpLabel
    //   %l0 = OpLoad %simg %v0
    //   %s0 = OpImageSampleImplicitLod %v4f %l0 %uv
    //   %l1 = OpLoad %simg %v1
    //   %s1 = OpImageSampleImplicitLod %v4f %l1 %uv
    //   OpReturn
    //   OpFunctionEnd
    const uint32_t magic = 0x07230203u, ver = 0x00010000u, gen = 0u;
    std::vector<uint32_t> in;
    auto push = [&](std::initializer_list<uint32_t> ws) { in.insert(in.end(), ws.begin(), ws.end()); };
    push({magic, ver, gen, 20u, 0u});
    push({(2u << 16) | 17u, 1u});                             // OpCapability Shader
    push({(3u << 16) | 14u, 0u, 1u});                         // OpMemoryModel Logical GLSL450
    push({(5u << 16) | 15u, 4u, 1u, 0x6e69616du, 0u});        // OpEntryPoint Fragment %1 "main"
    push({(3u << 16) | 16u, 1u, 7u});                         // OpExecutionMode %1 OriginUpperLeft
    push({(4u << 16) | 71u, 11u, 34u, 2u});                   // %11 DescriptorSet 2
    push({(4u << 16) | 71u, 11u, 33u, 128u});                 // %11 Binding 128
    push({(4u << 16) | 71u, 12u, 34u, 2u});                   // %12 DescriptorSet 2
    push({(4u << 16) | 71u, 12u, 33u, 129u});                 // %12 Binding 129
    push({(2u << 16) | 19u, 2u});                             // %2 = OpTypeVoid
    push({(3u << 16) | 33u, 3u, 2u});                         // %3 = OpTypeFunction %2
    push({(3u << 16) | 22u, 4u, 32u});                        // %4 = OpTypeFloat 32
    push({(4u << 16) | 23u, 5u, 4u, 2u});                     // %5 = OpTypeVector %4 2
    push({(4u << 16) | 23u, 6u, 4u, 4u});                     // %6 = OpTypeVector %4 4
    push({(9u << 16) | 25u, 7u, 4u, 1u, 0u, 0u, 0u, 1u, 0u}); // %7 = OpTypeImage %4 2D 0 0 0 1 Unknown
    push({(3u << 16) | 27u, 8u, 7u});                         // %8 = OpTypeSampledImage %7
    push({(4u << 16) | 32u, 9u, 0u, 8u});                     // %9 = OpTypePointer UniformConstant %8
    push({(4u << 16) | 59u, 9u, 11u, 0u});                    // %11 = OpVariable %9 UniformConstant
    push({(4u << 16) | 59u, 9u, 12u, 0u});                    // %12 = OpVariable %9 UniformConstant
    push({(4u << 16) | 43u, 4u, 13u, 0u});                    // %13 = OpConstant %4 0
    push({(5u << 16) | 44u, 5u, 14u, 13u, 13u});              // %14 = OpConstantComposite %5 %13 %13
    push({(5u << 16) | 54u, 2u, 1u, 0u, 3u});                 // %1 = OpFunction %2 None %3
    push({(2u << 16) | 248u, 15u});                           // %15 = OpLabel
    push({(4u << 16) | 61u, 8u, 16u, 11u});                   // %16 = OpLoad %8 %11
    push({(5u << 16) | 87u, 6u, 17u, 16u, 14u});              // %17 = OpImageSampleImplicitLod %6 %16 %14
    push({(4u << 16) | 61u, 8u, 18u, 12u});                   // %18 = OpLoad %8 %12
    push({(5u << 16) | 87u, 6u, 19u, 18u, 14u});              // %19 = OpImageSampleImplicitLod %6 %18 %14
    push({(1u << 16) | 253u});                                // OpReturn
    push({(1u << 16) | 56u});                                 // OpFunctionEnd

    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_uint_samplers(in, {{2u, 129u}}, out));

    // Reflection must keep binding 128 as Float while moving binding 129 to Uint, with valid SPIR-V.
    ShaderReflection refl;
    std::string err;
    REQUIRE(reflect(out, refl, err));
    const DescriptorBinding* b128 = nullptr;
    const DescriptorBinding* b129 = nullptr;
    for (const DescriptorBinding& b : refl.bindings) {
        if (b.set == 2 && b.binding == 128) b128 = &b;
        if (b.set == 2 && b.binding == 129) b129 = &b;
    }
    REQUIRE(b128 != nullptr);
    REQUIRE(b129 != nullptr);
    CHECK(b128->image.component == ScalarType::Float);
    CHECK(b129->image.component == ScalarType::Uint);
    std::error_code ec;
    if (fs::exists(kSpirvVal, ec)) {
        std::string log;
        CHECK_MSG(run_spirv_val(out, "uint_sampler_test", log) == 0, log);
    }
}

NXTEST(uint_samplers_rewrites_opimage_fetch_pattern) {
    // Matches stencil-plane texelFetch shaders (fd91fdb8): OpLoad %simg -> OpImage %img -> OpImageFetch %v4f.
    const uint32_t magic = 0x07230203u, ver = 0x00010000u, gen = 0u;
    std::vector<uint32_t> in;
    auto push = [&](std::initializer_list<uint32_t> ws) { in.insert(in.end(), ws.begin(), ws.end()); };
    push({magic, ver, gen, 25u, 0u});
    push({(2u << 16) | 17u, 1u});                             // OpCapability Shader
    push({(3u << 16) | 14u, 0u, 1u});                         // OpMemoryModel Logical GLSL450
    push({(5u << 16) | 15u, 4u, 1u, 0x6e69616du, 0u});        // OpEntryPoint Fragment %1 "main"
    push({(3u << 16) | 16u, 1u, 7u});                         // OpExecutionMode %1 OriginUpperLeft
    push({(4u << 16) | 71u, 11u, 34u, 2u});                   // %11 DescriptorSet 2
    push({(4u << 16) | 71u, 11u, 33u, 128u});                 // %11 Binding 128
    push({(2u << 16) | 19u, 2u});                             // %2 = OpTypeVoid
    push({(3u << 16) | 33u, 3u, 2u});                         // %3 = OpTypeFunction %2
    push({(3u << 16) | 22u, 4u, 32u});                        // %4 = OpTypeFloat 32
    push({(4u << 16) | 23u, 6u, 4u, 4u});                     // %6 = OpTypeVector %4 4
    push({(4u << 16) | 21u, 12u, 32u, 1u});                   // %12 = OpTypeInt 32 1
    push({(4u << 16) | 23u, 13u, 12u, 2u});                   // %13 = OpTypeVector %12 2
    push({(9u << 16) | 25u, 7u, 4u, 1u, 0u, 0u, 0u, 1u, 0u}); // %7 = OpTypeImage %4 2D 0 0 0 1 Unknown
    push({(3u << 16) | 27u, 8u, 7u});                         // %8 = OpTypeSampledImage %7
    push({(4u << 16) | 32u, 9u, 0u, 8u});                     // %9 = OpTypePointer UniformConstant %8
    push({(4u << 16) | 59u, 9u, 11u, 0u});                    // %11 = OpVariable %9 UniformConstant
    push({(4u << 16) | 43u, 12u, 14u, 0u});                   // %14 = OpConstant %12 0
    push({(5u << 16) | 44u, 13u, 15u, 14u, 14u});             // %15 = OpConstantComposite %13 %14 %14
    push({(5u << 16) | 54u, 2u, 1u, 0u, 3u});                 // %1 = OpFunction %2 None %3
    push({(2u << 16) | 248u, 16u});                           // %16 = OpLabel
    push({(4u << 16) | 61u, 8u, 17u, 11u});                   // %17 = OpLoad %8 %11
    push({(4u << 16) | 100u, 7u, 18u, 17u});                  // %18 = OpImage %7 %17
    push({(7u << 16) | 95u, 6u, 19u, 18u, 15u, 2u, 14u});     // %19 = OpImageFetch %6 %18 %15 Lod %14
    push({(5u << 16) | 81u, 4u, 20u, 19u, 0u});               // %20 = OpCompositeExtract %4 %19 0
    push({(1u << 16) | 253u});                                // OpReturn
    push({(1u << 16) | 56u});                                 // OpFunctionEnd

    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_uint_samplers(in, {{2u, 128u}}, out));
    ShaderReflection refl;
    std::string err;
    REQUIRE(reflect(out, refl, err));
    REQUIRE(refl.bindings.size() == 1);
    CHECK(refl.bindings[0].image.component == ScalarType::Uint);
    std::error_code ec;
    if (fs::exists(kSpirvVal, ec)) {
        std::string log;
        CHECK_MSG(run_spirv_val(out, "uint_opimage_fetch_test", log) == 0, log);
    }
}

// FMin / FMax / FClamp of GLSL.std.450 become their NaN-dropping NMin / NMax / NClamp forms; other ops/sets stay untouched (issue #249).
NXTEST(nvn_spirv_nan_safe_minmax) {
    auto module = [](const char* set, uint32_t inst, uint32_t operands) {
        std::vector<uint32_t> w = {0x07230203u, 0x00010300u, 0u, 100u, 0u};
        std::vector<uint32_t> name(std::strlen(set) / 4 + 1, 0u);
        std::memcpy(name.data(), set, std::strlen(set));
        w.push_back((static_cast<uint32_t>(2 + name.size()) << 16) | 11u);   // OpExtInstImport
        w.push_back(1u);
        w.insert(w.end(), name.begin(), name.end());
        w.insert(w.end(), {((5u + operands) << 16) | 12u, 2u, 10u, 1u, inst});   // OpExtInst
        for (uint32_t i = 0; i < operands; ++i) w.push_back(37u + i);   // operand ids that look like opcodes must not change
        return w;
    };
    const uint32_t cases[][3] = {{37u, 79u, 2u}, {40u, 80u, 2u}, {43u, 81u, 3u}};
    for (const auto& c : cases) {
        const std::vector<uint32_t> in = module("GLSL.std.450", c[0], c[2]);
        std::vector<uint32_t> out, again;
        REQUIRE(gpu::spirv_nan_safe_minmax(in, out));
        CHECK(out == module("GLSL.std.450", c[1], c[2]));
        CHECK(!gpu::spirv_nan_safe_minmax(out, again));   // idempotent
        CHECK(again.empty());
    }
    std::vector<uint32_t> none;
    CHECK(!gpu::spirv_nan_safe_minmax(module("GLSL.std.450", 31u, 1u), none));   // Sqrt
    CHECK(!gpu::spirv_nan_safe_minmax(module("OpenCL.std.100", 37u, 2u), none));  // another instruction set
    std::vector<uint32_t> cut = module("GLSL.std.450", 40u, 2u);
    cut.pop_back();
    CHECK(!gpu::spirv_nan_safe_minmax(cut, none));   // truncated
    CHECK(none.empty());
}

// Capability, extension (before SPIR-V 1.4) and one execution mode for 32 bits, each in its place; never twice, and nothing where the module chose.
NXTEST(flush_denormals_is_asked_for_once) {
    const auto module = [](uint32_t version) {
        return std::vector<uint32_t>{0x07230203u, version, 0u, 10u, 0u, (2u << 16) | 17u, 1u, (3u << 16) | 14u, 0u, 1u, (5u << 16) | 15u, 5u, 4u, 0x6e69616du, 0u,
                                     (6u << 16) | 16u, 4u, 17u, 1u, 1u, 1u, (2u << 16) | 19u, 2u};
    };
    for (uint32_t version : {0x00010300u, 0x00010500u}) {
        std::vector<uint32_t> out, again;
        REQUIRE(gpu::spirv_flush_denormals(module(version), out));
        CHECK(out[7] == ((2u << 16) | 17u) && out[8] == 4465u);
        CHECK_EQ(out[9] & 0xffffu, version < 0x00010400u ? 10u : 14u);
        size_t modes = 0, at = 5;
        for (; at < out.size(); at += out[at] >> 16)
            if ((out[at] & 0xffffu) == 16u && out[at + 2] == 4460u) { ++modes; CHECK(out[at + 1] == 4u && out[at + 3] == 32u); }
        CHECK(modes == 1 && at == out.size());
        CHECK(!gpu::spirv_flush_denormals(out, again));
    }
}

NXTEST(switch_fallthrough_patches_case0_overwrite_and_validates) {
    // Synthetic shader matching the Maxwell-to-SPIR-V structurizer bug in XC3 particle simulator VSes:
    //   if (!flag) { pred = (sel != 0); if (!pred) { x = 1.0; } if (!pred) { y = 2.0; } }
    //   // merge (default): unconditionally wipes flag = false; x = 0.0; y = 0.0;
    const uint32_t magic = 0x07230203u, ver = 0x00010000u, gen = 0u;
    std::vector<uint32_t> in;
    auto push = [&](std::initializer_list<uint32_t> ws) { in.insert(in.end(), ws.begin(), ws.end()); };
    // IDs: 1=main, 2=void, 3=fn(), 4=bool, 5=int32, 6=f32, 7=ptr_fn_bool, 8=ptr_fn_int, 9=ptr_fn_f32
    // 10=false, 11=int_0, 12=f0, 13=f1, 14=f2
    // 20=flag, 21=pred, 22=sel, 23=out_x, 24=out_y
    // Labels: 30=entry, 31=outer, 32=case0, 33=t1, 34=m1, 35=t2, 36=m2, 37=def, 38=after
    push({magic, ver, gen, 60u, 0u});
    push({(2u << 16) | 17u, 1u});                       // OpCapability Shader
    push({(3u << 16) | 14u, 0u, 1u});                   // OpMemoryModel Logical GLSL450
    push({(5u << 16) | 15u, 0u, 1u, 0x6e69616du, 0u});  // OpEntryPoint Vertex %1 "main"
    push({(2u << 16) | 19u, 2u});                       // %2 = OpTypeVoid
    push({(3u << 16) | 33u, 3u, 2u});                   // %3 = OpTypeFunction %2
    push({(2u << 16) | 20u, 4u});                       // %4 = OpTypeBool
    push({(4u << 16) | 21u, 5u, 32u, 1u});              // %5 = OpTypeInt 32 1
    push({(3u << 16) | 22u, 6u, 32u});                  // %6 = OpTypeFloat 32
    push({(4u << 16) | 32u, 7u, 7u, 4u});               // %7 = OpTypePointer Function %4
    push({(4u << 16) | 32u, 8u, 7u, 5u});               // %8 = OpTypePointer Function %5
    push({(4u << 16) | 32u, 9u, 7u, 6u});               // %9 = OpTypePointer Function %6
    push({(3u << 16) | 42u, 4u, 10u});                  // %10 = OpConstantFalse %4
    push({(4u << 16) | 43u, 5u, 11u, 0u});              // %11 = OpConstant %5 0
    push({(4u << 16) | 43u, 6u, 12u, 0x00000000u});     // %12 = OpConstant %6 0.0
    push({(4u << 16) | 43u, 6u, 13u, 0x3f800000u});     // %13 = OpConstant %6 1.0
    push({(4u << 16) | 43u, 6u, 14u, 0x40000000u});     // %14 = OpConstant %6 2.0
    push({(5u << 16) | 54u, 2u, 1u, 0u, 3u});           // %1 = OpFunction %2 None %3
    push({(2u << 16) | 248u, 30u});                     // %30 = OpLabel
    push({(4u << 16) | 59u, 7u, 20u, 7u});              // %20 = OpVariable Function (flag)
    push({(4u << 16) | 59u, 7u, 21u, 7u});              // %21 = OpVariable Function (pred)
    push({(4u << 16) | 59u, 8u, 22u, 7u});              // %22 = OpVariable Function (sel)
    push({(4u << 16) | 59u, 9u, 23u, 7u});              // %23 = OpVariable Function (out_x)
    push({(4u << 16) | 59u, 9u, 24u, 7u});              // %24 = OpVariable Function (out_y)
    push({(3u << 16) | 62u, 20u, 10u});                 // OpStore %flag %false
    push({(3u << 16) | 62u, 22u, 11u});                 // OpStore %sel 0
    push({(2u << 16) | 249u, 31u});                     // OpBranch %31
    push({(2u << 16) | 248u, 31u});                     // %31 = OpLabel (outer)
    push({(4u << 16) | 61u, 4u, 40u, 20u});             // %40 = OpLoad %bool %flag
    push({(4u << 16) | 168u, 4u, 41u, 40u});            // %41 = OpLogicalNot %bool %40
    push({(3u << 16) | 247u, 37u, 0u});                 // OpSelectionMerge %37 None
    push({(4u << 16) | 250u, 41u, 32u, 37u});           // OpBranchConditional %41 %32 %37
    push({(2u << 16) | 248u, 32u});                     // %32 = OpLabel (case0)
    push({(4u << 16) | 61u, 5u, 42u, 22u});             // %42 = OpLoad %int %sel
    push({(5u << 16) | 171u, 4u, 43u, 42u, 11u});       // %43 = OpINotEqual %bool %42 %0
    push({(3u << 16) | 62u, 21u, 43u});                 // OpStore %pred %43
    push({(4u << 16) | 61u, 4u, 44u, 21u});             // %44 = OpLoad %bool %pred
    push({(4u << 16) | 168u, 4u, 45u, 44u});            // %45 = OpLogicalNot %bool %44
    push({(3u << 16) | 247u, 34u, 0u});                 // OpSelectionMerge %34 None
    push({(4u << 16) | 250u, 45u, 33u, 34u});           // OpBranchConditional %45 %33 %34
    push({(2u << 16) | 248u, 33u});                     // %33 = OpLabel
    push({(3u << 16) | 62u, 23u, 13u});                 // OpStore %out_x 1.0
    push({(2u << 16) | 249u, 34u});                     // OpBranch %34
    push({(2u << 16) | 248u, 34u});                     // %34 = OpLabel
    push({(4u << 16) | 61u, 4u, 46u, 21u});             // %46 = OpLoad %bool %pred
    push({(4u << 16) | 168u, 4u, 47u, 46u});            // %47 = OpLogicalNot %bool %46
    push({(3u << 16) | 247u, 36u, 0u});                 // OpSelectionMerge %36 None
    push({(4u << 16) | 250u, 47u, 35u, 36u});           // OpBranchConditional %47 %35 %36
    push({(2u << 16) | 248u, 35u});                     // %35 = OpLabel
    push({(3u << 16) | 62u, 24u, 14u});                 // OpStore %out_y 2.0
    push({(2u << 16) | 249u, 36u});                     // OpBranch %36
    push({(2u << 16) | 248u, 36u});                     // %36 = OpLabel (last block before merge)
    push({(2u << 16) | 249u, 37u});                     // OpBranch %37 (buggy fallthrough!)
    push({(2u << 16) | 248u, 37u});                     // %37 = OpLabel (default)
    push({(3u << 16) | 62u, 20u, 10u});                 // OpStore %flag %false
    push({(3u << 16) | 62u, 23u, 12u});                 // OpStore %out_x 0.0
    push({(3u << 16) | 62u, 24u, 12u});                 // OpStore %out_y 0.0
    push({(2u << 16) | 249u, 38u});                     // OpBranch %38
    push({(2u << 16) | 248u, 38u});                     // %38 = OpLabel
    push({(1u << 16) | 253u});                          // OpReturn
    push({(1u << 16) | 56u});                           // OpFunctionEnd

    std::vector<uint32_t> out;
    REQUIRE(gpu::spirv_fix_switch_fallthrough(in, out));
    // Re-running on the already-patched module must be a no-op (idempotent).
    std::vector<uint32_t> again;
    CHECK(!gpu::spirv_fix_switch_fallthrough(out, again));
    std::error_code ec;
    if (fs::exists(kSpirvVal, ec)) {
        std::string log;
        CHECK_MSG(run_spirv_val(out, "switch_fallthrough_test", log) == 0, log);
    }
}

namespace {

// A fragment module with vec4 outputs at Location 0 (%30) and 1 (%31); `body` is the code of main. Constants: %20..%23 = int 0..3,
// %24 = 1.0, %25 = vec4(1). %40.. are free.
std::vector<uint32_t> two_output_module(std::initializer_list<uint32_t> body, bool component_decoration = false) {
    std::vector<uint32_t> w = {0x07230203u, 0x00010000u, 0u, 60u, 0u};
    auto push = [&](std::initializer_list<uint32_t> ws) { w.insert(w.end(), ws.begin(), ws.end()); };
    push({(2u << 16) | 17u, 1u});                                // OpCapability Shader
    push({(3u << 16) | 14u, 0u, 1u});                            // OpMemoryModel Logical GLSL450
    push({(7u << 16) | 15u, 4u, 1u, 0x6e69616du, 0u, 30u, 31u}); // OpEntryPoint Fragment %1 "main" %30 %31
    push({(3u << 16) | 16u, 1u, 7u});                            // OpExecutionMode %1 OriginUpperLeft
    push({(4u << 16) | 71u, 30u, 30u, 0u});                      // OpDecorate %30 Location 0
    push({(4u << 16) | 71u, 31u, 30u, 1u});                      // OpDecorate %31 Location 1
    if (component_decoration) push({(4u << 16) | 71u, 31u, 31u, 0u});   // OpDecorate %31 Component 0
    push({(2u << 16) | 19u, 2u});                                // void
    push({(3u << 16) | 33u, 3u, 2u});                            // void()
    push({(4u << 16) | 21u, 5u, 32u, 1u});                       // int
    push({(3u << 16) | 22u, 6u, 32u});                           // float
    push({(4u << 16) | 23u, 7u, 6u, 4u});                        // vec4
    push({(4u << 16) | 32u, 8u, 3u, 7u});                        // Output vec4*
    push({(4u << 16) | 32u, 9u, 3u, 6u});                        // Output float*
    for (uint32_t i = 0; i < 4; ++i) push({(4u << 16) | 43u, 5u, 20u + i, i});
    push({(4u << 16) | 43u, 6u, 24u, 0x3f800000u});
    push({(7u << 16) | 44u, 7u, 25u, 24u, 24u, 24u, 24u});
    push({(4u << 16) | 59u, 8u, 30u, 3u});
    push({(4u << 16) | 59u, 8u, 31u, 3u});
    push({(5u << 16) | 54u, 2u, 1u, 0u, 3u});
    push({(2u << 16) | 248u, 10u});
    push(body);
    push({(1u << 16) | 253u});
    push({(1u << 16) | 56u});
    return w;
}
constexpr uint32_t op_word(uint32_t len, uint32_t op) { return (len << 16) | op; }

}  // namespace

NXTEST(output_components_reports_what_is_stored) {
    auto comps = [](const std::vector<uint32_t>& w) { return gpu::spirv_output_components(w.data(), w.size()); };
    const uint32_t kStore = op_word(3, 62), kChain = op_word(5, 65);
    // all of output 0 at once, components 1 and 2 of output 1
    const std::vector<uint32_t> frost = two_output_module(
        {kStore, 30u, 25u, kChain, 9u, 40u, 31u, 21u, kStore, 40u, 24u, kChain, 9u, 41u, 31u, 22u, kStore, 41u, 24u});
    CHECK_EQ(comps(frost), 0xffffff6fu);
    std::error_code ec;
    if (fs::exists(kSpirvVal, ec)) {
        std::string log;
        CHECK_MSG(run_spirv_val(frost, "out_components_test", log) == 0, log);
    }
    // a declared output that is never stored; reading it back is not a store
    CHECK_EQ(comps(two_output_module({kStore, 30u, 25u})), 0xffffff0fu);
    CHECK_EQ(comps(two_output_module({kStore, 30u, 25u, op_word(4, 61), 7u, 40u, 31u})), 0xffffff0fu);
    // a chain nobody stores through
    CHECK_EQ(comps(two_output_module({kStore, 30u, 25u, kChain, 9u, 40u, 31u, 20u})), 0xffffff0fu);
}

NXTEST(output_components_errs_towards_written) {
    auto comps = [](const std::vector<uint32_t>& w) { return gpu::spirv_output_components(w.data(), w.size()); };
    const uint32_t kStore = op_word(3, 62), kChain = op_word(5, 65);
    CHECK_EQ(comps(two_output_module({kChain, 9u, 40u, 31u, 45u, kStore, 40u, 24u, kStore, 30u, 25u})), 0xffffffffu);   // index not a constant
    CHECK_EQ(comps(two_output_module({kStore, 30u, 25u, op_word(4, 57), 2u, 40u, 31u})), 0xffffffffu);                  // passed to a function
    CHECK_EQ(comps(two_output_module({kStore, 30u, 25u}, true)), 0xffffffffu);                                          // Component decoration
    std::vector<uint32_t> cut = two_output_module({kStore, 30u, 25u});
    cut.pop_back();
    cut.back() = op_word(9, 253);
    CHECK_EQ(comps(cut), 0xffffffffu);   // malformed
    CHECK_EQ(gpu::spirv_output_components(nullptr, 0), 0xffffffffu);
}

NXTEST(pipeline_write_mask_drops_unstored_components) {
    ShaderInfo info;
    info.refl.out_components = 0xffffff6fu;
    gpu::GraphicsKey key;
    key.stage[1] = &info;
    key.color_count = 2;
    key.write_mask[0] = 0xf;
    key.write_mask[1] = 0xc;
    CHECK_EQ(int(gpu::pipeline_write_mask(key, 0)), 0xf);
    CHECK_EQ(int(gpu::pipeline_write_mask(key, 1)), 0x4);
    key.dual_src = 1;
    CHECK_EQ(int(gpu::pipeline_write_mask(key, 1)), 0xc);
    key.dual_src = 0;
    key.stage[1] = nullptr;
    CHECK_EQ(int(gpu::pipeline_write_mask(key, 1)), 0xc);
}

namespace {
// Runs a module that goes straight through: the output's words at the end.
std::vector<uint32_t> run_straight(const std::vector<uint32_t>& w) {
    std::map<uint32_t, std::vector<uint32_t>> v;                     // values, and what is in variables
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> chain;         // pointer -> variable, component
    uint32_t output = 0;
    const auto each = [&](uint32_t a, uint32_t b, auto f) {
        std::vector<uint32_t> r;
        for (size_t i = 0; i < v[a].size(); i++) r.push_back(f(v[a][i], v[b][i]));
        return r;
    };
    for (size_t i = 5; i < w.size(); i += w[i] >> 16) {
        const uint32_t* o = &w[i];
        const uint32_t len = o[0] >> 16;
        switch (o[0] & 0xffffu) {
            case 43: v[o[2]] = {o[3]}; break;
            case 44: case 80: for (uint32_t k = 3; k < len; k++) v[o[2]].push_back(v[o[k]].at(0)); break;
            case 59: v[o[2]].resize(4); if (o[3] == 3) output = o[2]; break;
            case 61: v[o[2]] = chain.count(o[3]) ? std::vector<uint32_t>{v[chain[o[3]].first].at(chain[o[3]].second)} : std::vector<uint32_t>{v[o[3]].at(0)}; break;
            case 62:
                if (chain.count(o[1])) v[chain[o[1]].first].at(chain[o[1]].second) = v[o[2]].at(0);
                else std::copy(v[o[2]].begin(), v[o[2]].end(), v[o[1]].begin());
                break;
            case 65: chain[o[2]] = {o[3], v[o[4]].at(0)}; break;
            case 81: v[o[2]] = {v[o[3]].at(o[4])}; break;
            case 124: v[o[2]] = v[o[3]]; break;
            case 194: v[o[2]] = each(o[3], o[4], [](uint32_t a, uint32_t b) { return a >> b; }); break;
            case 195: v[o[2]] = each(o[3], o[4], [](uint32_t a, uint32_t b) { return static_cast<uint32_t>(static_cast<int32_t>(a) >> b); }); break;
            case 196: v[o[2]] = each(o[3], o[4], [](uint32_t a, uint32_t b) { return a << b; }); break;
            case 199: v[o[2]] = each(o[3], o[4], [](uint32_t a, uint32_t b) { return a & b; }); break;
            default: break;
        }
    }
    return v[output];
}
}  // namespace

// An integer target gets as many bits as it has, the sign from the highest of each component's own; what the shader reads back is what it wrote.
NXTEST(narrow_integer_outputs_are_read_back_whole) {
    for (const uint32_t version : {0x00010300u, 0x00010400u}) {
        std::vector<uint32_t> in(std::begin(kReadbackSpv), std::end(kReadbackSpv)), out;
        in[1] = version;
        const std::vector<gpu::SpvIntOutput> rg8 = {{0, false, {8, 8, 0, 0}}}, rgb10a2 = {{0, true, {10, 10, 10, 2}}}, whole = {{0, false, {32, 32, 32, 32}}};
        const auto check = [&](const std::vector<gpu::SpvIntOutput>& to, const std::vector<uint32_t>& want) {
            REQUIRE(gpu::spirv_outputs_to_uint(in, out, &to));
            std::string log;
            const int rc = run_spirv_val(out, "spirv_patch_readback", log);
            CHECK_MSG(rc == 0, "spirv-val exit " + std::to_string(rc) + ": " + log);
            const std::vector<uint32_t> got = run_straight(out);
            for (size_t i = 0; i < want.size(); i++) CHECK_EQ(got.at(i), want[i]);
        };
        check(rg8, {0x34, 0x12});
        check(rgb10a2, {0xFFFFFE34u, 0x12, 1, 0xFFFFFFFEu});
        check(whole, {0x3F801234, 0x3F8012, 1, 2});
        REQUIRE(gpu::spirv_outputs_to_uint(in, out, nullptr));
        const std::vector<uint32_t> got = run_straight(out);
        CHECK_EQ(got.at(1), 0x3F8012u);
    }
}
