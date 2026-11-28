// Clicking with the mouse (the touch screen) in ACNH's UI. Two UI systems answer it:
//  - guiTouchManager (main+31c3b50): the game's own touch support, buttons registered in a touch tree (the software
//    keyboard, confirmation windows). runtime/src/hle_hid.cpp feeds it touches as the console does; one hook here
//    reaches the window buttons the game leaves out of reach.
//  - the focus managers of the layout framework (main+3c48c60): every list with a cursor (dialogue choices, menus).
//    They know no touch; a click on one of their items moves the cursor there and presses A, as a player would, and
//    the mouse moving over one moves the cursor there.
//  - the message window: a click while it waits for the next page presses A.
// docs/ACNH.md ("Touch / mouse") has the overview.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <nx/runtime.h>

#include "acnh_types.h"

namespace nx {

using acnh::GuiTouchManager;
using acnh::TouchNode;
using acnh::TouchSlot;
using Lp::UI::FocusCursor;
using Lp::UI::FocusEvent;
using Lp::UI::FocusNavigator;
using Lp::UI::FocusNode;
using Lp::UI::KeyHandler;
using Lp::UI::PaneGroup;
using nn::ui2d::Pane;

namespace {

// ---- guiTouchManager ------------------------------------------------------------------------------------------

// The windows layer: a window's buttons hang under its content node (window+0x4d0), which has no pane of its own.
// Opening and activating a window (main+3195360, main+31975e0) clear that node's bit 0 and only a scrolling content
// pane (main+319b8d0) sets it again, so in the confirmation windows ("Are you OK with ...?": Rethink It / OK) the
// buttons were out of reach and a click did nothing. In that layer, a node without a pane under an enabled parent is
// enabled, below the windows' own nodes (the layer's children): a window that is not up keeps its node off, and with
// it everything under it.
void enable_groups(TouchNode* node, int depth) {
    for (; node && depth < 16; node = node->next_sibling) {
        if (!(node->flags & 1)) {
            TouchNode* parent = node->parent;
            if (!depth || node->pane || !parent || !(parent->flags & 1)) continue;

            node->flags = uint16_t(node->flags | 1);
        }

        enable_groups(node->first_child, depth + 1);
    }
}

// The frame on which a touch ended on a button of the touch tree (it pressed that button): the focus managers leave
// that click alone.
std::atomic<uint64_t> g_gui_click_frame{0};

}  // namespace

// guiTouchManager::update, right before its hit tests (3.0.2: main+31c3f98, x24 = the manager; 2.0.7: main+200eac4,
// x19, games/acnh/v2_0_7.cpp).
void acnh_gui_touch_update(uint64_t manager) {
    auto* m = as<GuiTouchManager>(manager);
    if (!m) return;

    enable_groups(m->roots[1].first_child, 0);

    for (int k = 0; k < m->slot_count && k < 16; k++) {
        TouchSlot* s = m->slots[k];
        if (s && s->ended && s->grabbed) g_gui_click_frame = g_frame.load();
    }
}

namespace {

void gui_touch_update(CPU& c) { acnh_gui_touch_update(c.x[24]); }

// ---- focus managers -------------------------------------------------------------------------------------------

// A focus manager is an Lp::UI::FocusNavigator, its targets FocusNodes and its cursor entries FocusCursors
// (acnh_types.h). Setting the focus as the game does (main+31017d0): the old target is told it leaves, main+3c48b68
// (manager, player, target, 0) moves it, the new target's vtable[3] runs and the entry takes its position.
// 3.0.2's addresses; 2.0.7 passes its own (games/acnh/v2_0_7.cpp).
uint64_t g_set_focus = 0x3c48b68;
constexpr float kLayoutToScreen = 1280.0f / 1920.0f;
// Screen pixels around an item that still count as on it: an item's rectangle is often its text alone (the
// "Confirm." button: 13 high); a click near no item takes the nearest one this close.
constexpr float kPad = 6.0f, kNear = 24.0f;

struct Click {
    bool pending = false;
    int32_t x = 0, y = 0;  // may be negative, beside the 16:9 UI
    uint64_t frame = 0;
    uint64_t until = 0;  // the last frame it waits for a taker
    bool woke = false;
};
Click g_click;

// The mouse moved to (x, y) (button up) on `frame`: the item under it takes the cursor, without A.
struct Hover {
    bool pending = false;
    int32_t x = 0, y = 0;  // may be negative, beside the 16:9 UI
    uint64_t frame = 0;
};
Hover g_hover;
uint64_t g_hover_polled = ~0ull;

bool tracing() {
    static const bool on = std::getenv("NX_TRACE_TOUCH") != nullptr;
    return on;
}

// Calls guest code at main+offset with these arguments on a copy of the context; the stack below the caller's.
uint64_t guest(CPU& c, uint64_t offset, uint64_t a0, uint64_t a1 = 0, uint64_t a2 = 0, uint64_t a3 = 0) {
    CPU saved = c;
    c.x[0] = a0, c.x[1] = a1, c.x[2] = a2, c.x[3] = a3;
    c.x[31] = (saved.x[31] - 0x200) & ~0xfull;
    call(c, offset < kModuleBase ? kModuleBase + offset : offset);
    uint64_t r = c.x[0];
    c = saved;
    return r;
}

void set_focus(CPU& c, FocusNavigator* mgr, FocusCursor* entry, FocusNode* target) {
    FocusNode* cur = entry->node;
    if (cur == target) return;

    if (cur) {
        uint64_t ev = (c.x[31] - 0x40) & ~0xfull;
        *as<FocusEvent>(ev) = {.node = cur};

        sead::Delegate& d = cur->focus_delegates[1];
        guest(c, d.vtable[0], uint64_t(&d), 1, ev);
        entry->node = nullptr;
    }

    guest(c, g_set_focus, uint64_t(mgr), 0, uint64_t(target), 0);
    guest(c, target->vtable[3], uint64_t(target));
    entry->pos[0] = target->centre[0];
    entry->pos[1] = target->centre[1];
}

// Whether the layout framework made this pane a ScissorPane (main+3a19720): it clips what is under it.
bool is_scissor(const Pane* pane) {
    auto* list = pane->ext_user_data;
    if (!list) return false;

    auto* entries = reinterpret_cast<const nn::ui2d::ResExtUserData*>(list + 1);
    for (int k = 0; k < list->count; k++)
        if (entries[k].name_offset &&
            !std::strcmp(reinterpret_cast<const char*>(&entries[k]) + entries[k].name_offset, "ScissorOn"))
            return true;

    return false;
}

// The part of an item's rectangle (layout units) that its ScissorPanes let through, as they clip their drawing
// (main+3a30834): the phone keeps its next page's icons enabled, beside the screen. False if there is none.
bool visible_rect(const FocusNode* t, float (&centre)[2], float (&size)[2]) {
    const Pane* pane = nullptr;
    if (auto* accessor = t->pane_accessor; accessor && accessor->target) {
        uint32_t kind = *accessor->functions;
        if (kind >= 1 && kind <= 10) {
            pane = static_cast<const Pane*>(accessor->target);
        } else if (kind == 11) {
            for (auto* entry : static_cast<const PaneGroup*>(accessor->target)->panes.items<PaneGroup::Entry>(1))
                pane = entry->pane;
        }
    }

    float lo[2], hi[2];
    for (int k = 0; k < 2; k++) {
        lo[k] = t->centre[k] - t->size[k] * 0.5f;
        hi[k] = t->centre[k] + t->size[k] * 0.5f;
    }

    for (; pane; pane = pane->parent) {
        if (!is_scissor(pane)) continue;

        for (int k = 0; k < 2; k++) {
            float half = std::fabs(pane->size[k] * pane->global_matrix[k][k]) * 0.5f;
            float at = pane->global_matrix[k][3];
            int base = pane->base_position >> (2 * k) & 3;  // of it, that point is: 1 the left or top edge, 2 the other
            if (base) at += (base == 1) == (k == 0) ? half : -half;
            lo[k] = std::max(lo[k], at - half);
            hi[k] = std::min(hi[k], at + half);
        }
    }

    for (int k = 0; k < 2; k++) {
        centre[k] = (lo[k] + hi[k]) * 0.5f;
        size[k] = hi[k] - lo[k];
    }

    return size[0] > 0 && size[1] > 0;
}

// The enabled target of this manager under (x, y) on the screen (the smallest one if they overlap; else the nearest
// within kNear, unless `nearest` is false: hovering), or null. With `disabled`, the disabled ones only.
FocusNode* target_at(FocusNavigator* mgr, float x, float y, bool disabled = false, bool nearest = true) {
    FocusNode *best = nullptr, *near = nullptr;
    float best_area = INFINITY, near_dist = kNear;

    for (FocusNode* t : mgr->nodes.items<FocusNode>()) {
        if (bool(t->focusable_players & 1) == disabled) continue;

        float centre[2], size[2];
        if (!visible_rect(t, centre, size)) continue;

        float cx = 640.0f + centre[0] * kLayoutToScreen, cy = 360.0f - centre[1] * kLayoutToScreen;
        float hw = size[0] * kLayoutToScreen * 0.5f, hh = size[1] * kLayoutToScreen * 0.5f;
        if (!(hw < 2000 && hh < 2000)) continue;

        float dx = std::fabs(x - cx) - hw, dy = std::fabs(y - cy) - hh;  // outside the rectangle by
        if (dx <= kPad && dy <= kPad) {
            if (hw * hh < best_area) best = t, best_area = hw * hh;
        } else {
            float d = std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f));
            if (d < near_dist) near = t, near_dist = d;
        }
    }

