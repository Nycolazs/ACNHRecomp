// Android: a GPU driver that ends the game before it shows anything can't be changed back in the settings screen. A
// driver is on trial until the game has run for a while with it (platform_android.cpp); one that ended the game
// kStarts times in a row before that is replaced by the last that worked, else by "auto".
//
// The state is a small text file: the last driver that worked, the one on trial and its starts so far, a line each.
// A driver is video.gpu_driver's value; "custom" also names its file ("custom:<name>:<size>:<time>"), so that another
// file is another driver. When the file can't be read or written there is no trial, and the player's choice stands.
#pragma once

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace nx {

class DriverTrial {
public:
    static constexpr int kStarts = 2;

    explicit DriverTrial(std::filesystem::path file) : file_(std::move(file)) {
        std::ifstream f(file_, std::ios::binary);
        std::string n;
        if (std::getline(f, good_) && std::getline(f, trying_) && std::getline(f, n)) starts_ = std::atoi(n.c_str());
        else good_.clear(), trying_.clear();
        if (starts_ < 0 || starts_ > kStarts || trying_.empty()) trying_.clear(), starts_ = 0;
    }

    // The game starts with `driver`; `custom` is the custom driver there is now ("" for none). Returns the
    // video.gpu_driver value to use instead, or "" to go on with `driver`.
    std::string start(const std::string& driver, const std::string& custom) {
        if (driver == good_) {
            if (!trying_.empty()) trying_.clear(), starts_ = 0, save();
            return "";
        }
        if (driver != trying_) trying_ = driver, starts_ = 0;
        if (starts_ >= kStarts) {
            const std::string to = fallback(custom);
            if (to != driver) {
                trying_ = to == good_ ? "" : to;
                starts_ = trying_.empty() ? 0 : 1;  // this start is the first of "auto"'s
                save();
                return value(to);
            }
            return "";  // nothing else to try
        }
        starts_++;
        save();
        return "";
    }
    // The player left before the trial ended: this start says nothing about the driver.
    void left() {
        if (starts_ > 0) starts_--, save();
    }
    // The game ran for a while with the driver.
    void worked() {
        if (trying_.empty()) return;
        good_ = trying_, trying_.clear(), starts_ = 0;
        save();
    }
    bool on_trial() const { return !trying_.empty(); }

private:
    std::filesystem::path file_;
    std::string good_, trying_;
    int starts_ = 0;

    static std::string value(const std::string& driver) { return driver.substr(0, driver.find(':')); }
    std::string fallback(const std::string& custom) const {
        // a custom driver that worked, only while its file is still the same
        if (good_.empty() || (value(good_) == "custom" && good_ != custom)) return "auto";
        return good_;
    }
    void save() const {
        std::filesystem::path tmp = file_;
        tmp += ".tmp";
        std::error_code ec;
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            f << good_ << '\n' << trying_ << '\n' << starts_ << '\n';
            f.close();
            if (!f) return void(std::filesystem::remove(tmp, ec));
        }
        std::filesystem::rename(tmp, file_, ec);
    }
};

}  // namespace nx
