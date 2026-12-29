// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/setting_table.h"

#include <zstd.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

namespace nxrt::settings {
namespace fs = std::filesystem;

namespace {
constexpr size_t kLargest = 1u << 20;                 // of a file; the game's is 6 KB
constexpr const char* kChanges = "changes.txt";
std::atomic<Table*> g_table{nullptr};

uint32_t u32_at(std::string_view d, size_t at) {
    uint32_t v;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}
bool fail(std::string* err, std::string why) {
    if (err) *err = std::move(why);
    return false;
}

// INIB: "INIB", version, where the entries begin, how many; each entry: hash, type (0 int, 1 float, 2 vec3, 3 vec4), where its value lies.
bool parse_inib(std::string_view d, std::vector<Entry>* out, std::string* err) {
    if (d.size() < 16) return fail(err, "the file is cut short");
    const uint64_t first = u32_at(d, 8), count = u32_at(d, 12);
    if (first + count * 12 > d.size()) return fail(err, "the file is cut short");
    constexpr int kCount[] = {1, 1, 3, 4};
    for (uint64_t i = 0; i < count; ++i) {
        const size_t at = static_cast<size_t>(first + i * 12);
        const uint32_t type = u32_at(d, at + 4);
        const uint64_t where = u32_at(d, at + 8);
        if (type > 3 || where + 4u * static_cast<unsigned>(kCount[type]) > d.size()) return fail(err, "the file is damaged");
        Entry e;
        e.hash = u32_at(d, at);
        e.count = kCount[type];
        for (int k = 0; k < e.count; ++k) {
            const uint32_t raw = u32_at(d, static_cast<size_t>(where) + 4u * static_cast<unsigned>(k));
            e.v[static_cast<size_t>(k)] = type == 0 ? static_cast<float>(static_cast<int32_t>(raw)) : std::bit_cast<float>(raw);
        }
        out->push_back(e);
    }
    return true;
}

// xbc1: magic, kind of compression (3: zstd), size, packed size, hash, name[28], data.
bool unpack(std::string_view d, std::string* out, std::string* err) {
    if (d.substr(0, 4) == "xbc1") {
        if (d.size() < 48) return fail(err, "the file is cut short");
        if (u32_at(d, 4) != 3) return fail(err, "packed in a way that is not supported here: unpack it first");
        d = d.substr(48, u32_at(d, 12));
    }
    out->resize(kLargest);
    const size_t n = ZSTD_decompress(out->data(), out->size(), d.data(), d.size());
    if (ZSTD_isError(n)) return fail(err, "the packed file is damaged");
    out->resize(n);
    return true;
}

// The text and the JSON read by one reader: name [type] = numbers, or "name": number | true | false | [numbers].
class Text {
public:
    explicit Text(std::string_view d) : d_(d) {}
    bool read(std::vector<Entry>* out, std::string* err) {
        for (;;) {
            skip(true);
            if (at_ >= d_.size()) return true;
            if (std::strchr("{},", d_[at_])) { ++at_; continue; }
            Entry e;
            if (!entry(&e)) return fail(err, "line " + std::to_string(line_) + " is not \"name type = value\"");
            out->push_back(e);
        }
    }

private:
    void skip(bool lines) {
        while (at_ < d_.size()) {
            const char c = d_[at_];
            if (c == '#') { while (at_ < d_.size() && d_[at_] != '\n') ++at_; continue; }
            if (c == '\n') { if (!lines) return; ++line_; ++at_; continue; }
            if (c != ' ' && c != '\t' && c != '\r') return;
            ++at_;
        }
    }
    bool end() const { return at_ >= d_.size() || d_[at_] == '\n'; }
    bool take(char c) {
        skip(false);
        if (end() || d_[at_] != c) return false;
        ++at_;
        return true;
    }
    std::string_view word() {
        skip(false);
        if (end()) return {};
        const size_t from = at_;
        if (d_[at_] == '"') {
            const size_t close = d_.find_first_of("\"\n", at_ + 1);
            if (close == d_.npos || d_[close] != '"') return {};
            at_ = close + 1;
            return d_.substr(from + 1, close - from - 1);
        }
        while (!end() && !std::strchr(" \t\r=:,{}#", d_[at_])) ++at_;       // [ ] belong to names: toonOutlineWidth[0]
        return d_.substr(from, at_ - from);
    }
    bool number(float* v) {
        skip(false);
        for (const auto& [text, value] : {std::pair{"true", 1.0f}, std::pair{"false", 0.0f}}) {
            if (d_.substr(at_, std::strlen(text)) != text) continue;
            at_ += std::strlen(text);
            *v = value;
            return true;
        }
        const char *from = d_.data() + at_, *to = d_.data() + d_.size();
        if (from < to && *from == '+') ++from;
        const auto r = std::from_chars(from, to, *v);
        if (r.ec != std::errc() || !std::isfinite(*v)) return false;
        at_ = static_cast<size_t>(r.ptr - d_.data());
        return at_ >= d_.size() || std::strchr(" \t\r\n,]}#", d_[at_]);
    }
    bool entry(Entry* e) {
        const std::string_view name = word();
        if (name.empty()) return false;
        int want = 0;
        if (!take('=') && !take(':')) {
            const std::string_view type = word();
            want = type == "int" || type == "float" ? 1 : type == "vec3" ? 3 : type == "vec4" ? 4 : 0;
            if (!want || (!take('=') && !take(':'))) return false;
        }
        const bool list = take('[');
        for (;;) {
            skip(list);                                                     // a list may go over several lines
            if (list && at_ < d_.size() && d_[at_] == ']') { ++at_; break; }
            if (list && e->count && !take(',')) return false;
            if (list) skip(true);
            if (!list && (end() || d_[at_] == ',' || d_[at_] == '}')) break;
            if (!list && d_.substr(at_, 6) == "always") { at_ += 6; e->always = true; skip(false); if (!end()) return false; break; }
            if (e->count == 4 || !number(&e->v[static_cast<size_t>(e->count)])) return false;
            ++e->count;
        }
        if (!e->count || (want && want != e->count)) return false;
        e->hash = hash_of(name);
        return true;
    }

