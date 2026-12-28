// SPDX-License-Identifier: GPL-3.0-or-later
// [nvn] submit_batch = frame: the game's submissions wait for the present. They must still reach the GPU when the render thread itself waits for them
// and when the present is left out.
#include <chrono>
#include <thread>

#include "../../src/gfx/vk_fault.h"
#include "nvn_app.h"
#include "nvn_gpu_internal.h"
#include "nxrt/config.h"
NXTEST_GROUP(gfx_nvn_frame_batch)

using namespace nvnapp;
namespace gpu = nxrt::nvn::be::gpu;

namespace {
struct Work {
    App app;
    std::vector<std::unique_ptr<App::CmdBuf>> cbs;
    bool init() {
        nxrt::config_set("nvn", "submit_batch", "frame");
        return app.init();
    }
    uint64_t submit() {
        cbs.push_back(app.make_cmdbuf());
        const App::Buf b = app.make_buffer(256);
        app.api.nvnCommandBufferBeginRecording(cbs.back()->obj.get());
        app.api.nvnCommandBufferClearBuffer(cbs.back()->obj.get(), b.address, 256, 7);
        app.end_and_submit(*cbs.back());
        return gpu::last_serial();
    }
    // Without asking for the flush, as serial_done and the sync waits do.
    bool arrives(uint64_t serial) {
        for (int i = 0; i < 500; ++i) {
            gpu::poll_completed();
            if (gpu::completed_serial() >= serial) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
};
}  // namespace

NXTEST(render_thread_waits_for_its_own_batch) {
    Work w;
    REQUIRE(w.init());
    const uint64_t serial = w.submit();
    bool done = false;
    gpu::run_on_render_thread([&] { done = gpu::wait_serial(serial, 1000ull * 1000 * 1000); });
    CHECK(done);
}

NXTEST(left_out_present_sends_the_batch) {
    Work w;
    REQUIRE(w.init());
    const int index = w.app.acquire();
    const uint64_t serial = w.submit();
    gpu::run_on_render_thread([] {});                         // recorded
    nxrt::gfx::fault_arm(nxrt::gfx::Fault::BeginCommands, 1);     // the present finds no command buffer
    w.app.api.nvnQueuePresentTexture(w.app.queue.get(), w.app.window.get(), index);
    CHECK(w.arrives(serial));
    nxrt::gfx::fault_disarm_all();
}
