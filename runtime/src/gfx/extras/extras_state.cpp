// SPDX-License-Identifier: GPL-3.0-or-later
// Settings and runtime state of the display extras (include/nxrt/extras.h).
#include "nxrt/extras.h"
#include "live_snapshot.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <utility>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "extras/hdr_math.h"

namespace nxrt::extras {
namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::mutex g_mu;
Settings g_settings;
bool g_settings_set = false;
std::atomic<int> g_upscale_mode{-1};          // -1: not read yet
std::atomic<float> g_upscale_sharp{0.8f};
std::atomic<int> g_scene_scale{100};
std::atomic<int> g_upscale_quality{static_cast<int>(UpscaleQuality::Quality)};
std::atomic<float> g_pic_contrast{1.0f}, g_pic_saturation{1.0f}, g_pic_black{0.0f}, g_pic_gamma{1.0f};
std::atomic<bool> g_pic_active{false};

std::mutex g_hdr_mu;
std::atomic<uint64_t> g_seq{0};
HdrState g_state;

}  // namespace

const char* output_kind_name(OutputKind k) {
    switch (k) {
        case OutputKind::Sdr8: return "sdr8";
        case OutputKind::Hdr10: return "hdr10";
        case OutputKind::ScRgb: return "scrgb";
    }
    return "?";
}

Settings settings_from_config() {
    Settings s;
    // Off by default since 0.1.4: the film overlay does not go through the HDR10 encode yet, so on a display Windows reports as
// HDR every cutscene's frame came out green (2026-11-21). HDR is one key away - [hdr] mode = auto, or the launcher's video
// page - and the 3D scene renders in HDR once it is on.
const std::string hm = lower(config_get_str("hdr", "mode", "off"));
    s.hdr.mode = hm == "off" || hm == "0" || hm == "false" ? HdrMode::Off : hm == "on" || hm == "1" || hm == "true" ? HdrMode::On : hm == "native" ? HdrMode::Native : HdrMode::Auto;
    const std::string hf = lower(config_get_str("hdr", "format", "auto"));
    s.hdr.format = hf == "hdr10" ? HdrFormat::Hdr10 : hf == "scrgb" ? HdrFormat::ScRgb : HdrFormat::Auto;
    s.hdr.peak_nits = std::clamp(config_get_double("hdr", "peak_nits", 0.0), 0.0, 10000.0);
    if (s.hdr.peak_nits != 0 && s.hdr.peak_nits < 200) s.hdr.peak_nits = 200;
    s.hdr.paper_white_nits = std::clamp(config_get_double("hdr", "paper_white_nits", 0.0), 0.0, 500.0);
    if (s.hdr.paper_white_nits != 0 && s.hdr.paper_white_nits < 80) s.hdr.paper_white_nits = 80;
    s.hdr.highlight_boost = std::clamp(config_get_double("hdr", "highlight_boost", 1.0), 0.0, 2.0);
    s.hdr.ui_white_nits = std::clamp(config_get_double("hdr", "ui_white_nits", 0.0), 0.0, 500.0);
    if (s.hdr.ui_white_nits != 0 && s.hdr.ui_white_nits < 80) s.hdr.ui_white_nits = 80;
    s.hdr.deband = config_get_bool("hdr", "deband", true);
    s.hdr.style = lower(config_get_str("hdr", "style", "accurate")) == "vivid" ? HdrStyle::Vivid : HdrStyle::Accurate;

    const std::string um = lower(config_get_str("upscale", "mode", "off"));
    s.upscale.mode = um == "fsr1" || um == "spatial" ? UpscaleMode::Fsr1 : um == "fsr3" ? UpscaleMode::Fsr3 : (um == "dlss" || um == "auto") ? UpscaleMode::Dlss : um == "xess" ? UpscaleMode::Xess : um == "nis" ? UpscaleMode::Nis : um == "dlaa" ? UpscaleMode::Dlaa : UpscaleMode::Off;
    const std::string uq = lower(config_get_str("upscale", "quality", "quality"));
    s.upscale.quality = uq == "native" || uq == "nativeaa" || uq == "aa" ? UpscaleQuality::Native : uq == "balanced" ? UpscaleQuality::Balanced
                      : uq == "performance" ? UpscaleQuality::Performance : uq == "ultra_performance" || uq == "ultraperformance" ? UpscaleQuality::UltraPerformance
                      : uq == "custom" ? UpscaleQuality::Custom : UpscaleQuality::Quality;
    s.upscale.sharpness = std::clamp(config_get_double("upscale", "sharpness", 0.8), 0.0, 1.0);
    s.upscale.scene_scale = static_cast<int>(std::clamp<int64_t>(config_get_int("upscale", "scene_scale", 100), 25, 100));
    s.upscale.fsr_dll = config_get_str("upscale", "fsr_dll", "");
    s.upscale.dlss_dll = config_get_str("upscale", "dlss_dll", "");
    s.upscale.xess_dll = config_get_str("upscale", "xess_dll", "");
    s.upscale.frame_generation = config_get_bool("upscale", "frame_generation", false);

    const std::string lm = lower(config_get_str("latency", "mode", "off"));
    s.latency.mode = lm == "auto" ? LatencyMode::Auto : lm == "on" || lm == "1" || lm == "true" ? LatencyMode::On : lm == "boost" ? LatencyMode::Boost : LatencyMode::Off;
    s.latency.frames_ahead = static_cast<int>(std::clamp<int64_t>(config_get_int("latency", "frames_ahead", 1), -1, 3));
    s.latency.log_timings = config_get_bool("latency", "log_timings", false);

    // [picture]: a preset first, then any single key set next to it wins over the preset's value
    PictureSettings pic;
    picture_preset(lower(config_get_str("picture", "preset", "neutral")), &pic);
    pic.contrast = config_get_double("picture", "contrast", pic.contrast);
    pic.saturation = config_get_double("picture", "saturation", pic.saturation);
    pic.black = config_get_double("picture", "black", pic.black);
    pic.gamma = config_get_double("picture", "gamma", pic.gamma);
    s.picture = picture_clamped(pic);
    return s;
}