    std::string_view d_;
    size_t at_ = 0;
    int line_ = 1;
};

bool read_file(const fs::path& p, std::string* out, std::string* err) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return fail(err, "the file is not there");
    if (fs::file_size(p, ec) > kLargest || ec) return fail(err, "the file is too large to be a settings file");
    std::ifstream f(p, std::ios::binary);
    out->assign(std::istreambuf_iterator<char>(f), {});
    return f.bad() || !f.is_open() ? fail(err, "the file cannot be read") : true;
}
std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}
const char* type_text(Kind k) { return k == Kind::Switch ? "int" : k == Kind::Color3 ? "vec3" : k == Kind::Color4 ? "vec4" : "float"; }
std::string value_text(Kind k, const Value& v) {
    std::string s;
    for (int i = 0; i < count_of(k); ++i) s += (i ? " " : "") + number_text(v[static_cast<size_t>(i)]);
    return s;
}
bool same(Kind k, const Value& a, const Value& b) { return std::equal(a.begin(), a.begin() + count_of(k), b.begin()); }
bool allowed(const Row& r, const Value& v) {
    for (int i = 0; i < count_of(r.kind); ++i) {
        const float x = v[static_cast<size_t>(i)];
        if (!std::isfinite(x) || x < r.lo || x > r.hi) return false;
        if ((r.kind == Kind::Switch || r.kind == Kind::Whole) && x != std::floor(x)) return false;
    }
    return true;
}
}  // namespace

uint32_t hash_of(std::string_view name) {
    if (name.size() > 2 && name[0] == '0' && (name[1] == 'x' || name[1] == 'X')) {
        uint32_t v = 0;
        const auto r = std::from_chars(name.data() + 2, name.data() + name.size(), v, 16);
        if (r.ec == std::errc() && r.ptr == name.data() + name.size()) return v;
    }
    const auto mix = [](uint32_t k) { return std::rotl(k * 0xcc9e2d51u, 15) * 0x1b873593u; };
    uint32_t h = 0;
    size_t i = 0;
    for (; i + 4 <= name.size(); i += 4) h = std::rotl(h ^ mix(u32_at(name, i)), 13) * 5 + 0xe6546b64u;
    uint32_t tail = 0;
    for (size_t k = name.size(); k > i; --k) tail = tail << 8 | static_cast<uint8_t>(name[k - 1]);
    if (i < name.size()) h ^= mix(tail);
    h ^= static_cast<uint32_t>(name.size());
    h = (h ^ h >> 16) * 0x85ebca6bu;
    h = (h ^ h >> 13) * 0xc2b2ae35u;
    return h ^ h >> 16;
}

