// Shared ACNH device save filesystem helpers (launcher + runtime). Paths are UTF-8. Nothing here throws.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace nx::save_storage {

std::filesystem::path u8_path(const std::string& s);
std::string path_utf8(const std::filesystem::path& p);

std::filesystem::path user_dir(const std::string& data_root);
std::filesystem::path device_dir(const std::string& data_root);
std::filesystem::path device_size_file(const std::string& data_root);

bool flat_save(const std::filesystem::path& d, std::string* why = nullptr);
// The save folder in `path` itself, or the only one one or two levels below (JKSV / Checkpoint layouts).
bool find_acnh_save_root(const std::filesystem::path& path, std::filesystem::path* root, std::string* why = nullptr);
bool non_empty_dir(const std::filesystem::path& d);

// What a save folder holds. Unknown: it can't be listed, so it must not be taken for an empty one.
enum class Holds { Nothing, Files, Unknown };
Holds holds(const std::filesystem::path& d);
// Whether a save can be played (flat_save's files). Unknown: some of it can't be read, so it isn't known to be partial.
enum class Save { None, Whole, Partial, Unknown };
Save check_save(const std::filesystem::path& d);
// The same folders and files, byte by byte (links left out, as copy_tree does). False when one can't be read.
bool same_tree(const std::filesystem::path& a, const std::filesystem::path& b);
// On the disk, not only in the system's memory: a power cut after this can't take it back. The second one is for a
// folder's own list of names (a rename).
bool sync_tree(const std::filesystem::path& d, std::string* error);
bool sync_dir(const std::filesystem::path& d, std::string* error);

// Moves profile_dir's device_save (and its .size) to user/replaced/<profile>-<time>-<n>/ before something takes its
// place. The program never deletes what is there: nothing in a save tells two islands of the same name apart, nor
// which copy has the latest progress. `to`: where it went, "" when there was nothing.
bool keep_replaced(const std::string& data_root, const std::filesystem::path& profile_dir, std::filesystem::path* to,
                   std::string* error);
void put_back(const std::filesystem::path& kept, const std::filesystem::path& profile_dir);  // undoes keep_replaced
struct Replaced {
    size_t count = 0;
    uint64_t bytes = 0;
};
Replaced replaced(const std::string& data_root);

// user/device_save.old is where swap_in puts the save in play aside. recover() puts it back when nothing is in play.
// False when that fails, or when it can't be told whether one is: nothing may start or change then, as a new island
// would take its place.
bool recover(const std::string& data_root, std::string* error = nullptr);
// What user/device_save is, from one look at it.
enum class InPlay {
    Present,
    None,        // there is none, nor one aside
    Aside,       // there is none, and device_save.old isn't known to be empty: recover()'s
    Unreadable,  // it can't be told, or it isn't a folder
};
InPlay in_play(const std::string& data_root);
// One that a swap cut short left behind, with a save in play: deleted when it is the same as that one or as one of
// `copies`, else kept (user/replaced/).
bool settle_old(const std::string& data_root, const std::vector<std::filesystem::path>& copies, std::string* error);
// Replaces user/device_save with the folder `staging` (a sibling path on the same volume). The save that was in play is
// left as device_save.old: settle_old, with the caller's copy of it.
enum class Swap {
    Unchanged,
    Swapped,  // also when it isn't known to be on the disk yet
    Unknown,  // it failed half way and couldn't be undone: nothing is in play until recover()
};
Swap swap_in(const std::string& data_root, const std::filesystem::path& staging, std::string* error);

bool copy_tree(const std::filesystem::path& src, const std::filesystem::path& dst, std::string* error);
bool copy_file_if_exists(const std::filesystem::path& src, const std::filesystem::path& dst, std::string* error);

std::string island_display_name(const std::filesystem::path& device_save);
std::string last_modified(const std::filesystem::path& device_save);

// Copies the live user/device_save tree into profile_dir/device_save (+ device_save.size), checked against the live
// one and on the disk. What was there is kept (keep_replaced), unless it is the same. The live one isn't changed.
bool park_active_into_profile(const std::string& data_root, const std::filesystem::path& profile_dir,
                              std::string* error);
// Puts a checked copy of profile_dir/device_save, or an empty folder, in the place of user/device_save, by renames.
// True only when that is what is there now; after false, it may or may not have changed. The save that was in play is
// left as device_save.old (settle_old).
bool promote_profile_into_active(const std::string& data_root, const std::filesystem::path& profile_dir,
                                 bool empty_profile, std::string* error);

}  // namespace nx::save_storage
