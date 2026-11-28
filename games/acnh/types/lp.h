// Lp::UI, the framework of the game's pages
#pragma once

#include <cstddef>
#include <cstdint>

#include "nn.h"
#include "sead.h"

namespace Lp::UI {

struct FocusNavigator;

struct KeyDelegate {
    sead::Delegate delegate;  // vtable[0](this, kind, event) invokes it; unbound: one that does nothing
    bool bound;
    uint8_t _pad_21[0x7];
};
static_assert(sizeof(KeyDelegate) == 0x28);

// A pane, or a group of them, looked up by name in a layout
struct PaneAccessor {
    const uint64_t* vtable;
    void* target;  // by *functions: 1 to 10 the nn::ui2d::Pane, by its class; 11 a PaneGroup; 0 none
    void* layout;
    const uint32_t* functions;  // what is done to the target goes through it
};
static_assert(offsetof(PaneAccessor, target) == 0x8);
static_assert(offsetof(PaneAccessor, functions) == 0x18);

// The panes of a name that several have; a question about the group is the first one's to answer
struct PaneGroup {
    struct Entry {
        sead::ListNode list_node;
        nn::ui2d::Pane* pane;
        const uint32_t* functions;
    };

    sead::OffsetList panes;
};
static_assert(offsetof(PaneGroup::Entry, pane) == 0x10);

// A focusable item of a list (one per item; the item's +0x218 points to it). The game's ItemCursorTarget, or the
// DisplayCursorTarget that adds display_pane_accessor
struct FocusNode {
    const uint64_t* vtable;  // [3] its update: the navigator runs it on every node before taking the input
    sead::ListNode list_node;  // in its navigator's nodes
    FocusNavigator* navigator;  // the one whose list holds it; links to nodes of other navigators are not followed

    // Invoked with (0, event) as the node takes the focus, (1, event) as it leaves it; event: {node, u32 player, u32,
    // the input or null}. The object of [0] is the node's item, as NX_TRACE_TOUCH logs it
    sead::Delegate focus_delegates[2];

    KeyDelegate key_delegates[4][32];  // by key event (trigger, release, repeat, hold) and button, while focused
    FocusNode* links[4];  // up, down, left, right
    FocusNode* links_extra[4];

    // Its pane's rectangle (main+3c49f4c: the pane's global matrix applied to its local rectangle) in layout units:
    // 1920x1080, origin at the centre, y up
    float centre[2];
    float size[2];

    uint32_t focusable_players;  // a bit per player
    uint32_t consumed_keys;  // the buttons with a bound key delegate: it takes them from the handlers after it

    // With it, a trigger delegate that returns true takes every button
    bool consume_all;

    uint8_t _pad_14b9[0x7];
    PaneAccessor* pane_accessor;  // of the pane its rectangle and hit test come from, found by the item's name for it

    // Of the pane the cursor is shown at: looked up by the item's second name, or pane_accessor's when that finds none
    PaneAccessor* display_pane_accessor;
};
static_assert(offsetof(FocusNode, list_node) == 0x8);
static_assert(offsetof(FocusNode, navigator) == 0x18);
static_assert(offsetof(FocusNode, focus_delegates) == 0x20);
static_assert(offsetof(FocusNode, key_delegates) == 0x60);
static_assert(offsetof(FocusNode, links) == 0x1460);
static_assert(offsetof(FocusNode, centre) == 0x14a0);
static_assert(offsetof(FocusNode, size) == 0x14a8);
static_assert(offsetof(FocusNode, focusable_players) == 0x14b0);
static_assert(offsetof(FocusNode, consume_all) == 0x14b8);
static_assert(offsetof(FocusNode, pane_accessor) == 0x14c0);
static_assert(sizeof(FocusNode) == 0x14d0);

// A player's cursor in a FocusNavigator
struct FocusCursor {
    uint32_t player;
    float pos[2];  // where the cursor is drawn: its node's centre
    uint8_t _pad_c[0x4];
    FocusNode* node;
    int32_t key_states[32];  // by button
    int32_t direction_state;
    int32_t key_repeat_counts[32];
    int32_t direction_repeat_count;
    uint32_t last_direction;
    bool locked;  // takes no direction input
};
static_assert(offsetof(FocusCursor, pos) == 0x4);
static_assert(offsetof(FocusCursor, node) == 0x10);
static_assert(offsetof(FocusCursor, key_states) == 0x18);
static_assert(offsetof(FocusCursor, key_repeat_counts) == 0x9c);
static_assert(offsetof(FocusCursor, last_direction) == 0x120);
static_assert(sizeof(FocusCursor) == 0x128);

// What the layout framework moves the cursor with in a page's list (main+3c48c60 runs it each frame)
struct FocusNavigator {
    sead::OffsetList nodes;  // of FocusNode, by list_node
    uint32_t cursor_count;
    uint8_t _pad_1c[0x4];
    FocusCursor** cursors;  // one per player
    float area_min[2];  // the area a wrapping move crosses, in layout units: -640, -360 to 640, 360
    float area_max[2];
    float diagonal[2];  // x and y of a diagonal move's direction: the area's diagonal
    bool cursor_follows_node;  // each frame the cursor moves to its node's centre
    bool ignore_vertical;  // up and down move nothing
    bool ignore_horizontal;  // left and right move nothing
    bool wrap_vertical;  // a move past the top or bottom node comes in from the other side
    bool wrap_horizontal;
    bool search_back_unfocused;  // with no node, a move that finds nothing looks the other way
    bool diagonal_vertical_first;  // a diagonal move along the links takes the vertical one first
    bool restart_repeat_on_new_direction;
    uint32_t analog_mask;
};
static_assert(offsetof(FocusNavigator, cursor_count) == 0x18);
static_assert(offsetof(FocusNavigator, cursors) == 0x20);
static_assert(offsetof(FocusNavigator, diagonal) == 0x38);
static_assert(offsetof(FocusNavigator, cursor_follows_node) == 0x40);
static_assert(offsetof(FocusNavigator, analog_mask) == 0x48);
static_assert(sizeof(FocusNavigator) == 0x50);

enum class ButtonId : int32_t {
    Invalid = -1, Up, Down, Left, Right, A, B, X, Y, L, R, Zl, Zr, LeftStick, RightStick, Plus, Minus
};

// Watches one button for a player (main+3c4b1fc runs each after the page's FocusNavigator)
struct KeyHandler {
    sead::ListNode list_node;
    uint32_t player;
    ButtonId key;
    sead::Delegate event_delegates[5];  // trigger, release, cancel, repeat, hold
    int32_t state;
    bool enabled;
    bool consume_key;
    bool consume_all;
    uint8_t _pad_bf;
    void* anim_tag;
};
static_assert(offsetof(KeyHandler, player) == 0x10);
static_assert(offsetof(KeyHandler, event_delegates) == 0x18);
static_assert(offsetof(KeyHandler, state) == 0xb8);
static_assert(offsetof(KeyHandler, enabled) == 0xbc);
static_assert(offsetof(KeyHandler, anim_tag) == 0xc0);
static_assert(sizeof(KeyHandler) == 0xc8);

struct FocusEvent {
    FocusNode* node;
    uint64_t player;
    uint64_t _unk_10;
};

}  // namespace Lp::UI
