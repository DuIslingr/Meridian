// SPDX-License-Identifier: GPL-3.0-or-later
// Host-folder volumes for fsp-srv; see fs_volume.h for the model. The journal idea (committed folder, copy-on-write work folder,
// tombstones, commit decided by one rename) is from smo-recomp runtime/fs/nnfs.c (GPL-3.0); the code is new.
#define _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING
#include "fs_volume.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "nxrt/log.h"
#include "nxrt/write_watch.h"
#include "save_backup.h"

namespace stdfs = std::filesystem;

namespace nxrt::services::fs {

namespace {

std::atomic<int> g_crash_point{0};
std::atomic<std::vector<std::string>*> g_disk_order{nullptr};   // tests: what was written to disk and decided, in order

void note_order(const char* what, const std::string& name) {
    if (std::vector<std::string>* v = g_disk_order.load(std::memory_order_relaxed)) v->push_back(std::string(what) + " " + name);
}

stdfs::path u8(const std::string& s) { return stdfs::u8path(s); }
std::string to_u8(const stdfs::path& p) {
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

std::string rel_of(const std::string& path) { return path.size() > 1 ? path.substr(1) : std::string(); }

std::string parent_of(const std::string& path) {
    const size_t i = path.rfind('/');
    return i == 0 || i == std::string::npos ? std::string("/") : path.substr(0, i);
}

// What the game is told when the host refuses a write: only a full disk has a number of its own.
uint32_t write_failure(DWORD err) {
    return err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL || err == ERROR_DISK_QUOTA_EXCEEDED ? rc::kNotEnoughSpace : rc::kGenericFailure;
}
uint32_t write_failure(const std::error_code& ec) {
    if (ec == std::errc::no_space_on_device) return rc::kNotEnoughSpace;
#ifdef _WIN32
    return ec.category() == std::system_category() ? write_failure(static_cast<DWORD>(ec.value())) : rc::kGenericFailure;
#else
    return ec.value() == EDQUOT ? rc::kNotEnoughSpace : rc::kGenericFailure;
#endif
}

class HostFile;
bool rebind_file(HostFile& f, const stdfs::path& host);

// One changed file of a save, shared by everything that has it open for writing: the parts of it the host could not write (a full disk, a
// file held by another program). A game that does not look at the result of a write commits all the same, and an empty or torn file would
// replace the good one; so commit() asks here first. A later write over the same part, a new size that leaves the part out, or deleting the
// file settles it (Recompia's rule marks the whole volume).
struct SaveFile {
    struct Part {
        uint64_t off, end;
        uint32_t code;
    };
    std::mutex mu;                      // held over a host call and the note of how it went, so the notes come in the order of the calls
    std::vector<Part> parts;
    uint32_t size_failed = 0;           // what the game was told when the size could not be set
    std::vector<HostFile*> writers;

    // The functions below: mu held.
    void failed(uint64_t off, uint64_t end, uint32_t code) { parts.push_back({off, end, code}); }
    void written(uint64_t off, uint64_t end) {
        std::vector<Part> left;
        for (const Part& p : parts) {
            if (p.off < off) left.push_back({p.off, std::min(p.end, off), p.code});
            if (p.end > end) left.push_back({std::max(p.off, end), p.end, p.code});
        }
        parts = std::move(left);
    }
    void resized(uint64_t size) {
        size_failed = 0;
        if (!parts.empty()) written(size, ~0ull);
    }
};

// The changed files of a save by name. A rename takes the file's state along; what is still open of a deleted file keeps a state of its own,
// which no longer counts.
class SaveFiles {
public:
    std::shared_ptr<SaveFile> open(const std::string& path) {
        std::lock_guard<std::mutex> lk(mu_);
        std::erase_if(m_, [](const auto& e) {
            if (e.second.use_count() > 1) return false;
            std::lock_guard<std::mutex> one(e.second->mu);
            return e.second->parts.empty() && !e.second->size_failed;
        });
        std::shared_ptr<SaveFile>& f = m_[path];
        if (!f) f = std::make_shared<SaveFile>();
        return f;
    }
    // The file or folder is gone, or has another name now.
    void moved(const std::string& from, const std::string* to) {
        std::lock_guard<std::mutex> lk(mu_);
        std::map<std::string, std::shared_ptr<SaveFile>> m;
        for (auto& [path, file] : m_) {
            const bool under = path == from || (path.size() > from.size() && path.compare(0, from.size(), from) == 0 && path[from.size()] == '/');
            if (!under) m[path] = std::move(file);
            else if (to) m[*to + path.substr(from.size())] = std::move(file);
        }
        m_ = std::move(m);
    }
    // A commit took them all. A file that is still open for writing has its own state from now on: what fails there is not in the next commit.
    void committed() {
        std::lock_guard<std::mutex> lk(mu_);
        m_.clear();
    }
    // The first file with a part missing: its name and what to tell the game. 0: none.
    uint32_t first(std::string* path) {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& [name, file] : m_) {
            std::lock_guard<std::mutex> one(file->mu);
            const uint32_t code = file->size_failed ? file->size_failed : file->parts.empty() ? 0 : file->parts.front().code;
            if (code) return *path = name, code;
        }
        return 0;
    }
    // The files are copied elsewhere (by `copy`): what has them open for writing goes on there, and nothing is written in between.
    template <class Copy, class Host>
    void go_on_in(Copy copy, Host host) {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<std::unique_lock<std::mutex>> held;
        for (auto& e : m_) held.emplace_back(e.second->mu);
        copy();
        for (auto& [name, file] : m_)
            for (HostFile* f : file->writers)
                if (!rebind_file(*f, host(name))) NXLOG_W("fs", "%s: what is still written to the open file will not be saved", name.c_str());
    }

private:
    std::mutex mu_;
    std::map<std::string, std::shared_ptr<SaveFile>> m_;
};

// The open files of a save. The console refuses a commit while one is open for writing, and the game's own SDK normally sees to that before
// it asks. Nothing is refused here: a save that was good would be lost if a title does it all the same. The log says it.
class OpenFiles {
public:
    // The save was unmounted, and its work folder is deleted: a file of it that stays open is written to nowhere.
    void unmounted() { gone_.store(true); }
    void written(const std::string& path) {
        if (gone_.load(std::memory_order_relaxed)) note("%s is written after its save was unmounted: %s%s", path, "lost", "");
    }
    void opened(const std::string& path, bool write) {
        std::lock_guard<std::mutex> lk(mu_);
        Count& c = m_[path];
        if (write ? c.readers + c.writers > 0 : c.writers > 0)
            note("%s is opened for %s while it is open for %s: what one writes the other may not see", path, write ? "writing" : "reading",
                 c.writers ? "writing" : "reading");
        (write ? c.writers : c.readers)++;
    }
    void closed(const std::string& path, bool write) {
        std::lock_guard<std::mutex> lk(mu_);
        const auto it = m_.find(path);
        if (it == m_.end()) return;
        (write ? it->second.writers : it->second.readers)--;
        if (!it->second.writers && !it->second.readers) m_.erase(it);
    }
    void committing() {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& [path, c] : m_)
            if (c.writers) note("commit while %s is open for %s: what is written to it from now on goes into the committed save%s", path, "writing", "");
    }

private:
    struct Count {
        int readers = 0, writers = 0;
    };
    static void note(const char* fmt, const std::string& path, const char* a, const char* b) {
        static std::atomic<int> told{0};
        if (told.fetch_add(1, std::memory_order_relaxed) < 20) NXLOG_W("fs", fmt, path.c_str(), a, b);
    }
    std::mutex mu_;
    std::map<std::string, Count> m_;
    std::atomic<bool> gone_{false};
};

// Positioned I/O on a Win32 handle (several threads may call it at once).
class HostFile final : public VFile {
public:
    // `save`: the changed file of a journalled volume this writes to, else null. `open`: where its being open is noted; null: nowhere.
    HostFile(HANDLE h, uint32_t mode, std::shared_ptr<SaveFile> save, std::shared_ptr<OpenFiles> open, std::string path)
        : h_(h), mode_(mode), save_(std::move(save)), open_(std::move(open)), path_(std::move(path)) {
        if (open_) open_->opened(path_, writes());
        if (const auto lk = hold(); save_) save_->writers.push_back(this);
    }
    ~HostFile() override {
        if (const auto lk = hold(); save_) std::erase(save_->writers, this);
        if (open_) open_->closed(path_, writes());
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
    }
    uint32_t read(int64_t offset, void* dst, uint64_t size, uint64_t* got) override {
        *got = 0;
        if (offset < 0) return rc::kOutOfRange;
        if (!size) return 0;                       // nothing asked for: fine whatever the mode, as on the console (write() too)
        if (!(mode_ & kModeRead)) return rc::kReadNotPermitted;
        uint8_t* d = static_cast<uint8_t*>(dst);
        const mem::ww::OsWriteScope ws(d, size);   // ReadFile fails on a page the write tracker made read-only
        const auto lk = hold();
        while (size) {
            const DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(size, 0x40000000));
            OVERLAPPED ov{};
            ov.Offset = static_cast<DWORD>(static_cast<uint64_t>(offset) & 0xFFFFFFFFu);
            ov.OffsetHigh = static_cast<DWORD>(static_cast<uint64_t>(offset) >> 32);
            DWORD n = 0;
            if (!ReadFile(h_, d, chunk, &n, &ov)) {
                if (GetLastError() == ERROR_HANDLE_EOF) break;
                return rc::kGenericFailure;
            }
            if (n == 0) break;
            *got += n;
            d += n;
            offset += n;
            size -= n;
            if (n < chunk) break;
        }
        return 0;
    }
    uint32_t write(int64_t offset, const void* src, uint64_t size) override {
        if (offset < 0) return rc::kOutOfRange;
        if (!size) return 0;
        if (!(mode_ & kModeWrite)) return rc::kWriteNotPermitted;
        const uint8_t* s = static_cast<const uint8_t*>(src);
        const uint64_t start = static_cast<uint64_t>(offset);
        const mem::ww::OsReadScope rs(s, size);   // WriteFile fails on a page the write tracker guarded (a deferred GPU result)
        const auto lk = hold();
        int64_t cur = 0;
        size_now(&cur);
        if (static_cast<uint64_t>(offset) + size > static_cast<uint64_t>(cur) && !(mode_ & kModeAppend)) return rc::kNoAppend;
        if (open_) open_->written(path_);
        while (size) {
            const DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(size, 0x40000000));
            OVERLAPPED ov{};
            ov.Offset = static_cast<DWORD>(static_cast<uint64_t>(offset) & 0xFFFFFFFFu);
            ov.OffsetHigh = static_cast<DWORD>(static_cast<uint64_t>(offset) >> 32);
            DWORD n = 0;
            if (!WriteFile(h_, s, chunk, &n, &ov) || n == 0) {
                const uint32_t code = write_failure(GetLastError());
                const uint64_t from = static_cast<uint64_t>(offset) + n, end = static_cast<uint64_t>(offset) + size;    // n: what went in before it failed
                NXLOG_E("fs", "writing %s at %llu failed (error %lu)", path_.c_str(), static_cast<unsigned long long>(from),
                        static_cast<unsigned long>(GetLastError()));
                if (save_) {
                    save_->written(start, end);
                    save_->failed(from, end, code);
                }
                return code;
            }
            s += n;
            offset += n;
            size -= n;
        }
        if (save_) save_->written(start, static_cast<uint64_t>(offset));
        return 0;
    }
    uint32_t flush() override {
        if (!(mode_ & kModeWrite)) return 0;
        const auto lk = hold();
        if (FlushFileBuffers(h_)) return 0;
        const DWORD err = GetLastError();
        if (err == ERROR_INVALID_FUNCTION) return 0;       // a file system without this call: see flush_file
        const uint32_t code = write_failure(err);
        // What the disk did not take is gone from the cache, and a second flush would say yes: the whole file has to be written again.
        int64_t size = 0;
        if (save_ && !size_now(&size) && size) save_->failed(0, static_cast<uint64_t>(size), code);
        return code;
    }
    uint32_t set_size(int64_t size) override {
        if (!(mode_ & kModeWrite)) return rc::kWriteNotPermitted;
        if (size < 0) return rc::kOutOfRange;
        const auto lk = hold();
        std::lock_guard<std::mutex> one(size_mu_);
        LARGE_INTEGER li;
        li.QuadPart = size;
        if (!SetFilePointerEx(h_, li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_)) {
            const uint32_t code = write_failure(GetLastError());
            if (save_) save_->size_failed = code;
            return code;
        }
        if (save_) save_->resized(static_cast<uint64_t>(size));
        return 0;
    }
    uint32_t get_size(int64_t* size) override {
        const auto lk = hold();
        return size_now(size);
    }
    // The file is copied to `host`: writes there from now on (save_->mu held).
    bool rebind(const stdfs::path& host);

