// SPDX-License-Identifier: GPL-3.0-or-later
// The start of every game (nxrt/host.h). Put together from the start-up files of the Xenoblade ports (weile10000, leitoga and others, GPL-3.0),
// which came from fefw-recomp's launcher: CREDITS.md.
#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include "nxrt/host.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "host_internal.h"
#include "input_script.h"
#include "live_input.h"
#include "nxrt/boot_progress.h"
#include "nxrt/config.h"
#include "nxrt/dispatch.h"
#include "nxrt/frame_limiter.h"
#include "nxrt/game.h"
#include "nxrt/gfx.h"
#include "nxrt/host_path.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/module.h"
#include "nxrt/nvn.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/nxmodule.h"
#include "nxrt/platform.h"
#include "nxrt/play.h"
#include "nxrt/runtime.h"

namespace nxrt::host {
namespace {

Context g_ctx;
std::string g_prefix;

[[noreturn]] void die(const char* fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    NXLOG_E("boot", "%s", msg);
    log_flush();
    const char* id = game::info().id;
    std::fprintf(stderr, "%s: %s\n", *id ? id : "game", msg);
#ifdef _WIN32
    if (!g_ctx.headless && !::GetConsoleWindow()) ::MessageBoxA(nullptr, msg, game::info().title, MB_OK | MB_ICONERROR);   // started by a double click
#endif
    std::fflush(nullptr);
    std::_Exit(2);          // no destructors: the runtime's threads are still running
}

struct Args {
    std::string exefs, log, entry, programs;
    bool headless = false, prepare = false, force = false;
};

Args parse(int argc, char** argv, const Game& game) {
    Args a;
    for (int i = 1; i < argc; i++) {
        const auto is = [&](const char* n) { return !std::strcmp(argv[i], n); };
        const auto value = [&](const char* n) { return is(n) && i + 1 < argc; };
        if (value("--exefs")) a.exefs = argv[++i];
        else if (value("--log")) a.log = argv[++i];
        else if (value("--entry")) a.entry = argv[++i];
        else if (value("--programs")) a.programs = argv[++i];
        else if (value("--gfx")) {
            const std::string m = argv[++i];
            if (m != "window" && m != "headless") die("--gfx is window or headless, not %s", m.c_str());
            a.headless = m == "headless";
        }
        else if (value("--link")) ++i;   // old launch scripts pass "--link host", the only way there is
        else if (is("--prepare-shaders")) a.prepare = true;
        else if (is("--force-prepare")) a.force = true;
        else die("unknown argument %s\nusage: [--exefs DIR] [--gfx window|headless] [--log FILE] [--entry MODULE] "
                 "[--prepare-shaders [--force-prepare] [--programs FILE]]", argv[i]);
    }
    if (a.exefs.empty()) {
        const char* e = env("EXEFS");
        a.exefs = e && *e ? e : game.exefs ? game.exefs : "exefs";
    }
    while (a.exefs.size() > 1 && (a.exefs.back() == '\\' || a.exefs.back() == '/')) a.exefs.pop_back();
    if (a.log.empty()) a.log = game.log_file ? std::string(game.log_file) : std::string(*game::info().id ? game::info().id : "game") + ".log";
    if (a.entry.empty()) a.entry = game.entry;
    return a;
}

#ifdef _WIN32
// The icon built into the exe (resource 1), else icon.ico beside it, and a black window until the first picture.
void dress_window() {
    const HWND hwnd = static_cast<HWND>(platform::native_hwnd());
    if (!hwnd) return;
    ::SetClassLongPtrW(hwnd, GCLP_HBRBACKGROUND, reinterpret_cast<LONG_PTR>(::GetStockObject(BLACK_BRUSH)));
    const auto load = [](int cx, int cy) {
        HANDLE h = ::LoadImageW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
        if (!h) {
            wchar_t exe[MAX_PATH] = {};
            ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
            const std::wstring ico = (std::filesystem::path(exe).parent_path() / L"icon.ico").wstring();
            h = ::LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, cx, cy, LR_LOADFROMFILE);
        }
        return static_cast<HICON>(h);
    };
    if (const HICON big = load(::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON))) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big));
        ::SetClassLongPtrW(hwnd, GCLP_HICON, reinterpret_cast<LONG_PTR>(big));
    }
    if (const HICON sm = load(::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON))) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(sm));
        ::SetClassLongPtrW(hwnd, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(sm));
    }
    if (const HDC hdc = ::GetDC(hwnd)) {
        RECT rc{};
        ::GetClientRect(hwnd, &rc);
        ::FillRect(hdc, &rc, static_cast<HBRUSH>(::GetStockObject(BLACK_BRUSH)));
        ::ReleaseDC(hwnd, hdc);
    }
}
#else
void dress_window() {}
#endif

