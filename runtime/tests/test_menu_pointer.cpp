// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/menu_pointer.h"

#include <deque>

#include "test_framework.h"

NXTEST_GROUP(menu_pointer)

using namespace nxrt::input;

namespace {
// A menu like the game's: rows x cols entries under one part, a frame every `frame` ms, the look follows the stick `lag` frames later.
struct Menu {
    int cols = 1, rows = 6, sel = 0, lag = 2, frame = 16, confirmed = -1, steps = 0;
    bool listens = true, nested = false, wraps = true;
    uint64_t base = 100;
    float x0 = 0.1f, y0 = 0.2f, w = 0.3f, h = 0.05f;
    uint32_t order = 10;
    int shown = 0;
    std::deque<int> late;
    int pdx = 0, pdy = 0;
    bool pa = false;

    void tick(int dx, int dy, bool a) {
        if (listens) {
            const int n = rows * cols;
            if (dy && !pdy) { ++steps; int s = sel - dy * cols; sel = s < 0 || s >= n ? (wraps ? (s + n) % n : sel) : s; }
            if (dx && !pdx && cols > 1) { ++steps; const int c = sel % cols + dx; if (c >= 0 && c < cols) sel += dx; }
            if (a && !pa) confirmed = sel;
        }
        pdx = dx; pdy = dy; pa = a;
        late.push_back(sel);
        while (static_cast<int>(late.size()) > lag) { shown = late.front(); late.pop_front(); }
    }
    Box cell(int i) const {
        const float x = x0 + w * static_cast<float>(i % cols), y = y0 + h * static_cast<float>(i / cols);
        return {x, y, x + w * 0.98f, y + h * 0.98f};
    }
    void parts(std::vector<Part>& out) const {
        Part root; root.id = base; root.order = order; root.box = {0, 0, 1, 1};
        out.push_back(root);
        for (int i = 0; i < rows * cols; ++i) {
            Part p; p.id = base + 1 + static_cast<uint64_t>(i); p.parent = base; p.kind = 7; p.box = cell(i); p.order = order + 1 + static_cast<uint32_t>(2 * i);
            const bool on = i == shown;
            if (!nested) {
                p.selectable = true; p.selected = on;
                if (on) { p.box.y0 -= h * 0.4f; p.box.y1 += h * 0.4f; }   // the glow
                out.push_back(p);
            } else {   // mc_List%02d/mc_Cursor: only the cursor part changes, and it is hidden in the other rows
                out.push_back(p);
                Part k; k.id = p.id + 50; k.parent = p.id; k.kind = 9; k.order = p.order + 1; k.selectable = true; k.selected = on; k.hidden = !on;
                if (on) k.box = p.box;
                out.push_back(k);
            }
        }
    }
};

struct Rig {
    std::vector<Menu*> menus;
    MenuPointer ptr;
    MenuPointer::In in;
    uint64_t t = 1000;
    int a_presses = 0;
    bool a_was = false;
    std::vector<MenuPointer::Event> events;
    explicit Rig(std::vector<Menu*> m) : menus(std::move(m)) { in.ours = true; in.inside = true; in.x = 0.9f; in.y = 0.9f; run(100); }
    void run(uint64_t ms) {
        for (const uint64_t end = t + ms; t < end; t += 4) {
            in.ms = t;
            std::vector<Part> parts;
            for (auto* m : menus) m->parts(parts);
            const auto o = ptr.poll(in, parts);
            if (o.event != MenuPointer::Event::None) events.push_back(o.event);
            if (o.a && !a_was) ++a_presses;
            a_was = o.a;
            for (auto* m : menus) if (t % static_cast<uint64_t>(m->frame) == 0) m->tick(o.dx, o.dy, o.a);
        }
    }
    void to(const Menu& m, int i) { in.x = m.cell(i).cx(); in.y = m.cell(i).cy(); }
    void click(uint64_t hold = 80) { in.left = true; run(hold); in.left = false; }
};

// The options screen: categories on the left, their options on the right. One pane has the selection at a time; the selected option shows
// an arrow on each side of its value.
struct Panes {
    int cat = 0, row = 0, focus = 0, value[7] = {5, 5, 5, 5, 5, 5, 5}, a_on = -1, moves = 0;
    bool pa = false, pb = false;
    int pdx = 0, pdy = 0;
    static Box cat_box(int i) { return {0.0f, 0.17f + 0.058f * static_cast<float>(i), 0.212f, 0.225f + 0.058f * static_cast<float>(i)}; }
    static Box row_box(int i) { return {0.342f, 0.224f + 0.075f * static_cast<float>(i), 0.916f, 0.299f + 0.075f * static_cast<float>(i)}; }
    static Box arrow(int i, bool right) { const float x = right ? 0.87f : 0.692f; return {x, row_box(i).y0, x + 0.045f, row_box(i).y1}; }
    void tick(const MenuPointer::Out& o) {
        const int dy = o.dy && !pdy ? -o.dy : 0, dx = o.dx && !pdx ? o.dx : 0;
        moves += (dx != 0) + (dy != 0);
        if (focus) { row = std::clamp(row + dy, 0, 6); value[row] = std::clamp(value[row] + dx, 0, 10); }
        else cat = std::clamp(cat + dy, 0, 4);
        if (o.a && !pa) { if (focus) a_on = row; else { focus = 1; row = 0; } }
        if (o.b && !pb) focus = 0;
        pa = o.a; pb = o.b; pdx = o.dx; pdy = o.dy;
    }
    void parts(std::vector<Part>& v) const {
        auto add = [&](uint64_t id, uint64_t parent, uint64_t kind, Box b) -> Part& {
            Part p; p.id = id; p.parent = parent; p.kind = kind; p.box = b; p.order = static_cast<uint32_t>(v.size() + 1); v.push_back(p); return v.back();
        };
        add(1, 0, 0, {0, 0, 1, 1});
        add(2, 1, 0, {}); add(3, 1, 0, {});
        for (int i = 0; i < 5; ++i) { Part& p = add(10 + static_cast<uint64_t>(i), 2, 100 + static_cast<uint64_t>(i), cat_box(i)); p.selectable = true; p.selected = !focus && i == cat; }
        for (int i = 0; i < 7; ++i) {
            const uint64_t id = 20 + static_cast<uint64_t>(i);
            { Part& p = add(id, 3, 200 + static_cast<uint64_t>(i), row_box(i)); p.selectable = true; p.selected = focus && i == row; }
            if (!focus || i != row) continue;
            add(40, id, 0, {});
            for (const bool r : {false, true}) {
                Part& p = add(r ? 42 : 41, 40, 300, arrow(i, r));
                p.selectable = true;
                p.selected = r ? value[i] < 10 : value[i] > 0;
                p.disabled = !p.selected;
            }
        }
    }
};
struct PaneRig {
    Panes p;
    MenuPointer ptr;
    MenuPointer::In in;
    uint64_t t = 1000;
    MenuPointer::Event last = MenuPointer::Event::None;
    PaneRig() { in.ours = in.inside = true; in.x = 0.95f; in.y = 0.95f; run(100); }
    void run(uint64_t ms) {
        for (const uint64_t end = t + ms; t < end; t += 16) {
            in.ms = t;
            std::vector<Part> v;
            p.parts(v);
            const auto o = ptr.poll(in, v);
            if (o.event != MenuPointer::Event::None) last = o.event;
            p.tick(o);
        }
    }
    void click(const Box& b, uint64_t after = 1500) { in.x = b.cx(); in.y = b.cy(); in.left = true; run(80); in.left = false; run(after); }
};
}  // namespace

