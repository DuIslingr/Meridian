// SPDX-License-Identifier: GPL-3.0-or-later
// Host-folder volumes (fs_volume.h): plain file operations, the journalled save semantics (copy on write, tombstones, two-phase commit,
// recovery after a crash between the phases) and path hygiene.
#define _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#include <unistd.h>

#include <csignal>

#include "nxrt/win_compat.h"
#endif

#include <cstring>
#include <filesystem>
#include <fstream>

#include "../src/services/fs_volume.h"
#include "nxrt/log.h"
#include "test_framework.h"

NXTEST_GROUP(svc_fs_volume)

namespace stdfs = std::filesystem;
using namespace nxrt::services::fs;

namespace {

struct TempDir {
    stdfs::path p;
    explicit TempDir(const char* tag) {
        p = stdfs::temp_directory_path() / (std::string("nxrt_fsv_") + tag + "_" + std::to_string(GetCurrentProcessId()));
        std::error_code ec;
        stdfs::remove_all(p, ec);
        stdfs::create_directories(p, ec);
    }
    ~TempDir() {
        std::error_code ec;
        stdfs::remove_all(p, ec);
    }
    std::string root(const char* leaf) const { return (p / leaf).string(); }
};

std::string read_all(Volume& v, const std::string& path) {
    std::shared_ptr<VFile> f;
    if (v.open_file(path, kModeRead, &f)) return "<open failed>";
    int64_t sz = 0;
    f->get_size(&sz);
    std::string s(static_cast<size_t>(sz), '\0');
    uint64_t got = 0;
    f->read(0, s.data(), s.size(), &got);
    s.resize(static_cast<size_t>(got));
    return s;
}

bool put(Volume& v, const std::string& path, const std::string& data, bool create = true) {
    if (create && v.create_file(path, 0) != 0) return false;
    std::shared_ptr<VFile> f;
    if (v.open_file(path, kModeWrite | kModeAppend, &f)) return false;
    return f->write(0, data.data(), data.size()) == 0 && f->set_size(static_cast<int64_t>(data.size())) == 0;
}

bool names_are(Volume& v, const std::string& dir, std::initializer_list<const char*> want) {
    std::vector<DirItem> items;
    if (v.list_dir(dir, &items)) return false;
    if (items.size() != want.size()) return false;
    size_t i = 0;
    for (const char* w : want)
        if (items[i++].name != w) return false;
    return true;
}

}  // namespace

NXTEST(names_windows_does_not_keep) {
    for (const char* bad : {"CON", "con", "Nul.txt", "COM1", "lpt9.dat", "aux .sav", "save.", "save "}) CHECK_MSG(windows_refuses_name(bad), bad);
    for (const char* good : {"", "console", "com", "COM0", "com10", "save.dat", ".hidden", "lpt.x"}) CHECK_MSG(!windows_refuses_name(good), good);
}

NXTEST(normalize_paths) {
    std::string out;
    uint32_t err = 0;
    CHECK(normalize_path("/a/b", 0x301, &out, &err));
    CHECK_EQ(out, std::string("/a/b"));
    CHECK(normalize_path("//a///b//", 0x301, &out, &err));
    CHECK_EQ(out, std::string("/a/b"));
    CHECK(normalize_path("/", 0x301, &out, &err));
    CHECK_EQ(out, std::string("/"));
    CHECK(!normalize_path("a/b", 0x301, &out, &err));            // not rooted
    CHECK(normalize_path("/a/../b", 0x301, &out, &err));         // tidied, as the console's server does
    CHECK_EQ(out, std::string("/b"));
    CHECK(normalize_path("/a/./b/..", 0x301, &out, &err));
    CHECK_EQ(out, std::string("/a"));
    CHECK(normalize_path("/a/..", 0x301, &out, &err));
    CHECK_EQ(out, std::string("/"));
    CHECK(!normalize_path("/a/../../b", 0x301, &out, &err));     // never past the root
    CHECK_EQ(err, nxrt::services::fs::rc::kAboveRoot);
    CHECK(!normalize_path("/a\\b", 0x301, &out, &err));
    CHECK(!normalize_path("/a:b", 0x301, &out, &err));
    CHECK_EQ(err, nxrt::services::fs::rc::kInvalidCharacter);
    std::string longp = "/" + std::string(0x310, 'x');
    CHECK(!normalize_path(longp.c_str(), 0x301, &out, &err));
    CHECK_EQ(err, nxrt::services::fs::rc::kTooLongPath);
    char unterminated[4] = {'/', 'a', 'b', 'c'};
    CHECK(!normalize_path(unterminated, 4, &out, &err));
}

NXTEST(direct_volume_basic_operations) {
    TempDir t("direct");
    Volume v(t.root("d"), false, false, 0);
    REQUIRE(v.ok());
    CHECK_EQ(v.create_dir("/sub"), 0u);
    CHECK_EQ(v.create_dir("/sub"), rc::kPathAlreadyExists);
    CHECK_EQ(v.create_dir("/x/y"), rc::kPathNotFound);          // parent missing
    CHECK(put(v, "/sub/a.txt", "hello"));
    CHECK_EQ(v.create_file("/sub/a.txt", 0), rc::kPathAlreadyExists);
    CHECK_EQ(read_all(v, "/sub/a.txt"), std::string("hello"));
    uint32_t type = 9;
    CHECK_EQ(v.entry_type("/sub", &type), 0u);
    CHECK_EQ(type, 0u);
    CHECK_EQ(v.entry_type("/sub/a.txt", &type), 0u);
    CHECK_EQ(type, 1u);
    CHECK_EQ(v.entry_type("/nope", &type), rc::kPathNotFound);
    CHECK_EQ(v.delete_dir("/sub"), rc::kDirectoryNotEmpty);
    CHECK_EQ(v.rename_file("/sub/a.txt", "/sub/b.txt"), 0u);
    CHECK(names_are(v, "/sub", {"b.txt"}));
    CHECK_EQ(v.rename_dir("/sub", "/moved"), 0u);
    CHECK_EQ(read_all(v, "/moved/b.txt"), std::string("hello"));
    CHECK_EQ(v.delete_file("/moved/b.txt"), 0u);
    CHECK_EQ(v.delete_dir("/moved"), 0u);
    CHECK(names_are(v, "/", {}));
    // size, sparse growth
    CHECK_EQ(v.create_file("/big", 4096), 0u);
    std::shared_ptr<VFile> f;
    REQUIRE(v.open_file("/big", kModeRead, &f) == 0);
    int64_t sz = 0;
    f->get_size(&sz);
    CHECK_EQ(sz, 4096);
    // commit on a direct volume is a no-op
    CHECK_EQ(v.commit(), 0u);
}

