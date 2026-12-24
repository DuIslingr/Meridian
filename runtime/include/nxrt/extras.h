// SPDX-License-Identifier: GPL-3.0-or-later
// Display extras (S14): HDR output, upscaling, frame generation and low-latency modes.
//
// Everything here is off by default except HDR "auto" (HDR is used when the display and Windows offer it). The settings are read once at
// start-up from the play-mode settings file (controls.ini, sections [hdr] [upscale] [latency]) with mpr.ini / environment overrides, and
// the live part can be changed from the F1 page. The pieces:
//
//   HDR       the game's scene pipeline is switched to float targets and a tone curve whose shoulder reaches the display's peak; the
//             present step encodes the result as HDR10 (ST 2084) or scRGB. See src/gfx/extras/hdr_*.
//   Upscale   a spatial pass, AMD FSR 1 or NVIDIA Image Scaling, in the present step (any internal resolution below the window size) or on
//             the HDR scene before the game's tone map. Temporal: FSR 3.1 (FidelityFX API, Vulkan DLLs loaded at run time) and DLSS / DLAA
//             (NVIDIA Streamline, loaded at run time) on the HDR scene before the tone map, with motion vectors made from depth and the
//             camera matrices and the game's own projection jitter (src/gfx/extras/temporal.h, docs/S14.md). XeSS stays unavailable.
//   Latency   NVIDIA Reflex (VK_NV_low_latency2) and AMD Anti-Lag 2 (VK_AMD_anti_lag) markers and sleeps around input sampling.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace nxrt::extras {

// HANDOVER 95.14: the game runs dynamic resolution (75..100% of 1280x720) and every step of that ladder makes the
// amdvlk driver die on a barrier a few milliseconds later (documented in docs/handover/41). The settings object of
// /monolib/shader/lib_nx.ini is found by the fs hook; this clamps its ~0.7 dynamic-resolution floor to 1.0 so the
// ladder cannot scale below 100%. Called once per frame while [upscale] pin_render_scale is on.
void pin_render_scale_tick();

// HANDOVER 95.17: the game's dynamic resolution sets the size the upscaler is asked to work at, and that size lives in a
// per-frame record of the renderer, not in the ini settings (95.16). These two work on that record: the first is called
// whenever the size handed to the upscaler changes and scans the heap around the ini settings for the (width, height)
// pair; the second, when [upscale] pin_render_size is on, keeps writing the pinned size into the candidates it found.
void note_upscaler_input_size(uint32_t w, uint32_t h);
void pin_render_size_tick();

// ---- settings --------------------------------------------------------------------------------------------------------------------
// Auto: HDR when the display offers it. On: the HDR scene pipeline even without an HDR display. Native: as On, and the levels follow what the game
// declares for an HDR TV on Switch 2 (nn::vi layer content luminance ranges, NVN2 window colour space and HDR metadata); see docs/S14.md.
enum class HdrMode : uint8_t { Off = 0, Auto, On, Native };
enum class HdrFormat : uint8_t { Auto = 0, Hdr10, ScRgb };     // swapchain flavour (Auto: HDR10 when offered, else scRGB)
// Accurate: the game's own picture plus the highlights it really has ([hdr] keep_highlights); Vivid: the picture stretched toward the peak
enum class HdrStyle : uint8_t { Accurate = 0, Vivid };

struct HdrSettings {
    HdrMode mode = HdrMode::Auto;
    HdrFormat format = HdrFormat::Auto;
    double peak_nits = 0;            // 0 = the display's reported peak (1000 when it reports none), else 200..10000
    double paper_white_nits = 0;     // 0 = Windows' SDR content brightness when HDR is on there (203 otherwise), else 80..500
    double highlight_boost = 1.0;    // 0 = the game's SDR look up to its own white, 1 = highlights reach the peak (0 .. 2)
    double ui_white_nits = 0;        // the game UI's white: 0 = paper white, else 80..500 (needs the UI split, [hdr] ui_split)
    bool deband = true;              // hide the 8-bit picture's steps (banding) in HDR with a fine noise
    HdrStyle style = HdrStyle::Accurate;   // live
};

