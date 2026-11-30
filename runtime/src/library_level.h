// The x86-64 level of a game library, from the files beside it (game/<platform>/, written by gamelib.cpp): the one
// rule the launcher (files.cpp), the preparation (gamelib.cpp) and the player (game_folder.cpp) share.
#pragma once

#include <filesystem>
#include <fstream>
#include <string>

#include "x86_level.h"

namespace nx::x86 {

// x86-64-v2 only where cpu.txt ("x86-64-v2") and rev.txt (the revision and the level, "4 x86-64-v2") both say it, and
// nothing else; x86-64-v3 otherwise, the one that asks more of the CPU: a library from before the levels, a file cut
// short or unreadable, or one ACNHRecomp 0.11 and older built again as x86-64-v3 (they write rev.txt with the
// revision alone and leave cpu.txt as it is).
static inline int library_level(const std::filesystem::path& folder) {
    auto text = [&](const char* file) {
        char b[64];
        std::ifstream f(folder / file, std::ios::binary);
        f.read(b, sizeof b);
        std::string s(b, size_t(f.gcount()));
        if (!s.empty() && s.back() == '\n') s.pop_back();
        if (!s.empty() && s.back() == '\r') s.pop_back();
        return s;
    };
    const std::string v2 = name(kV2), rev = text("rev.txt");
    const size_t digits = rev.find_first_not_of("0123456789");
    return text("cpu.txt") == v2 && digits != 0 && digits != std::string::npos && rev.substr(digits) == " " + v2 ? kV2 : kV3;
}

}  // namespace nx::x86
