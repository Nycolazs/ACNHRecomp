// Super Mario Bros. Wonder's classes that the runtime reads
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx::nvn {

// Super Mario Bros. Wonder's sead::GameFramework, as far as this hook reads it
struct WonderFramework {
    uint8_t _unk_0[0x118];

    // The main thread's last frame: GetSystemTick ticks from the end of the previous present wait to the end of this
    // frame's calc and draw recording
    uint64_t frame_ticks;

    uint8_t _unk_120[0x12c];
    uint32_t max_interval;
    uint8_t _unk_250[0x10];
    uint32_t step;
    uint32_t intervals[2];  // the interval it asked for; both are clamped alike
};
static_assert(offsetof(WonderFramework, frame_ticks) == 0x118);
static_assert(offsetof(WonderFramework, max_interval) == 0x24c);
static_assert(offsetof(WonderFramework, step) == 0x260);
static_assert(offsetof(WonderFramework, intervals) == 0x264);

}  // namespace nx::nvn