// Nis: NVIDIA Image Scaling v1.0.3 (spatial, any GPU). Fsr3, Dlss, Dlaa: temporal (Dlaa = DLSS at the input size).
enum class UpscaleMode : uint8_t { Off = 0, Fsr1, Fsr3, Dlss, Xess, Nis, Dlaa };
// Temporal quality preset: the input scale per side (native 1, quality 1/1.5, balanced 1/1.7, performance 1/2, ultra performance 1/3); Custom
// keeps scene_scale. The scale only takes effect where the game renders the scene below its output (scene_scale); otherwise the temporal
// upscalers run at the input size (native anti-aliasing).
enum class UpscaleQuality : uint8_t { Native = 0, Quality, Balanced, Performance, UltraPerformance, Custom };
struct UpscaleSettings {
    UpscaleMode mode = UpscaleMode::Off;
    UpscaleQuality quality = UpscaleQuality::Quality;
    double sharpness = 0.8;          // 0 .. 1 (FSR 1 RCAS or the NIS sharpening; 1 = sharpest)
    int scene_scale = 100;           // 25 .. 100: percent of the output size the 3D scene is rendered at (the game's own dynamic-resolution path; HUD and post stay native)
    std::string fsr_dll;             // FidelityFX API DLL for FSR 3 (amd_fidelityfx_loader_vk.dll or amd_fidelityfx_vk.dll; empty: next to the exe)
    std::string dlss_dll;            // folder (or sl.interposer.dll path) of the Streamline + DLSS DLLs (empty: next to the exe)
    std::string xess_dll;            // libxess.dll the player supplies (empty: not used)
    bool frame_generation = false;   // FSR 3 frame interpolation (needs the FSR 3 mode)
};

enum class LatencyMode : uint8_t { Off = 0, Auto, On, Boost };   // Auto: whichever of Reflex / Anti-Lag 2 the GPU has; Boost: Reflex boost
struct LatencySettings {
    LatencyMode mode = LatencyMode::Off;
    int frames_ahead = 1;            // with the mode on: simulation of a frame waits until at most this many earlier frames are still unpresented (0 .. 3; -1 = no wait)
    bool log_timings = false;        // log one line of timings per second
};

// Picture controls applied in the present step (the output pass), on the display-encoded picture: black level, contrast, saturation, then gamma.
// All neutral (1, 1, 0, 1): the present step is left exactly as it is (the pass is skipped).
struct PictureSettings {
    double contrast = 1.0;     // 0.5 .. 1.5, around mid grey (0.5 of the encoded signal)
    double saturation = 1.0;   // 0 .. 2 (0 = grey)
    double black = 0.0;        // -0.5 .. 0.25: below 0 pulls the blacks down (the signal at -black becomes black), above 0 lifts them; white stays
    double gamma = 1.0;        // 0.5 .. 2: mid-tone brightness (signal^(1/gamma)); above 1 brightens
    bool neutral() const { return contrast == 1.0 && saturation == 1.0 && black == 0.0 && gamma == 1.0; }
    // The "vivid" preset's own values (picture_preset below), so the F1 page can badge its button like the neutral
    // one. Compared with a tolerance: these numbers come back from controls.ini as text.
    bool vivid() const {
        const auto close = [](double a, double b) { const double d = a - b; return d < 1e-6 && d > -1e-6; };
        return close(contrast, 1.10) && close(saturation, 1.15) && close(black, -0.03) && close(gamma, 1.0);
    }
};
// The named presets ([picture] preset): "neutral" and "vivid". False for any other name (*out unchanged).
inline bool picture_preset(const std::string& name, PictureSettings* out) {   // inline: the launcher's settings code uses it without nxrt_gfx
    if (name == "neutral" || name == "off" || name.empty()) {
        *out = PictureSettings{};
        return true;
    }
    if (name == "vivid") {   // a modest push against the game's hazy look
        *out = PictureSettings{};
        out->contrast = 1.10;
        out->saturation = 1.15;
        out->black = -0.03;
        return true;
    }
    return false;
}
PictureSettings picture_clamped(PictureSettings p);

