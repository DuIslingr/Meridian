// SPDX-License-Identifier: GPL-3.0-or-later
// Pointing at the entries of a game's menus when the game only knows a selection that moves one step at a time.
//
// The game's side hands over the menu parts it draws (Part: the box on screen, the parent, whether the part can show "selected" and whether
// it does now). find_entry() says which entry is under the pointer and where the selection is; MenuPointer turns that into single steps
// towards the entry, looking after each one whether the selection moved, and into the confirm button once it is there.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace nxrt::input {

struct Box {   // fractions of the picture, y down
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool valid() const { return x1 > x0 && y1 > y0 && x0 > -4 && y0 > -4 && x1 < 5 && y1 < 5; }
    bool holds(float x, float y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
    float cx() const { return (x0 + x1) * 0.5f; }
    float cy() const { return (y0 + y1) * 0.5f; }
    float w() const { return x1 - x0; }
    float h() const { return y1 - y0; }
    void add(const Box& b) {
        if (!b.valid()) return;
        if (!valid()) { *this = b; return; }
        x0 = std::min(x0, b.x0); y0 = std::min(y0, b.y0); x1 = std::max(x1, b.x1); y1 = std::max(y1, b.y1);
    }
};

struct Part {
    uint64_t id = 0, parent = 0;
    uint64_t kind = 0;          // copies of the same design (the rows of a list) share it
    Box box;                    // what it draws itself, if anything: the parts below it are added by PartTree
    bool hidden = false;
    bool selectable = false;    // it has a "selected" look
    bool selected = false;      // and shows it now
    bool disabled = false;      // it shows that it cannot be used now
    uint64_t buttons = 0;       // it is the picture of a pad button: that button
    float alpha = 1;            // its own; what is seen is the product up to the root
    uint32_t order = 0;         // drawing order: higher is in front
    uint32_t frame = 0;         // the frame `order` is from: orders only compare within one
    uint32_t order0 = 0, frame0 = 0;   // the same of the frame before: a look in the middle of a frame finds parts of both
};

// Whether a is drawn in front of b (parts, entries or lists). False when no frame has both.
template <class A, class B> bool in_front(const A& a, const B& b) {
    if (a.frame == b.frame) return a.order > b.order;
    if (a.frame0 && a.frame0 == b.frame) return a.order0 > b.order;
    if (b.frame0 && b.frame0 == a.frame) return a.order > b.order0;
    return false;
}
template <class A, class B> void take_order(A& to, const B& from) {
    to.order = from.order; to.frame = from.frame; to.order0 = from.order0; to.frame0 = from.frame0;
}

struct Entry {
    uint64_t group = 0;         // the part that holds all the entries
    uint64_t row = 0;           // the entry under the pointer
    uint64_t selected_row = 0;  // the entry the game has selected in that group
    Box box, selected_box;
    uint32_t order = 0, frame = 0, order0 = 0, frame0 = 0;   // as in Part
    bool covered = false;       // something that fills the picture is drawn in front of it
    bool found() const { return row != 0; }
    bool selected() const { return row && row == selected_row; }
};

// A pair of arrows left and right of a value: both light up at once, or one is off at the end of the range.
struct Arrows {
    uint64_t group = 0;
    Box left, right;
    bool left_on = false, right_on = false;
};

// Entries beside each other that could be selected, whether one is now or not.
struct List {
    uint64_t group = 0, row = 0;   // row: the entry under the pointer
    Box box;                       // all entries
    uint32_t order = 0, frame = 0, order0 = 0, frame0 = 0;   // as in Part
    bool covered = false;
    bool found() const { return group != 0; }
};

// A button shown on screen with what it does: "(B) Back". A click on it is that button.
struct Prompt {
    uint64_t id = 0, buttons = 0;
    Box box;                    // the picture and its text
    bool found() const { return buttons != 0; }
};

inline bool apart(const Box& a, const Box& b) {   // two entries, not two looks of one
    return std::fabs(a.cx() - b.cx()) > 0.5f * std::min(a.w(), b.w()) || std::fabs(a.cy() - b.cy()) > 0.5f * std::min(a.h(), b.h());
}

class PartTree {
public:
    static constexpr int kUp = 5;   // how far above the selected part the common parent may be
    explicit PartTree(const std::vector<Part>& parts) : p_(parts) {
        std::unordered_map<uint64_t, int> at;
        at.reserve(p_.size() * 2);
        for (size_t i = 0; i < p_.size(); ++i) at[p_[i].id] = static_cast<int>(i);
        up_.assign(p_.size(), -1);
        for (size_t i = 0; i < p_.size(); ++i)
            if (auto f = at.find(p_[i].parent); f != at.end() && f->second != static_cast<int>(i)) up_[i] = f->second;
        seen_.resize(p_.size());
        std::vector<int> cover;
        for (size_t i = 0; i < p_.size(); ++i) {
            float a = 1;
            bool ok = true;
            int n = 0;
            for (int k = static_cast<int>(i); k >= 0 && ok; k = up_[k]) {
                a *= p_[k].alpha;
                ok = !p_[k].hidden && a > 0.05f && ++n < 64;
            }
            seen_[i] = ok;
            const Box& b = p_[i].box;
            if (ok && a >= 0.5f && b.valid() && b.x0 <= 0.01f && b.y0 <= 0.01f && b.x1 >= 0.99f && b.y1 >= 0.99f) cover.push_back(static_cast<int>(i));
        }
        // An entry is covered when all it draws is behind one of them.
        covered_.assign(p_.size(), 0);
        if (!cover.empty()) {
            std::vector<char> bare(p_.size());
            for (size_t i = 0; i < p_.size(); ++i) {
                if (!seen_[i] || !p_[i].box.valid()) continue;
                const bool behind = std::any_of(cover.begin(), cover.end(), [&](int k) { return in_front(p_[k], p_[i]); });
                int n = 0;
                for (int k = static_cast<int>(i); k >= 0 && ++n < 64; k = up_[k]) (behind ? covered_ : bare)[k] = 1;
            }
            for (size_t i = 0; i < p_.size(); ++i) if (bare[i]) covered_[i] = 0;
        }
        box_.resize(p_.size());
        for (size_t i = 0; i < p_.size(); ++i) {
            if (!seen_[i] || !p_[i].box.valid()) continue;
            int n = 0;
            for (int k = static_cast<int>(i); k >= 0 && ++n < 64; k = up_[k]) box_[k].add(p_[i].box);
        }
        std::unordered_map<int, std::vector<int>> in;
        for (size_t i = 0; i < p_.size(); ++i)
            if (p_[i].selectable && up_[i] >= 0 && usable(static_cast<int>(i))) in[up_[i]].push_back(static_cast<int>(i));
        for (const auto& [g, v] : in) trim(v);
        for (const auto& [g, v] : in) {
            if (v.size() == 2 && arrows_from(g, v[0], v[1])) continue;
            List l;
            bool two = false, sel = false;
            for (const int i : v) {
                two |= apart(box_[v[0]], box_[i]);
                sel |= p_[i].selected;
                l.box.add(box_[i]);
                if (i == v[0] || in_front(p_[i], l)) take_order(l, p_[i]);
            }
            if (!two || sel) continue;
            l.group = p_[g].id;
            idle_.push_back(l);
            idle_rows_.push_back(v);
        }
    }

