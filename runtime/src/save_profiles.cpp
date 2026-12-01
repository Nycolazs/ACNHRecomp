#include "save_profiles.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "ini_file.h"
#include "save_lock.h"
#include "save_log.h"
#include "save_storage.h"

namespace fs = std::filesystem;

namespace nx::save_profiles {

namespace {

constexpr const char* kDefaultId = "default";
constexpr const char* kActiveFile = "active.txt";
constexpr const char* kSwitchFile = "switching.txt";  // the profile that a switch is about to bring in

using namespace nx::save_storage;

fs::path profiles_root(const std::string& data_root) { return user_dir(data_root) / "profiles"; }

fs::path profile_dir(const std::string& data_root, const std::string& id) {
    return profiles_root(data_root) / u8_path(id);
}

void set_err(std::string* out, const std::string& v) {
    if (out) *out = v;
}

// Whole UTF-8 characters: Windows can't make a path of anything else.
bool valid_utf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        if (!n || i + n > s.size()) return false;
        unsigned v = n == 1 ? c : c & (0x7Fu >> n);
        for (size_t k = 1; k < n; k++) {
            const unsigned char d = static_cast<unsigned char>(s[i + k]);
            if (d < 0x80 || d > 0xBF) return false;
            v = v << 6 | (d & 0x3Fu);
        }
        if ((n == 3 && v < 0x800) || (n == 4 && (v < 0x10000 || v > 0x10FFFF)) || (v >= 0xD800 && v < 0xE000)) return false;
        i += n;
    }
    return true;
}

bool valid_id(const std::string& id) {
    if (id.empty() || id.size() > 200 || id == "." || id == ".." || !valid_utf8(id)) return false;
    for (char ch : id) {
        if (ch == '/' || ch == '\\' || ch == ':' || static_cast<unsigned char>(ch) < 0x20) return false;
    }
    return true;
}

// The profiles' ids, sorted. False when the folder can't be listed whole: that isn't "no profiles".
bool profile_ids(const std::string& data_root, std::vector<std::string>& ids) {
    std::error_code ec;
    fs::directory_iterator it(profiles_root(data_root), ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        const fs::file_status st = fs::status(it->path(), e2);
        if (st.type() == fs::file_type::not_found) continue;  // a link to nothing
        if (e2) return false;
        if (const std::string id = path_utf8(it->path().filename()); fs::is_directory(st) && valid_id(id)) ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    return !ec;
}

enum class Name { Ok, Missing, Bad, Failed };

// A file that holds a profile's id: its first line, as ids can have spaces. Bad: no id, or no such profile.
Name read_name(const std::string& data_root, const char* file, std::string& id) {
    std::string text;
    id.clear();
    switch (read_ini(profiles_root(data_root) / file, text)) {
        case IniRead::Failed: return Name::Failed;
        case IniRead::Missing: return Name::Missing;
        case IniRead::Ok: break;
    }
    id = text.substr(0, text.find_first_of("\r\n"));
    id.erase(0, id.find_first_not_of(" \t"));
    id.erase(id.find_last_not_of(" \t") + 1);
    if (valid_id(id)) {
        std::error_code ec;
        const fs::file_status st = fs::status(profile_dir(data_root, id), ec);
        if (fs::is_directory(st)) return Name::Ok;
        if (ec && st.type() != fs::file_type::not_found) return Name::Failed;
    }
    id.clear();
    return Name::Bad;
}

// Whole and on the disk, or not at all.
bool write_name(const std::string& data_root, const char* file, const std::string& id, std::string* error) {
    const fs::path to = profiles_root(data_root) / file, tmp = profiles_root(data_root) / (std::string(file) + ".tmp");
    std::error_code ec;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << id << '\n';
        out.close();
        if (!out) {
            fs::remove(tmp, ec);
            return set_err(error, "cannot write " + path_utf8(tmp)), false;
        }
    }
    if (!sync_dir(tmp, error)) return fs::remove(tmp, ec), false;
    fs::rename(tmp, to, ec);
    if (!ec) {  // it is what will be read: not a failure
        std::string sync;
        if (!sync_dir(profiles_root(data_root), &sync)) log("save_profiles: %s", sync.c_str());
        return true;
    }
    std::error_code e2;
    fs::remove(tmp, e2);
    return set_err(error, "cannot write " + path_utf8(to) + ": " + ec.message()), false;
}