private:
    std::unique_lock<std::mutex> hold() const { return save_ ? std::unique_lock<std::mutex>(save_->mu) : std::unique_lock<std::mutex>(); }
    uint32_t size_now(int64_t* size) const {
        LARGE_INTEGER li;
        if (!GetFileSizeEx(h_, &li)) return rc::kGenericFailure;
        *size = li.QuadPart;
        return 0;
    }
    bool writes() const { return (mode_ & (kModeWrite | kModeAppend)) != 0; }
    HANDLE h_;
    uint32_t mode_;
    std::shared_ptr<SaveFile> save_;
    std::shared_ptr<OpenFiles> open_;
    std::string path_;
    std::mutex size_mu_;
};

HANDLE open_host(const stdfs::path& p, bool write, DWORD disposition) {
    return CreateFileW(p.wstring().c_str(), write ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool HostFile::rebind(const stdfs::path& host) {
    const HANDLE h = open_host(host, true, OPEN_EXISTING);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h_);
    h_ = h;
    return true;
}
bool rebind_file(HostFile& f, const stdfs::path& host) { return f.rebind(host); }

// Writes a file's data out of the OS cache (before a commit is decided). True when it is on disk, or when the file system has no such
// call (ERROR_INVALID_FUNCTION: some network and virtual drives); false with GetLastError() when the file can't be opened or flushed.
bool flush_file(const stdfs::path& p) {
    note_order("file", to_u8(p.filename()));
    HANDLE h = CreateFileW(p.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
#ifndef _WIN32
    // a save copied from a read-only place keeps its permissions; a read handle is enough to flush here
    if (h == INVALID_HANDLE_VALUE) h = CreateFileW(p.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
#endif
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = FlushFileBuffers(h) || GetLastError() == ERROR_INVALID_FUNCTION;
    const DWORD err = GetLastError();
    CloseHandle(h);
    SetLastError(ok ? 0 : err);
    return ok;
}

#ifdef _WIN32
// Moves a file over one that is open, which the plain call refuses: the game may be reading the save it commits a new version of, and on the
// console that is fine. The old file gets another name first (allowed, as every handle here has FILE_SHARE_DELETE) and is deleted under it;
// who has it open keeps reading it. Stopped between the two steps, the commit is still decided and the next start moves the file in.
bool move_over_open(const stdfs::path& from, const stdfs::path& to, const stdfs::path& aside) {
    if (!MoveFileExW(to.wstring().c_str(), aside.wstring().c_str(), MOVEFILE_WRITE_THROUGH)) return false;
    const bool ok = MoveFileExW(from.wstring().c_str(), to.wstring().c_str(), MOVEFILE_WRITE_THROUGH);
    if (ok) DeleteFileW(aside.wstring().c_str());
    else MoveFileExW(aside.wstring().c_str(), to.wstring().c_str(), 0);
    return ok;
}
#endif

// Moves a staged file over the committed one. On Windows a virus scanner or a cloud client may hold either for a moment.
// `root`: the committed folder; beside it is room for the old file (recover() clears away what a stopped process left there).
void move_over(const stdfs::path& from, const stdfs::path& to, [[maybe_unused]] const stdfs::path& root, std::error_code& ec) {
    ec.clear();
    stdfs::rename(from, to, ec);
#ifdef _WIN32
    for (int tries = 0; ec && tries < 40; ++tries) {        // 2 seconds
        const int e = ec.value();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION && e != ERROR_USER_MAPPED_FILE) return;
        static std::atomic<uint32_t> n{0};
        const stdfs::path aside(root.wstring() + L".journal." + std::to_wstring(GetCurrentProcessId()) + L".old" + std::to_wstring(n++));
        if (e == ERROR_ACCESS_DENIED && move_over_open(from, to, aside)) {
            ec.clear();
            return;
        }
        Sleep(50);
        ec.clear();
        stdfs::rename(from, to, ec);
    }
#endif
}

// Deletes a file or a folder of the work layer. Not being there is no error. The same wait as in move_over: another program may hold it.
void remove_staged(const stdfs::path& p, bool tree, std::error_code& ec) {
    const auto once = [&] {
        ec.clear();
        if (tree) stdfs::remove_all(p, ec);
        else stdfs::remove(p, ec);
    };
    once();
#ifdef _WIN32
    for (int tries = 0; ec && tries < 40; ++tries) {        // 2 seconds
        const int e = ec.value();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION && e != ERROR_USER_MAPPED_FILE) break;
        Sleep(50);
        once();
    }
#endif
    if (ec) NXLOG_E("fs", "deleting %s failed: %s", to_u8(p).c_str(), ec.message().c_str());
}

// Names (new files, renames, deletions) are on disk once their folder is (Linux; NTFS keeps its own order). False only when the disk could
// not take it: some network and virtual drives have no such call for a folder.
bool sync_folder(const stdfs::path& dir) {
    note_order("folder", to_u8(dir.filename()));
#ifndef _WIN32
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return true;
    const bool ok = ::fsync(fd) == 0 || (errno != EIO && errno != ENOSPC && errno != EDQUOT);
    ::close(fd);
    return ok;
#else
    return true;
#endif
}

bool pid_alive(DWORD pid) {
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!p) return GetLastError() == ERROR_ACCESS_DENIED;
    const bool alive = WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    CloseHandle(p);
    return alive;
}

