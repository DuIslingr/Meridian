// SPDX-License-Identifier: GPL-3.0-or-later
// Internal to src/services/: the per-service registration hooks that services::register_all() / reset_all() call.
// Each service file defines its own pair; a service that has nothing to reset defines an empty reset.
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "nxrt/input_source.h"
#include "nxrt/ipc.h"
#include "nxrt/services.h"

namespace nxrt::services {

// Registers `name` in the ipc registry and records it for registered_names().
void add(const std::string& name, ipc::ServiceFactory f);

// Convenience for "a service made of a command table": builds a Service named `name`, lets `setup` add its commands.
std::shared_ptr<ipc::Service> make_iface(const char* name, const std::function<void(ipc::Service&)>& setup);

// time.cpp, for tests: adds `ns` to the host clock the time service reads, as setting the clock would. time_reset() puts it back to 0.
void time_set_host_skew_for_test(int64_t ns);

// Forwards one stored vibration value to the sink registered with nxrt::hid::set_vibration_sink (input_source.cpp). npad_slot is the input
// slot (0..9), hand 0 = left or the only device, 1 = right. Does nothing when no sink is registered.
void vibration_dispatch(uint32_t npad_slot, int hand, const nxrt::hid::VibrationValue& v);

void register_fs();          void fs_reset();          // fs.cpp          fsp-srv (+ fsp-ldr, fsp-pr stubs)
void register_settings();    void settings_reset();    // settings.cpp    set, set:sys
void register_time();        void time_reset();        // time.cpp        time:u, time:a, time:s, time:r
void register_power();       void power_reset();       // power.cpp       apm, apm:p, apm:am, psm
void register_logfault();    void logfault_reset();    // logfault.cpp    lm, fatal:u, fatal:p, err:u
void register_am();          void am_reset();          // am.cpp          appletOE (appletAE)
void register_acc();         void acc_reset();         // acc.cpp         acc:u0, acc:u1
void register_hid();         void hid_reset();         // hid.cpp         hid
void register_pl();          void pl_reset();          // pl.cpp          pl:u (pl:s)
void register_network();     void network_reset();     // network.cpp     nifm, bsd, ssl, nim, friend, prepo, pctl, bcat, ldn, nsd, ...
void register_misc();        void misc_reset();        // misc.cpp        csrng, mm:u, hwopus, aoc:u, caps, mii, irs, nfc, nfp, ...
void register_ro();          void ro_reset();          // ro.cpp          ldr:ro
void register_audio();       void audio_reset();       // audio.cpp       audren:u (calls the two below)
void register_audio_out();   void audio_out_reset();   // audio_out.cpp   audout:u, audin:u
std::shared_ptr<ipc::Service> audio_out_manager();   std::shared_ptr<ipc::Service> audio_in_manager();   // for aud:u (Switch 2)
void register_vi_nv();       void vi_nv_reset();       // vi_nv.cpp       vi:u (vi:m, vi:s), nvdrv (nvdrv:a, nvdrv:s)

// bsd_loopback.cpp: the sockets of bsd:u that stay inside the program. When its last client goes, its sockets do.
void add_loopback_sockets(ipc::Service& s);
void loopback_client_opened();
void loopback_client_closed();
bool loopback_name(const std::string& name, uint32_t& ip);   // "localhost" or a written IPv4 address
// hwopus_session.cpp: the Switch 2 SDK's way to decode Opus (hwopus command 100).
std::shared_ptr<ipc::Service> make_hwopus_client_session();
// power.cpp: the nn::apm::PerformanceConfiguration in effect, which the applet manager answers too.
uint32_t apm_current_configuration();
// The nn::apm::CpuBoostMode a game asked for, over apm:sys or the applet manager.
void apm_set_cpu_boost_mode(uint32_t mode);
uint32_t apm_cpu_boost_mode();
// vi_nv.cpp: the layers a movie maker draws in (never shown): opens one (its binder id, 0 when no layer is free), closes it, and the
// IHOSBinderDriver they are reached through.
void vi_dock_changed();                              // the dock was used: the display service's events
// hid.cpp: the pads of players 1-8, as bits; the handheld one alone is bit 31.
uint32_t hid_connected_players();
uint32_t vi_offscreen_layer_open(uint64_t layer_id);
void vi_offscreen_layer_close(uint64_t layer_id);
std::shared_ptr<ipc::Service> vi_binder_driver();

// album.cpp: caps:su (photos saved as PNG into the album folder), registered by register_misc().
std::shared_ptr<ipc::Service> make_screenshot_app();
// The album folder: [album] dir (default "album"), a relative path taken from the exe's folder.
std::filesystem::path album_dir();
// Writes `width` x `height` linear RGBA8 pixels as a 24-bit PNG (alpha dropped). False, with the failing step in `err`, on error.
bool album_write_png(const std::filesystem::path& file, const uint8_t* rgba, uint32_t width, uint32_t height, std::string* err);

}  // namespace nxrt::services