NXTEST(an_arrow_changes_the_value_by_one_step_each_click) {
    PaneRig r;
    r.p.focus = 1; r.p.row = 2;
    r.click(Panes::arrow(2, true), 200);
    CHECK_EQ(r.p.value[2], 6);
    CHECK(r.last == MenuPointer::Event::Arrow);
    r.click(Panes::arrow(2, false), 200);
    r.click(Panes::arrow(2, false), 200);
    CHECK_EQ(r.p.value[2], 4);
    CHECK_EQ(r.p.a_on, -1);
    CHECK_EQ(r.p.row, 2);
}

NXTEST(an_arrow_stays_pressed_with_the_button) {
    PaneRig r;
    r.p.focus = 1;
    const Box b = Panes::arrow(0, true);
    r.in.x = b.cx(); r.in.y = b.cy(); r.in.left = true;
    r.run(800);
    CHECK_EQ(r.p.pdx, 1);
    r.in.left = false;
    r.run(50);
    CHECK_EQ(r.p.pdx, 0);
}

NXTEST(an_arrow_at_the_end_of_the_range_does_nothing) {
    PaneRig r;
    r.p.focus = 1; r.p.value[0] = 10;
    r.run(50);
    r.click(Panes::arrow(0, true), 1500);
    CHECK(r.last == MenuPointer::Event::ArrowEnd);
    CHECK_EQ(r.p.value[0], 10);
    CHECK_EQ(r.p.a_on, -1);
    r.click(Panes::arrow(0, false), 200);
    CHECK_EQ(r.p.value[0], 9);
}

NXTEST(hovering_an_arrow_does_not_move_anything) {
    PaneRig r;
    r.p.focus = 1; r.p.row = 3;
    for (const bool right : {false, true}) { const Box b = Panes::arrow(3, right); r.in.x = b.cx(); r.in.y = b.cy(); r.run(1000); }
    CHECK_EQ(r.p.moves, 0);
    CHECK_EQ(r.p.value[3], 5);
}

