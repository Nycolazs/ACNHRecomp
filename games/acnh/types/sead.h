// sead, the engine
#pragma once

#include <cstddef>
#include <cstdint>

#include <nx/guest.h>

namespace sead {

struct ListNode {
    ListNode* prev;
    ListNode* next;
};

// A list whose items each hold their ListNode `offset` bytes in
struct OffsetList {
    ListNode start_end;
    int32_t count;
    int32_t offset;

    // for (T* item : list.items<T>()); a walk stops after `cap` items, should another thread tear the list mid-walk
    template <typename T>
    struct Items {
        struct It {
            const ListNode* node;
            const ListNode* end;
            int32_t offset;
            int left;

            T* operator*() const { return reinterpret_cast<T*>(uintptr_t(node) - uintptr_t(intptr_t(offset))); }
            It& operator++() { return node = node->next, --left, *this; }
            bool operator!=(std::nullptr_t) const { return node && node != end && left > 0; }
        };

        const OffsetList* list;
        int cap;

        It begin() const { return {list->start_end.next, &list->start_end, list->offset, cap}; }
        std::nullptr_t end() const { return nullptr; }
    };

    template <typename T>
    Items<T> items(int cap = 256) const {
        return {this, cap};
    }
};
static_assert(sizeof(OffsetList) == 0x18);

struct Delegate {
    const uint64_t* vtable;  // [0] invoke(this, ...)
    void* object;
    uint64_t method;
    uint64_t method_adj;
};
static_assert(sizeof(Delegate) == 0x20);

struct SafeString {
    const void* vtable;
    const char* string_top;
};
static_assert(sizeof(SafeString) == 0x10);

struct Heap;

struct IDisposer {
    const void* vtable;
    Heap* disposer_heap;
    ListNode list_node;
};
static_assert(sizeof(IDisposer) == 0x20);

struct Heap {
    IDisposer base;
    SafeString name;
    void* start;
    uint64_t size;
    Heap* parent;
    OffsetList children;
    ListNode list_node;
};
static_assert(offsetof(Heap, name) == 0x20);
static_assert(offsetof(Heap, size) == 0x38);
static_assert(offsetof(Heap, children) == 0x48);
static_assert(offsetof(Heap, list_node) == 0x60);

struct Projection {
    const void* vtable;  // slot 11, doUpdateMatrix, makes `matrix` while dirty; slot 12 makes `device_matrix` from it
    bool dirty;
    bool device_dirty;
    uint8_t _pad_a[0x2];
    float matrix[4][4];
    float device_matrix[4][4];
    uint32_t device_posture;
    float device_z_scale;
    float device_z_offset;
};
static_assert(offsetof(Projection, matrix) == 0xc);
static_assert(offsetof(Projection, device_matrix) == 0x4c);
static_assert(offsetof(Projection, device_posture) == 0x8c);
static_assert(offsetof(Projection, device_z_offset) == 0x94);
static_assert(sizeof(Projection) == 0x98);

struct PerspectiveProjection {
    Projection base;
    float near_z;
    float far_z;
    float fovy;
    float sin_half_fovy;
    float cos_half_fovy;
    float tan_half_fovy;
    float aspect;
    float offset[2];  // a fraction of the frustum
};
static_assert(offsetof(PerspectiveProjection, near_z) == 0x98);
static_assert(offsetof(PerspectiveProjection, fovy) == 0xa0);
static_assert(offsetof(PerspectiveProjection, tan_half_fovy) == 0xac);
static_assert(offsetof(PerspectiveProjection, aspect) == 0xb0);
static_assert(offsetof(PerspectiveProjection, offset) == 0xb4);

struct OrthoProjection {
    Projection base;
    float near_z;
    float far_z;
    float bounds[4];  // top, bottom, left, right
};
static_assert(offsetof(OrthoProjection, bounds) == 0xa0);

struct LookAtCamera {
    const void* vtable;
    float matrix[3][4];  // the view matrix doUpdateMatrix makes
    float pos[3];
    float at[3];
    float up[3];
};
static_assert(offsetof(LookAtCamera, matrix) == 0x8);
static_assert(offsetof(LookAtCamera, pos) == 0x38);
static_assert(offsetof(LookAtCamera, at) == 0x44);
static_assert(offsetof(LookAtCamera, up) == 0x50);

// The engine's thread, kept in a TLS slot, where it looks the current heap up (main+14505f8)
struct Thread {
    uint8_t _unk_0[0xa8];
    sead::Heap* current_heap;
};
static_assert(offsetof(Thread, current_heap) == 0xa8);

}  // namespace sead
