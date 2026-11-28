// The kernel's types, laid out as the SDK has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct MemoryInfo {
    uint64_t address;
    uint64_t size;
    uint32_t state;
    uint32_t attribute;
    uint32_t permission;
    uint32_t ipc_count;
    uint32_t device_count;
    uint32_t _pad_24;
};
static_assert(sizeof(MemoryInfo) == 0x28);

}  // namespace nx