    const Box& box(size_t i) const { return box_[i]; }

    // The buttons shown on screen, each with the text beside it.
    std::vector<Prompt> prompts() const {
        std::vector<Prompt> out;
        std::vector<int> icon;
        for (size_t i = 0; i < p_.size(); ++i) {
            if (!p_[i].buttons || !seen_[i] || !p_[i].box.valid()) continue;
            const bool shadow = std::any_of(icon.begin(), icon.end(), [&](int k) { return p_[k].buttons == p_[i].buttons && !apart(p_[k].box, p_[i].box); });
            if (!shadow) icon.push_back(static_cast<int>(i));
        }
        for (const int i : icon) {
            const Box& me = p_[i].box;
            Prompt r{p_[i].id, p_[i].buttons, me};
            bool in_entry = false;
            int n = 0;
            for (int k = i; k >= 0 && ++n < 64; k = up_[k]) in_entry |= p_[k].selectable;
            bool labelled = false;
            for (int holder = up_[i], level = 0; holder >= 0 && level < 2 && !labelled; holder = up_[holder], ++level) {
                for (size_t j = 0; j < p_.size(); ++j) {
                    const Box& b = p_[j].box;
                    if (p_[j].buttons || !seen_[j] || !b.valid() || b.h() > 3 * me.h() || !line(me, b) || !below(static_cast<int>(j), holder)) continue;
                    if (b.x0 >= me.cx() && b.x0 <= me.x1 + 1.5f * me.w()) {
                        labelled = true;
                    } else {   // a plate behind the button and its text, and no other button
                        const bool plate = level == 0 && !in_entry && b.x0 <= me.x0 + 0.5f * me.w() && b.x1 >= me.x1 && b.w() < 0.35f &&
                                           std::none_of(icon.begin(), icon.end(), [&](int k) { return k != i && b.holds(p_[k].box.cx(), p_[k].box.cy()); });
                        if (!plate) continue;
                    }
                    r.box.add(b);
                }
            }
            if (!labelled && !in_entry) beside(icon, i, r.box);
            r.box.x1 = std::min(r.box.x1, me.x1 + 0.35f);
            for (const int k : icon) {
                if (k == i || !line(me, p_[k].box)) continue;
                const Box& o = p_[k].box;
                if (up_[k] == up_[i] && joined(me, o)) { r.buttons |= p_[k].buttons; continue; }   // "ZL + X": both at once
                if (o.cx() > me.cx()) r.box.x1 = std::min(r.box.x1, std::max(o.x0, me.x1));
                else r.box.x0 = std::max(r.box.x0, std::min(o.x1, me.x0));
            }
            out.push_back(r);
        }
        return out;
    }
    Prompt prompt_at(float x, float y) const {
        Prompt best;
        for (const Prompt& r : prompts()) {
            Box b = r.box;
            const float my = std::min(b.h() * 0.1f, 0.005f);
            b.y0 -= my; b.y1 += my;
            if (b.holds(x, y) && (!best.found() || r.box.w() * r.box.h() < best.box.w() * best.box.h())) best = r;
        }
        return best;
    }
    const std::vector<Arrows>& arrows() const { return arrows_; }
    bool is_arrows(uint64_t group) const {
        return std::any_of(arrows_.begin(), arrows_.end(), [&](const Arrows& a) { return a.group == group; });
    }

