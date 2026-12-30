// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/runtime.h"

#ifdef __GLIBC__
#include <malloc.h>
#include <pthread.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/dispatch.h"
#include "nxrt/eh.h"
#include "nxrt/ftrace.h"
#include "nxrt/gauge.h"
#include "nxrt/hooks.h"
#include "nxrt/ipc.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memguard.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/movie.h"
#include "nxrt/movie_vdec.h"
#include "nxrt/video_codec.h"
#include "nxrt/nxmodule.h"
#include "nxrt/services.h"
#include "nxrt/svc.h"
#include "nxrt/symbols.h"
#include "nxrt/timestep.h"
#include "nxrt/tt.h"
#ifndef _WIN32
#include "nxrt/win_compat.h"
#endif

namespace nxrt {
void install_switch2_hle();   // src/core/switch2.cpp
void trace_sites_install();   // src/diag/trace_sites.cpp
namespace {
#ifdef __GLIBC__
// glibc raises its limit for blocks with a mapping of their own (to 32 MB) as larger ones are freed. Big short-lived buffers then lie
// between small blocks and leave gaps the heap keeps: Metroid-Dread-Recomp 3f99e4b6 saw 0.3 GB in 43 minutes, and fixed the limit at 1 MB.
// That has a price, every such buffer is mapped and faulted in anew (8 threads doing nothing else: 5 times slower), so it is a setting, and
// one line every ten minutes says how much the heap holds without using it.
void heap_setup() {
    if (const int64_t mb = config_get_int("memory", "large_block_mb", 0); mb > 0) {
        mallopt(M_MMAP_THRESHOLD, static_cast<int>(std::min<int64_t>(mb, 32) << 20));
        mallopt(M_TRIM_THRESHOLD, 64 << 20);
        NXLOG_I("runtime", "heap: blocks of %lld MB and more get a mapping of their own", static_cast<long long>(std::min<int64_t>(mb, 32)));
    }
    if (const int64_t minutes = config_get_int("memory", "heap_log_minutes", 10); minutes > 0) {
        std::thread([minutes] {
            pthread_setname_np(pthread_self(), "nxrt-heaplog");
            for (;;) {
                std::this_thread::sleep_for(std::chrono::minutes(minutes));
                const struct mallinfo2 m = mallinfo2();
                NXLOG_I("runtime", "heap: %zu MB in use, %zu MB free inside it, %zu MB in blocks of their own", m.uordblks >> 20, m.fordblks >> 20, m.hblkhd >> 20);
            }
        }).detach();
    }
}
#else
void heap_setup() {}
#endif

std::mutex g_lock;
bool g_up = false;
}  // namespace

bool init(const InitOptions& opt) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (g_up) return true;
    const char* ini = opt.ini_path ? opt.ini_path : std::getenv("NXRT_INI");
    config_load_file(ini && *ini ? ini : "nxrt.ini");
    LogOptions lo;
    lo.path = opt.log_path;
    log_init(lo);
    NXLOG_I("runtime", "nxrt starting (ABI %s)", abi_source());
    // Which file the settings came from. The path is resolved from the working directory unless --ini/NXRT_INI says
    // otherwise, and a launcher that starts the game elsewhere silently loses every ini setting ([system] language
    // included) - measured 2026-11-18, so the line stays.
    NXLOG_I("config", "file: '%s'", config_file_path().c_str());
    heap_setup();
    kernel::sched_fine_timer();
    {
        const std::string lang = config_get_str("system", "language", "<none>");
        const char* env = std::getenv("NXRT_SYSTEM_LANGUAGE");
        NXLOG_I("config", "[system] language = '%s', NXRT_SYSTEM_LANGUAGE = '%s'", lang.c_str(), env ? env : "<unset>");
    }
    if (opt.load_symbols) {
        const size_t n = symbols_load_map();
        const size_t g = symbols_guest_count();
        const std::string maps = symbols_maps_report();
        if (!n || maps.empty()) {
            NXLOG_I("runtime", "host symbols: no map beside the exe, in the folder its PDB names, or beside the runtime DLL: host frames show module+offset only");
        } else {
            NXLOG_I("runtime", "host symbols: %zu in %s", n, maps.c_str());
            // A map that was found can still be the wrong one. One line says whether it resolves a function of this very
            // module, so a stale map shows up in every log instead of in the one dump that needed it.
            NXLOG_I("runtime", "host symbols: self-check %s", symbols_self_check().c_str());
        }
        if (!g) {
            NXLOG_I("runtime", "guest names: none (lifted frames stay f_<VA>; tools/build/guest-symbols.ps1 writes them)");
        } else {
            NXLOG_I("runtime", "guest names: %zu", g);
        }
    }
    if (opt.crash_handler) crash_install();
    if (opt.memory_init && !mem::init()) {
        NXLOG_E("runtime", "address-space layout could not be reserved");
        return false;             // nothing runs without it, and shutdown() would not stop the threads started below
    }
#ifndef _WIN32
    NXLOG_I("runtime", "memory writes are found through %s", nxrt_write_watch_method());
#endif
    svc_init();
    kernel::install_spin_hint();
    kernel::starvation_guard_start();
    if (opt.services) {
        services::register_all();
        kernel::install_busy_mutex_hle();   // the SDK's spin lock yields under the console core model
        // Native host implementations for standard ISO C memory/string routines exported by sdk.
        for (const auto& e : std::initializer_list<std::pair<const char*, HleFn>>{
                 {"memset", [](::Ctx* c) {
                     if (c->x[2]) std::memset(reinterpret_cast<void*>(c->x[0]), static_cast<int>(c->x[1] & 0xFF), static_cast<size_t>(c->x[2]));
                 }},
                 {"memcpy", [](::Ctx* c) {
                     if (c->x[2]) std::memmove(reinterpret_cast<void*>(c->x[0]), reinterpret_cast<const void*>(c->x[1]), static_cast<size_t>(c->x[2]));
                 }},
                 {"memmove", [](::Ctx* c) {
                     if (c->x[2]) std::memmove(reinterpret_cast<void*>(c->x[0]), reinterpret_cast<const void*>(c->x[1]), static_cast<size_t>(c->x[2]));
                 }},
                 {"memcmp", [](::Ctx* c) {
                     const int r = c->x[2] ? std::memcmp(reinterpret_cast<const void*>(c->x[0]), reinterpret_cast<const void*>(c->x[1]), static_cast<size_t>(c->x[2])) : 0;
                     c->x[0] = static_cast<uint64_t>(static_cast<int64_t>(r));
                 }},
                 {"strlen", [](::Ctx* c) {
                     c->x[0] = static_cast<uint64_t>(std::strlen(reinterpret_cast<const char*>(c->x[0])));
                 }},
             }) {
            hle_register(e.first, e.second);
            module_override_symbol(e.first);
        }
        media::install_movie_hle();   // movie:: on Media Foundation ([media] movie = off keeps the library in subsdk0); Switch 1 only
        media::install_video_codec_hle();   // Switch 2: nn::codec VP9/VP8 decoders + fences on libvpx (src/media/video_codec.cpp)
        media::install_movie_decoder_hle();   // Switch 2: movie::VideoDecoder on dav1d for AV1 movies (src/media/movie_vdec.cpp)
        install_switch2_hle();        // Switch 2: the GPU driver boot answers on the host (src/core/switch2.cpp)
        trace_sites_install();        // [diag] trace_sites: bring-up register probes at mid hook sites (src/diag/trace_sites.cpp)
    }
    if (opt.memguard) memguard_start();
    if (opt.watchdog) watchdog_start();
    config_log_effective();
    hitch_start();              // frame summary every 10 s and a line per frame over 50 ms ([diag] hitch_log / hitch_summary_s / hitch_ms); on by default
    soak_start();               // gauge sampler ([diag] soak_csv); a no-op when unset
    prof_sampler_start();       // sampling profiler ([prof] sample_hz); a no-op when unset
    ft::start_from_config();    // frame trace ([prof] trace); a no-op when unset
    tt::init();                 // test tooling (deterministic mode, scripted runs, traces); a no-op unless a [test] key asks for it
    timestep::init();           // real-time frame step for the game ([time] section; the hooks do nothing until the lifted game calls them)
    g_up = true;
    return true;
}