// The work folders of this process's mounts. One with this process's number that is not here was left by a process before it (a container
// gives the same numbers again) or belongs to a commit that failed.
struct WorkFolders {
    std::mutex mu;
    std::set<stdfs::path> in_use;
};
WorkFolders& work_folders() {
    static WorkFolders& w = *new WorkFolders;      // never destroyed: saves that are still open at the exit give theirs back later
    return w;
}
stdfs::path folder_key(const stdfs::path& p) {
    std::error_code ec;
    const stdfs::path real = stdfs::weakly_canonical(p, ec);
    return ec ? p : real;
}
bool work_folder_in_use(const stdfs::path& p) {
    WorkFolders& w = work_folders();
    std::lock_guard<std::mutex> lk(w.mu);
    return w.in_use.count(folder_key(p)) != 0;
}
void release_work_folder(const stdfs::path& p) {
    WorkFolders& w = work_folders();
    std::lock_guard<std::mutex> lk(w.mu);
    w.in_use.erase(folder_key(p));
}
// Makes a work folder no other mount and no decided commit has. Empty when it cannot be made.
stdfs::path claim_work_folder(const stdfs::path& root) {
    WorkFolders& w = work_folders();
    const std::string base = root.string() + ".work." + std::to_string(GetCurrentProcessId());
    std::lock_guard<std::mutex> lk(w.mu);
    for (int n = 0; n < 10000; n++) {
        const stdfs::path p(n ? base + "." + std::to_string(n) : base);
        std::error_code ec;
        if (w.in_use.count(folder_key(p)) || stdfs::exists(p, ec) || ec) continue;
        if (!stdfs::create_directory(p, ec)) return {};
        w.in_use.insert(folder_key(p));
        return p;
    }
    return {};
}

// A mutex shared by every process that opens the same save folder: commit and recovery do not interleave.
class RootLock {
public:
    explicit RootLock(const std::string& root) {
        std::error_code ec;     // two ways to write one folder are one lock
        const stdfs::path real = stdfs::weakly_canonical(u8(root), ec);
        size_t h = std::hash<std::string>{}(ec ? root : to_u8(real));
        wchar_t name[64];
        std::swprintf(name, 64, L"nxrt_save_%016llx", static_cast<unsigned long long>(h));
        m_ = CreateMutexW(nullptr, FALSE, name);
        if (m_) WaitForSingleObject(m_, INFINITE);
        else NXLOG_W("fs", "no lock for the save folder (error %lu): another program that opens it could interfere", static_cast<unsigned long>(GetLastError()));
    }
    ~RootLock() {
        if (m_) {
            ReleaseMutex(m_);
            CloseHandle(m_);
        }
    }

private:
    HANDLE m_ = nullptr;
};

// Applies a decided commit. Marker lines: "W <work folder>", "R <committed folder>", then "D rel" (delete), "M rel" (make folder),
// "F rel" (move file work -> committed). Every step can be repeated, so a commit interrupted here is finished by running it again.
// Returns the number of steps, -1 when the marker cannot be read or a step fails: a delete or a folder that fails, a move that fails, or
// an F whose file is neither in the work folder nor already in the committed one (the marker then stays, to be run again; outside
// review, Dec 2026: these were counted as done and the marker removed). `stop_after` (> 0) stops after that many steps (crash simulation).
//
// The W and R paths are the ones the commit was decided with. The save folder may have moved since, with its marker and work folder in
// it (the per-update layout change renames save to save-131072, launcher and game: in ObeliskChamber, the port this is from), so a marker
// is run where it is now: R is the marker's own path without ".commit", W the folder of W's name beside it (marker_paths).
//
// A run again must not undo what the first run did. The D lines come first, and a path deleted and then written again before the commit
// (delete X, write X; or a folder deleted and made again with new files) has both a D and an F line: a second run would delete the X the
// first run moved in, and its F would find no work file left to move, so X was lost. So an F whose work file is gone and whose committed
// file is there was already moved, and a D keeps it (and the folders on its way), deleting everything else under the D's path.

// The committed folder and work folder a marker stands for where the marker is now (see apply_marker): `root` is the marker's path without
// ".commit", `work` the folder named by its W line, taken beside `root`. `named_root` is the R line as written. Paths stay empty when
// the marker has no such line.
struct MarkerPaths {
    stdfs::path work, root, named_root;
};
MarkerPaths marker_paths(const stdfs::path& marker, const std::vector<std::string>& lines) {
    MarkerPaths m;
    stdfs::path named_work;
    for (const std::string& line : lines) {
        if (line.size() <= 2) continue;
        if (line[0] == 'W') named_work = u8(line.substr(2));
        else if (line[0] == 'R') m.named_root = u8(line.substr(2));
    }
    const std::string name = to_u8(marker.filename());
    static constexpr char kSuffix[] = ".commit";
    const size_t n = sizeof kSuffix - 1;
    if (!m.named_root.empty() && name.size() > n && name.compare(name.size() - n, n, kSuffix) == 0)
        m.root = marker.parent_path() / u8(name.substr(0, name.size() - n));
    else
        m.root = m.named_root;   // not named <root>.commit (never written so): as written
    if (!named_work.empty() && !named_work.filename().empty()) m.work = m.root.parent_path() / named_work.filename();
    return m;
}
std::vector<std::string> marker_lines(const stdfs::path& marker, bool* ok = nullptr) {
    std::vector<std::string> lines;
    std::ifstream in(marker, std::ios::binary);
    if (ok) *ok = static_cast<bool>(in);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.size() >= 3) lines.push_back(line);
    }
    return lines;
}
// The work folder a marker names (its W line, beside the marker); empty when it can't be read.
stdfs::path marker_work(const stdfs::path& marker) { return marker_paths(marker, marker_lines(marker)).work; }
// There may be a decided commit, and `work` may hold its files: also when the marker can't be looked at or read just now.
bool marker_may_need(const stdfs::path& marker, const stdfs::path& work) {
    std::error_code ec;
    if (!stdfs::exists(marker, ec) && !ec) return false;
    bool readable = false;
    const std::vector<std::string> lines = marker_lines(marker, &readable);
    return !readable || marker_paths(marker, lines).work == work;
}
// Deletes `at` (the committed copy of `rel`) except the kept paths at or below it. False, with `err`, when something that had to go
// could not be deleted (or its folder listed).
bool remove_all_but(const stdfs::path& at, const std::string& rel, const std::set<std::string>& kept, std::error_code& err) {
    bool inside = false;
    for (const std::string& k : kept)
        if (k == rel || (k.size() > rel.size() && k.compare(0, rel.size(), rel) == 0 && k[rel.size()] == '/')) {
            if (k == rel) return true;
            inside = true;
        }
    std::error_code ec;
    if (!inside) {
        stdfs::remove_all(at, ec);
        if (ec) err = ec;
        return !ec;
    }
    if (!stdfs::is_directory(at, ec)) return true;
    std::vector<std::pair<stdfs::path, std::string>> children;
    for (stdfs::directory_iterator it(at, ec), end; !ec && it != end; it.increment(ec))
        children.emplace_back(it->path(), rel + "/" + to_u8(it->path().filename()));
    if (ec) {
        err = ec;
        return false;
    }
    bool all = true;
    for (const auto& [p, r] : children) all = remove_all_but(p, r, kept, err) && all;
    return all;
}

