// SPDX-License-Identifier: GPL-3.0-or-later
// A game's own table of settings (a few hundred named values the game reads from a file of its own), changed by the player while the game runs.
// The game's side registers a Table; the settings menu shows a page for it (tab_table in gfx/play/play_ui.cpp).
//
// What the player changed lies in <folder>/changes.txt, one line per setting:
//     name  type = value(s)  [always]     # comment         type: int float vec3 vec4, may be left out
// It is read again when it changes on the disk, and written by the menu. Other files in the folder can be loaded into it: the same text, JSON
// ("name": value), or the game's format (INIB, also packed as xbc1). A setting whose value is the game's own is no change, so a file with all
// of them changes only what differs. "always" keeps it at that value even so, against scenes that set their own.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace nxrt::settings {

enum class Kind : uint8_t { Switch, Whole, Number, Color3, Color4 };
constexpr int count_of(Kind k) { return k == Kind::Color3 ? 3 : k == Kind::Color4 ? 4 : 1; }

using Value = std::array<float, 4>;

struct Row {
    const char* name;       // as the game writes it; "0x1234abcd" where only its number is known
    uint32_t hash;          // murmur3 of the name
    Kind kind;
    uint8_t group;
    bool fixed;             // known, but not the player's to change here; `text` says why
    float lo, hi;           // allowed values (of each part)
    const char* text;       // what it does
    bool at_start;          // a switch the game has off can be turned on at the start of the game only
};
struct Group { const char* zh; const char* en; };

struct Change {
    bool on = false;
    Value v{};
    bool operator==(const Change&) const = default;
};

struct Entry {              // one setting in a file
    uint32_t hash = 0;
    int count = 0;
    Value v{};
    bool always = false;
    bool operator==(const Entry&) const = default;
};

uint32_t hash_of(std::string_view name);
// Any of the formats above. False with *err (which names the line in a text) when it is none of them or damaged.
bool parse(std::string_view data, std::vector<Entry>* out, std::string* err);
std::string number_text(float v);       // the shortest text that reads back as v

struct LoadReport {
    int changed = 0;        // now differ from the game's
    int unknown = 0;        // not in the table
    int fixed = 0;          // left out: Row::fixed
    int invalid = 0;        // left out: outside the allowed values, or the wrong number of them
};

class Table {
public:
    // `section`, `key`: the switch in nxrt.ini that puts the changes to use or not (true when it is not there).
    Table(const Row* rows, size_t count, const Group* groups, size_t group_count, std::string file_note, const char* section, const char* key);

    size_t size() const { return count_; }
    const Row& row(size_t i) const { return rows_[i]; }
    const Group& group(size_t i) const { return groups_[i]; }
    size_t group_count() const { return group_count_; }
    const char* section() const { return section_; }
    const char* key() const { return key_; }

    // The game's own values, once the game has read them. Reads changes.txt.
    void start(std::vector<Value> game, const std::filesystem::path& folder);
    bool ready() const { return ready_.load(std::memory_order_acquire); }
    Value game_value(size_t i) const;
    std::filesystem::path folder() const;

    Change change(size_t i) const;
    std::vector<Change> changes() const;
    int change_count() const;
    uint64_t generation() const { return gen_.load(std::memory_order_acquire); }     // moves with every change

    // Each saves changes.txt; false with *err when that failed (the change holds until the game ends).
    bool set(size_t i, const Value& v, std::string* err = nullptr);       // brought into the allowed range
    bool reset(size_t i, std::string* err = nullptr);
    bool reset_all(std::string* err = nullptr);                           // the changes stay in <folder>/previous.txt, also when a file is loaded
    std::vector<std::string> files() const;                               // what can be loaded: the folder's other files
    bool load(const std::string& file, LoadReport* report, std::string* err = nullptr);

    // Reads changes.txt again if it is not the one last read or written. True when that changed anything. Looks once a second at most.
    bool poll(double now_s);
    std::string file_error() const;                                       // why changes.txt was not taken; "" when it was

private:
    std::vector<Change> apply(const std::vector<Entry>& entries, LoadReport* report) const;
    bool read_changes();
    bool save(std::string* err);
    bool keep_previous(std::string* err) const;
    void moved() { gen_.fetch_add(1, std::memory_order_acq_rel); }

    const Row* rows_;
    size_t count_;
    const Group* groups_;
    size_t group_count_;
    std::string note_;
    const char* section_;
    const char* key_;
    mutable std::mutex mu_;
    std::vector<Value> game_;
    std::vector<Change> changes_;
    std::filesystem::path folder_;
    std::string error_;
    std::filesystem::file_time_type seen_time_{};
    uintmax_t seen_size_ = 0;
    double next_poll_ = 0;
    bool unsaved_ = false;          // the last write failed: a change to the same value tries again
    std::atomic<uint64_t> gen_{1};
    std::atomic<bool> ready_{false};
};

// The running game's table; null when it has none.
void set_table(Table* t);
Table* table();

}  // namespace nxrt::settings
