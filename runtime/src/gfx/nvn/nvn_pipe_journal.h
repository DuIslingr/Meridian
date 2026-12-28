// SPDX-License-Identifier: GPL-3.0-or-later
// Pipelines that crash the GPU driver's compiler (src/gfx/nvn/nvn_pipe_journal.cpp). Such a crash comes back at every start, at the same place,
// and nothing in the game can be changed about it. So each pipeline is written to a small file before the driver gets it. When the process then
// crashes on the thread that is compiling, the next start gives that pipeline a strike: with one it is built without optimisation, with two it is
// not built and its draws are left out. A run that is closed or killed in the middle of a compile gives none.
#pragma once
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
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
    int begin(uint64_t id, bool compute);
    void end(int slot);
    // From the crash report: marks the compile this thread is in. Returns the line for the report, empty when the thread is in none.
    std::string crashed();

private:
    struct Slot { uint64_t id = 0; uint32_t flags = 0, compute = 0; };
    struct Header { char magic[8]; uint32_t version, slots; };
    void write_slot(int i);
    void save_quarantine() const;

    mutable std::mutex mu_;
    std::FILE* file_ = nullptr;
    std::string quarantine_path_;
    Slot slots_[kSlots];
    std::unordered_map<uint64_t, int> strikes_;
};

PipeJournal& pipe_journal();       // the process's own, opened with the pipeline cache

}  // namespace nxrt::nvn::be::gpu
