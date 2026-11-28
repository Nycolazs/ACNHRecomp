// The headers of an IPC message's data, laid out as the SDK has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

// Before the request's CmifInHeader when the session is a domain
struct DomainInHeader {
    uint8_t type;  // 2: close the object
    uint8_t object_count;
    uint16_t data_size;
    uint32_t object_id;
    uint32_t _pad_8;
    uint32_t token;
};
static_assert(sizeof(DomainInHeader) == 0x10);

struct DomainOutHeader {
    uint32_t object_count;
    uint32_t _pad_4[3];
};
static_assert(sizeof(DomainOutHeader) == 0x10);

struct CmifInHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t command_id;
    uint32_t token;
};
static_assert(sizeof(CmifInHeader) == 0x10);

struct CmifOutHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t result;
    uint32_t token;
};
static_assert(sizeof(CmifOutHeader) == 0x10);

}  // namespace nx
