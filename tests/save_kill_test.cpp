// The launcher's save profiles, killed. Each operation runs in a process of its own, which is ended with SIGKILL at
// every change that it makes to the disk: before it, after it, and half way through a write. Single calls that fail
// are tried too. After each one the player may play first, the launcher is opened again, and every profile is chosen in
// turn, with play in between. Always:
// - each island's latest progress is whole, somewhere in user/;
// - an operation that says it worked left the island that was chosen in play, and active.txt says so;
// - what is in play is a whole save (or none), the one from before or the one that was chosen, and active.txt knows
//   whose it is, unless the player is told otherwise;
// - every later switch works.
// The game's own import is tried as well (saves.cpp): when it changed the save under the game, the player must be told
// to quit, also when it failed. A part of the tries by default; NX_KILL_FULL=1 (before a release): all, and each kill
// with each call that can then fail when the launcher is opened.
// All the islands have the same name. Linux only: this program's own rename(), write() and so on are used by libstdc++
// instead of libc's. A kill isn't a power cut: what was written stays in the system's memory.
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "platform.h"
#include "save_profiles.h"
#include "save_storage.h"
#include "saves.h"

namespace fs = std::filesystem;
namespace sp = nx::save_profiles;

static std::string g_data_root;
namespace nx {
void log(const char*, ...) {}
namespace plat {
std::string data_root() { return g_data_root; }
}  // namespace plat
}  // namespace nx

// ---- the calls -------------------------------------------------------------------------------------------------

enum class Mode { Off, KillBefore, KillAfter, KillHalf, Fail };
enum class Kind { Change, Read };
enum class Do { Go, Fail, Half };

static Mode g_mode = Mode::Off;
static Kind g_kind = Kind::Change;
static int g_at = 0, g_errno = 0, g_calls = 0;
static std::map<std::string, int>* g_seen = nullptr;  // this program's own calls, by name

static void die() {
    kill(getpid(), SIGKILL);
    for (;;) pause();
}
static Do before(Kind kind) {
    if (g_mode == Mode::Off || kind != g_kind || g_calls++ != g_at) return Do::Go;
    if (g_mode == Mode::KillBefore) die();
    if (g_mode == Mode::KillHalf) return Do::Half;
    if (g_mode != Mode::Fail) return Do::Go;
    errno = g_errno;
    return Do::Fail;
}
static void after(Kind kind) {
    if (g_mode == Mode::KillAfter && kind == g_kind && g_calls == g_at + 1) die();
}

#define REAL(name) static const auto real = reinterpret_cast<decltype(&::name)>(dlsym(RTLD_NEXT, #name))
#define CALL(name, params, args, kind)                        \
    extern "C" int name params noexcept {                     \
        REAL(name);                                           \
        if (g_seen) (*g_seen)[#name]++;                       \
        const Do what = before(kind);                         \
        if (what == Do::Fail) return -1;                      \
        if (what == Do::Half) die(); /* it has no half way */ \
        const int r = real args;                              \
        after(kind);                                          \
        return r;                                             \
    }
CALL(rename, (const char* a, const char* b), (a, b), Kind::Change)
CALL(unlink, (const char* a), (a), Kind::Change)
CALL(unlinkat, (int d, const char* a, int f), (d, a, f), Kind::Change)
CALL(remove, (const char* a), (a), Kind::Change)
CALL(rmdir, (const char* a), (a), Kind::Change)
CALL(mkdir, (const char* a, mode_t m), (a, m), Kind::Change)
CALL(fchmod, (int fd, mode_t m), (fd, m), Kind::Change)
CALL(stat, (const char* a, struct stat* s), (a, s), Kind::Read)
CALL(lstat, (const char* a, struct stat* s), (a, s), Kind::Read)

extern "C" int fsync(int fd) {
    REAL(fsync);
    if (g_seen) (*g_seen)["fsync"]++;
    const Do what = before(Kind::Change);
    if (what == Do::Fail) return -1;
    if (what == Do::Half) die();
    const int r = real(fd);
    after(Kind::Change);
    return r;
}

template <class F>
static int opened(int flags, F real) {
    if (g_seen) (*g_seen)["open"]++;
    const Kind kind = (flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC)) ? Kind::Change : Kind::Read;
    const Do what = before(kind);
    if (what == Do::Fail) return -1;
    if (what == Do::Half) die();
    const int r = real();
    after(kind);
    return r;
}
static mode_t mode_of(int flags, va_list a) { return flags & (O_CREAT | O_TMPFILE) ? va_arg(a, mode_t) : 0; }
extern "C" int open(const char* path, int flags, ...) {
    REAL(open);
    va_list a;
    va_start(a, flags);
    const mode_t m = mode_of(flags, a);
    va_end(a);
    return opened(flags, [&] { return real(path, flags, m); });
}
extern "C" int openat(int dir, const char* path, int flags, ...) {
    REAL(openat);
    va_list a;
    va_start(a, flags);
    const mode_t m = mode_of(flags, a);
    va_end(a);
    return opened(flags, [&] { return real(dir, path, flags, m); });
}