NXTEST(a_click_in_the_right_pane_goes_in_and_to_the_entry) {
    PaneRig r;
    r.p.cat = 1;
    r.click(Panes::row_box(4), 2500);
    CHECK_EQ(r.p.focus, 1);
    CHECK_EQ(r.p.row, 4);
    CHECK_EQ(r.p.cat, 1);
}

NXTEST(a_click_in_the_left_pane_goes_back_and_to_the_entry) {
    PaneRig r;
    r.p.focus = 1; r.p.row = 3; r.p.cat = 0;
    r.click(Panes::cat_box(3), 2500);
    CHECK_EQ(r.p.cat, 3);
    CHECK_EQ(r.p.a_on, -1);
    CHECK_EQ(r.p.focus, 1);   // and into it, as a click on a category does
}

NXTEST(beside_a_list_a_click_does_nothing) {
    PaneRig r;
    r.p.focus = 1;
    r.click({0.96f, 0.3f, 0.99f, 0.4f});
    r.click({0.5f, 0.05f, 0.6f, 0.1f});
    CHECK(r.last == MenuPointer::Event::ClickNowhere);
    CHECK_EQ(r.p.a_on, -1);
    CHECK_EQ(r.p.focus, 1);
}

NXTEST(a_message_across_the_menu_is_confirmed) {
    std::vector<Part> v;
    Panes p;
    p.parts(v);
    const auto put = [&](uint64_t id, uint64_t parent, Box b) { Part q; q.id = id; q.parent = parent; q.box = b; v.push_back(q); };
    put(90, 1, {});
    put(91, 90, {0.205f, 0.42f, 0.795f, 0.58f});
    const PartTree t(v);
    CHECK(t.active().found());
    CHECK(t.message_at(0.5f, 0.52f));
    CHECK(!t.message_at(0.5f, 0.7f));
}

NXTEST(hover_moves_the_selection_to_the_entry) {
    Menu m;
    Rig r({&m});
    r.to(m, 4);
    r.run(1200);
    CHECK_EQ(m.sel, 4);
    CHECK_EQ(m.steps, 4);
    CHECK_EQ(r.a_presses, 0);
    r.to(m, 1);
    r.run(1200);
    CHECK_EQ(m.sel, 1);
    CHECK_EQ(m.steps, 7);
}

NXTEST(a_click_confirms_the_entry_under_the_pointer_only) {
    Menu m;
    Rig r({&m});
    r.to(m, 3);
    r.click(40);          // before the selection could follow
    r.run(1500);
    CHECK_EQ(m.confirmed, 3);
    CHECK_EQ(r.a_presses, 1);
    r.to(m, 3);
    m.confirmed = -1;
    r.click();
    r.run(300);
    CHECK_EQ(m.confirmed, 3);
    CHECK_EQ(r.a_presses, 2);
}

NXTEST(works_at_30_frames_with_a_slow_answer) {
    Menu m;
    m.frame = 32; m.lag = 4;
    Rig r({&m});
    r.to(m, 5);
    r.run(2500);
    CHECK_EQ(m.sel, 5);
    CHECK_EQ(m.steps, 5);
}

NXTEST(a_grid_is_walked_down_then_across) {
    Menu m;
    m.cols = 4; m.rows = 3; m.w = 0.1f; m.h = 0.12f;
    Rig r({&m});
    r.to(m, 11);
    r.run(2000);
    CHECK_EQ(m.sel, 11);
    r.to(m, 4);
    r.click();
    r.run(2000);
    CHECK_EQ(m.confirmed, 4);
}

NXTEST(rows_with_a_cursor_part_of_their_own) {
    Menu m;
    m.nested = true;
    Rig r({&m});
    r.to(m, 2);
    r.click();
    r.run(1500);
    CHECK_EQ(m.confirmed, 2);
}

NXTEST(beside_the_entries_a_click_does_nothing_once_the_menu_is_in_use) {
    Menu m;
    Rig r({&m});
    r.to(m, 2);
    r.run(900);
    r.in.x = 0.8f; r.in.y = 0.9f;
    r.click();
    r.run(300);
    CHECK_EQ(r.a_presses, 0);
    CHECK(r.events.back() == MenuPointer::Event::ClickNowhere);
}

NXTEST(without_entries_a_click_is_the_confirm_button) {
    Menu none;
    none.rows = 0;
    Rig r({&none});
    r.click();
    r.run(200);
    CHECK_EQ(r.a_presses, 1);
}

NXTEST(a_dialog_in_front_gets_the_pointer) {
    Menu back, front;
    back.listens = false;
    front.base = 500; front.order = 1000; front.rows = 2; front.y0 = 0.3f;
    Rig r({&back, &front});
    r.to(front, 1);
    r.click();
    r.run(900);
    CHECK_EQ(front.confirmed, 1);
}

