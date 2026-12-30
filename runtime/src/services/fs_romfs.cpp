// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from yuzu src/core/file_sys/fsmitm_romfsbuild.cpp (GPL-2.0-or-later; the table layout, entry sizes, the name hash and the
// bucket count rule) and ScarletNX src/nx/hle/filesystem/fs.c (GPL-3.0-or-later; the same rules, with unsigned name bytes).
// The image is laid out in memory: the header, the four tables and a map of segments. File data is read from the host files on demand.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "fs_romfs.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "nxrt/win_compat.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/game.h"
#include "nxrt/host_path.h"
#include "nxrt/log.h"
#include "nxrt/nup.h"
#include "nxrt/romfs.h"
#include "nxrt/write_watch.h"

namespace nxrt::romfs {
namespace {
std::vector<AddOn>& add_ons() { static std::vector<AddOn> v; return v; }
}  // namespace

void install(AddOn fn) {
    if (fn && std::find(add_ons().begin(), add_ons().end(), fn) == add_ons().end()) add_ons().push_back(fn);
}

bool to_utf8(const std::wstring& w, std::string& out) {
    out.clear();
    if (w.empty()) return true;
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return false;
    out.resize(static_cast<size_t>(n));
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr) == n;
}

bool to_wide(const std::string& s, std::wstring& out) {
    out.clear();
    if (s.empty()) return false;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return false;
    out.resize(static_cast<size_t>(n));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), out.data(), n) == n;
}

// Host paths that may exceed MAX_PATH get the extended-length prefix. The input must already use backslashes.
#ifdef _WIN32
std::wstring long_path(std::wstring p) {
    constexpr size_t kLongPath = 240;           // host paths this long or longer get the \\?\ prefix
    std::replace(p.begin(), p.end(), L'/', L'\\');
    if (p.size() < kLongPath || p.compare(0, 4, L"\\\\?\\") == 0) return p;
    if (p.compare(0, 2, L"\\\\") == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    return L"\\\\?\\" + p;
}
#else
// Linux has no MAX_PATH and no \\?\ syntax: a rewritten path would open a file whose name contains backslashes.
std::wstring long_path(std::wstring p) { return p; }
#endif

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> config_name_list(const char* key) {
    std::vector<std::string> out;
    const std::string s = config_get_str("mods", key, "");
    size_t i = 0;
    while (i < s.size()) {
        const size_t comma = s.find(',', i);
        const size_t end = comma == std::string::npos ? s.size() : comma;
        const std::string item = s.substr(i, end - i);
        const size_t a = item.find_first_not_of(" \t");
        const size_t b = item.find_last_not_of(" \t");
        if (a != std::string::npos) out.push_back(item.substr(a, b - a + 1));
        i = end + 1;
    }
    return out;
}

Node* find_kid(Node& dir, const std::string& name) {
    for (Node& k : dir.kids)
        if (k.name == name) return &k;
    return nullptr;
}

// The entry a mod's file or folder of this name stands for: the one of that name, else the only one that differs in upper and lower case
// (mods are made on systems that do not tell them apart). The game asks for its own spelling, so a second entry would never be read.
Node* find_kid_any_case(Node& dir, const std::string& name) {
    if (Node* k = find_kid(dir, name)) return k;
    const std::string want = lower_ascii(name);
    Node* hit = nullptr;
    for (Node& k : dir.kids)
        if (k.name.size() == name.size() && lower_ascii(k.name) == want) {
            if (hit) return nullptr;
            hit = &k;
        }
    return hit;
}

bool read_whole_host_file(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > (128ll << 20)) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t pos = 0;
    while (pos < out.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - pos, 1u << 24));
        DWORD got = 0;
        if (!ReadFile(h, out.data() + pos, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            return false;
        }
        pos += got;
    }
    CloseHandle(h);
    return true;
}

std::shared_ptr<const HostFile> HostFile::open(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
        CloseHandle(h);
        return nullptr;
    }
    auto f = std::make_shared<HostFile>();
    f->handle_ = h;
    f->size_ = static_cast<uint64_t>(sz.QuadPart);
    return f;
}

HostFile::~HostFile() {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
}

// Positioned reads (OVERLAPPED offset), so concurrent readers of one handle need no seek lock.
bool HostFile::read(uint64_t ofs, void* dst, uint64_t n) const {
    uint8_t* out = static_cast<uint8_t*>(dst);
    const mem::ww::OsWriteScope ws(out, n);   // ReadFile fails on a page the write tracker made read-only
    while (n > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(n, 1ull << 30));
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(ofs & 0xFFFFFFFFull);
        ov.OffsetHigh = static_cast<DWORD>(ofs >> 32);
        DWORD got = 0;
        // A short read means the file shrank since it was opened: an error, not zeros.
        if (!ReadFile(static_cast<HANDLE>(handle_), out, chunk, &got, &ov) || got != chunk) return false;
        out += chunk;
        ofs += chunk;
        n -= chunk;
    }
    return true;
}

bool Bytes::read(uint64_t offset, void* dst, uint64_t len) const {
    if (offset > data_.size() || len > data_.size() - offset) return false;
    std::memcpy(dst, data_.data() + offset, len);
    return true;
}

}  // namespace nxrt::romfs

