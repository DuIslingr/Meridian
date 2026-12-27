// SPDX-License-Identifier: GPL-3.0-or-later
// Transform feedback of a program with a geometry shader: the geometry shader's vertices are captured, not the vertex shader's. XC3 keeps
// many effects' particles on the GPU: the buffer starts with one vertex (the source, w of attribute 1 > 100) and the geometry shader of the
// update step makes the particles (w = -345). Real shaders of the game (vertex 3ff4148ac8c36268, which hands a source on unchanged, and
// geometry 8030a80d45327f71); skipped when that data is not on this machine. The validation layer's one message about them (the geometry
// shader writes no point size) does not matter here: nothing is rasterised.
#include <cstdio>
#include <cstring>
#include <vector>

#include "nvn_shaders.h"
#include "nvn_app.h"
#include "nxrt/config.h"
#include "nxrt/diag.h"
NXTEST_GROUP(gfx_nvn_xfb_geometry)

using namespace nvnapp;

namespace {

constexpr int kFloats = 43, kStride = kFloats * 4;   // attribute 0 is xyz, 1 to 10 are xyzw

struct Scene {
    App app;
    App::ShaderBlob vs, gs;
    std::unique_ptr<NVNprogram> prog;
    NVNvertexAttribState attr[11];
    NVNvertexStreamState stream;
    App::Buf vs_consts, gs_consts;
    std::unique_ptr<App::CmdBuf> cb;
    NVNcommandBuffer* c = nullptr;

    // `mode`: the source's kind of the geometry shader's c3[3].w (0: only hands the source on; 1 with c3[4].x > 0: makes particles)
    // `lose_gs`: the geometry shader is one the shader cache has no translation of
    bool init(float mode, bool lose_gs = false) {
        App::Opts o;
        o.width = 64;
        o.height = 48;
        if (!app.init(o)) return false;
        if (!App::load_shader("3ff4148ac8c36268", &vs) || !App::load_shader("8030a80d45327f71", &gs)) return false;
        if (lose_gs) {
            gs.code.back() ^= 0x5a;
            nxrt::nvn::be::shader_cache().set_converter("");   // it would translate this one too
        }
        prog = app.make_program({&vs, &gs});
        if (!prog) return false;
        auto& api = app.api;
        for (int i = 0; i < 11; ++i) {
            api.nvnVertexAttribStateSetDefaults(&attr[i]);
            api.nvnVertexAttribStateSetFormat(&attr[i], i ? NVN_FORMAT_RGBA32F : NVN_FORMAT_RGB32F, i ? 12 + 16 * (i - 1) : 0);
            api.nvnVertexAttribStateSetStreamIndex(&attr[i], 0);
        }
        api.nvnVertexStreamStateSetDefaults(&stream);
        api.nvnVertexStreamStateSetStride(&stream, kStride);
        std::vector<float> k(1024, 0.0f);
        vs_consts = app.make_buffer(k.size() * 4, k.data());
        k[3 * 4 + 3] = mode;
        k[4 * 4 + 0] = 1.0f;
        gs_consts = app.make_buffer(k.size() * 4, k.data());
        cb = app.make_cmdbuf();
        if (!cb) return false;
        c = cb->obj.get();
        api.nvnCommandBufferBeginRecording(c);
        api.nvnCommandBufferBindVertexAttribState(c, 11, attr);
        api.nvnCommandBufferBindVertexStreamState(c, 1, &stream);
        api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_GEOMETRY_BIT);
        api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_VERTEX, 0, vs_consts.address, vs_consts.size);
        api.nvnCommandBufferBindUniformBuffer(c, NVN_SHADER_STAGE_GEOMETRY, 0, gs_consts.address, gs_consts.size);
        api.nvnCommandBufferSetRasterizerDiscard(c, 1);
        return true;
    }
    void begin(const App::Buf& from, const App::Buf& to, uint64_t control) {
        app.api.nvnCommandBufferBindVertexBuffer(c, 0, from.address, from.size);
        app.api.nvnCommandBufferBindTransformFeedbackBuffer(c, 0, to.address, to.size);
        app.api.nvnCommandBufferBeginTransformFeedback(c, control);
    }
    void end(uint64_t control) {
        app.api.nvnCommandBufferEndTransformFeedback(c, control);
        app.api.nvnCommandBufferBarrier(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT);
    }
};

// n sources in a buffer with room for `room` vertices; `count` (attribute 3 y) is how many particles each makes.
std::vector<float> sources(int n, int room, float w, float count) {
    std::vector<float> v(static_cast<size_t>(room) * kFloats, 0.0f);
    for (int i = 0; i < n; ++i) {
        float* p = &v[static_cast<size_t>(i) * kFloats];
        p[0] = 1.0f + static_cast<float>(i), p[1] = 2.0f, p[2] = 3.0f;
        p[3 + 3] = w;                    // attribute 1 w: what the vertex is
        p[3 + 4 * 2 + 0] = 0.25f;        // attribute 3 x: seed
        p[3 + 4 * 2 + 1] = count;        // attribute 3 y
    }
    return v;
}