bool parse(std::string_view data, std::vector<Entry>* out, std::string* err) {
    out->clear();
    std::string plain;
    if (data.substr(0, 4) == "xbc1" || data.substr(0, 4) == "\x28\xb5\x2f\xfd") {
        if (!unpack(data, &plain, err)) return false;
        data = plain;
        if (data.substr(0, 4) != "INIB") return fail(err, "it is packed, but there is no settings file inside");
    }
    if (data.substr(0, 4) == "INIB") return parse_inib(data, out, err);
    if (data.substr(0, 3) == "\xef\xbb\xbf") data.remove_prefix(3);
    if (data.find('\0') != data.npos) return fail(err, "this is not a settings file");
    return Text(data).read(out, err);
}

std::string number_text(float v) {
    if (v == 0) return "0";   // -0 too
    char b[48];
    const auto r = std::to_chars(b, b + sizeof b, v);
    return {b, r.ptr};
}

Table::Table(const Row* rows, size_t count, const Group* groups, size_t group_count, std::string file_note, const char* section, const char* key)
    : rows_(rows), count_(count), groups_(groups), group_count_(group_count), note_(std::move(file_note)), section_(section), key_(key), game_(count), changes_(count) {}

void Table::start(std::vector<Value> game, const fs::path& folder) {
    std::lock_guard lk(mu_);
    game.resize(count_);
    game_ = std::move(game);
    folder_ = folder;
    std::error_code ec;
    fs::create_directories(folder_, ec);      // a place to put files to load
    seen_size_ = 0;
    seen_time_ = {};
    changes_.assign(count_, {});
    read_changes();
    moved();
    ready_.store(true, std::memory_order_release);
}

Value Table::game_value(size_t i) const { std::lock_guard lk(mu_); return game_[i]; }
fs::path Table::folder() const { std::lock_guard lk(mu_); return folder_; }
Change Table::change(size_t i) const { std::lock_guard lk(mu_); return changes_[i]; }
std::vector<Change> Table::changes() const { std::lock_guard lk(mu_); return changes_; }
std::string Table::file_error() const { std::lock_guard lk(mu_); return error_; }
int Table::change_count() const {
    std::lock_guard lk(mu_);
    return static_cast<int>(std::count_if(changes_.begin(), changes_.end(), [](const Change& c) { return c.on; }));
}

std::vector<Change> Table::apply(const std::vector<Entry>& entries, LoadReport* rep) const {
    std::vector<Change> out(count_);
    for (const Entry& e : entries) {
        const Row* r = std::find_if(rows_, rows_ + count_, [&](const Row& x) { return x.hash == e.hash; });
        if (r == rows_ + count_) { ++rep->unknown; continue; }
        const size_t i = static_cast<size_t>(r - rows_);
        const bool own = e.count == count_of(r->kind) && same(r->kind, e.v, game_[i]);
        if (own && !e.always) continue;
        if (r->fixed) { ++rep->fixed; continue; }
        if (e.count != count_of(r->kind) || !allowed(*r, e.v)) { ++rep->invalid; continue; }
        out[i] = {true, e.v};
    }
    rep->changed = static_cast<int>(std::count_if(out.begin(), out.end(), [](const Change& c) { return c.on; }));
    return out;
}

bool Table::read_changes() {
    const fs::path p = folder_ / kChanges;
    std::error_code ec;
    std::string text;
    std::vector<Entry> entries;
    std::vector<Change> now(count_);
    error_.clear();
    if (fs::exists(p, ec)) {
        seen_time_ = fs::last_write_time(p, ec);
        seen_size_ = fs::file_size(p, ec);
        // A file that cannot be read, or is only half written, changes nothing: what was in force stays.
        if (!read_file(p, &text, &error_) || !parse(text, &entries, &error_)) return false;
        LoadReport rep;
        now = apply(entries, &rep);
        if (rep.unknown + rep.fixed + rep.invalid)
            error_ = std::to_string(rep.unknown + rep.fixed + rep.invalid) + " line(s) left out: name not known, or value not allowed";
    } else {
        seen_time_ = {};
        seen_size_ = 0;
    }
    unsaved_ = false;   // the file is what is in force
    if (now == changes_) return false;
    changes_ = std::move(now);
    return true;
}

bool Table::poll(double now_s) {
    if (!ready()) return false;
    std::lock_guard lk(mu_);
    if (now_s < next_poll_) return false;
    next_poll_ = now_s + 1.0;
    std::error_code ec;
    const fs::path p = folder_ / kChanges;
    const bool there = fs::exists(p, ec);
    const fs::file_time_type t = there ? fs::last_write_time(p, ec) : fs::file_time_type{};
    const uintmax_t size = there ? fs::file_size(p, ec) : 0;
    if (ec || (t == seen_time_ && size == seen_size_)) return false;
    if (!read_changes()) return false;
    moved();
    return true;
}

