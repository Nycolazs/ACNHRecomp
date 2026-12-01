// The launcher's save profiles (runtime/src/save_profiles.cpp): whatever fails, or wherever a switch is cut short, no
// island is lost, nor its latest progress. With synthetic saves.
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "save_lock.h"
#include "save_profiles.h"
#include "save_storage.h"

namespace fs = std::filesystem;
namespace sp = nx::save_profiles;
namespace st = nx::save_storage;

namespace nx {
void log(const char*, ...) {}
}  // namespace nx

static int failures = 0;
static std::string g_case;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d [%s]: %s\n", __FILE__, __LINE__, g_case.c_str(), #c), failures++)))

static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}
static void put(const fs::path& p, const std::string& data) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << data;
}

// A save: the island and its progress (main.dat). Every island has the same name (landname.dat), as two can.
static void save(const fs::path& dir, const std::string& island, int progress) {
    put(dir / "main.dat", island + " " + std::to_string(progress) + std::string(70000, '.'));
    put(dir / "mainHeader.dat", "h");
    put(dir / "Villager0" / "personal.dat", "p");
    put(dir / "landname.dat", "Dodo");
}
static std::string what(const fs::path& dir) {  // "A 3", "" when there is none
    const std::string m = read(dir / "main.dat");
    return m.substr(0, m.find('.'));
}

struct World {
    fs::path root, user, live, profiles;
    std::string r;
    std::string err;
    World() {
        root = fs::temp_directory_path() / ("nx_profiles_" + std::to_string(std::random_device{}()));
        user = root / "user", live = user / "device_save", profiles = user / "profiles";
        fs::create_directories(user);
        r = st::path_utf8(root);
    }
    ~World() {
        std::error_code ec;
        fs::permissions(profiles, fs::perms::owner_all, fs::perm_options::add, ec);
        fs::permissions(live, fs::perms::owner_all, fs::perm_options::add, ec);
        fs::remove_all(root, ec);
    }
    fs::path copy(const std::string& id) const { return profiles / st::u8_path(id) / "device_save"; }
    fs::path marker() const { return profiles / "active.txt"; }
    // How many places have this island with this progress.
    int count(const std::string& island_progress) const {
        int n = 0;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(user, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec))
            if (it->path().filename() == "main.dat" && what(it->path().parent_path()) == island_progress) n++;
        return n;
    }
    bool has(const std::string& island_progress) const { return count(island_progress) > 0; }
    int kept() const { return int(st::replaced(r).count); }
    fs::path old() const { return user / "device_save.old"; }
    void mark(const std::string& id) { put(marker(), id + "\n"); }
    bool activate(const std::string& id) { return err.clear(), sp::activate_profile(r, id, &err); }
    bool ensure(std::string* own = nullptr) { return err.clear(), sp::ensure_migrated(r, &err, own); }
    std::string active() const { return sp::read_active_id(r); }
    // A (progress 1) in `default`, B (1) in `island-2`, which is in play at progress 5: what its copy doesn't have.
    void two() {
        save(copy("default"), "A", 1), save(copy("island-2"), "B", 1), save(live, "B", 5);
        put(user / "device_save.size", "size B"), put(copy("default").parent_path() / "device_save.size", "size A");
        put(marker(), "island-2\n");
    }
};