    return best ? best : nearest ? near : nullptr;
}

bool has_enabled(FocusNavigator* mgr) {
    for (FocusNode* t : mgr->nodes.items<FocusNode>())
        if (t->focusable_players & 1) return true;

    return false;
}

// NX_TRACE_TOUCH: a click that missed lists the manager's enabled items (screen rectangles).
void log_targets(FocusNavigator* mgr) {
    for (FocusNode* t : mgr->nodes.items<FocusNode>()) {
        if (!(t->focusable_players & 1)) continue;

        float cx = 640.0f + t->centre[0] * kLayoutToScreen, cy = 360.0f - t->centre[1] * kLayoutToScreen;
        float w = t->size[0] * kLayoutToScreen, h = t->size[1] * kLayoutToScreen;
        log("acnh: click missed manager %llx: item %llx at %.0f x %.0f, %.0f x %.0f", (unsigned long long)mgr,
            (unsigned long long)t->focus_delegates[0].object, cx, cy, w, h);
    }
}

// Hovering: the item under a mouse that moved takes the cursor (the managers of this frame and the next get it).
void focus_hover(CPU& c, uint64_t f) {
    if (g_hover_polled != f) {
        g_hover_polled = f;
        uint32_t x, y;
        if (mouse_take_hover(x, y)) g_hover = {true, int32_t(x), int32_t(y), f};
        else if (g_hover.pending && f > g_hover.frame + 1) g_hover.pending = false;
    }

    auto* mgr = as<FocusNavigator>(c.x[0]);
    if (!g_hover.pending || !mgr || (c.x[3] & 1) || mgr->cursor_count == 0) return;

    FocusCursor* entry = mgr->cursors[0];
    if (!entry || !entry->node) return;  // a list that shows no cursor is left asleep

    FocusNode* t = target_at(mgr, float(g_hover.x), float(g_hover.y), false, false);
    if (!t) return;

    g_hover.pending = false;
    if (t == entry->node) return;

    if (tracing())
        log("acnh: mouse over %d x %d: item %llx takes the cursor", g_hover.x, g_hover.y,
            (unsigned long long)t->focus_delegates[0].object);
    set_focus(c, mgr, entry, t);
}

