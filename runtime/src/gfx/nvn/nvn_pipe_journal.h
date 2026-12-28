// SPDX-License-Identifier: GPL-3.0-or-later
// Pipelines that crash the GPU driver's compiler (src/gfx/nvn/nvn_pipe_journal.cpp). Such a crash comes back at every start, at the same place,
// and nothing in the game can be changed about it. So each pipeline is written to a small file before the driver gets it. When the process then
// crashes on the thread that is compiling, the next start gives that pipeline a strike: with one it is built without optimisation, with two it is
// not built and its draws are left out. A run that is closed or killed in the middle of a compile gives none, unless that compile had been at the
// driver for minutes or the process had grown by gigabytes in it: then nothing but the end of the process could stop it.
#pragma once
#include <cstdint>
#include <cstdio>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace nxrt::nvn::be::gpu {

class PipeJournal {
public:
    static constexpr uint32_t kSlots = 64;       // compiles at the same time that can be recorded
    ~PipeJournal() { close(); }

    // Files: <base>.journal (this run's compiles) and <base>.quarantine.txt (the strikes). Reads what the last run left behind.
    bool open(const std::string& base);
    void close();
    bool is_open() const;

    int strikes(uint64_t id) const;
    // Around one compile, on the thread that makes it. `slot` is what begin returned; -1 (not recorded) is fine.
    // shaders: what the reports call it ("vs <hash> fs <hash>").
    int begin(uint64_t id, bool compute, const char* shaders = "");
    void end(int slot);
    // From the crash and freeze reports: marks the compile this thread is in, and names it. On a thread that is in none it names every compile
    // that is at the driver, and marks nothing. Empty when there is none.
    std::string crashed();

    // Compiles that do not come back: each look (a few a second) marks those that have been at the driver for hang_seconds, or in which the
    // process has grown by grow_bytes. The mark goes when the driver returns after all. 0: not looked at.
    struct Limits { double hang_seconds = 0; uint64_t grow_bytes = 0; };
    void look(double now_seconds, uint64_t (*process_bytes)(), const Limits& l);
    void watch(const Limits& l);     // a thread that does so until close()

private:
    struct Slot { uint64_t id = 0; uint32_t flags = 0, compute = 0; char shaders[80] = {}; };
    struct Live { double since = 0; uint64_t bytes = 0; bool measured = false; };       // what the file does not need
    struct Header { char magic[8]; uint32_t version, slots; };
    void write_slot(int i);
    void save_quarantine() const;

    mutable std::mutex mu_;
    std::FILE* file_ = nullptr;
    std::string quarantine_path_;
    Slot slots_[kSlots];
    Live live_[kSlots];
    std::thread watcher_;
    std::condition_variable watch_cv_;
    bool watch_stop_ = false;
    std::unordered_map<uint64_t, int> strikes_;
};

PipeJournal& pipe_journal();       // the process's own, opened with the pipeline cache

}  // namespace nxrt::nvn::be::gpu
