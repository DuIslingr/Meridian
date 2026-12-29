// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/setting_table.h"

#include <zstd.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>

#include "test_framework.h"

NXTEST_GROUP(setting_table)

using namespace nxrt::settings;
namespace fs = std::filesystem;

namespace {
constexpr Group kGroups[] = {{"a", "First"}, {"b", "Second"}};
const Row kRows[] = {
    {"tonemap", hash_of("tonemap"), Kind::Switch, 0, false, 0, 1, "Tone mapping.", true},
    {"tonescale", hash_of("tonescale"), Kind::Number, 0, false, 0, 1e6f, "Scale.", false},
    {"toonOutlineWidth[0]", hash_of("toonOutlineWidth[0]"), Kind::Number, 1, false, -10, 10, "Width.", false},
    {"itemOutlineColor", hash_of("itemOutlineColor"), Kind::Color3, 1, false, 0, 1e6f, "Colour.", false},
    {"0x30ec7f91", 0x30ec7f91, Kind::Whole, 1, false, 0, 3, "A mode.", false},
    {"red_sclX", hash_of("red_sclX"), Kind::Number, 1, true, 0, 1e6f, "Set elsewhere.", false},
};
constexpr size_t kN = std::size(kRows);
const std::vector<Value> kGame = {{1}, {1.5f}, {0.25f}, {1, 0.5f, 0}, {1}, {1920}};

struct Folder {
    fs::path p;
    Folder() {
        static int n = 0;
        p = fs::temp_directory_path() / ("nxrt_setting_table_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(++n));
    }
    ~Folder() { std::error_code ec; fs::remove_all(p, ec); }
    void put(const char* name, std::string_view text) const {
        fs::create_directories(p);
        std::ofstream(p / name, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    std::string get(const char* name) const {
        std::ifstream f(p / name, std::ios::binary);
        return {std::istreambuf_iterator<char>(f), {}};
    }
};
Table make() { return Table(kRows, kN, kGroups, 2, "# a note\n", "game", "table"); }

void word(std::string& s, uint32_t v) { s.append(reinterpret_cast<const char*>(&v), 4); }
void number(std::string& s, float v) { s.append(reinterpret_cast<const char*>(&v), 4); }
std::string inib() {
    std::string s = "INIB";
    for (uint32_t v : {10000u, 16u, 3u}) word(s, v);
    word(s, hash_of("tonemap")); word(s, 0); word(s, 52);
    word(s, hash_of("tonescale")); word(s, 1); word(s, 56);
    word(s, hash_of("itemOutlineColor")); word(s, 2); word(s, 60);
    word(s, 0);
    for (float v : {2.5f, 0.1f, 0.2f, 0.3f}) number(s, v);
    return s;
}
bool reads(std::string_view text, std::vector<Entry>* out) { std::string e; return parse(text, out, &e); }
}  // namespace

NXTEST(names_give_the_numbers_in_the_games_file) {
    CHECK_EQ(hash_of("tonemap"), 0x227bf166u);
    CHECK_EQ(hash_of("godray"), 0xea86f43cu);
    CHECK_EQ(hash_of("dof"), 0xf4478fa3u);
    CHECK_EQ(hash_of("AntiAliasing"), 0x85c043f1u);
    CHECK_EQ(hash_of("red_sclX"), 0xd31e5433u);
    CHECK_EQ(hash_of("0x30ec7f91"), 0x30ec7f91u);
}

NXTEST(reads_text_and_json) {
    std::vector<Entry> v;
    REQUIRE(reads("# note\n\ntonemap  int = 0   # off\r\ntonescale = 2.5 always\ntoonOutlineWidth[0] float = -0.5\nitemOutlineColor vec3 = 1 0.5 .25\n", &v));
    REQUIRE(v.size() == 4u);
    CHECK_EQ(v[0].hash, hash_of("tonemap"));
    CHECK(v[1].always && v[1].v[0] == 2.5f && !v[0].always);
    CHECK_EQ(v[2].hash, hash_of("toonOutlineWidth[0]"));
    CHECK_EQ(v[2].v[0], -0.5f);
    CHECK(v[3].count == 3 && v[3].v[2] == 0.25f);
    REQUIRE(reads("\xef\xbb\xbf{\n  \"tonemap\": true,\n  \"tonescale\": 1e-3,\n  \"itemOutlineColor\": [1,\n 0.5, 0]\n}\n", &v));
    REQUIRE(v.size() == 3u);
    CHECK(v[0].v[0] == 1.0f && v[1].v[0] == 0.001f && v[2].count == 3);
    REQUIRE(reads("{\"tonemap\": 1, \"tonescale\": 2}", &v));
    CHECK_EQ(v.size(), size_t{2});
    REQUIRE(reads("", &v));
    CHECK(v.empty());
}

NXTEST(says_which_line_is_wrong) {
    std::vector<Entry> v;
    std::string e;
    for (const char* bad : {"tonemap = 1\ntonescale float\n", "tonemap = 1\ntonescale = abc\n", "tonemap = 1\ntonescale = nan\n", "tonemap = 1\ntonescale = 1 2 3 4 5\n",
                            "tonemap = 1\ntonescale vec3 = 1 2\n", "tonemap = 1\n\"tonescale = 1\n", "tonemap = 1\ntonescale = 1.5x\n", "tonemap = 1\ntonescale =\n",
                            "tonemap = 1\ntonescale = inf\n", "tonemap = 1\n= 3\n"}) {
        CHECK(!parse(bad, &v, &e));
        CHECK(e.find("line 2") != std::string::npos);
    }
    CHECK(!parse(std::string_view("tonemap\0= 1", 11), &v, &e));
}

NXTEST(reads_the_games_format) {
    std::vector<Entry> v;
    std::string e;
    const std::string raw = inib();
    REQUIRE(parse(raw, &v, &e));
    REQUIRE(v.size() == 3u);
    CHECK(v[0].v[0] == 0.0f && v[1].v[0] == 2.5f && v[2].v[2] == 0.3f && v[2].count == 3);
    std::string z(ZSTD_compressBound(raw.size()), '\0');
    z.resize(ZSTD_compress(z.data(), z.size(), raw.data(), raw.size(), 3));
    std::string x = "xbc1";
    for (size_t w : {size_t{3}, raw.size(), z.size(), size_t{0}}) word(x, static_cast<uint32_t>(w));
    x += std::string(28, '\0') + z;
    std::vector<Entry> packed;
    REQUIRE(parse(x, &packed, &e));
    CHECK(packed == v);
    // cut short or damaged anywhere: refused or read, never past the end
    for (size_t n = 0; n < raw.size(); ++n) CHECK(!parse(std::string_view(raw).substr(0, n), &v, &e) || n < 4);
    for (size_t n = 4; n < x.size(); ++n) CHECK(!parse(std::string_view(x).substr(0, n), &v, &e));
    std::string far = raw;
    std::memset(&far[16 + 8], 0xff, 4);
    CHECK(!parse(far, &v, &e));
    far = raw;
    std::memset(&far[8], 0xff, 8);
    CHECK(!parse(far, &v, &e));
}

NXTEST(changes_are_kept_and_undone) {
    Folder d;
    {
        Table t = make();
        CHECK(!t.ready());
        t.start(kGame, d.p);
        CHECK(t.ready() && t.change_count() == 0);
        CHECK(fs::is_directory(d.p) && !fs::exists(d.p / "changes.txt"));
        const uint64_t g = t.generation();
        CHECK(t.set(1, {2.1f}) && t.set(3, {1, 1, 0.1f}) && t.set(0, {0}));
        CHECK(t.generation() > g);
        CHECK_EQ(t.change_count(), 3);
        CHECK(t.set(4, {9}));                                               // brought into 0 .. 3
        CHECK(t.change(4).v[0] == 3.0f);
        CHECK(!t.set(5, {1280}));                                           // not the player's
        CHECK(!t.set(1, {std::numeric_limits<float>::quiet_NaN()}));
        CHECK(t.change(1).v[0] == 2.1f);
        CHECK(t.set(2, {0.25f}));                                           // the game's own value, held
        CHECK(t.reset(4));
    }
    const std::string s = d.get("changes.txt");
    CHECK(s.rfind("# a note\n", 0) == 0);
    CHECK(s.find("float = 2.1 ") != std::string::npos && s.find("vec3 = 1 1 0.1") != std::string::npos && s.find("0.25 always") != std::string::npos);
    Table t = make();
    t.start(kGame, d.p);
    CHECK_EQ(t.change_count(), 4);
    CHECK(t.change(0).on && t.change(0).v[0] == 0.0f && t.change(1).v[0] == 2.1f && t.change(2).on && !t.change(4).on);
    CHECK(t.reset_all());
    CHECK_EQ(t.change_count(), 0);
    LoadReport rep;
    CHECK(t.load("previous.txt", &rep));
    CHECK_EQ(rep.changed, 4);
}

NXTEST(a_failed_write_is_tried_again_with_the_same_value) {
    Folder d;
    Table t = make();
    t.start(kGame, d.p);
    fs::create_directories(d.p / "changes.txt.tmp");       // in the way of the file that is written first
    CHECK(!t.set(1, {2.5f}));
    CHECK(!t.set(1, {2.5f}));                           // still not on disk
    std::error_code ec;
    fs::remove(d.p / "changes.txt.tmp", ec);
    CHECK(t.set(1, {2.5f}));
    CHECK(d.get("changes.txt").find("float = 2.5 ") != std::string::npos);
}

NXTEST(nothing_is_replaced_when_previous_txt_cannot_be_written) {
    Folder d;
    Table t = make();
    t.start(kGame, d.p);
    CHECK(t.set(1, {2.5f}));
    d.put("other.txt", "tonescale float = 3\n");
    fs::create_directories(d.p / "previous.txt");
    std::string err;
    CHECK(!t.reset_all(&err));
    CHECK(err.find("previous.txt") != std::string::npos);
    CHECK(t.change(1).on && t.change(1).v[0] == 2.5f);
    LoadReport rep;
    CHECK(!t.load("other.txt", &rep, &err));
    CHECK(t.change(1).v[0] == 2.5f);
    std::error_code ec;
    fs::remove(d.p / "previous.txt", ec);
    CHECK(t.load("other.txt", &rep, &err));
    CHECK(t.change(1).v[0] == 3.0f);
    CHECK(t.reset_all(&err));
    CHECK_EQ(t.change_count(), 0);
}

NXTEST(loads_only_what_differs) {
    Folder d;
    d.put("all.json", "{\"tonemap\": 1, \"tonescale\": 3, \"itemOutlineColor\": [1, 0.5, 0], \"0x30ec7f91\": 7, \"red_sclX\": 1280, \"dof\": 0}");
    d.put("game.bin", inib());
    d.put("notes.txt", "what = 1\n");
    d.put("broken.txt", "tonescale 5 5\n");
    d.put("readme.md", "x");
    Table t = make();
    t.start(kGame, d.p);
    CHECK(t.files() == (std::vector<std::string>{"all.json", "broken.txt", "game.bin", "notes.txt"}));
    LoadReport rep;
    std::string e;
    REQUIRE(t.load("all.json", &rep, &e));
    CHECK(rep.changed == 1 && rep.invalid == 1 && rep.fixed == 1 && rep.unknown == 1);
    CHECK(t.change(1).on && t.change(1).v[0] == 3.0f && !t.change(0).on && !t.change(3).on);
    REQUIRE(t.load("game.bin", &rep, &e));
    CHECK(rep.changed == 3 && t.change(0).v[0] == 0.0f && t.change(3).v[1] == 0.2f);
    CHECK(!t.load("broken.txt", &rep, &e) && !t.load("notes.txt", &rep, &e) && !t.load("gone.txt", &rep, &e) && !t.load("../all.json", &rep, &e));
    CHECK_EQ(t.change_count(), 3);                                          // a file that is refused changes nothing
}

NXTEST(an_edited_file_is_taken_over) {
    Folder d;
    Table t = make();
    t.start(kGame, d.p);
    CHECK(!t.poll(1));
    d.put("changes.txt", "tonescale = 4\n");
    CHECK(!t.poll(1.5));                                                    // looks once a second
    CHECK(t.poll(3));
    CHECK(t.change(1).v[0] == 4.0f);
    const uint64_t g = t.generation();
    CHECK(!t.poll(5));
    CHECK(t.set(0, {0}));
    CHECK(!t.poll(7));                                                      // its own writing is no edit
    d.put("changes.txt", "tonescale = \n");                                 // half written: what was in force stays
    CHECK(!t.poll(9));
    CHECK(t.change(1).v[0] == 4.0f && !t.file_error().empty());
    d.put("changes.txt", "tonescale = 5\nnothing = 1\n");
    CHECK(t.poll(11));
    CHECK(t.change(1).v[0] == 5.0f && !t.change(0).on && !t.file_error().empty() && t.generation() > g);
    fs::remove(d.p / "changes.txt");
    CHECK(t.poll(13));
    CHECK(t.change_count() == 0 && t.file_error().empty());
}

NXTEST(numbers_read_back_as_they_were) {
    for (float v : {0.1f, 1.0f / 3, 16777216.0f, 1e-9f, -2.5f, 0.0f}) {
        std::vector<Entry> e;
        REQUIRE(reads("x = " + number_text(v), &e));
        CHECK(e.size() == 1 && e[0].v[0] == v);
    }
    CHECK_EQ(number_text(2.1f), std::string("2.1"));
}

NXTEST(zero_has_no_sign) {
    Folder d;
    Table t = make();
    t.start(kGame, d.p);
    CHECK(t.set(2, {-0.0f}));
    CHECK(!std::signbit(t.change(2).v[0]));
    CHECK_EQ(number_text(-0.0f), std::string("0"));
}