int apply_marker(const stdfs::path& marker, int stop_after = 0) {
    bool readable = false;
    const std::vector<std::string> lines = marker_lines(marker, &readable);
    if (!readable) return -1;
    const MarkerPaths mp = marker_paths(marker, lines);
    const stdfs::path work = mp.work, root = mp.root;
    std::error_code ec;
    if (!root.empty() && root != mp.named_root)
        NXLOG_W("fs", "commit: the save folder moved after this commit was decided (%s): it is finished in %s", to_u8(mp.named_root).c_str(),
                to_u8(root).c_str());
    std::set<std::string> moved;   // F lines a run before this one already applied
    if (!work.empty() && !root.empty())
        for (const std::string& line : lines)
            if (line[0] == 'F') {
                const std::string arg = line.substr(2);
                const bool staged = stdfs::exists(work / u8(arg), ec);
                if (!ec && !staged && stdfs::exists(root / u8(arg), ec)) moved.insert(arg);
                if (ec) {             // not known: a deletion below could take what an earlier run moved in
                    NXLOG_E("fs", "commit: checking %s failed: %s", arg.c_str(), ec.message().c_str());
                    return -1;
                }
            }
    std::set<stdfs::path> touched;
    // The folders whose names a step may change: those on the way to `rel`, which may be new themselves.
    const auto touch = [&](const std::string& rel) {
        touched.insert(root);
        for (size_t i = rel.find('/'); i != std::string::npos; i = rel.find('/', i + 1)) touched.insert(root / u8(rel.substr(0, i)));
    };
    int n = 0;
    for (const std::string& line : lines) {
        const std::string arg = line.substr(2);
        if (line[0] == 'W' || line[0] == 'R' || work.empty() || root.empty()) continue;
        if (line[0] == 'D' || line[0] == 'M' || line[0] == 'F') touch(arg);
        if (line[0] == 'D') {
            ec.clear();
            if (moved.empty()) stdfs::remove_all(root / u8(arg), ec);
            else remove_all_but(root / u8(arg), arg, moved, ec);
            if (ec) {
                NXLOG_E("fs", "commit: deleting %s failed: %s", arg.c_str(), ec.message().c_str());
                return -1;
            }
            n++;
        } else if (line[0] == 'M') {
            ec.clear();
            stdfs::create_directories(root / u8(arg), ec);
            if (ec || !stdfs::is_directory(root / u8(arg), ec)) {
                NXLOG_E("fs", "commit: making the folder %s failed: %s", arg.c_str(), ec ? ec.message().c_str() : "a file is in its place");
                return -1;
            }
            n++;
        } else if (line[0] == 'F') {
            const stdfs::path a = work / u8(arg), b = root / u8(arg);
            ec.clear();
            const bool staged = stdfs::exists(a, ec);
            if (ec) {
                NXLOG_E("fs", "commit: checking %s failed: %s", arg.c_str(), ec.message().c_str());
                return -1;
            }
            if (staged) {
                stdfs::create_directories(b.parent_path(), ec);
                ec.clear();
                move_over(a, b, root, ec);
                if (ec) {
                    NXLOG_E("fs", "commit: moving %s failed: %s", arg.c_str(), ec.message().c_str());
                    return -1;
                }
            } else if (!stdfs::is_regular_file(b, ec)) {   // moved by a run before this one, or lost
                NXLOG_E("fs", "commit: %s is neither in %s nor in %s%s%s", arg.c_str(), to_u8(work).c_str(), to_u8(root).c_str(),
                        ec ? ": " : "", ec ? ec.message().c_str() : "");
                return -1;
            }
            n++;
        } else {
            continue;
        }
        if (stop_after > 0 && n >= stop_after) return n;
    }
    // Before the marker goes: it is what finishes an interrupted commit.
    bool synced = true;
    for (const stdfs::path& d : touched) synced = sync_folder(d) && synced;
    if (!synced) {
        NXLOG_E("fs", "commit: the folders of %s could not be written to disk: the commit is run again later", to_u8(root).c_str());
        return -1;
    }
    note_order("finished", to_u8(marker.filename()));
    ec.clear();
    stdfs::remove(marker, ec);
    if (ec) NXLOG_W("fs", "commit: %s could not be removed (%s): it is run again at the next start", to_u8(marker).c_str(), ec.message().c_str());
    return n;
}

}  // namespace

bool flush_to_disk(const stdfs::path& p) { return flush_file(p); }

// ---- path hygiene ----------------------------------------------------------------------------------------------------------------

// Names Windows gives to devices or silently changes: "CON", "nul.txt", "COM1", "save.", "save ". A file of that name is not the file asked for.
bool windows_refuses_name(const std::string& name) {
    if (name.empty()) return false;
    if (name.back() == '.' || name.back() == ' ') return true;
    std::string stem = name.substr(0, name.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (char& c : stem) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return true;
    return stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) && stem[3] >= '1' && stem[3] <= '9';
}

bool normalize_path(const char* raw, size_t max_len, std::string* out, uint32_t* err) {
    out->clear();
    if (!raw) {
        *err = rc::kInvalidArgument;
        return false;
    }
    size_t n = 0;
    while (n < max_len && raw[n]) n++;
    if (n == max_len) {   // no terminator inside the buffer
        *err = rc::kTooLongPath;
        return false;
    }
    if (n > 0x300) {
        *err = rc::kTooLongPath;
        return false;
    }
    if (n == 0 || raw[0] != '/') {
        *err = rc::kInvalidArgument;
        return false;
    }
    std::string cur;
    std::vector<std::string> parts;
    for (size_t i = 0; i <= n; ++i) {
        const char c = i < n ? raw[i] : '/';
        if (c == '/') {
            // The console's server tidies a path: "." goes, ".." takes the part before it away, never past the root.
            if (cur == "..") {
                if (parts.empty()) {
                    *err = rc::kAboveRoot;
                    return false;
                }
                parts.pop_back();
            } else if (!cur.empty() && cur != ".") {
                parts.push_back(cur);
            }
            cur.clear();
        } else if (c == '\\' || static_cast<unsigned char>(c) < 0x20 || c == '"' || c == ':' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|') {
            // '"' and control characters are names on the console; Windows has no such files, and a save has to fit both
            *err = rc::kInvalidCharacter;
            return false;
        } else {
            cur += c;
        }
    }
    for (const std::string& p : parts) {
#ifdef _WIN32
        if (windows_refuses_name(p)) {
            NXLOG_W("fs", "the game asks for a file called \"%s\", which Windows does not allow", p.c_str());
            out->clear();
            *err = rc::kInvalidArgument;
            return false;
        }
#endif
        *out += "/";
        *out += p;
    }
    if (out->empty()) *out = "/";
    return true;
}

// ---- Volume ----------------------------------------------------------------------------------------------------------------------

