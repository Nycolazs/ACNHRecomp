// The x86-64 level of a game library, from the files beside it (game/<platform>/, written by gamelib.cpp): the one
// rule the launcher (files.cpp), the preparation (gamelib.cpp) and the player (game_folder.cpp) share.
#pragma once

#include <filesystem>
#include <fstream>
#include <string>

#include "x86_level.h"

namespace nx::x86 {

// x86-64-v2 only where cpu.txt is just that; x86-64-v3 otherwise, the one that asks more of the CPU: a library from
// before the levels, or a file cut short or unreadable.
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
    return text("cpu.txt") == name(kV2) ? kV2 : kV3;
}

}  // namespace nx::x86
