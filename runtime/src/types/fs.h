// nn::fs's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

// nn::fs::DirectoryEntry
struct DirectoryEntry {
    char name[0x301];
    uint8_t _pad_301[0x3];
    int8_t type;  // 0 directory, 1 file
    uint8_t _pad_305[0x3];
    int64_t size;
};
static_assert(offsetof(DirectoryEntry, type) == 0x304);
static_assert(sizeof(DirectoryEntry) == 0x310);

}  // namespace nx