struct Volume::Impl {
    stdfs::path root, work, marker, journal_file, save_root;
    std::mutex mu;
    std::set<std::string> tomb;   // committed paths deleted since the last commit (journalled volumes)
    stdfs::path pending;          // the folder of a decided commit that is not finished, all of which `work` and `tomb` have as well
    SaveFiles files;
    std::shared_ptr<OpenFiles> open = std::make_shared<OpenFiles>();     // open files keep it past the volume
    std::string replaced;         // the marker decide() took the place of
    int changes = 0;              // of the commit prepare() wrote down
    bool journal = false, ro = false, ok = false;

    bool direct() const { return !journal; }

    // The steps of a commit, each with mu and the RootLock held: write everything out with the list of changes (*any: there are some), make
    // that list the marker, carry it out. After the second one the commit happens, now or at the next start.
    uint32_t prepare(bool* any);
    uint32_t decide();
    bool undecide();              // back to before decide(): the changes stay for the next commit
    void settle();                // no way back: what the commit replaced goes
    uint32_t apply();
    void take_over();
    stdfs::path cpath(const std::string& path) const { return root / u8(rel_of(path)); }
    stdfs::path wpath(const std::string& path) const { return (journal ? work : root) / u8(rel_of(path)); }

    // The committed layer shows `path` unless it or one of its parents was deleted since the last commit.
    bool committed_visible(const std::string& path) const {
        if (!journal) return false;   // direct volumes have one layer (wpath == cpath)
        for (size_t i = 1; i <= path.size(); ++i)
            if (i == path.size() || path[i] == '/')
                if (tomb.count(path.substr(0, i))) return false;
        std::error_code ec;
        return stdfs::exists(cpath(path), ec);
    }

    struct Found {
        bool exists = false, is_dir = false, in_work = false;
        stdfs::path host;
    };
    Found lookup(const std::string& path) const {
        Found f;
        std::error_code ec;
        if (path == "/") {
            f.exists = f.is_dir = f.in_work = true;
            f.host = wpath(path);
            return f;
        }
        const stdfs::path w = wpath(path);
        if (stdfs::exists(w, ec)) {
            f.exists = f.in_work = true;
            f.is_dir = stdfs::is_directory(w, ec);
            f.host = w;
            return f;
        }
        if (committed_visible(path)) {
            const stdfs::path c = cpath(path);
            f.exists = true;
            f.is_dir = stdfs::is_directory(c, ec);
            f.host = c;
        }
        return f;
    }

    // The parents of `path` exist as directories (in some layer); creates them in the work layer.
    uint32_t ensure_parents(const std::string& path) {
        const std::string par = parent_of(path);
        const Found f = lookup(par);
        if (!f.exists || !f.is_dir) return rc::kPathNotFound;
        std::error_code ec;
        stdfs::create_directories(wpath(par), ec);
        return ec ? write_failure(ec) : 0;
    }

    // Makes sure a committed file also exists in the work layer (copy on write).
    uint32_t materialize_file(const std::string& path) {
        std::error_code ec;
        if (!journal || stdfs::exists(wpath(path), ec)) return 0;
        if (!committed_visible(path)) return rc::kPathNotFound;
        if (const uint32_t r = ensure_parents(path)) return r;
        stdfs::copy_file(cpath(path), wpath(path), stdfs::copy_options::overwrite_existing, ec);
        if (!ec) return 0;
        // A copy that stopped half way (a full disk) must not stay: it would hide the committed file, and the next commit would put it
        // over that file.
        NXLOG_E("fs", "copying %s to change it failed: %s", path.c_str(), ec.message().c_str());
        std::error_code rm;
        stdfs::remove(wpath(path), rm);
        return write_failure(ec);
    }

    // Copies the visible committed subtree under `path` into the work layer (before a directory rename).
    uint32_t materialize_tree(const std::string& path) {
        std::vector<DirItem> items;
        if (const uint32_t r = list_all(path, &items)) return r;
        std::error_code ec;
        stdfs::create_directories(wpath(path), ec);
        for (const DirItem& it : items) {
            const std::string child = (path == "/" ? "" : path) + "/" + it.name;
            if (it.is_dir) {
                if (const uint32_t r = materialize_tree(child)) return r;
            } else if (const uint32_t r = materialize_file(child)) {
                return r;
            }
        }
        return 0;
    }

    // `partial`: set when a folder could not be read to its end, so `out` may lack entries.
    uint32_t list(const std::string& path, std::vector<DirItem>* out, bool* partial = nullptr) {
        const Found f = lookup(path);
        if (!f.exists || !f.is_dir) return rc::kPathNotFound;
        std::map<std::string, DirItem> m;
        std::error_code ec;
        auto scan = [&](const stdfs::path& dir, bool committed) {
            for (stdfs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                DirItem d;
                d.name = to_u8(it->path().filename());
                const std::string child = (path == "/" ? "" : path) + "/" + d.name;
                if (committed && tomb.count(child)) continue;
                std::error_code e2;
                d.is_dir = it->is_directory(e2);
                d.size = d.is_dir ? 0 : static_cast<int64_t>(it->file_size(e2));
                if (committed && m.count(d.name)) continue;
                m[d.name] = d;
            }
            if (ec) {
                NXLOG_E("fs", "reading the folder %s failed: %s", to_u8(dir).c_str(), ec.message().c_str());
                if (partial) *partial = true;
                ec.clear();
            }
        };
        if (stdfs::exists(wpath(path), ec)) scan(wpath(path), false);
        if (journal && committed_visible(path)) scan(cpath(path), true);
        out->clear();
        for (auto& kv : m) out->push_back(kv.second);
        std::sort(out->begin(), out->end(), [](const DirItem& a, const DirItem& b) { return a.name < b.name; });
        return 0;
    }

    // The list for a step that deletes or moves what it names: a folder that can't be read to its end is a failure there, since the
    // entries it did not show would be lost.
    uint32_t list_all(const std::string& path, std::vector<DirItem>* out) {
        bool partial = false;
        if (const uint32_t r = list(path, out, &partial)) return r;
        return partial ? rc::kGenericFailure : 0;
    }

    uint64_t used(const std::string& path) {
        std::vector<DirItem> items;
        if (list(path, &items)) return 0;
        uint64_t total = 0;
        for (const DirItem& it : items) {
            const std::string child = (path == "/" ? "" : path) + "/" + it.name;
            total += it.is_dir ? used(child) : static_cast<uint64_t>(it.size);
        }
        return total;
    }
};

Volume::Volume(const std::string& root, bool journal, bool read_only, uint64_t capacity)
    : p_(std::make_unique<Impl>()), capacity_(capacity), journal_(journal), read_only_(read_only) {
    Impl& s = *p_;
    s.root = u8(root);
    s.journal = journal;
    s.ro = read_only;
    std::error_code ec;
    if (journal && read_only) {
        // A read-only mount sees the committed save only. It shares this process's work folder name with a writable mount of the
        // same save, so it must not touch that folder (it removed the writable mount's uncommitted writes): it reads the committed
        // folder as a direct volume, after finishing a decided commit like any mount.
        s.journal = false;
        stdfs::create_directories(s.root, ec);      // as a writable mount would (an empty save reads as empty)
        recover(root);
        s.ok = stdfs::is_directory(s.root, ec);
    } else if (journal) {
        stdfs::create_directories(s.root, ec);
        recover(root);
        s.marker = stdfs::path(s.root.string() + ".commit");
        s.journal_file = stdfs::path(s.root.string() + ".journal." + std::to_string(GetCurrentProcessId()));
        // Every mount starts from the committed state in a folder of its own, and from what a decided commit that could not be finished
        // brings.
        s.work = claim_work_folder(s.root);
        s.ok = stdfs::is_directory(s.root, ec) && !s.work.empty();
        if (s.ok && stdfs::exists(s.marker, ec)) {
            RootLock lock(root);
            if (stdfs::exists(s.marker, ec)) s.take_over();
        }
    } else {
        s.ok = stdfs::is_directory(s.root, ec);
        if (!s.ok && !read_only) {
            stdfs::create_directories(s.root, ec);
            s.ok = stdfs::is_directory(s.root, ec);
        }
    }
}

