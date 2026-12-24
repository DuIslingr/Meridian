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
    float alpha = 1;            // its own; what is seen is the product up to the root
    uint32_t order = 0;         // drawing order: higher is in front
};

struct Entry {
    uint64_t group = 0;         // the part that holds all the entries
    uint64_t row = 0;           // the entry under the pointer
    uint64_t selected_row = 0;  // the entry the game has selected in that group
    Box box, selected_box;
    uint32_t order = 0;
    bool found() const { return row != 0; }
    bool selected() const { return row && row == selected_row; }
};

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
        for (size_t i = 0; i < p_.size(); ++i) {
            float a = 1;
            bool ok = true;
            int n = 0;
            for (int k = static_cast<int>(i); k >= 0 && ok; k = up_[k]) {
                a *= p_[k].alpha;
                ok = !p_[k].hidden && a > 0.05f && ++n < 64;
            }
            seen_[i] = ok;
        }
        box_.resize(p_.size());
        for (size_t i = 0; i < p_.size(); ++i) {
            if (!seen_[i] || !p_[i].box.valid()) continue;
            int n = 0;
            for (int k = static_cast<int>(i); k >= 0 && ++n < 64; k = up_[k]) box_[k].add(p_[i].box);
        }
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
    bool usable(int i) const { return seen_[i] && box_[i].valid() && box_[i].w() * box_[i].h() < 0.6f; }
    Entry make(int g, int row, int sel) const {
        Entry e;
        e.group = p_[g].id; e.row = p_[row].id; e.selected_row = p_[sel].id;
        e.box = box_[row]; e.selected_box = box_[sel]; e.order = p_[row].order;
        return e;
    }
    const std::vector<Part>& p_;
    std::vector<int> up_;
    std::vector<char> seen_;
    std::vector<Box> box_;
};

inline float travel(const Entry& e) { return std::fabs(e.box.cx() - e.selected_box.cx()) + std::fabs(e.box.cy() - e.selected_box.cy()); }