std::string summary() {
    std::string s;
    s += svc_summary() + "\n";
    s += ipc::ipc_summary();
    s += "audio: " + audio::stats_report() + "\n";
    size_t stubs = 0, called_stubs = 0;
    for (auto& h : hle_list()) {
        stubs += h.stub;
        if (h.stub && h.calls) {
            called_stubs++;
            s += "hle stub called " + std::to_string(h.calls) + "x: " + h.name + "\n";
        }
    }
    s += "hle: " + std::to_string(hle_count()) + " thunks, " + std::to_string(stubs) + " logging stubs (" + std::to_string(called_stubs) + " called)\n";
    {
        eh::Stats e = eh::stats();
        s += "lifted modules: " + std::to_string(nxmodules().size()) + ", imports through the registry: " + std::to_string(import_calls()) + ", site hooks: " +
             std::to_string(hook_count()) + " (calls: inline " + std::to_string(hook_site_calls(HookKind::Inline)) + ", mid " + std::to_string(hook_site_calls(HookKind::Mid)) +
             ", entry " + std::to_string(hook_site_calls(HookKind::Entry)) + ")\n";
        s += "c++ exceptions: " + std::to_string(e.raised) + " raised, " + std::to_string(e.resumed) + " resumed, " + std::to_string(e.caught) + " caught, " +
             std::to_string(e.cleanups) + " cleanup landings, " + std::to_string(e.uncaught) + " uncaught, " + std::to_string(e.frames_walked) + " frames walked\n";
    }
    s += "lifted functions: " + std::to_string(fn_count()) + ", modules: " + std::to_string(modules().size()) + ", live threads: " +
         std::to_string(kernel::thread_count_running()) + ", handles open: " + std::to_string(kernel::handle_count()) + "\n";
    return s;
}

void shutdown() {
    std::lock_guard<std::mutex> lk(g_lock);
    if (!g_up) return;
    NXLOG_I("runtime", "end-of-run summary:\n%s", summary().c_str());
    timestep::shutdown();
    tt::shutdown();
    ft::stop();                 // the trace's last second, and its threads
    prof_sampler_stop();
    soak_stop();
    hitch_stop();
    watchdog_stop();
    kernel::starvation_guard_stop();
    memguard_stop();
    log_flush();
    g_up = false;
}

bool initialised() {
    std::lock_guard<std::mutex> lk(g_lock);
    return g_up;
}

}  // namespace nxrt
