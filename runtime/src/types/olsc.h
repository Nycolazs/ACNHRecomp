// nn::olsc's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct BackupInfo {
    uint64_t id;
    int64_t time;  // posix
    uint8_t custom[0x400];
};
static_assert(sizeof(BackupInfo) == 0x410);

}  // namespace nx
