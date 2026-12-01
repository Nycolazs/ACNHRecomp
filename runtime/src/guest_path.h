// A path the game gives, inside the folder of its mount (hle_fs.cpp resolve).
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace nx {

// `rest` is what follows "mount:/". False when it would leave the mount's folder: more ".." than folders, or what
// Windows would take as another place (a drive or a stream: ':', and names of only dots and spaces, which it can cut
// to ".."). A ".." that stays inside is worked out here, as on the console; other paths aren't changed.
inline bool contain_guest_path(std::string& rest) {
    if (rest.find(':') != std::string::npos || rest.find('\0') != std::string::npos) return false;
    if (rest.find("..") == std::string::npos) return true;  // nearly all
    std::vector<std::string_view> parts;
    bool up = false;
    const std::string_view all(rest);
    for (size_t at = 0; at <= all.size();) {
        size_t end = all.find_first_of("/\\", at);
        if (end == std::string_view::npos) end = all.size();
        const std::string_view part = all.substr(at, end - at);
        at = end + 1;
        if (part == "..") {
            if (parts.empty()) return false;
            parts.pop_back();
            up = true;
        } else if (!part.empty() && part != ".") {
            if (part.find_first_not_of(". ") == std::string_view::npos) return false;
            parts.push_back(part);
        }
    }
    if (!up) return true;
    std::string out;
    for (std::string_view p : parts) {
        if (!out.empty()) out += '/';
        out += p;
    }
    rest = std::move(out);
    return true;
}

}  // namespace nx
