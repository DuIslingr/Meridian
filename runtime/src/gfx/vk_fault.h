// SPDX-License-Identifier: GPL-3.0-or-later
// Vulkan failures on demand (src/gfx/vk_fault.cpp): the tests use them to run the paths of a short or failing GPU, which no healthy machine reaches,
// and [gfx] fault_inject arms them in a game. A place that can fail asks fault_hit() and, when it says so, acts as if the driver had failed.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace nxrt::gfx {

enum class Fault : uint32_t {
    DescriptorSet,       // "descriptor_set": a descriptor set cannot be allocated
    PresentSubmit,       // "present_submit": the submission of a presented frame fails, out of device memory
    GuestSubmit,         // "guest_submit": a submission of the game's work fails, out of device memory
    BeginCommands,       // "begin_commands": vkBeginCommandBuffer fails
    EndCommands,         // "end_commands": vkEndCommandBuffer fails
    DeviceMemory,        // "device_memory": an image or a device-local buffer finds no video memory
    Swapchain,           // "swapchain": the swapchain cannot be created
    CompileCrash,        // "compile_crash": the driver crashes on a pipeline, as far as nvn_pipe_journal.h can see (the process goes on)
    PipelineMemory,      // "pipeline_memory": the driver has no memory for a pipeline
    Count
};

extern std::atomic<uint32_t> g_faults_armed;                  // bit per Fault
bool fault_take(Fault f);
// True when this attempt has to fail. One relaxed load while nothing is armed.
inline bool fault_hit(Fault f) { return (g_faults_armed.load(std::memory_order_relaxed) >> static_cast<uint32_t>(f) & 1u) != 0 && fault_take(f); }
// The attempts first .. first + count - 1 from now on fail (first counts from 1). A count of 0 disarms.
void fault_arm(Fault f, uint32_t first, uint32_t count = 1);
void fault_disarm_all();
// "present_submit@3, device_memory@10x50": the third present submission, then 50 allocations from the tenth on. False: `text` is not understood
// (what was readable is armed).
bool fault_arm_text(const std::string& text);

}  // namespace nxrt::gfx