    // The list the stick moves in now: the one in front that has a selection.
    List active() const {
        std::unordered_map<uint64_t, std::pair<List, Box>> all;
        List best;
        each_entry([&](const Entry& e) {
            if (is_arrows(e.group)) return;
            auto& [l, first] = all[e.group];
            if (!l.found()) first = e.box;
            if (!l.found() || in_front(e, l)) take_order(l, e);
            l.group = e.group;
            l.box.add(e.box);
            l.covered = e.covered;
            if (apart(first, e.box) && (!best.found() || !in_front(best, l) || l.group == best.group)) best = l;
        });
        if (best.found()) best = all[best.group].first;
        return best;
    }
    // A list without a selection that has an entry under the pointer (another pane of the menu). Rows can overlap a little: the nearer one.
    List idle_at(float x, float y) const {
        List best;
        float best_d = 0;
        for (size_t k = 0; k < idle_.size(); ++k)
            for (const int i : idle_rows_[k]) {
                const Box& b = box_[i];
                if (!b.holds(x, y)) continue;
                const float dx = (x - b.cx()) / b.w(), dy = (y - b.cy()) / b.h(), d = dx * dx + dy * dy;
                if (best.found() && (best.group == idle_[k].group ? d >= best_d : !in_front(idle_[k], best))) continue;
                best = idle_[k];
                best.row = p_[i].id;
                best_d = d;
            }
        return best;
    }
    // A message across the middle of the picture lies under the pointer: something to confirm, whatever is selected behind it.
    bool message_at(float x, float y) const {
        std::unordered_map<int, Box> own;
        for (size_t i = 0; i < p_.size(); ++i) {
            if (!seen_[i] || !p_[i].box.valid() || p_[i].box.w() * p_[i].box.h() >= 0.6f) continue;
            bool entry = false;
            int n = 0;
            for (int k = static_cast<int>(i); k >= 0 && ++n < 64; k = up_[k]) entry |= p_[k].selectable;
            if (!entry) own[up_[i]].add(p_[i].box);
        }
        for (const auto& [k, b] : own)
            if (k >= 0 && b.holds(x, y) && b.holds(0.5f, 0.5f) && b.w() > 0.25f && b.w() * b.h() < 0.6f) return true;
        return false;
    }

