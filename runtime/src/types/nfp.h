// nn::nfp's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

#include "amiibo.h"

namespace nx::nfp_host {

constexpr uint32_t kApplicationAreaSize = uint32_t(amiibo::kApplicationAreaDataSize);
constexpr size_t kNfpDataSize = 0x298;
constexpr size_t kRegisterInfoSize = 0x100;
constexpr size_t kRegisterInfoPrivateSize = 0x120;

struct Date {
    uint16_t year;
    uint8_t month;
    uint8_t day;
};

struct ModelInfo {
    uint8_t character_id[2];  // in tag order
    uint8_t character_variant;
    uint8_t series;
    uint16_t model_number;
    uint8_t type;
    uint8_t _reserved_7[0x39];
};
static_assert(offsetof(ModelInfo, model_number) == 0x4);
static_assert(sizeof(ModelInfo) == 0x40);

struct CommonInfo {
    Date last_write_date;
    uint16_t write_counter;
    uint16_t version;
    uint32_t application_area_size;
    uint8_t _reserved_c[0x34];
};
static_assert(offsetof(CommonInfo, application_area_size) == 0x8);
static_assert(sizeof(CommonInfo) == 0x40);

struct RegisterInfo {
    uint8_t mii[0x58];  // nn::mii::CharInfo
    Date first_write_date;
    char nickname[41];  // UTF-8
    uint8_t font_region;
    uint8_t _reserved_86[0x7a];
};
static_assert(offsetof(RegisterInfo, nickname) == 0x5c);
static_assert(sizeof(RegisterInfo) == kRegisterInfoSize);

struct AdminInfo {
    uint64_t application_id;  // the program that made the application area
    uint32_t access_id;
    uint8_t _unk_c[0x2];
    uint8_t flags;  // bit 0: the application area is initialized
    uint8_t _unk_f;  // 2
    uint8_t _unk_10;
    uint8_t _unk_11[0xf];
};
static_assert(offsetof(AdminInfo, flags) == 0xe);
static_assert(sizeof(AdminInfo) == 0x20);

// nn::nfp::NfpData; its numbers are big-endian, but for the application area's size
struct NfpData {
    uint8_t magic;  // 0xa5
    uint8_t _unk_1;
    uint8_t tag_write_counter[2];
    uint8_t version_and_flags[4];
    uint8_t _unk_8[0x3c];
    uint8_t write_counter[2];
    uint8_t _unk_46[0x2];
    uint32_t application_area_size;
    uint8_t _unk_4c[0x34];
    uint8_t mii[0x60];
    uint8_t _unk_e0[0xc];
    uint8_t nickname[0x14];
    uint8_t _unk_100[0x80];
    uint8_t application_id[8];
    uint8_t access_id[4];
    uint8_t _unk_18c[0x2];
    uint8_t flags;  // as AdminInfo's
    uint8_t _unk_18f;  // 2
    uint8_t _unk_190[0x30];
    uint8_t application_area[kApplicationAreaSize];
};
static_assert(offsetof(NfpData, write_counter) == 0x44);
static_assert(offsetof(NfpData, mii) == 0x80);
static_assert(offsetof(NfpData, nickname) == 0xec);
static_assert(offsetof(NfpData, application_id) == 0x180);
static_assert(offsetof(NfpData, flags) == 0x18e);
static_assert(offsetof(NfpData, application_area) == 0x1c0);
static_assert(sizeof(NfpData) == kNfpDataSize);

struct TagInfo {
    uint8_t uuid[10];
    uint8_t uuid_length;  // ACNH (main_01D23A50) formats that many uuid bytes
    uint8_t _reserved_b[0x15];
    uint32_t protocol;  // NfcProtocol
    uint32_t tag_type;
    uint8_t _reserved_28[0x30];
};
static_assert(offsetof(TagInfo, protocol) == 0x20);
static_assert(sizeof(TagInfo) == 0x58);

}  // namespace nx::nfp_host