Settings settings() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_settings_set) {
        g_settings = settings_from_config();
        g_settings_set = true;
        g_upscale_mode.store(static_cast<int>(g_settings.upscale.mode));
        g_upscale_sharp.store(static_cast<float>(g_settings.upscale.sharpness));
        g_scene_scale.store(g_settings.upscale.scene_scale);
        g_upscale_quality.store(static_cast<int>(g_settings.upscale.quality));
        set_picture_live(g_settings.picture);
    }
    return g_settings;
}

void set_settings(const Settings& s) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_settings = s;
    g_settings_set = true;
    g_upscale_mode.store(static_cast<int>(s.upscale.mode));
    g_upscale_sharp.store(static_cast<float>(s.upscale.sharpness));
    g_scene_scale.store(s.upscale.scene_scale);
    g_upscale_quality.store(static_cast<int>(s.upscale.quality));
    set_picture_live(s.picture);
}

PictureSettings picture_clamped(PictureSettings p) {
    p.contrast = std::clamp(p.contrast, 0.5, 1.5);
    p.saturation = std::clamp(p.saturation, 0.0, 2.0);
    p.black = std::clamp(p.black, -0.5, 0.25);
    p.gamma = std::clamp(p.gamma, 0.5, 2.0);
    return p;
}

void set_picture_live(const PictureSettings& in) {
    const PictureSettings p = picture_clamped(in);
    g_pic_contrast.store(static_cast<float>(p.contrast), std::memory_order_relaxed);
    g_pic_saturation.store(static_cast<float>(p.saturation), std::memory_order_relaxed);
    g_pic_black.store(static_cast<float>(p.black), std::memory_order_relaxed);
    g_pic_gamma.store(static_cast<float>(p.gamma), std::memory_order_relaxed);
    g_pic_active.store(!p.neutral(), std::memory_order_release);
}

PictureLive picture_live() {
    upscale_mode();      // reads the settings once
    PictureLive l;
    l.active = g_pic_active.load(std::memory_order_acquire);
    if (!l.active) return l;
    l.contrast = g_pic_contrast.load(std::memory_order_relaxed);
    l.saturation = g_pic_saturation.load(std::memory_order_relaxed);
    l.black = g_pic_black.load(std::memory_order_relaxed);
    l.gamma = g_pic_gamma.load(std::memory_order_relaxed);
    return l;
}