NXTEST(file_open_modes) {
    TempDir t("modes");
    Volume v(t.root("d"), false, false, 0);
    REQUIRE(put(v, "/f", "abcd"));
    std::shared_ptr<VFile> f;
    REQUIRE(v.open_file("/f", kModeRead, &f) == 0);
    CHECK_EQ(f->write(0, "x", 1), rc::kWriteNotPermitted);
    CHECK_EQ(f->write(0, "x", 0), 0u);                        // nothing to write is fine in any mode
    uint64_t got = 99;
    char buf[8] = {};
    CHECK_EQ(f->read(2, buf, 8, &got), 0u);                   // short read at the end
    CHECK_EQ(got, 2u);
    CHECK_EQ(f->read(10, buf, 8, &got), 0u);                  // past the end: nothing, not an error
    CHECK_EQ(got, 0u);
    REQUIRE(v.open_file("/f", kModeWrite, &f) == 0);
    CHECK_EQ(f->write(2, "xyz", 3), rc::kNoAppend);           // would extend the file without the append mode
    CHECK_EQ(f->write(100, "x", 0), 0u);
    CHECK_EQ(f->write(-1, "x", 0), rc::kOutOfRange);
    CHECK_EQ(f->read(0, buf, 0, &got), 0u);
    CHECK_EQ(f->read(0, buf, 1, &got), rc::kReadNotPermitted);
    CHECK_EQ(f->write(1, "XY", 2), 0u);
    CHECK_EQ(read_all(v, "/f"), std::string("aXYd"));
    REQUIRE(v.open_file("/f", kModeWrite | kModeAppend, &f) == 0);
    CHECK_EQ(f->write(4, "!!", 2), 0u);
    CHECK_EQ(read_all(v, "/f"), std::string("aXYd!!"));
    CHECK_EQ(v.open_file("/missing", kModeRead, &f), rc::kPathNotFound);
}

