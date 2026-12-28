// SPDX-License-Identifier: GPL-3.0-or-later
// What the game hears of a lost GPU. [nvn] gpu_lost = hide in this group (the other answer: test_nvn_gpu_lost_report.cpp); the loss is a made-up one.
#include "nvn_app.h"
#include "nxrt/config.h"
NXTEST_GROUP(gfx_nvn_gpu_lost)

using namespace nvnapp;

NXTEST(the_game_runs_on) {
    App app;
    if (!app.init()) { nxtest::skip(app.error.c_str()); return; }
    auto& api = app.api;
    auto run = [&](NVNsync* sync) {
        auto cb = app.make_cmdbuf();
        api.nvnCommandBufferBeginRecording(cb->obj.get());
        app.end_and_submit(*cb);
        api.nvnQueueFenceSync(app.queue.get(), sync, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
        api.nvnQueueFlush(app.queue.get());
        return cb;
    };
    NVNsync before, after;
    CHECK(api.nvnSyncInitialize(&before, app.device.get()));
    CHECK(api.nvnSyncInitialize(&after, app.device.get()));
    auto a = run(&before);
    CHECK(api.nvnSyncWait(&before, UINT64_MAX) != NVN_SYNC_WAIT_RESULT_FAILED);
    CHECK_EQ(static_cast<int>(api.nvnQueueGetError(app.queue.get(), nullptr)), static_cast<int>(NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR));
    app.finish();
    app.dev->note_device_lost(VK_ERROR_DEVICE_LOST, "a loss made up by the test");
    auto b = run(&after);
    int index = -1;
    CHECK_EQ(static_cast<int>(api.nvnQueueGetError(app.queue.get(), nullptr)), static_cast<int>(NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR));
    CHECK(api.nvnSyncWait(&after, UINT64_MAX) != NVN_SYNC_WAIT_RESULT_FAILED);
    CHECK_EQ(static_cast<int>(api.nvnWindowAcquireTexture(app.window.get(), nullptr, &index)), static_cast<int>(NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS));
    api.nvnSyncFinalize(&before);
    api.nvnSyncFinalize(&after);
}
