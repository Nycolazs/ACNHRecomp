// nn::ssl's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct Connection {
    uint64_t id;
    uint64_t context_id;
};

}  // namespace nx