namespace nxrt::services::fs {
namespace {

using romfs::config_name_list;
using romfs::find_kid;
using romfs::find_kid_any_case;
using romfs::HostFile;
using romfs::long_path;
using romfs::lower_ascii;
using romfs::Node;
using romfs::to_utf8;
using romfs::to_wide;

constexpr uint32_t kNone = 0xFFFFFFFFu;     // "no entry" in every link field
constexpr uint64_t kHeaderSize = 0x50;      // ten u64 fields
constexpr uint64_t kPartitionOfs = 0x200;   // file data starts here; the header is padded to it
constexpr uint64_t kDataAlign = 0x10;       // each file starts at a multiple of this, counted from the partition start
constexpr uint64_t kDirFixed = 0x18;        // directory entry without its name
constexpr uint64_t kFileFixed = 0x20;       // file entry without its name
constexpr size_t kMaxName = 255;            // bytes of UTF-8 in one name
constexpr size_t kMaxPath = 0x300;          // SDK FS_MAX_PATH (0x301 with the terminator); the path counts its leading '/'
constexpr size_t kOpenFiles = 256;          // host files kept open by the cache (a Linux process has 1024 by default)

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
uint64_t pad4(size_t n) { return align_up(n, 4); }

void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
void put64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

// Bucket hash of an entry named `name` under the directory entry at table offset `parent`. The name bytes count unsigned, as the
// console's char does (yuzu's signed char on x86 differs for non-ASCII names only).
uint32_t name_hash(uint32_t parent, const std::string& name) {
    uint32_t h = parent ^ 123456789u;
    for (unsigned char c : name) {
        h = (h >> 5) | (h << 27);
        h ^= c;
    }
    return h;
}

// Bucket count for n entries: 3 for fewer than 3, n|1 below 19, else the first number from n that no prime up to 17 divides.
uint64_t bucket_count(uint64_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    uint64_t c = n;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 || c % 11 == 0 || c % 13 == 0 || c % 17 == 0) c++;
    return c;
}

std::string shown(const Node& n) { return n.path.empty() ? std::string("/") : n.path; }

// ---- mods: a layered romfs (M1) -----------------------------------------------------------------------------------
// A mod is a folder whose romfs tree is laid over the game's romfs by the same path. The image the game parses is one
// tree either way, so the game cannot tell a modded file from a vanilla one, and no lookup happens at run time: the
// overlay is folded into the tables this file builds (the emulator LayeredFS arrangement).
//
// [mods] order names mods from highest priority to lowest, anything unnamed follows alphabetically, and [mods]
// disabled lists folders that are not loaded. Applying from the lowest to the highest lets the last writer win, which
// is the rule docs/MODS.md states.

struct ModStats {
    std::string name;
    uint32_t files = 0, replaced = 0, added = 0;
};

bool list_has(const std::vector<std::string>& list, const std::string& name) {
    return std::find(list.begin(), list.end(), name) != list.end();
}

// Validate a relative subdirectory path from mods/.mod_layers.tsv (no traversal, drive, or absolute prefix).
bool is_safe_layer_rel(const std::string& rel) {
    if (rel.empty() || rel.front() == '/' || rel.front() == '\\') return false;
    if (rel.find(':') != std::string::npos || rel.find('\0') != std::string::npos) return false;
    size_t i = 0;
    while (i < rel.size()) {
        const size_t sep = rel.find_first_of("/\\", i);
        const size_t end = sep == std::string::npos ? rel.size() : sep;
        const std::string part = rel.substr(i, end - i);
        if (part.empty() || part == "." || part == "..") return false;
        if (sep == std::string::npos) break;
        i = sep + 1;
    }
    return true;
}

// Reads mods/.mod_layers.tsv (<mod_name>\t<rel_subdir> lines) written by the launcher for mod.json option layers.
std::map<std::string, std::vector<std::string>> read_mod_layers(const std::filesystem::path& mods_dir) {
    std::map<std::string, std::vector<std::string>> out;
    std::error_code ec;
    const std::filesystem::path p = mods_dir / ".mod_layers.tsv";
    if (!std::filesystem::is_regular_file(p, ec)) return out;
    std::ifstream in(std::filesystem::path(long_path(p.wstring())), std::ios::binary);
    if (!in) return out;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab == 0) continue;
        const std::string mod_name = line.substr(0, tab);
        const std::string rel = line.substr(tab + 1);
        if (!is_safe_layer_rel(rel)) {
            NXLOG_W("mods", "mods: ignoring unsafe option layer path %s for %s", rel.c_str(), mod_name.c_str());
            continue;
        }
        out[mod_name].push_back(rel);
    }
    return out;
}

// The program id a mod's emulator layout is filed under. 0 means nobody said, and then no id-specific layout is accepted: better to skip a
// mod than to serve another game's files.
uint64_t mod_app_id() {
    for (const char* section : {"process", "title"})        // [title] is the older key
        if (config_has(section, "program_id")) return static_cast<uint64_t>(config_get_int(section, "program_id", 0));
    return game::info().program_id;
}