void remove_all_quiet(const fs::path& p) {
    std::error_code ec;
    fs::remove_all(p, ec);
}

// `kept`: where the profile's copy went, if it had one.
bool replace_profile_save(const std::string& data_root, const fs::path& profile_dir, const fs::path& src_root,
                          fs::path& kept, std::string* error) {
    fs::path staging = profile_dir / "device_save.new";
    std::error_code ec;
    remove_all_quiet(staging);
    if (!copy_tree(src_root, staging, error)) return remove_all_quiet(staging), false;
    if (!flat_save(staging, error)) return remove_all_quiet(staging), false;
    if (check_save(staging) != Save::Whole || !same_tree(src_root, staging)) {
        remove_all_quiet(staging);
        return set_err(error, "the copy of the save isn't the same as it: nothing was changed"), false;
    }
    if (!sync_tree(staging, error)) return remove_all_quiet(staging), false;
    if (!keep_replaced(data_root, profile_dir, &kept, error)) return remove_all_quiet(staging), false;
    fs::rename(staging, profile_dir / "device_save", ec);
    if (ec) {
        put_back(kept, profile_dir);
        remove_all_quiet(staging);
        return set_err(error, "cannot install the save: " + ec.message()), false;
    }
    remove_all_quiet(profile_dir / "device_save.size");
    return sync_dir(profile_dir, error);
}

std::string next_profile_id(const std::string& data_root) {
    fs::path root = profiles_root(data_root);
    for (int n = 2; n < 10000; ++n) {
        std::string id = std::string("island-") + std::to_string(n);
        std::error_code ec;
        if (!fs::exists(profile_dir(data_root, id), ec)) return id;
    }
    return "island-" + std::to_string(std::time(nullptr));
}

// A deleted profile goes here in one step, and is then removed: cut short, no part of it is left as a profile.
fs::path deleted_dir(const std::string& data_root) { return user_dir(data_root) / "profile.deleted"; }

fs::path copy_of(const std::string& data_root, const std::string& id) { return profile_dir(data_root, id) / "device_save"; }

bool drop_journal(const std::string& data_root, std::string* error) {
    std::error_code ec;
    fs::remove(profiles_root(data_root) / kSwitchFile, ec);
    if (ec) return set_err(error, "cannot remove " + std::string(kSwitchFile) + ": " + ec.message()), false;
    sync_dir(profiles_root(data_root), nullptr);
    return true;
}