    // Every entry of every group that has a selection now. fn(Entry) for each.
    template <class Fn> void each_entry(Fn&& fn) const {
        for (size_t s = 0; s < p_.size(); ++s) {
            if (!p_[s].selected || !seen_[s]) continue;
            for (size_t t = 0; t < p_.size(); ++t) {
                if (t == s || !p_[t].selectable) continue;
                // Climb both in step to the part they share: the children of it on the two ways up are the two entries.
                int a = static_cast<int>(s), b = static_cast<int>(t);
                for (int k = 0; k < kUp && a >= 0 && b >= 0; ++k, a = up_[a], b = up_[b]) {
                    if (a == b) break;
                    if (up_[a] < 0 || up_[a] != up_[b]) continue;
                    if (k > 0 && p_[s].kind != p_[t].kind) break;   // cousins only count when they are copies of each other
                    const int g = up_[a];
                    if (usable(a)) {
                        fn(make(g, a, a));
                        if (usable(b) && !p_[t].selected) fn(make(g, b, a));
                    }
                    break;
                }
            }
        }
    }

private:
    static constexpr float kFlat = 0.12f;
    static bool line(const Box& a, const Box& b) { return (a.cy() >= b.y0 && a.cy() < b.y1) || (b.cy() >= a.y0 && b.cy() < a.y1); }
    bool below(int i, int holder) const {
        for (int n = 0; i >= 0 && n < 5; ++n, i = up_[i]) if (i == holder) return true;
        return false;
    }
    // A button without a text after it: the text before it, unless that is another button's, and the panel both are on, which can be a good deal
    // higher than the button (the title's way to the expansion). No panel with entries or other buttons on it: that is a window.
    void beside(const std::vector<int>& icon, int i, Box& out) const {
        const Box& me = p_[i].box;
        for (size_t j = 0; j < p_.size(); ++j) {
            const Box& b = p_[j].box;
            if (p_[j].buttons || !seen_[j] || !b.valid() || up_[i] < 0 || !below(static_cast<int>(j), up_[i])) continue;
            if (b.x1 >= me.x0 - 1.5f * me.w() && b.x1 <= me.cx() && b.h() <= 3 * me.h() && line(me, b)) {
                if (std::none_of(icon.begin(), icon.end(), [&](int k) { return k != i && line(me, p_[k].box) && p_[k].box.cx() < me.x0 && p_[k].box.x1 >= b.x0 - 1.5f * me.w(); })) out.add(b);
            } else if (up_[j] == up_[i] && b.x0 <= me.x0 && b.x1 >= me.x1 && b.y0 <= me.y0 && b.y1 >= me.y1 && b.w() < 0.35f && b.h() <= 7 * me.h()) {
                bool other = std::any_of(icon.begin(), icon.end(), [&](int k) { return k != i && b.holds(p_[k].box.cx(), p_[k].box.cy()); });
                for (size_t k = 0; k < p_.size() && !other; ++k) other = p_[k].selectable && seen_[k] && box_[k].valid() && b.holds(box_[k].cx(), box_[k].cy());
                if (!other) out.add(b);
            }
        }
    }
    // Two buttons with only something small between them (a plus).
    bool joined(const Box& a, const Box& b) const {
        const Box &l = a.x0 < b.x0 ? a : b, &r = a.x0 < b.x0 ? b : a;
        const float gap = r.x0 - l.x1;
        if (gap <= 0 || gap > 2 * l.w()) return false;
        for (size_t j = 0; j < p_.size(); ++j) {
            const Box& m = p_[j].box;
            if (seen_[j] && !p_[j].buttons && m.valid() && line(l, m) && m.w() <= 1.2f * l.w() && m.cx() > l.x1 && m.cx() < r.x0) return true;
        }
        return false;
    }
    // Rows whose glow reaches far over the next ones: then only the flat pieces of a row, its text and its bar, say where it is.
    void trim(const std::vector<int>& v) {
        if (v.size() < 2) return;
        std::vector<Box> flat(v.size());
        for (size_t i = 0; i < p_.size(); ++i) {
            if (!seen_[i] || !p_[i].box.valid() || p_[i].box.h() > kFlat) continue;
            for (size_t k = 0; k < v.size(); ++k) if (below(static_cast<int>(i), v[k])) flat[k].add(p_[i].box);
        }
        bool over = false;
        for (size_t a = 0; a < v.size(); ++a) {
            if (!flat[a].valid()) return;
            for (size_t b = 0; b < a; ++b) {
                if (!apart(flat[a], flat[b])) return;   // looks of one entry
                over |= !apart(box_[v[a]], box_[v[b]]);
            }
        }
        if (over) for (size_t k = 0; k < v.size(); ++k) box_[v[k]] = flat[k];
    }
    bool arrows_from(int g, int a, int b) {
        const Part &p = p_[a], &q = p_[b];
        if (p.kind != q.kind || !(p.selected || p.disabled) || !(q.selected || q.disabled) || (!p.selected && !q.selected)) return false;
        const Box &ba = box_[a], &bb = box_[b];
        if (ba.w() > 0.1f || bb.w() > 0.1f || std::fabs(ba.cy() - bb.cy()) > 0.5f * std::min(ba.h(), bb.h())) return false;
        if (std::fabs(ba.cx() - bb.cx()) < std::max(ba.w(), bb.w())) return false;
        const bool ab = ba.cx() < bb.cx();
        arrows_.push_back({p_[g].id, ab ? ba : bb, ab ? bb : ba, ab ? p.selected : q.selected, ab ? q.selected : p.selected});
        return true;
    }
    bool usable(int i) const { return seen_[i] && box_[i].valid() && box_[i].w() * box_[i].h() < 0.6f; }
    Entry make(int g, int row, int sel) const {
        Entry e;
        e.group = p_[g].id; e.row = p_[row].id; e.selected_row = p_[sel].id;
        e.box = box_[row]; e.selected_box = box_[sel]; take_order(e, p_[row]);
        e.covered = covered_[row] && covered_[sel];
        return e;
    }
    const std::vector<Part>& p_;
    std::vector<int> up_;
    std::vector<char> seen_, covered_;
    std::vector<Box> box_;
    std::vector<Arrows> arrows_;
    std::vector<List> idle_;
    std::vector<std::vector<int>> idle_rows_;
};

inline float travel(const Entry& e) { return std::fabs(e.box.cx() - e.selected_box.cx()) + std::fabs(e.box.cy() - e.selected_box.cy()); }

// The entry under the pointer: the group in front, and in it the entry whose middle is nearest (a selected entry's glow reaches over its
// neighbours). `skip(group)`: groups that did not react to the stick.
template <class Skip> Entry find_entry(const PartTree& tree, float x, float y, Skip&& skip) {
    Entry best;
    float best_d = 0;
    tree.each_entry([&](const Entry& e) {
        if (!e.box.holds(x, y) || tree.is_arrows(e.group) || skip(e.group)) return;
        const float dx = (x - e.box.cx()) / e.box.w(), dy = (y - e.box.cy()) / e.box.h();
        const float d = dx * dx + dy * dy;
        const bool same = best.found() && best.group == e.group;
        const bool better = !best.found() ? true : same ? (d < best_d - 1e-6f || (best.row == e.row && travel(e) < travel(best))) : in_front(e, best);
        if (better) { best = e; best_d = d; }
    });
    return best;
}

inline Entry find_row(const PartTree& tree, uint64_t group, uint64_t row) {
    Entry best;
    tree.each_entry([&](const Entry& e) {
        if (e.group == group && e.row == row && (!best.found() || travel(e) < travel(best))) best = e;
    });
    return best;
}

class MenuPointer {
public:
    static constexpr uint64_t kPressMs = 100, kRestMs = 40, kNoReplyMs = 320, kTapMs = 66, kIgnoreMs = 4000, kClickMs = 4000, kArmedMs = 300, kCrossMs = 1500, kDwellMs = 120,
                              kSettleMs = 400, kOtherMs = 2000;
    static constexpr int kMaxTurns = 4;

