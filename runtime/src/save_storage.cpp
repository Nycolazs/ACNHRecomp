#include "save_storage.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "ini_file.h"
#include "save_log.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace nx::save_storage {

namespace {

void set_err(std::string* out, const std::string& v) {
    if (out) *out = v;
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool remove_all_quiet(const fs::path& p) {
    std::error_code ec;
    fs::remove_all(p, ec);
    return !ec;
}

}  // namespace

fs::path u8_path(const std::string& s) { return fs::u8path(s); }

std::string path_utf8(const fs::path& p) {
    try {
        auto s = p.u8string();
        return std::string(s.begin(), s.end());
    } catch (...) {  // Windows: a name that isn't text
        return std::string();
    }
}

fs::path user_dir(const std::string& data_root) { return u8_path(data_root) / "user"; }

fs::path device_dir(const std::string& data_root) { return user_dir(data_root) / "device_save"; }

fs::path device_size_file(const std::string& data_root) { return user_dir(data_root) / "device_save.size"; }

bool flat_save(const fs::path& d, std::string* why) {
    if (!is_dir(d)) return set_err(why, "folder not found"), false;
    if (!is_file(d / "main.dat")) return set_err(why, "main.dat missing"), false;
    if (!is_file(d / "mainHeader.dat")) return set_err(why, "mainHeader.dat missing"), false;
    if (!is_file(d / "Villager0" / "personal.dat")) return set_err(why, "Villager0/personal.dat missing"), false;
    return true;
}

std::vector<fs::path> subdirs(const fs::path& d) {
    std::vector<fs::path> v;
    std::error_code ec;
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec)) v.push_back(it->path());
    std::sort(v.begin(), v.end());
    return v;
}

bool find_acnh_save_root(const fs::path& d, fs::path* root, std::string* why) {
    std::string own_why;
    if (flat_save(d, &own_why)) return *root = d, true;
    if (!is_dir(d)) return set_err(why, own_why), false;
    std::vector<fs::path> found;
    for (const fs::path& a : subdirs(d)) {
        if (flat_save(a, nullptr)) {
            found.push_back(a);
            continue;
        }
        for (const fs::path& b : subdirs(a))
            if (flat_save(b, nullptr)) found.push_back(b);
    }
    if (found.size() == 2 && found[0].filename() == "0" && found[1].filename() == "1" &&
        found[0].parent_path() == found[1].parent_path())
        found.pop_back();
    if (found.empty()) return set_err(why, own_why), false;
    if (found.size() > 1)
        return set_err(why, std::to_string(found.size()) + " saves in this folder: choose one of them"), false;
    *root = found[0];
    return true;
}

bool non_empty_dir(const fs::path& d) {
    std::error_code ec;
    return is_dir(d) && !fs::is_empty(d, ec) && !ec;
}

namespace {

fs::path old_dir(const std::string& data_root) { return user_dir(data_root) / "device_save.old"; }

#if !defined(_WIN32)
bool sync_path(const fs::path& p, std::string* error) {
    const int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return set_err(error, "cannot open " + path_utf8(p) + ": " + std::strerror(errno)), false;
#if defined(__APPLE__)  // fsync alone leaves it in the drive's memory there
    int r = fcntl(fd, F_FULLFSYNC);
    if (r != 0) r = fsync(fd);
#else
    const int r = fsync(fd);
#endif
    const int e = errno;
    close(fd);
    if (r == 0 || e == EINVAL || e == ENOSYS || e == ENOTSUP) return true;  // a file system that can't
    return set_err(error, "cannot write " + path_utf8(p) + " to the disk: " + std::strerror(e)), false;
}
#else
bool sync_path(const fs::path& p, std::string* error) {
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;  // a folder or a read-only file: it can't be asked for
    const bool ok = FlushFileBuffers(h) || GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_INVALID_FUNCTION;
    CloseHandle(h);
    return ok ? true : (set_err(error, "cannot write " + path_utf8(p) + " to the disk"), false);
}
#endif

// A folder of its own in user/replaced/.
bool new_kept(const std::string& data_root, const std::string& label, fs::path& kept, std::string* error) {
    const fs::path root = user_dir(data_root) / "replaced";
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) return set_err(error, "cannot create " + path_utf8(root) + ": " + ec.message()), false;
    const std::string name = label + "-" + std::to_string((long long)std::time(nullptr)) + "-";
    for (int n = 1; n < 10000; n++) {
        kept = root / u8_path(name + std::to_string(n));
        if (fs::create_directory(kept, ec)) {
            if (sync_dir(root, error) && sync_dir(root.parent_path(), error)) return true;  // before anything is in it
            return fs::remove(kept, ec), false;
        }
        // false, with no error, when it is there already
        if (ec) return set_err(error, "cannot create " + path_utf8(kept) + ": " + ec.message()), false;
    }
    return set_err(error, "cannot keep the save that would be replaced"), false;
}

