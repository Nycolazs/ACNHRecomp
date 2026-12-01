// driver_trial.h: when a GPU driver that ends the game at the start is replaced, and by which.
#include "driver_trial.h"

#include <cstdio>

static int g_failed = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), g_failed++)))

namespace fs = std::filesystem;
using nx::DriverTrial;

int main() {
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / ("nx_driver_trial_" + std::to_string(std::rand()) + "_" +
                                                      std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const fs::path file = dir / "driver_trial.txt";
    const std::string a = "custom:a.so:10:1", b = "custom:b.so:20:2";
    // A start of the app: a new object each time, as a crash leaves only the file.
    const auto start = [&](const std::string& driver, const std::string& custom = "") { return DriverTrial(file).start(driver, custom); };
    const auto works = [&](const std::string& driver, const std::string& custom = "") {
        DriverTrial t(file);
        const std::string to = t.start(driver, custom);
        t.worked();
        return to;
    };

    // Nothing worked yet: two starts that crash, then "auto"; "auto" crashing too changes nothing more.
    CHECK(start("system") == "" && start("system") == "" && start("system") == "auto");
    for (int i = 0; i < 5; i++) CHECK(start("auto") == "");

    // One that worked is never replaced, however many times it ends early later.
    fs::remove(file);
    CHECK(works("turnip") == "");
    for (int i = 0; i < 5; i++) CHECK(start("turnip") == "" && !DriverTrial(file).on_trial());
    // Another one crashes: back to the one that worked, which isn't on trial; chosen again, it has its starts again.
    CHECK(start("system") == "" && start("system") == "" && start("system") == "turnip");
    CHECK(!DriverTrial(file).on_trial());
    CHECK(start("turnip") == "" && start("system") == "" && start("system") == "" && start("system") == "turnip");
    // "auto" can be the one that crashes.
    CHECK(start("auto") == "" && start("auto") == "" && start("auto") == "turnip");
    // Going back by hand ends the trial: the starts don't add up.
    CHECK(start("system") == "" && start("turnip") == "" && start("system") == "" && start("system") == "");
    CHECK(start("system") == "turnip");
    // It works on the second start.
    CHECK(start("system") == "" && works("system") == "");
    for (int i = 0; i < 3; i++) CHECK(start("system") == "");

    // The player leaving is no crash, also more times than there were starts.
    fs::remove(file);
    for (int i = 0; i < 5; i++) {
        DriverTrial t(file);
        CHECK(t.start("system", "") == "");
        t.left();
        t.left();
    }
    CHECK(start("system") == "" && start("system") == "" && start("system") == "auto");

    // Two drivers one after the other: each has its own starts.
    fs::remove(file);
    CHECK(start("system") == "" && start("turnip") == "" && start("turnip") == "" && start("turnip") == "auto");

    // Custom drivers: another file is another driver, and one that worked is only used while it is the same file.
    fs::remove(file);
    CHECK(works(a, a) == "");
    CHECK(start("system", a) == "" && start("system", a) == "" && start("system", a) == "custom");
    CHECK(start(b, b) == "" && start(b, b) == "" && start(b, b) == "auto");
    fs::remove(file);
    CHECK(works(a, a) == "");
    CHECK(start("system") == "" && start("system") == "" && start("system") == "auto");  // the file is gone

    // A file that isn't one of these: no crash counted, nothing replaced.
    for (const char* text : {"", "\n", "turnip", "turnip\nsystem", "\n\n9\n", "\nsystem\n-4\n", "\nsystem\n99999999999\n", "\nsystem\nx\n"}) {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
        CHECK(start("system") == "");
    }
    // It can't be written: the choice stands.
    const fs::path none = dir / "missing" / "driver_trial.txt";
    for (int i = 0; i < 5; i++) CHECK(DriverTrial(none).start("system", "") == "");
    CHECK(!fs::exists(dir / "missing") && !fs::exists(dir / "driver_trial.txt.tmp"));

    fs::remove_all(dir, ec);
    std::printf(g_failed ? "%d checks failed\n" : "driver_trial: ok\n", g_failed);
    return g_failed != 0;
}