// A title id of this game: the program itself, its update or an add-on content (they differ in the low 16 bits), or the same of another
// edition of it the port names (game::Info::other_editions).
bool is_this_games_id(const std::string& hex) {
    const uint64_t id = std::strtoull(hex.c_str(), nullptr, 16) >> 16;
    if (const uint64_t app = mod_app_id(); app != 0 && id == app >> 16) return true;
    const game::Info& g = game::info();
    for (unsigned i = 0; i < g.other_edition_count; i++)
        if (id == g.other_editions[i] >> 16) return true;
    return false;
}

std::string hex16(uint64_t id) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(id));
    return std::string(b);
}

// Where a mod keeps its files, in the order docs/MODS.md lists the layouts:
//   <mod>\romfs
//   <mod>\atmosphere\contents\<app-id>\romfs
//   <mod>\contents\<app-id>\romfs
//   <mod>\<app-id>\romfs
// Under contents the id of an update, an add-on content or another edition of the game does as well, and so does any id that is the
// only one there.
bool is_hex16(const std::string& s) {
    if (s.size() != 16) return false;
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) return false;
    }
    return true;
}

std::filesystem::path mod_romfs_root(const std::filesystem::path& mod) {
    std::error_code ec;
    auto dir = [&ec](const std::filesystem::path& asked) {
        const std::filesystem::path p = host_path_any_case(asked);
        return std::filesystem::is_directory(p, ec) ? p : std::filesystem::path();
    };
    if (std::filesystem::path plain = dir(mod / "romfs"); !plain.empty()) return plain;
    const uint64_t app = mod_app_id();
    if (app != 0) {
        const std::string id = hex16(app);
        for (const char* base : {"atmosphere/contents", "contents"}) {
            if (std::filesystem::path q = dir(mod / base / id / "romfs"); !q.empty()) return q;
        }
        if (std::filesystem::path q = dir(mod / id / "romfs"); !q.empty()) return q;
    }
    for (const char* base : {"atmosphere/contents", "contents"}) {
        const std::filesystem::path root = host_path_any_case(mod / base);
        if (!std::filesystem::is_directory(root, ec)) continue;
        std::filesystem::path own_hit;
        std::vector<std::filesystem::path> any_hits;
        for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            std::string tid;
            if (!to_utf8(it->path().filename().wstring(), tid) || !is_hex16(tid)) continue;
            const std::filesystem::path cand = dir(it->path() / "romfs");
            if (cand.empty()) continue;
            if (own_hit.empty() && is_this_games_id(tid)) own_hit = cand;
            any_hits.push_back(cand);
        }
        if (!own_hit.empty()) return own_hit;
        if (any_hits.size() == 1) return any_hits[0];
    }
    return {};
}

// Lays one mod's tree over dir. A file the game already has replaces it; a file it does not have is added - mods may
// ship new assets, and tools/mods/mod_check.py is where a wrong game version is diagnosed.
void overlay_dir(Node& dir, const std::filesystem::path& host, ModStats& st,
                 std::map<std::string, romfs::ModFile>& supplied) {
    std::error_code ec;
    std::filesystem::directory_iterator it(host, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::string name;
        if (!to_utf8(it->path().filename().wstring(), name) || name.empty()) {
            NXLOG_W("mods", "mod %s: cannot use a file name under %s", st.name.c_str(), shown(dir).c_str());
            continue;
        }
        const std::filesystem::file_status stat = it->symlink_status(ec);
        if (ec || std::filesystem::is_symlink(stat)) {
            NXLOG_W("mods", "mod %s: skipping %s (a symbolic link or unreadable)", st.name.c_str(), (dir.path + "/" + name).c_str());
            continue;
        }
        Node* kid = find_kid_any_case(dir, name);
        if (kid) name = kid->name;
        if (std::filesystem::is_directory(stat)) {
            if (kid && !kid->is_dir) {
                NXLOG_W("mods", "mod %s: %s is a file in the game and a folder in the mod: skipped", st.name.c_str(),
                        (dir.path + "/" + name).c_str());
                continue;
            }
            if (!kid) {
                Node k;
                k.name = name;
                k.path = dir.path + "/" + name;
                k.is_dir = true;
                k.host = long_path(it->path().wstring());
                dir.kids.push_back(std::move(k));
                kid = &dir.kids.back();
            }
            overlay_dir(*kid, it->path(), st, supplied);
            continue;
        }
        if (!std::filesystem::is_regular_file(stat)) continue;
        if (kid && kid->is_dir) {
            NXLOG_W("mods", "mod %s: %s is a folder in the game and a file in the mod: skipped", st.name.c_str(),
                    (dir.path + "/" + name).c_str());
            continue;
        }
        const uint64_t size = it->file_size(ec);
        if (ec) {
            NXLOG_W("mods", "mod %s: cannot read the size of %s", st.name.c_str(), (dir.path + "/" + name).c_str());
            continue;
        }
        const std::wstring wfile = long_path(it->path().wstring());
        const std::string full_rel = dir.path + "/" + name;
        supplied[lower_ascii(full_rel.substr(1))] = romfs::ModFile{wfile, size, st.name};
        if (kid) {
            kid->host = wfile;
            kid->size = size;
            kid->src = 0;   // the mod file starts at 0: src is the extent inside a .nup, and mods never apply to one
            st.replaced++;
        } else {
            Node k;
            k.name = name;
            k.path = full_rel;
            k.host = wfile;
            k.size = size;
            dir.kids.push_back(std::move(k));
            st.added++;
        }
        st.files++;
    }
    if (ec) NXLOG_W("mods", "mod %s: cannot read %s", st.name.c_str(), host.string().c_str());
}

