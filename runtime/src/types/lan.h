// ldn_mitm's packets (ldn_net.h)
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct LanHeader {
    uint32_t magic;
    uint8_t type;
    uint8_t compressed;
    uint16_t length;  // of what follows
    uint16_t decompressed_length;
    uint8_t _reserved_a[0x2];
};
static_assert(sizeof(LanHeader) == 0xc);

}  // namespace nx