// main+3c48c60 (x0 = the manager, w3 bit 0: input blocked), before it reads this frame's input.
void focus_input(CPU& c) {
    uint64_t f = g_frame.load();
    if (!g_click.pending) focus_hover(c, f);
    if (!g_click.pending) {
        uint32_t x, y;
        uint64_t at;
        if (!touch_take_tap(x, y, at)) return;
        g_click = {true, int32_t(x), int32_t(y), at, at + 6, false};
    }
    // A frame later, once guiTouchManager has had its turn with the same click; a few frames to find a taker.
    if (f <= g_click.frame) return;
    if (f > g_click.until || g_gui_click_frame >= g_click.frame) {
        g_click.pending = false;
        return;
    }

    auto* mgr = as<FocusNavigator>(c.x[0]);
    if (!mgr || (c.x[3] & 1) || mgr->cursor_count == 0) return;

    FocusCursor* entry = mgr->cursors[0];
    if (!entry) return;

    FocusNode* t = target_at(mgr, float(g_click.x), float(g_click.y));

    // A list that shows no cursor yet (all its items disabled) waits for a first button press, as on the console
    // (the style choice of the intro): one A wakes it, then the click is tried again for a while.
    if (!t && !g_click.woke && !entry->node && !has_enabled(mgr) &&
        target_at(mgr, float(g_click.x), float(g_click.y), true)) {
        g_click.woke = true;
        g_click.until = f + 45;
        if (tracing()) log("acnh: click at %d x %d on a list without a cursor: A to wake it", g_click.x, g_click.y);
        hid_hold_buttons(1 /* A */, 3);
        return;
    }

    if (!t) {
        if (tracing()) log_targets(mgr);
        return;
    }

    g_click.pending = false;
    if (tracing())
        log("acnh: click at %d x %d: item %llx (target %llx, manager %llx), focus and A", g_click.x, g_click.y,
            (unsigned long long)t->focus_delegates[0].object, (unsigned long long)t, (unsigned long long)mgr);
    set_focus(c, mgr, entry, t);
    hid_hold_buttons(1 /* A */, 3);
}