// Applies the mods of [fs] mods, if the folder exists. Never fails the build: a broken mod loses its own files, not
// the game.
void apply_mods(romfs::Build& out) {
    Node& root = out.root;
    // Every RomFS image is built here, the add-on packs included. A mod lays files over the *game's* romfs; overlaying
    // a pack's image as well would put the same file in seven storages and report it as 'added' six times.
    {
        std::error_code e;
        const std::filesystem::path want = std::filesystem::absolute(
            std::filesystem::path(host_path_any_case(config_get_str("fs", "romfs", "game/romfs"))), e);
        if (e || !std::filesystem::exists(want, e)) return;
        if (!std::filesystem::equivalent(want, out.game, e) || e) return;
        out.is_game = true;
    }
    const std::string dir_s = config_get_str("fs", "mods", "mods");
    if (dir_s.empty()) return;
    const std::filesystem::path dir(dir_s);
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        NXLOG_I("mods", "mods: no folder at %s", dir_s.c_str());
        return;
    }
    std::vector<std::string> present;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name;
        if (!to_utf8(it->path().filename().wstring(), name)) continue;
        if (name.empty() || name[0] == '.') continue;  // skip launcher side-files (.mod_layers.tsv, etc.)
        if (std::filesystem::is_directory(it->symlink_status(ec))) present.push_back(name);
    }
    if (present.empty()) {
        NXLOG_I("mods", "mods: %s is empty", dir_s.c_str());
        return;
    }
    std::sort(present.begin(), present.end());
    const std::vector<std::string> order = config_name_list("order");
    const std::vector<std::string> disabled = config_name_list("disabled");
    const std::vector<std::string> pending_rebuild = config_name_list("pending_rebuild");
    const std::map<std::string, std::vector<std::string>> extra_layers = read_mod_layers(dir);

    std::vector<std::string> seq;
    for (const std::string& n : order)
        if (std::find(present.begin(), present.end(), n) != present.end()) seq.push_back(n);
    for (const std::string& n : present)
        if (!list_has(seq, n)) seq.push_back(n);
    std::reverse(seq.begin(), seq.end());   // lowest priority first: the last writer wins

    uint32_t applied = 0, off = 0;
    for (const std::string& name : seq) {
        if (list_has(disabled, name)) {
            NXLOG_I("mods", "mods: %s: disabled", name.c_str());
            off++;
            continue;
        }
        if (list_has(pending_rebuild, name)) {
            NXLOG_W("mods", "mods: %s held off until Set up rebuilds code patches", name.c_str());
            off++;
            continue;
        }
        const std::filesystem::path mod_dir = dir / name;
        const std::filesystem::path r = mod_romfs_root(mod_dir);
        ModStats st;
        st.name = name;
        romfs::Mod mod{name, mod_dir, r, {}};
        if (!r.empty()) {
            overlay_dir(root, r, st, out.files);
        }
        // M4 optional mod.json option sub-layers (mods/.mod_layers.tsv): applied after base romfs in declared order.
        auto lit = extra_layers.find(name);
        if (lit != extra_layers.end()) {
            for (const std::string& rel : lit->second) {
                std::error_code lec;
                const std::filesystem::path opt_dir = host_path_any_case(mod_dir / std::filesystem::path(rel));
                const std::filesystem::file_status fst = std::filesystem::symlink_status(opt_dir, lec);
                if (lec || std::filesystem::is_symlink(fst) || !std::filesystem::is_directory(fst)) {
                    NXLOG_W("mods", "mods: %s: option layer %s missing or invalid: skipped", name.c_str(), rel.c_str());
                    continue;
                }
                const std::filesystem::path inner = host_path_any_case(opt_dir / "romfs");
                const std::filesystem::path use_dir = std::filesystem::is_directory(inner, lec) ? inner : opt_dir;
                overlay_dir(root, use_dir, st, out.files);
                mod.layers.push_back(opt_dir);
            }
        }
        if (r.empty() && lit == extra_layers.end()) {
            NXLOG_W("mods", "mods: %s has no romfs folder: skipped", name.c_str());
            continue;
        }
        NXLOG_I("mods", "mods: %s: %u file(s), %u replaced, %u added", name.c_str(), st.files, st.replaced, st.added);
        out.mods.push_back(std::move(mod));
        applied++;
    }
    NXLOG_I("mods", "mods: %u enabled, %u disabled, %u named in [mods] order", applied, off, static_cast<uint32_t>(order.size()));
}


