// driver_trial.h: when a GPU driver that ends the game at the start is replaced, and by which.
#include "driver_trial.h"

#include <cstdio>
#include <random>

static int g_failed = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), g_failed++)))

namespace fs = std::filesystem;
using nx::DriverTrial;

int main() {
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / ("nx_driver_trial_" + std::to_string(std::random_device{}()));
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

    // Once left, the run is no proof of the driver either; and its start is only taken back once.
    fs::remove(file);
    CHECK(start("system") == "");
    {
        DriverTrial t(file);
        CHECK(t.start("system", "") == "");
        t.left();
        t.left();
        t.worked();
        CHECK(t.on_trial());
    }
    CHECK(start("system") == "" && start("system") == "auto");

    // The player is told of a change once, also when the next starts end early too.
    fs::remove(file);
    CHECK(start("system") == "" && !DriverTrial(file).notice() && start("system") == "" && start("system") == "auto");
    CHECK(start("auto") == "" && DriverTrial(file).notice());
    {
        DriverTrial t(file);
        CHECK(t.start("auto", "") == "" && t.notice());
        t.worked();
        CHECK(t.notice() && DriverTrial(file).notice());  // it worked, and isn't known to have been seen
        t.notice_shown();
    }
    CHECK(!DriverTrial(file).notice() && start("auto") == "" && !DriverTrial(file).notice());
    // Not when the player chose another since: it would be about a driver that isn't in use.
    fs::remove(file);
    CHECK(start("system") == "" && start("system") == "" && start("system") == "auto" && DriverTrial(file).notice());
    CHECK(start("turnip") == "" && !DriverTrial(file).notice());
    fs::remove(file);
    CHECK(works(a, a) == "" && start("system") == "" && start("system") == "" && start("system") == "auto");
    CHECK(DriverTrial(file).notice() && start(a, a) == "" && !DriverTrial(file).notice());

    // The start that changes the driver is the first with "auto": it can be left, and it can work.
    const auto starts = [&] {
        std::ifstream f(file);
        std::string l;
        std::getline(f, l), std::getline(f, l), std::getline(f, l);
        return l;
    };
    for (bool leave : {true, false}) {
        fs::remove(file);
        CHECK(start("system") == "" && start("system") == "");
        DriverTrial t(file);
        CHECK(t.start("system", "") == "auto" && starts() == "1" && t.on_trial());
        if (leave) t.left();
        CHECK(starts() == (leave ? "0" : "1"));
        t.worked();
        CHECK(t.on_trial() == leave && DriverTrial(file).on_trial() == leave);
        CHECK(start("turnip") == "" && start("turnip") == "" && start("turnip") == "auto");
    }

    // Nothing else to try, and then it works: it is a driver that worked, with no starts left over.
    fs::remove(file);
    CHECK(start("auto") == "" && start("auto") == "" && start("auto") == "" && DriverTrial(file).on_trial());
    CHECK(works("auto") == "" && !DriverTrial(file).on_trial());
    fs::remove(file);
    CHECK(works(a, a) == "" && start("auto", b) == "" && start("auto", b) == "");
    CHECK(works("auto", b) == "" && works("auto", b) == "" && start("auto", a) == "");  // not changed to `a`

    // A run with the driver that worked says so again, and loses nothing: it is still the one to go back to.
    fs::remove(file);
    CHECK(works("turnip") == "" && works("turnip") == "");
    CHECK(start("system") == "" && start("system") == "" && start("system") == "turnip");
    // Left in a start that isn't counted (nothing else to try): no proof of the driver either.
    fs::remove(file);
    CHECK(start("auto") == "" && start("auto") == "");
    {
        DriverTrial t(file);
        CHECK(t.start("auto", "") == "");
        t.left();
        t.worked();
        CHECK(t.on_trial());
    }
    CHECK(DriverTrial(file).on_trial());
    // Back with the driver that worked, by itself: the player still has to be told, start after start.
    fs::remove(file);
    CHECK(works("turnip") == "" && start("system") == "" && start("system") == "" && start("system") == "turnip");
    for (int i = 0; i < 3; i++) CHECK(start("turnip") == "" && DriverTrial(file).notice());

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
    // Not any more: the count in the file may be an old one. A folder in the temporary file's place stops the writing,
    // also for root.
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "turnip\nsystem\n2\n0\n";
    fs::create_directories(dir / "driver_trial.txt.tmp" / "x");
    for (int i = 0; i < 3; i++) {
        DriverTrial t(file);
        CHECK(t.start("system", "") == "" && !t.notice());
    }
    fs::remove_all(dir / "driver_trial.txt.tmp");
    {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << "turnip\nsystem\n2\n0\n";
        fs::create_directories(dir / "driver_trial.txt.tmp" / "x");
        DriverTrial t(file);
        CHECK(t.start("system", "") == "");
        fs::remove_all(dir / "driver_trial.txt.tmp");
        t.worked();  // it can be written again
    }
    CHECK(start("system") == "" && !DriverTrial(file).on_trial());
    // The new file is written but can't take the old one's place: a folder has its name. Nothing was read from it, so
    // the starts are this object's own.
    {
        const fs::path taken = dir / "taken";
        fs::create_directories(taken / "x");
        DriverTrial t(taken);
        for (int i = 0; i < 4; i++) CHECK(t.start("system", "") == "" && !t.notice());
        fs::remove(dir / "taken.tmp", ec);
    }
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "turnip\nsystem\n2\n0\n";
    CHECK(start("system") == "turnip");
    CHECK(!fs::exists(dir / "missing") && !fs::exists(dir / "driver_trial.txt.tmp"));

    fs::remove_all(dir, ec);
    std::printf(g_failed ? "%d checks failed\n" : "driver_trial: ok\n", g_failed);
    return g_failed != 0;
}