static FILE* opened(FILE* (*real)(const char*, const char*), const char* path, const char* mode) {
    const Kind kind = *mode == 'r' && !std::strchr(mode, '+') ? Kind::Read : Kind::Change;
    const Do what = before(kind);
    if (what == Do::Fail) return nullptr;
    if (what == Do::Half) die();
    FILE* f = real(path, mode);
    after(kind);
    return f;
}
extern "C" FILE* fopen(const char* path, const char* mode) {
    REAL(fopen);
    return opened(real, path, mode);
}
extern "C" FILE* fopen64(const char* path, const char* mode) {
    static const auto real = reinterpret_cast<FILE* (*)(const char*, const char*)>(dlsym(RTLD_NEXT, "fopen64"));
    return opened(real, path, mode);
}

extern "C" DIR* opendir(const char* path) {
    REAL(opendir);
    return before(Kind::Read) == Do::Fail ? nullptr : real(path);
}
extern "C" DIR* fdopendir(int fd) {
    REAL(fdopendir);
    return before(Kind::Read) == Do::Fail ? nullptr : real(fd);
}
extern "C" struct dirent* readdir(DIR* d) {
    REAL(readdir);
    return before(Kind::Read) == Do::Fail ? nullptr : real(d);
}
extern "C" ssize_t read(int fd, void* p, size_t n) {
    REAL(read);
    return before(Kind::Read) == Do::Fail ? -1 : real(fd, p, n);
}

// A change that can stop half way.
template <class Whole, class Half>
static ssize_t written(Whole whole, Half half) {
    if (g_seen) (*g_seen)["data"]++;
    const Do what = before(Kind::Change);
    if (what == Do::Fail) return -1;
    if (what == Do::Half) half(), die();
    const ssize_t r = whole();
    after(Kind::Change);
    return r;
}
extern "C" ssize_t write(int fd, const void* p, size_t n) {
    REAL(write);
    if (fd <= 2) return real(fd, p, n);
    return written([&] { return real(fd, p, n); }, [&] { return real(fd, p, n / 2); });
}
extern "C" ssize_t writev(int fd, const struct iovec* v, int count) {
    REAL(writev);
    if (fd <= 2) return real(fd, v, count);
    return written([&] { return real(fd, v, count); },
                   [&] { return count ? pwrite(fd, v[0].iov_base, v[0].iov_len / 2, 0) : 0; });
}
extern "C" ssize_t copy_file_range(int in, off64_t* in_at, int out, off64_t* out_at, size_t n, unsigned flags) {
    REAL(copy_file_range);
    return written([&] { return real(in, in_at, out, out_at, n, flags); },
                   [&] { return real(in, in_at, out, out_at, n / 2, flags); });
}
extern "C" ssize_t sendfile(int out, int in, off_t* at, size_t n) noexcept {
    REAL(sendfile);
    return written([&] { return real(out, in, at, n); }, [&] { return real(out, in, at, n / 2); });
}

// ---- the saves -------------------------------------------------------------------------------------------------

static fs::path g_root;
static std::string root() { return g_root.string(); }
static fs::path user() { return g_root / "user"; }
static fs::path live() { return user() / "device_save"; }
static fs::path profile(const std::string& id) { return user() / "profiles" / id; }

