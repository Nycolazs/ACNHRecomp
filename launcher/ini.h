// The launcher's settings files: launcher.ini, and the game's config.ini on the settings page (ini.cpp).
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace launcher {

class Ini {
public:
    void load(const std::string& path);  // a missing file is empty
    // False when it can't be written, or is there and still can't be read: it stays as it is. When it can be read by
    // now, its settings are kept, with what was set since on top.
    bool save();
    std::string get(const std::string& key, const std::string& fallback = "") const;
    void set(const std::string& key, const std::string& value);
    // For a value that is shown, and that a default may fill in: `shown` is what the program started with (or last
    // saved), and only a change from it is set. A default taken because the file couldn't be read, or a folder on a
    // drive that isn't there now, doesn't replace the player's own.
    void set_changed(const std::string& key, const std::string& value, std::string& shown);
    const std::string& path() const { return path_; }

private:
    std::string path_;
    std::vector<std::pair<std::string, std::string>> entries_;  // file order
    bool unread_ = false;                                       // the file is there but couldn't be read

    void parse(const std::string& text);
};

}  // namespace launcher