// A save file that is there but cannot be opened is locked, not missing: a game that hears "missing" starts a new save over it.
NXTEST(a_file_that_cannot_be_opened_is_not_missing) {
    TempDir t("locked");
    Volume v(t.root("d"), false, false, 0);
    REQUIRE(put(v, "/f", "abcd"));
    const stdfs::path host = stdfs::path(t.root("d")) / "f";
#ifdef _WIN32
    HANDLE hold = CreateFileW(host.wstring().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(hold != INVALID_HANDLE_VALUE);
    const bool held = true;
#else
    stdfs::permissions(host, stdfs::perms::none);
    const bool held = access(host.c_str(), R_OK) != 0;         // not for root
#endif
    std::shared_ptr<VFile> f;
    if (held) CHECK_EQ(v.open_file("/f", kModeRead, &f), rc::kTargetLocked);
#ifdef _WIN32
    CloseHandle(hold);
#else
    stdfs::permissions(host, stdfs::perms::owner_read | stdfs::perms::owner_write);
#endif
    CHECK_EQ(read_all(v, "/f"), std::string("abcd"));
}

NXTEST(read_only_volume_refuses_writes) {
    TempDir t("ro");
    {
        Volume w(t.root("d"), false, false, 0);
        REQUIRE(put(w, "/f", "data"));
    }
    Volume v(t.root("d"), false, true, 0);
    REQUIRE(v.ok());
    CHECK_EQ(read_all(v, "/f"), std::string("data"));
    CHECK_EQ(v.create_file("/g", 0), rc::kReadOnlyFileSystem);
    CHECK_EQ(v.delete_file("/f"), rc::kReadOnlyFileSystem);
    CHECK_EQ(v.create_dir("/d"), rc::kReadOnlyFileSystem);
    std::shared_ptr<VFile> f;
    CHECK_EQ(v.open_file("/f", kModeWrite, &f), rc::kReadOnlyFileSystem);
}

NXTEST(journal_uncommitted_changes_are_dropped) {
    TempDir t("drop");
    {
        Volume v(t.root("save"), true, false, 0);
        REQUIRE(v.ok());
        CHECK(put(v, "/kept", "one"));
        CHECK_EQ(v.commit(), 0u);
        CHECK(put(v, "/lost", "two"));
        CHECK_EQ(read_all(v, "/lost"), std::string("two"));    // visible inside the session
        CHECK(put(v, "/kept", "changed", false));
        CHECK_EQ(read_all(v, "/kept"), std::string("changed"));
    }
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(read_all(v, "/kept"), std::string("one"));         // the committed content
    uint32_t type;
    CHECK_EQ(v.entry_type("/lost", &type), rc::kPathNotFound);
    // The committed folder was never written outside commit: the file there still holds the old bytes.
    std::ifstream in(t.p / "save" / "kept", std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK_EQ(s, std::string("one"));
}

NXTEST(journal_commit_applies_changes_and_deletions) {
    TempDir t("commit");
    Volume v(t.root("save"), true, false, 0);
    REQUIRE(v.ok());
    CHECK_EQ(v.create_dir("/d"), 0u);
    CHECK(put(v, "/d/a", "A"));
    CHECK(put(v, "/d/b", "B"));
    CHECK(put(v, "/top", "T"));
    CHECK_EQ(v.commit(), 0u);
    CHECK(stdfs::exists(t.p / "save" / "d" / "a"));
    // modify, delete, create, rename, all in one commit
    CHECK(put(v, "/d/a", "A2", false));
    CHECK_EQ(v.delete_file("/d/b"), 0u);
    CHECK(put(v, "/d/c", "C"));
    CHECK_EQ(v.rename_file("/top", "/d/top2"), 0u);
    CHECK(names_are(v, "/d", {"a", "c", "top2"}));              // the union view before the commit
    CHECK(names_are(v, "/", {"d"}));
    CHECK(stdfs::exists(t.p / "save" / "d" / "b"));             // still committed on disk
    CHECK_EQ(v.commit(), 0u);
    CHECK(!stdfs::exists(t.p / "save" / "d" / "b"));
    CHECK(!stdfs::exists(t.p / "save" / "top"));
    CHECK(stdfs::exists(t.p / "save" / "d" / "top2"));
    CHECK_EQ(read_all(v, "/d/a"), std::string("A2"));
    CHECK(names_are(v, "/d", {"a", "c", "top2"}));
    CHECK(!stdfs::exists(t.p / "save.commit"));                 // marker removed
    // delete a directory tree that is committed, re-create it empty, commit: children are gone
    CHECK_EQ(v.delete_dir_recursive("/d"), 0u);
    CHECK_EQ(v.create_dir("/d"), 0u);
    CHECK(names_are(v, "/d", {}));
    CHECK(put(v, "/d/new", "N"));
    CHECK_EQ(v.commit(), 0u);
    CHECK(!stdfs::exists(t.p / "save" / "d" / "a"));
    CHECK_EQ(read_all(v, "/d/new"), std::string("N"));
    CHECK(names_are(v, "/d", {"new"}));
}

NXTEST(journal_delete_then_recreate_same_path) {
    TempDir t("recreate");
    Volume v(t.root("save"), true, false, 0);
    CHECK(put(v, "/f", "old"));
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(v.delete_file("/f"), 0u);
    uint32_t type;
    CHECK_EQ(v.entry_type("/f", &type), rc::kPathNotFound);
    CHECK(put(v, "/f", "new"));
    CHECK_EQ(read_all(v, "/f"), std::string("new"));
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(read_all(v, "/f"), std::string("new"));
    std::ifstream in(t.p / "save" / "f", std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK_EQ(s, std::string("new"));
}

NXTEST(journal_rename_directory_with_committed_children) {
    TempDir t("rendir");
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(v.create_dir("/a"), 0u);
    CHECK_EQ(v.create_dir("/a/sub"), 0u);
    CHECK(put(v, "/a/x", "X"));
    CHECK(put(v, "/a/sub/y", "Y"));
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(v.rename_dir("/a", "/b"), 0u);
    CHECK(names_are(v, "/", {"b"}));
    CHECK_EQ(read_all(v, "/b/sub/y"), std::string("Y"));
    CHECK_EQ(v.commit(), 0u);
    CHECK(!stdfs::exists(t.p / "save" / "a"));
    CHECK_EQ(read_all(v, "/b/x"), std::string("X"));
    CHECK_EQ(read_all(v, "/b/sub/y"), std::string("Y"));
}

// What a power cut may leave: nothing is decided before the changed files and the folders that name them are on disk, and the marker does not
// go before the folders that were changed are.
NXTEST(journal_commit_reaches_the_disk_in_order) {
    TempDir t("order");
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(v.create_dir("/gone"), 0u);
    CHECK(put(v, "/gone/x", "X"));
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(v.delete_file("/gone/x"), 0u);
    CHECK_EQ(v.create_dir("/d"), 0u);
    CHECK_EQ(v.create_dir("/d/e"), 0u);
    CHECK(put(v, "/d/e/f", "F"));
    std::vector<std::string> order;
    Volume::record_disk_order_for_tests(&order);
    const uint32_t r = v.commit();
    Volume::record_disk_order_for_tests(nullptr);
    CHECK_EQ(r, 0u);
    std::string all;
    for (const std::string& s : order) all += s + "\n";
    const auto at = [&](const char* what, size_t from = 0) {
        for (size_t i = from; i < order.size(); i++)
            if (order[i] == what) return i;
        return order.size();
    };
    const size_t decided = at("decided save.commit"), finished = at("finished save.commit");
    CHECK_MSG(decided < finished && finished < order.size(), all);
    for (const char* s : {"file f", "folder d", "folder e"}) CHECK_MSG(at(s) < decided, std::string(s) + " before the decision:\n" + all);
    for (const char* s : {"folder save", "folder d", "folder e", "folder gone"})
        CHECK_MSG(at(s, decided) < finished, std::string(s) + " before the end:\n" + all);
}

// Several saves committed as one: when one of them can't be written out, none of them changes.
NXTEST(commit_of_several_saves_is_all_or_nothing) {
    TempDir t("several");
    auto a = std::make_shared<Volume>(t.root("a"), true, false, 0), b = std::make_shared<Volume>(t.root("b"), true, false, 0);
    CHECK(put(*a, "/f", "a1"));
    CHECK(put(*b, "/f", "b1"));
    CHECK_EQ(Volume::commit_all({a, b, a}), 0u);                    // one of them named twice
    const auto on_disk = [&](const char* leaf) {
        std::ifstream in(t.p / leaf / "f", std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    CHECK_EQ(on_disk("a") + on_disk("b"), std::string("a1b1"));
    CHECK(put(*a, "/f", "a2", false));
    CHECK(put(*b, "/f", "b2", false));
    // a folder where the change list has to go
    const stdfs::path block = t.p / ("b.journal." + std::to_string(GetCurrentProcessId()));
    stdfs::create_directories(block / "x");
    CHECK(Volume::commit_all({a, b}) != 0u);
    CHECK_EQ(on_disk("a") + on_disk("b"), std::string("a1b1"));
    CHECK(!stdfs::exists(t.p / "a.commit") && !stdfs::exists(t.p / ("a.journal." + std::to_string(GetCurrentProcessId()))));
    CHECK_EQ(read_all(*a, "/f"), std::string("a2"));                // the changes wait for the next commit
    stdfs::remove_all(block);
    CHECK_EQ(Volume::commit_all({b, a}), 0u);
    CHECK_EQ(on_disk("a") + on_disk("b"), std::string("a2b2"));
}

// A commit while a file is open for writing, and one file opened twice: allowed, and the log says so.
NXTEST(open_files_are_named_in_the_log) {
    TempDir t("open");
    static std::string log;
    log.clear();
    nxrt::log_set_sink([](nxrt::LogLevel l, const char* line, void*) { if (l == nxrt::LogLevel::Warn) log += std::string(line) + "\n"; }, nullptr);
    Volume v(t.root("save"), true, false, 0);
    CHECK(put(v, "/f", "x"));
    CHECK(put(v, "/g", "y"));
    CHECK_EQ(v.commit(), 0u);
    std::shared_ptr<VFile> r1, r2, w;
    CHECK_EQ(v.open_file("/f", kModeRead, &r1), 0u);
    CHECK_EQ(v.open_file("/f", kModeRead, &r2), 0u);
    CHECK_MSG(log.empty(), log);
    CHECK_EQ(v.open_file("/f", kModeWrite, &w), 0u);
    CHECK_MSG(log.find("/f is opened for writing while it is open for reading") != std::string::npos, log);
    log.clear();
    CHECK_EQ(v.commit(), 0u);
    CHECK_MSG(log.find("commit while /f is open for writing") != std::string::npos && log.find("/g") == std::string::npos, log);
    w.reset();
    log.clear();
    CHECK(put(v, "/g", "z", false));
    CHECK_EQ(v.commit(), 0u);
    CHECK_MSG(log.empty(), log);
    nxrt::log_set_sink(nullptr, nullptr);
}

// The game may have the committed file open while it commits a new version: who has it open keeps the old one, the next to open gets the new.
NXTEST(commit_over_a_file_that_is_being_read) {
    TempDir t("reading");
    Volume v(t.root("save"), true, false, 0);
    CHECK(put(v, "/f", "old"));
    CHECK_EQ(v.commit(), 0u);
    std::shared_ptr<VFile> reader;
    CHECK_EQ(v.open_file("/f", kModeRead, &reader), 0u);
    CHECK(put(v, "/f", "new", false));
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(read_all(v, "/f"), std::string("new"));
    char got[4] = {};
    uint64_t n = 0;
    CHECK_EQ(reader->read(0, got, 3, &n), 0u);
    CHECK_EQ(std::string(got), std::string("old"));
    reader.reset();
    CHECK_EQ(v.commit(), 0u);
    size_t beside = 0;                                          // the save and its work folder: nothing left over
    for (const auto& e : stdfs::directory_iterator(t.p)) beside += e.path().filename() != "save";
    CHECK_EQ(beside, 1u);
}

NXTEST(journal_crash_after_decision_rolls_forward) {
    TempDir t("crash1");
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK(put(v, "/f", "before"));
        CHECK_EQ(v.commit(), 0u);
        CHECK(put(v, "/f", "after", false));
        CHECK(put(v, "/g", "G"));
        Volume::set_crash_point_for_tests(1);       // decided (marker renamed), nothing applied
        CHECK(v.commit() != 0);
        Volume::set_crash_point_for_tests(0);
        CHECK(stdfs::exists(t.p / "save.commit"));
        // the committed folder is still the old state
        std::ifstream in(t.p / "save" / "f", std::ios::binary);
        std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK_EQ(s, std::string("before"));
    }   // the "crashed" process goes away: work folder kept because the marker exists
    Volume v(t.root("save"), true, false, 0);       // next mount recovers
    CHECK_EQ(read_all(v, "/f"), std::string("after"));
    CHECK_EQ(read_all(v, "/g"), std::string("G"));
    CHECK(!stdfs::exists(t.p / "save.commit"));
}

NXTEST(journal_crash_inside_apply_rolls_forward) {
    TempDir t("crash2");
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK(put(v, "/a", "1"));
        CHECK(put(v, "/b", "2"));
        CHECK(put(v, "/c", "3"));
        Volume::set_crash_point_for_tests(2);       // stop after the first applied step
        CHECK(v.commit() != 0);
        Volume::set_crash_point_for_tests(0);
    }
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(read_all(v, "/a"), std::string("1"));
    CHECK_EQ(read_all(v, "/b"), std::string("2"));
    CHECK_EQ(read_all(v, "/c"), std::string("3"));
}

// A path deleted and written again before the commit has a D and an F line; a commit stopped after its F was applied must not lose the
// new file when it is run again at the next start (the D ran a second time over the file already moved in).
NXTEST(journal_crash_after_recreate_moved_keeps_new_file) {
    TempDir t("crash_recreate");
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK(put(v, "/f", "old"));
        CHECK_EQ(v.commit(), 0u);
        CHECK(put(v, "/tmp", "new"));
        CHECK_EQ(v.delete_file("/f"), 0u);
        CHECK_EQ(v.rename_file("/tmp", "/f"), 0u);     // a rename onto a deleted path keeps its tombstone: D f and F f
        Volume::set_crash_point_for_tests(3);       // stop after two steps: D f, F f
        CHECK(v.commit() != 0);
        Volume::set_crash_point_for_tests(0);
        CHECK(stdfs::exists(t.p / "save.commit"));  // stopped before the end
    }
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(read_all(v, "/f"), std::string("new"));
    CHECK(!stdfs::exists(t.p / "save.commit"));
}

// The same for a folder deleted whole and made again with new files: the replay keeps what was moved and still removes the rest.
NXTEST(journal_crash_after_folder_recreate_keeps_new_files) {
    TempDir t("crash_redir");
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK_EQ(v.create_dir("/d"), 0u);
        CHECK(put(v, "/d/a", "A1"));
        CHECK(put(v, "/d/b", "B1"));
        CHECK_EQ(v.commit(), 0u);
        CHECK_EQ(v.delete_dir_recursive("/d"), 0u);
        CHECK_EQ(v.create_dir("/d"), 0u);
        CHECK(put(v, "/d/a", "A2"));
        Volume::set_crash_point_for_tests(4);       // stop after three steps: D d, M d, F d/a
        CHECK(v.commit() != 0);
        Volume::set_crash_point_for_tests(0);
    }
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(read_all(v, "/d/a"), std::string("A2"));
    uint32_t type;
    CHECK_EQ(v.entry_type("/d/b", &type), rc::kPathNotFound);
}

// A delete the commit could not do (the file held open by another program) is not counted as done: the marker stays and the next
// commit finishes it, instead of the deleted file coming back (outside review, Dec 2026).
NXTEST(journal_failed_delete_keeps_the_commit) {
    TempDir t("faildel");
    Volume v(t.root("save"), true, false, 0);
    CHECK(put(v, "/f", "F"));
    CHECK(put(v, "/g", "G"));
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(v.delete_file("/f"), 0u);
    CHECK(put(v, "/g", "G2", false));
#ifdef _WIN32
    HANDLE h = CreateFileW((t.p / "save" / "f").wstring().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
#else
    // an open file can be deleted here, one in a folder without write permission cannot
    stdfs::permissions(t.p / "save", stdfs::perms::owner_read | stdfs::perms::owner_exec);
#endif
    CHECK(v.commit() != 0);
    CHECK(stdfs::exists(t.p / "save.commit"));                   // decided, not finished
    uint32_t type;
    CHECK_EQ(v.entry_type("/f", &type), rc::kPathNotFound);     // still deleted as the game sees it
#ifdef _WIN32
    CloseHandle(h);
#else
    stdfs::permissions(t.p / "save", stdfs::perms::owner_all);
#endif
    CHECK_EQ(v.commit(), 0u);
    CHECK(!stdfs::exists(t.p / "save" / "f"));
    CHECK(!stdfs::exists(t.p / "save.commit"));
    CHECK_EQ(read_all(v, "/g"), std::string("G2"));
}

#ifndef _WIN32   // Windows moves the folder that is in the way aside
namespace {
std::string on_disk(const stdfs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
// A folder in the save in place of a file of the commit: that file can't be moved in while it stands.
void block(const stdfs::path& at) { stdfs::create_directories(at / "x"); }
int work_folders_of(const stdfs::path& dir) {
    int n = 0;
    for (const auto& e : stdfs::directory_iterator(dir)) n += e.path().filename().string().find(".work.") != std::string::npos;
    return n;
}
}  // namespace

// A commit fails half way, and the game writes on. Those writes are not part of that commit when it is finished at the next start (they
// went into the folder its marker names).
NXTEST(journal_writes_after_a_failed_commit_stay_out_of_it) {
    TempDir t("failwrite");
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK(put(v, "/a", "a1"));
        CHECK(put(v, "/z", "z1"));
        block(t.p / "save" / "z");
        CHECK(v.commit() != 0);
        CHECK(stdfs::exists(t.p / "save.commit"));
        CHECK_EQ(read_all(v, "/a"), std::string("a1"));     // the game still sees what it wrote
        CHECK_EQ(read_all(v, "/z"), std::string("z1"));
        CHECK(put(v, "/a", "a2", false));
        CHECK(put(v, "/z", "z2", false));
        CHECK(put(v, "/new", "n"));
        stdfs::remove_all(t.p / "save" / "z");
    }
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(read_all(v, "/a"), std::string("a1"));
    CHECK_EQ(read_all(v, "/z"), std::string("z1"));
    uint32_t type;
    CHECK_EQ(v.entry_type("/new", &type), rc::kPathNotFound);
    CHECK(!stdfs::exists(t.p / "save.commit"));
    CHECK_EQ(work_folders_of(t.p), 1);
}

// A file that stays open for writing over a commit that fails: what is written to it afterwards is in the next commit.
NXTEST(journal_a_file_left_open_over_a_failed_commit) {
    TempDir t("failopen");
    Volume v(t.root("save"), true, false, 0);
    CHECK(put(v, "/z", "z1"));
    std::shared_ptr<VFile> f;
    REQUIRE(v.open_file("/z", kModeRead | kModeWrite, &f) == 0);
    block(t.p / "save" / "z");
    CHECK(v.commit() != 0);
    CHECK_EQ(f->write(0, "z2", 2), 0u);
    char got[2] = {};
    uint64_t n = 0;
    CHECK_EQ(f->read(0, got, 2, &n), 0u);
    CHECK_EQ(std::string(got, 2), std::string("z2"));
    f.reset();
    stdfs::remove_all(t.p / "save" / "z");
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(on_disk(t.p / "save" / "z"), std::string("z2"));
}

// Two saves committed together, and the second can't be decided: the first is taken back too, to what waited there before.
NXTEST(a_commit_of_two_that_fails_late_is_taken_back) {
    TempDir t("late");
    auto a = std::make_shared<Volume>(t.root("a"), true, false, 0), b = std::make_shared<Volume>(t.root("b"), true, false, 0);
    CHECK(put(*a, "/z", "a1"));
    CHECK(put(*b, "/f", "b1"));
    Volume::set_crash_point_for_tests(-1);
    CHECK(Volume::commit_all({a, b}) != 0u);
    CHECK(!stdfs::exists(t.p / "a.commit") && !stdfs::exists(t.p / "b.commit"));
    CHECK(!stdfs::exists(t.p / "a" / "z"));
    Volume::set_crash_point_for_tests(0);
    block(t.p / "a" / "z");
    CHECK(a->commit() != 0u);                   // decided, and waits
    CHECK(put(*a, "/z", "a2", false));
    const std::string waits = on_disk(t.p / "a.commit");
    Volume::set_crash_point_for_tests(-1);
    CHECK(Volume::commit_all({a, b}) != 0u);
    Volume::set_crash_point_for_tests(0);
    CHECK_EQ(on_disk(t.p / "a.commit"), waits);
    CHECK_EQ(read_all(*a, "/z"), std::string("a2"));
    stdfs::remove_all(t.p / "a" / "z");
    CHECK_EQ(Volume::commit_all({a, b}), 0u);
    CHECK_EQ(on_disk(t.p / "a" / "z") + on_disk(t.p / "b" / "f"), std::string("a2b1"));
    CHECK(!stdfs::exists(t.p / "a.commit"));
}

// The next commit while the earlier one still fails has all of it: files, deletions, and a file deleted since.
NXTEST(journal_a_commit_after_a_failed_one_has_all_of_it) {
    TempDir t("failtwice");
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK(put(v, "/gone", "x"));
        CHECK(put(v, "/f", "old"));
        CHECK_EQ(v.commit(), 0u);
        CHECK_EQ(v.delete_file("/gone"), 0u);
        CHECK_EQ(v.delete_file("/f"), 0u);
        CHECK(put(v, "/tmp", "new"));
        CHECK_EQ(v.rename_file("/tmp", "/f"), 0u);     // D f and F f: moved in before the failure
        CHECK(put(v, "/a", "a1"));
        CHECK(put(v, "/z", "z1"));
        block(t.p / "save" / "z");
        CHECK(v.commit() != 0);
        CHECK_EQ(on_disk(t.p / "save" / "f"), std::string("new"));
        CHECK_EQ(read_all(v, "/f"), std::string("new"));
        CHECK_EQ(v.delete_file("/a"), 0u);
        CHECK(put(v, "/b", "b2"));
        CHECK(v.commit() != 0);                        // still blocked: this one is decided now, in place of the other
        stdfs::remove_all(t.p / "save" / "z");
        CHECK(put(v, "/b", "b3", false));
        CHECK_EQ(v.commit(), 0u);
        CHECK(!stdfs::exists(t.p / "save.commit"));
        CHECK_EQ(work_folders_of(t.p), 1);
    }
    CHECK_EQ(on_disk(t.p / "save" / "f"), std::string("new"));
    CHECK_EQ(on_disk(t.p / "save" / "z"), std::string("z1"));
    CHECK_EQ(on_disk(t.p / "save" / "b"), std::string("b3"));
    CHECK(!stdfs::exists(t.p / "save" / "a"));
    CHECK(!stdfs::exists(t.p / "save" / "gone"));
    CHECK_EQ(work_folders_of(t.p), 0);
}

// The same for a commit of a process that is gone: the new mount shows it, and its first commit holds it (it was lost).
NXTEST(journal_a_crashed_commit_that_still_fails_is_not_lost) {
    TempDir t("foreign");
    stdfs::create_directories(t.p / "save.work.4000000000");
    std::ofstream(t.p / "save.work.4000000000" / "a", std::ios::binary) << "a1";
    std::ofstream(t.p / "save.work.4000000000" / "z", std::ios::binary) << "z1";
    block(t.p / "save" / "z");
    std::ofstream(t.p / "save.commit", std::ios::binary) << "W " << (t.p / "save.work.4000000000").string() << "\nR " << (t.p / "save").string()
                                                         << "\nF a\nF z\n";
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(read_all(v, "/a"), std::string("a1"));
    CHECK_EQ(read_all(v, "/z"), std::string("z1"));
    CHECK(put(v, "/a", "a2", false));
    CHECK(v.commit() != 0);
    CHECK(!stdfs::exists(t.p / "save.work.4000000000"));     // replaced by a commit that has its files
    stdfs::remove_all(t.p / "save" / "z");
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(on_disk(t.p / "save" / "a"), std::string("a2"));
    CHECK_EQ(on_disk(t.p / "save" / "z"), std::string("z1"));
}

// A marker that can't be read: its files are kept, and nothing is committed over it.
NXTEST(journal_an_unreadable_marker_keeps_its_files) {
    if (geteuid() == 0) return;
    TempDir t("unreadable");
    stdfs::create_directories(t.p / "save");
    stdfs::create_directories(t.p / "save.work.4000000000");
    std::ofstream(t.p / "save.work.4000000000" / "a", std::ios::binary) << "a1";
    std::ofstream(t.p / "save.commit", std::ios::binary) << "W " << (t.p / "save.work.4000000000").string() << "\nR " << (t.p / "save").string()
                                                         << "\nF a\n";
    stdfs::permissions(t.p / "save.commit", stdfs::perms::none);
    Volume v(t.root("save"), true, false, 0);
    CHECK(stdfs::exists(t.p / "save.work.4000000000" / "a"));
    CHECK(put(v, "/b", "b"));
    CHECK(v.commit() != 0);
    stdfs::permissions(t.p / "save.commit", stdfs::perms::owner_all);
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(read_all(v, "/a"), std::string("a1"));
    CHECK_EQ(on_disk(t.p / "save" / "b"), std::string("b"));
}
#endif

// A file the marker moves that is neither in the work folder nor in the committed one is lost: the marker is not removed as finished.
NXTEST(journal_replay_with_a_missing_file_keeps_the_marker) {
    TempDir t("missingf");
    stdfs::create_directories(t.p / "save");
    stdfs::create_directories(t.p / "save.work.4000000000");   // a process that no longer runs
    std::ofstream(t.p / "save.commit", std::ios::binary) << "W " << (t.p / "save.work.4000000000").string() << "\nR " << (t.p / "save").string()
                                                         << "\nF gone\n";
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK(stdfs::exists(t.p / "save.commit"));
        CHECK(stdfs::exists(t.p / "save.work.4000000000"));     // kept with its marker
    }
}