Volume::~Volume() {
    if (!p_ || !p_->journal || p_->work.empty()) return;
    p_->open->unmounted();
    std::error_code ec;
    // A decided commit that was not finished keeps its work folder: the next open rolls it forward. Otherwise the uncommitted
    // changes are dropped, as they are when a save is unmounted on the console without Commit.
    if (!marker_may_need(p_->marker, p_->work)) stdfs::remove_all(p_->work, ec);
    release_work_folder(p_->work);
}

bool Volume::ok() const { return p_->ok; }

void Volume::set_backup(const std::string& save_root) {
    std::lock_guard<std::mutex> lk(p_->mu);
    p_->save_root = save_root.empty() ? stdfs::path() : u8(save_root);
}

void Volume::set_crash_point_for_tests(int point) { g_crash_point = point; }
void Volume::record_disk_order_for_tests(std::vector<std::string>* out) { g_disk_order = out; }

void Volume::recover(const std::string& root_s) {
    const stdfs::path root = u8(root_s);
    RootLock lock(root_s);
    std::error_code ec;
    const stdfs::path marker(root.string() + ".commit");
    if (stdfs::exists(marker, ec)) {
        sync_folder(marker.parent_path());        // its name has to stay until every step is done
        const int n = apply_marker(marker);
        if (n < 0) {
            // The rest of the decided commit is in the work folder its marker names: that folder is kept (the leftovers of other
            // processes are still cleaned below), and the next start runs the marker again.
            NXLOG_E("fs", "a commit of %s was interrupted after it was decided and could not be finished now: it is kept for the next start",
                    root_s.c_str());
        } else {
            NXLOG_W("fs", "a commit of %s was interrupted after it was decided: finished now (%d changes)", root_s.c_str(), n);
        }
    }
    // Work folders and journals of processes that no longer run.
    const stdfs::path dir = root.parent_path();
    const std::string stem = root.filename().string();
    for (stdfs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.compare(0, stem.size(), stem) != 0) continue;
        const std::string tail = name.substr(stem.size());
        if (tail.rfind(kDeletedTail, 0) == 0) {
            std::error_code e2;
            stdfs::remove_all(it->path(), e2);
            continue;
        }
        const bool is_work = tail.rfind(".work.", 0) == 0, is_journal = tail.rfind(".journal.", 0) == 0;
        if (!is_work && !is_journal) continue;
        const DWORD pid = static_cast<DWORD>(std::strtoul(tail.c_str() + (is_work ? 6 : 9), nullptr, 10));
        if (!pid || (pid == GetCurrentProcessId() ? is_journal || work_folder_in_use(it->path()) : pid_alive(pid))) continue;
        if (is_work && marker_may_need(marker, it->path())) continue;   // a kept commit's files
        std::error_code e2;
        stdfs::remove_all(it->path(), e2);
        NXLOG_I("fs", "uncommitted %s of process %lu discarded (%s)", is_work ? "work folder" : "journal", static_cast<unsigned long>(pid), name.c_str());
    }
}

uint32_t Volume::create_file(const std::string& path, int64_t size) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    if (size < 0) return rc::kOutOfRange;
    std::lock_guard<std::mutex> lk(p_->mu);
    if (path == "/") return rc::kPathAlreadyExists;
    if (p_->lookup(path).exists) return rc::kPathAlreadyExists;
    if (const uint32_t r = p_->ensure_parents(path)) return r;
    HANDLE h = open_host(p_->wpath(path), true, CREATE_NEW);
    if (h == INVALID_HANDLE_VALUE) return write_failure(GetLastError());
    uint32_t r = 0;
    if (size) {
        LARGE_INTEGER li;
        li.QuadPart = size;
        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN) || !SetEndOfFile(h)) r = write_failure(GetLastError());
    }
    CloseHandle(h);
    if (r) {                                       // not made: no empty file stays that the next commit would take for a new one
        std::error_code rm;
        stdfs::remove(p_->wpath(path), rm);
        return r;
    }
    p_->files.moved(path, nullptr);              // a new file has no part missing
    // Harmless when absent; a re-created path is served from the work layer. A deleted folder keeps its deletion: the commit can't move a
    // file over a folder that is still there.
    std::error_code ec;
    if (!stdfs::is_directory(p_->cpath(path), ec)) p_->tomb.erase(path);
    return 0;
}

uint32_t Volume::delete_file(const std::string& path) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found f = p_->lookup(path);
    if (!f.exists || f.is_dir) return rc::kPathNotFound;
    std::error_code ec;
    remove_staged(p_->wpath(path), false, ec);
    if (ec) return rc::kGenericFailure;
    p_->files.moved(path, nullptr);
    if (p_->committed_visible(path)) p_->tomb.insert(path);
    return 0;
}

uint32_t Volume::create_dir(const std::string& path) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    std::lock_guard<std::mutex> lk(p_->mu);
    if (path == "/" || p_->lookup(path).exists) return rc::kPathAlreadyExists;
    if (const uint32_t r = p_->ensure_parents(path)) return r;
    std::error_code ec;
    stdfs::create_directory(p_->wpath(path), ec);
    return ec ? write_failure(ec) : 0;
}

uint32_t Volume::delete_dir(const std::string& path) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found f = p_->lookup(path);
    if (path == "/" || !f.exists || !f.is_dir) return rc::kPathNotFound;
    std::vector<DirItem> items;
    if (const uint32_t r = p_->list_all(path, &items)) return r;
    if (!items.empty()) return rc::kDirectoryNotEmpty;
    std::error_code ec;
    remove_staged(p_->wpath(path), false, ec);
    if (ec) return rc::kGenericFailure;
    if (p_->committed_visible(path)) p_->tomb.insert(path);
    return 0;
}

uint32_t Volume::delete_dir_recursive(const std::string& path) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found f = p_->lookup(path);
    if (path == "/" || !f.exists || !f.is_dir) return rc::kPathNotFound;
    std::error_code ec;
    remove_staged(p_->wpath(path), true, ec);
    if (ec) return rc::kGenericFailure;
    p_->files.moved(path, nullptr);
    if (p_->committed_visible(path)) p_->tomb.insert(path);
    // work-layer tombstones below a re-created directory no longer apply
    for (auto it = p_->tomb.begin(); it != p_->tomb.end();)
        it = (it->size() > path.size() && it->compare(0, path.size(), path) == 0 && (*it)[path.size()] == '/') ? p_->tomb.erase(it) : std::next(it);
    return 0;
}

uint32_t Volume::clean_dir_recursive(const std::string& path) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    std::vector<DirItem> items;
    {
        std::lock_guard<std::mutex> lk(p_->mu);
        if (const uint32_t r = p_->list_all(path, &items)) return r;
    }
    for (const DirItem& it : items) {
        const std::string child = (path == "/" ? "" : path) + "/" + it.name;
        const uint32_t r = it.is_dir ? delete_dir_recursive(child) : delete_file(child);
        if (r) return r;
    }
    return 0;
}

uint32_t Volume::rename_file(const std::string& from, const std::string& to) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found a = p_->lookup(from);
    if (!a.exists || a.is_dir) return rc::kPathNotFound;
    if (from == to) return 0;
    if (p_->lookup(to).exists) return rc::kPathAlreadyExists;
    if (const uint32_t r = p_->ensure_parents(to)) return r;
    if (const uint32_t r = p_->materialize_file(from)) return r;
    std::error_code ec;
    stdfs::rename(p_->wpath(from), p_->wpath(to), ec);
    if (ec) return rc::kGenericFailure;
    p_->files.moved(from, &to);
    if (p_->committed_visible(from)) p_->tomb.insert(from);
    return 0;
}

