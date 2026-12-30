// SPDX-License-Identifier: GPL-3.0-or-later
// The table of known driver faults and the choice of the screen's format, on made-up drivers and screens.
#include "../../src/gfx/surface_format.h"
#include "../../src/gfx/vk_driver_notes.h"
#include "../test_framework.h"
NXTEST_GROUP(gfx_driver_notes)

using namespace nxrt::gfx;

NXTEST(versions_as_players_know_them) {
    CHECK_EQ(driver_version_of(VK_DRIVER_ID_MESA_RADV, VK_MAKE_VERSION(26, 0, 5), "Mesa 26.0.5", false), driver_version(26, 0, 5));
    CHECK_EQ(driver_version_of(VK_DRIVER_ID_AMD_PROPRIETARY, VK_MAKE_VERSION(2, 0, 388), "26.3.1 (LLPC)", true), driver_version(26, 3, 1));
    CHECK_EQ(driver_version_of(VK_DRIVER_ID_AMD_PROPRIETARY, VK_MAKE_VERSION(2, 0, 388), "AMD proprietary driver", true), 0u);
    CHECK_EQ(driver_version_of(VK_DRIVER_ID_NVIDIA_PROPRIETARY, 580u << 22 | 95u << 14, "580.95.05", false), driver_version(580, 95));
}

NXTEST(notes_fit_their_drivers) {
    const auto n = [](VkDriverId id, const char* device, uint32_t v) { return driver_notes({id, device, v}).size(); };
    const char* n31 = "AMD Radeon RX 7900 XTX (RADV NAVI31)";
    CHECK_EQ(n(VK_DRIVER_ID_MESA_RADV, n31, driver_version(26, 3, 3)), size_t(0));
    CHECK_EQ(n(VK_DRIVER_ID_MESA_RADV, n31, driver_version(26, 0, 4)), size_t(1));
    CHECK_EQ(n(VK_DRIVER_ID_MESA_RADV, n31, driver_version(26, 0, 5)), size_t(0));
    CHECK_EQ(n(VK_DRIVER_ID_MESA_RADV, "AMD Radeon RX 5700 XT (RADV NAVI10)", driver_version(26, 1, 0)), size_t(1));
    CHECK_EQ(n(VK_DRIVER_ID_MESA_RADV, "AMD Radeon RX 580 Series (RADV POLARIS10)", driver_version(25, 0, 0)), size_t(1));
    CHECK_EQ(n(VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 7900 XTX", driver_version(26, 4, 1)), size_t(1));
    CHECK_EQ(n(VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 7900 XTX", driver_version(26, 6, 1)), size_t(0));
    CHECK_EQ(n(VK_DRIVER_ID_AMD_PROPRIETARY, "Radeon RX 580 Series", driver_version(26, 6, 1)), size_t(1));
    CHECK_EQ(n(VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 5700 XT", driver_version(26, 6, 1)), size_t(0));
    CHECK_EQ(n(VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 5700 XT", 0), size_t(0));         // version not known: say nothing
    CHECK_EQ(n(VK_DRIVER_ID_NVIDIA_PROPRIETARY, "NVIDIA GeForce RTX 3080", driver_version(580, 95)), size_t(0));
    CHECK_EQ(n(VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, "Intel(R) Arc(tm) A770 Graphics (DG2)", driver_version(25, 0, 2)), size_t(1));
    CHECK_EQ(n(VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, "Intel(R) Arc(tm) A770 Graphics (DG2)", driver_version(25, 0, 3)), size_t(0));
}

NXTEST(feedback_layout_only_where_it_works) {
    CHECK(feedback_layout_trusted({VK_DRIVER_ID_MESA_RADV, "AMD Radeon RX 6600 XT (RADV NAVI23)", driver_version(25, 0)}));
    CHECK(feedback_layout_trusted({VK_DRIVER_ID_NVIDIA_PROPRIETARY, "NVIDIA GeForce RTX 3080", driver_version(580, 95)}));
    CHECK(!feedback_layout_trusted({VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 6600 XT", driver_version(26, 6, 4)}));
    CHECK(!feedback_layout_trusted({VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 7900 XTX", driver_version(25, 10, 2)}));
    CHECK(feedback_layout_trusted({VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 7900 XTX", driver_version(26, 6, 1)}));
}

NXTEST(targets_of_their_own_memory_on_rdna4) {
    CHECK(wants_dedicated_targets({VK_DRIVER_ID_MESA_RADV, "AMD Radeon RX 9070 XT (RADV NAVI48)", driver_version(26, 3)}));
    CHECK(wants_dedicated_targets({VK_DRIVER_ID_MESA_RADV, "AMD Radeon RX 9070 XT (RADV GFX1201)", driver_version(25, 1, 2)}));
    CHECK(!wants_dedicated_targets({VK_DRIVER_ID_MESA_RADV, "AMD Radeon RX 7900 XTX (RADV NAVI31)", driver_version(26, 3)}));
    CHECK(!wants_dedicated_targets({VK_DRIVER_ID_AMD_PROPRIETARY, "AMD Radeon RX 9070 XT", driver_version(26, 6, 1)}));
}

NXTEST(screen_format_is_a_plain_one) {
    constexpr VkColorSpaceKHR normal = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, hdr = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    const auto pick = [](std::vector<VkSurfaceFormatKHR> v) { return pick_sdr_format(v); };
    CHECK_EQ(int(pick({{VK_FORMAT_B8G8R8A8_SRGB, normal}, {VK_FORMAT_R8G8B8A8_UNORM, normal}}).format), int(VK_FORMAT_R8G8B8A8_UNORM));
    const VkSurfaceFormatKHR ten = pick({{VK_FORMAT_A2B10G10R10_UNORM_PACK32, hdr}, {VK_FORMAT_B8G8R8A8_SRGB, normal}, {VK_FORMAT_A2B10G10R10_UNORM_PACK32, normal}});
    CHECK_EQ(int(ten.format), int(VK_FORMAT_A2B10G10R10_UNORM_PACK32));
    CHECK_EQ(int(ten.colorSpace), int(normal));
    CHECK_EQ(int(pick({{VK_FORMAT_R16G16B16A16_SFLOAT, hdr}, {VK_FORMAT_B8G8R8A8_SRGB, normal}}).format), int(VK_FORMAT_B8G8R8A8_SRGB));
    CHECK_EQ(int(pick({}).format), int(VK_FORMAT_B8G8R8A8_UNORM));
}