// Fills dir.kids from the host folder dir.host, recursively. False with msg set at the first entry that cannot be described.
bool scan(Node& dir, std::string& msg) {
    std::error_code ec;
    std::filesystem::directory_iterator it(std::filesystem::path(dir.host), ec);
    if (ec) {
        msg = "cannot read folder " + shown(dir);
        return false;
    }
    const std::filesystem::directory_iterator end;
    for (;;) {
        if (ec) {
            msg = "cannot read folder " + shown(dir);
            return false;
        }
        if (it == end) break;
        const std::filesystem::directory_entry& e = *it;
        std::string name;
        if (!to_utf8(e.path().filename().wstring(), name) || name.empty() || name.size() > kMaxName) {
            msg = "name cannot be stored in a RomFS (1 to 255 bytes of UTF-8): " + shown(dir) + "/" + name;
            return false;
        }
        Node k;
        k.name = name;
        k.path = dir.path + "/" + name;
        if (k.path.size() > kMaxPath) {
            msg = "path too long for a RomFS (0x300 bytes): " + k.path;
            return false;
        }
        k.host = long_path(e.path().wstring());
        std::error_code sec;
        const std::filesystem::file_status st = e.symlink_status(sec);
        if (sec) {
            msg = "cannot stat " + k.path;
            return false;
        }
        if (std::filesystem::is_symlink(st)) {
            msg = "symbolic link cannot be described: " + k.path;
            return false;
        }
        if (std::filesystem::is_directory(st)) {
            k.is_dir = true;
            if (!scan(k, msg)) return false;
        } else if (std::filesystem::is_regular_file(st)) {
            k.size = e.file_size(sec);
            if (sec) {
                msg = "cannot read the size of " + k.path;
                return false;
            }
        } else {
            msg = "not a file or folder: " + k.path;
            return false;
        }
        dir.kids.push_back(std::move(k));
        it.increment(ec);
    }
    // std::string's operator< compares unsigned char values, which is the byte order the RomFS hash tables expect.
    std::sort(dir.kids.begin(), dir.kids.end(), [](const Node& a, const Node& b) { return a.name < b.name; });
    return true;
}

void sort_tree(Node& d) {
    std::sort(d.kids.begin(), d.kids.end(), [](const Node& a, const Node& b) { return a.name < b.name; });
    for (Node& k : d.kids)
        if (k.is_dir) sort_tree(k);
}

// Fills root from the RomFS of a .nup package: every file is a range of the package file.
bool scan_nup(const std::string& nup_path, Node& root, std::string& msg) {
    nup::Content c;
    if (!nup::open(nup_path, c, &msg)) return false;
    if (c.romfs.empty()) {
        msg = nup_path + " has no RomFS";
        return false;
    }
    for (const nup::File& f : c.romfs) {
        Node* d = &root;
        size_t at = 0;
        for (size_t slash; (slash = f.path.find('/', at)) != std::string::npos; at = slash + 1) {
            const std::string name = f.path.substr(at, slash - at);
            auto it = std::find_if(d->kids.begin(), d->kids.end(), [&](const Node& k) { return k.is_dir && k.name == name; });
            if (it == d->kids.end()) {
                Node k;
                k.is_dir = true;
                k.name = name;
                k.path = d->path + "/" + name;
                d->kids.push_back(std::move(k));
                it = d->kids.end() - 1;
            }
            d = &*it;
        }
        Node k;
        k.name = f.path.substr(at);
        k.path = "/" + f.path;
        k.host = root.host;
        k.size = f.size;
        k.src = f.offset;
        if (k.name.size() > kMaxName || k.path.size() > kMaxPath) {
            msg = "name or path too long for a RomFS: " + k.path;
            return false;
        }
        d->kids.push_back(std::move(k));
    }
    sort_tree(root);
    return true;
}

void flatten(Node& n, std::vector<Node*>& dirs, std::vector<Node*>& files) {
    for (Node& k : n.kids) {
        if (k.is_dir) {
            dirs.push_back(&k);
            flatten(k, dirs, files);
        } else {
            files.push_back(&k);
        }
    }
}

struct Segment {
    enum class Kind : uint8_t { kHeader, kTables, kZero, kFile, kSource };
    uint64_t off = 0;            // image offset
    uint64_t len = 0;
    Kind kind = Kind::kZero;
    uint64_t src = 0;            // kHeader/kTables: offset in the buffer; kFile: offset in the host file
    uint32_t file = 0;           // kFile/kSource: index into Layout::files
};

struct FileRec {
    std::wstring host;
    uint64_t size = 0;
    uint64_t image_off = 0;
    uint64_t src = 0;            // offset of the data in the host file
    std::string path;            // path inside the image ("/a/b.bin"), for the first-read note
    std::shared_ptr<const romfs::Source> source;    // supplies the bytes instead of the host file (an add-on's)
};

// Everything build() produces. Replaced as a whole.
struct Layout {
    bool built = false;
    uint64_t size = 0;
    RomfsImage::Stats stats;
    std::array<uint8_t, kHeaderSize> header{};
    std::vector<uint8_t> tables;        // dir hash, dir table, file hash, file table, in that order from dir_hash_table_ofs
    std::vector<Segment> segs;          // contiguous, covering [0, size)
    std::vector<FileRec> files;         // in data order
    std::map<std::string, uint32_t> by_path;
};

bool lay_out(Node& root, Layout& L, std::string* err);