void open_window(const play::DisplayConfig& disp) {
    platform::init();
    platform::WindowDesc wd;
    wd.title = game::info().title;
    const bool fullscreen = disp.window_mode == "borderless" || disp.window_mode == "exclusive";
    int w = static_cast<int>(config_get_int("gfx", "window_width", 0)), h = static_cast<int>(config_get_int("gfx", "window_height", 0));
    const char* from = "[gfx] window_width/height";
    if (!fullscreen && (w <= 0 || h <= 0) && disp.width >= 320 && disp.height >= 240) {
        w = disp.width;
        h = disp.height;
        from = "the settings";
    }
    if (fullscreen || w <= 0 || h <= 0) {
        w = h = 0;
#ifdef _WIN32
        w = ::GetSystemMetrics(SM_CXSCREEN);
        h = ::GetSystemMetrics(SM_CYSCREEN);
#endif
        if (w < 320 || h < 240) { w = 1280; h = 720; }   // full screen takes the desktop's size later anyway
        if (!fullscreen && h > 1440) {                   // a window at most 1440 lines high: a 4K one fills the video memory at the first start
            w = (std::max)(320, static_cast<int>(static_cast<long long>(w) * 1440 / h));
            h = 1440;
        }
        from = "the display";
    }
    wd.width = w;
    wd.height = h;
    NXLOG_I("boot", "window %dx%d (%s, size from %s)", w, h, disp.window_mode.c_str(), from);
    if (!platform::create_window(wd)) die("cannot create the window");
    dress_window();
}

std::shared_ptr<LiveInput> start_input(const Game& game) {
    auto src = std::make_shared<LiveInput>();
    src->renderer = g_ctx.renderer;
    src->menu_parts = game.menu_parts;
    src->menu_dump = game.menu_dump;
    src->mouse_touch = game.mouse_touch;
    hid::InputSnapshot snap{};
    snap.npad[0].connected = true;
    snap.npad[0].style = hid::NpadStyle::FullKey;
    snap.npad[9].connected = true;                       // the handheld slot stays a valid pad too
    snap.npad[9].style = hid::NpadStyle::Handheld;
    src->set(snap);
    route_origin(std::chrono::steady_clock::now());      // one clock for recorded and replayed input
    hid::set_input_source(src);                          // after play::start, which installs its own
    if (const char* s = env("PRESS")) press_start(src, s);
    if (const char* s = env("ROUTE")) route_start(src, s);
    return src;
}