// ---- messages ---------------------------------------------------------------------------------------------------

// The layout framework's button handlers (main+3c4b870 runs them after the page's focus manager, main+3c4b1fc each,
// x0 = it, w3 bit 0: input blocked) are Lp::UI::KeyHandlers (acnh_types.h), the object their trigger delegate
// calls their owner. The message window's page turner (class main+0x49fc8f0, its handlers on the buttons A and B
// advance the text) is on only while a page is fully shown and waits, the ▼ under it. A click then (one no list item
// took in two frames, anywhere on the screen) presses A; with no message waiting, a click in the world does nothing.
uint64_t g_page_turner = 0x49fc8f0;

void button_input(CPU& c) {
    auto* h = as<KeyHandler>(c.x[0]);
    if (!h || (c.x[3] & 1) || !h->enabled) return;

    auto* owner = static_cast<const uint64_t*>(h->event_delegates[0].object);  // its vtable first
    if (tracing() && owner && *owner) {  // which classes own the buttons that are on (porting the turner)
        static std::atomic<uint64_t> seen[32];
        uint64_t vt = *owner;
        bool known = false;
        for (auto& s : seen) {
            uint64_t v = s.load();
            if (v == vt) { known = true; break; }
            if (!v && s.compare_exchange_strong(v, vt)) break;
        }
        if (!known) log("acnh: a button handler is on, owner class %s", describe(vt).c_str());
    }

    if (!owner || *owner != kModuleBase + g_page_turner) return;

    uint64_t f = g_frame.load();
    if (!g_click.pending) {
        uint32_t x, y;
        uint64_t at;
        if (!touch_take_tap(x, y, at)) return;
        g_click = {true, int32_t(x), int32_t(y), at, at + 6, false};
    }
    if (f < g_click.frame + 2) return;
    if (f > g_click.until || g_gui_click_frame >= g_click.frame) {
        g_click.pending = false;
        return;
    }
    g_click.pending = false;
    if (tracing()) log("acnh: click at %d x %d while a message waits: A", g_click.x, g_click.y);
    hid_hold_buttons(1 /* A */, 3);
}

}  // namespace

// For 2.0.7 (games/acnh/v2_0_7.cpp): the same hooks at its own addresses.
void acnh_focus_input(CPU& c, uint64_t set_focus) {
    g_set_focus = set_focus;
    focus_input(c);
}
void acnh_button_input(CPU& c, uint64_t page_turner) {
    g_page_turner = page_turner;
    button_input(c);
}

NX_HOOK(0x31c3f98, gui_touch_update);
NX_HOOK(0x3c48c60, focus_input);
NX_HOOK(0x3c4b1fc, button_input);

}  // namespace nx