NXTEST(a_menu_that_does_not_react_is_left_alone) {
    Menu m;
    m.listens = false;
    Rig r({&m});
    r.to(m, 4);
    r.run(3000);
    CHECK(!r.events.empty() && r.events.back() == MenuPointer::Event::GaveUp);
    int moving = 0;
    for (int i = 0; i < 100; ++i) { r.in.ms = r.t += 4; std::vector<Part> p; m.parts(p); const auto o = r.ptr.poll(r.in, p); moving += o.dx || o.dy; }
    CHECK_EQ(moving, 0);
}

NXTEST(the_keys_take_over_until_the_mouse_moves) {
    Menu m;
    Rig r({&m});
    r.to(m, 4);
    r.run(20);
    r.in.other_input = true;
    r.run(50);
    r.in.other_input = false;
    const int at = m.sel;
    r.run(800);
    CHECK(m.sel - at <= 1);
    r.in.x += 0.01f;
    r.run(1200);
    CHECK_EQ(m.sel, 4);
}

NXTEST(a_resting_mouse_does_not_fight_a_selection_the_game_moved) {
    Menu m;
    Rig r({&m});
    r.to(m, 3);
    r.run(1200);
    m.sel = 0;
    r.run(800);
    CHECK_EQ(m.sel, 0);
}

NXTEST(an_entry_covers_what_the_parts_inside_it_draw) {
    std::vector<Part> v;
    auto add = [&](uint64_t id, uint64_t parent, Box b, bool hidden = false) { Part p; p.id = id; p.parent = parent; p.box = b; p.hidden = hidden; p.kind = 1; v.push_back(p); return &v.back(); };
    v.reserve(16);
    add(1, 0, {});
    auto* a = add(2, 1, {}); a->selectable = a->selected = true;
    auto* b = add(3, 1, {}); b->selectable = true;
    add(4, 2, {0.1f, 0.10f, 0.2f, 0.15f});
    add(5, 3, {0.1f, 0.20f, 0.2f, 0.25f});
    add(6, 5, {0.2f, 0.20f, 0.4f, 0.25f});
    add(7, 3, {0.4f, 0.20f, 0.9f, 0.25f}, true);   // hidden: not part of it
    const PartTree t(v);
    const auto none = [](uint64_t) { return false; };
    CHECK_EQ(find_entry(t, 0.35f, 0.22f, none).row, uint64_t{3});
    CHECK(!find_entry(t, 0.5f, 0.22f, none).found());
    CHECK(find_entry(t, 0.15f, 0.12f, none).selected());
}

// Prompts and the title menu.
namespace {
struct Screen {
    std::vector<Part> v;
    Part& add(uint64_t id, uint64_t parent, Box b = {}, uint64_t buttons = 0) {
        Part p; p.id = id; p.parent = parent; p.box = b; p.buttons = buttons; p.order = static_cast<uint32_t>(v.size() + 1); v.push_back(p); return v.back();
    }
    // One frame with the mouse button up, then a press at x, y.
    MenuPointer::Out click(float x, float y) const {
        MenuPointer m;
        MenuPointer::In in;
        in.ours = in.inside = true; in.ms = 1000; in.x = x; in.y = y;
        m.poll(in, v);
        in.ms += 16; in.left = true;
        return m.poll(in, v);
    }
};
constexpr uint64_t kA = 1, kB = 2, kX = 4, kL = 64, kR = 128, kZL = 256, kPlus = 1024, kMinus = 2048;
Box at(float x, float w, float y = 0.95f, float h = 0.04f) { return {x, y, x + w, y + h}; }
}  // namespace

NXTEST(a_click_on_a_prompt_or_its_text_is_that_button) {
    Screen s;
    s.add(1, 0);
    s.add(10, 1); s.add(11, 10, at(0.60f, 0.022f), kA); s.add(12, 10); s.add(13, 12, at(0.625f, 0.08f));   // the text one level down
    s.add(20, 1); s.add(21, 20, at(0.72f, 0.022f), kB); s.add(22, 20, at(0.745f, 0.20f));
    s.add(30, 1); s.add(31, 30, at(0.84f, 0.022f), kPlus); s.add(32, 30, at(0.865f, 0.06f));
    CHECK_EQ(s.click(0.61f, 0.97f).buttons, kA);
    CHECK_EQ(s.click(0.69f, 0.97f).buttons, kA);
    CHECK_EQ(s.click(0.73f, 0.97f).buttons, kB);
    CHECK_EQ(s.click(0.80f, 0.97f).buttons, kB);
    CHECK_EQ(s.click(0.85f, 0.97f).buttons, kPlus);   // the empty end of the text before it does not count
    CHECK_EQ(s.click(0.90f, 0.97f).buttons, kPlus);
    CHECK_EQ(s.click(0.69f, 0.80f).buttons, uint64_t{0});
}