void load_modules(const Game& game, const std::string& exefs) {
    boot::g_modules_total.store(static_cast<uint64_t>(game.module_count));
    for (int i = 0; i < game.module_count; i++) {
        const Module& g = game.modules[i];
        const std::string path = host_path_any_case(exefs + "/" + g.file);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
            die("%s is missing. --exefs names the folder with the ExeFS of your own copy of the game.", path.c_str());
        LoadOptions lo;
        lo.name = g.file;
        lo.base = g.nx->base;
        std::string err;
        nxrt::Module* m = module_load_nso_file(path.c_str(), lo, &err);
        if (!m) die("cannot load %s: %s", path.c_str(), err.c_str());
        if (m->base() != g.nx->base)
            die("module %s is at 0x%llx, but its code was recompiled for 0x%llx", g.file, static_cast<unsigned long long>(m->base()),
                static_cast<unsigned long long>(g.nx->base));
        // Translated code holds the addresses of one version's data: another update of the game would run on data that has moved.
        if (const std::string other = nxmodule_other_build(*m, *g.nx, g.build_id); !other.empty()) {
            const std::string why = std::string(g.file) + " in " + exefs + " is from another version of the game than this port was made from (" + other +
                                    "). Use the ExeFS of the version the port names, or build the port again from yours.";
            if (!config_get_bool("boot", "any_build", false)) die("%s", why.c_str());
            NXLOG_W("boot", "%s Going on because of [boot] any_build.", why.c_str());
        }
        const RegResult r = nxmodule_register(m, g.nx, *g.abi);
        if (!r.ok()) die("the recompiled module %s was refused: %s", g.file, r.message.c_str());
        NXLOG_I("boot", "module %s at 0x%llx", g.file, static_cast<unsigned long long>(m->base()));
        boot::g_modules_done.fetch_add(1);
    }
}

void check(const Game& game) {
    if (!game.register_game) die("host::Game::register_game is not set");
    if (!game.modules || game.module_count <= 0) die("the game has no recompiled modules");
}

}  // namespace

const Context& context() { return g_ctx; }

bool Context::has(const char* module) const {
    for (int i = 0; i < module_count; i++)
        if (!std::strcmp(modules[i].file, module)) return true;
    return false;
}

uint64_t Context::base(const char* module) const {
    for (int i = 0; i < module_count; i++)
        if (!std::strcmp(modules[i].file, module)) return modules[i].nx->base;
    die("the game has no module %s", module);
}

const char* env(const char* what) {
    if (const char* v = std::getenv((std::string("NX_") + what).c_str())) return v;
    return g_prefix.empty() ? nullptr : std::getenv((g_prefix + "_" + what).c_str());
}

void set_defaults(const Default* list, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (!config_has(list[i].section, list[i].key)) config_set(list[i].section, list[i].key, list[i].value);
}

