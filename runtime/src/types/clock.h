// The clocks' shared memory and the C library's time, laid out as the SDK has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct SteadyClockContext {
    uint64_t internal_offset;
    uint64_t source_lo, source_hi;  // the clock source's uuid
};

struct SystemClockContext {
    int64_t offset;
    int64_t time_point;  // a SteadyClockTimePoint, with its source
    uint64_t source_lo, source_hi;
};

// LockFreeAtomicType
template <typename T>
struct LockFreeAtomic {
    uint32_t counter;
    uint32_t _pad_4;
    T value[2];
};

struct TimeSharedMemory {
    LockFreeAtomic<SteadyClockContext> steady;
    LockFreeAtomic<SystemClockContext> local;
    LockFreeAtomic<SystemClockContext> network;
};
static_assert(offsetof(TimeSharedMemory, local) == 0x38);
static_assert(offsetof(TimeSharedMemory, network) == 0x80);

struct TimeVal {
    int64_t seconds, microseconds;
};

}  // namespace nx
