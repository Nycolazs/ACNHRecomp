// Which shortcuts "Add to desktop" (desktop.cpp) may replace or remove: only those the launcher made itself, under its
// name today (Project Dodo) or the one it had until 0.11.0 (ACNHRecomp), told by what they hold and never by their
// file name. Anything else under those names is the player's: it stays, and the launcher says so.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "brand.h"

namespace launcher {

// What a Windows .lnk holds; read is false when it could not be loaded or any of it could not be read.
struct ShortcutInfo {
    bool read = false;
    std::wstring target, arguments, description;
};

// A .lnk as every release has made them: to a launcher, in whichever folder (the player may have moved it since),
// with no arguments.
inline bool is_our_shortcut(const ShortcutInfo& s) {
    if (!s.read || !s.arguments.empty()) return false;
    if (s.description != L"" NX_PRODUCT_NAME && s.description != L"ACNHRecomp") return false;
    const std::wstring file = s.target.substr(s.target.find_last_of(L"\\/") + 1), exe = L"acnhrecomp launcher.exe";
    if (file.size() != exe.size()) return false;
    for (size_t k = 0; k < exe.size(); k++)  // Windows names: the case does not matter
        if ((file[k] >= L'A' && file[k] <= L'Z' ? wchar_t(file[k] + 32) : file[k]) != exe[k]) return false;
    return true;
}

// A Mac's alias on the desktop: a symlink to exactly one of the two places the app is installed in.
inline bool is_our_alias(const std::filesystem::path& alias, const std::filesystem::path& home) {
    std::error_code ec;
    const std::filesystem::path to = std::filesystem::read_symlink(alias, ec);  // an error for anything but a symlink
    return !ec && (to.native() == std::filesystem::path("/Applications/ACNHRecomp.app").native() ||
                   (!home.empty() && to.native() == (home / "Applications" / "ACNHRecomp.app").native()));
}

// The Linux .desktop file for the launcher in `dir` (its folder, ending in '/').
inline std::string desktop_entry(std::string_view name, const std::string& dir) {
    return "[Desktop Entry]\nType=Application\nName=" + std::string(name) +
           "\nComment=Animal Crossing: New Horizons, recompiled\n"
           "Exec=\"" + dir + "ACNHRecomp Launcher\"\nPath=" + dir + "\nIcon=io.github.acnhrecomp\nTerminal=false\n"
           "Categories=Game;\nStartupWMClass=io.github.acnhrecomp\n";
}

// Whether a .desktop file's text is one of those, whole, for whichever folder: one the player changed (an option or
// a variable before the program, another icon) is not.
inline bool is_our_desktop_entry(const std::string& text) {
    const std::string_view key = "\nPath=";
    const size_t at = text.find(key), end = at == std::string::npos ? at : text.find('\n', at + key.size());
    if (end == std::string::npos) return false;
    const std::string dir = text.substr(at + key.size(), end - at - key.size());
    return text == desktop_entry(NX_PRODUCT_NAME, dir) || text == desktop_entry("ACNHRecomp", dir);
}

// Taken: something is there that cannot be told to be the launcher's (another's, changed, or not readable); it stays.
// Failed: anything else, also when it cannot be told whether something is there.
enum class Placed { Made, Taken, Failed };

// Makes the shortcut `now`, then removes `old` (the one under the former name, "" for none) beside it. ours(path):
// whether the launcher made what is there; make(path): makes it, replacing one of ours. Unless it is Made nothing is
// changed. `old` goes only once `now` is made, and only if ours.
template <class Ours, class Make>
Placed place_shortcut(const std::filesystem::path& now, const std::filesystem::path& old, Ours ours, Make make) {
    std::error_code ec;
    const std::filesystem::file_type there = std::filesystem::symlink_status(now, ec).type();
    if (there == std::filesystem::file_type::none) return Placed::Failed;  // an error: no access to the folder, ...
    if (there != std::filesystem::file_type::not_found && !ours(now)) return Placed::Taken;
    if (!make(now)) return Placed::Failed;
    if (!old.empty() && ours(old)) std::filesystem::remove(old, ec);
    return Placed::Made;
}

// The alias of the installed app on a Mac's desktop, in `desktop`.
inline Placed place_alias(const std::filesystem::path& desktop, const std::filesystem::path& installed,
                          const std::filesystem::path& home) {
    return place_shortcut(
        desktop / NX_PRODUCT_NAME, desktop / "ACNHRecomp",
        [&](const std::filesystem::path& p) { return is_our_alias(p, home); },
        [&](const std::filesystem::path& p) {
            std::error_code ec;
            if (is_our_alias(p, home)) std::filesystem::remove(p, ec);
            std::filesystem::create_symlink(installed, p, ec);  // fails if anything is there
            return !ec;
        });
}

}  // namespace launcher