UpscaleMode upscale_mode() {
    int m = g_upscale_mode.load(std::memory_order_relaxed);
    if (m < 0) {
        settings();
        m = g_upscale_mode.load(std::memory_order_relaxed);
    }
    return static_cast<UpscaleMode>(m);
}

float upscale_sharpness() { return g_upscale_sharp.load(std::memory_order_relaxed); }

int upscale_scene_scale() {
    upscale_mode();      // reads the settings once
    if (upscale_mode() == UpscaleMode::Dlaa) return 100;
    if (upscale_temporal()) {
        const int pct = quality_percent(upscale_quality());
        if (pct > 0) return pct;
    }
    return g_scene_scale.load(std::memory_order_relaxed);
}

UpscaleQuality upscale_quality() {
    upscale_mode();
    return static_cast<UpscaleQuality>(g_upscale_quality.load(std::memory_order_relaxed));
}

bool upscale_temporal() {
    const UpscaleMode m = upscale_mode();
    return m == UpscaleMode::Fsr3 || m == UpscaleMode::Dlss || m == UpscaleMode::Dlaa;
}

int quality_percent(UpscaleQuality q) {
    switch (q) {
        case UpscaleQuality::Native: return 100;
        case UpscaleQuality::Quality: return 67;            // 1 / 1.5
        case UpscaleQuality::Balanced: return 59;           // 1 / 1.7
        case UpscaleQuality::Performance: return 50;        // 1 / 2
        case UpscaleQuality::UltraPerformance: return 33;   // 1 / 3
        case UpscaleQuality::Custom: return -1;
    }
    return -1;
}

HdrState hdr_state() {
    return live_snapshot<g_state, g_hdr_mu, g_seq>();
}

void hdr_set_state(const HdrState& s) {
    std::lock_guard lock(g_hdr_mu);
    g_state = s;
    g_seq.fetch_add(1, std::memory_order_release);
}

void hdr_refresh_levels() {
    HdrState hs = hdr_state();
    if (!hs.scene_hdr) return;
    const Settings es = settings();
    hdr_resolve_levels(es.hdr, hs.display_hdr, hs.display_peak_nits, hs.display_sdr_white_nits, &hs.paper_white_nits, &hs.peak_nits);
    if (es.hdr.mode == HdrMode::Native && es.hdr.paper_white_nits <= 0 && hs.game_standard_nits >= 80.0f) {
        // the game's SDR-graded range is what a Switch 2 shows at the TV's paper white; [hdr] paper_white_nits, when set, still wins
        hs.paper_white_nits = std::clamp(hs.game_standard_nits, 80.0f, 500.0f);
        hs.peak_nits = std::max(hs.peak_nits, hs.paper_white_nits);
    }
    hs.peak_ratio = hs.output == OutputKind::Sdr8 ? 1.0f : peak_ratio(hs.peak_nits, hs.paper_white_nits, static_cast<float>(es.hdr.highlight_boost));
    hdr_set_state(hs);
}

bool hdr_mode_native() { return settings().hdr.mode == HdrMode::Native; }

namespace {
std::mutex g_note_mu;
std::string g_native_logged;

const char* output_format_name(OutputKind k) {
    return k == OutputKind::Hdr10 ? "A2B10G10R10" : k == OutputKind::ScRgb ? "R16G16B16A16_SFLOAT" : "B8G8R8A8 (SDR)";
}
const char* output_space_name(OutputKind k) {
    return k == OutputKind::Hdr10 ? "HDR10_ST2084" : k == OutputKind::ScRgb ? "EXTENDED_SRGB_LINEAR" : "SRGB_NONLINEAR";
}

// After a declaration: levels, a metadata resend, and the one decision line (again only when what it says changes).
void after_note() {
    hdr_refresh_levels();
    if (!hdr_mode_native()) return;
    const HdrState hs = hdr_state();
    char line[512];
    std::snprintf(line, sizeof line,
                  "HDR native: game path on (vi layer luminance standard %.0f, extended %.0f nits; NVN window colour space %d, content max %.0f), "
                  "format %s, colour space %s, peak %.0f nits, paper white %.0f nits",
                  hs.game_standard_nits, hs.game_extended_nits, hs.game_color_space, hs.game_max_cll, output_format_name(hs.output),
                  output_space_name(hs.output), hs.peak_nits, hs.paper_white_nits);
    if (hs.game_standard_nits <= 0 || hs.game_extended_nits <= 0) return;   // both layer ranges arrive back to back: one line for the pair
    if (g_native_logged == line) return;
    g_native_logged = line;
    NXLOG_I("hdr", "%s", line);
}
}  // namespace

