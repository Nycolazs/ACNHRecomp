// A module's (NSO's) headers
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct ModuleStart {
    uint32_t _unk_0;
    uint32_t mod0_offset;
};

struct Mod0 {
    uint32_t magic;
    int32_t dynamic_offset;  // from here
};

struct Dynamic {
    int64_t tag;
    uint64_t value;
};

}  // namespace nx