struct Settings {
    HdrSettings hdr;
    UpscaleSettings upscale;
    LatencySettings latency;
    PictureSettings picture;
};

// Reads [hdr] [upscale] [latency] from the nxrt configuration (mpr.ini, environment NXRT_HDR_MODE ...). Never fails.
Settings settings_from_config();
// The settings in force (set once by play mode / the boot code from the file; the live fields change from the F1 page).
Settings settings();
void set_settings(const Settings& s);
// Lock-free reads of the live upscale fields (the render thread asks every frame).
UpscaleMode upscale_mode();
float upscale_sharpness();
int upscale_scene_scale();          // percent, 100 = off (a temporal mode with a quality preset other than Custom: the preset's percent)
UpscaleQuality upscale_quality();
bool upscale_temporal();            // the mode is FSR 3, DLSS or DLAA
int quality_percent(UpscaleQuality q);   // the preset's input scale per side in percent (Custom: -1)
// The game's own projection jitter as its TAA code last stored it (NDC units, the previous frame's; pkp_taa.cpp), for the log only.
void temporal_note_game_jitter(float x_ndc, float y_ndc);
// The picture controls in force for the present step (lock-free; the F1 page's sliders change them live before Apply and save).
struct PictureLive {
    float contrast = 1, saturation = 1, black = 0, gamma = 1;
    bool active = false;             // false: all neutral, the present step skips the adjustment
};
PictureLive picture_live();
void set_picture_live(const PictureSettings& p);   // only the live copy; set_settings() also sets it

// ---- HDR runtime state ---------------------------------------------------------------------------------------------------------
enum class OutputKind : uint8_t { Sdr8 = 0, Hdr10, ScRgb };
const char* output_kind_name(OutputKind k);

struct HdrState {
    bool scene_hdr = false;          // the game runs the HDR scene pipeline: float window / post targets, patched tone-map shader and curve
    OutputKind output = OutputKind::Sdr8;   // what the swapchain carries
    float paper_white_nits = 203;
    float peak_nits = 1000;
    float peak_ratio = 1;            // asymptote of the extended shoulder, in paper-white units (1 = the game's own SDR curve)
    bool display_hdr = false;        // Windows reports HDR on for the monitor (informational)
    float display_peak_nits = 0;
    float display_sdr_white_nits = 80;
    // What the game declares about its own output (0 / -1: not declared). Used by HdrMode::Native.
    float game_standard_nits = 0;    // nn::vi::SetLayerNextHdrStandardContentLuminanceRangeMetadata: the SDR-graded (paper white) range's maximum
    float game_extended_nits = 0;    // nn::vi::SetLayerNextHdrExtendedContentLuminanceRangeMetadata: the content's highlight maximum
    int game_color_space = -1;       // nvnWindowBuilderSetColorSpace value (NVN2 enum, raw)
    float game_max_cll = 0, game_max_fall = 0;   // nvnWindow(Builder)SetHdrContentMetadata
    float game_display_max_nits = 0; // nvnWindow(Builder)SetHdrDisplayMetadata maximum luminance
    uint32_t metadata_serial = 0;    // bumped whenever the swapchain's HDR metadata should be sent again
};
// Readable from any thread (a copy of a snapshot behind a lock-free sequence).
HdrState hdr_state();
void hdr_set_state(const HdrState& s);
inline bool hdr_scene_active() { return hdr_state().scene_hdr; }

// Recomputes paper white, peak and the peak ratio from settings() and the display numbers kept in the state (after a live settings change).
// The swapchain's output kind and scene_hdr never change here (they are decided when the renderer is created).
void hdr_refresh_levels();

