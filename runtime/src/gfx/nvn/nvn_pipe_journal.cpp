// SPDX-License-Identifier: GPL-3.0-or-later
// The compile journal (declarations and purpose in nvn_pipe_journal.h).
#include "nvn_pipe_journal.h"

#include <cstring>
#include <set>

#include "nxrt/diag.h"
#include "nxrt/log.h"

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "nvn.pipejournal";
constexpr char kMagic[8] = {'N', 'X', 'P', 'J', 'R', 'N', 'L', '1'};
constexpr uint32_t kVersion = 1;
enum : uint32_t { kInUse = 1, kBlamed = 2 };

thread_local const PipeJournal* t_journal = nullptr;      // the journal and slot of the compile this thread is in
thread_local int t_slot = -1;

std::string crash_line() { return pipe_journal().crashed(); }
const bool g_registered = (diag_add_report(crash_line), true);

}  // namespace

PipeJournal& pipe_journal() {
    static PipeJournal* j = new PipeJournal();      // never destroyed: the crash report may ask for it at any time
    return *j;
}

bool PipeJournal::open(const std::string& base) {
    close();
    (void)g_registered;
    std::lock_guard<std::mutex> lk(mu_);
    quarantine_path_ = base + ".quarantine.txt";
    if (std::FILE* f = std::fopen(quarantine_path_.c_str(), "r")) {
        char line[128];
        while (std::fgets(line, sizeof line, f)) {
            unsigned long long id = 0;
            int n = 0;
            if (line[0] != '#' && std::sscanf(line, "%llx %d", &id, &n) == 2 && n > 0) strikes_[id] = n;
        }
        std::fclose(f);
    }
    const std::string path = base + ".journal";
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        Header h = {};
        Slot s[kSlots];
        if (std::fread(&h, sizeof h, 1, f) == 1 && !std::memcmp(h.magic, kMagic, sizeof kMagic) && h.version == kVersion && h.slots == kSlots &&
            std::fread(s, sizeof(Slot), kSlots, f) == kSlots) {
            std::set<uint64_t> blamed;       // one strike a crash, also when two threads compiled the same pipeline
            for (const Slot& x : s) {
                if ((x.flags & (kInUse | kBlamed)) != (kInUse | kBlamed) || !blamed.insert(x.id).second) continue;
                const int n = ++strikes_[x.id];
                NXLOG_W(kTag, "the last run crashed in the GPU driver while it compiled %s pipeline %016llx: %s", x.compute ? "compute" : "graphics",
                        static_cast<unsigned long long>(x.id), n == 1 ? "it is built without optimisation from now on" : "it is not built any more, its draws are left out");
            }
            if (!blamed.empty()) save_quarantine();
        }
        std::fclose(f);
    }
    file_ = std::fopen(path.c_str(), "wb");
    if (!file_) {
        NXLOG_W(kTag, "%s cannot be written: compiles are not recorded", path.c_str());
        return false;
    }
    std::setvbuf(file_, nullptr, _IONBF, 0);       // what is written is the system's at once and outlives the process
    Header h = {};
    std::memcpy(h.magic, kMagic, sizeof kMagic);
    h.version = kVersion;
    h.slots = kSlots;
    std::fwrite(&h, sizeof h, 1, file_);
    std::fwrite(slots_, sizeof(Slot), kSlots, file_);
    if (!strikes_.empty())
        NXLOG_I(kTag, "%zu pipelines are in %s: delete the file to try them again, after a driver update for one", strikes_.size(), quarantine_path_.c_str());
    return true;
}

void PipeJournal::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (file_) std::fclose(file_);
    file_ = nullptr;
    strikes_.clear();
    for (Slot& s : slots_) s = {};
}

bool PipeJournal::is_open() const {
    std::lock_guard<std::mutex> lk(mu_);
    return file_ != nullptr;
}

int PipeJournal::strikes(uint64_t id) const {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = strikes_.find(id);
    return it != strikes_.end() ? it->second : 0;
}

void PipeJournal::write_slot(int i) {
    if (!file_) return;
    if (std::fseek(file_, static_cast<long>(sizeof(Header) + static_cast<size_t>(i) * sizeof(Slot)), SEEK_SET) == 0) std::fwrite(&slots_[i], sizeof(Slot), 1, file_);
}

int PipeJournal::begin(uint64_t id, bool compute) {
    if (!id) return -1;
    std::lock_guard<std::mutex> lk(mu_);
    if (!file_) return -1;
    for (uint32_t i = 0; i < kSlots; ++i) {
        if (slots_[i].flags) continue;
        slots_[i] = {id, kInUse, compute ? 1u : 0u};
        write_slot(static_cast<int>(i));
        t_journal = this;
        t_slot = static_cast<int>(i);
        return t_slot;
    }
    return -1;
}

void PipeJournal::end(int slot) {
    if (slot < 0) return;
    std::lock_guard<std::mutex> lk(mu_);
    slots_[slot] = {};
    write_slot(slot);
    t_journal = nullptr;
    t_slot = -1;
}

std::string PipeJournal::crashed() {
    if (t_journal != this || t_slot < 0) return {};
    // The thread that crashed is inside the driver, so it does not hold the lock; another one may, for a moment.
    std::lock_guard<std::mutex> lk(mu_);
    Slot& s = slots_[t_slot];
    s.flags |= kBlamed;
    write_slot(t_slot);
    char b[200];
    std::snprintf(b, sizeof b, "this thread was in the GPU driver, compiling %s pipeline %016llx: the next start builds it %s\n", s.compute ? "compute" : "graphics",
                  static_cast<unsigned long long>(s.id), strikes_.count(s.id) ? "no more" : "without optimisation");
    return b;
}

void PipeJournal::save_quarantine() const {
    std::FILE* f = std::fopen(quarantine_path_.c_str(), "w");
    if (!f) {
        NXLOG_W(kTag, "%s cannot be written", quarantine_path_.c_str());
        return;
    }
    std::fputs("# Pipelines that crashed the GPU driver's compiler: <id> <strikes>. 1: built without optimisation, 2: not built.\n"
               "# Delete this file, or a line of it, to try them again (after a driver update for one).\n", f);
    for (const auto& kv : strikes_) std::fprintf(f, "%016llx %d\n", static_cast<unsigned long long>(kv.first), kv.second);
    std::fclose(f);
}

}  // namespace nxrt::nvn::be::gpu