// The save folder moved after a commit was decided (the per-update layout change renames save to save-131072 with the marker and work
// folder in it): the commit is finished where the folder is now, never in the folder at its old path (by then another update's).
NXTEST(journal_replay_after_the_save_folder_moved) {
    TempDir t("moved");
    const stdfs::path before = t.p / "base", after = t.p / "base-131072";
    {
        Volume v((before / "save").string(), true, false, 0);
        CHECK(put(v, "/f", "old"));
        CHECK_EQ(v.commit(), 0u);
        CHECK(put(v, "/f", "new", false));
        CHECK(put(v, "/g", "G"));
        Volume::set_crash_point_for_tests(1);       // decided (marker renamed), nothing applied
        CHECK(v.commit() != 0);
        Volume::set_crash_point_for_tests(0);
    }
    stdfs::rename(before, after);
    stdfs::create_directories(before / "save");    // the newest update's folder at the old path
    {
        Volume v((after / "save").string(), true, false, 0);
        CHECK_EQ(read_all(v, "/f"), std::string("new"));
        CHECK_EQ(read_all(v, "/g"), std::string("G"));
        CHECK(!stdfs::exists(after / "save.commit"));
    }
    CHECK(!stdfs::exists(before / "save" / "f"));
    CHECK(!stdfs::exists(before / "save" / "g"));
}

