// The game's own classes. The names of the unnamed ones are descriptions.
#pragma once

#include <cstddef>
#include <cstdint>

#include "nn.h"
#include "sead.h"

namespace acnh {

// What a touch node runs on an event: vtable[4](delegate, the touch's position)
struct TouchEvent {
    const uint64_t* const* delegate;
    uint8_t _unk_8[0x28];
};
static_assert(sizeof(TouchEvent) == 0x30);

// A node of guiTouchManager's touch tree
struct TouchNode {
    TouchNode* parent;
    TouchNode* first_child;
    TouchNode* prev_sibling;
    TouchNode* next_sibling;
    nn::ui2d::Pane* pane;  // hit only while it is visible with some alpha, up through its parents
    nn::ui2d::Pane* clip_pane;
    float rect[4];  // x0, y0, x1, y1 in screen pixels, from the pane
    float clip_rect[4];

    // 0x1 enabled: hit-tested along with what is under it (a hit on a disabled one plays Decide_Invalid); 0x2 left out
    // of hit tests with what is under it; 0x4 its touch is down; 0x8 grabbed by a press until it is released; 0x10 the
    // touch is on it; 0x20 hit anywhere; 0x40 takes its parent's clip_pane as it is attached; 0x100 a touch sliding
    // onto it grabs it, not only a press; 0x200 tested alone even when disabled
    uint16_t flags;

    // While grabbed and on it, on_repeat runs on the repeat_delay-th frame and then every repeat_interval frames
    uint8_t repeat_frames;
    uint8_t repeat_delay;
    uint8_t repeat_interval;

    uint8_t _unk_55[0xb];
    TouchEvent on_press;
    TouchEvent on_release;
    TouchEvent on_enter;  // with on_press, as the touch comes onto it
    TouchEvent on_click;  // released while on it
    TouchEvent on_leave;  // slid off while grabbed (TouchUnselect)
    TouchEvent on_hold;  // each frame while grabbed
    TouchEvent on_repeat;
    TouchEvent on_drag_start;
    TouchEvent on_drag_end;  // released while dragging, at the touch's end position
    float press_pos[2];

    // 0: a drag goes to the nearest parent that has one; 1 vertical, 2 horizontal, others any way. It starts once the
    // touch is 16 pixels from press_pos
    int32_t drag_mode;