static std::string read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}
static void put(const fs::path& p, const std::string& data) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << data;
}

// Each file says which save it is of: an island and its progress, as "B 5".
static std::string main_of(const std::string& save) { return save + "|" + std::string(300, 'm'); }
static void put_save(const fs::path& dir, const std::string& save) {
    put(dir / "main.dat", main_of(save));
    put(dir / "mainHeader.dat", save + "|h");
    put(dir / "Villager0" / "personal.dat", save + "|p");
    put(dir / "landname.dat", "Dodo");
}
// "B 5" when all of it is that save's, "" when there is none, "?" for anything else.
static std::string save_in(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || fs::is_empty(dir, ec)) return "";
    const std::string main = read_all(dir / "main.dat"), save = main.substr(0, main.find('|'));
    const bool whole = !save.empty() && main == main_of(save) && read_all(dir / "mainHeader.dat") == save + "|h" &&
                       read_all(dir / "Villager0" / "personal.dat") == save + "|p" &&
                       read_all(dir / "landname.dat") == "Dodo";
    return whole ? save : "?";
}

// ---- the checks ------------------------------------------------------------------------------------------------

static std::map<std::string, std::pair<int, std::string>> g_bad;  // what, how often, and where first
static long g_runs = 0;

struct Case {
    std::string name;
    std::function<void(std::set<std::string>&)> build;  // the saves; adds each island's latest progress
    std::function<bool(std::string&)> run;
    std::string target;  // the profile that it puts in play, "" when it changes no island
    std::string chosen;  // and that profile's save
    bool deletes = false;
    bool in_game = false;  // the game's own import, which says "changed" when the save under it isn't the same
};

struct World {  // one try of a case
    const Case& c;
    std::string where;
    std::set<std::string> newest;
    int progress = 100;

    void bad(const std::string& what) {
        auto& b = g_bad[c.name + ": " + what];
        if (!b.first++) b.second = where;
    }
    bool lost(const char* when) {
        std::set<std::string> have;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(user(), ec), end; !ec && it != end; it.increment(ec))
            if (it->path().filename() == "main.dat") have.insert(save_in(it->path().parent_path()));
        for (const std::string& save : newest)
            if (!have.count(save)) return bad(std::string("an island's latest progress is lost, ") + when), true;
        return false;
    }
    // The game saves: the island in play goes on, or a new one starts.
    void play() {
        std::string save = save_in(live());
        if (save == "?") return bad("the game starts with a save that isn't whole");
        if (save.empty())
            save = std::string(1, char('E' + progress % 20));
        else
            newest.erase(save);
        const std::string next = save.substr(0, 1) + " " + std::to_string(++progress);
        put_save(live(), next);
        newest.insert(next);
    }
};

