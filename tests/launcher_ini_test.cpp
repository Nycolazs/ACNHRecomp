// The launcher's settings files (launcher/ini.cpp), and reading one that another program replaces (ini_file.h).
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>

#include "ini.h"
#include "ini_file.h"

namespace fs = std::filesystem;
using launcher::Ini;

static int failures = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++)))

static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}
static void put(const fs::path& p, const std::string& data) { std::ofstream(p, std::ios::binary | std::ios::trunc) << data; }
static std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

int main() {
    const fs::path dir = fs::temp_directory_path() / ("nx_launcher_ini_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir);
    const fs::path file = dir / "new" / "launcher.ini";
    const std::string path = utf8(file), kept = "[files]\nptbr = /zips/ptbr.zip\ngame = /dump\n[launcher]\ninstall = /bigdisk/acnh\n";

    // No file (nor folder) yet.
    Ini ini;
    ini.load(path);
    ini.set("launcher.language", "es");
    CHECK(ini.save() && read(file).find("[launcher]\nlanguage = es\n") != std::string::npos);

    // As the pages do (pages_init, save_files): the values shown start from the file, or from a default.
    struct Pages {
        Ini s;
        std::string install, ptbr, shown_install, shown_ptbr;
        void init(const std::string& p, bool drive = true) {
            s.load(p);
            install = s.get("launcher.install", "/default");
            ptbr = drive ? s.get("files.ptbr") : "";  // only when the file is there
            shown_install = install, shown_ptbr = ptbr;
        }
        bool save() {
            s.set_changed("files.ptbr", ptbr, shown_ptbr);
            s.set_changed("launcher.install", install, shown_install);
            return s.save();
        }
    };
    const auto value = [&](const char* key) {
        Ini now;
        now.load(path);
        return now.get(key, "none");
    };
    // It couldn't be read (here: a folder): not replaced. Later it can: the defaults shown don't replace its values.
    for (bool change : {false, true}) {
        fs::remove_all(file);
        fs::create_directories(file / "x");
        Pages p;
        p.init(path);
        CHECK(p.install == "/default" && !p.save() && fs::is_directory(file / "x") && !fs::exists(path + ".tmp"));
        fs::remove_all(file);
        CHECK(!p.save() && !fs::exists(file));  // gone, not read
        put(file, kept);
        if (change) p.install = "/chosen";
        p.s.set("files.last_dir", "/new");
        CHECK(p.save() && p.save());
        CHECK(value("launcher.install") == (change ? "/chosen" : "/bigdisk/acnh"));
        CHECK(value("files.ptbr") == "/zips/ptbr.zip" && value("files.game") == "/dump" && value("files.last_dir") == "/new");
    }
    // A file on a drive that isn't there now stays chosen, until another one is.
    put(file, kept);
    Pages away;
    away.init(path, false);
    CHECK(away.save() && value("files.ptbr") == "/zips/ptbr.zip");
    away.ptbr = "/other.zip";
    CHECK(away.save() && value("files.ptbr") == "/other.zip");
    away.ptbr = "";  // cleared
    CHECK(away.save() && value("files.ptbr").empty());
    away.install = "/a";
    CHECK(away.save() && value("launcher.install") == "/a");
    away.install = "/bigdisk/acnh";  // back to the first one
    CHECK(away.save() && value("launcher.install") == "/bigdisk/acnh");

    // Replaced by a rename while it is read, by a shorter and a longer one in turn: always a whole one of them.
    const fs::path shared = dir / "config.ini";
    const std::string texts[2] = {"short\nend", std::string(20000, 'l') + "\nend"};
    put(shared, texts[0]);
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (int i = 0; !stop; i++) {
            const fs::path tmp = dir / "config.ini.tmp";
            put(tmp, texts[i & 1]);
            std::error_code ec;  // Windows refuses it while the file is open
            fs::rename(tmp, shared, ec);
        }
    });
    int whole = 0, cut = 0;
    for (int i = 0; i < 100000; i++) {
        std::string text;
        if (nx::read_ini(shared, text) != nx::IniRead::Ok) continue;  // Windows: not now
        text == texts[0] || text == texts[1] ? whole++ : cut++;
    }
    stop = true;
    writer.join();
    CHECK(cut == 0 && whole > 0);

    // As long as a settings file can be, and longer.
    for (size_t extra : {0, 1}) {
        put(shared, std::string((size_t(64) << 20) + extra, 'x'));
        std::string text;
        const nx::IniRead r = nx::read_ini(shared, text);
        CHECK(extra ? r == nx::IniRead::Failed && text.empty() : r == nx::IniRead::Ok && text.size() == size_t(64) << 20);
    }

    fs::remove_all(dir);
    std::printf(failures ? "%d failures\n" : "launcher_ini: ok\n", failures);
    return failures != 0;
}