    bool tracking;  // pressed, press_pos taken, not dragging yet
    bool dragging;
    bool drag_at_once;
};
static_assert(offsetof(TouchNode, prev_sibling) == 0x10);
static_assert(offsetof(TouchNode, pane) == 0x20);
static_assert(offsetof(TouchNode, rect) == 0x30);
static_assert(offsetof(TouchNode, clip_rect) == 0x40);
static_assert(offsetof(TouchNode, flags) == 0x50);
static_assert(offsetof(TouchNode, repeat_interval) == 0x54);
static_assert(offsetof(TouchNode, on_press) == 0x60);
static_assert(offsetof(TouchNode, on_leave) == 0x120);
static_assert(offsetof(TouchNode, on_drag_end) == 0x1e0);
static_assert(offsetof(TouchNode, press_pos) == 0x210);
static_assert(offsetof(TouchNode, drag_mode) == 0x218);
static_assert(offsetof(TouchNode, drag_at_once) == 0x21e);
static_assert(sizeof(TouchNode) == 0x220);

// A touch the manager follows
struct TouchSlot {
    uint32_t finger_id;  // -1: free
    uint8_t down;
    uint8_t pressed;  // went down this sample
    uint8_t released;  // went up this sample
    uint8_t ended;  // the button it grabbed takes the click, then it is cleared
    float pos[2];  // -FLT_MAX: none
    float prev_pos[2];
    float start_pos[2];
    float end_pos[2];
    float delta[2];
    TouchNode* grabbed;
    TouchNode* hit;  // the node under it
};
static_assert(offsetof(TouchSlot, ended) == 0x7);
static_assert(offsetof(TouchSlot, delta) == 0x28);
static_assert(offsetof(TouchSlot, grabbed) == 0x30);
static_assert(offsetof(TouchSlot, hit) == 0x38);

struct GuiTouchManager {
    bool drag_at_once;  // a press starts a drag at once, as one does while another touch drags
    bool disabled;  // update does nothing
    uint8_t _unk_2[0x2];
    int32_t slot_count;
    TouchSlot* slots[16];  // slot_count of them; at most 16 are read
    TouchNode roots[2];  // the tree's two layers; the hit test takes the second, the windows, while it has nodes
};
static_assert(offsetof(GuiTouchManager, slots) == 0x8);
static_assert(offsetof(GuiTouchManager, roots) == 0x88);

// The editor's pen. The game has a touch reader for it (main+2fb0630, which keeps `rect`), shared with the bulletin
// board's handwriting, but makes the buffer it reads into for the bulletin board only.
struct CanvasCursor {
    const uint64_t* vtable;
    uint8_t _unk_8[0x14];
    float pos[2];  // in the canvas, 0 to 1, y up
    uint8_t _unk_24[0x18];
    float rect[4];  // of the canvas's view: left, bottom, right, top in layout units; 0: not known yet
    float zoom;
    uint8_t _unk_50[0x4];
    float centre[2];  // the view's, in the canvas
};
static_assert(offsetof(CanvasCursor, pos) == 0x1c);
static_assert(offsetof(CanvasCursor, rect) == 0x3c);
static_assert(offsetof(CanvasCursor, zoom) == 0x4c);
static_assert(offsetof(CanvasCursor, centre) == 0x54);

struct DesignTool {
    const uint64_t* vtable;  // [12]: whether the pen moves with it
};

struct DesignEdit {
    uint8_t _unk_0[0x8f8];
    uint32_t tool;
    DesignTool* tools[19];
};
static_assert(offsetof(DesignEdit, tools) == 0x900);

struct MyDesignEditCanvasCtrl {
    const uint64_t* vtable;
    uint8_t _unk_8[0x268];
    CanvasCursor* cursor;
    uint8_t _unk_278[0x10];
    DesignEdit* edit;
    uint8_t _unk_290[0x5e];
    bool active;
    uint8_t _unk_2ef[0x101];
    bool draw;  // set on each frame A is held (main+300ab74), cleared after the canvas took it
};
static_assert(offsetof(MyDesignEditCanvasCtrl, cursor) == 0x270);
static_assert(offsetof(MyDesignEditCanvasCtrl, edit) == 0x288);
static_assert(offsetof(MyDesignEditCanvasCtrl, active) == 0x2ee);
static_assert(offsetof(MyDesignEditCanvasCtrl, draw) == 0x3f0);

// A page of the game's UI: what its buttons run
struct ViewPage {
    const uint64_t* vtable;
    uint8_t _unk_8[0x460];
    int32_t delegates_per_event;
    int32_t event_count;
    sead::Delegate* delegates;  // delegates_per_event for each event
};
static_assert(offsetof(ViewPage, delegates_per_event) == 0x468);
static_assert(offsetof(ViewPage, delegates) == 0x470);

// The physics singleton (game.cpp)
struct Phive {
    uint8_t _unk_0[0x8];
    void* system;  // null until it is built
};

// What the engine's clear on bind keeps (diag.cpp)
struct ClearBuffer {
    uint32_t _unk_0;
    uint32_t flags;  // 2: cleared this frame
    uint8_t _unk_8[0x18];
};
static_assert(sizeof(ClearBuffer) == 0x20);

struct ClearTarget {
    uint8_t _unk_0[0x368];
    uint32_t buffer_count;
    uint32_t _pad_36c;
    ClearBuffer* buffers;
    uint8_t _unk_378[0x62];
    uint16_t base_index;
    uint8_t _unk_3dc[0x1ec];
    uint32_t flags;
};
static_assert(offsetof(ClearTarget, buffers) == 0x370);
static_assert(offsetof(ClearTarget, base_index) == 0x3da);
static_assert(offsetof(ClearTarget, flags) == 0x5c8);

struct ClearContext {
    uint8_t _unk_0[0x58];
    uint32_t buffer_index;  // from ClearTarget::base_index
};

}  // namespace acnh