void hdr_note_layer_luminance(bool extended, unsigned min_nits, unsigned max_nits) {
    std::lock_guard<std::mutex> lk(g_note_mu);
    HdrState hs = hdr_state();
    float& slot = extended ? hs.game_extended_nits : hs.game_standard_nits;
    const float v = static_cast<float>(max_nits);
    (void)min_nits;
    if (slot == v) return;
    slot = v;
    hs.metadata_serial++;
    hdr_set_state(hs);
    after_note();
}

void hdr_note_window_hdr(int color_space, const float* display, const float* content) {
    std::lock_guard<std::mutex> lk(g_note_mu);
    HdrState hs = hdr_state();
    if (color_space >= 0) hs.game_color_space = color_space;
    if (display) hs.game_display_max_nits = std::max(display[8], display[9]);      // the greatest is the last
    if (content) {
        hs.game_max_cll = content[0];
        hs.game_max_fall = content[1];
    }
    hs.metadata_serial++;
    hdr_set_state(hs);
    NXLOG_I("hdr", "NVN window HDR from the game: colour space %d, display max %.0f nits, content max CLL %.0f / FALL %.0f nits", hs.game_color_space,
            hs.game_display_max_nits, hs.game_max_cll, hs.game_max_fall);
    after_note();
}

void hdr_resolve_levels(const HdrSettings& s, bool display_hdr, float display_peak_nits, float display_sdr_white_nits, float* paper, float* peak) {
    float pw = static_cast<float>(s.paper_white_nits);
    if (pw <= 0) pw = display_hdr && display_sdr_white_nits >= 80.0f ? std::clamp(display_sdr_white_nits, 80.0f, 500.0f) : 203.0f;
    float pk = static_cast<float>(s.peak_nits);
    if (pk <= 0) pk = display_peak_nits >= 200.0f ? std::min(display_peak_nits, 10000.0f) : 1000.0f;
    pk = std::max(pk, pw);
    if (paper) *paper = pw;
    if (peak) *peak = pk;
}

namespace {
std::mutex g_world_env_dbg_mu;
WorldEnvDebugSnapshot g_world_env_dbg_snap{};
}  // namespace

void world_env_debug_set_snapshot(const WorldEnvDebugSnapshot& snap) {
    std::lock_guard lock(g_world_env_dbg_mu);
    g_world_env_dbg_snap = snap;
}

WorldEnvDebugSnapshot world_env_debug_snapshot() {
    std::lock_guard lock(g_world_env_dbg_mu);
    return g_world_env_dbg_snap;
}

namespace {
std::mutex g_dpick_mu;
std::atomic<bool> g_dpick_has_req{false};
uint32_t g_dpick_next_id = 1;
uint32_t g_dpick_req_id = 0;
float g_dpick_req_qx = 0.0f;
float g_dpick_req_qy = 0.0f;
DeepPickResult g_dpick_res{};
}  // namespace

uint32_t deep_pick_request(float qx, float qy) {
    std::lock_guard lock(g_dpick_mu);
    const uint32_t id = g_dpick_next_id++;
    g_dpick_req_id = id;
    g_dpick_req_qx = std::clamp(qx, 0.0f, 0.99999f);
    g_dpick_req_qy = std::clamp(qy, 0.0f, 0.99999f);
    g_dpick_res.pending = true;
    g_dpick_res.request_id = id;
    g_dpick_res.qx = g_dpick_req_qx;
    g_dpick_res.qy = g_dpick_req_qy;
    std::snprintf(g_dpick_res.status, sizeof g_dpick_res.status, "queued");
    g_dpick_has_req.store(true, std::memory_order_release);
    return id;
}