// A rename; to another disk (user/ or profiles/ can be a link), a checked copy, then the removal.
bool move_tree(const fs::path& from, const fs::path& to, std::string* error) {
    std::error_code ec;
    fs::rename(from, to, ec);
    if (!ec) return sync_dir(to.parent_path(), error) && sync_dir(from.parent_path(), error);
    if (ec != std::errc::cross_device_link)
        return set_err(error, "cannot move " + path_utf8(from) + " to " + path_utf8(to) + ": " + ec.message()), false;
    if (!copy_tree(from, to, error)) return remove_all_quiet(to), false;
    if (!same_tree(from, to)) {
        remove_all_quiet(to);
        return set_err(error, "the copy of " + path_utf8(from) + " isn't the same as it: nothing was changed"), false;
    }
    if (!sync_tree(to, error) || !sync_dir(to.parent_path(), error)) return false;
    const fs::path gone = fs::path(from) += ".moved";
    remove_all_quiet(gone);
    fs::rename(from, gone, ec);  // in one step: never a part of it in its place
    if (ec) {
        remove_all_quiet(to);
        return set_err(error, "cannot move " + path_utf8(from) + " aside: " + ec.message()), false;
    }
    remove_all_quiet(gone);
    return sync_dir(from.parent_path(), error);
}

}  // namespace

InPlay in_play(const std::string& data_root) {
    std::error_code ec;
    const fs::file_type live = fs::status(device_dir(data_root), ec).type();
    if (live == fs::file_type::directory) return InPlay::Present;
    if (live != fs::file_type::not_found) return InPlay::Unreadable;
    return holds(old_dir(data_root)) == Holds::Nothing ? InPlay::None : InPlay::Aside;
}

bool recover(const std::string& data_root, std::string* error) {
    const fs::path dir = device_dir(data_root), old = old_dir(data_root);
    switch (in_play(data_root)) {
        case InPlay::Present:
        case InPlay::None: return true;
        case InPlay::Unreadable:
            return set_err(error, "cannot read " + path_utf8(dir) + " (the island in play): nothing was changed"), false;
        case InPlay::Aside: break;
    }
    std::error_code ec;
    fs::rename(old, dir, ec);
    if (in_play(data_root) != InPlay::Present) {
        const std::string why = "cannot put " + path_utf8(old) + " (the island in play) back in its place" +
                                (ec ? ": " + ec.message() : std::string()) + ". Nothing else was changed";
        log("save_storage: %s", why.c_str());
        return set_err(error, why), false;
    }
    sync_dir(dir.parent_path(), nullptr);
    log("save_storage: restored %s after an interrupted swap", path_utf8(dir).c_str());
    return true;
}

bool settle_old(const std::string& data_root, const std::vector<fs::path>& copies, std::string* error) {
    const fs::path dir = device_dir(data_root), old = old_dir(data_root);
    std::error_code ec;
    if (fs::status(dir, ec).type() != fs::file_type::directory && holds(old) != Holds::Nothing) {
        // It is the island in play: recover()'s, also when there is a copy of it.
        return set_err(error, path_utf8(dir) + " can't be read, and " + path_utf8(old) + " stays: nothing was changed"), false;
    }
    switch (holds(old)) {
        case Holds::Unknown:
            return set_err(error, "cannot read " + path_utf8(old) + ": nothing was changed"), false;
        case Holds::Nothing:
            fs::remove(old, ec);  // an empty folder, or none
            if (!ec) return true;
            return set_err(error, "cannot remove " + path_utf8(old) + ": " + ec.message()), false;
        case Holds::Files: break;
    }
    bool same = same_tree(old, dir);
    for (const fs::path& c : copies) same = same || same_tree(old, c);
    if (same && remove_all_quiet(old)) return true;
    if (same) return set_err(error, "cannot remove " + path_utf8(old)), false;
    fs::path kept;
    if (!new_kept(data_root, "device_save", kept, error)) return false;
    if (!move_tree(old, kept / "device_save", error)) return fs::remove(kept, ec), false;
    log("save_storage: the save in %s is kept in %s", path_utf8(old).c_str(), path_utf8(kept).c_str());
    return true;
}

