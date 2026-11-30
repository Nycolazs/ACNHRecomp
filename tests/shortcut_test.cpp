// Which shortcuts "Add to desktop" may replace or remove (launcher/shortcut.h).
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>

#ifndef _WIN32
#include <unistd.h>
#endif
#ifdef __linux__
#include <sys/resource.h>

#include <csignal>
#endif

#include "shortcut.h"

namespace fs = std::filesystem;
using namespace launcher;

static int g_failed = 0;
#define CHECK(x) \
    do { \
        if (!(x)) std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x), g_failed++; \
    } while (0)

static void write(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }
static std::string read(const fs::path& p) {
    if (!fs::is_regular_file(p)) return "";  // reading a folder throws
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

static void windows_links() {
    const std::wstring exe = L"C:\\Games\\ACNHRecomp\\ACNHRecomp Launcher.exe";
    CHECK(is_our_shortcut({true, exe, L"", L"ACNHRecomp"}));
    CHECK(is_our_shortcut({true, exe, L"", L"Project Dodo"}));
    CHECK(is_our_shortcut({true, L"D:\\old place\\ACNHRecomp Launcher.exe", L"", L"ACNHRecomp"}));  // moved since
    CHECK(is_our_shortcut({true, L"c:\\games\\acnhrecomp launcher.EXE", L"", L"Project Dodo"}));
    // the player's own
    CHECK(!is_our_shortcut({true, exe, L"", L""}));
    CHECK(!is_our_shortcut({true, exe, L"", L"My island"}));
    CHECK(!is_our_shortcut({true, exe, L"", L"ACNHRecomp "}));
    CHECK(!is_our_shortcut({true, exe, L"", L"project dodo"}));
    CHECK(!is_our_shortcut({true, exe, L"--mine", L"ACNHRecomp"}));
    CHECK(!is_our_shortcut({true, exe, L" ", L"Project Dodo"}));
    CHECK(!is_our_shortcut({true, L"C:\\Games\\ACNH", L"", L"ACNHRecomp"}));
    CHECK(!is_our_shortcut({true, L"C:\\Games\\acnh.exe", L"", L"ACNHRecomp"}));
    CHECK(!is_our_shortcut({true, L"C:\\Games\\My ACNHRecomp Launcher.exe", L"", L"ACNHRecomp"}));
    CHECK(!is_our_shortcut({true, L"C:\\ACNHRecomp Launcher.exe\\other.exe", L"", L"ACNHRecomp"}));
    // not readable
    CHECK(!is_our_shortcut({}));
    CHECK(!is_our_shortcut({false, exe, L"", L"ACNHRecomp"}));
    CHECK(!is_our_shortcut({true, L"", L"", L"ACNHRecomp"}));
}

static void desktop_entries() {
    const std::string now = desktop_entry("Project Dodo", "/opt/dodo/"), old = desktop_entry("ACNHRecomp", "/home/a b/x/");
    CHECK(is_our_desktop_entry(now) && is_our_desktop_entry(old));
    // 0.11.0's, as it wrote it
    CHECK(old == "[Desktop Entry]\nType=Application\nName=ACNHRecomp\nComment=Animal Crossing: New Horizons, recompiled\n"
                 "Exec=\"/home/a b/x/ACNHRecomp Launcher\"\nPath=/home/a b/x/\nIcon=io.github.acnhrecomp\nTerminal=false\n"
                 "Categories=Game;\nStartupWMClass=io.github.acnhrecomp\n");
    auto with = [&](const std::string& a, const std::string& b) {
        std::string s = now;
        return s.replace(s.find(a), a.size(), b);
    };
    CHECK(!is_our_desktop_entry(""));
    CHECK(!is_our_desktop_entry("[Desktop Entry]\nName=ACNHRecomp\nPath="));
    CHECK(!is_our_desktop_entry(with("Exec=", "Exec=env MANGOHUD=1 ")));
    CHECK(!is_our_desktop_entry(with("Launcher\"", "Launcher\" --mine")));
    CHECK(!is_our_desktop_entry(with("Name=Project Dodo", "Name=My island")));
    CHECK(!is_our_desktop_entry(with("Exec=\"/opt/dodo/", "Exec=\"/elsewhere/")));
    CHECK(!is_our_desktop_entry(now + "Hidden=true\n"));
}

// What is replaced, kept and removed, with files: "ours" is what a file says.
static void placing(const fs::path& dir) {
    const fs::path now = dir / "now", old = dir / "old";
    auto ours = [](const fs::path& p) { return read(p) == "ours"; };
    auto make = [](const fs::path& p) { return write(p, "ours"), Placed::Made; };
    auto fail = [](const fs::path&) { return Placed::Failed; };
    CHECK(place_shortcut(now, old, ours, make) == Placed::Made && read(now) == "ours");
    write(old, "ours");
    CHECK(place_shortcut(now, old, ours, fail) == Placed::Failed && fs::exists(old));  // not made: the old one stays
    CHECK(place_shortcut(now, old, ours, make) == Placed::Made && !fs::exists(old));
    write(old, "the player's");
    CHECK(place_shortcut(now, old, ours, make) == Placed::Made && read(old) == "the player's");
    write(old, "ours"), write(now, "the player's");
    CHECK(place_shortcut(now, old, ours, make) == Placed::Taken && read(now) == "the player's" && read(old) == "ours");
    fs::remove(now), fs::create_directory(now);
    CHECK(place_shortcut(now, old, ours, make) == Placed::Taken && fs::is_directory(now) && fs::exists(old));
}

#ifndef _WIN32
// What cannot be reached is not "taken", and what is there but cannot be read stays. (Root reads everything.)
static void no_access(const fs::path& dir) {
    if (geteuid() == 0) return;
    const fs::path shut = dir / "shut", item = dir / "item";
    auto ours = [](const fs::path& p) { return std::ifstream(p).good() && read(p) == "ours"; };
    auto make = [](const fs::path& p) { return write(p, "ours"), Placed::Made; };
    for (bool holds : {false, true}) {
        fs::remove_all(shut), fs::create_directories(shut);
        if (holds) write(shut / "now", "the player's");
        fs::permissions(shut, fs::perms::none);
        CHECK(place_shortcut(shut / "now", shut / "old", ours, make) == Placed::Failed);
        CHECK(place_alias(shut, "/Applications/ACNHRecomp.app", dir) == Placed::Failed);
        fs::permissions(shut, fs::perms::owner_all);
        CHECK(fs::exists(shut / "now") == holds && (!holds || read(shut / "now") == "the player's"));
    }
    write(item, "ours"), fs::permissions(item, fs::perms::none);
    CHECK(place_shortcut(item, {}, ours, make) == Placed::Taken);
    fs::permissions(item, fs::perms::owner_all);
    CHECK(read(item) == "ours");
}
#endif

#ifndef _WIN32  // symlinks need a privilege there, and only Macs have the alias
static void mac_aliases(const fs::path& home) {
    const fs::path desk = home / "Desktop", now = desk / "Project Dodo", old = desk / "ACNHRecomp";
    const fs::path app = "/Applications/ACNHRecomp.app", own = home / "Applications" / "ACNHRecomp.app";
    auto clear = [&] { fs::remove_all(desk), fs::create_directories(desk); };
    fs::create_directories(home / "Games" / "ACNH");
    fs::create_directories(home / "code" / "ProjectDodo");
    // nothing there, then 0.11.0's alias, to either place (neither app has to exist), then again
    clear();
    CHECK(place_alias(desk, app, home) == Placed::Made && fs::read_symlink(now) == app);
    for (const fs::path& was : {app, own}) {
        clear(), fs::create_symlink(was, old);
        CHECK(place_alias(desk, own, home) == Placed::Made && fs::read_symlink(now) == own && !fs::is_symlink(old));
    }
    CHECK(place_alias(desk, app, home) == Placed::Made && fs::read_symlink(now) == app);
    // the player's link under the old name
    clear(), fs::create_symlink(home / "Games" / "ACNH", old);
    CHECK(place_alias(desk, app, home) == Placed::Made && fs::read_symlink(old) == home / "Games" / "ACNH");
    // the player's link, folder and file under the new one: kept, and 0.11.0's alias with them
    clear(), fs::create_symlink(home / "code" / "ProjectDodo", now), fs::create_symlink(app, old);
    CHECK(place_alias(desk, app, home) == Placed::Taken && fs::read_symlink(now) == home / "code" / "ProjectDodo");
    CHECK(fs::read_symlink(old) == app);
    clear(), fs::create_directory(now);
    CHECK(place_alias(desk, app, home) == Placed::Taken && fs::is_directory(now));
    clear(), write(now, "notes"), write(old, "more notes");
    CHECK(place_alias(desk, app, home) == Placed::Taken && read(now) == "notes" && read(old) == "more notes");
    // almost ours: another user's copy, into the app, a relative link
    for (const char* to : {"/Users/other/Applications/ACNHRecomp.app", "/Applications/ACNHRecomp.app/Contents",
                           "/Applications/ACNHRecomp.app/", "../Applications/ACNHRecomp.app"}) {
        clear(), fs::create_symlink(to, now);
        CHECK(place_alias(desk, app, home) == Placed::Taken && fs::read_symlink(now) == fs::path(to));
    }
    // no desktop folder: not made, and said so
    fs::remove_all(desk);
    CHECK(place_alias(desk, app, home) == Placed::Failed);
}
#endif

#ifdef __linux__
static void publishing(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path to = dir / "app.desktop";
    const std::string now = desktop_entry("Project Dodo", "/opt/dodo/"), old = desktop_entry("ACNHRecomp", "/opt/old/");
    auto ours = [](const fs::path& p) { return fs::is_regular_file(fs::symlink_status(p)) && is_our_desktop_entry(read(p)); };
    auto make = [&](const fs::path& p) { return publish_file(p, now, ours); };
    auto files = [&] { return std::distance(fs::directory_iterator(dir), fs::directory_iterator()); };
    // The disk fills up after 40 bytes (a limit on a file's size gives the same short write, then an error): nothing
    // is left to be taken for another's, and the next try makes it. What was there before is whole.
    std::signal(SIGXFSZ, SIG_IGN);
    rlimit was{};
    getrlimit(RLIMIT_FSIZE, &was);
    auto full = [&](bool on) {
        rlimit l = was;
        if (on) l.rlim_cur = 40;
        setrlimit(RLIMIT_FSIZE, &l);
    };
    full(true);
    const Placed first = place_shortcut(to, {}, ours, make);
    full(false);
    CHECK(first == Placed::Failed && files() == 0);
    CHECK(place_shortcut(to, {}, ours, make) == Placed::Made && read(to) == now && files() == 1);
    CHECK((fs::status(to).permissions() & fs::perms::mask) == fs::perms(0755));
    write(to, old);
    full(true);
    const Placed over = place_shortcut(to, {}, ours, make);
    full(false);
    CHECK(over == Placed::Failed && read(to) == old && files() == 1);
    CHECK(place_shortcut(to, {}, ours, make) == Placed::Made && read(to) == now && files() == 1);
    // Another's, there only by the time the new file is ready: changed, put there, or a symlink
    int asked = 0;
    auto changes = [&](const fs::path& p) {
        if (asked++ == 1) write(p, "the player's");
        return ours(p);
    };
    CHECK(place_shortcut(to, {}, changes, [&](const fs::path& p) { return publish_file(p, now, changes); }) == Placed::Taken);
    CHECK(asked == 2 && read(to) == "the player's" && files() == 1);
    fs::remove(to);
    auto appears = [&](const fs::path& p) {
        write(p, "the player's");
        return publish_file(p, now, ours);
    };
    CHECK(place_shortcut(to, {}, ours, appears) == Placed::Taken && read(to) == "the player's" && files() == 1);
    write(dir / "new", now);
    CHECK(!rename_new((dir / "new").c_str(), to.c_str()) && errno == EEXIST && read(to) == "the player's");
    CHECK(read(dir / "new") == now);
    fs::remove(to), fs::create_symlink(dir / "new", to);
    CHECK(publish_file(to, now, ours) == Placed::Taken && fs::is_symlink(to) && files() == 2);
    CHECK(publish_file(dir / "missing" / "x", now, ours) == Placed::Failed);
}
#endif

int main() {
    const fs::path tmp = fs::temp_directory_path() / ("shortcut_test-" + std::to_string(std::random_device{}()));
    fs::create_directories(tmp / "place");
    windows_links();
    desktop_entries();
    placing(tmp / "place");
#ifndef _WIN32
    mac_aliases(tmp / "home");
    no_access(tmp / "place");
#endif
#ifdef __linux__
    publishing(tmp / "publish");
#endif
    fs::remove_all(tmp);
    if (!g_failed) std::puts("shortcut: ok");
    return g_failed ? 1 : 0;
}