void deep_pick_clear() {
    std::lock_guard lock(g_dpick_mu);
    g_dpick_has_req.store(false, std::memory_order_release);
    g_dpick_res = {};
}

DeepPickResult deep_pick_result() {
    std::lock_guard lock(g_dpick_mu);
    return g_dpick_res;
}

bool deep_pick_consume(uint32_t* req_id, float* qx, float* qy) {
    if (!g_dpick_has_req.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_dpick_mu);
    if (!g_dpick_has_req.load(std::memory_order_relaxed)) return false;
    g_dpick_has_req.store(false, std::memory_order_release);
    if (req_id) *req_id = g_dpick_req_id;
    if (qx) *qx = g_dpick_req_qx;
    if (qy) *qy = g_dpick_req_qy;
    return true;
}

void deep_pick_publish(const DeepPickResult& res) {
    std::lock_guard lock(g_dpick_mu);
    if (g_dpick_res.request_id != 0 && res.request_id != g_dpick_res.request_id) return;
    g_dpick_res = res;
    g_dpick_res.pending = false;
}

namespace {
std::mutex g_tex_exp_mu;
std::atomic<bool> g_tex_exp_has_req{false};
std::deque<std::pair<uint32_t, uint64_t>> g_tex_exp_queue;
TexExportStatus g_tex_exp_status{};

std::mutex g_tex_ovr_mu;
std::atomic<bool> g_tex_ovr_en{true};
std::atomic<uint32_t> g_tex_ovr_reload_seq{1};
TexOverrideStats g_tex_ovr_stats{};

std::mutex g_sscan_mu;
std::atomic<bool> g_sscan_req{false};
SceneScanResult g_sscan_res{};
std::mutex g_tex_hl_mu;
std::atomic<uint32_t> g_tex_hl_seq{0};
TexHighlightState g_tex_hl_state{};
std::atomic<uint64_t> g_tex_hl_hash{0};
}  // namespace

void request_tex_export(uint32_t tex_id, uint64_t content_hash) {
    std::lock_guard lock(g_tex_exp_mu);
    bool dup = false;
    for (const auto& kv : g_tex_exp_queue) {
        if (kv.first == tex_id) { dup = true; break; }
    }
    if (!dup && g_tex_exp_queue.size() < 64) {
        g_tex_exp_queue.emplace_back(tex_id, content_hash);
    }
    if (!g_tex_exp_status.pending) {
        g_tex_exp_status = {};
        g_tex_exp_status.pending = true;
        g_tex_exp_status.tex_id = tex_id;
        g_tex_exp_status.content_hash = content_hash;
        std::snprintf(g_tex_exp_status.message, sizeof g_tex_exp_status.message, "export queued...");
    }
    g_tex_exp_status.queued_remaining = static_cast<uint32_t>(g_tex_exp_queue.size());
    g_tex_exp_has_req.store(!g_tex_exp_queue.empty(), std::memory_order_release);
}

bool take_tex_export_request(uint32_t* tex_id, uint64_t* content_hash) {
    if (!g_tex_exp_has_req.load(std::memory_order_acquire)) return false;
    std::lock_guard lock(g_tex_exp_mu);
    if (g_tex_exp_queue.empty()) {
        g_tex_exp_has_req.store(false, std::memory_order_release);
        return false;
    }
    const auto item = g_tex_exp_queue.front();
    g_tex_exp_queue.pop_front();
    g_tex_exp_has_req.store(!g_tex_exp_queue.empty(), std::memory_order_release);
    g_tex_exp_status.queued_remaining = static_cast<uint32_t>(g_tex_exp_queue.size());
    if (tex_id) *tex_id = item.first;
    if (content_hash) *content_hash = item.second;
    return true;
}

void publish_tex_export_status(const TexExportStatus& st) {
    std::lock_guard lock(g_tex_exp_mu);
    g_tex_exp_status = st;
    g_tex_exp_status.queued_remaining = static_cast<uint32_t>(g_tex_exp_queue.size());
    if (!g_tex_exp_queue.empty()) {
        g_tex_exp_status.pending = true;
    }
}

