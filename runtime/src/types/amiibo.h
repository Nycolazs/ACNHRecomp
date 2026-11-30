// An amiibo's bytes, as its tag and the SDK have them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx::amiibo {

constexpr size_t kMinTagSize = 0x208;
constexpr size_t kPlainLayoutSize = 0x218;
constexpr size_t kApplicationAreaDataSize = 0xD8;

#pragma pack(push, 1)
struct AmiiboModelInfo {
    uint16_t character_id = 0;
    uint8_t character_variant = 0;
    uint8_t amiibo_type = 0;
    uint16_t model_number = 0;
    uint8_t series = 0;
    uint8_t constant_value = 0;
    uint8_t padding[4]{};
};
#pragma pack(pop)

// A tag's data in the order its keys are made over. What a dump has in the clear is copied; the settings and the
// application data are encrypted and stay zero without the keys.
struct PlainData {
    uint8_t tag_config[0x8];  // tag 0x08: the UID check byte, an internal byte, the static lock bytes, the CC
    uint8_t data_hmac[0x20];  // tag 0x80
    uint8_t magic;  // tag 0x10: 0xA5
    uint8_t write_counter[2];  // big-endian
    uint8_t version;

    // Encrypted, from tag 0x14
    uint8_t flags;  // the low nibble is the font region; the high one, the admin flags
    uint8_t country_code;
    uint8_t crc_counter[2];
    uint8_t setup_date[2];  // tag 0x18
    uint8_t write_date[2];
    uint8_t crc[4];
    uint8_t nickname[0x14];  // tag 0x20: UTF-16BE

    // Encrypted, from tag 0xA0
    uint8_t mii[0x60];  // the owner's, as store data
    uint8_t title_id[8];  // tag 0x100: big-endian
    uint8_t application_write_counter[2];
    uint8_t application_area_id[4];
    uint8_t _unk_ba[0x22];
    uint8_t application_area[kApplicationAreaDataSize];  // tag 0x130

    uint8_t tag_hmac[0x20];  // tag 0x34
    uint8_t uid[8];  // tag 0x00
    uint8_t model_info[0xc];  // tag 0x54
    uint8_t keygen_salt[0x20];  // tag 0x60
    uint8_t _unk_208[0x10];
};
static_assert(offsetof(PlainData, magic) == 0x28);
static_assert(offsetof(PlainData, flags) == 0x2c);
static_assert(offsetof(PlainData, nickname) == 0x38);
static_assert(offsetof(PlainData, mii) == 0x4c);
static_assert(offsetof(PlainData, title_id) == 0xac);
static_assert(offsetof(PlainData, application_area) == 0xdc);
static_assert(offsetof(PlainData, tag_hmac) == 0x1b4);
static_assert(offsetof(PlainData, uid) == 0x1d4);
static_assert(offsetof(PlainData, model_info) == 0x1dc);
static_assert(sizeof(PlainData) == kPlainLayoutSize);

// A tag as dumped, up to the end of its data
struct RawTag {
    uint8_t uid[sizeof PlainData::uid];
    uint8_t tag_config[sizeof PlainData::tag_config];
    uint8_t magic;
    uint8_t write_counter[sizeof PlainData::write_counter];
    uint8_t version;
    uint8_t settings[0x20];  // encrypted
    uint8_t tag_hmac[sizeof PlainData::tag_hmac];
    uint8_t model_info[sizeof PlainData::model_info];
    uint8_t keygen_salt[sizeof PlainData::keygen_salt];
    uint8_t data_hmac[sizeof PlainData::data_hmac];
    uint8_t application_data[0x168];  // encrypted
};
static_assert(offsetof(RawTag, tag_config) == 0x8);
static_assert(offsetof(RawTag, magic) == 0x10);
static_assert(offsetof(RawTag, tag_hmac) == 0x34);
static_assert(offsetof(RawTag, model_info) == 0x54);
static_assert(offsetof(RawTag, keygen_salt) == 0x60);
static_assert(offsetof(RawTag, data_hmac) == 0x80);
static_assert(offsetof(RawTag, application_data) == 0xa0);
static_assert(sizeof(RawTag) == kMinTagSize);

}  // namespace nx::amiibo