Swap swap_in(const std::string& data_root, const fs::path& staging, std::string* error) {
    const fs::path dir = device_dir(data_root), old = old_dir(data_root);
    if (!recover(data_root, error) || !settle_old(data_root, {}, error)) return Swap::Unchanged;
    std::error_code ec;
    const auto there = [](const fs::path& p) {
        std::error_code e2;
        return fs::status(p, e2).type() != fs::file_type::not_found;
    };
    const fs::file_type now = fs::status(dir, ec).type();
    if (now != fs::file_type::not_found && now != fs::file_type::directory)
        return set_err(error, "cannot read " + path_utf8(dir)), Swap::Unchanged;
    const bool had = now == fs::file_type::directory;
    // A rename can fail after it was done (a network drive): what is there now says it.
    const auto undo = [&] {
        if (!had) return there(dir) ? Swap::Unknown : Swap::Unchanged;
        std::error_code e2;
        if (!there(dir) && there(old)) fs::rename(old, dir, e2);
        return there(dir) && !there(old) ? Swap::Unchanged : Swap::Unknown;
    };
    if (had) {
        fs::rename(dir, old, ec);
        if (ec && (there(dir) || !there(old)))
            return set_err(error, "cannot move the current save aside: " + ec.message()), undo();
    }
    fs::rename(staging, dir, ec);
    if (ec && (there(staging) || !there(dir)))
        return set_err(error, "cannot move the new save in: " + ec.message()), undo();
    std::string sync;
    if (!sync_dir(dir.parent_path(), &sync)) log("save_storage: the new save is in play, but %s", sync.c_str());
    return Swap::Swapped;
}

bool copy_tree(const fs::path& src, const fs::path& dst, std::string* error) {
    std::error_code ec;
    fs::create_directories(dst, ec);
    if (ec) return set_err(error, "cannot create " + path_utf8(dst) + ": " + ec.message()), false;
    for (fs::recursive_directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) {
        fs::path to = dst / it->path().lexically_relative(src);
        std::error_code e2;
        if (it->is_symlink(e2)) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_directory(e2)) {
            fs::create_directories(to, e2);
        } else if (it->is_regular_file(e2)) {
            fs::copy_file(it->path(), to, fs::copy_options::overwrite_existing, e2);
        }
        if (e2) return set_err(error, "cannot copy " + path_utf8(it->path()) + ": " + e2.message()), false;
    }
    if (ec) return set_err(error, "cannot read " + path_utf8(src) + ": " + ec.message()), false;
    return true;
}

bool copy_file_if_exists(const fs::path& src, const fs::path& dst, std::string* error) {
    std::error_code ec;
    if (!is_file(src)) return true;
    fs::create_directories(dst.parent_path(), ec);
    fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
    if (ec) return set_err(error, "cannot copy " + path_utf8(src) + ": " + ec.message()), false;
    return true;
}

std::string island_display_name(const fs::path& device_save) {
    fs::path land = device_save / "landname.dat";
    if (!is_file(land)) return std::string();
    std::ifstream f(land, std::ios::binary);
    if (!f) return std::string();
    uint8_t b[20];
    f.read(reinterpret_cast<char*>(b), sizeof b);
    size_t n = size_t(f.gcount()) / 2;
    std::string out;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = b[2 * i] | uint32_t(b[2 * i + 1]) << 8;
        if (!c) break;
        if (c < 0x80)
            out += char(c);
        else if (c < 0x800)
            out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
        else
            out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
    }
    return out;
}

std::string last_modified(const fs::path& device_save) {
    std::error_code ec;
    auto ft = fs::last_write_time(device_save / "main.dat", ec);
    if (ec) return std::string();
    auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ft - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    std::time_t t = std::chrono::system_clock::to_time_t(sys);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tm);
    return buf;
}

Holds holds(const fs::path& d) {
    std::error_code ec;
    const fs::file_status st = fs::status(d, ec);
    if (st.type() == fs::file_type::not_found) return Holds::Nothing;
    if (ec || !fs::is_directory(st)) return Holds::Unknown;
    const fs::directory_iterator it(d, ec);
    if (ec) return Holds::Unknown;
    return it == fs::directory_iterator() ? Holds::Nothing : Holds::Files;
}