int run(int argc, char** argv, const Game& game) {
    check(game);
    g_prefix = game.env_prefix ? game.env_prefix : "";
    game.register_game();                                // before init, which reads the title's facts
    const Args args = parse(argc, argv, game);
    g_ctx.headless = args.headless || args.prepare;

    InitOptions opt;
    opt.log_path = args.log.c_str();
    if (!init(opt)) die("the runtime could not start: the game's address range is taken");
    play::load();                                        // before the window and the device: size, HDR and latency settings
    const play::DisplayConfig disp = play::display();
    if (game.configure) game.configure();

    g_ctx.modules = game.modules;
    g_ctx.module_count = game.module_count;

    // ---- graphics ----
    nvn::install();
    if (!g_ctx.headless) open_window(disp);
    std::string err;
    gfx::DeviceDesc dd;
    dd.headless = g_ctx.headless ? 1 : 0;
    std::unique_ptr<gfx::Device> device = gfx::Device::create(dd, &err);
    if (!device) die("graphics device: %s", err.c_str());
    gfx::RendererDesc rd;
    const int64_t hw = config_get_int("gfx", "window_width", 0), hh = config_get_int("gfx", "window_height", 0);
    rd.headless_width = hw >= 320 && hw <= 7680 ? static_cast<uint32_t>(hw) : 1280;
    rd.headless_height = hh >= 240 && hh <= 4320 ? static_cast<uint32_t>(hh) : 720;
    std::unique_ptr<gfx::Renderer> renderer = gfx::Renderer::create(*device, rd, &err);
    if (!renderer) die("renderer: %s", err.c_str());
    // Full screen only once device and swapchain exist: on Windows display hooks can hang on a borderless window nobody serves yet.
    if (!g_ctx.headless) {
        if (disp.window_mode == "borderless") platform::set_fullscreen(platform::FullscreenMode::Borderless);
        else if (disp.window_mode == "exclusive") platform::set_fullscreen(platform::FullscreenMode::Exclusive);
    }
    g_ctx.renderer = renderer.get();
    g_ctx.limiter = play::limiter();

    const auto close = [&](int code) {
        nvn::shutdown_backend();
        renderer.reset();
        device.reset();
        if (!g_ctx.headless) platform::shutdown();
        shutdown();
        return code;
    };
    nvn::BackendDesc bd;
    bd.device = device.get();
    bd.renderer = renderer.get();
    bd.limiter = g_ctx.limiter;
    bd.keep_aspect = disp.keep_aspect;
    if (game.graphics_ready) game.graphics_ready(g_ctx);
    if (!nvn::install_backend(bd)) die("the NVN back end did not start (see %s)", args.log.c_str());
    if (args.prepare) return close(run_shader_prepare(false, args.force, args.programs) ? 0 : 1);
    if (!g_ctx.headless && config_get_bool("nvn", "auto_prepare", true)) {
        bool cancelled = false;
        run_shader_prepare(true, args.force, args.programs, &cancelled);
        if (cancelled || platform::quit_requested()) return close(0);
    }
    play::StartOptions po;
    po.device = device.get();
    po.renderer = renderer.get();
    po.window = !g_ctx.headless;
    po.overlay = !g_ctx.headless;
    po.external_frame_boundary = game.external_frame_boundary;
    play::start(po);
    std::shared_ptr<LiveInput> input;
    if (game.input == Input::Live) input = start_input(game);

    // ---- the game's code ----
    config_set("boot", "link", "host");
    config_set("boot", "guest_relinks", args.entry == "rtld" || game.relocates_itself ? "1" : "0");   // it relocates the images again itself
    if (game::info().program_id) {
        char id[32];
        std::snprintf(id, sizeof id, "0x%016llx", static_cast<unsigned long long>(game::info().program_id));
        if (!config_has("process", "program_id")) config_set("process", "program_id", id);
    }
    load_modules(game, args.exefs);
    if (std::string why; !ro::declare(game.nros, static_cast<size_t>(game.nro_count), &why)) die("%s", why.c_str());
    if (game.hooks) game.hooks(g_ctx);
    read_code_ahead();
    // Games reach NVN through nvnBootstrapLoader alone, which their sdk exports: the host's takes its place.
    module_override_symbol("nvnBootstrapLoader");
    if (const uint64_t def = nxmodule_find_export("nvnBootstrapLoader"))
        if (const HleFn fn = hle_lookup("nvnBootstrapLoader")) fn_register(def, fn);
    if (!module_link_all()) die("linking the modules failed (see %s)", args.log.c_str());

    // ---- the first instruction: x0 = 0, x1 = the main thread's handle, as the kernel starts a process ----
    const uint64_t stack = kernel::main_stack_size();
    g_ctx.main_thread_handle = kernel::main_thread_adopt(stack, "main");
    if (!g_ctx.main_thread_handle) die("cannot create the main thread");
    const uint64_t entry = g_ctx.base(args.entry.c_str());
    if (!fn_lookup(entry)) die("the recompiled %s has no function at its start: build the game's code again", args.entry.c_str());
    ::Ctx* ctx = kernel::current_ctx();
    ctx->x[0] = 0;
    ctx->x[1] = g_ctx.main_thread_handle;
    ctx->x[30] = 0;
    if (game.started) game.started(g_ctx);
    NXLOG_I("boot", "entering %s at 0x%llx (main thread handle 0x%x)", args.entry.c_str(), static_cast<unsigned long long>(entry), g_ctx.main_thread_handle);
    boot::guest_entered();
    dispatch_call(ctx, entry);
    const int code = static_cast<int>(ctx->x[0] & 0xff);
    NXLOG_I("boot", "the game returned %d", code);
    kernel::main_thread_release();
    shutdown();
    // The process ends here, as in svcExitProcess: the workers of the graphics and sound code still run, and returning would take their threads
    // and data down under them.
    std::fflush(nullptr);
    std::_Exit(code);
}

}  // namespace nxrt::host
