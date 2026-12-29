// SPDX-License-Identifier: GPL-3.0-or-later
// Shaders for tests that need no game data: small GLSL programs (tests/gfx/synth), named and bound the way translated shaders are, behind made-up
// NVN code blocks. The first use writes a shader cache with them into a temporary folder and opens it as the process's cache, so programs, draws
// and dispatches run through the whole back end. Ask for a shader before App::init(). Null: a cache of the machine is configured (NXRT_NVN_SHADER_CACHE)
// or was opened by an earlier test of this process; such a test skips. When the cache could not be made, find() also records a failure.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#include "nvn_app.h"
#include "nxrt/config.h"

namespace nvnapp {

struct SynthEntry {
    const char* name;
    const uint32_t* words;
    size_t count;
    const char* resources;
};
#include "synth/synth_shaders.inc"

class SynthShaders {
public:
    static SynthShaders& get() {
        static SynthShaders s;
        return s;
    }
    const App::ShaderBlob* find(const std::string& name) const {
        if (broken_) nxtest::fail(__FILE__, __LINE__, "synthetic shader cache", "could not be made in " + dir_.string());
        const auto it = blobs_.find(name);
        return ok_ && it != blobs_.end() ? &it->second : nullptr;
    }
    ~SynthShaders() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

private:
    SynthShaders() {
        if (std::getenv("NXRT_NVN_SHADER_CACHE")) return;
        dir_ = std::filesystem::temp_directory_path() / ("nxrt_synth_" + std::to_string(GetCurrentProcessId()));
        const std::string cache = (dir_ / "spirv").string();
        std::error_code ec;
        std::filesystem::create_directories(cache, ec);
        // what the back end keeps between runs goes there too: every run starts without it
        nxrt::config_set("nvn", "shader_order", (dir_ / "shader_order.txt").string().c_str());
        nxrt::config_set("nvn", "pipeline_cache", (dir_ / "pipeline_cache.bin").string().c_str());
        nxrt::config_set("nvn", "pipeline_keys", (dir_ / "pipeline_keys.bin").string().c_str());
        nxrt::config_set("nvn", "shader_cache", cache.c_str());
        std::ofstream tsv(cache + "/results.tsv", std::ios::binary);
        tsv << "hash\tresources\n";
        for (const SynthEntry& e : kSynthShaders) {
            App::ShaderBlob b;
            b.code.assign(256, 0);
            std::snprintf(reinterpret_cast<char*>(b.code.data()), b.code.size(), "synthetic shader %s", e.name);
            b.control.assign(0x880, 0);
            const auto put = [&](size_t at, uint32_t v) { std::memcpy(b.control.data() + at, &v, 4); };
            const std::string n = e.name;
            const bool comp = n.ends_with(".comp");
            put(0, 0x98761234u);
            put(0x6f8, 256);                       // program size
            put(0x704, 256);                       // code size
            put(0x714, comp ? 5 : n.ends_with(".frag") ? 1 : 0);
            put(0x748, comp ? 64 : 0);
            put(0x74c, comp ? 1 : 0);
            put(0x750, comp ? 1 : 0);
            b.hash = nxrt::nvn::be::shader_hash(b.code.data(), 256);
            b.stage = comp ? "compute" : n.ends_with(".frag") ? "fragment" : "vertex";
            std::ofstream(cache + "/" + b.hash + ".spv", std::ios::binary).write(reinterpret_cast<const char*>(e.words), static_cast<std::streamsize>(e.count * 4));
            tsv << b.hash << '\t' << e.resources << '\n';
            blobs_.emplace(n, std::move(b));
        }
        tsv.close();
        const bool open = nxrt::nvn::be::shader_cache().is_open();
        ok_ = open && nxrt::nvn::be::shader_cache().dir() == cache;
        broken_ = !open || !tsv;
    }
    std::filesystem::path dir_;
    std::map<std::string, App::ShaderBlob> blobs_;
    bool ok_ = false, broken_ = false;
};

inline const App::ShaderBlob* synth(const char* name) { return SynthShaders::get().find(name); }

// Every fixed-function state a draw needs, at its defaults, no culling.
inline void default_states(App& app, NVNcommandBuffer* c) {
    auto& api = app.api;
    NVNpolygonState ps;
    api.nvnPolygonStateSetDefaults(&ps);
    api.nvnPolygonStateSetCullFace(&ps, NVN_FACE_NONE);
    api.nvnCommandBufferBindPolygonState(c, &ps);
    NVNblendState bs;
    api.nvnBlendStateSetDefaults(&bs);
    api.nvnCommandBufferBindBlendState(c, &bs);
    NVNcolorState cs;
    api.nvnColorStateSetDefaults(&cs);
    api.nvnCommandBufferBindColorState(c, &cs);
    NVNchannelMaskState ms;
    api.nvnChannelMaskStateSetDefaults(&ms);
    api.nvnCommandBufferBindChannelMaskState(c, &ms);
    NVNdepthStencilState ds;
    api.nvnDepthStencilStateSetDefaults(&ds);
    api.nvnCommandBufferBindDepthStencilState(c, &ds);
    NVNmultisampleState mss;
    api.nvnMultisampleStateSetDefaults(&mss);
    api.nvnCommandBufferBindMultisampleState(c, &mss);
}

inline void set_target(App& app, NVNcommandBuffer* c, NVNtexture* color, NVNtexture* depth, int w, int h) {
    app.api.nvnCommandBufferSetRenderTargets(c, color ? 1 : 0, color ? &color : nullptr, nullptr, depth, nullptr);
    app.api.nvnCommandBufferSetViewport(c, 0, 0, w, h);
    app.api.nvnCommandBufferSetScissor(c, 0, 0, w, h);
}

}  // namespace nvnapp