float attr1_w(const App::Buf& b, int vertex) {
    float f = 0;
    std::memcpy(&f, b.ptr + vertex * kStride + 12 + 12, 4);
    return f;
}

}  // namespace

NXTEST(particles_made_by_the_geometry_shader_are_captured) {
    if (!real_data_available()) { nxtest::skip("work/shader_cache not found"); return; }
    Scene s;
    REQUIRE(s.init(1.0f));
    const std::vector<float> start = sources(1, 32, 500.0f, 5.0f);
    App::Buf a = s.app.make_buffer(start.size() * 4, start.data());
    const std::vector<float> zero(start.size(), 0.0f);
    App::Buf b = s.app.make_buffer(zero.size() * 4, zero.data());
    App::Buf control = s.app.make_buffer(64);
    s.begin(a, b, control.address);
    s.app.api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_POINTS, 0, 1);
    s.end(control.address);
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    int born = 0;
    for (int i = 0; i < 32; ++i) born += attr1_w(b, i) == -345.0f;
    std::printf("    one source, 5 particles asked for: %d captured (first vertex w %.1f)\n", born, attr1_w(b, 0));
    CHECK_EQ(born, 5);
    s.app.shutdown();
}

// The next step draws as many vertices as the last one captured, even when other effects used hundreds of control buffers in between.
NXTEST(a_later_step_draws_what_an_earlier_one_captured) {
    if (!real_data_available()) { nxtest::skip("work/shader_cache not found"); return; }
    Scene s;
    REQUIRE(s.init(0.0f));
    const std::vector<float> start = sources(7, 32, 123.0f, 0.0f);
    App::Buf a = s.app.make_buffer(start.size() * 4, start.data());
    const std::vector<float> zero(start.size(), 0.0f);
    App::Buf b = s.app.make_buffer(zero.size() * 4, zero.data()), d = s.app.make_buffer(zero.size() * 4, zero.data());
    App::Buf other = s.app.make_buffer(zero.size() * 4, zero.data());
    App::Buf control = s.app.make_buffer(64 * 512);
    s.begin(a, b, control.address);
    s.app.api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_POINTS, 0, 7);
    s.end(control.address);
    for (int i = 0; i < 400; ++i) {
        s.begin(a, other, control.address + 64 * (i + 2));
        s.end(control.address + 64 * (i + 2));
    }
    s.begin(b, d, control.address + 64);
    s.app.api.nvnCommandBufferDrawTransformFeedback(s.c, NVN_DRAW_PRIMITIVE_POINTS, control.address);
    s.end(control.address + 64);
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    int first = 0, second = 0;
    for (int i = 0; i < 32; ++i) first += attr1_w(b, i) == 123.0f, second += attr1_w(d, i) == 123.0f;
    std::printf("    7 sources: %d after the first step, %d after the second\n", first, second);
    CHECK_EQ(first, 7);
    CHECK_EQ(second, 7);
    if (nxrt::config_get_bool("nvn", "hang_markers", false)) {   // run with NXRT_NVN_HANG_MARKERS=1: everything is done, so the last draw is both passed and reached
        const std::string r = nxrt::diag_extra_reports();
        const size_t at = r.find("--- hang markers: ");
        REQUIRE(at != std::string::npos);
        unsigned long long passed = 0, reached = 1, total = 2;
        std::sscanf(r.c_str() + at, "--- hang markers: the GPU was between draws %llu and %llu; %llu recorded", &passed, &reached, &total);
        std::printf("    %s\n", r.substr(at, 700).c_str());
        CHECK(passed == reached && reached == total && total >= 2);
    }
    s.app.shutdown();
}

// Without its geometry shader the program is not drawn: the vertex shader's own vertices must not land in the buffer.
NXTEST(a_step_without_its_geometry_shader_captures_nothing) {
    if (!real_data_available()) { nxtest::skip("work/shader_cache not found"); return; }
    Scene s;
    REQUIRE(s.init(0.0f, true));
    const std::vector<float> start = sources(7, 32, 123.0f, 0.0f);
    App::Buf a = s.app.make_buffer(start.size() * 4, start.data());
    const std::vector<float> zero(start.size(), 0.0f);
    App::Buf b = s.app.make_buffer(zero.size() * 4, zero.data());
    App::Buf control = s.app.make_buffer(64);
    s.begin(a, b, control.address);
    s.app.api.nvnCommandBufferDrawArrays(s.c, NVN_DRAW_PRIMITIVE_POINTS, 0, 7);
    s.end(control.address);
    s.app.end_and_submit(*s.cb);
    s.app.finish();
    int written = 0;
    for (size_t i = 0; i < zero.size() * 4; ++i) written += b.ptr[i] != 0;
    const auto st = nxrt::nvn::backend_stats();
    std::printf("    %d bytes written, draws %llu skipped %llu\n", written, static_cast<unsigned long long>(st.draws), static_cast<unsigned long long>(st.draws_skipped));
    CHECK_EQ(written, 0);
    CHECK_EQ(st.draws_skipped, 1ull);
    s.app.shutdown();
}
