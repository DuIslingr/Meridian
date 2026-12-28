// SPDX-License-Identifier: GPL-3.0-or-later
// The compile journal (declarations and purpose in nvn_pipe_journal.h).
#include "nvn_pipe_journal.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <set>

#include "nxrt/diag.h"
#include "nxrt/log.h"
#include "nxrt/memguard.h"

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "nvn.pipejournal";
constexpr char kMagic[8] = {'N', 'X', 'P', 'J', 'R', 'N', 'L', '2'};
constexpr uint32_t kVersion = 2;
constexpr double kGrowAfter = 1.5;       // seconds at the driver before the process size is looked at
enum : uint32_t { kInUse = 1, kBlamed = 2 };

thread_local const PipeJournal* t_journal = nullptr;      // the journal and slot of the compile this thread is in
thread_local int t_slot = -1;

std::string crash_line() { return pipe_journal().crashed(); }
const bool g_registered = (diag_add_report(crash_line), true);

double now_seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// What a compiler allocates shows here; the game's own memory is left out where that is cheap (the game's heap is shared memory).
uint64_t process_bytes() {
#ifdef _WIN32
    return memguard_footprint();
#else
    uint64_t total = 0;       // the exact private commit stops the whole process for tens of milliseconds here (core/win_compat_sysinfo.cpp)
    if (std::FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f))
            if (!std::strncmp(line, "RssAnon:", 8) || !std::strncmp(line, "VmSwap:", 7)) total += std::strtoull(std::strchr(line, ':') + 1, nullptr, 10) * 1024;
        std::fclose(f);
    }
    return total;
#endif
}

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
            for (Slot& x : s) {
                x.shaders[sizeof x.shaders - 1] = 0;
                if ((x.flags & (kInUse | kBlamed)) != (kInUse | kBlamed) || !blamed.insert(x.id).second) continue;
                const int n = ++strikes_[x.id];
                NXLOG_W(kTag, "the last run ended in the GPU driver while it compiled %s pipeline %016llx (%s): %s", x.compute ? "compute" : "graphics",
                        static_cast<unsigned long long>(x.id), x.shaders, n == 1 ? "it is built without optimisation from now on" : "it is not built any more, its draws are left out");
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
    {
        std::lock_guard<std::mutex> lk(mu_);
        watch_stop_ = true;
    }
    watch_cv_.notify_all();
    if (watcher_.joinable()) watcher_.join();
    std::lock_guard<std::mutex> lk(mu_);
    watch_stop_ = false;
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

int PipeJournal::begin(uint64_t id, bool compute, const char* shaders) {
    if (!id) return -1;
    std::lock_guard<std::mutex> lk(mu_);
    if (!file_) return -1;
    for (uint32_t i = 0; i < kSlots; ++i) {
        if (slots_[i].flags) continue;
        slots_[i] = {id, kInUse, compute ? 1u : 0u, {}};
        std::snprintf(slots_[i].shaders, sizeof slots_[i].shaders, "%s", shaders ? shaders : "");
        live_[i] = {now_seconds(), 0, false};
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
    if (slots_[slot].flags & kBlamed)
        NXLOG_I(kTag, "pipeline %016llx came back from the GPU driver after %.0f s", static_cast<unsigned long long>(slots_[slot].id), now_seconds() - live_[slot].since);
    slots_[slot] = {};
    write_slot(slot);
    t_journal = nullptr;
    t_slot = -1;
}

std::string PipeJournal::crashed() {
    char b[320];
    if (t_journal != this || t_slot < 0) {       // a freeze, or a crash elsewhere: whoever holds the lock may be stopped, so it is not waited for
        std::unique_lock<std::mutex> lk(mu_, std::try_to_lock);
        std::string out;
        if (!lk.owns_lock()) return out;
        const double now = now_seconds();
        for (uint32_t i = 0; i < kSlots; ++i) {
            const Slot& s = slots_[i];
            if (!s.flags) continue;
            std::snprintf(b, sizeof b, "in the GPU driver for %.1f s: %s pipeline %016llx (%s)\n", now - live_[i].since, s.compute ? "compute" : "graphics",
                          static_cast<unsigned long long>(s.id), s.shaders);
            out += b;
        }
        return out;
    }
    // The thread that crashed is inside the driver, so it does not hold the lock; another one may, for a moment.
    std::lock_guard<std::mutex> lk(mu_);
    Slot& s = slots_[t_slot];
    s.flags |= kBlamed;
    write_slot(t_slot);
    std::snprintf(b, sizeof b, "this thread was in the GPU driver, compiling %s pipeline %016llx (%s): the next start builds it %s\n", s.compute ? "compute" : "graphics",
                  static_cast<unsigned long long>(s.id), s.shaders, strikes_.count(s.id) ? "no more" : "without optimisation");
    return b;
}

void PipeJournal::look(double now, uint64_t (*bytes)(), const Limits& l) {
    std::lock_guard<std::mutex> lk(mu_);
    uint64_t have = 0;
    for (uint32_t i = 0; i < kSlots; ++i) {
        Slot& s = slots_[i];
        Live& v = live_[i];
        const double age = now - v.since;
        if (!s.flags || (s.flags & kBlamed)) continue;
        const bool hangs = l.hang_seconds > 0 && age >= l.hang_seconds;
        bool grows = false;
        if (l.grow_bytes && age >= kGrowAfter) {
            if (!have) have = bytes();
            if (!v.measured) { v.bytes = have; v.measured = true; }
            grows = have > v.bytes && have - v.bytes >= l.grow_bytes;
        }
        if (!hangs && !grows) continue;
        s.flags |= kBlamed;
        write_slot(static_cast<int>(i));
        char why[80];
        if (grows) std::snprintf(why, sizeof why, "the process has grown by %llu MB meanwhile", static_cast<unsigned long long>((have - v.bytes) >> 20));
        else std::snprintf(why, sizeof why, "that is taken for a hang");
        NXLOG_W(kTag, "%s pipeline %016llx (%s) has been in the GPU driver for %.0f s, %s: if the game ends in it, the next start builds it %s", s.compute ? "compute" : "graphics",
                static_cast<unsigned long long>(s.id), s.shaders, age, why, strikes_.count(s.id) ? "no more" : "without optimisation");
    }
}

void PipeJournal::watch(const Limits& l) {
    if (watcher_.joinable() || (l.hang_seconds <= 0 && !l.grow_bytes)) return;
    watcher_ = std::thread([this, l] {
        std::unique_lock<std::mutex> lk(mu_);
        while (!watch_cv_.wait_for(lk, std::chrono::milliseconds(300), [this] { return watch_stop_; })) {
            lk.unlock();
            look(now_seconds(), process_bytes, l);
            lk.lock();
        }
    });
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