namespace {

// Both files whole and the same.
bool same_file(const fs::path& a, const fs::path& b) {
    std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
    if (!x || !y) return false;
    std::vector<char> p(1 << 16), q(1 << 16);
    for (;;) {
        x.read(p.data(), std::streamsize(p.size()));
        y.read(q.data(), std::streamsize(q.size()));
        if (x.bad() || y.bad() || x.gcount() != y.gcount()) return false;
        if (!std::equal(p.begin(), p.begin() + x.gcount(), q.begin())) return false;
        if (x.eof() || y.eof()) return x.eof() && y.eof();
    }
}

// Relative path -> whether it is a folder. False when it can't be listed whole.
bool list_tree(const fs::path& root, std::map<fs::path, bool>& out) {
    std::error_code ec;
    fs::recursive_directory_iterator it(root, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_symlink(e2)) {
            it.disable_recursion_pending();
            continue;
        }
        const bool dir = it->is_directory(e2);
        if (e2) return false;
        if (dir || it->is_regular_file(e2)) out[it->path().lexically_relative(root)] = dir;
        if (e2) return false;
    }
    return !ec;
}

}  // namespace

bool same_tree(const fs::path& a, const fs::path& b) {
    std::map<fs::path, bool> x, y;
    if (!list_tree(a, x) || !list_tree(b, y) || x != y) return false;
    for (const auto& [rel, dir] : x)
        if (!dir && !same_file(a / rel, b / rel)) return false;
    return true;
}

Save check_save(const fs::path& d) {
    switch (holds(d)) {
        case Holds::Nothing: return Save::None;
        case Holds::Unknown: return Save::Unknown;
        case Holds::Files: break;
    }
    std::map<fs::path, bool> all;
    if (!list_tree(d, all)) return Save::Unknown;
    for (const fs::path& need : {fs::path("main.dat"), fs::path("mainHeader.dat"), fs::path("Villager0") / "personal.dat"}) {
        const auto it = all.find(need);
        if (it == all.end() || it->second) return Save::Partial;
    }
    for (const auto& [rel, dir] : all) {
        if (dir) continue;
        std::ifstream f(d / rel, std::ios::binary);
        if (!f) return Save::Unknown;
        f.peek();
        if (f.bad()) return Save::Unknown;
    }
    return Save::Whole;
}

bool sync_dir(const fs::path& d, std::string* error) { return sync_path(d, error); }

bool sync_tree(const fs::path& d, std::string* error) {
    std::map<fs::path, bool> all;
    if (!list_tree(d, all)) return set_err(error, "cannot read " + path_utf8(d)), false;
    for (const auto& [rel, dir] : all)
        if (!sync_path(d / rel, error)) return false;
    return sync_path(d, error);
}

namespace {

// Whole, or not at all. A save without its size file can be played: the game takes a large size then.
void replace_size(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    const fs::path tmp = fs::path(to) += ".tmp";
    fs::remove(tmp, ec);
    std::string text;
    const IniRead r = read_ini(from, text);  // "<size> <journal size>"
    const bool none = r == IniRead::Missing;
    bool ok = none;
    if (r == IniRead::Ok) {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        ok = bool(out) && sync_path(tmp, nullptr);
    }
    if (ok && !none) {
        fs::rename(tmp, to, ec);
        ok = !ec;
    }
    if (none || !ok) fs::remove(to, ec);  // never another save's
    if (!ok) {
        fs::remove(tmp, ec);
        log("save_storage: cannot copy %s: the game takes its largest size", path_utf8(from).c_str());
    }
}

}  // namespace

bool keep_replaced(const std::string& data_root, const fs::path& profile_dir, fs::path* to, std::string* error) {
    if (to) to->clear();
    const fs::path save = profile_dir / "device_save";
    std::error_code ec;
    switch (holds(save)) {
        case Holds::Unknown:
            return set_err(error, "cannot read " + path_utf8(save) + ": nothing was changed"), false;
        case Holds::Nothing:
            fs::remove(save, ec);  // an empty folder, or none
            if (!ec) return true;
            return set_err(error, "cannot remove " + path_utf8(save) + ": " + ec.message()), false;
        case Holds::Files: break;
    }
    fs::path kept;
    if (!new_kept(data_root, path_utf8(profile_dir.filename()), kept, error)) return false;
    if (!move_tree(save, kept / "device_save", error)) {
        if (holds(save) == Holds::Nothing && holds(kept / "device_save") == Holds::Files) put_back(kept, profile_dir);
        return fs::remove(kept, ec), false;  // only when it is empty
    }
    replace_size(profile_dir / "device_save.size", kept / "device_save.size");
    if (to) *to = kept;
    log("save_storage: the save that was in %s is kept in %s", path_utf8(profile_dir).c_str(), path_utf8(kept).c_str());
    return true;
}