    struct In {
        uint64_t ms = 0;
        bool ours = false;          // the window has the focus and no menu of the port is open
        bool inside = false;        // the pointer is over the picture
        float x = 0, y = 0;
        bool left = false, right = false;
        bool other_input = false;   // a key, the wheel or a pad is in use
    };
    enum class Event { None, ClickSelected, ClickElsewhere, ClickNowhere, ClickPlain, Reached, GaveUp, Arrow, ArrowEnd, OtherPane, Button, BackToPane };
    struct Out {
        int dx = 0, dy = 0;         // one step of the stick: right and up are positive
        bool a = false, b = false;
        uint64_t buttons = 0;       // the button of a prompt that was clicked
        Event event = Event::None;
        Entry entry;
    };

    // Whether the parts are needed: nothing is worked out while the mouse rests.
    bool wants_parts(const In& in) const { return in.ours && (pending_ || cross_ || armed_ || in.left || state_ != Rest::Idle || moved(in)); }

    Out poll(const In& in, const std::vector<Part>& parts) {
        Out out;
        if (!in.ours) { reset(); x_ = in.x; y_ = in.y; return out; }
        if (moved(in)) { armed_ = true; moved_ms_ = in.ms; x_ = in.x; y_ = in.y; }
        if (stay_group_ && !(in.inside && stay_box_.holds(in.x, in.y))) stay_group_ = 0;
        const bool pressed = in.left && !left_, right_pressed = in.right && !right_;
        left_ = in.left;
        right_ = in.right;
        if (in.other_input) { armed_ = pending_ = cross_ = false; hold_dx_ = 0; state_ = Rest::Idle; }
        if (right_pressed) { pending_ = cross_ = false; live_group_ = 0; }
        out.b = in.right || in.ms < b_until_;
        if (!in.left) held_a_ = false;
        if (hold_dx_ && !in.left && in.ms - arrow_ms_ >= kPressMs) hold_dx_ = 0;
        if (hold_buttons_ && !in.left && in.ms - arrow_ms_ >= kPressMs) hold_buttons_ = 0;
        if (hold_buttons_) { out.buttons = hold_buttons_; return out; }
        if (hold_dx_) { out.dx = hold_dx_; return out; }   // the arrow stays pressed as long as the button

        if (pressed || pending_ || cross_ || armed_ || state_ != Rest::Idle) {
            const PartTree tree(parts);
            const List active = tree.active();
            if (active.found() && !active.covered && !came_from(active.group)) was_active_[next_active_++ % was_active_.size()] = active.group;
            Entry under = in.inside ? find_entry(tree, in.x, in.y, [&](uint64_t g) { return ignored(g, in.ms); }) : Entry{};
            // A window in front of the whole menu: a click is meant for the window. Something that only tints the picture looks the same, but
            // then the menu follows the stick all the same.
            if (pressed && under.covered && !answers_covered(under.group)) under = {};
            if (pressed) cross_ = false;
            if (pressed && in.inside && (press_arrow(tree, in, out) || press_prompt(tree, in, out))) return out;
            if (pressed) {
                out.entry = under;
                if (under.selected()) { out.event = Event::ClickSelected; confirm(in.ms); settle(under, active, in.ms); }
                else if (under.found()) {
                    out.event = Event::ClickElsewhere;
                    pending_ = true; want_group_ = under.group; want_row_ = under.row; click_ms_ = in.ms; turns_ = 0; tries_ = 0;
                }
                else if (cross_to(tree, in, out)) return out;
                else if (active.found() && (!active.covered || answers_covered(active.group)) && !tree.message_at(in.x, in.y)) out.event = Event::ClickNowhere;   // beside the entries of a menu that is in use
                else { out.event = Event::ClickPlain; confirm(in.ms); }
            }
            if (cross_) {   // the other pane was asked for: once it has the selection the click goes on there
                bool there = false;
                tree.each_entry([&](const Entry& e) { there |= e.group == want_group_; });
                if (there && !cross_click_) {   // only pointed at: the selection follows the pointer from here
                    cross_ = false;
                    armed_ = true;
                    moved_ms_ = in.ms;
                } else if (there) {
                    cross_ = false;
                    const Entry e = find_entry(tree, cross_x_, cross_y_, [&](uint64_t g) { return g != want_group_; });
                    if (e.found()) { pending_ = true; want_row_ = e.row; click_ms_ = in.ms; turns_ = tries_ = 0; }
                } else if (in.ms - click_ms_ > kCrossMs) {
                    cross_ = false;
                    if (!cross_click_) for (auto& g : was_active_) if (g == want_group_) g = 0;   // back does not lead there: not tried again
                    out.event = Event::GaveUp;
                }
            } else if (!back_to(tree, active, under, in, out)) steer(in, tree, active, under, out);
        }
        if (held_a_ || in.ms < a_until_) out.a = true;
        return out;
    }

private:
    enum class Rest { Idle, Press, Release };
    bool moved(const In& in) const { return std::fabs(in.x - x_) > 0.0015f || std::fabs(in.y - y_) > 0.0015f; }
    // An arrow beside a value: the stick to that side, for as long as the button is down.
    bool press_arrow(const PartTree& tree, const In& in, Out& out) {
        for (const Arrows& a : tree.arrows())
            for (const bool right : {false, true}) {
                Box b = right ? a.right : a.left;
                const float mx = b.w() * 0.25f, my = b.h() * 0.1f;
                b.x0 -= mx; b.x1 += mx; b.y0 -= my; b.y1 += my;
                if (!b.holds(in.x, in.y)) continue;
                out.entry.group = a.group;
                out.entry.box = b;
                armed_ = pending_ = false;
                state_ = Rest::Idle;
                if (!(right ? a.right_on : a.left_on)) { out.event = Event::ArrowEnd; return true; }
                out.event = Event::Arrow;
                out.dx = hold_dx_ = right ? 1 : -1;
                arrow_ms_ = in.ms;
                return true;
            }
        return false;
    }
    // A button shown on screen: that button, for as long as the mouse button is down (some ask to be held).
    bool press_prompt(const PartTree& tree, const In& in, Out& out) {
        const Prompt r = tree.prompt_at(in.x, in.y);
        if (!r.found()) return false;
        armed_ = pending_ = false;
        state_ = Rest::Idle;
        live_group_ = 0;
        out.event = Event::Button;
        out.entry.row = r.id;
        out.entry.box = r.box;
        out.buttons = hold_buttons_ = r.buttons;
        arrow_ms_ = in.ms;
        return true;
    }
    // An entry in a pane beside the one in use: confirm goes into the pane to the right, back returns to the one to the left.
    bool cross_to(const PartTree& tree, const In& in, Out& out) {
        const List to = in.inside ? tree.idle_at(in.x, in.y) : List{};
        if (!to.found()) return false;
        const List from = tree.active();
        cross_click_ = true;
        if (!from.found() || to.box.y0 >= from.box.y1 || from.box.y0 >= to.box.y1) return false;
        const bool right = to.box.x0 >= from.box.x1 - 0.02f, left = to.box.x1 <= from.box.x0 + 0.02f;
        if (!right && !left) return false;
        cross_ = true;
        want_group_ = to.group;
        cross_x_ = in.x;
        cross_y_ = in.y;
        click_ms_ = in.ms;
        armed_ = pending_ = false;
        state_ = Rest::Idle;
        live_group_ = 0;
        if (right) { a_until_ = in.ms + kTapMs; out.a = true; }
        else { b_until_ = in.ms + kTapMs; out.b = true; }
        out.event = Event::OtherPane;
        out.entry.group = to.group;
        out.entry.row = to.row;
        out.entry.box = to.box;
        return true;
    }
    bool came_from(uint64_t g) const { return g && std::find(was_active_.begin(), was_active_.end(), g) != was_active_.end(); }
    bool answers_covered(uint64_t g) const { return std::find(answers_covered_.begin(), answers_covered_.end(), g) != answers_covered_.end(); }
    // The pointer stays over the pane to the left that the selection came from: back leads there. Not into a pane that was never in use:
    // back could close the menu then.
    bool back_to(const PartTree& tree, const List& from, const Entry& under, const In& in, Out& out) {
        const List to = armed_ && !pending_ && state_ == Rest::Idle && in.inside && !in.left && !under.found() ? tree.idle_at(in.x, in.y) : List{};
        if (!to.found() || !from.found() || from.covered || !came_from(to.group) || to.box.x1 > from.box.x0 + 0.02f || to.box.y0 >= from.box.y1 ||
            from.box.y0 >= to.box.y1) {
            over_ = 0;
            return false;
        }
        // An entry was clicked there and the pointer has not left the pane since: it is on its way to what the click opened, over other entries
        // maybe. The clicked one means nothing more, and another one only counts once the pointer stays on it.
        const bool on_its_way = stay_group_ == to.group;
        if (on_its_way && to.row == stay_row_) { over_ = 0; return false; }
        if (over_ != to.group || (on_its_way && over_row_ != to.row)) { over_ = to.group; over_row_ = to.row; over_ms_ = in.ms; }
        if (in.ms - over_ms_ < (on_its_way ? kOtherMs : kDwellMs)) { moved_ms_ = in.ms; return true; }
        over_ = 0;
        stay_group_ = 0;
        cross_ = true;
        cross_click_ = false;
        want_group_ = to.group;
        click_ms_ = in.ms;
        armed_ = false;
        live_group_ = 0;
        b_until_ = in.ms + kTapMs;
        out.b = true;
        out.event = Event::BackToPane;
        out.entry.group = to.group;
        out.entry.row = to.row;
        out.entry.box = to.box;
        return true;
    }
    void reset() { armed_ = pending_ = cross_ = held_a_ = false; hold_dx_ = 0; hold_buttons_ = 0; b_until_ = 0; stay_group_ = 0; left_ = right_ = true; a_until_ = 0; state_ = Rest::Idle; live_group_ = 0; }
    // What a confirm opens is not steered by a mouse that rests: armed again with its next move. An entry clicked before is forgotten.
    void confirm(uint64_t ms) { held_a_ = left_; a_until_ = ms + kTapMs; live_group_ = 0; armed_ = pending_ = false; state_ = Rest::Idle; }
    // An entry was clicked: for a moment pointing at the others of its list does nothing, the click may be opening something.
    void settle(const Entry& e, const List& list, uint64_t ms) {
        stay_group_ = e.group;
        stay_row_ = e.row;
        stay_box_ = e.box;
        if (list.group == e.group) stay_box_.add(list.box);
        stay_ms_ = ms;
    }
    bool ignored(uint64_t g, uint64_t ms) const {
        for (const auto& i : ignored_) if (i.group == g && ms < i.until) return true;
        return false;
    }
    void ignore(uint64_t g, uint64_t ms) { ignored_[next_++ % ignored_.size()] = {g, ms + kIgnoreMs}; }

