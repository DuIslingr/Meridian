// SPDX-License-Identifier: GPL-3.0-or-later
// The game's graphics settings (/monolib/shader/lib_nx.*), changed while it runs. The settings menu's "Advanced" page and the files in
// graphics_config/ beside nxrt.ini say what to change (nxrt/setting_table.h); a port brings the list of settings, their places and a Layout.
//
// The game reads the file once into an object, the manager. Most values lie together in it, and each 3D view has a copy of that part, made
// when the view is made; the renderer draws from the copy. (An older engine reads the file straight into the first view: manager = 0.)
//   read         the file was just read: takes note of the game's own values, then writes the changes, before any view is made.
//   new_view     a view was just given a new copy: what was known about the old one is forgotten.
//   prepare      entry of (renderer, view), which prepares a view for drawing, every frame: the changes go into its copy here ...
//   after_scene  ... and again after the scene, the weather and the time of day have written theirs into it.
//
// [<game>] graphics_config = false     the game's own values; the changes are kept, not used.
//
// A change is undone by writing back what the game had there, or has written there since. The switch of an effect (OffOnly) is only ever
// turned off in a view: a view that was made without the buffers of an effect, such as the characters in the menus, has it off, and it has to
// stay off there. An effect the game leaves off is turned on where the game reads its file, so from the next start on.
#pragma once
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/setting_table.h"

namespace nxrt::monolith::graphics_config {

using nxrt::settings::Change;
using nxrt::settings::Table;
using nxrt::settings::Value;

enum class In : uint8_t { None, View, Manager, Renderer };      // the object a setting lies in; None: not to be changed here
enum class As : uint8_t { Float, Int, Byte };
enum class When : uint8_t { Always, OffOnly };
struct Place { In in; uint32_t offset; As as; When when; };

struct Layout {
    const char* section;                // of nxrt.ini
    const nxrt::settings::Row* rows;
    const Place* places;                // as many as rows
    size_t count;
    const nxrt::settings::Group* groups;
    size_t group_count;
    const char* note;                   // the first lines of changes.txt

    uint32_t manager;                   // renderer: the manager; 0: the first view is where the file is read to
    uint32_t view;                      // manager: the values a view gets its copy of
    uint32_t views;                     // renderer: the views' copies, 8 pointers