// The title of the game, positions from a run: the way to the expansion at the lower left, its text before the button and all of it on a panel, and
// INFORMATION at the lower right.
NXTEST(the_prompts_of_the_title_are_buttons_with_all_that_belongs_to_them) {
    Screen s;
    s.add(1, 0);
    s.add(2, 1);
    for (uint64_t i = 0; i < 2; ++i) {
        Part& row = s.add(20 + i, 2); row.selectable = true; row.selected = i == 1;
        const float y = 0.55f + 0.066f * static_cast<float>(i);
        s.add(30 + i, 20 + i, {0.247f, y, 0.753f, y + 0.067f});
    }
    s.add(40, 1); s.add(41, 40, {0.019f, 0.726f, 0.331f, 0.993f});
    s.add(50, 40); s.add(51, 50, {0.019f, 0.726f, 0.331f, 0.993f}); s.add(52, 50, {0.270f, 0.882f, 0.295f, 0.926f}, kPlus);
    s.add(53, 50, {0.270f, 0.882f, 0.295f, 0.926f}, kPlus); s.add(54, 50, {0.112f, 0.838f, 0.237f, 0.859f});
    s.add(60, 1); s.add(61, 60, {0.848f, 0.893f, 0.989f, 0.940f}); s.add(62, 60, {0.770f, 0.906f, 0.982f, 0.927f});
    s.add(63, 60, {0.848f, 0.897f, 0.870f, 0.936f}, kMinus);
    for (const auto& [x, y] : {std::pair{0.275f, 0.894f}, {0.207f, 0.850f}, {0.150f, 0.825f}, {0.155f, 0.856f}}) CHECK_EQ(s.click(x, y).buttons, kPlus);
    for (const auto& [x, y] : {std::pair{0.879f, 0.921f}, {0.861f, 0.925f}, {0.970f, 0.915f}}) CHECK_EQ(s.click(x, y).buttons, kMinus);
    CHECK_EQ(s.click(0.5f, 0.65f).buttons, uint64_t{0});
    CHECK_EQ(s.click(0.6f, 0.9f).buttons, uint64_t{0});
}

NXTEST(a_window_with_entries_and_a_button_is_no_button) {
    Screen s;
    s.add(1, 0); s.add(10, 1);
    s.add(11, 10, {0.35f, 0.40f, 0.65f, 0.60f}); s.add(12, 10, {0.62f, 0.55f, 0.642f, 0.59f}, kB);
    s.add(2, 10);
    for (uint64_t i = 0; i < 2; ++i) {
        Part& row = s.add(20 + i, 2); row.selectable = true; row.selected = i == 0;
        const float y = 0.42f + 0.06f * static_cast<float>(i);
        s.add(30 + i, 20 + i, {0.37f, y, 0.60f, y + 0.05f});
    }
    CHECK_EQ(s.click(0.63f, 0.57f).buttons, kB);
    CHECK_EQ(s.click(0.45f, 0.505f).buttons, uint64_t{0});
    // And a text between two buttons belongs to the one before it.
    Screen t;
    t.add(1, 0); t.add(11, 1, at(0.60f, 0.022f), kA); t.add(12, 1, at(0.625f, 0.08f)); t.add(13, 1, at(0.71f, 0.022f), kB);
    CHECK_EQ(t.click(0.66f, 0.97f).buttons, kA);
    CHECK_EQ(t.click(0.72f, 0.97f).buttons, kB);
}

NXTEST(two_buttons_with_a_plus_go_together_and_tabs_do_not) {
    Screen s;
    s.add(1, 0);
    s.add(10, 1);
    s.add(11, 10, at(0.10f, 0.022f), kZL); s.add(12, 10, at(0.125f, 0.012f)); s.add(13, 10, at(0.14f, 0.022f), kX); s.add(14, 10, at(0.165f, 0.1f));
    s.add(20, 1);
    s.add(21, 20, at(0.40f, 0.022f, 0.1f), kL); s.add(22, 20, at(0.44f, 0.15f, 0.1f)); s.add(23, 20, at(0.62f, 0.022f, 0.1f), kR);
    CHECK_EQ(s.click(0.11f, 0.97f).buttons, kZL | kX);
    CHECK_EQ(s.click(0.20f, 0.97f).buttons, kZL | kX);
    CHECK_EQ(s.click(0.41f, 0.12f).buttons, kL);
    CHECK_EQ(s.click(0.63f, 0.12f).buttons, kR);
}

NXTEST(a_prompt_stays_pressed_with_the_mouse_button_and_a_tap_is_long_enough) {
    Screen s;
    s.add(1, 0); s.add(11, 1, at(0.6f, 0.022f), kA); s.add(12, 1, at(0.625f, 0.1f));
    MenuPointer m;
    MenuPointer::In in;
    in.ours = in.inside = true; in.x = 0.61f; in.y = 0.97f;
    const auto step = [&](uint64_t ms, bool left) { in.ms = ms; in.left = left; return m.poll(in, s.v).buttons; };
    step(1000, false);
    CHECK_EQ(step(1016, true), kA);
    CHECK_EQ(step(2500, true), kA);
    CHECK_EQ(step(2516, false), uint64_t{0});
    CHECK_EQ(step(3000, true), kA);
    CHECK_EQ(step(3008, false), kA);
    CHECK_EQ(step(3120, false), uint64_t{0});
}