// Whose island is in play (save_profiles.h), with the lock held. `own`: the profile made for it when that isn't known.
bool settle(const std::string& data_root, std::string& active, std::string& own, std::string* error) {
    active.clear(), own.clear();
    if (!recover(data_root, error)) return false;
    std::error_code ec;
    fs::create_directories(profiles_root(data_root), ec);
    if (ec) return set_err(error, "cannot create profiles folder: " + ec.message()), false;
    remove_all_quiet(deleted_dir(data_root));  // the rest of a profile that the player deleted

    const fs::path live = device_dir(data_root);
    const Holds there = holds(live);
    if (there == Holds::Unknown) return set_err(error, "cannot read " + path_utf8(live) + ": nothing was changed"), false;
    std::vector<std::string> ids;
    std::string named, target;
    const Name marker = read_name(data_root, kActiveFile, named), pending = read_name(data_root, kSwitchFile, target);
    if (!profile_ids(data_root, ids) || marker == Name::Failed || pending == Name::Failed) {
        return set_err(error, "cannot read " + path_utf8(profiles_root(data_root)) + " (or " + kActiveFile + " or " +
                                  kSwitchFile + " in it), which says whose island is in play: nothing was changed"),
               false;
    }
    std::vector<fs::path> copies;
    for (const std::string& id : ids) copies.push_back(copy_of(data_root, id));
    if (!settle_old(data_root, copies, error)) return false;

    if (marker == Name::Ok && pending == Name::Missing) return active = named, true;
    if (marker == Name::Ok && pending == Name::Ok && named == target) {  // it had only this left to do
        active = named;
        return drop_journal(data_root, error);
    }

    if (ids.empty()) {
        active = kDefaultId;
        fs::create_directories(profile_dir(data_root, active), ec);
        if (ec) return set_err(error, "cannot create profile: " + ec.message()), false;
        if (!park_active_into_profile(data_root, profile_dir(data_root, active), error)) return false;
        log("save_profiles: the save in play is profile %s's", active.c_str());
    } else {
        // The switch's two first: another profile can have the same copy.
        std::vector<std::string> order;
        if (!named.empty()) order.push_back(named);
        if (!target.empty()) order.push_back(target);
        order.insert(order.end(), ids.begin(), ids.end());
        if (there == Holds::Files) {
            for (const std::string& id : order)
                if (active.empty() && same_tree(live, copy_of(data_root, id))) active = id;
            // From before there was an active.txt, or with one that was lost: the only profile's.
            if (active.empty() && marker == Name::Missing && pending == Name::Missing && ids.size() == 1) active = ids[0];
        } else {  // an empty slot: only a profile without a save can have it
            if (!target.empty() && holds(copy_of(data_root, target)) == Holds::Nothing) active = target;
            for (const std::string& id : order)
                if (active.empty() && holds(copy_of(data_root, id)) == Holds::Nothing) active = id;
        }
        if (active.empty()) {
            const std::string made = next_profile_id(data_root);
            if (!fs::create_directory(profile_dir(data_root, made), ec))
                return set_err(error, "cannot create profile: " + (ec ? ec.message() : made)), false;
            if (!park_active_into_profile(data_root, profile_dir(data_root, made), error)) {
                fs::remove(profile_dir(data_root, made), ec);  // when it is empty
                return false;
            }
            active = own = made;
            log("save_profiles: it isn't known whose island is in play: it has its own profile, %s", active.c_str());
        }
    }
    if (!write_name(data_root, kActiveFile, active, error)) return false;
    return drop_journal(data_root, error);
}

// The lock and settle(), for what changes profiles. Not when the island in play had to be given its own.
bool begin(const std::string& data_root, SaveLock& lock, std::string& active, std::string* error) {
    switch (lock.take(data_root, false, 500)) {
        case SaveLock::Result::Busy:
            return set_err(error, "a game or another launcher is using the saves: close it first"), false;
        case SaveLock::Result::Failed: return set_err(error, lock.error() + ": nothing was changed"), false;
        case SaveLock::Result::Unsupported: log("save_profiles: this folder can't have locks"); break;
        case SaveLock::Result::Held: break;
    }
    std::string own;
    if (!settle(data_root, active, own, error)) return false;
    if (own.empty()) return true;
    set_err(error, "it wasn't known which profile the island in play was of, so it now has its own: " + own +
                       ". Nothing else was changed");
    return false;
}