// Lays out the host folder: entries sorted by full path in each table, file data in that order, 16-byte aligned.
bool make_layout(const std::string& host_dir, Layout& L, std::string* err) {
    std::string msg;
    std::wstring wdir;
    const bool packaged = nup::is_nup(host_dir);
    if (!to_wide(host_dir, wdir)) {
        if (err) *err = "host folder name is empty or not valid UTF-8";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(std::filesystem::path(wdir), ec);
    if (ec || (!packaged && !std::filesystem::is_directory(abs, ec))) {
        if (err) *err = "not a folder: " + host_dir;
        return false;
    }
    Node root;
    root.is_dir = true;
    root.host = long_path(abs.wstring());
    if (!(packaged ? scan_nup(host_dir, root, msg) : scan(root, msg))) {
        if (err) *err = msg;
        return false;
    }

    // The overlay is folded in here, before the tables are laid out: one image, no lookup at run time. A .nup serves
    // its own romfs, so mods only apply to the folder route.
    if (packaged) NXLOG_I("mods", "mods: not applied - the romfs comes from a package");
    else {
        romfs::Build b{root, abs, false, {}, {}};
        apply_mods(b);
        for (const romfs::AddOn add_on : romfs::add_ons()) add_on(b);
        if (!b.mods.empty() || !romfs::add_ons().empty()) sort_tree(root);
    }
    return lay_out(root, L, err);
}

// The image of a tree whose names are sorted.
bool lay_out(Node& root, Layout& L, std::string* err) {
    std::vector<Node*> dirs{&root}, files;
    flatten(root, dirs, files);
    auto by_path = [](const Node* a, const Node* b) { return a->path < b->path; };
    std::sort(dirs.begin(), dirs.end(), by_path);
    std::sort(files.begin(), files.end(), by_path);

    // Entry offsets in the two tables (root first: its path is empty).
    uint64_t dir_bytes = 0, file_bytes = 0;
    for (Node* d : dirs) {
        d->entry = static_cast<uint32_t>(dir_bytes);
        dir_bytes += kDirFixed + pad4(d->name.size());
    }
    for (Node* f : files) {
        f->entry = static_cast<uint32_t>(file_bytes);
        file_bytes += kFileFixed + pad4(f->name.size());
    }
    if (dir_bytes >= 0xFFFFFFF0ull || file_bytes >= 0xFFFFFFF0ull) {
        if (err) *err = "too many entries for a RomFS";
        return false;
    }

    // File data: each file at a multiple of 16 from the partition start.
    uint64_t part = 0;
    for (Node* f : files) {
        part = align_up(part, kDataAlign);
        f->data = part;
        part += f->size;
    }

    // Links: each directory's children in name order, as chains of sibling entries.
    for (Node* d : dirs) {
        std::vector<Node*> sub, fil;
        for (Node& k : d->kids) (k.is_dir ? sub : fil).push_back(&k);
        d->first_child = sub.empty() ? kNone : sub.front()->entry;
        d->first_file = fil.empty() ? kNone : fil.front()->entry;
        for (size_t i = 0; i < sub.size(); i++) {
            sub[i]->parent = d->entry;
            sub[i]->sibling = i + 1 < sub.size() ? sub[i + 1]->entry : kNone;
        }
        for (size_t i = 0; i < fil.size(); i++) {
            fil[i]->parent = d->entry;
            fil[i]->sibling = i + 1 < fil.size() ? fil[i + 1]->entry : kNone;
        }
    }

    // Table placement: the header is 0x50 bytes, the partition starts at 0x200, then the four tables, each 4-byte aligned.
    const uint64_t dbuckets = bucket_count(dirs.size());
    const uint64_t fbuckets = bucket_count(files.size());
    const uint64_t dhash_size = 4 * dbuckets, fhash_size = 4 * fbuckets;
    const uint64_t dhash_ofs = align_up(kPartitionOfs + part, 4);
    const uint64_t dtab_ofs = dhash_ofs + dhash_size;
    const uint64_t fhash_ofs = dtab_ofs + dir_bytes;
    const uint64_t ftab_ofs = fhash_ofs + fhash_size;
    const uint64_t image_size = ftab_ofs + file_bytes;

    L.tables.assign(dhash_size + dir_bytes + fhash_size + file_bytes, 0);
    uint8_t* dh = L.tables.data();
    uint8_t* dt = dh + dhash_size;
    uint8_t* fh = dt + dir_bytes;
    uint8_t* ft = fh + fhash_size;
    std::vector<uint32_t> dhead(dbuckets, kNone), fhead(fbuckets, kNone);

    for (Node* d : dirs) {
        const uint32_t b = static_cast<uint32_t>(name_hash(d->parent, d->name) % dbuckets);
        uint8_t* e = dt + d->entry;
        put32(e + 0, d->parent);
        put32(e + 4, d->sibling);
        put32(e + 8, d->first_child);
        put32(e + 12, d->first_file);
        put32(e + 16, dhead[b]);
        put32(e + 20, static_cast<uint32_t>(d->name.size()));
        std::memcpy(e + kDirFixed, d->name.data(), d->name.size());
        dhead[b] = d->entry;
    }
    for (Node* f : files) {
        const uint32_t b = static_cast<uint32_t>(name_hash(f->parent, f->name) % fbuckets);
        uint8_t* e = ft + f->entry;
        put32(e + 0, f->parent);
        put32(e + 4, f->sibling);
        put64(e + 8, f->data);
        put64(e + 16, f->size);
        put32(e + 24, fhead[b]);
        put32(e + 28, static_cast<uint32_t>(f->name.size()));
        std::memcpy(e + kFileFixed, f->name.data(), f->name.size());
        fhead[b] = f->entry;
    }
    for (size_t i = 0; i < dhead.size(); i++) put32(dh + 4 * i, dhead[i]);
    for (size_t i = 0; i < fhead.size(); i++) put32(fh + 4 * i, fhead[i]);

    std::memset(L.header.data(), 0, L.header.size());
    put64(L.header.data() + 0, kHeaderSize);
    put64(L.header.data() + 8, dhash_ofs);
    put64(L.header.data() + 16, dhash_size);
    put64(L.header.data() + 24, dtab_ofs);
    put64(L.header.data() + 32, dir_bytes);
    put64(L.header.data() + 40, fhash_ofs);
    put64(L.header.data() + 48, fhash_size);
    put64(L.header.data() + 56, ftab_ofs);
    put64(L.header.data() + 64, file_bytes);
    put64(L.header.data() + 72, kPartitionOfs);

    // Segments: header, padding, then each file's data with the zero gaps between, the zero gap up to the tables, the tables.
    L.segs.clear();
    L.files.clear();
    L.by_path.clear();
    L.segs.push_back({0, kHeaderSize, Segment::Kind::kHeader, 0, 0});
    L.segs.push_back({kHeaderSize, kPartitionOfs - kHeaderSize, Segment::Kind::kZero, 0, 0});
    uint64_t cursor = kPartitionOfs;
    uint64_t data_bytes = 0;
    for (Node* f : files) {
        const uint64_t img = kPartitionOfs + f->data;
        if (img > cursor) L.segs.push_back({cursor, img - cursor, Segment::Kind::kZero, 0, 0});
        const uint32_t idx = static_cast<uint32_t>(L.files.size());
        L.files.push_back({f->host, f->size, img, f->src, f->path, f->source});
        if (f->size > 0) L.segs.push_back({img, f->size, f->source ? Segment::Kind::kSource : Segment::Kind::kFile, f->source ? 0 : f->src, idx});
        L.by_path[f->path] = idx;
        cursor = img + f->size;
        data_bytes += f->size;
    }
    if (dhash_ofs > cursor) L.segs.push_back({cursor, dhash_ofs - cursor, Segment::Kind::kZero, 0, 0});
    L.segs.push_back({dhash_ofs, image_size - dhash_ofs, Segment::Kind::kTables, 0, 0});

    L.size = image_size;
    L.stats.files = static_cast<uint32_t>(files.size());
    L.stats.dirs = static_cast<uint32_t>(dirs.size());
    L.stats.data_bytes = data_bytes;
    L.stats.data_offset = kPartitionOfs;
    L.built = true;
    return true;
}

struct OpenSlot {
    uint64_t used = 0;
    std::shared_ptr<const HostFile> box;
};

}  // namespace