NXTEST(a_hidden_prompt_and_the_row_around_one_are_no_button) {
    Screen s;
    s.add(1, 0);
    s.add(10, 1).hidden = true; s.add(11, 10, at(0.6f, 0.022f), kB); s.add(12, 10, at(0.625f, 0.1f));
    for (uint64_t i = 0; i < 3; ++i) {
        const float y = 0.2f + 0.08f * static_cast<float>(i);
        Part& row = s.add(20 + i, 2); row.selectable = true; row.selected = i == 1;
        s.add(40 + i, 20 + i, {0.1f, y, 0.4f, y + 0.07f});
    }
    s.add(2, 1);
    s.add(50, 21); s.add(51, 50, {0.35f, 0.295f, 0.37f, 0.335f}, kX);
    CHECK_EQ(s.click(0.61f, 0.97f).buttons, uint64_t{0});
    CHECK_EQ(s.click(0.36f, 0.31f).buttons, kX);
    const auto o = s.click(0.2f, 0.31f);
    CHECK_EQ(o.buttons, uint64_t{0});
    CHECK(o.event == MenuPointer::Event::ClickSelected);
}

// Sizes from the game: a row's text is 0.07 high and 0.066 from the next, its glow 0.43 high and hangs down from it.
NXTEST(title_rows_are_where_their_text_is_not_their_glow) {
    Screen s;
    s.add(1, 0); s.add(2, 1);
    for (uint64_t i = 0; i < 2; ++i) {
        const float d = 0.066f * static_cast<float>(i);
        Part& row = s.add(10 + i, 2); row.selectable = true; row.selected = i == 0;
        s.add(20 + 4 * i, 10 + i, {0.379f, 0.549f + d, 0.621f, 0.620f + d});
        s.add(21 + 4 * i, 10 + i, {0.219f, 0.568f + d, 0.781f, 0.599f + d});
        s.add(22 + 4 * i, 10 + i, {0.431f, 0.528f + d, 0.675f, 0.961f + d});
        s.add(23 + 4 * i, 10 + i, {0.416f, 0.543f + d, 0.600f, 0.863f + d});
    }
    const auto first = s.click(0.5f, 0.584f), second = s.click(0.591f, 0.666f);
    CHECK(first.event == MenuPointer::Event::ClickSelected);
    CHECK_EQ(first.entry.row, uint64_t{10});
    CHECK(second.event == MenuPointer::Event::ClickElsewhere);
    CHECK_EQ(second.entry.row, uint64_t{11});
    CHECK(s.click(0.5f, 0.85f).event == MenuPointer::Event::ClickNowhere);
}

// A window over the whole picture, and the pane the selection came from.
namespace {
// Three rows (10..12) with the second selected, and a piece that fills the picture drawn before or after them.
Screen covered_menu(bool in_front) {
    Screen s;
    s.add(1, 0);
    if (!in_front) s.add(90, 1, {0, 0, 1, 1});
    for (uint64_t i = 0; i < 3; ++i) {
        const float y = 0.5f + 0.08f * static_cast<float>(i);
        Part& row = s.add(10 + i, 1); row.selectable = true; row.selected = i == 1;
        s.add(20 + i, 10 + i, {0.3f, y, 0.7f, y + 0.07f});
    }
    if (in_front) s.add(90, 1, {0, 0, 1, 1});
    return s;
}
}  // namespace

NXTEST(a_click_on_a_window_over_the_whole_menu_confirms_it) {
    const Screen front = covered_menu(true), back = covered_menu(false);
    for (const float y : {0.95f, 0.69f}) {   // beside the rows and where one lies behind the window
        const auto o = front.click(0.5f, y);
        CHECK(o.event == MenuPointer::Event::ClickPlain);
        CHECK(o.a);
    }
    CHECK(back.click(0.5f, 0.95f).event == MenuPointer::Event::ClickNowhere);
    CHECK(back.click(0.5f, 0.69f).event == MenuPointer::Event::ClickElsewhere);
}

NXTEST(what_is_in_front_is_known_in_the_middle_of_a_frame) {
    // Frame 2 has begun: the parts drawn first have new orders, the others still those of frame 1.
    for (const bool in_front : {false, true}) {
        const Screen whole = covered_menu(in_front);
        for (size_t done = 0; done <= whole.v.size(); ++done) {
            Screen s = whole;
            for (size_t i = 0; i < s.v.size(); ++i) {
                Part& p = s.v[i];
                p.frame = 1;
                if (i < done) { p.order0 = p.order; p.frame0 = 1; p.order += 100; p.frame = 2; }
            }
            CHECK(s.click(0.5f, 0.95f).event == (in_front ? MenuPointer::Event::ClickPlain : MenuPointer::Event::ClickNowhere));
        }
    }
}