// With the lock held and settled: `prev` is in play.
bool activate(const std::string& data_root, const std::string& prev, const std::string& id, std::string* error,
              const BackupHook& backup, bool start_empty, bool* partial) {
    const fs::path target = profile_dir(data_root, id), save = copy_of(data_root, id);
    std::error_code ec;
    if (!fs::is_directory(target, ec)) return set_err(error, "profile not found: " + id), false;
    if (prev == id) return true;
    const Save what = check_save(save);
    if (what == Save::Unknown) return set_err(error, "cannot read " + path_utf8(save) + ": nothing was changed"), false;
    if (what == Save::Partial && !start_empty) {
        if (partial) *partial = true;
        return set_err(error, "the save in " + path_utf8(save) + " isn't whole: nothing was changed"), false;
    }

    if (backup && check_save(device_dir(data_root)) == Save::Whole) {
        std::string berr;
        if (!backup(&berr)) return set_err(error, "backup before switch failed: " + berr), false;
    }
    if (!park_active_into_profile(data_root, profile_dir(data_root, prev), error)) return false;
    if (what == Save::Partial && !keep_replaced(data_root, target, nullptr, error)) return false;

    // Cut short from here on, settle() finds out which of the two is in play. So it does after a failure: what is
    // said is what happened.
    std::string why;
    if (!write_name(data_root, kSwitchFile, id, &why) ||
        !promote_profile_into_active(data_root, target, what != Save::Whole, &why) ||
        !write_name(data_root, kActiveFile, id, &why)) {
        std::string now, own, unsettled;
        if (!settle(data_root, now, own, &unsettled))
            return set_err(error, why + ". It isn't known which island is in play: " + unsettled), false;
        if (now != id)
            return set_err(error, why + (own.empty() ? ". The island in play didn't change"
                                                     : ". The island in play now has its own profile: " + own)), false;
        log("save_profiles: %s, but the switch was made", why.c_str());
    }
    drop_journal(data_root, nullptr);  // these two: else settle() does them
    settle_old(data_root, {copy_of(data_root, prev), save}, nullptr);
    log("save_profiles: activated profile %s", id.c_str());
    return true;
}

}  // namespace

bool ensure_migrated(const std::string& data_root, std::string* error, std::string* own) {
    std::string active, made;
    if (own) own->clear();
    SaveLock lock;
    const SaveLock::Result r = lock.take(data_root, false, 500);
    if (r == SaveLock::Result::Busy || r == SaveLock::Result::Failed) {
        std::string target;
        const InPlay now = in_play(data_root);
        if ((now == InPlay::Present || now == InPlay::None) && read_name(data_root, kActiveFile, active) == Name::Ok &&
            read_name(data_root, kSwitchFile, target) == Name::Missing)
            return true;
        return set_err(error, r == SaveLock::Result::Busy ? "a game or another launcher is using the saves: close it first"
                                                          : lock.error()), false;
    }
    const bool ok = settle(data_root, active, made, error);
    if (own) *own = made;
    return ok;
}

bool switch_pending(const std::string& data_root) {
    std::string target;
    const InPlay now = in_play(data_root);
    return now == InPlay::Aside || now == InPlay::Unreadable ||
           read_name(data_root, kSwitchFile, target) != Name::Missing;
}

std::vector<ProfileInfo> list_profiles(const std::string& data_root) {
    std::vector<ProfileInfo> out;
    std::vector<std::string> ids;
    profile_ids(data_root, ids);
    for (const std::string& id : ids) {
        ProfileInfo p;
        p.id = id;
        fs::path save = copy_of(data_root, id);
        p.has_save = flat_save(save, nullptr);
        if (p.has_save) {
            p.island_name = island_display_name(save);
            p.last_modified = last_modified(save);
        }
        out.push_back(std::move(p));
    }
    std::sort(out.begin(), out.end(), [](const ProfileInfo& a, const ProfileInfo& b) {
        if (a.id == kDefaultId) return true;
        if (b.id == kDefaultId) return false;
        return a.id < b.id;
    });
    return out;
}

std::string read_active_id(const std::string& data_root) {
    std::string id;
    return read_name(data_root, kActiveFile, id) == Name::Ok ? id : std::string();
}

std::string create_empty_profile(const std::string& data_root, std::string* error) {
    SaveLock lock;
    std::string active;
    if (!begin(data_root, lock, active, error)) return std::string();
    const std::string id = next_profile_id(data_root);
    std::error_code ec;
    if (!fs::create_directory(profile_dir(data_root, id), ec))
        return set_err(error, "cannot create profile: " + (ec ? ec.message() : id)), std::string();
    log("save_profiles: created empty profile %s", id.c_str());
    return id;
}

