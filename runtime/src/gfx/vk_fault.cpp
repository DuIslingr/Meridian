// SPDX-License-Identifier: GPL-3.0-or-later
// Vulkan failures on demand (declarations in vk_fault.h).
#include "vk_fault.h"

#include <cstdlib>
#include <mutex>

#include "nxrt/log.h"

namespace nxrt::gfx {

std::atomic<uint32_t> g_faults_armed{0};

namespace {
constexpr const char* kNames[] = {"descriptor_set", "present_submit", "guest_submit", "begin_commands", "end_commands", "device_memory", "swapchain", "compile_crash", "pipeline_memory"};
static_assert(sizeof kNames / sizeof kNames[0] == static_cast<size_t>(Fault::Count));
struct Slot {
    uint32_t skip = 0, left = 0;
    bool told = false;
};
std::mutex g_mu;
Slot g_slots[static_cast<size_t>(Fault::Count)];
}  // namespace

bool fault_take(Fault f) {
    std::lock_guard<std::mutex> lk(g_mu);
    Slot& s = g_slots[static_cast<size_t>(f)];
    if (s.skip) { --s.skip; return false; }
    if (!s.left) return false;
    if (--s.left == 0) g_faults_armed.fetch_and(~(1u << static_cast<uint32_t>(f)));
    if (!s.told) NXLOG_W("gfx.fault", "%s fails on request (%u more)", kNames[static_cast<size_t>(f)], s.left);
    s.told = true;
    return true;
}

void fault_arm(Fault f, uint32_t first, uint32_t count) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_slots[static_cast<size_t>(f)] = {first ? first - 1 : 0, count, false};
    const uint32_t bit = 1u << static_cast<uint32_t>(f);
    if (count) g_faults_armed.fetch_or(bit);
    else g_faults_armed.fetch_and(~bit);
}

void fault_disarm_all() {
    std::lock_guard<std::mutex> lk(g_mu);
    for (Slot& s : g_slots) s = {};
    g_faults_armed.store(0);
}

bool fault_arm_text(const std::string& text) {
    bool ok = true;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(',', at);
        if (end == std::string::npos) end = text.size();
        std::string item = text.substr(at, end - at);
        at = end + 1;
        while (!item.empty() && item.front() == ' ') item.erase(0, 1);
        while (!item.empty() && item.back() == ' ') item.pop_back();
        if (item.empty()) continue;
        const size_t a = item.find('@');
        const std::string name = item.substr(0, a);
        uint32_t first = 1, count = 1;
        bool good = true;
        if (a != std::string::npos) {
            char* e = nullptr;
            first = static_cast<uint32_t>(std::strtoul(item.c_str() + a + 1, &e, 10));
            good = first != 0;
            if (good && *e == 'x') {
                count = static_cast<uint32_t>(std::strtoul(e + 1, &e, 10));
                good = count != 0;
            }
            good = good && *e == 0;
        }
        size_t i = 0;
        while (i < static_cast<size_t>(Fault::Count) && name != kNames[i]) ++i;
        if (!good || i == static_cast<size_t>(Fault::Count)) { ok = false; continue; }
        fault_arm(static_cast<Fault>(i), first, count);
    }
    return ok;
}

}  // namespace nxrt::gfx