TexExportStatus tex_export_status() {
    std::lock_guard lock(g_tex_exp_mu);
    return g_tex_exp_status;
}

void tex_override_set_enabled(bool en) {
    g_tex_ovr_en.store(en, std::memory_order_release);
}

bool tex_override_enabled() {
    return g_tex_ovr_en.load(std::memory_order_acquire);
}

void tex_override_request_reload() {
    g_tex_ovr_reload_seq.fetch_add(1, std::memory_order_release);
}

uint32_t tex_override_reload_seq() {
    return g_tex_ovr_reload_seq.load(std::memory_order_acquire);
}

void publish_tex_override_stats(const TexOverrideStats& st) {
    std::lock_guard lock(g_tex_ovr_mu);
    g_tex_ovr_stats = st;
}

TexOverrideStats tex_override_stats() {
    std::lock_guard lock(g_tex_ovr_mu);
    return g_tex_ovr_stats;
}

void scene_scan_request() {
    std::lock_guard lock(g_sscan_mu);
    g_sscan_res.pending = true;
    std::snprintf(g_sscan_res.status, sizeof g_sscan_res.status, "scanning next frame...");
    g_sscan_req.store(true, std::memory_order_release);
}

bool scene_scan_consume() {
    return g_sscan_req.exchange(false, std::memory_order_acq_rel);
}

void scene_scan_publish(const SceneScanResult& res) {
    std::lock_guard lock(g_sscan_mu);
    g_sscan_res = res;
}

SceneScanResult scene_scan_result() {
    std::lock_guard lock(g_sscan_mu);
    return g_sscan_res;
}

void tex_highlight_set(uint64_t content_hash) {
    std::lock_guard lock(g_tex_hl_mu);
    g_tex_hl_state = {};
    if (content_hash != 0) {
        g_tex_hl_state.active = true;
        g_tex_hl_state.count = 1;
        g_tex_hl_state.hashes[0] = content_hash;
    }
    g_tex_hl_hash.store(content_hash, std::memory_order_release);
    g_tex_hl_seq.fetch_add(1, std::memory_order_release);
}

void tex_highlight_set_group(const char* fs_hash, const uint64_t* hashes, uint32_t count) {
    std::lock_guard lock(g_tex_hl_mu);
    g_tex_hl_state = {};
    const uint32_t n = std::min<uint32_t>(count, DeepPickDraw::kMaxTex);
    uint32_t out_n = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (hashes && hashes[i] != 0) {
            bool dup = false;
            for (uint32_t j = 0; j < out_n; ++j) {
                if (g_tex_hl_state.hashes[j] == hashes[i]) { dup = true; break; }
            }
            if (!dup) g_tex_hl_state.hashes[out_n++] = hashes[i];
        }
    }
    if (out_n > 0) {
        g_tex_hl_state.active = true;
        g_tex_hl_state.count = out_n;
        if (fs_hash && fs_hash[0]) {
            std::snprintf(g_tex_hl_state.fs_hash, sizeof g_tex_hl_state.fs_hash, "%s", fs_hash);
        }
    }
    g_tex_hl_hash.store(0ull, std::memory_order_release);
    g_tex_hl_seq.fetch_add(1, std::memory_order_release);
}

void tex_highlight_clear() {
    std::lock_guard lock(g_tex_hl_mu);
    g_tex_hl_state = {};
    g_tex_hl_hash.store(0ull, std::memory_order_release);
    g_tex_hl_seq.fetch_add(1, std::memory_order_release);
}

uint32_t tex_highlight_seq() {
    return g_tex_hl_seq.load(std::memory_order_acquire);
}

TexHighlightState tex_highlight_state() {
    std::lock_guard lock(g_tex_hl_mu);
    return g_tex_hl_state;
}

uint64_t tex_highlight_hash() {
    return g_tex_hl_hash.load(std::memory_order_acquire);
}

namespace {
std::atomic<bool> g_hide_hud{false};
}  // namespace

void set_hide_hud(bool on) {
    g_hide_hud.store(on, std::memory_order_release);
}

bool hide_hud_enabled() {
    return g_hide_hud.load(std::memory_order_acquire);
}

}  // namespace nxrt::extras