int main() {
    g_case = "first use";
    {
        World w;
        save(w.live, "A", 3);
        CHECK(w.ensure() && w.active() == "default" && what(w.copy("default")) == "A 3" && what(w.live) == "A 3");
        save(w.live, "A", 4);
        const std::string id = sp::create_empty_profile(w.r, &w.err);
        CHECK(id == "island-2" && w.active() == "default" && w.activate(id));
        CHECK(w.active() == id && what(w.copy("default")) == "A 4" && what(w.live).empty() && fs::is_directory(w.live));
        save(w.live, "B", 1);
        CHECK(w.activate("default") && what(w.live) == "A 4" && what(w.copy(id)) == "B 1" && w.activate("default"));
        CHECK(!w.activate("none") && !w.activate("../x") && w.active() == "default" && what(w.live) == "A 4");
    }
    g_case = "no save at all";
    {
        World w;
        CHECK(w.ensure() && w.active() == "default" && w.ensure() && !w.has("A 1"));
    }
    g_case = "switches and sizes";
    {
        World w;
        w.two();
        CHECK(w.activate("default") && what(w.live) == "A 1" && what(w.copy("island-2")) == "B 5");
        CHECK(read(w.user / "device_save.size") == "size A" && read(w.copy("island-2").parent_path() / "device_save.size") == "size B");
        CHECK(!fs::exists(w.profiles / "switching.txt") && w.kept() == 1 && w.has("B 1") && !fs::exists(w.old()));
        for (int i = 2; i < 9; i++) {
            save(w.live, "A", i);
            CHECK(w.activate("island-2"));
            save(w.live, "B", 10 + i);
            CHECK(w.activate("default"));
        }
        for (int i = 1; i < 9; i++) CHECK(w.has("A " + std::to_string(i)) && (i < 2 || w.has("B " + std::to_string(10 + i))));
        const int kept = w.kept();  // every copy that was replaced
        CHECK(kept == 15 && st::replaced(w.r).bytes > 15 * 70000);
        CHECK(w.activate("island-2") && w.activate("default") && w.kept() == kept);  // nothing new: nothing kept
    }

    // active.txt can't be trusted: neither island is lost, and what is in play stays in play.
    for (const std::string& text : {std::string(), std::string("\n"), std::string("../x\n"), std::string("gone\n"), std::string("is"),
                                    std::string(200, 'x'), std::string("\0\0\0", 3)})
        for (const char* want : {"default", "island-2"}) {
            g_case = "bad active.txt '" + text.substr(0, 8) + "' -> " + want;
            World w;
            w.two();
            put(w.marker(), text);
            CHECK(!w.activate(want) && w.err.find("island-3") != std::string::npos);  // told, and not switched
            CHECK(w.active() == "island-3" && what(w.live) == "B 5" && what(w.copy("island-3")) == "B 5");
            CHECK(what(w.copy("default")) == "A 1" && what(w.copy("island-2")) == "B 1");
            CHECK(w.activate(want) && w.has("A 1") && w.has("B 5") && what(w.live) == (want[0] == 'd' ? "A 1" : "B 1"));
            CHECK(w.activate("island-3") && what(w.live) == "B 5");
        }
    g_case = "active.txt is missing";
    {
        World w;
        w.two();
        fs::remove(w.marker());
        std::string own;
        CHECK(w.ensure(&own) && own == "island-3" && what(w.live) == "B 5" && w.ensure(&own) && own.empty());
        World same;  // the island in play is a profile's copy
        same.two();
        save(same.live, "B", 1);
        fs::remove(same.marker());
        CHECK(same.ensure(&own) && own.empty() && same.active() == "island-2");
        World one;  // the only profile
        save(one.copy("my island"), "A", 1), save(one.live, "A", 2);
        CHECK(one.ensure(&own) && own.empty() && one.active() == "my island");
        World other;  // the only profile, but another island is in play
        save(other.copy("default"), "A", 1), save(other.live, "B", 2);
        CHECK(other.ensure() && sp::create_empty_profile(other.r) == "island-2" && other.activate("island-2"));
        CHECK(other.has("A 1") && other.has("B 2") && other.kept() == 1);
    }
    g_case = "active.txt can't be read";
    for (const char* want : {"default", "island-2"}) {
        World w;
        w.two();
        fs::remove(w.marker());
        fs::create_directories(w.marker() / "x");  // a folder in its place
        CHECK(!w.activate(want) && !w.ensure() && sp::create_empty_profile(w.r).empty() && !sp::delete_profile(w.r, "default"));
        CHECK(what(w.live) == "B 5" && what(w.copy("default")) == "A 1" && what(w.copy("island-2")) == "B 1");
        CHECK(!fs::exists(w.profiles / "island-3") && !fs::exists(w.user / "replaced"));
        fs::remove_all(w.marker());
        put(w.marker(), "island-2\r\n");
        CHECK(w.activate("default") && what(w.copy("island-2")) == "B 5" && what(w.live) == "A 1");
    }
    g_case = "active.txt names the wrong profile";
    {
        World w;
        w.two();
        put(w.marker(), "default\n");
        CHECK(w.activate("island-2") && w.has("A 1") && w.has("B 5") && w.kept() == 1);
        for (int i = 0; i < 12; i++) {  // another island's copy stays, however many switches later
            save(w.live, "B", 20 + i);
            CHECK(w.activate(i % 2 ? "island-2" : "default"));
        }
        CHECK(w.has("A 1") && w.has("B 5"));
    }
    g_case = "the profile's folder is gone";
    {
        World w;
        w.two();
        fs::remove_all(w.profiles / "island-2");
        CHECK(!w.activate("default") && w.active() == "island-2" && what(w.copy("island-2")) == "B 5");
        CHECK(w.activate("default") && what(w.live) == "A 1" && w.has("B 5"));
    }
    g_case = "ids with spaces and accents";
    {
        World w;
        save(w.copy("My island"), "A", 1), save(w.copy("\xc3\x8ele"), "B", 1), save(w.live, "A", 7);
        w.mark("My island");
        CHECK(w.active() == "My island");
        CHECK(w.activate("\xc3\x8ele") && w.has("A 7") && what(w.copy("My island")) == "A 7" && w.activate("My island"));
        for (const char* bad : {"a\\b", "a:b", "\xff\xfe", "\xc3", "\xed\xa0\x80", "a\x01"}) {
            w.mark(bad);
            CHECK(w.active().empty());
        }
        w.mark(std::string(300, 'x'));  // too long for a folder: no profile's, and not "can't be read"
        CHECK(w.ensure() && w.active() == "My island");
#if !defined(_WIN32)
        std::error_code ec;
        fs::create_symlink(w.root / "nowhere", w.profiles / "broken", ec);
        CHECK(ec || (w.activate("\xc3\x8ele") && sp::list_profiles(w.r).size() == 2));
#endif
    }
    g_case = "a save that isn't whole";
    {
        World w;
        w.two();
        fs::remove(w.copy("default") / "mainHeader.dat");
        bool partial = false;
        CHECK(!sp::activate_profile(w.r, "default", &w.err, {}, false, &partial) && partial && w.active() == "island-2");
        CHECK(what(w.live) == "B 5" && what(w.copy("default")) == "A 1" && w.kept() == 0);  // asks first
        CHECK(!sp::delete_profile(w.r, "island-2") && what(w.live) == "B 5");  // nor by deleting the one in play
        CHECK(sp::activate_profile(w.r, "default", &w.err, {}, true, &partial) && !partial);
        CHECK(what(w.live).empty() && fs::is_empty(w.live) && w.has("A 1") && w.has("B 5"));
        save(w.live, "C", 1);
        CHECK(w.activate("island-2") && w.has("A 1") && w.has("C 1") && what(w.live) == "B 5");
    }
    g_case = "import and delete";
    {
        World w;
        w.two();
        save(w.root / "from", "C", 9);
        CHECK(sp::import_into_profile(w.r, "island-2", st::path_utf8(w.root / "from"), &w.err));  // the one in play
        CHECK(what(w.live) == "C 9" && what(w.copy("island-2")) == "C 9" && w.has("B 5") && w.has("B 1"));
        CHECK(w.kept() == 2 && w.count("B 5") == 1 && !fs::exists(w.old()));  // B 1 and B 5, once each
        CHECK(sp::import_into_profile(w.r, "default", st::path_utf8(w.root / "from"), &w.err));
        CHECK(what(w.live) == "C 9" && what(w.copy("default")) == "C 9" && w.has("A 1") && w.kept() == 3);
        CHECK(!sp::import_into_profile(w.r, "island-2", st::path_utf8(w.live), &w.err) && what(w.live) == "C 9");
        CHECK(sp::delete_profile(w.r, "island-2", &w.err) && w.active() == "default" && w.has("B 5") && w.has("A 1"));
        CHECK(!sp::delete_profile(w.r, "default", &w.err) && what(w.live) == "C 9");
    }

    // A switch from B (in play, progress 5) to A, cut short after each step; then either the launcher is opened again
    // and a profile chosen, or the game is played first (without the launcher).
    const std::vector<std::pair<const char*, std::function<void(World&)>>> steps = {
        {"before", [](World&) {}},
        {"copying to the profile", [](World& w) { save(w.profiles / "island-2" / "device_save.new", "B", 5); }},
        {"old copy moved aside", [](World& w) {
             save(w.profiles / "island-2" / "device_save.new", "B", 5);
             fs::create_directories(w.user / "replaced" / "island-2-1-1");
             fs::rename(w.copy("island-2"), w.user / "replaced" / "island-2-1-1" / "device_save");
         }},
        {"parked", [](World& w) { fs::remove_all(w.copy("island-2")), save(w.copy("island-2"), "B", 5); }},
        {"journal", [](World& w) {
             fs::remove_all(w.copy("island-2")), save(w.copy("island-2"), "B", 5);
             put(w.profiles / "switching.txt", "default\n");
         }},
        {"in play moved aside", [](World& w) {
             fs::remove_all(w.copy("island-2")), save(w.copy("island-2"), "B", 5);
             put(w.profiles / "switching.txt", "default\n");
             save(w.user / "device_save.new", "A", 1);
             fs::rename(w.live, w.user / "device_save.old");
         }},
        {"brought in", [](World& w) {
             fs::remove_all(w.copy("island-2")), save(w.copy("island-2"), "B", 5);
             put(w.profiles / "switching.txt", "default\n");
             fs::rename(w.live, w.user / "device_save.old");
             save(w.live, "A", 1);
         }},
        {"marker", [](World& w) {
             fs::remove_all(w.copy("island-2")), save(w.copy("island-2"), "B", 5);
             put(w.profiles / "switching.txt", "default\n");
             fs::remove_all(w.live), save(w.live, "A", 1);
             put(w.marker(), "default\n");
         }},
        {"a torn journal", [](World& w) {
             fs::remove_all(w.copy("island-2")), save(w.copy("island-2"), "B", 5);
             put(w.profiles / "switching.txt", "");
             fs::remove_all(w.live), save(w.live, "A", 1);
         }},
    };
    for (const auto& [name, cut] : steps)
        for (bool played : {false, true})
            for (const char* want : {"default", "island-2"}) {
                g_case = std::string("cut short: ") + name + (played ? ", played" : "") + ", then " + want;
                World w;
                w.two();
                cut(w);
                std::string newest[2] = {"A 1", "B 5"};
                if (played && !fs::exists(w.live)) continue;  // the game would start a new island: the launcher comes first
                if (played) {
                    const std::string island = what(w.live).substr(0, 1);
                    save(w.live, island, 77);
                    newest[island == "B"] = island + " 77";
                }
                const std::string before = fs::exists(w.live) ? what(w.live) : "B 5";
                CHECK(w.ensure() && what(w.live) == before && !w.active().empty());  // opening changes nothing in play
                CHECK(!fs::exists(w.profiles / "switching.txt") && w.has(newest[0]) && w.has(newest[1]));
                if (!played) CHECK(w.active() == (before[0] == 'A' ? "default" : "island-2"));
                CHECK(!fs::exists(w.old()));
                for (const char* id : {want, "default", "island-2", want}) {
                    CHECK(w.activate(id) && w.active() == id && w.has(newest[0]) && w.has(newest[1]));
                }
            }
    g_case = "cut short: an empty profile brought in";
    {
        World w;
        w.two();
        CHECK(sp::create_empty_profile(w.r) == "island-3");
        fs::remove_all(w.copy("island-2")), save(w.copy("island-2"), "B", 5);
        put(w.profiles / "switching.txt", "island-3\n");
        fs::remove_all(w.live), fs::create_directories(w.live);
        CHECK(w.ensure() && w.active() == "island-3");
        save(w.live, "C", 1);
        CHECK(w.activate("island-2") && what(w.live) == "B 5" && w.has("C 1") && w.has("A 1"));
    }

    g_case = "an older backup of the island in play";
    {
        World w;
        w.two();
        save(w.root / "from", "B", 3);
        CHECK(sp::import_into_profile(w.r, "island-2", st::path_utf8(w.root / "from"), &w.err) && what(w.live) == "B 3");
        for (int i = 0; i < 12; i++) {
            save(w.live, "B", 30 + i);
            CHECK(w.activate("default") && w.activate("island-2"));
        }
        CHECK(w.has("B 5") && w.has("B 1") && w.has("B 3") && w.has("A 1"));
    }
    g_case = "another island of the same name imported over one";
    {
        World w;
        w.two();
        save(w.copy("default"), "A", 300);
        save(w.root / "from", "D", 1);
        CHECK(sp::import_into_profile(w.r, "default", st::path_utf8(w.root / "from"), &w.err));
        for (int i = 0; i < 12; i++) {
            CHECK(w.activate("default"));
            save(w.live, "D", 2 + i);
            CHECK(w.activate("island-2"));
            save(w.live, "B", 6 + i);
        }
        CHECK(w.has("A 300") && w.has("D 13") && w.has("B 17"));
    }
    g_case = "a leftover device_save.old";
    for (const char* old : {"A 1", "B 5", "B 1", "Z 9"})  // a profile's copy, the one in play's, its copy's, nobody's
        for (bool empty : {false, true}) {  // what is in play
            World w;
            w.two();
            if (empty) fs::remove_all(w.profiles / "island-2"), fs::create_directories(w.profiles / "island-2"),
                    fs::remove_all(w.live), fs::create_directories(w.live);
            save(w.old(), std::string(1, old[0]), old[2] - '0');
            CHECK(w.ensure() && !fs::exists(w.old()) && w.has(old));
            CHECK(empty ? fs::is_empty(w.live) && w.active() == "island-2" : what(w.live) == "B 5");
            CHECK(w.kept() == (old[0] == 'Z' || (empty && old[0] == 'B') ? 1 : 0));
        }
    g_case = "a .old where the folder in play can't be emptied";
    {
        World w;
        w.two();
        save(w.old(), "B", 4);
        CHECK(sp::create_empty_profile(w.r) == "island-3" && w.activate("island-3") && fs::is_empty(w.live));
        CHECK(w.has("B 4") && w.has("B 5") && w.ensure() && fs::is_empty(w.live) && w.active() == "island-3");
        fs::remove_all(w.live);  // the folder itself is missing, and there is nothing to bring back
        CHECK(w.ensure() && w.active() == "island-3" && w.activate("island-2") && what(w.live) == "B 5");
    }
    g_case = "what is in play";
    {
        World w;
        CHECK(st::in_play(w.r) == st::InPlay::None && st::recover(w.r));
        put(w.live, "a file");
        std::string why;
        CHECK(st::in_play(w.r) == st::InPlay::Unreadable && !st::recover(w.r, &why) && !why.empty() && !w.ensure());
        fs::remove(w.live);
        fs::create_directories(w.old());
        CHECK(st::in_play(w.r) == st::InPlay::None && st::recover(w.r) && !fs::exists(w.live));
        save(w.old(), "B", 5);
        CHECK(st::in_play(w.r) == st::InPlay::Aside && st::recover(w.r) && what(w.live) == "B 5" && !fs::exists(w.old()));
        CHECK(st::in_play(w.r) == st::InPlay::Present && st::recover(w.r));
    }
    g_case = "device_save.size";
    {
        World w;
        w.two();
        fs::remove(w.user / "device_save.size");
        fs::create_directories(w.user / "device_save.size" / "x");  // not a file
        CHECK(w.activate("default") && what(w.live) == "A 1" && what(w.copy("island-2")) == "B 5");
        CHECK(!fs::exists(w.copy("island-2").parent_path() / "device_save.size"));
    }
    g_case = "other programs";
    {
        World w;
        w.two();
        nx::SaveLock game, other;
        using R = nx::SaveLock::Result;
        if (game.take(w.r, true, 0) == R::Held) {
            CHECK(other.take(w.r, true, 0) == R::Held);  // two games
            CHECK(!w.activate("default") && w.err.find("close it") != std::string::npos);
            CHECK(sp::create_empty_profile(w.r).empty() && !sp::delete_profile(w.r, "default"));
            CHECK(!sp::import_into_profile(w.r, "default", st::path_utf8(w.live)));
            CHECK(w.ensure() && what(w.live) == "B 5" && what(w.copy("island-2")) == "B 1");  // nothing to settle
            put(w.profiles / "switching.txt", "default\n");
            CHECK(!w.ensure());
            fs::remove(w.profiles / "switching.txt");
            game.release();
            CHECK(!w.activate("default"));
            other.release();
            CHECK(game.take(w.r, false, 0) == R::Held && other.take(w.r, true, 50) == R::Busy);  // the launcher's
            game.release();
            CHECK(w.activate("default") && what(w.live) == "A 1" && what(w.copy("island-2")) == "B 5");
        } else {
            std::printf("(other programs: skipped, no locks here)\n");
        }
    }

#if !defined(_WIN32)
    // Folders that can't be listed or written aren't empty ones. (Not as root, who can.)
    g_case = "permissions";
    {
        World probe;
        fs::create_directories(probe.live);
        fs::permissions(probe.live, fs::perms::none);
        std::error_code ec;
        const fs::directory_iterator can(probe.live, ec);
        if (ec) {
            World w;
            w.two();
            fs::permissions(w.live, fs::perms::none);
            CHECK(!w.activate("default") && !w.ensure());
            fs::permissions(w.live, fs::perms::owner_all);
            CHECK(what(w.live) == "B 5" && w.active() == "island-2" && what(w.copy("default")) == "A 1");
            fs::permissions(w.profiles, fs::perms::owner_exec);  // can be entered, not listed nor written
            CHECK(!w.activate("default") && !w.ensure());
            fs::permissions(w.profiles, fs::perms::owner_all);
            CHECK(what(w.live) == "B 5" && w.has("A 1") && what(w.copy("island-2")) == "B 1");
            fs::permissions(w.profiles, fs::perms::owner_read | fs::perms::owner_exec);  // not written
            CHECK(!w.activate("default"));
            fs::permissions(w.profiles, fs::perms::owner_all);
            CHECK(w.has("B 5") && w.has("A 1") && what(w.live) == "B 5");
            CHECK(w.activate("default") && what(w.live) == "A 1" && w.has("B 5"));
            // The island in play can't be put back in its place: nothing else changes, also when there is a copy of it.
            for (const char* copy : {"B 1", "B 5", ""}) {
                World v;
                v.two();
                CHECK(v.ensure());  // makes save.lock
                fs::remove_all(v.copy("island-2"));
                if (*copy) save(v.copy("island-2"), "B", copy[2] - '0');
                fs::rename(v.live, v.old());
                fs::permissions(v.user, fs::perms::owner_read | fs::perms::owner_exec);
                CHECK(st::in_play(v.r) == st::InPlay::Aside && sp::switch_pending(v.r) && !st::recover(v.r));
                for (int i = 0; i < 2; i++) CHECK(!v.ensure() && !v.err.empty() && !v.activate("default"));
                CHECK(what(v.old()) == "B 5" && !fs::exists(v.live) && !fs::exists(v.user / "replaced"));
                fs::permissions(v.user, fs::perms::owner_all);
                CHECK(v.ensure() && what(v.live) == "B 5" && !sp::switch_pending(v.r) && !fs::exists(v.old()));
            }
            // A lock that can't be opened isn't one that the folder can't have.
            {
                World v;
                v.two();
                CHECK(v.ensure());
                const fs::path lock = v.user / "save.lock";
                fs::permissions(lock, fs::perms::none);
                nx::SaveLock l;
                CHECK(l.take(v.r, true, 0) == nx::SaveLock::Result::Failed && !l.error().empty());
                CHECK(!v.activate("default") && v.err.find("save.lock") != std::string::npos && what(v.live) == "B 5");
                CHECK(v.ensure());  // nothing to settle
                fs::permissions(lock, fs::perms::owner_all);
                CHECK(v.activate("default"));
            }
            // A folder or a file in a save that can't be read isn't a save that isn't whole.
            for (const fs::path& part : {fs::path("Villager0"), fs::path("main.dat")})
                for (bool target : {false, true}) {
                    World v;
                    v.two();
                    const fs::path hidden = (target ? v.copy("default") : v.live) / part;
                    const fs::perms before = fs::status(hidden).permissions();
                    fs::permissions(hidden, fs::perms::none);
                    bool partial = false;
                    CHECK(!sp::activate_profile(v.r, "default", &v.err, {}, true, &partial) && !partial && v.active() == "island-2");
                    fs::permissions(hidden, before);
                    CHECK(v.kept() == 0 && what(v.live) == "B 5" && what(v.copy("default")) == "A 1");
                    CHECK(v.activate("default") && what(v.live) == "A 1" && v.has("B 5"));
                }
        } else {
            std::printf("(permissions: skipped, they don't stop this user)\n");
        }
    }
#endif

    std::printf(failures ? "%d failures\n" : "save_profiles: ok\n", failures);
    return failures != 0;
}
