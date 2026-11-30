#include "amiibo_decode.h"

#include <cstddef>
#include <cstring>

namespace nx::amiibo {

namespace {

// Only the fields that are clear in a dump. The HMACs are kept as stored; this keyless reader does not check them.
void copy_clear_fields(const RawTag& tag, PlainData& plain) {
    memcpy(plain.tag_config, tag.tag_config, sizeof plain.tag_config);
    memcpy(plain.data_hmac, tag.data_hmac, sizeof plain.data_hmac);
    plain.magic = tag.magic;
    memcpy(plain.write_counter, tag.write_counter, sizeof plain.write_counter);
    plain.version = tag.version;
    memcpy(plain.tag_hmac, tag.tag_hmac, sizeof plain.tag_hmac);
    memcpy(plain.uid, tag.uid, sizeof plain.uid);
    memcpy(plain.model_info, tag.model_info, sizeof plain.model_info);
    memcpy(plain.keygen_salt, tag.keygen_salt, sizeof plain.keygen_salt);
}

void parse_model_info(const uint8_t* model, DecodedTag& out) {
    out.model.character_id = uint16_t(uint16_t(model[0]) << 8) | model[1];
    out.model.character_variant = model[2];
    out.model.amiibo_type = model[3];
    out.model.model_number = uint16_t(uint16_t(model[4]) << 8) | model[5];
    out.model.series = model[6];
    out.model.constant_value = model[7];
}

}  // namespace

bool decoded_tag_valid(const DecodedTag& tag) {
    return tag.uid_length == 7 && tag.model.character_id != 0;
}

bool decode_tag_dump(const uint8_t* tag, size_t tag_size, DecodedTag& out, std::string* err) {
    if (err) err->clear();
    auto refuse = [err](const char* why) {
        if (err) *err = why;
        return false;
    };
    if (!tag || tag_size < kMinTagSize) return refuse("Not a valid Amiibo dump size.");
    const auto& raw = *reinterpret_cast<const RawTag*>(tag);
    if (raw.magic != 0xA5 || raw.uid[0] != 0x04) return refuse("Not an Amiibo dump.");

    DecodedTag decoded{};
    copy_clear_fields(raw, decoded.plain);

    parse_model_info(raw.model_info, decoded);
    if (decoded.model.character_id == 0) return refuse("An Amiibo dump without its figure's id.");

    memcpy(decoded.uid, raw.uid, 7);
    decoded.uid_length = 7;
    decoded.application_area_id = 0;
    decoded.app_area_initialized = false;

    if (!decoded_tag_valid(decoded)) return refuse("Not an Amiibo dump.");
    out = decoded;
    return true;
}

}  // namespace nx::amiibo