// The same for two lists that lie over each other: the one in front is clicked, whatever part of the frame has been drawn.
NXTEST(the_list_in_front_is_clicked_in_the_middle_of_a_frame) {
    Screen whole;
    whole.add(1, 0);
    for (uint64_t list = 0; list < 2; ++list) {
        whole.add(100 + 100 * list, 1);
        for (uint64_t i = 0; i < 3; ++i) {
            const float y = 0.5f + 0.08f * static_cast<float>(i);
            Part& row = whole.add(101 + 100 * list + i, 100 + 100 * list); row.selectable = true; row.selected = i == 1;
            row.box = {0.3f, y, 0.7f, y + 0.07f};
        }
    }
    for (size_t done = 0; done <= whole.v.size(); ++done) {
        Screen s = whole;
        for (size_t i = 0; i < s.v.size(); ++i) {
            Part& p = s.v[i];
            p.frame = 1;
            if (i < done) { p.order0 = p.order; p.frame0 = 1; p.order += 100; p.frame = 2; }
        }
        CHECK_EQ(s.click(0.5f, 0.69f).entry.row, uint64_t{203});
    }
}

NXTEST(a_confirm_forgets_the_entry_clicked_before) {
    Screen s = covered_menu(false);
    MenuPointer m;
    MenuPointer::In in;
    in.ours = in.inside = true; in.ms = 1000; in.x = 0.5f; in.y = 0.69f;
    m.poll(in, s.v);
    in.ms += 16; in.left = true;
    CHECK(m.poll(in, s.v).event == MenuPointer::Event::ClickElsewhere);   // the menu does not answer yet
    in.ms += 16; in.left = false;
    m.poll(in, s.v);
    in.ms += 16; in.left = true; in.y = 0.61f;
    CHECK(m.poll(in, s.v).event == MenuPointer::Event::ClickSelected);
    in.left = false;
    for (int i = 0; i < 60; ++i) {
        in.ms += 16;
        const auto o = m.poll(in, s.v);
        CHECK(o.dy == 0 && o.event == MenuPointer::Event::None);
    }
}

NXTEST(a_menu_that_follows_the_stick_behind_a_tint_is_still_a_menu) {
    Screen s = covered_menu(true);
    MenuPointer m;
    MenuPointer::In in;
    in.ours = in.inside = true; in.ms = 1000; in.x = 0.5f; in.y = 0.95f;
    m.poll(in, s.v);
    in.y = 0.69f;
    for (int i = 0; i < 60; ++i) {
        in.ms += 16;
        if (m.poll(in, s.v).dy < 0) for (Part& p : s.v) if (p.selectable) p.selected = p.id == 12;
    }
    in.y = 0.54f; in.ms += 16; in.left = true;
    CHECK(m.poll(in, s.v).event == MenuPointer::Event::ClickElsewhere);
}

namespace {
// Options: the categories at the left (100), the settings at the right (200); back leads from right to left.
struct TwoPanes {
    Screen s;
    MenuPointer m;
    MenuPointer::In in;
    int left = 1, right = -1, backs = 0, confirms = 0;
    bool b = false;
    TwoPanes() { in.ours = in.inside = true; in.ms = 1000; build(); }
    void build() {
        s.v.clear();
        s.add(1, 0); s.add(100, 1); s.add(200, 1);
        for (int i = 0; i < 4; ++i) {
            const float y = 0.2f + 0.06f * static_cast<float>(i);
            Part& l = s.add(101 + static_cast<uint64_t>(i), 100); l.selectable = true; l.kind = 1; l.selected = right < 0 && i == left;
            s.add(111 + static_cast<uint64_t>(i), 101 + static_cast<uint64_t>(i), {0.02f, y, 0.21f, y + 0.055f});
            Part& r = s.add(201 + static_cast<uint64_t>(i), 200); r.selectable = true; r.kind = 2; r.selected = i == right;
            s.add(211 + static_cast<uint64_t>(i), 201 + static_cast<uint64_t>(i), {0.34f, y, 0.9f, y + 0.055f});
        }
    }
    MenuPointer::Out step(float x, float y, bool down = false) {
        in.ms += 16; in.x = x; in.y = y; in.left = down;
        const auto o = m.poll(in, s.v);
        if (o.b && !b) { ++backs; if (right >= 0) right = -1; }
        if (o.a) ++confirms;
        b = o.b;
        if (o.dy && in.ms - moved > 200) { int& at = right < 0 ? left : right; at = std::clamp(at - o.dy, 0, 3); moved = in.ms; }
        build();
        return o;
    }
    uint64_t moved = 0;
};
}  // namespace

