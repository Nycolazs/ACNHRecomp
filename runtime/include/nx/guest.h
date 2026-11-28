// Guest memory as typed objects. Guest addresses are host addresses (nx/cpu.h's ld and st read them as they are), so
// a structure the game or the SDK keeps there is read and written through a struct laid out as it is. Kept out of
// nx/cpu.h, whose text is part of the game library's ABI (CMakeLists.txt, NX_GAME_ABI).
#pragma once

#include <cstddef>
#include <cstdint>

static_assert(sizeof(void*) == 8, "guest structures hold 64-bit pointers");

namespace nx {

// The object at a guest address (a register, a field read with ld)
template <typename T>
T* as(uint64_t address) {
    return reinterpret_cast<T*>(address);
}

// What x29 points at: the caller's record and the return address
struct FrameRecord {
    const FrameRecord* previous;
    uint64_t lr;
};

}  // namespace nx