    void steer(const In& in, const PartTree& tree, const List& active, const Entry& under, Out& out) {
        const Entry e = pending_ ? find_row(tree, want_group_, want_row_) : armed_ ? under : Entry{};
        if (pending_ && in.ms - click_ms_ > kClickMs) { pending_ = false; out.event = Event::GaveUp; out.entry = e; }
        if (state_ == Rest::Press || state_ == Rest::Release) {
            const bool answered = e.found() && e.group == step_group_ && e.selected_row != step_from_;
            if (answered && !answered_) {
                answered_ = true; tries_ = 0; live_group_ = e.group;
                if (e.covered && !answers_covered(e.group)) answers_covered_[next_covered_++ % answers_covered_.size()] = e.group;
            }
            if (state_ == Rest::Press) {
                if (answered_ || in.ms - since_ >= kPressMs) { state_ = Rest::Release; released_ = in.ms; }
                else { out.dx = dx_; out.dy = dy_; }
                return;
            }
            if (in.ms - released_ < kRestMs) return;
            if (!answered_) {
                if (in.ms - since_ < kNoReplyMs) return;
                if (++tries_ >= 2) {   // it is not this group that listens to the stick now
                    give_up(step_group_, in.ms, e, out);
                    return;
                }
            }
            state_ = Rest::Idle;
        }
        if (!pending_ && e.found() && e.group == stay_group_ && in.ms - stay_ms_ < kSettleMs) { moved_ms_ = in.ms; return; }
        if (!e.found()) {
            if (armed_ && in.ms - moved_ms_ > kArmedMs) armed_ = false;   // the mouse came to rest beside every entry
            return;
        }
        if (e.selected()) {
            armed_ = false;   // there; the keys and the game may move on from here
            if (pending_) { pending_ = false; out.event = Event::Reached; out.entry = e; confirm(in.ms); held_a_ = false; settle(e, active, in.ms); }
            turns_ = 0;
            return;
        }
        const float ex = e.box.cx() - e.selected_box.cx(), ey = e.box.cy() - e.selected_box.cy();
        int dx = 0, dy = 0;
        if (std::fabs(ey) > 0.4f * std::min(e.box.h(), e.selected_box.h())) dy = ey > 0 ? -1 : 1;
        else dx = ex > 0 ? 1 : -1;
        if (step_group_ == e.group && step_row_ == e.row && ((dx && dx == -dx_) || (dy && dy == -dy_))) {
            if (++turns_ >= kMaxTurns) { give_up(e.group, in.ms, e, out); return; }   // stepping over it and back: a layout the steps cannot reach
        } else if (step_row_ != e.row) turns_ = 0;
        dx_ = out.dx = dx;
        dy_ = out.dy = dy;
        step_group_ = e.group;
        step_row_ = e.row;
        step_from_ = e.selected_row;
        answered_ = false;
        since_ = in.ms;
        state_ = Rest::Press;
    }
    void give_up(uint64_t group, uint64_t ms, const Entry& e, Out& out) {
        ignore(group, ms);
        pending_ = false;
        state_ = Rest::Idle;
        tries_ = turns_ = 0;
        if (live_group_ == group) live_group_ = 0;
        out.event = Event::GaveUp;
        out.entry = e;
    }

