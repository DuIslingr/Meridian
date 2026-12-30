// SPDX-License-Identifier: GPL-3.0-or-later
// Host-folder file systems for fsp-srv (S3c): the volume behind an IFileSystem. Two kinds share one class:
//   * direct: reads and writes go straight to a folder (a read-only variant serves the loose RomFS folder as a file system);
//   * journalled (save data): the folder holds the COMMITTED state and is never written outside commit(). Writes land in a work folder
//     (copy on write: a file is copied there the first time it is opened for writing), deletions are recorded as tombstones, and every
//     read, existence test and listing sees the work folder over the committed one minus the tombstones. commit() is two-phase: (1) the
//     changed files are flushed and the list of changes is written to <root>.journal.<pid>, flushed and renamed to <root>.commit -- from
//     the rename on the commit is decided; (2) the changes are applied (deletions, folders, files moved over the committed ones) and the
//     marker is removed. A process killed in phase 1 leaves the committed state untouched; one killed in phase 2 leaves the marker and
//     the next open of the save finishes the apply (roll forward), where the save folder is then (it may have been moved with its
//     marker); a step that fails keeps the marker for the next try, with a work folder nobody writes to any more: the mount goes on in a
//     copy of it. Work folders and journals of dead processes are discarded.
// The idea (committed folder + copy-on-write work folder + tombstones + a decided-by-rename two-phase commit) is from smo-recomp
// runtime/fs/nnfs.c (GPL-3.0); the code is new.
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace nxrt::services::fs {

// fs results (module 2: result = description << 9 | 2; https://switchbrew.org/wiki/Error_codes).
namespace rc {
constexpr uint32_t kPathNotFound = 0x202, kPathAlreadyExists = 0x402, kTargetLocked = 0xE02, kDirectoryNotEmpty = 0x1002;
constexpr uint32_t kTargetNotFound = 0x7D402, kPortSdCardNoDevice = 0xFA202, kNotImplemented = 0x177202, kOutOfRange = 0x177A02;
constexpr uint32_t kInvalidArgument = 0x2EE202, kTooLongPath = 0x2EE602, kInvalidCharacter = 0x2EE802, kAboveRoot = 0x2EEC02, kNoAppend = 0x307202, kReadNotPermitted = 0x307402;
constexpr uint32_t kWriteNotPermitted = 0x307602, kReadOnlyFileSystem = 0x313802, kGenericFailure = 0x3E802;
constexpr uint32_t kNotEnoughSpace = 0x3C02;     // 2002-0030: the one failure of a write games have an answer for
}  // namespace rc

constexpr const char* kDeletedTail = ".deleted.";     // <save folder>.deleted.<n>: a save on its way out, removed at the latest by the next recover()

enum OpenMode : uint32_t { kModeRead = 1, kModeWrite = 2, kModeAppend = 4 };

// An open file. Positioned I/O, safe to call from several threads.
class VFile {
public:
    virtual ~VFile() = default;
    virtual uint32_t read(int64_t offset, void* dst, uint64_t size, uint64_t* got) = 0;       // short at the end of the file
    virtual uint32_t write(int64_t offset, const void* src, uint64_t size) = 0;
    virtual uint32_t flush() = 0;
    virtual uint32_t set_size(int64_t size) = 0;
    virtual uint32_t get_size(int64_t* size) = 0;
};

struct DirItem {
    std::string name;
    bool is_dir = false;
    int64_t size = 0;
};

struct FileTimes {
    int64_t created = 0, modified = 0, accessed = 0;   // posix seconds
    bool valid = false;
};

class Volume {
public:
    // `root`: the folder (UTF-8). `journal`: save-data semantics (see above); `read_only`: every mutation answers kReadOnlyFileSystem.
    // `capacity`: bytes reported by GetTotalSpaceSize (0 = unlimited). Only reported: a save may grow past it.
    Volume(const std::string& root, bool journal, bool read_only, uint64_t capacity);
    ~Volume();
    bool ok() const;                                    // the root exists (or was created); an interrupted commit may still wait for its next try

    uint32_t create_file(const std::string& path, int64_t size);
    uint32_t delete_file(const std::string& path);
    uint32_t create_dir(const std::string& path);
    uint32_t delete_dir(const std::string& path);              // must be empty
    uint32_t delete_dir_recursive(const std::string& path);
    uint32_t clean_dir_recursive(const std::string& path);
    uint32_t rename_file(const std::string& from, const std::string& to);
    uint32_t rename_dir(const std::string& from, const std::string& to);
    uint32_t entry_type(const std::string& path, uint32_t* type);   // 0 directory, 1 file
    uint32_t open_file(const std::string& path, uint32_t mode, std::shared_ptr<VFile>* out);
    uint32_t list_dir(const std::string& path, std::vector<DirItem>* out);   // sorted by name
    uint32_t file_times(const std::string& path, FileTimes* out);
    // Journalled volumes; a no-op for direct ones. Refused while a changed file has a part the host could not write (kNotEnoughSpace for a
    // full disk): the committed save stays as it is until that part is written or the file is deleted.
    uint32_t commit();
    // Commits several saves as one: every one is written out in full before the first is decided, so a full disk or a torn file in one of
    // them leaves all of them as they were. Deciding is one rename each; when one of them fails, those before it are
    // taken back, so only a crash between two of them can still part the saves.
    static uint32_t commit_all(std::vector<std::shared_ptr<Volume>> volumes);
    uint64_t used_bytes();                              // files in the visible tree
    uint64_t capacity() const { return capacity_; }
    void set_capacity(uint64_t c) { capacity_ = c; }
    // Journalled volumes: back up the save folder `save_root` (UTF-8) before a commit changes this save (save_backup.h). Empty: none.
    void set_backup(const std::string& save_root);
    bool journalled() const { return journal_; }
    bool read_only() const { return read_only_; }

    // Applies a decided-but-unfinished commit of `root` and discards work folders / journals of processes that no longer run.
    // Called by the constructor of a journalled volume; exposed for tests (a simulated crash between the phases).
    static void recover(const std::string& root);
    // Test hook: when set to 1 commit() stops after phase 1 (the marker is written, nothing applied); 2 stops inside phase 2 after the
    // first applied change; -1: the second save of a commit_all() can't be decided. The volume object is left as a crashed process would leave the folders.
    static void set_crash_point_for_tests(int point);
    // Test hook: commits add "file <name>", "folder <name>" (written to disk), "decided <marker>" and "finished <marker>"; null ends it.
    static void record_disk_order_for_tests(std::vector<std::string>* out);

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
    std::atomic<uint64_t> capacity_;
    bool journal_, read_only_;
};

// Guest path hygiene: "/a/b/c" with single separators and no "." / ".." components, no trailing separator, no backslash or control
// characters, at most 0x300 bytes. Returns false with *err = a result code for a path that is not acceptable.
bool flush_to_disk(const std::filesystem::path& p);     // a file's data is on the disk; false with GetLastError()
bool windows_refuses_name(const std::string& name);     // "CON", "nul.txt", "save.": not usable on a Windows host
bool normalize_path(const char* raw, size_t max_len, std::string* out, uint32_t* err);

}  // namespace nxrt::services::fs
