// SPDX-License-Identifier: GPL-3.0-or-later
// Pipeline prewarm end to end (src/gfx/nvn/nvn_prewarm.cpp): the key file is written by a first run and read back by a second one,
// whose draw takes the pipeline that a worker built ahead; a disabled prewarm writes nothing; a key file of another layout is
// ignored; the pipeline cache is written while the process is still running. The scene is the triangle of
// test_nvn_scene_triangle (two real translated shaders, skipped when work/shader_cache is not on this machine).
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "nvn_app.h"
#include "nvn_gpu_internal.h"
#include "nvn_pipeline.h"
#include "nxrt/config.h"
NXTEST_GROUP(gfx_nvn_prewarm)

using namespace nvnapp;
namespace fs = std::filesystem;
namespace gpu = nxrt::nvn::be::gpu;
using namespace std::chrono_literals;

namespace {

struct Rgba { int r, g, b, a; };
Rgba at(const std::vector<uint8_t>& px, uint32_t w, uint32_t x, uint32_t y) {
    const uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
    return {p[0], p[1], p[2], p[3]};
}

// A folder for the key and cache files, removed when the case ends (the App of the case is torn down first: declare it after).
struct TempDir {
    fs::path path;
    TempDir() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("nxrt_gfx_prewarm_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(stamp));
        std::error_code ec;
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Points the [nvn] prewarm settings at the given files for one case. Restores the defaults when the case ends, on any return.
struct PrewarmConfig {
    std::string keys, cache;
    PrewarmConfig(const fs::path& k, const fs::path& c)
        : keys(nxrt::config_get_str("nvn", "pipeline_keys", "pipeline_keys.bin")),
          cache(nxrt::config_get_str("nvn", "pipeline_cache", "pipeline_cache.bin")) {
        const std::string ks = k.string(), cs = c.string();
        nxrt::config_set("nvn", "pipeline_keys", ks.c_str());
        nxrt::config_set("nvn", "pipeline_cache", cs.c_str());
        nxrt::config_set("nvn", "prewarm", "1");
    }
    ~PrewarmConfig() {
        nxrt::config_set("nvn", "pipeline_keys", keys.c_str());
        nxrt::config_set("nvn", "pipeline_cache", cache.c_str());
        nxrt::config_set("nvn", "prewarm", "1");
    }
};

// The prewarm counters are process-wide and prewarm_shutdown does not reset them, so a case reads what changed while it ran.
// `loaded` is assigned by the key file load (not counted), so it is returned as it stands.
gpu::PrewarmStats since(const gpu::PrewarmStats& from) {
    gpu::PrewarmStats d = gpu::prewarm_stats();
    d.recorded -= from.recorded;
    d.queued -= from.queued;
    d.built -= from.built;
    d.taken -= from.taken;
    d.waited -= from.waited;
    d.claimed -= from.claimed;
    d.wait_ms -= from.wait_ms;
    return d;
}

void print_stats(const char* what, const gpu::PrewarmStats& s) {
    std::printf("    %s: recorded %llu, loaded %llu, queued %llu, built %llu, taken %llu (waited %llu, %.1f ms), claimed %llu\n", what,
                static_cast<unsigned long long>(s.recorded), static_cast<unsigned long long>(s.loaded), static_cast<unsigned long long>(s.queued),
                static_cast<unsigned long long>(s.built), static_cast<unsigned long long>(s.taken), static_cast<unsigned long long>(s.waited), s.wait_ms,
                static_cast<unsigned long long>(s.claimed));
}

// The pixel checks of test_nvn_scene_triangle.
void check_triangle(const std::vector<uint8_t>& px) {
    const Rgba inside = at(px, 64, 32, 28), above = at(px, 64, 32, 6), below = at(px, 64, 32, 42), left = at(px, 64, 8, 28);
    std::printf("    inside %d %d %d, above apex %d %d %d, below base %d %d %d, far left %d %d %d\n", inside.r, inside.g, inside.b, above.r, above.g, above.b,
                below.r, below.g, below.b, left.r, left.g, left.b);
    CHECK(inside.r == 255 && inside.g == 0 && inside.b == 255);
    CHECK(above.r == 0 && above.g == 0 && above.b == 0);
    CHECK(below.r == 0 && below.g == 0 && below.b == 0);
    CHECK(left.r == 0 && left.g == 0 && left.b == 0);
    size_t magenta = 0;
    for (size_t i = 0; i < px.size(); i += 4)
        if (px[i] == 255 && px[i + 1] == 0 && px[i + 2] == 255) ++magenta;
    std::printf("    magenta pixels %zu (base 32 px x height 24 px / 2 = 384)\n", magenta);
    CHECK(magenta > 360 && magenta < 410);
}

// Waits (up to 6 s) until the prewarm workers have built every pipeline that the program's SetShaders queued (counted from `from`,
// the counters taken just before make_program). The draw then takes them instead of racing the workers for them.
void wait_for_queued_builds(const gpu::PrewarmStats& from) {
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        const gpu::PrewarmStats now = gpu::prewarm_stats();
        if (now.built - from.built >= now.queued - from.queued) return;
        if (std::chrono::steady_clock::now() - t0 > 6s) return;     // the checks after the draw say what happened
        std::this_thread::sleep_for(10ms);
    }
}

// The triangle of test_nvn_scene_triangle on `app`: program, vertex data, one draw, frame captured. False when a setup step fails.
bool draw_triangle(App& app, std::vector<uint8_t>* px) {
    App::ShaderBlob vs, fsh;
    if (!App::load_shader("a656883b0cdb8ebc", &vs)) return false;   // vertex: gl_Position.xyz = attribute 0
    if (!App::load_shader("062cfa5657f5388d", &fsh)) return false;  // fragment: colour (1, 0, 1, 1)
    const gpu::PrewarmStats before = gpu::prewarm_stats();
    auto prog = app.make_program({&vs, &fsh});
    if (!prog) return false;
    wait_for_queued_builds(before);

    const float verts[] = {-0.5f, -0.5f, 0.0f, 0.5f, -0.5f, 0.0f, 0.0f, 0.5f, 0.0f};
    App::Buf vb = app.make_buffer(sizeof verts, verts);

    auto cb = app.make_cmdbuf();
    if (!cb) return false;
    NVNcommandBuffer* c = cb->obj.get();
    auto& api = app.api;
    const int idx = app.acquire();
    NVNtexture* targets[] = {app.window_textures[idx]->obj.get()};
    api.nvnCommandBufferBeginRecording(c);
    api.nvnCommandBufferSetRenderTargets(c, 1, targets, nullptr, nullptr, nullptr);
    api.nvnCommandBufferSetViewport(c, 0, 0, 64, 48);
    api.nvnCommandBufferSetScissor(c, 0, 0, 64, 48);
    const float black[4] = {0, 0, 0, 1};
    api.nvnCommandBufferClearColor(c, 0, black, NVN_CLEAR_COLOR_MASK_RGBA);

    NVNblendState bs;       api.nvnBlendStateSetDefaults(&bs);
    NVNcolorState cs;       api.nvnColorStateSetDefaults(&cs);
    NVNchannelMaskState ms; api.nvnChannelMaskStateSetDefaults(&ms);
    NVNpolygonState ps;     api.nvnPolygonStateSetDefaults(&ps);
    NVNdepthStencilState ds; api.nvnDepthStencilStateSetDefaults(&ds);
    NVNmultisampleState mss; api.nvnMultisampleStateSetDefaults(&mss);
    api.nvnCommandBufferBindBlendState(c, &bs);
    api.nvnCommandBufferBindColorState(c, &cs);
    api.nvnCommandBufferBindChannelMaskState(c, &ms);
    api.nvnCommandBufferBindPolygonState(c, &ps);
    api.nvnCommandBufferBindDepthStencilState(c, &ds);
    api.nvnCommandBufferBindMultisampleState(c, &mss);

    NVNvertexAttribState attr;
    api.nvnVertexAttribStateSetDefaults(&attr);
    api.nvnVertexAttribStateSetFormat(&attr, NVN_FORMAT_RGB32F, 0);
    api.nvnVertexAttribStateSetStreamIndex(&attr, 0);
    NVNvertexStreamState stream;
    api.nvnVertexStreamStateSetDefaults(&stream);
    api.nvnVertexStreamStateSetStride(&stream, 12);
    api.nvnCommandBufferBindVertexAttribState(c, 1, &attr);
    api.nvnCommandBufferBindVertexStreamState(c, 1, &stream);
    api.nvnCommandBufferBindVertexBuffer(c, 0, vb.address, vb.size);
    api.nvnCommandBufferBindProgram(c, prog.get(), NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    api.nvnCommandBufferDrawArrays(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3);
    app.end_and_submit(*cb);

    return app.present_and_capture(idx, px);
}

uintmax_t file_bytes(const fs::path& p, bool* exists) {
    std::error_code ec;
    const bool e = fs::exists(p, ec);
    if (exists) *exists = e;
    const uintmax_t n = e ? fs::file_size(p, ec) : 0;
    return ec ? 0 : n;
}

}  // namespace

// Run 1 records the triangle's pipeline into the key file; run 2 loads it, its SetShaders queues the pipeline on a worker and its draw
// takes the finished one.
NXTEST(key_file_written_and_reloaded) {
    if (!real_data_available()) { nxtest::skip("work/shader_cache not found"); return; }
    TempDir td;
    const fs::path keys = td.path / "pipeline_keys.bin", cache = td.path / "pipeline_cache.bin";
    PrewarmConfig cfg(keys, cache);
    App::Opts o;
    o.width = 64;
    o.height = 48;

    {
        App app;
        REQUIRE(app.init(o));
        std::vector<uint8_t> px;
        REQUIRE(draw_triangle(app, &px));
        check_triangle(px);
        const auto v = app.validation();
        CHECK_EQ(v.errors, 0ull);
        app.shutdown();
    }
    bool exists = false;
    const uintmax_t keys_bytes = file_bytes(keys, &exists);
    std::printf("    run 1: key file %llu bytes\n", static_cast<unsigned long long>(keys_bytes));
    CHECK(exists);
    CHECK(keys_bytes > 16);

    {
        App app;
        REQUIRE(app.init(o));
        const gpu::PrewarmStats before = gpu::prewarm_stats();
        std::vector<uint8_t> px;
        REQUIRE(draw_triangle(app, &px));
        check_triangle(px);
        const auto v = app.validation();
        CHECK_EQ(v.errors, 0ull);
        const gpu::PrewarmStats now = gpu::prewarm_stats();
        const gpu::PrewarmStats d = since(before);
        print_stats("run 2 (counters since its start)", d);
        CHECK(now.loaded >= 1);
        CHECK(d.queued >= 1);
        CHECK(d.built >= 1);
        CHECK(d.taken >= 1);
        CHECK(d.claimed + d.taken >= d.queued);
        CHECK_EQ(d.recorded, 0ull);
        app.shutdown();
    }
}

// With [nvn] prewarm = 0 the scene renders as usual, nothing is recorded and no key file is made.
NXTEST(disabled_by_config) {
    if (!real_data_available()) { nxtest::skip("work/shader_cache not found"); return; }
    TempDir td;
    const fs::path keys = td.path / "pipeline_keys.bin", cache = td.path / "pipeline_cache.bin";
    PrewarmConfig cfg(keys, cache);            // ends with prewarm = 1
    nxrt::config_set("nvn", "prewarm", "0");
    App::Opts o;
    o.width = 64;
    o.height = 48;

    App app;
    REQUIRE(app.init(o));
    const gpu::PrewarmStats before = gpu::prewarm_stats();
    std::vector<uint8_t> px;
    REQUIRE(draw_triangle(app, &px));
    check_triangle(px);
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    const gpu::PrewarmStats now = gpu::prewarm_stats();
    const gpu::PrewarmStats d = since(before);
    print_stats("disabled (counters since its start)", d);
    CHECK_EQ(d.recorded, 0ull);
    CHECK_EQ(d.queued, 0ull);
    CHECK_EQ(d.built, 0ull);
    CHECK_EQ(d.taken, 0ull);
    CHECK_EQ(d.waited, 0ull);
    CHECK_EQ(d.claimed, 0ull);
    CHECK(d.wait_ms == 0.0);
    CHECK(now.loaded == before.loaded);       // no key file is read either
    bool exists = true;
    file_bytes(keys, &exists);
    CHECK(!exists);
    app.shutdown();
}

// A key file of another record layout (the magic, then size 7 and 0) is ignored: the scene renders and nothing is loaded from it.
NXTEST(key_file_with_wrong_layout_is_ignored) {
    if (!real_data_available()) { nxtest::skip("work/shader_cache not found"); return; }
    TempDir td;
    const fs::path keys = td.path / "pipeline_keys.bin", cache = td.path / "pipeline_cache.bin";
    PrewarmConfig cfg(keys, cache);
    {
        std::ofstream f(keys, std::ios::binary);
        const char magic[8] = {'N', 'X', 'P', 'K', 'E', 'Y', 'S', '1'};
        const uint32_t size = 7, pad = 0;
        f.write(magic, 8);
        f.write(reinterpret_cast<const char*>(&size), 4);
        f.write(reinterpret_cast<const char*>(&pad), 4);
    }
    App::Opts o;
    o.width = 64;
    o.height = 48;

    App app;
    REQUIRE(app.init(o));
    const gpu::PrewarmStats before = gpu::prewarm_stats();
    std::vector<uint8_t> px;
    REQUIRE(draw_triangle(app, &px));
    check_triangle(px);
    const auto v = app.validation();
    CHECK_EQ(v.errors, 0ull);
    const gpu::PrewarmStats now = gpu::prewarm_stats();
    print_stats("wrong layout (counters since its start)", since(before));
    CHECK(now.loaded == before.loaded);       // the file was not read: nothing loaded from it
    app.shutdown();
}

// The pipeline cache is written by the saver thread while the process runs (it wakes every 2 s and saves when a pipeline is new).
NXTEST(cache_saved_while_running) {
    if (!real_data_available()) { nxtest::skip("work/shader_cache not found"); return; }
    TempDir td;
    const fs::path keys = td.path / "pipeline_keys.bin", cache = td.path / "pipeline_cache.bin";
    PrewarmConfig cfg(keys, cache);
    App::Opts o;
    o.width = 64;
    o.height = 48;

    App app;
    REQUIRE(app.init(o));
    std::vector<uint8_t> px;
    REQUIRE(draw_triangle(app, &px));
    check_triangle(px);

    // Still running: the app is not shut down while the file is awaited.
    const auto t0 = std::chrono::steady_clock::now();
    bool appeared = false;
    uintmax_t size = 0;
    for (int i = 0; i <= 60 && !appeared; ++i) {
        std::error_code ec;
        const uintmax_t n = fs::file_size(cache, ec);
        if (!ec && n > 0) {
            appeared = true;
            size = n;
            break;
        }
        std::this_thread::sleep_for(100ms);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("    pipeline cache %s after %.0f ms, %llu bytes\n", appeared ? "appeared" : "did not appear", ms, static_cast<unsigned long long>(size));
    CHECK(appeared);
    CHECK(size > 0);
    app.shutdown();
}

// should_save_pipeline_cache policy (#49 Intel igvk64 vkGetPipelineCacheData guard).
NXTEST(pipeline_cache_save_policy) {
    CHECK(!gpu::should_save_pipeline_cache("auto", 0x8086u));
    CHECK(!gpu::should_save_pipeline_cache("", 0x8086u));
    CHECK(gpu::should_save_pipeline_cache("auto", 0x1002u));
    CHECK(gpu::should_save_pipeline_cache("auto", 0x10DEu));
    CHECK(gpu::should_save_pipeline_cache("true", 0x8086u));
    CHECK(gpu::should_save_pipeline_cache("1", 0x8086u));
    CHECK(!gpu::should_save_pipeline_cache("false", 0x1002u));
    CHECK(!gpu::should_save_pipeline_cache("0", 0x10DEu));
}

// Runtime GPL cache handle is distinct from the persisted cache handle, and [nvn] pipeline_cache_save = 0 skips disk writes on real Vulkan.
NXTEST(cache_handles_separated_and_opt_out_respected) {
    TempDir td;
    const fs::path keys = td.path / "pipeline_keys.bin", cache = td.path / "pipeline_cache.bin";
    PrewarmConfig cfg(keys, cache);
    struct SaveCfg {
        std::string prev;
        explicit SaveCfg(const char* v) : prev(nxrt::config_get_str("nvn", "pipeline_cache_save", "auto")) {
            nxrt::config_set("nvn", "pipeline_cache_save", v);
        }
        ~SaveCfg() { nxrt::config_set("nvn", "pipeline_cache_save", prev.c_str()); }
    };

    {
        SaveCfg sc("0");
        App::Opts o;
        o.width = 64;
        o.height = 48;
        App app;
        REQUIRE(app.init(o));
        VkPipelineCache persisted = gpu::pipeline_cache_handle();
        VkPipelineCache gpl = gpu::pipeline_library_cache_handle();
        CHECK(persisted != VK_NULL_HANDLE);
        CHECK(gpl != VK_NULL_HANDLE);
        CHECK(persisted != gpl);
        gpu::note_pipeline_created(5.0, "test-gpl", false);
        CHECK(!gpu::pipeline_cache_dirty());
        gpu::note_pipeline_created(5.0, "test-whole", true);
        CHECK(!gpu::pipeline_cache_dirty());   // opted out by pipeline_cache_save = 0
        gpu::pipeline_cache_save();
        app.shutdown();
        std::error_code ec;
        CHECK(!fs::exists(cache, ec));
    }

    {
        SaveCfg sc("1");
        App::Opts o;
        o.width = 64;
        o.height = 48;
        App app;
        REQUIRE(app.init(o));
        CHECK(gpu::pipeline_cache_handle() != VK_NULL_HANDLE);
        gpu::note_pipeline_created(5.0, "test-gpl", false);
        CHECK(!gpu::pipeline_cache_dirty());   // non-persisted GPL part does not dirty disk cache
        gpu::note_pipeline_created(5.0, "test-whole", true);
        CHECK(gpu::pipeline_cache_dirty());
        gpu::pipeline_cache_save();
        CHECK(!gpu::pipeline_cache_dirty());
        app.shutdown();
        std::error_code ec;
        CHECK(fs::exists(cache, ec));
        CHECK(fs::file_size(cache, ec) > 0);
    }
}

// Saving the pipeline cache: a size nobody has the memory for, or above the limit, is an answer and not the end of the process.
NXTEST(pipeline_cache_of_any_size_is_read_or_refused) {
    using gpu::CacheRead;
    std::vector<char> out;
    size_t says = 5;
    auto get = [&](size_t* n, void* to) {
        if (to) std::memset(to, 7, *n);
        else *n = says;
        return VK_SUCCESS;
    };
    CHECK(gpu::read_pipeline_cache(get, 100, &out) == CacheRead::Ok);
    CHECK_EQ(out.size(), size_t{5});
    CHECK_EQ(static_cast<int>(out[4]), 7);
    says = 101;
    CHECK(gpu::read_pipeline_cache(get, 100, &out) == CacheRead::TooBig);
    says = size_t{1} << 62;
    CHECK(gpu::read_pipeline_cache(get, ~0ull, &out) == CacheRead::NoMemory);
    says = ~size_t{0};
    CHECK(gpu::read_pipeline_cache(get, ~0ull, &out) == CacheRead::NoMemory);
    says = 0;
    CHECK(gpu::read_pipeline_cache(get, 100, &out) == CacheRead::Failed);
    // The file: what is there but cannot be read is not the same as no file, or the next save would put an almost empty one in its place.
    const std::string at = (fs::temp_directory_path() / ("nxrt_cache_read_" + std::to_string(GetCurrentProcessId()))).string();
    std::error_code ec;
    fs::remove_all(at, ec);
    CHECK(gpu::read_cache_file(at, 100, &out) == CacheRead::Ok && out.empty());
    std::ofstream(at, std::ios::binary) << "12345";
    CHECK(gpu::read_cache_file(at, 100, &out) == CacheRead::Ok && out.size() == 5);
    CHECK(gpu::read_cache_file(at, 4, &out) == CacheRead::TooBig && out.empty());
    fs::remove(at, ec);
    fs::create_directory(at, ec);
    CHECK(gpu::read_cache_file(at, 1u << 30, &out) == CacheRead::Failed && out.empty());
    fs::remove(at, ec);
}

NXTEST(a_damaged_cache_file_stays_away_from_the_driver) {
    using gpu::CacheFile;
    VkPhysicalDeviceProperties card = {}, other = {};
    card.vendorID = 1, card.deviceID = 2, card.pipelineCacheUUID[3] = 7;
    other = card;
    other.pipelineCacheUUID[3] = 8;
    VkPipelineCacheHeaderVersionOne v = {sizeof v, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, 1, 2, {}};
    v.pipelineCacheUUID[3] = 7;
    std::vector<char> body(1003, 'b');
    std::memcpy(body.data(), &v, sizeof v);
    const gpu::CacheFileHead h = gpu::cache_file_head(body.data(), body.size());
    std::vector<char> file(reinterpret_cast<const char*>(&h), reinterpret_cast<const char*>(&h) + sizeof h);
    file.insert(file.end(), body.begin(), body.end());
    std::vector<char> d = file;
    CHECK(gpu::check_cache_file(&d, card) == CacheFile::Ok);
    CHECK(d == body);
    d = body;                                              // a file of an earlier version
    CHECK(gpu::check_cache_file(&d, card) == CacheFile::Ok);
    d = file;
    CHECK(gpu::check_cache_file(&d, other) == CacheFile::OtherDriver);
    for (const size_t at : {sizeof h + 40, file.size() - 1, sizeof h - 1}) {
        d = file;
        d[at] ^= 1;
        CHECK_MSG(gpu::check_cache_file(&d, card) == CacheFile::Damaged, std::to_string(at));
    }
    for (const size_t n : {size_t{0}, size_t{5}, sizeof h, file.size() - 1}) {
        d.assign(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(n));
        CHECK_MSG(gpu::check_cache_file(&d, card) == CacheFile::Damaged, std::to_string(n));
    }
}

NXTEST(reflex_timings_need_revision_two) {
    CHECK(!nxrt::gfx::reflex_has_timings(1));      // four arguments there
    CHECK(nxrt::gfx::reflex_has_timings(2));
}

// The key file by itself, with shader hashes no cache knows (nothing is built): a record cut short goes before others are appended, a record no
// pipeline can have is left out, and records that could not be written are written with the next ones.
NXTEST(key_file_survives_damage) {
    TempDir td;
    const fs::path keys = td.path / "later" / "pipeline_keys.bin", cache = td.path / "pipeline_cache.bin";
    PrewarmConfig cfg(keys, cache);
    App app;
    App::Opts o;
    o.width = 64;
    o.height = 48;
    REQUIRE(app.init(o));
    gpu::prewarm_shutdown();
    nxrt::nvn::be::ShaderInfo vs;
    vs.hash = "00000000000000a1";
    auto key = [&](uint32_t format, uint32_t binding) {
        gpu::GraphicsKey k;
        std::memset(static_cast<void*>(&k), 0, sizeof k);
        k.stage[0] = &vs;
        k.color_count = 1;
        k.color_format[0] = format;
        k.samples = 1;
        k.attr_count = 1;
        k.attr[0].format = VK_FORMAT_R32G32B32_SFLOAT;
        k.attr[0].binding = static_cast<decltype(k.attr[0].binding)>(binding);
        return k;
    };
    auto run = [&](std::initializer_list<gpu::GraphicsKey> record) {   // one run of the game; how many keys the file gave it
        gpu::prewarm_init();
        const uint64_t loaded = gpu::prewarm_stats().loaded;
        for (const gpu::GraphicsKey& k : record) gpu::prewarm_record(k);
        gpu::prewarm_shutdown();
        return loaded;
    };
    bool exists = true;
    gpu::prewarm_init();
    gpu::prewarm_record(key(VK_FORMAT_R8G8B8A8_UNORM, 0));
    gpu::flush_caches();                       // the folder is not there yet
    file_bytes(keys, &exists);
    CHECK(!exists);
    std::error_code ec;
    fs::create_directories(keys.parent_path(), ec);
    gpu::prewarm_record(key(VK_FORMAT_R8G8B8A8_SRGB, 0));
    gpu::prewarm_shutdown();
    const uintmax_t two = file_bytes(keys, &exists);
    CHECK(exists);
    const uintmax_t rec = (two - 16) / 2;
    CHECK_EQ(run({}), 2ull);
    {
        std::ofstream f(keys, std::ios::binary | std::ios::app);
        f.write("cut short", 9);
    }
    CHECK_EQ(run({key(VK_FORMAT_R16G16B16A16_SFLOAT, 0)}), 2ull);
    CHECK_EQ(file_bytes(keys, &exists), two + rec);
    CHECK_EQ(run({key(VK_FORMAT_R32_SFLOAT, 200)}), 3ull);
    CHECK_EQ(file_bytes(keys, &exists), two + 2 * rec);
    CHECK_EQ(run({}), 3ull);                   // the one with binding 200 is no pipeline
    app.shutdown();
}
