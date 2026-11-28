// nn::ui2d, the SDK's layouts
#pragma once

#include <cstddef>
#include <cstdint>

#include <nx/guest.h>

namespace nn::util {

struct IntrusiveListNode {
    IntrusiveListNode* prev;
    IntrusiveListNode* next;
};

}  // namespace nn::util

namespace nn::ui2d {

// An entry of a pane's extended user data; its name is at name_offset from the entry
struct ResExtUserData {
    uint32_t name_offset;  // 0: no name
    uint32_t data_offset;
    uint16_t data_count;
    uint8_t type;
    uint8_t _pad_b[0x1];
};
static_assert(sizeof(ResExtUserData) == 0xc);

// The usd1 block of a pane in its layout file, count ResExtUserData after it
struct ResExtUserDataList {
    char magic[4];
    uint32_t size;
    uint16_t count;
    uint8_t _pad_a[0x2];
};
static_assert(sizeof(ResExtUserDataList) == 0xc);

struct Pane {
    const uint64_t* vtable;
    nn::util::IntrusiveListNode link;  // in its parent's children
    Pane* parent;
    nn::util::IntrusiveListNode children;  // the list's head
    float translate[3];
    float rotate[3];
    float scale[2];
    float size[2];

    // 0x1 visible; 0x10 Calculate makes the global matrix again; 0x20 it is made from user_matrix; 0x40 it is set by
    // hand and not made
    uint8_t flags;

    uint8_t alpha;
    uint8_t global_alpha;  // alpha times its parents', made by Calculate

    // Bits 0-1 and 2-3: its base point (1 left or top, 2 right or bottom); 4-5 and 6-7: the edge of its parent it is
    // placed from
    uint8_t base_position;

    uint8_t flags_ex;
    uint8_t _pad_5d[0x3];
    uint32_t system_data_flags;  // a bit per kind of system data in its extended user data
    uint8_t _pad_64[0xc];
    float global_matrix[3][4];  // layout units
    const float (*user_matrix)[4];
    const ResExtUserDataList* ext_user_data;  // null: none
    char name[25];
    char user_data[9];
    uint8_t _pad_d2[0xe];
};
static_assert(offsetof(Pane, link) == 0x8);
static_assert(offsetof(Pane, parent) == 0x18);
static_assert(offsetof(Pane, children) == 0x20);
static_assert(offsetof(Pane, translate) == 0x30);
static_assert(offsetof(Pane, rotate) == 0x3c);
static_assert(offsetof(Pane, scale) == 0x48);
static_assert(offsetof(Pane, size) == 0x50);
static_assert(offsetof(Pane, flags) == 0x58);
static_assert(offsetof(Pane, base_position) == 0x5b);
static_assert(offsetof(Pane, system_data_flags) == 0x60);
static_assert(offsetof(Pane, global_matrix) == 0x70);
static_assert(offsetof(Pane, user_matrix) == 0xa0);
static_assert(offsetof(Pane, name) == 0xb0);
static_assert(offsetof(Pane, user_data) == 0xc9);
static_assert(sizeof(Pane) == 0xe0);

}  // namespace nn::ui2d