    struct Ignored { uint64_t group = 0, until = 0; };
    std::array<Ignored, 8> ignored_{};
    size_t next_ = 0, next_active_ = 0, next_covered_ = 0;
    std::array<uint64_t, 8> was_active_{}, answers_covered_{};
    bool cross_click_ = true;       // the other pane was clicked, not only pointed at
    uint64_t over_ = 0, over_row_ = 0, over_ms_ = 0;
    uint64_t stay_group_ = 0, stay_row_ = 0, stay_ms_ = 0;   // the entry clicked last, until the pointer leaves its list
    Box stay_box_;
    float x_ = -1, y_ = -1;
    bool armed_ = false, pending_ = false, held_a_ = false, left_ = true, right_ = true, answered_ = false;
    bool cross_ = false;
    float cross_x_ = 0, cross_y_ = 0;
    int hold_dx_ = 0;
    uint64_t hold_buttons_ = 0;
    uint64_t want_group_ = 0, want_row_ = 0, click_ms_ = 0, a_until_ = 0, b_until_ = 0, arrow_ms_ = 0, live_group_ = 0;
    Rest state_ = Rest::Idle;
    uint64_t moved_ms_ = 0, since_ = 0, released_ = 0, step_group_ = 0, step_row_ = 0, step_from_ = 0;
    int dx_ = 0, dy_ = 0, tries_ = 0, turns_ = 0;
};

}  // namespace nxrt::input