// The game's declarations (HdrMode::Native). Thread-safe; each call refreshes the levels and the swapchain metadata, and logs the native decision once.
void hdr_note_layer_luminance(bool extended, unsigned min_nits, unsigned max_nits);
// color_space: the NVN2 value (-1 = not set); display: 10 floats (red, green, blue, white x/y, max, min luminance) or null; content: max CLL, max FALL or null.
void hdr_note_window_hdr(int color_space, const float* display, const float* content);
bool hdr_mode_native();

// Resolves the numbers the settings leave at 0 ("auto") against what the display reports.
void hdr_resolve_levels(const HdrSettings& s, bool display_hdr, float display_peak_nits, float display_sdr_white_nits, float* paper, float* peak);

// ---- T1.2 Single-Frame On-Demand Deep Pick (Draw + Shader + Bound Textures + Blast Radius) ------------------------------------
struct DeepPickTex {
    uint8_t set = 0;
    uint8_t binding = 0;
    uint32_t tex_id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t levels = 1;
    uint64_t content_hash = 0;     // 64-bit FNV-1a over dims/fmt + sample bytes (0 if GPU-only RT)
    uint32_t frame_uses = 0;       // Blast radius: how many draws in the captured frame bound this tex_id
    bool is_rt = false;            // True if GPU-only / no CPU backing mem
    char fmt[24] = {};             // e.g. "BC7", "RGBA8", "RGBA_ASTC_5x4"
};

struct DeepPickDraw {
    struct Target {
        uint32_t format = 0;
        uint8_t mask = 0, blend = 0;
        uint8_t src_rgb = 0, dst_rgb = 0, op_rgb = 0;
        uint8_t src_a = 0, dst_a = 0, op_a = 0;
    };
    Target targets[8] = {};
    uint8_t target_count = 0;
    uint32_t draw_index = 0;       // 0-based draw sequence in the frame
    uint64_t samples = 0;          // Hardware occlusion query passed samples at (px, py)
    uint8_t pass_kind = 0;         // 0=Other, 1=GBuf, 2=DepthOnly, 3=ForwardBlend, 4=ForwardOpaque, 5=Post/FS, 6=DeferredLight
    uint8_t ncolor = 0;
    bool blend_enabled = false;
    bool depth_test = false;
    bool depth_write = false;
    uint32_t rt_w = 0, rt_h = 0;
    uint32_t fs_frame_uses = 0;    // Blast radius: how many draws in the captured frame used this FS hash
    char vs_hash[20] = {};
    char fs_hash[20] = {};
    static constexpr uint32_t kMaxTex = 12;
    uint32_t tex_count = 0;
    DeepPickTex tex[kMaxTex] = {};
};

struct DeepPickResult {
    bool valid = false;
    bool pending = false;
    uint32_t request_id = 0;
    float qx = 0.0f, qy = 0.0f;
    uint32_t total_frame_draws = 0;
    uint32_t queried_draws = 0;
    uint32_t hit_count = 0;
    std::vector<DeepPickDraw> hits;
    bool env_valid = false;
    uint32_t map_id = 0;
    uint32_t weather_id = 0;
    uint32_t weather_slot = 5;
    int time_hour = 0;
    int time_minute = 0;
    char map_name[48] = {};
    char map_res[16] = {};
    char status[64] = {};
};

uint32_t deep_pick_request(float qx, float qy);
void deep_pick_clear();
DeepPickResult deep_pick_result();
bool deep_pick_consume(uint32_t* req_id, float* qx, float* qy);
void deep_pick_publish(const DeepPickResult& res);