struct RomfsImage::Impl {
    Layout l;
    mutable std::mutex mu;                  // guards cache, tick and read_seen
    mutable std::vector<uint8_t> read_seen; // per file: read at least once (the game's loads, in the log and the crash report)
    void note_read(uint32_t idx) const {
        {
            std::lock_guard<std::mutex> lk(mu);
            if (idx >= read_seen.size() || read_seen[idx]) return;
            read_seen[idx] = 1;
        }
        const std::string& path = l.files[idx].path;
        NXLOG_D("fs", "romfs: first read of %s", path.c_str());
        diag_note_file("rom", path.c_str());
    }
    mutable std::unordered_map<uint32_t, OpenSlot> cache;    // by file, at most kOpenFiles entries
    mutable uint64_t tick = 0;

    // The handle for file idx, opened if it is not cached. The least recently used entry is dropped when the cache is full.
    std::shared_ptr<const HostFile> acquire(uint32_t idx) const {
        {
            std::lock_guard<std::mutex> lk(mu);
            if (auto it = cache.find(idx); it != cache.end()) {
                it->second.used = ++tick;
                return it->second.box;
            }
        }
        // Opened outside the lock: with a virus scanner that takes a while, and the other threads' files are open already.
        // A file that is there but does not open: too many are open in this process, or another program holds it for a moment. The game would take
        // the failure for a broken file, so half the cache is closed and it is tried twice more.
        auto box = HostFile::open(l.files[idx].host);
        for (int wait_ms : {10, 100}) {
            const DWORD err = box ? 0 : GetLastError();
            if (box || err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) break;
            std::vector<std::shared_ptr<const HostFile>> closing;      // closed after the lock is gone
            {
                std::lock_guard<std::mutex> lk(mu);
                std::vector<uint64_t> used;
                for (const auto& [i, s] : cache) used.push_back(s.used);
                if (!used.empty()) {
                    const auto mid = used.begin() + static_cast<std::ptrdiff_t>(used.size() / 2);
                    std::nth_element(used.begin(), mid, used.end());
                    for (auto it = cache.begin(); it != cache.end();) {
                        if (it->second.used <= *mid) { closing.push_back(std::move(it->second.box)); it = cache.erase(it); }
                        else ++it;
                    }
                }
            }
            NXLOG_W("fs", "romfs: %s does not open (error %lu): closed %zu others, trying again", l.files[idx].path.c_str(), static_cast<unsigned long>(err), closing.size());
            closing.clear();
            Sleep(static_cast<DWORD>(wait_ms));
            box = HostFile::open(l.files[idx].host);
        }
        if (!box) return nullptr;
        std::shared_ptr<const HostFile> old;                // closed after the lock is gone
        std::lock_guard<std::mutex> lk(mu);
        if (cache.size() >= kOpenFiles && !cache.contains(idx)) {
            auto victim = std::min_element(cache.begin(), cache.end(), [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
            old = std::move(victim->second.box);
            cache.erase(victim);
        }
        cache[idx] = OpenSlot{++tick, box};
        return box;
    }

    bool read_host(uint32_t idx, uint64_t ofs, uint8_t* out, uint64_t n) const {
        const auto file = acquire(idx);
        return file && file->read(ofs, out, n);
    }
};

RomfsImage::RomfsImage() : p_(std::make_unique<Impl>()) {}
RomfsImage::~RomfsImage() = default;

bool RomfsImage::build(const std::string& host_dir, std::string* err) {
    Layout fresh;
    const bool ok = make_layout(host_dir, fresh, err);
    std::lock_guard<std::mutex> lk(p_->mu);
    p_->cache.clear();
    p_->l = ok ? std::move(fresh) : Layout{};
    p_->read_seen.assign(p_->l.files.size(), 0);
    return ok;
}

bool RomfsImage::build_files(std::vector<std::pair<std::string, std::vector<uint8_t>>> files) {
    Node root;
    root.is_dir = true;
    for (auto& [name, data] : files) {
        Node k;
        k.name = name;
        k.path = "/" + name;
        k.size = data.size();
        k.source = std::make_shared<romfs::Bytes>(std::move(data));
        root.kids.push_back(std::move(k));
    }
    sort_tree(root);
    Layout fresh;
    const bool ok = lay_out(root, fresh, nullptr);
    std::lock_guard<std::mutex> lk(p_->mu);
    p_->cache.clear();
    p_->l = ok ? std::move(fresh) : Layout{};
    p_->read_seen.assign(p_->l.files.size(), 0);
    return ok;
}

bool RomfsImage::open_image(const std::string& image_file) {
    std::wstring w;
    if (!to_wide(image_file, w)) return false;
    std::error_code ec;
    const std::wstring host = long_path(std::filesystem::absolute(std::filesystem::path(w), ec).wstring());
    const auto f = HostFile::open(host);
    uint8_t head[8] = {};
    if (!f || f->size() < kHeaderSize || !f->read(0, head, sizeof head)) return false;
    static constexpr uint8_t kWant[8] = {0x50};              // the header's own size
    if (std::memcmp(head, kWant, sizeof head) != 0) return false;
    uint64_t at[kHeaderSize / 8] = {};                       // offset and size of the four tables, then where the files' data starts
    if (!f->read(0, at, sizeof at)) return false;
    for (int i = 1; i < 9; i += 2)
        if (at[i] > f->size() || at[i + 1] > f->size() - at[i]) {
            NXLOG_W("fs", "%s: not used, it is cut off (a table lies behind its end)", image_file.c_str());
            return false;
        }
    Layout L;
    L.files.push_back({host, f->size(), 0, 0, "/", nullptr});
    L.segs.push_back({0, f->size(), Segment::Kind::kFile, 0, 0});
    L.size = f->size();
    L.stats.files = 1;
    L.built = true;
    std::lock_guard<std::mutex> lk(p_->mu);
    p_->cache.clear();
    p_->l = std::move(L);
    p_->read_seen.assign(1, 0);
    return true;
}

bool RomfsImage::built() const { return p_->l.built; }
uint64_t RomfsImage::size() const { return p_->l.size; }
RomfsImage::Stats RomfsImage::stats() const { return p_->l.stats; }

bool RomfsImage::read(uint64_t offset, void* dst, uint64_t len) const {
    const Layout& L = p_->l;
    if (!L.built || offset > L.size || len > L.size - offset) return false;
    if (len == 0) return true;
    uint8_t* out = static_cast<uint8_t*>(dst);
    auto it = std::upper_bound(L.segs.begin(), L.segs.end(), offset,
                               [](uint64_t v, const Segment& g) { return v < g.off; });
    size_t i = static_cast<size_t>(it - L.segs.begin()) - 1;
    while (len > 0) {
        const Segment& g = L.segs[i];
        const uint64_t within = offset - g.off;
        const uint64_t n = std::min(len, g.len - within);
        switch (g.kind) {
            case Segment::Kind::kHeader: std::memcpy(out, L.header.data() + g.src + within, n); break;
            case Segment::Kind::kTables: std::memcpy(out, L.tables.data() + g.src + within, n); break;
            case Segment::Kind::kZero: std::memset(out, 0, n); break;
            case Segment::Kind::kSource:
                p_->note_read(g.file);
                if (!L.files[g.file].source->read(within, out, n)) return false;
                break;
            case Segment::Kind::kFile:
                p_->note_read(g.file);
                if (!p_->read_host(g.file, g.src + within, out, n)) return false;
                break;
        }
        out += n;
        offset += n;
        len -= n;
        i++;
    }
    return true;
}

bool RomfsImage::file_extent(const std::string& path, uint64_t* offset, uint64_t* size) const {
    const Layout& L = p_->l;
    auto it = L.by_path.find(path);
    if (it == L.by_path.end()) return false;
    const FileRec& f = L.files[it->second];
    if (offset) *offset = f.image_off;
    if (size) *size = f.size;
    return true;
}

}  // namespace nxrt::services::fs