// A read-only mount of a save that is also mounted writable reads the committed state and leaves the writable mount's
// uncommitted writes alone (they shared the work folder's name, and the read-only mount removed it).
NXTEST(journal_read_only_mount_keeps_pending_writes) {
    TempDir t("romount");
    Volume w(t.root("save"), true, false, 0);
    CHECK(put(w, "/f", "base"));
    CHECK_EQ(w.commit(), 0u);
    CHECK(put(w, "/f", "pending", false));
    {
        Volume r(t.root("save"), true, true, 0);
        CHECK(r.ok());
        CHECK_EQ(read_all(r, "/f"), std::string("base"));
    }
    CHECK_EQ(read_all(w, "/f"), std::string("pending"));
    CHECK_EQ(w.commit(), 0u);
    std::ifstream in(t.p / "save" / "f", std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK_EQ(s, std::string("pending"));
}

NXTEST(journal_crash_before_decision_changes_nothing) {
    TempDir t("crash0");
    {
        Volume v(t.root("save"), true, false, 0);
        CHECK(put(v, "/f", "base"));
        CHECK_EQ(v.commit(), 0u);
        CHECK(put(v, "/f", "wip", false));
        // process killed with only a half written journal and no marker
        std::ofstream(t.p / ("save.journal." + std::to_string(GetCurrentProcessId()))) << "W x\nR y\nD f\n";
    }
    stdfs::remove(t.p / ("save.journal." + std::to_string(GetCurrentProcessId())));
    Volume v(t.root("save"), true, false, 0);
    CHECK_EQ(read_all(v, "/f"), std::string("base"));
}

NXTEST(journal_dead_process_leftovers_are_discarded) {
    TempDir t("dead");
    stdfs::create_directories(t.p / "save");
    stdfs::create_directories(t.p / "save.work.4000000000");   // a pid that does not run
    std::ofstream(t.p / "save.journal.4000000000") << "junk";
    Volume v(t.root("save"), true, false, 0);
    CHECK(!stdfs::exists(t.p / "save.work.4000000000"));
    CHECK(!stdfs::exists(t.p / "save.journal.4000000000"));
}

NXTEST(journal_space_accounting) {
    TempDir t("space");
    Volume v(t.root("save"), true, false, 1000);
    CHECK_EQ(v.capacity(), 1000u);
    CHECK(put(v, "/f", std::string(300, 'x')));
    CHECK_EQ(v.used_bytes(), 300u);
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(v.used_bytes(), 300u);
    CHECK_EQ(v.delete_file("/f"), 0u);
    CHECK_EQ(v.used_bytes(), 0u);
}

// A folder deleted and a file of the same name made before the commit: the commit deletes the folder first, and later commits work.
NXTEST(journal_file_in_place_of_a_deleted_folder) {
    TempDir t("dirfile");
    {
        Volume v(t.root("s"), true, false, 0);
        CHECK_EQ(v.create_dir("/slot"), 0u);
        CHECK(put(v, "/slot/a", "old"));
        CHECK(put(v, "/other", "stays"));
        CHECK_EQ(v.commit(), 0u);
        CHECK_EQ(v.delete_dir_recursive("/slot"), 0u);
        CHECK(put(v, "/slot", "a file now"));
        CHECK_EQ(read_all(v, "/slot"), std::string("a file now"));
        uint32_t type = 9;
        CHECK_EQ(v.entry_type("/slot/a", &type), rc::kPathNotFound);    // the deleted folder's file does not show below the new one
        CHECK_EQ(v.commit(), 0u);
        CHECK(put(v, "/later", "x"));
        CHECK_EQ(v.commit(), 0u);
    }
    Volume v(t.root("s"), true, false, 0);
    CHECK(names_are(v, "/", {"later", "other", "slot"}));
    CHECK_EQ(read_all(v, "/slot"), std::string("a file now"));
    CHECK_EQ(read_all(v, "/other"), std::string("stays"));
}

// The same, killed after the folder's deletion was applied: the next open finishes it.
NXTEST(journal_crash_after_file_replaced_folder) {
    for (int point = 1; point <= 3; ++point) {
        TempDir t("dirfile2");
        {
            Volume v(t.root("s"), true, false, 0);
            CHECK_EQ(v.create_dir("/slot"), 0u);
            CHECK(put(v, "/slot/a", "old"));
            CHECK_EQ(v.commit(), 0u);
            CHECK_EQ(v.delete_dir_recursive("/slot"), 0u);
            CHECK(put(v, "/slot", "a file now"));
            Volume::set_crash_point_for_tests(point);
            v.commit();
            Volume::set_crash_point_for_tests(0);
        }
        Volume v(t.root("s"), true, false, 0);
        CHECK_EQ(read_all(v, "/slot"), std::string("a file now"));
        CHECK(put(v, "/later", "x"));
        CHECK_EQ(v.commit(), 0u);
    }
}

// A save folder as earlier versions left it, with a decided commit in it: opened, finished, changed and committed as before.
NXTEST(journal_folder_of_an_earlier_version) {
    TempDir t("earlier");
    stdfs::create_directories(t.p / "s" / "dir");
    std::ofstream(t.p / "s" / "keep") << "kept";
    std::ofstream(t.p / "s" / "dir" / "a") << "one";
    std::ofstream(t.p / "s" / "gone") << "gone";
    stdfs::create_directories(t.p / "s.work.999999999" / "dir");
    std::ofstream(t.p / "s.work.999999999" / "dir" / "a") << "two";
    std::ofstream(t.p / "s.commit") << "W " << (t.p / "s.work.999999999").string() << "\nR " << (t.p / "s").string() << "\nD gone\nM dir\nF dir/a\n";
    {
        Volume v(t.root("s"), true, false, 0);
        REQUIRE(v.ok());
        CHECK(names_are(v, "/", {"dir", "keep"}));
        CHECK_EQ(read_all(v, "/dir/a"), std::string("two"));
        CHECK(put(v, "/dir/a", "three", false));
        CHECK_EQ(v.delete_file("/keep"), 0u);
        CHECK_EQ(v.commit(), 0u);
    }
    Volume v(t.root("s"), true, false, 0);
    CHECK(names_are(v, "/", {"dir"}));
    CHECK_EQ(read_all(v, "/dir/a"), std::string("three"));
}

#ifndef _WIN32
// A copy that stops half way (here the file size limit, as a full disk would) leaves the committed file as it is, now and at the next commit.
NXTEST(journal_half_a_copy_is_not_kept) {
    TempDir t("half");
    const std::string whole(200000, 'w');
    {
        Volume v(t.root("s"), true, false, 0);
        CHECK(put(v, "/f", whole));
        CHECK_EQ(v.commit(), 0u);
        rlimit old{};
        REQUIRE(getrlimit(RLIMIT_FSIZE, &old) == 0);
        const auto handler = std::signal(SIGXFSZ, SIG_IGN);
        rlimit small = old;
        small.rlim_cur = 100000;
        REQUIRE(setrlimit(RLIMIT_FSIZE, &small) == 0);
        std::shared_ptr<VFile> f;
        const uint32_t r = v.open_file("/f", kModeWrite, &f);
        setrlimit(RLIMIT_FSIZE, &old);
        std::signal(SIGXFSZ, handler);
        CHECK(r != 0u);
        CHECK_EQ(read_all(v, "/f"), whole);
        CHECK(put(v, "/g", "x"));
        CHECK_EQ(v.commit(), 0u);
    }
    Volume v(t.root("s"), true, false, 0);
    CHECK_EQ(read_all(v, "/f"), whole);
    CHECK_EQ(read_all(v, "/g"), std::string("x"));
}

// A write the disk refused, and a game that does not look: the commit must not put the torn file over the good one.
NXTEST(journal_torn_write_is_not_committed) {
    TempDir t("torn");
    const std::string whole(200000, 'w'), changed(200000, 'c');
    Volume v(t.root("s"), true, false, 0);
    CHECK(put(v, "/f", whole));
    CHECK(put(v, "/other", "1"));
    CHECK_EQ(v.commit(), 0u);
    rlimit old{};
    REQUIRE(getrlimit(RLIMIT_FSIZE, &old) == 0);
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    rlimit small = old;
    small.rlim_cur = 100000;
    CHECK_EQ(v.delete_file("/f"), 0u);
    CHECK_EQ(v.create_file("/f", 0), 0u);
    std::shared_ptr<VFile> f;
    REQUIRE(v.open_file("/f", kModeWrite | kModeAppend, &f) == 0);
    REQUIRE(setrlimit(RLIMIT_FSIZE, &small) == 0);
    const uint32_t r = f->write(0, changed.data(), changed.size());
    setrlimit(RLIMIT_FSIZE, &old);
    std::signal(SIGXFSZ, handler);
    CHECK(r != 0u);
    CHECK(put(v, "/new", "2"));
    CHECK_EQ(v.commit(), r);                                     // refused as a whole, with the write's own result
    {
        Volume seen(t.root("s"), true, true, 0);
        CHECK_EQ(read_all(seen, "/f"), whole);
        std::shared_ptr<VFile> none;
        CHECK(seen.open_file("/new", kModeRead, &none) != 0u);
    }
    CHECK_EQ(f->write(100000, changed.data() + 100000, 50000), 0u);
    CHECK_EQ(v.commit(), r);                                     // half of the missing part is not enough
    CHECK_EQ(f->write(150000, changed.data() + 150000, 50000), 0u);
    f.reset();
    CHECK_EQ(v.commit(), 0u);
    Volume seen(t.root("s"), true, true, 0);
    CHECK_EQ(read_all(seen, "/f"), changed);
    CHECK_EQ(read_all(seen, "/new"), std::string("2"));
}

// A handle left open over a commit writes to the committed file. What fails there says nothing about the next commit.
NXTEST(journal_an_old_handle_does_not_hold_up_the_next_commit) {
    TempDir t("oldhandle");
    const std::string big(200000, 'b');
    Volume v(t.root("s"), true, false, 0);
    CHECK_EQ(v.create_file("/f", 0), 0u);
    std::shared_ptr<VFile> old_handle;
    REQUIRE(v.open_file("/f", kModeWrite | kModeAppend, &old_handle) == 0);
    CHECK_EQ(old_handle->write(0, "first", 5), 0u);
    CHECK_EQ(v.commit(), 0u);
    CHECK(put(v, "/f", "second", false));
    rlimit old{};
    REQUIRE(getrlimit(RLIMIT_FSIZE, &old) == 0);
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    rlimit small = old;
    small.rlim_cur = 100000;
    REQUIRE(setrlimit(RLIMIT_FSIZE, &small) == 0);
    const uint32_t r = old_handle->write(0, big.data(), big.size());
    setrlimit(RLIMIT_FSIZE, &old);
    std::signal(SIGXFSZ, handler);
    CHECK(r != 0u);
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(read_all(v, "/f"), std::string("second"));
    Volume seen(t.root("s"), true, true, 0);
    CHECK_EQ(read_all(seen, "/f"), std::string("second"));
}

// The missing part of a file is made good by the file's open handle after a rename, or left out by a smaller size; a write to a deleted file
// does nothing for the new one of its name.
NXTEST(journal_torn_file_is_made_good) {
    TempDir t("torn3");
    Volume v(t.root("s"), true, false, 0);
    const std::string data(200000, 'x');
    const auto torn = [&](const char* path) {
        std::shared_ptr<VFile> f;
        CHECK_EQ(v.create_file(path, 0), 0u);
        CHECK_EQ(v.open_file(path, kModeWrite | kModeAppend, &f), 0u);
        rlimit old{};
        getrlimit(RLIMIT_FSIZE, &old);
        const auto handler = std::signal(SIGXFSZ, SIG_IGN);
        rlimit small = old;
        small.rlim_cur = 100000;
        setrlimit(RLIMIT_FSIZE, &small);
        CHECK(f->write(0, data.data(), data.size()) != 0u);
        setrlimit(RLIMIT_FSIZE, &old);
        std::signal(SIGXFSZ, handler);
        return f;
    };
    auto f = torn("/a");
    CHECK_EQ(v.rename_file("/a", "/b"), 0u);
    CHECK(v.commit() != 0u);
    CHECK_EQ(f->write(100000, data.data() + 100000, 100000), 0u);
    CHECK_EQ(v.commit(), 0u);
    f = torn("/c");
    CHECK_EQ(f->set_size(150000), 0u);
    CHECK(v.commit() != 0u);
    CHECK_EQ(f->set_size(100000), 0u);
    CHECK_EQ(v.commit(), 0u);
    auto gone = torn("/d");
    CHECK_EQ(v.delete_file("/d"), 0u);
    f = torn("/d");
    CHECK_EQ(gone->write(0, data.data(), data.size()), 0u);
    CHECK(v.commit() != 0u);
}

NXTEST(journal_torn_file_that_is_deleted_or_renamed) {
    TempDir t("torn2");
    Volume v(t.root("s"), true, false, 0);
    const std::string data(200000, 'x');
    const auto tear = [&](const char* path) {
        std::shared_ptr<VFile> f;
        CHECK_EQ(v.create_file(path, 0), 0u);
        REQUIRE(v.open_file(path, kModeWrite | kModeAppend, &f) == 0);
        rlimit old{};
        REQUIRE(getrlimit(RLIMIT_FSIZE, &old) == 0);
        const auto handler = std::signal(SIGXFSZ, SIG_IGN);
        rlimit small = old;
        small.rlim_cur = 100000;
        setrlimit(RLIMIT_FSIZE, &small);
        CHECK(f->write(0, data.data(), data.size()) != 0u);
        CHECK(f->set_size(150000) != 0u);
        setrlimit(RLIMIT_FSIZE, &old);
        std::signal(SIGXFSZ, handler);
    };
    CHECK_EQ(v.create_dir("/d"), 0u);
    tear("/d/a");
    CHECK_EQ(v.rename_file("/d/a", "/d/b"), 0u);
    CHECK(v.commit() != 0u);
    CHECK_EQ(v.rename_dir("/d", "/e"), 0u);
    CHECK(v.commit() != 0u);
    CHECK_EQ(v.delete_file("/e/b"), 0u);
    CHECK_EQ(v.commit(), 0u);
    tear("/e/c");
    CHECK(v.commit() != 0u);
    CHECK_EQ(v.delete_dir_recursive("/e"), 0u);
    CHECK_EQ(v.commit(), 0u);
}

// A folder that can't be read is not taken for an empty one: deleting or renaming it fails and nothing of it is lost at the commit.
NXTEST(journal_unreadable_folder_is_not_empty) {
    if (geteuid() == 0) return;     // root reads everything
    TempDir t("unread");
    Volume v(t.root("s"), true, false, 0);
    CHECK_EQ(v.create_dir("/d"), 0u);
    CHECK(put(v, "/d/a", "data"));
    CHECK_EQ(v.commit(), 0u);
    stdfs::permissions(t.p / "s" / "d", stdfs::perms::none);
    std::vector<DirItem> items;
    CHECK_EQ(v.list_dir("/d", &items), 0u);     // a listing for the game still answers
    CHECK(v.delete_dir("/d") != 0u);
    CHECK(v.rename_dir("/d", "/e") != 0u);
    stdfs::permissions(t.p / "s" / "d", stdfs::perms::owner_all);
    CHECK_EQ(v.commit(), 0u);
    CHECK_EQ(read_all(v, "/d/a"), std::string("data"));
}

// A delete that did not happen says so, and works once it can.
NXTEST(journal_failed_staged_delete_is_reported) {
    if (geteuid() == 0) return;
    TempDir t("nodel");
    Volume v(t.root("s"), true, false, 0);
    CHECK_EQ(v.create_dir("/d"), 0u);
    CHECK_EQ(v.create_dir("/d/sub"), 0u);
    CHECK(put(v, "/d/a", "data"));
    const stdfs::path held = t.p / ("s.work." + std::to_string(GetCurrentProcessId())) / "d";
    REQUIRE(stdfs::is_directory(held));
    stdfs::permissions(held, stdfs::perms::owner_read | stdfs::perms::owner_exec);
    CHECK(v.delete_file("/d/a") != 0u);
    CHECK(v.delete_dir("/d/sub") != 0u);
    CHECK(v.delete_dir_recursive("/d/sub") != 0u);
    stdfs::permissions(held, stdfs::perms::owner_all);
    CHECK_EQ(v.delete_file("/d/a"), 0u);
    CHECK_EQ(v.delete_dir("/d/sub"), 0u);
    CHECK_EQ(v.delete_file("/d/a"), rc::kPathNotFound);
}
#endif