// ---- Where the player is (map, weather, time), for the tools below: a game may tell it --------------------------------------------
struct WorldEnvDebugSnapshot {
    bool valid = false;
    uint32_t map_id = 0;
    uint32_t current_slot = 5;        // 1..4 = map weather slot, 5 = default/clear
    uint32_t current_weather_id = 0;  // native FLD_WeatherInfo ID (0 = default/none)
    uint32_t slot_weather_ids[4] = {};
    bool weather_locked = false;      // true when auto weather rotation is frozen
    bool time_stopped = false;        // true when clock progression is frozen
    int hour = 0;
    int minute = 0;
    char map_name[48] = {};
    char map_res[16] = {};
    char last_status[96] = {};
};

void world_env_debug_set_snapshot(const WorldEnvDebugSnapshot& snap);
WorldEnvDebugSnapshot world_env_debug_snapshot();

// ---- T2 One-Click Texture Export (PNG) & T3 Hash Texture Hot-Replace Loader ------------------------------------------------------
struct TexExportStatus {
    bool ok = false;
    bool pending = false;
    uint32_t tex_id = 0;
    uint64_t content_hash = 0;
    uint32_t queued_remaining = 0;
    char path[260] = {};
    char message[160] = {};
};
void request_tex_export(uint32_t tex_id, uint64_t content_hash);
bool take_tex_export_request(uint32_t* tex_id, uint64_t* content_hash);
void publish_tex_export_status(const TexExportStatus& st);
TexExportStatus tex_export_status();

struct TexOverrideStats {
    bool enabled = true;
    uint32_t scanned_files = 0;
    uint32_t scanned_dds = 0;
    uint32_t scanned_png = 0;
    uint32_t pack_count = 0;
    uint32_t loaded_gpu = 0;
    uint32_t active_hits = 0;
    uint32_t generation = 0;
    uint64_t vram_bytes = 0;
    char dir[260] = {};
    char last_msg[160] = {};
};
void tex_override_set_enabled(bool en);
bool tex_override_enabled();
void tex_override_request_reload();
uint32_t tex_override_reload_seq();
void publish_tex_override_stats(const TexOverrideStats& st);
TexOverrideStats tex_override_stats();

// ---- T1.5 Single-Frame Scene Scanner & T3 Diagnostic Hash Highlight ---------------------------------------------------------------
inline constexpr uint32_t kSceneScanMaxGroups = 32;

struct SceneScanGroup {
    uint8_t pass_kind = 0;      // 0=GBuf, 1=FwdOpaque, 2=FwdBlend, 3=Post
    uint8_t ncolor = 0;
    bool blend_enabled = false;
    char fs_hash[24] = {};
    uint32_t draw_count = 0;
    uint32_t score = 0;
    uint32_t tex_count = 0;
    DeepPickTex tex[DeepPickDraw::kMaxTex] = {};
};

struct SceneScanResult {
    bool valid = false;
    bool pending = false;
    uint32_t total_draws = 0;
    uint32_t total_groups = 0;
    uint32_t group_count = 0;
    int32_t map_id = -1;
    int32_t weather_id = -1;
    char map_name[64] = {};
    char map_res[24] = {};
    char json_path[260] = {};
    char status[160] = {};
    SceneScanGroup groups[kSceneScanMaxGroups] = {};
};

void scene_scan_request();
bool scene_scan_consume();
void scene_scan_publish(const SceneScanResult& res);
SceneScanResult scene_scan_result();

struct TexHighlightState {
    bool active = false;
    char fs_hash[24] = {};  // empty = match any FS (single-texture mode); non-empty = match this material group's FS
    uint32_t count = 0;
    uint64_t hashes[DeepPickDraw::kMaxTex] = {};
};

void tex_highlight_set(uint64_t content_hash);
void tex_highlight_set_group(const char* fs_hash, const uint64_t* hashes, uint32_t count);
void tex_highlight_clear();
uint32_t tex_highlight_seq();
TexHighlightState tex_highlight_state();
uint64_t tex_highlight_hash();

// Session-only HUD-less present toggle (used by Photo Mode / Free Camera and future VR HUD separation).
void set_hide_hud(bool on);
bool hide_hud_enabled();

}  // namespace nxrt::extras
