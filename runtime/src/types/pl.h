// nn::pl's types and the shared fonts' header, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct FontHeader {
    uint32_t magic;
    uint32_t size;
};

struct SharedFontData {
    uint32_t type;  // SharedFontType
    uint32_t _pad_4;
    uint64_t address;
    uint64_t size;
};
static_assert(sizeof(SharedFontData) == 0x18);

}  // namespace nx