    uint32_t read;                      // x19 = the renderer, or the manager if read_has_manager (whose first pointer is the renderer)
    bool read_has_manager;
    uint32_t new_view;                  // the view's number is at [x<new_view_reg> + new_view_offset]
    uint8_t new_view_reg;
    uint32_t new_view_offset;
    uint32_t prepare;                   // entry: x0 = renderer, w1 = view
    uint32_t after_scene;               // x19 = renderer, w20 = view, or
    uint32_t after_scene_view;          //   if not 0: the number is at [x19 + this]
};
inline constexpr uint32_t kViewCount = 8;
inline const Layout* g_layout = nullptr;
inline const Place& place(size_t i) { return g_layout->places[i]; }

inline size_t size_of(size_t row) { return place(row).as == As::Byte ? 1 : 4u * static_cast<unsigned>(nxrt::settings::count_of(g_layout->rows[row].kind)); }

inline Value read_value(size_t row, const uint8_t* p) {
    Value v{};
    const size_t n = size_of(row);
    if (place(row).as == As::Byte) {
        v[0] = *p ? 1.0f : 0.0f;
    } else if (place(row).as == As::Int) {
        int32_t i;
        std::memcpy(&i, p, 4);
        v[0] = static_cast<float>(i);
    } else {
        std::memcpy(v.data(), p, n);
    }
    return v;
}
inline void to_bytes(size_t row, const Value& v, uint8_t (&out)[16]) {
    if (place(row).as == As::Byte) {
        out[0] = v[0] != 0.0f;
    } else if (place(row).as == As::Int) {
        const int32_t i = static_cast<int32_t>(v[0]);
        std::memcpy(out, &i, 4);
    } else {
        std::memcpy(out, v.data(), size_of(row));
    }
}

// One object of the game with settings in it, and what was written over the game's values there.
class Target {
public:
    // `origin`: where the object was copied from, if it was: a value of ours found in a fresh copy stands for the game's value there.
    void write(uint8_t* base, In in, uint32_t shift, const std::vector<Change>& changes, const Target* origin) {
        if (base != base_) {
            base_ = base;
            over_.assign(g_layout->count, {});
            count_ = 0;
        }
        if (!base) return;
        const bool wanted = !changes.empty();
        if (!wanted && !count_) return;
        for (size_t i = 0; i < g_layout->count; ++i) {
            const Place& pl = place(i);
            if (pl.in != in) continue;
            Over& o = over_[i];
            // The object the views are copied from keeps its switch, so that a new view gets the buffers of the effect.
            const bool on = wanted && changes[i].on && (origin || pl.when != When::OffOnly);
            if (!on && !o.on) continue;
            uint8_t* const p = base + pl.offset + shift;
            const size_t n = size_of(i);
            if (!o.on || std::memcmp(p, o.ours, n) != 0) {
                std::memcpy(o.game, p, n);
                if (!o.on && origin && origin->over_.size() && origin->over_[i].on && std::memcmp(p, origin->over_[i].ours, n) == 0)
                    std::memcpy(o.game, origin->over_[i].game, n);
            }
            if (on) {
                to_bytes(i, changes[i].v, o.ours);
                std::memcpy(p, o.ours, n);
            } else {
                std::memcpy(p, o.game, n);
            }
            count_ += static_cast<int>(on) - static_cast<int>(o.on);
            o.on = on;
        }
    }

private:
    struct Over { bool on = false; uint8_t ours[16]{}, game[16]{}; };
    uint8_t* base_ = nullptr;
    std::vector<Over> over_;
    int count_ = 0;
};

struct State {
    explicit State(const Layout& l) : table(l.rows, l.count, l.groups, l.group_count, l.note, l.section, "graphics_config") {}
    Table table;
    std::mutex mu;                      // all below
    std::vector<Change> changes;        // in force; empty: none
    std::vector<uint8_t> made_on;       // OffOnly switches: whether views are made with the effect
    uint64_t table_gen = 0, config_gen = ~0ull;
    Target manager_view, manager, renderer, views[kViewCount];
};
inline State* g_s = nullptr;

inline uint8_t* pointer_at(const uint8_t* p) {
    uint8_t* v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
inline uint32_t number_at(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
inline uint8_t* reg(const ::Ctx* c, int i) { return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(c->x[i])); }
inline bool in_use() { return nxrt::config_get_bool(g_layout->section, "graphics_config", true); }

inline void refresh(State& s) {
    const uint64_t cg = nxrt::config_generation(), tg = s.table.generation();
    if (cg == s.config_gen && tg == s.table_gen) return;
    s.config_gen = cg;
    s.table_gen = tg;
    s.changes = in_use() ? s.table.changes() : std::vector<Change>(g_layout->count);
    bool any = false;
    for (size_t i = 0; i < g_layout->count; ++i) {
        Change& ch = s.changes[i];
        if (place(i).when == When::OffOnly) {
            const bool want = (ch.on ? ch.v : s.table.game_value(i))[0] != 0.0f;
            ch = {!want && i < s.made_on.size() && s.made_on[i], {}};
        }
        any |= ch.on;
    }
    if (!any) s.changes.clear();
}
// While no view is made yet: the switches as the player wants them go where the views are copied from.
inline void switch_on_at_start(State& s, uint8_t* manager) {
    const bool use = in_use();
    s.made_on.assign(g_layout->count, 0);
    for (size_t i = 0; i < g_layout->count; ++i) {
        if (place(i).when != When::OffOnly) continue;
        uint8_t* const p = manager + g_layout->view + place(i).offset;
        if (const Change ch = s.table.change(i); use && ch.on && ch.v[0] != 0.0f) *p = 1;
        s.made_on[i] = *p != 0;
    }
}
inline void write_shared(State& s, uint8_t* renderer) {
    if (g_layout->manager) {
        uint8_t* const manager = pointer_at(renderer + g_layout->manager);
        s.manager_view.write(manager, In::View, g_layout->view, s.changes, nullptr);
        s.manager.write(manager, In::Manager, 0, s.changes, nullptr);
    }
    s.renderer.write(renderer, In::Renderer, 0, s.changes, nullptr);
}
inline void write_view(State& s, uint8_t* renderer, uint32_t view) {
    if (view < kViewCount) s.views[view].write(pointer_at(renderer + g_layout->views + 8 * view), In::View, 0, s.changes, &s.manager_view);
}

inline std::vector<Value> game_values(const uint8_t* renderer, const uint8_t* manager) {
    std::vector<Value> v(g_layout->count);
    for (size_t i = 0; i < g_layout->count; ++i) {
        const Place& pl = place(i);
        if (pl.in == In::None) continue;
        v[i] = read_value(i, (pl.in == In::Renderer ? renderer : manager) + pl.offset + (pl.in == In::View ? g_layout->view : 0));
    }
    return v;
}

inline void take_edits(State& s) {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (s.table.poll(now)) NXLOG_I(g_layout->section, "graphics_config/changes.txt was edited: %d settings changed", s.table.change_count());
    refresh(s);
}

inline void on_read(::Ctx* c, uint64_t, void*) {
    uint8_t *renderer = reg(c, 19), *manager;
    if (g_layout->read_has_manager) manager = renderer, renderer = pointer_at(manager);
    else manager = pointer_at(renderer + (g_layout->manager ? g_layout->manager : g_layout->views));
    State& s = *g_s;
    std::lock_guard lk(s.mu);
    const std::filesystem::path ini(nxrt::config_file_path());
    s.table.start(game_values(renderer, manager), ini.parent_path() / "graphics_config");
    s.manager_view = s.manager = s.renderer = {};
    for (Target& t : s.views) t = {};
    s.changes.clear();
    s.config_gen = ~0ull;
    switch_on_at_start(s, manager);
    refresh(s);
    if (g_layout->manager) {        // the renderer may not have its pointer to it yet
        s.manager_view.write(manager, In::View, g_layout->view, s.changes, nullptr);
        s.manager.write(manager, In::Manager, 0, s.changes, nullptr);
    }
    s.renderer.write(renderer, In::Renderer, 0, s.changes, nullptr);
    NXLOG_I(g_layout->section, "graphics settings: %zu read by the game, %d changed%s", g_layout->count, s.table.change_count(),
            s.changes.empty() ? " (none in use)" : "");
    if (const std::string e = s.table.file_error(); !e.empty()) NXLOG_W(g_layout->section, "graphics_config/changes.txt: %s", e.c_str());
}
inline void on_new_view(::Ctx* c, uint64_t, void*) {
    const uint32_t view = number_at(reg(c, g_layout->new_view_reg) + g_layout->new_view_offset);
    std::lock_guard lk(g_s->mu);
    if (view < kViewCount) g_s->views[view] = {};
}
inline int on_prepare(::Ctx* c, uint64_t, void*) {
    State& s = *g_s;
    if (!s.table.ready()) return 0;
    std::lock_guard lk(s.mu);
    take_edits(s);
    write_shared(s, reg(c, 0));
    write_view(s, reg(c, 0), static_cast<uint32_t>(c->x[1]));
    return 0;
}
inline void after_scene(::Ctx* c, uint64_t, void*) {
    State& s = *g_s;
    if (!s.table.ready()) return;
    std::lock_guard lk(s.mu);
    if (!g_layout->prepare) take_edits(s);      // the only place that looks every frame
    else if (s.changes.empty()) return;
    write_view(s, reg(c, 19), g_layout->after_scene_view ? number_at(reg(c, 19) + g_layout->after_scene_view) : static_cast<uint32_t>(c->x[20]));
}

// `layout` must stay where it is.
inline void install(uint64_t main_base, const Layout& layout) {
    g_layout = &layout;
    static State state(layout);
    g_s = &state;
    nxrt::settings::set_table(&state.table);
    nxrt::hook_add_inline(main_base + layout.read, on_read);
    if (layout.new_view) nxrt::hook_add_inline(main_base + layout.new_view, on_new_view);
    if (layout.prepare) nxrt::hook_add_entry(main_base + layout.prepare, on_prepare);
    nxrt::hook_add_inline(main_base + layout.after_scene, after_scene);
}

}  // namespace nxrt::monolith::graphics_config