uint32_t Volume::rename_dir(const std::string& from, const std::string& to) {
    if (read_only_) return rc::kReadOnlyFileSystem;
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found a = p_->lookup(from);
    if (from == "/" || !a.exists || !a.is_dir) return rc::kPathNotFound;
    if (from == to) return 0;
    if (to.size() > from.size() && to.compare(0, from.size(), from) == 0 && to[from.size()] == '/') return rc::kInvalidArgument;   // into itself
    if (p_->lookup(to).exists) return rc::kPathAlreadyExists;
    if (const uint32_t r = p_->ensure_parents(to)) return r;
    if (const uint32_t r = p_->materialize_tree(from)) return r;
    std::error_code ec;
    stdfs::rename(p_->wpath(from), p_->wpath(to), ec);
    if (ec) return rc::kGenericFailure;
    p_->files.moved(from, &to);
    if (p_->committed_visible(from)) p_->tomb.insert(from);
    return 0;
}

uint32_t Volume::entry_type(const std::string& path, uint32_t* type) {
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found f = p_->lookup(path);
    if (!f.exists) return rc::kPathNotFound;
    *type = f.is_dir ? 0 : 1;
    return 0;
}

uint32_t Volume::open_file(const std::string& path, uint32_t mode, std::shared_ptr<VFile>* out) {
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found f = p_->lookup(path);
    if (!f.exists || f.is_dir) return rc::kPathNotFound;
    const bool write = (mode & (kModeWrite | kModeAppend)) != 0;
    if (write && read_only_) return rc::kReadOnlyFileSystem;
    stdfs::path host = f.host;
    if (write) {
        if (const uint32_t r = p_->materialize_file(path)) return r;
        host = p_->wpath(path);
    }
    // The file is there (lookup found it). Another program can hold it for a moment (antivirus scanning it, OneDrive or Steam Cloud
    // syncing it, a cloud-only file being downloaded): try again for up to about 1 s before failing. What stays closed is
    // answered as locked (0xE02), as the console does, and not as "not found": a game that hears "not found" takes the slot for empty and
    // writes a new save over the old one. The SDK hands both results on to the game.
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD err = 0;
    for (int tries = 0; tries < 100; ++tries) {
        h = open_host(host, write, OPEN_EXISTING);
        if (h != INVALID_HANDLE_VALUE) break;
        err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) break;   // only a hold by another program passes
        Sleep(10);
    }
    if (h == INVALID_HANDLE_VALUE) {
        const bool gone = err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
        NXLOG_W("fs", "opening %s %s failed (Windows error %lu)%s", path.c_str(), write ? "for writing" : "for reading", static_cast<unsigned long>(err),
                gone ? "" : ": it could not be opened after retries (another program holding it?)");
        if (gone) return rc::kPathNotFound;
        return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_ACCESS_DENIED ? rc::kTargetLocked : rc::kGenericFailure;
    }
    *out = std::make_shared<HostFile>(h, mode, p_->journal && write ? p_->files.open(path) : nullptr, p_->journal ? p_->open : nullptr, path);
    return 0;
}

uint32_t Volume::list_dir(const std::string& path, std::vector<DirItem>* out) {
    std::lock_guard<std::mutex> lk(p_->mu);
    return p_->list(path, out);
}

uint32_t Volume::file_times(const std::string& path, FileTimes* out) {
    std::lock_guard<std::mutex> lk(p_->mu);
    const Impl::Found f = p_->lookup(path);
    if (!f.exists) return rc::kPathNotFound;
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(f.host.wstring().c_str(), GetFileExInfoStandard, &d)) return rc::kGenericFailure;
    auto posix = [](const FILETIME& ft) {
        const uint64_t t = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        return static_cast<int64_t>(t / 10000000ull) - 11644473600ll;
    };
    out->created = posix(d.ftCreationTime);
    out->modified = posix(d.ftLastWriteTime);
    out->accessed = posix(d.ftLastAccessTime);
    out->valid = true;
    return 0;
}

uint64_t Volume::used_bytes() {
    std::lock_guard<std::mutex> lk(p_->mu);
    return p_->used("/");
}

uint32_t Volume::commit() { return commit_all({std::shared_ptr<Volume>(std::shared_ptr<Volume>(), this)}); }

uint32_t Volume::commit_all(std::vector<std::shared_ptr<Volume>> volumes) {
    std::erase_if(volumes, [](const std::shared_ptr<Volume>& v) { return !v || !v->p_->journal || v->read_only_; });
    // One order for everybody, so two commits of the same saves can't wait for each other; and each save once.
    std::sort(volumes.begin(), volumes.end(), [](const auto& a, const auto& b) { return a->p_->root != b->p_->root ? a->p_->root < b->p_->root : a < b; });
    volumes.erase(std::unique(volumes.begin(), volumes.end()), volumes.end());
    std::vector<std::unique_lock<std::mutex>> held;
    std::vector<std::unique_ptr<RootLock>> locks;
    for (const auto& v : volumes) {
        held.emplace_back(v->p_->mu);
        locks.push_back(std::make_unique<RootLock>(to_u8(v->p_->root)));
    }
    std::vector<Impl*> ready;
    const auto drop = [](Impl* s) {
        std::error_code rm;
        stdfs::remove(s->journal_file, rm);
    };
    for (const auto& v : volumes) {
        bool any = false;
        if (const uint32_t r = v->p_->prepare(&any)) {
            drop(v->p_.get());
            for (Impl* s : ready) drop(s);
            if (!ready.empty()) NXLOG_E("fs", "commit of %zu saves together: one of them failed, so none is committed", volumes.size());
            return r;
        }
        if (any) ready.push_back(v->p_.get());
    }
    uint32_t result = 0;
    size_t decided = 0;
    while (decided < ready.size() && !(result = g_crash_point == -1 && decided == 1 ? rc::kGenericFailure : ready[decided]->decide())) decided++;
    for (size_t i = decided; i < ready.size(); i++) drop(ready[i]);
    if (result && decided) {          // together or not at all: those before it are taken back
        size_t stay = 0;
        for (size_t i = 0; i < decided; i++) {
            if (!ready[i]->undecide()) ready[stay++] = ready[i];
        }
        NXLOG_E("fs", "commit of %zu saves together: one could not be decided, so %s", volumes.size(),
                stay ? "only some are committed: the others could not be taken back" : "none is committed");
        decided = stay;
    }
    for (size_t i = 0; i < decided; i++) ready[i]->settle();
    if (g_crash_point == 1 && decided) return rc::kGenericFailure;   // decided, nothing applied
    for (size_t i = 0; i < decided; i++) {
        const uint32_t r = ready[i]->apply();
        if (r && !result) result = r;
    }
    return result;
}

