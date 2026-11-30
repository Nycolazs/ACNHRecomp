// nn::npns's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct NotificationData {
    uint8_t _unk_0[0x6];  // the game fills +0x0 and +0x4
    uint16_t payload_length;
    uint8_t _unk_8[0x98];
    uint8_t payload[0x1000];
};
static_assert(offsetof(NotificationData, payload_length) == 0x6);
static_assert(offsetof(NotificationData, payload) == 0xa0);
static_assert(sizeof(NotificationData) == 0x10a0);

}  // namespace nx
