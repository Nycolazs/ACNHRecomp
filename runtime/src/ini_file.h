// Reading a settings file that is going to be written back (config.cpp, the launcher's Ini, mod_manager.cpp): one that
// is there but can't be read isn't an empty one. Writing that back would lose the player's other settings.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace nx {

enum class IniRead { Ok, Missing, Failed };

// The whole file, of any length and with lines of any length. `text` is "" unless Ok.
inline IniRead read_ini(const std::filesystem::path& path, std::string& text) {
    namespace fs = std::filesystem;
    text.clear();
    std::error_code ec;
    const fs::file_status st = fs::status(path, ec);
    if (st.type() == fs::file_type::not_found) return IniRead::Missing;
    if (ec || !fs::is_regular_file(st)) return IniRead::Failed;
    const uintmax_t size = fs::file_size(path, ec);
    if (ec || size > (64u << 20)) return IniRead::Failed;  // no settings file is that long
    std::ifstream f(path, std::ios::binary);
    if (!f) return IniRead::Failed;
    text.resize(size_t(size));
    f.read(text.data(), std::streamsize(size));
    if (uintmax_t(f.gcount()) == size) return IniRead::Ok;
    text.clear();
    return IniRead::Failed;
}

}  // namespace nx