uint32_t Volume::Impl::prepare(bool* any) {
    Impl& s = *this;
    s.open->committing();
    std::error_code ec;
    // A decided commit that is not finished (this mount's apply failed, or a crashed process's was kept at start) is run once more first.
    // If it fails again, this commit takes its place when it holds all of it (take_over). Otherwise it would be lost: nothing is committed.
    const bool earlier = stdfs::exists(s.marker, ec);
    if (ec) {
        NXLOG_E("fs", "commit %s: looking for an earlier commit failed (%s): not committed", to_u8(s.root).c_str(), ec.message().c_str());
        return rc::kGenericFailure;
    }
    if (earlier) {
        const stdfs::path its = marker_work(s.marker);
        if (apply_marker(s.marker) >= 0) {
            NXLOG_I("fs", "save commit %s: an earlier decided commit is finished now", to_u8(s.root).c_str());
            if (!its.empty() && !work_folder_in_use(its)) stdfs::remove_all(its, ec);
            s.pending.clear();
        } else if (!its.empty() && its == s.pending) {
            NXLOG_W("fs", "save commit %s: an earlier decided commit still can't be finished; this commit has all of it and replaces it",
                    to_u8(s.root).c_str());
        } else {
            NXLOG_E("fs", "save commit %s: an earlier decided commit still can't be finished: not committed", to_u8(s.root).c_str());
            return rc::kGenericFailure;
        }
    } else {
        s.pending.clear();            // another mount finished it
    }
    ec.clear();
    if (s.tomb.empty() && !stdfs::exists(s.work, ec)) return 0;
    std::string torn;
    if (const uint32_t r = s.files.first(&torn)) {
        NXLOG_E("fs", "commit %s: %s could not be written completely%s: not committed, the last good save stays", to_u8(s.root).c_str(),
                torn.c_str(), r == rc::kNotEnoughSpace ? " (the disk is full)" : "");
        return r;
    }

    // Phase 1: flush the changed files, write the change list, make it the decided marker with one rename.
    std::string body = "W " + to_u8(s.work) + "\nR " + to_u8(s.root) + "\n";
    for (const std::string& t : s.tomb) body += "D " + rel_of(t) + "\n";
    s.changes = static_cast<int>(s.tomb.size());
    std::vector<std::string> files, dirs;
    ec.clear();
    const bool have_work = stdfs::exists(s.work, ec);     // missing: nothing written; an error reading it fails the commit below
    for (stdfs::recursive_directory_iterator it = have_work ? stdfs::recursive_directory_iterator(s.work, ec) : stdfs::recursive_directory_iterator(), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        const std::string rel = to_u8(stdfs::relative(it->path(), s.work, e2));
        if (e2 || rel.empty()) {
            ec = e2 ? e2 : std::make_error_code(std::errc::invalid_argument);
            break;
        }
        std::string g = rel;
        std::replace(g.begin(), g.end(), '\\', '/');
        if (it->is_directory(e2)) {
            dirs.push_back(g);
        } else {
            files.push_back(g);
            if (!flush_file(it->path())) {
                ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
                break;
            }
        }
    }
    // A scan that stopped early (a path too long, a folder that can't be read) would leave files out of the commit, and the work
    // folder is removed after it: nothing is decided then, and the changes stay for the next commit. The same for a changed file that
    // could not be written to disk: a decided commit would move a file whose data may not be there after a power cut.
    if (ec) {
        NXLOG_E("fs", "commit %s: the changed files could not all be listed and written to disk (%s): not committed", to_u8(s.root).c_str(),
                ec.message().c_str());
        return write_failure(ec);
    }
    // By name, not as the folder happens to list them: a commit that stops half way stops at the same file everywhere. Parents stay first.
    std::sort(dirs.begin(), dirs.end());
    std::sort(files.begin(), files.end());
    // The names of the staged files too: a marker on disk beside a work folder that lost a file would take the old committed file for the
    // new one (apply_marker) and leave a save made of two states.
    bool named = !have_work || sync_folder(s.work);
    for (const std::string& d : dirs) named = sync_folder(s.work / u8(d)) && named;
    if (!named) {
        NXLOG_E("fs", "commit %s: the work folder could not be written to disk: not committed", to_u8(s.root).c_str());
        return rc::kGenericFailure;
    }
    for (const std::string& d : dirs) body += "M " + d + "\n";
    for (const std::string& f : files) body += "F " + f + "\n";
    s.changes += static_cast<int>(dirs.size() + files.size());
    if (!s.save_root.empty() && backup::enabled()) {
        try {   // a backup problem never touches or stops the save
            std::vector<std::string> deleted;
            for (const std::string& t : s.tomb) deleted.push_back(rel_of(t));
            backup::before_commit(s.root, s.work, files, deleted, s.save_root, backup::backup_root_for(s.save_root), std::string(),
                                  backup::policy());
        } catch (...) {
            NXLOG_W("fs", "save backup skipped: unexpected error");
        }
    }
    {
        std::ofstream j(s.journal_file, std::ios::binary | std::ios::trunc);
        j << body;
        j.flush();
        if (!j) return rc::kGenericFailure;
    }
    if (!flush_file(s.journal_file) || !sync_folder(s.root.parent_path())) {      // its folder holds the work folder's name as well
        NXLOG_E("fs", "commit %s: the change list could not be written to disk (error %lu): not committed", to_u8(s.root).c_str(),
                static_cast<unsigned long>(GetLastError()));
        return rc::kGenericFailure;
    }
    *any = true;
    return 0;
}

uint32_t Volume::Impl::decide() {
    Impl& s = *this;
    s.replaced.clear();
    if (!s.pending.empty()) {         // the commit this one replaces
        std::ifstream in(s.marker, std::ios::binary);
        s.replaced.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (!MoveFileExW(s.journal_file.wstring().c_str(), s.marker.wstring().c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return rc::kGenericFailure;
    note_order("decided", to_u8(s.marker.filename()));
    return 0;
}

bool Volume::Impl::undecide() {
    std::error_code ec;
    if (pending.empty()) {
        if (!MoveFileExW(marker.wstring().c_str(), journal_file.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return false;
        stdfs::remove(journal_file, ec);
        return true;
    }
    {
        std::ofstream out(journal_file, std::ios::binary | std::ios::trunc);
        out << replaced;
        out.flush();
        if (replaced.empty() || !out) return false;
    }
    return flush_file(journal_file) &&
           MoveFileExW(journal_file.wstring().c_str(), marker.wstring().c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

void Volume::Impl::settle() {
    replaced.clear();
    if (pending.empty()) return;
    std::error_code ec;
    if (!work_folder_in_use(pending)) stdfs::remove_all(pending, ec);
    pending.clear();
}

// Phase 2. A crash in here is repaired by the next recover().
uint32_t Volume::Impl::apply() {
    Impl& s = *this;
    std::error_code ec;
    const int applied = apply_marker(s.marker, g_crash_point >= 2 ? g_crash_point - 1 : 0);   // tests: stop after point - 1 steps
    if (g_crash_point >= 2) return rc::kGenericFailure;
    if (applied < 0) {
        NXLOG_E("fs", "save commit %s: applying the decided marker failed", to_u8(s.root).c_str());
        // The marker keeps the folder as it is, and the game goes on in another: what it writes from now on is not committed, and the next
        // run of the marker would have put it into the save.
        const stdfs::path its = s.work, fresh = claim_work_folder(s.root);
        if (fresh.empty()) return rc::kGenericFailure;
        s.work = fresh;
        s.files.go_on_in([&] { s.take_over(); }, [&](const std::string& path) { return s.wpath(path); });
        release_work_folder(its);
        return rc::kGenericFailure;
    }
    s.tomb.clear();
    s.files.committed();
    stdfs::remove_all(s.work, ec);
    stdfs::create_directories(s.work, ec);
    NXLOG_D("fs", "commit %s: %d changes", to_u8(s.root).c_str(), s.changes);
    return 0;
}

// Makes the (empty) work folder and the tombstones what the decided commit of the marker is, all of it: also the files it has moved into the
// save already, since its deletions may hide them. The game then sees that commit, and the next one can take its place. With mu and the
// RootLock held. If that fails, the mount starts from the committed state, and its commits wait until the marker is finished.
void Volume::Impl::take_over() {
    Impl& s = *this;
    s.pending.clear();
    s.tomb.clear();
    bool ok = false;
    const std::vector<std::string> lines = marker_lines(s.marker, &ok);
    const MarkerPaths mp = marker_paths(s.marker, lines);
    if (!ok || mp.work.empty() || mp.root.empty()) return;
    std::error_code ec;
    for (const std::string& line : lines) {
        const std::string arg = line.substr(2);
        const stdfs::path to = s.work / u8(arg);
        if (line[0] == 'D') {
            s.tomb.insert("/" + arg);
        } else if (line[0] == 'M') {
            stdfs::create_directories(to, ec);
        } else if (line[0] == 'F') {
            stdfs::path from = mp.work / u8(arg);
            bool there = stdfs::exists(from, ec);
            if (!ec && !there) there = stdfs::is_regular_file(from = mp.root / u8(arg), ec) && !ec;
            if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) ec.clear();
            if (!ec && !there) {
                NXLOG_E("fs", "commit: %s of an earlier commit is lost", arg.c_str());
                continue;
            }
            if (!ec) stdfs::create_directories(to.parent_path(), ec);
            if (!ec) stdfs::copy_file(from, to, stdfs::copy_options::overwrite_existing, ec);
        }
        if (ec) break;
    }
    if (!ec) {
        s.pending = mp.work;
        return;
    }
    NXLOG_E("fs", "save %s: the files of an unfinished commit could not be copied (%s): the next commits wait for it", to_u8(s.root).c_str(),
            ec.message().c_str());
    s.tomb.clear();
    stdfs::remove_all(s.work, ec);
    stdfs::create_directories(s.work, ec);
}

}  // namespace nxrt::services::fs
