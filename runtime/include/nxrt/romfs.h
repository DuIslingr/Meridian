// SPDX-License-Identifier: GPL-3.0-or-later
// The game's files, as add-ons see them. The runtime builds one tree from the game's romfs folder and lays the player's mods over it by
// path (services/fs_romfs.cpp); that part knows nothing about any game. An add-on that knows a game's own archives changes the tree before
// the image is laid out: it adds files, points them at others, or gives a file a Source, code that supplies its bytes when the game reads
// them. addons/monolith is one.
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nxrt::romfs {

// The contents of one file. read() is called by any number of threads at once, with ranges inside the file's size; dst may be guest memory.
class Source {
public:
    virtual ~Source() = default;
    virtual bool read(uint64_t offset, void* dst, uint64_t len) const = 0;
};

// One folder or file of the tree. The fields below the line belong to the image builder.
struct Node {
    std::string name;            // UTF-8; empty for the root
    std::string path;            // image path: "" for the root, "/a/b" otherwise
    std::wstring host;           // host path to open
    bool is_dir = false;
    uint64_t size = 0;           // files only
    uint64_t src = 0;            // files: offset of the data in the host file (0, or the extent in a .nup)
    std::shared_ptr<const Source> source;   // files: supplies the bytes instead of the host file
    std::vector<Node> kids;      // sorted by name bytes when the image is laid out
    // ----
    uint32_t entry = 0, parent = 0, sibling = 0xFFFFFFFFu, first_child = 0xFFFFFFFFu, first_file = 0xFFFFFFFFu;
    uint64_t data = 0;
};

struct ModFile {
    std::wstring path;
    uint64_t size = 0;
    std::string owner;                          // the mod's folder name
};

struct Mod {
    std::string name;
    std::filesystem::path dir;                  // the mod's own folder
    std::filesystem::path romfs;                // its romfs tree; empty when it only has layers
    std::vector<std::filesystem::path> layers;  // the option folders the player chose
};

struct Build {
    Node& root;                                 // the game's files with the mods already laid over them
    std::filesystem::path game;                 // the game's romfs folder, as it is on disk
    bool is_game = false;                       // false: another image, such as an add-on content's. Mods are laid over the game's only
    std::vector<Mod> mods;                      // the enabled ones, lowest priority first
    std::map<std::string, ModFile> files;       // every file the mods supply, by lower-case path without the leading '/'; the highest priority wins
};

// Registered once, before the game starts (a port does it in register_game). Runs for every image built from a folder. A failing add-on
// logs and leaves the tree as it was: a broken mod costs the player that mod, not the game.
using AddOn = void (*)(Build& b);
void install(AddOn fn);

// ---- helpers -----------------------------------------------------------------------------------------------------------------------------
bool to_utf8(const std::wstring& w, std::string& out);
bool to_wide(const std::string& s, std::wstring& out);
std::string lower_ascii(std::string s);
std::wstring long_path(std::wstring p);                                   // Windows: the \\?\ form of a long path
std::vector<std::string> config_name_list(const char* key);               // a comma-separated list of [mods]
Node* find_kid(Node& dir, const std::string& name);
bool read_whole_host_file(const std::wstring& path, std::vector<uint8_t>& out);      // up to 128 MiB

// A host file as a Source: opened once, read at any offset by any thread, also into guest memory.
class HostFile final : public Source {
public:
    static std::shared_ptr<const HostFile> open(const std::wstring& path);      // null when it cannot be opened
    ~HostFile() override;
    bool read(uint64_t offset, void* dst, uint64_t len) const override;
    uint64_t size() const { return size_; }

private:
    void* handle_ = nullptr;
    uint64_t size_ = 0;
};

// Bytes in memory as a Source.
class Bytes final : public Source {
public:
    explicit Bytes(std::vector<uint8_t> data) : data_(std::move(data)) {}
    bool read(uint64_t offset, void* dst, uint64_t len) const override;

private:
    std::vector<uint8_t> data_;
};

}  // namespace nxrt::romfs