bool Table::save(std::string* err) {
    unsaved_ = true;   // until it is written
    std::string s = note_;
    size_t shown = 0;
    for (size_t g = 0; g < group_count_; ++g) {
        bool head = false;
        for (size_t i = 0; i < count_; ++i) {
            if (rows_[i].group != g || !changes_[i].on) continue;
            const Row& r = rows_[i];
            if (!head) s += std::string("\n# --- ") + groups_[g].en + " ---\n";
            head = true;
            ++shown;
            std::string line = r.name;
            line.resize(std::max<size_t>(line.size(), 34), ' ');
            line += std::string(" ") + type_text(r.kind) + " = " + value_text(r.kind, changes_[i].v);
            if (same(r.kind, changes_[i].v, game_[i])) line += " always";
            line.resize(std::max<size_t>(line.size(), 60), ' ');
            s += line + " # the game's: " + value_text(r.kind, game_[i]) + ". " + r.text + "\n";
        }
    }
    if (!shown) s += "\n# nothing is changed\n";
    const fs::path p = folder_ / kChanges, tmp = folder_ / "changes.tmp";
    std::error_code ec;
    fs::create_directories(folder_, ec);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(s.data(), static_cast<std::streamsize>(s.size()));
        f.flush();
        if (!f) return fail(err, "changes.txt cannot be written");
    }
    fs::rename(tmp, p, ec);
    if (ec) return fail(err, "changes.txt cannot be written: " + ec.message());
    seen_time_ = fs::last_write_time(p, ec);
    seen_size_ = fs::file_size(p, ec);
    error_.clear();
    unsaved_ = false;
    return true;
}

// What is in use now goes to previous.txt before all of it is replaced.
bool Table::keep_previous(std::string* err) const {
    std::error_code ec;
    if (std::none_of(changes_.begin(), changes_.end(), [](const Change& c) { return c.on; }) || !fs::exists(folder_ / kChanges, ec)) return true;
    fs::copy_file(folder_ / kChanges, folder_ / "previous.txt", fs::copy_options::overwrite_existing, ec);
    return !ec || fail(err, "previous.txt cannot be written: " + ec.message());
}

bool Table::set(size_t i, const Value& v, std::string* err) {
    std::lock_guard lk(mu_);
    const Row& r = rows_[i];
    if (r.fixed) return fail(err, r.text);
    Change c{true, {}};
    for (int k = 0; k < count_of(r.kind); ++k) {
        float x = v[static_cast<size_t>(k)];
        if (!std::isfinite(x)) return fail(err, "not a number");
        if (r.kind == Kind::Switch || r.kind == Kind::Whole) x = std::round(x);
        c.v[static_cast<size_t>(k)] = std::clamp(x, r.lo, r.hi) + 0.0f;   // never -0
    }
    if (changes_[i] == c && !unsaved_) return true;
    changes_[i] = c;
    moved();
    return save(err);
}
bool Table::reset(size_t i, std::string* err) {
    std::lock_guard lk(mu_);
    if (!changes_[i].on && !unsaved_) return true;
    changes_[i] = {};
    moved();
    return save(err);
}
bool Table::reset_all(std::string* err) {
    std::lock_guard lk(mu_);
    if (!keep_previous(err)) return false;
    changes_.assign(count_, {});
    moved();
    return save(err);
}

std::vector<std::string> Table::files() const {
    std::lock_guard lk(mu_);
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        const std::u8string u = it->path().filename().u8string();
        const std::string n(u.begin(), u.end()), l = lower(n);
        const bool kind = l.ends_with(".txt") || l.ends_with(".json") || l.ends_with(".bin");
        if (kind && l != kChanges && it->is_regular_file(ec)) out.push_back(n);
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return lower(a) < lower(b); });
    return out;
}
bool Table::load(const std::string& file, LoadReport* report, std::string* err) {
    std::lock_guard lk(mu_);
    std::string data;
    std::vector<Entry> entries;
    const fs::path name(std::u8string(file.begin(), file.end()));
    if (name.filename() != name || name.empty()) return fail(err, "not a file of the folder");
    if (!read_file(folder_ / name, &data, err) || !parse(data, &entries, err)) return false;
    *report = {};
    std::vector<Change> now = apply(entries, report);
    if (entries.empty() || report->unknown == static_cast<int>(entries.size())) return fail(err, "there are no settings of this game in it");
    if (!keep_previous(err)) return false;
    changes_ = std::move(now);
    moved();
    return save(err);
}

void set_table(Table* t) { g_table.store(t, std::memory_order_release); }
Table* table() { return g_table.load(std::memory_order_acquire); }

}  // namespace nxrt::settings