// The entry under the pointer: the group in front, and in it the entry whose middle is nearest (a selected entry's glow reaches over its
// neighbours). `skip(group)`: groups that did not react to the stick.
template <class Skip> Entry find_entry(const PartTree& tree, float x, float y, Skip&& skip) {
    Entry best;
    float best_d = 0;
    tree.each_entry([&](const Entry& e) {
        if (!e.box.holds(x, y) || skip(e.group)) return;
        const float dx = (x - e.box.cx()) / e.box.w(), dy = (y - e.box.cy()) / e.box.h();
        const float d = dx * dx + dy * dy;
        const bool same = best.found() && best.group == e.group;
        const bool better = !best.found() ? true : same ? (d < best_d - 1e-6f || (best.row == e.row && travel(e) < travel(best))) : e.order > best.order;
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
    static constexpr uint64_t kPressMs = 100, kRestMs = 40, kNoReplyMs = 320, kTapMs = 66, kIgnoreMs = 4000, kClickMs = 4000, kArmedMs = 300;
    static constexpr int kMaxTurns = 4;

    struct In {
        uint64_t ms = 0;
        bool ours = false;          // the window has the focus and no menu of the port is open
        bool inside = false;        // the pointer is over the picture
        float x = 0, y = 0;
        bool left = false, right = false;
        bool other_input = false;   // a key, the wheel or a pad is in use
    };
    enum class Event { None, ClickSelected, ClickElsewhere, ClickNowhere, ClickPlain, Reached, GaveUp };
    struct Out {
        int dx = 0, dy = 0;         // one step of the stick: right and up are positive
        bool a = false, b = false;
        Event event = Event::None;
        Entry entry;
    };

    // Whether the parts are needed: nothing is worked out while the mouse rests.
    bool wants_parts(const In& in) const { return in.ours && (pending_ || armed_ || in.left || state_ != Rest::Idle || moved(in)); }

    Out poll(const In& in, const std::vector<Part>& parts) {
        Out out;
        if (!in.ours) { reset(); x_ = in.x; y_ = in.y; return out; }
        if (moved(in)) { armed_ = true; moved_ms_ = in.ms; x_ = in.x; y_ = in.y; }
        const bool pressed = in.left && !left_, right_pressed = in.right && !right_;
        left_ = in.left;
        right_ = in.right;
        if (in.other_input) { armed_ = false; pending_ = false; state_ = Rest::Idle; }
        if (right_pressed) { pending_ = false; live_group_ = 0; }
        out.b = in.right;
        if (!in.left) held_a_ = false;

        if (pressed || pending_ || armed_ || state_ != Rest::Idle) {
            const PartTree tree(parts);
            const Entry under = in.inside ? find_entry(tree, in.x, in.y, [&](uint64_t g) { return ignored(g, in.ms); }) : Entry{};
            if (pressed) {
                out.entry = under;
                if (under.selected()) { out.event = Event::ClickSelected; confirm(in.ms); }
                else if (under.found()) {
                    out.event = Event::ClickElsewhere;
                    pending_ = true; want_group_ = under.group; want_row_ = under.row; click_ms_ = in.ms; turns_ = 0; tries_ = 0;
                }
                else if (live_group_ && group_there(tree, live_group_)) out.event = Event::ClickNowhere;   // beside the entries of a menu that is in use
                else { out.event = Event::ClickPlain; confirm(in.ms); }
            }
            steer(in, tree, under, out);
        }
        if (held_a_ || in.ms < a_until_) out.a = true;
        return out;
    }

private:
    enum class Rest { Idle, Press, Release };
    bool moved(const In& in) const { return std::fabs(in.x - x_) > 0.0015f || std::fabs(in.y - y_) > 0.0015f; }
    void reset() { armed_ = pending_ = held_a_ = false; left_ = right_ = true; a_until_ = 0; state_ = Rest::Idle; live_group_ = 0; }
    // What a confirm opens is not steered by a mouse that rests: armed again with its next move.
    void confirm(uint64_t ms) { held_a_ = left_; a_until_ = ms + kTapMs; live_group_ = 0; armed_ = false; }
    static bool group_there(const PartTree& tree, uint64_t g) {
        bool there = false;
        tree.each_entry([&](const Entry& e) { there |= e.group == g; });
        return there;
    }
    bool ignored(uint64_t g, uint64_t ms) const {
        for (const auto& i : ignored_) if (i.group == g && ms < i.until) return true;
        return false;
    }
    void ignore(uint64_t g, uint64_t ms) { ignored_[next_++ % ignored_.size()] = {g, ms + kIgnoreMs}; }

    void steer(const In& in, const PartTree& tree, const Entry& under, Out& out) {
        const Entry e = pending_ ? find_row(tree, want_group_, want_row_) : armed_ ? under : Entry{};
        if (pending_ && in.ms - click_ms_ > kClickMs) { pending_ = false; out.event = Event::GaveUp; out.entry = e; }
        if (state_ == Rest::Press || state_ == Rest::Release) {
            const bool answered = e.found() && e.group == step_group_ && e.selected_row != step_from_;
            if (answered && !answered_) { answered_ = true; tries_ = 0; live_group_ = e.group; }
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
        if (!e.found()) {
            if (armed_ && in.ms - moved_ms_ > kArmedMs) armed_ = false;   // the mouse came to rest beside every entry
            return;
        }
        if (e.selected()) {
            armed_ = false;   // there; the keys and the game may move on from here
            if (pending_) { pending_ = false; out.event = Event::Reached; out.entry = e; confirm(in.ms); held_a_ = false; }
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
    size_t next_ = 0;
    float x_ = -1, y_ = -1;
    bool armed_ = false, pending_ = false, held_a_ = false, left_ = true, right_ = true, answered_ = false;
    uint64_t want_group_ = 0, want_row_ = 0, click_ms_ = 0, a_until_ = 0, live_group_ = 0;
    Rest state_ = Rest::Idle;
    uint64_t moved_ms_ = 0, since_ = 0, released_ = 0, step_group_ = 0, step_row_ = 0, step_from_ = 0;
    int dx_ = 0, dy_ = 0, tries_ = 0, turns_ = 0;
};

}  // namespace nxrt::input
