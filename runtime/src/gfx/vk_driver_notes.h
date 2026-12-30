// SPDX-License-Identifier: GPL-3.0-or-later
// Graphics drivers known to draw wrong pictures, hang or crash with what this runtime uses. The device logs the lines that fit it, so a player sees that
// an update helps before anyone looks for the fault in a game. Facts from Mesa's commits and release notes, RPCS3's, Cemu's and Dolphin's issues.
#pragma once
#include <vulkan/vulkan_core.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace nxrt::gfx {

struct DriverIdentity {
    VkDriverId id = static_cast<VkDriverId>(0);
    std::string device;                  // VkPhysicalDeviceProperties::deviceName
    uint32_t version = 0;                // comparable, see driver_version_of; 0: not known
};

constexpr uint32_t driver_version(uint32_t major, uint32_t minor, uint32_t patch = 0) { return major << 22 | minor << 12 | patch; }

// A number to compare, in the scheme players know: Mesa 26.0.5, Adrenalin 26.6.1 (AMD's Windows driver has it in driverInfo only), NVIDIA 580.95,
// Intel's 101.4382.
inline uint32_t driver_version_of(VkDriverId id, uint32_t raw, const char* info, bool windows) {
    if (id == VK_DRIVER_ID_NVIDIA_PROPRIETARY) return driver_version(raw >> 22, raw >> 14 & 0xff);
    if (id == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS && windows) return driver_version(raw >> 14, raw & 0x3fff ? (raw & 0x3fff) >> 4 : 0, raw & 0xf);
    if (id == VK_DRIVER_ID_AMD_PROPRIETARY) {
        unsigned a = 0, b = 0, c = 0;
        return info && std::sscanf(info, "%u.%u.%u", &a, &b, &c) >= 2 && a < 100 ? driver_version(a, b, c) : 0;
    }
    return driver_version(VK_VERSION_MAJOR(raw), VK_VERSION_MINOR(raw), VK_VERSION_PATCH(raw));
}

struct DriverNote {
    VkDriverId id;
    const char* devices;                 // parts of the device's name, separated by '|'; empty: all
    uint32_t from, before;               // [from, before)
    const char* text;
};
inline constexpr DriverNote kDriverNotes[] = {
    {VK_DRIVER_ID_MESA_RADV, "", driver_version(25, 3), driver_version(26, 0, 5), "a shader with a loop can run for ever and reset the GPU; Mesa 26.0.5 or newer has the fix"},
    {VK_DRIVER_ID_MESA_RADV, "VEGA10", 0, driver_version(26, 1, 3), "reads at the end of an allocation can stop the GPU; Mesa 26.1.3 or newer has the fix"},
    {VK_DRIVER_ID_MESA_RADV, "POLARIS|VEGA", 0, driver_version(25, 3, 4), "primitive restart can hang the GPU; Mesa 25.3.4 or newer has the fix"},
    {VK_DRIVER_ID_MESA_RADV, "NAVI10|NAVI12|NAVI14", 0, driver_version(26, 2, 2), "random hangs; Mesa 26.2.2 or newer has the fix (until then RADV_DEBUG=nonggc helps)"},
    {VK_DRIVER_ID_MESA_RADV, "NAVI44|NAVI48|GFX1200|GFX1201", 0, driver_version(25, 0, 7), "random hangs with stencil; Mesa 25.1.2 or newer has the fix"},
    {VK_DRIVER_ID_MESA_RADV, "NAVI44|NAVI48|GFX1200|GFX1201", driver_version(25, 1), driver_version(25, 1, 2), "random hangs with stencil; Mesa 25.1.2 or newer has the fix"},
    {VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, "", 0, driver_version(25, 0, 3), "broken geometry where a shader leaves the point size out; Mesa 25.0.3 or newer has the fix"},
    {VK_DRIVER_ID_AMD_PROPRIETARY, "", 1, driver_version(25, 11, 1), "the depth test can fail with several render targets; Adrenalin 26.6.1 or newer is advised"},
    {VK_DRIVER_ID_AMD_PROPRIETARY, "", driver_version(26, 3, 1), driver_version(26, 6, 1), "wrong depth, light and bloom; Adrenalin 26.6.1 or newer has the fix"},
    {VK_DRIVER_ID_AMD_PROPRIETARY, "RX 4|RX 5", 1, driver_version(99, 0), "primitive restart may reset the GPU on the RX 400 and 500 series"},
    {VK_DRIVER_ID_NVIDIA_PROPRIETARY, "", 1, driver_version(515, 0), "crashes when several threads build pipelines; a newer driver, or [nvn] serial_compiles = 1"},
    {VK_DRIVER_ID_NVIDIA_PROPRIETARY, "", 1, driver_version(531, 0), "glitches with pipeline libraries; a newer driver, or [nvn] gpl = 0"},
};

inline bool driver_note_fits(const DriverNote& n, const DriverIdentity& d) {
    if (n.id != d.id || !d.version || d.version < n.from || d.version >= n.before) return false;
    std::string_view parts = n.devices;
    if (parts.empty()) return true;
    for (;;) {
        const size_t bar = parts.find('|');
        const std::string_view one = parts.substr(0, bar);
        // whole names only at the end: "RX 5" is the RX 580, not the RX 5700
        const size_t at = d.device.find(one);
        const auto digits_after = [&] { size_t k = at + one.size(), c = 0; while (k < d.device.size() && d.device[k] >= '0' && d.device[k] <= '9') { ++k; ++c; } return c; };
        if (at != std::string::npos && (one.substr(0, 3) != "RX " || digits_after() == 2)) return true;
        if (bar == std::string_view::npos) return false;
        parts.remove_prefix(bar + 1);
    }
}
inline std::vector<const char*> driver_notes(const DriverIdentity& d) {
    std::vector<const char*> out;
    for (const DriverNote& n : kDriverNotes)
        if (driver_note_fits(n, d)) out.push_back(n.text);
    return out;
}

// Mesa on RDNA 4: when memory runs short the kernel moves a render target out, uncompressed, and compresses it again on the way back only if its memory
// carries the image's tiling, which only memory of its own does (radv_device_memory.c). In a shared block it stays slower until it is made again.
inline bool wants_dedicated_targets(const DriverIdentity& d) {
    if (d.id != VK_DRIVER_ID_MESA_RADV) return false;
    for (const char* name : {"NAVI44", "NAVI48", "GFX1200", "GFX1201"})
        if (d.device.find(name) != std::string::npos) return true;
    return false;
}

// VK_EXT_attachment_feedback_loop_layout: AMD's Windows drivers 25.3 to 26.1 hung with it, and corruption is still reported for RDNA 1 and 2 (RPCS3
// #17739, #17943, #17267). Without it a target that is sampled while it is drawn to is copied first.
inline bool feedback_layout_trusted(const DriverIdentity& d) {
    if (d.id != VK_DRIVER_ID_AMD_PROPRIETARY) return true;
    const bool rdna3_up = d.device.find("RX 7") != std::string::npos || d.device.find("RX 9") != std::string::npos;
    return rdna3_up && d.version >= driver_version(26, 2);
}

}  // namespace nxrt::gfx