struct Result {
    bool killed = false, ok = false;
    std::string text;
};
static Result run(const std::function<bool(std::string&)>& f, Mode mode = Mode::Off, Kind kind = Kind::Change, int at = 0,
                  int error = 0) {
    g_runs++;
    int p[2];
    if (pipe(p) != 0) std::abort();
    const pid_t pid = fork();
    if (!pid) {
        close(p[0]);
        std::string text;
        bool ok = false;
        g_mode = mode, g_kind = kind, g_at = at, g_errno = error, g_calls = 0;
        try {
            ok = f(text);
        } catch (const std::exception& e) {
            text = std::string("exception: ") + e.what();
        }
        g_mode = Mode::Off;
        const std::string out = (ok ? "1" : "0") + text;
        if (::write(p[1], out.data(), out.size()) < 0) _exit(1);
        _exit(0);
    }
    close(p[1]);
    std::string out;
    char buf[512];
    for (ssize_t n; (n = ::read(p[0], buf, sizeof buf)) > 0;) out.append(buf, size_t(n));
    close(p[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL) return {true, false, ""};
    if (!WIFEXITED(status) || out.empty()) return {false, false, "exception: the process ended"};
    return {false, out[0] == '1', out.substr(1)};
}
static std::function<bool(std::string&)> choose(const std::string& id) {  // the player says yes to a new island
    return [id](std::string& e) { return sp::activate_profile(root(), id, &e, {}, true); };
}
// The operation is killed, then one call fails when the game is started without the launcher (main.cpp): when
// recover() says that all is well, the game makes the folder if it is missing. Returns whether that call was reached.
static bool start_game(const Case& c, const std::string& where, int at, Kind kind, int fails, int error);

static bool threw(const Result& r) { return r.text.rfind("exception", 0) == 0; }

struct Open {  // a call that fails when the launcher is opened again
    Kind kind = Kind::Change;
    int at = -1;
};

// False when `open_fails` is past the last call there.
static bool try_once(const Case& c, const std::string& where, Mode mode, Kind kind, int at, int error, bool play_first,
                     Open open_fails = {}) {
    std::error_code ec;
    fs::remove_all(g_root, ec);
    fs::create_directories(user());
    World w{c, where, {}};
    c.build(w.newest);
    const std::string was = save_in(live()), was_active = sp::read_active_id(root());

    const Result r = run(c.run, mode, kind, at, error);
    if (threw(r)) w.bad(r.text);
    if (w.lost("right after")) return true;
    bool played = play_first;
    if (c.in_game && !r.killed) {  // the game goes on, unless it has to be quit
        const bool told_to_quit = r.text.rfind("changed", 0) == 0;
        if (save_in(live()) != was && !told_to_quit) w.bad("the save under the game changed, and it goes on");
        if (r.ok && save_in(live()) != c.chosen) w.bad("it says it worked, but another save is in play");
        if (!told_to_quit && !r.ok) {
            played = true;
            w.play();
            if (w.lost("after the game went on")) return true;
        }
    }
    if (r.ok && !c.target.empty()) {
        if (save_in(live()) != c.chosen) w.bad("it says it worked, but another save is in play");
        if (sp::read_active_id(root()) != c.target) w.bad("it says it worked, but active.txt names another profile");
    }
    if (play_first && fs::exists(live())) {  // started without the launcher
        w.play();
        if (w.lost("after playing")) return true;
    }
    bool more = true;
    if (open_fails.at >= 0) {
        const bool missing = !fs::exists(live());
        const Result failed = run(
            [](std::string& e) {
                const bool ok = sp::ensure_migrated(root(), &e);
                e = std::to_string(g_calls) + (e.empty() ? "" : " " + e);
                return ok;
            },
            Mode::Fail, open_fails.kind, open_fails.at, EACCES);
        more = std::atoi(failed.text.c_str()) > open_fails.at;
        if (threw(failed)) w.bad(failed.text);
        if (w.lost("after a call failed when the launcher was opened")) return more;
        // What Play looks at: the game would start a new island in a missing folder.
        if (missing && !fs::exists(live()) && !fs::exists(user() / "device_save.old") && was != "")
            w.bad("the island in play was taken away when the launcher was opened");
        if (failed.ok && !fs::exists(live()) && was != "") w.bad("the launcher opens as if all were well, with nothing in play");
    }

    const std::string before = save_in(live());
    const Result opened = run([](std::string& e) {
        std::string own;
        const bool ok = sp::ensure_migrated(root(), &e, &own);
        if (!own.empty()) e = "own";
        return ok;
    });
    const bool told = opened.text == "own";
    const std::string now = save_in(live()), active = sp::read_active_id(root());
    if (!opened.ok) w.bad("it can't be settled afterwards: " + opened.text);
    if (now == "?") w.bad("a save that isn't whole is in play");
    if (!before.empty() && before != now) w.bad("opening the launcher changed what is in play");
    if (now.empty() && !was.empty() && !c.chosen.empty()) w.bad("nothing is in play");
    if (!played && !told) {
        if (now != was && now != c.chosen) w.bad("an island that wasn't chosen is in play");
        if (!c.deletes && !c.target.empty() && was != c.chosen && active != (now == was ? was_active : c.target))
            w.bad("active.txt names another profile");
    }
    if (w.lost("after the launcher is opened")) return more;

    for (int round = 0; round < 4; round++)
        for (const auto& p : sp::list_profiles(root())) {
            const Result s = run(choose(p.id));
            if (!s.ok) w.bad("a later switch fails: " + s.text);
            w.play();
            if (w.lost("after later switches")) return more;
        }
    return more;
}

static bool start_game(const Case& c, const std::string& where, int at, Kind kind, int fails, int error) {
    std::error_code ec;
    fs::remove_all(g_root, ec);
    fs::create_directories(user());
    World w{c, where, {}};
    c.build(w.newest);
    const bool had = save_in(live()) != "";
    run(c.run, Mode::KillBefore, Kind::Change, at);
    const bool aside = !fs::exists(live()) && !save_in(user() / "device_save.old").empty();
    const Result r = run(
        [](std::string& e) {
            const bool ok = nx::save_storage::recover(root());
            e = std::to_string(g_calls);
            return ok;
        },
        Mode::Fail, kind, fails, error);
    if (threw(r)) w.bad(r.text);
    if (r.ok) fs::create_directories(live());
    if (had && aside && r.ok && save_in(live()).empty()) w.bad("the game starts a new island, with the one in play aside");
    if (!r.ok && aside && save_in(live()).empty() && save_in(user() / "device_save.old").empty())
        w.bad("the game doesn't start, but the island isn't aside any more");
    w.lost("when the game was started");
    return std::atoi(r.text.c_str()) > fails;
}

int main() {
    g_root = fs::temp_directory_path() / ("nx_save_kill_" + std::to_string(getpid()));
    g_data_root = g_root.string();
    const fs::path from = g_root.string() + ".from", older = g_root.string() + ".older";
    put_save(from, "C 9");
    put_save(older, "B 1");

    // A 1 in `default`; B 1 in `island-2`, which is in play at B 5.
    const auto two = [](std::set<std::string>& newest) {
        put_save(profile("default") / "device_save", "A 1");
        put_save(profile("island-2") / "device_save", "B 1");
        put_save(live(), "B 5");
        put(user() / "device_save.size", "1 1");
        put(profile("default") / "device_save.size", "2 2");
        put(user() / "profiles" / "active.txt", "island-2\n");
        newest = {"A 1", "B 5"};
    };
    const auto import = [](const std::string& id, const fs::path& save) {
        return [id, save](std::string& e) { return sp::import_into_profile(root(), id, save.string(), &e); };
    };
    const auto remove = [](const std::string& id) {
        return [id](std::string& e) { return sp::delete_profile(root(), id, &e); };
    };
    const auto open = [](std::string& e) { return sp::ensure_migrated(root(), &e); };
    const auto game_import = [](const fs::path& save) {
        return [save](std::string& e) {
            bool changed = false;
            const bool ok = nx::saves::import_save(save.string(), &e, &changed);
            e = (changed ? "changed " : "same ") + e;
            return ok;
        };
    };
    const std::vector<Case> cases = {
        {"switch", two, choose("default"), "default", "A 1"},
        {"switch to an empty profile",
         [&](auto& newest) { two(newest), fs::create_directories(profile("island-3")); },
         choose("island-3"), "island-3", ""},
        {"switch from an empty profile",
         [&](auto& newest) {
             two(newest);
             fs::create_directories(profile("island-3"));
             fs::remove_all(profile("island-2") / "device_save");
             put_save(profile("island-2") / "device_save", "B 5");
             fs::remove_all(live());
             fs::create_directories(live());
             put(user() / "profiles" / "active.txt", "island-3\n");
         },
         choose("default"), "default", "A 1"},
        {"switch to a save that isn't whole",
         [&](auto& newest) {
             two(newest);
             fs::remove(profile("default") / "device_save" / "mainHeader.dat");
             newest.erase("A 1");
         },
         choose("default"), "default", ""},
        {"import over the island in play", two, import("island-2", from), "island-2", "C 9"},
        {"import an older backup of it", two, import("island-2", older), "island-2", "B 1"},
        {"import into another profile", two, import("default", from), "", ""},
        {"new profile", two, [](std::string& e) { return !sp::create_empty_profile(root(), &e).empty(); }, "", ""},
        {"delete another profile", [&](auto& newest) { two(newest), newest.erase("A 1"); }, remove("default"), "", "", true},
        {"delete the profile in play", [&](auto& newest) { two(newest), newest.erase("B 5"); }, remove("island-2"),
         "default", "A 1", true},
        {"first use", [](auto& newest) { put_save(live(), "A 3"), newest = {"A 3"}; }, open, "", ""},
        {"an empty active.txt",
         [&](auto& newest) { two(newest), put(user() / "profiles" / "active.txt", ""); }, open, "", ""},
        {"the game's import", two, game_import(from), "", "C 9", false, true},
        {"the game's import of an older backup", two, game_import(older), "", "B 1", false, true},
    };

    const char* env = std::getenv("NX_KILL_FULL");
    const bool full = env && *env == '1';

    // The calls must be this program's: else nothing here tests anything.
    std::map<std::string, int> seen;
    {
        std::error_code ec;
        std::set<std::string> newest;
        fs::create_directories(user());
        g_seen = &seen;
        two(newest);
        std::string e;
        const bool ok = sp::activate_profile(root(), "default", &e) && sp::activate_profile(root(), "island-2", &e);
        fs::remove_all(g_root, ec);
        g_seen = nullptr;
        for (const char* name : {"rename", "mkdir", "open", "fsync", "data"})
            if (!seen[name]) g_bad[std::string("this program's ") + name + "() isn't used"].first++;
        if (!seen["unlink"] && !seen["unlinkat"] && !seen["remove"] && !seen["rmdir"])
            g_bad["none of this program's removals is used"].first++;
        if (!ok) g_bad["the switches fail without any kill: " + e].first++;
    }

    int changes = 0, reads = 0;
    for (const Case& c : cases) {
        // How many calls it makes: up to the first that it doesn't reach.
        const auto calls = [&](Kind kind) {
            for (int at = 0;; at++) {
                std::error_code ec;
                std::set<std::string> newest;
                fs::remove_all(g_root, ec);
                fs::create_directories(user());
                c.build(newest);
                if (!run(c.run, Mode::KillBefore, kind, at).killed) return at;
            }
        };
        const int n = calls(Kind::Change), q = calls(Kind::Read);
        changes += n, reads += q;
        for (int at = 0; at < n; at++) {
            const std::string call = "change " + std::to_string(at);
            for (const Kind kind : {Kind::Change, Kind::Read})
                for (const int error : {EIO, EACCES})
                    for (int k = 0; start_game(c,
                                               "killed before " + call + ", then " + (kind == Kind::Read ? "read " : "change ") +
                                                   std::to_string(k) + " fails when the game starts",
                                               at, kind, k, error);)
                        k++;
            if (full) {
                for (const Kind kind : {Kind::Change, Kind::Read})
                    for (int k = 0; try_once(c,
                                             "killed before " + call + ", then " + (kind == Kind::Read ? "read " : "change ") +
                                                 std::to_string(k) + " fails when the launcher is opened",
                                             Mode::KillBefore, Kind::Change, at, 0, false, {kind, k});)
                        k++;
            }
            for (const bool play_first : {false, true}) {
                if (!full && play_first != (at % 2 != 0)) continue;
                const std::string then = play_first ? ", then played" : "";
                try_once(c, "killed before " + call + then, Mode::KillBefore, Kind::Change, at, 0, play_first);
                try_once(c, "killed after " + call + then, Mode::KillAfter, Kind::Change, at, 0, play_first);
                try_once(c, "killed half way through " + call + then, Mode::KillHalf, Kind::Change, at, 0, play_first);
            }
            for (const int error : {EIO, ENOSPC, EACCES, EXDEV})
                if (full || error == (at % 2 ? EACCES : EIO)) try_once(c, call + " fails: " + std::strerror(error), Mode::Fail, Kind::Change, at, error, false);
        }
        for (int at = 0; at < q; at += full ? 1 : 7)
            try_once(c, "read " + std::to_string(at) + " fails", Mode::Fail, Kind::Read, at, EIO, false);
    }
    std::error_code ec;
    for (const fs::path& p : {g_root, from, older}) fs::remove_all(p, ec);

    for (const auto& [what, b] : g_bad) std::printf("FAIL %s (%d times; first: %s)\n", what.c_str(), b.first, b.second.c_str());
    std::printf("%d changes, %d reads, %ld runs: %s\n", changes, reads, g_runs, g_bad.empty() ? "ok" : "failed");
    return !g_bad.empty();
}