NXTEST(pointing_at_the_pane_the_selection_came_from_goes_back_to_it) {
    TwoPanes t;
    t.step(0.1f, 0.28f); t.step(0.1f, 0.29f);   // the left pane is in use
    t.right = 0; t.build();                     // then the right one
    for (int i = 0; i < 20; ++i) t.step(0.5f, 0.22f + 0.0005f * static_cast<float>(i % 2));
    CHECK_EQ(t.backs, 0);
    for (int i = 0; i < 120; ++i) t.step(0.1f, 0.405f);
    CHECK_EQ(t.backs, 1);
    CHECK_EQ(t.right, -1);
    CHECK_EQ(t.left, 3);        // and the entry under the pointer is selected
    CHECK_EQ(t.confirms, 0);    // but not confirmed
}

NXTEST(passing_over_the_pane_or_one_never_used_presses_nothing) {
    TwoPanes t;
    t.step(0.1f, 0.28f); t.step(0.1f, 0.29f);
    t.right = 0; t.build();
    t.step(0.5f, 0.22f);
    for (int i = 0; i < 5; ++i) t.step(0.2f - 0.03f * static_cast<float>(i), 0.3f);
    for (int i = 0; i < 20; ++i) t.step(0.5f, 0.22f);
    CHECK_EQ(t.backs, 0);
    TwoPanes u;
    u.right = 0; u.build();
    for (int i = 0; i < 60; ++i) u.step(0.1f, 0.405f);
    CHECK_EQ(u.backs, 0);
}

namespace {
// The category under the pointer is clicked and the game goes into it.
TwoPanes entered() {
    TwoPanes t;
    t.step(0.1f, 0.28f); t.step(0.1f, 0.29f);
    CHECK(t.step(0.1f, 0.29f, true).event == MenuPointer::Event::ClickSelected);
    t.step(0.1f, 0.29f);
    t.right = 0; t.build();
    return t;
}
}  // namespace

NXTEST(on_the_way_from_a_clicked_category_to_its_settings_nothing_is_changed) {
    TwoPanes t = entered();
    for (int i = 0; i < 90; ++i) t.step(0.1f + 0.0005f * static_cast<float>(i), 0.29f);     // slowly, still on the one that was clicked
    CHECK_EQ(t.backs, 0);
    for (int i = 0; i < 40; ++i) t.step(0.145f + 0.0017f * static_cast<float>(i), 0.29f + 0.003f * static_cast<float>(i));   // over the two below
    CHECK_EQ(t.backs, 0);
    for (int i = 0; i < 30; ++i) t.step(0.4f, 0.405f);
    CHECK_EQ(t.backs, 0);
    CHECK_EQ(t.left, 1);
    CHECK(t.right >= 0);
}

NXTEST(staying_on_another_category_or_coming_back_to_the_pane_still_selects_there) {
    TwoPanes t = entered();
    for (int i = 0; i < 100; ++i) t.step(0.1f, 0.345f);    // 1.6 s on one and 1.6 s on the next
    for (int i = 0; i < 100; ++i) t.step(0.1f, 0.405f);
    CHECK_EQ(t.backs, 0);
    for (int i = 0; i < 100; ++i) t.step(0.1f + 0.002f * static_cast<float>(i % 3), 0.405f);   // a hand that is not quite still
    CHECK_EQ(t.backs, 1);
    CHECK_EQ(t.left, 3);
    TwoPanes u = entered();
    for (int i = 0; i < 10; ++i) u.step(0.5f, 0.29f);
    for (int i = 0; i < 20; ++i) u.step(0.1f, 0.29f);   // even to the one that was clicked, once the pointer has been away
    CHECK_EQ(u.backs, 1);
}

NXTEST(right_after_a_click_the_selection_does_not_follow_the_pointer) {
    TwoPanes t;
    t.step(0.1f, 0.28f); t.step(0.1f, 0.29f); t.step(0.1f, 0.29f, true); t.step(0.1f, 0.29f);   // the game takes its time to go into it
    for (int i = 0; i < 15; ++i) t.step(0.1f, 0.35f + 0.002f * static_cast<float>(i % 2));
    CHECK_EQ(t.left, 1);
    for (int i = 0; i < 40; ++i) t.step(0.1f, 0.35f + 0.002f * static_cast<float>(i % 2));   // it did not go anywhere: the pointer counts again
    CHECK_EQ(t.left, 2);
    TwoPanes u;
    u.step(0.1f, 0.28f); u.step(0.1f, 0.29f); u.step(0.1f, 0.29f, true); u.step(0.1f, 0.29f);
    CHECK(u.step(0.1f, 0.35f, true).event == MenuPointer::Event::ClickElsewhere);   // a click always counts
}