void put_back(const fs::path& kept, const fs::path& profile_dir) {
    if (kept.empty() || holds(profile_dir / "device_save") != Holds::Nothing) return;
    std::error_code ec;
    fs::remove(profile_dir / "device_save", ec);
    if (!move_tree(kept / "device_save", profile_dir / "device_save", nullptr)) return;
    fs::remove(kept / "device_save.size", ec);  // the profile still has its own
    fs::remove(kept, ec);
}

Replaced replaced(const std::string& data_root) {
    Replaced r;
    std::error_code ec;
    for (fs::directory_iterator it(user_dir(data_root) / "replaced", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_directory(e2)) continue;
        r.count++;
        for (fs::recursive_directory_iterator f(it->path(), e2), last; !e2 && f != last; f.increment(e2)) {
            std::error_code e3;
            const uintmax_t size = f->is_regular_file(e3) ? f->file_size(e3) : 0;
            if (!e3) r.bytes += size;
        }
    }
    return r;
}

bool park_active_into_profile(const std::string& data_root, const fs::path& profile_dir, std::string* error) {
    if (!recover(data_root, error)) return false;
    const fs::path active = device_dir(data_root);
    std::error_code ec;
    switch (holds(active)) {
        case Holds::Unknown:
            return set_err(error, "cannot read " + path_utf8(active) + ": nothing was changed"), false;
        case Holds::Nothing: return true;  // the folder stays: recover() would put an old one in its place
        case Holds::Files: break;
    }
    const fs::path staging = profile_dir / "device_save.new", dest = profile_dir / "device_save";
    fs::create_directories(profile_dir, ec);
    if (ec) return set_err(error, "cannot create " + path_utf8(profile_dir) + ": " + ec.message()), false;
    if (!same_tree(active, dest)) {
        remove_all_quiet(staging);
        if (!copy_tree(active, staging, error)) return remove_all_quiet(staging), false;
        if (!same_tree(active, staging)) {
            remove_all_quiet(staging);
            return set_err(error, "the copy of the save isn't the same as it: nothing was changed"), false;
        }
        if (!sync_tree(staging, error)) return remove_all_quiet(staging), false;
        fs::path kept;
        if (!keep_replaced(data_root, profile_dir, &kept, error)) return remove_all_quiet(staging), false;
        fs::rename(staging, dest, ec);
        if (ec) {
            put_back(kept, profile_dir);
            remove_all_quiet(staging);
            return set_err(error, "cannot park save into profile: " + ec.message()), false;
        }
    } else if (!sync_tree(dest, error)) {
        return false;
    }
    replace_size(device_size_file(data_root), profile_dir / "device_save.size");
    return sync_dir(profile_dir, error) && sync_dir(profile_dir.parent_path(), error);
}

bool promote_profile_into_active(const std::string& data_root, const fs::path& profile_dir, bool empty_profile,
                                 std::string* error) {
    const fs::path src = profile_dir / "device_save", live = device_dir(data_root);
    const fs::path staging = user_dir(data_root) / "device_save.new";
    std::error_code ec;
    remove_all_quiet(staging);
    if (holds(staging) != Holds::Nothing) return set_err(error, "cannot remove " + path_utf8(staging)), false;
    if (empty_profile) {
        fs::create_directories(staging, ec);
        if (ec) return set_err(error, "cannot prepare empty save slot: " + ec.message()), false;
    } else {
        if (!copy_tree(src, staging, error)) return remove_all_quiet(staging), false;
        if (check_save(src) != Save::Whole || !same_tree(src, staging)) {
            remove_all_quiet(staging);
            return set_err(error, "the copy of " + path_utf8(src) + " isn't whole: nothing was changed"), false;
        }
        if (!sync_tree(staging, error)) return remove_all_quiet(staging), false;
    }
    if (swap_in(data_root, staging, error) != Swap::Swapped) return remove_all_quiet(staging), false;
    if (empty_profile ? holds(live) != Holds::Nothing : !same_tree(src, live))
        return set_err(error, "the save in play isn't the one that was brought in"), false;
    if (empty_profile)
        fs::remove(device_size_file(data_root), ec);
    else
        replace_size(profile_dir / "device_save.size", device_size_file(data_root));
    return true;
}

}  // namespace nx::save_storage
