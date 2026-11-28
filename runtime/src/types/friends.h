// nn::friends' types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

// nn::friends::UserPresence
struct UserPresence {
    uint8_t uid[16];
    int64_t last_online;
    uint32_t status;  // PresenceStatus
    uint8_t same_presence_group;
    uint8_t _pad_1d[0x3];
    uint8_t app_storage[0xc0];  // the app's key/value pairs
};
static_assert(sizeof(UserPresence) == 0xe0);

// nn::friends::Friend
struct FriendEntry {
    uint8_t uid[16];
    uint64_t network_service_account_id;
    char nickname[0x21];
    uint8_t _pad_39[0x7];
    UserPresence presence;
    uint8_t favorite;
    uint8_t is_new;
    uint8_t _pad_122[0x6];
    uint8_t valid;
    uint8_t _unk_129[0xd7];
};
static_assert(offsetof(FriendEntry, presence) == 0x40);
static_assert(offsetof(FriendEntry, favorite) == 0x120);
static_assert(offsetof(FriendEntry, valid) == 0x128);
static_assert(sizeof(FriendEntry) == 0x200);

// nn::friends::FriendFilter
struct FriendFilter {
    uint32_t presence;  // 0 any, 1 online, 2 online play, 3 either
    bool favorite_only;
    bool same_app_presence_only;
    bool same_app_played_only;
    bool any_app_played_only;
    uint64_t presence_group_id;
};
static_assert(sizeof(FriendFilter) == 0x10);

}  // namespace nx
