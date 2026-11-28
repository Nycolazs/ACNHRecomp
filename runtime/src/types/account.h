// nn::account's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

// nn::account::Uid
struct Uid {
    uint64_t lo, hi;
};

struct PreselectedUser {
    uint32_t magic;
    uint32_t selected;
    Uid uid;
    uint8_t _reserved_18[0x70];
};
static_assert(sizeof(PreselectedUser) == 0x88);

struct ProfileBase {
    Uid uid;
    uint64_t last_edit;
    char nickname[0x20];
};
static_assert(sizeof(ProfileBase) == 0x38);

// What the player select applet answers with
struct PselUiReturnArg {
    uint64_t result;
    Uid uid;
};
static_assert(sizeof(PselUiReturnArg) == 0x18);

}  // namespace nx