bool activate_profile(const std::string& data_root, const std::string& id, std::string* error, BackupHook backup,
                      bool start_empty, bool* partial) {
    if (partial) *partial = false;
    if (!valid_id(id)) return set_err(error, "invalid profile"), false;
    SaveLock lock;
    std::string active;
    if (!begin(data_root, lock, active, error)) return false;
    return activate(data_root, active, id, error, backup, start_empty, partial);
}

bool delete_profile(const std::string& data_root, const std::string& id, std::string* error) {
    if (!valid_id(id)) return set_err(error, "invalid profile"), false;
    SaveLock lock;
    std::string active;
    if (!begin(data_root, lock, active, error)) return false;

    std::vector<std::string> ids;
    if (!profile_ids(data_root, ids)) return set_err(error, "cannot read the profiles: nothing was changed"), false;
    if (ids.size() <= 1) return set_err(error, "cannot delete the only save profile"), false;
    const fs::path target = profile_dir(data_root, id);
    std::error_code ec;
    if (!fs::is_directory(target, ec)) return set_err(error, "profile not found: " + id), false;

    if (id == active) {  // another one is played from now on: one that can be
        std::string next;
        for (const std::string& other : ids) {
            if (other == id || !next.empty()) continue;
            const Save what = check_save(copy_of(data_root, other));
            if (what == Save::Whole || what == Save::None) next = other;
        }
        if (next.empty()) return set_err(error, "no other profile has a save that can be read: nothing was changed"), false;
        if (!activate(data_root, active, next, error, {}, false, nullptr)) return false;
    }

    const fs::path gone = deleted_dir(data_root);
    remove_all_quiet(gone);
    fs::rename(target, gone, ec);
    if (ec && ec != std::errc::cross_device_link)
        return set_err(error, "cannot delete " + path_utf8(target) + ": " + ec.message()), false;
    const fs::path rest = ec ? target : gone;
    remove_all_quiet(rest);
    if (fs::status(rest, ec).type() != fs::file_type::not_found)
        return set_err(error, "cannot delete all of " + path_utf8(rest)), false;
    log("save_profiles: deleted profile %s", id.c_str());
    return true;
}

bool import_into_profile(const std::string& data_root, const std::string& id, const std::string& from,
                         std::string* error) {
    if (!valid_id(id)) return set_err(error, "invalid profile"), false;
    SaveLock lock;
    std::string active;
    if (!begin(data_root, lock, active, error)) return false;

    const fs::path target = profile_dir(data_root, id);
    std::error_code ec;
    if (!fs::is_directory(target, ec)) return set_err(error, "profile not found: " + id), false;

    fs::path root;
    if (!find_acnh_save_root(u8_path(from), &root, error)) return false;
    if (id == active) {
        if (fs::equivalent(root, device_dir(data_root), ec)) return set_err(error, "this is the current save"), false;
        // The island in play is newer than its profile's copy: it goes there first, then to user/replaced/.
        if (!park_active_into_profile(data_root, target, error)) return false;
    }
    fs::path kept;
    if (!replace_profile_save(data_root, target, root, kept, error)) return false;
    if (id == active) {  // checked: never an empty folder
        std::string why;
        if (!promote_profile_into_active(data_root, target, false, &why) &&
            !same_tree(device_dir(data_root), copy_of(data_root, id))) {
            return set_err(error, why + ". The save was imported into the profile, but the island in play " +
                                      (same_tree(device_dir(data_root), kept / "device_save")
                                           ? "didn't change"
                                           : "isn't known: close the launcher and open it again")), false;
        }
        settle_old(data_root, {kept / "device_save"}, nullptr);  // else the next start does
    }

    log("save_profiles: imported save into profile %s", id.c_str());
    return true;
}

}  // namespace nx::save_profiles
