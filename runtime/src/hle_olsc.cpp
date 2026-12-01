// olsc:u — Island Backup (nn::olsc, "save data backup"), kept on this computer.
//
// Nextendo's cloud saves are reserved to its official applications (and limited to Splatoon 3, 5 MB), so the backup
// the game makes is a local one: <data root>/user/backups/<island folder>/<stamp>.auto/, listed and restored by the
// settings screen with the others (saves.cpp: the 3 newest automatic ones of each island are kept, apart from the
// player's own, so automatic backups never push those out). ACNH keeps one island per console, so each
// island (save profile) has one Island Backup, whatever user the game names; only the island being played is backed up.
//
// Like the Switch, the system side makes the backup, not the game: when the player has turned Island Backup on (the
// game sets the system setting, cmd 14), the save is backed up if main.dat changed since the last Island Backup: at
// boot (olsc Initialize, before the game writes), back at the title screen after Save and quit (cmd 13), and when the
// player quits: the settings screen's Quit game, or the window closed (olsc_backup_on_exit, from the SDL quit event on
// Windows, Linux and macOS; Android has no such event).
//
// A restore the game asks for (cmd 26) swaps the save under the running game, like the settings screen's restore: the
// settings screen then opens and only offers to quit, so the game cannot write the old island over the restored one.
//
// Signed in to Rustendo (a self-hosted server), each Island Backup is also stored there, and the restore list offers
// that copy when it is newer: see "the copy on Rustendo" below.
//
// Local state, per island (user/backups/<island folder>/island_backup.txt): the setting (each save has its own Island
// Backup option, which the game sends at boot), the game's 0x400-byte custom block (island name and the like, shown in
// the restore list), and the Island Backup's name, time, custom block and main.dat stamp.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nx/guest.h>
#include <nx/runtime.h>

#include "ipc.h"
#include "kernel.h"
#include "nextendo.h"
#include "rustendo.h"
#include "platform.h"
#include "saves.h"
#include "types/olsc.h"
#include "ui/ui.h"

namespace nx {
namespace {

namespace fs = std::filesystem;

// Module 179 is olsc (shown as 2179-xxxx). The descriptions are this runtime's own.
constexpr uint32_t olsc_error(uint32_t desc) { return 179u | (desc << 9); }
const uint32_t kNoSave = olsc_error(903);     // nothing to back up / the backup could not be written
const uint32_t kBadBackup = olsc_error(904);  // the backup could not be restored
const uint32_t kNotDone = olsc_error(905);
const uint32_t kBusy = olsc_error(906);       // a backup or restore is already running
const uint32_t kNoCache = olsc_error(1200);   // GetSaveDataBackupInfoCache with no backup

constexpr int kMaxWaitSeconds = 120;  // a backup copies 10-40 MB on this disk

// ---- local state ----------------------------------------------------------------------------------------------

struct State {
    int setting = 0;      // 0 never set, 1 on, 2 off
    std::string custom;   // base64 of the custom block the game set last
    std::string backup;   // its name as saves::list_backups gives it ("<island folder>/<stamp>.auto"), "" if none
    int64_t time = 0;     // posix time of the Island Backup
    std::string backup_custom;  // base64 of the custom block when it was made
    std::string stamp;    // main.dat size and write time when it was made
    std::string uploaded;  // the backup last stored on Rustendo, "" if none
};

std::mutex g_state_lock;

fs::path state_path() { return fs::u8path(saves::backups_folder()) / "island_backup.txt"; }

// Never path::string(): on Windows it converts to the ANSI code page and throws for a character that has none there
// (a Korean island name on an English system: the game closed at boot, at the first olsc command).
std::string utf8(const fs::path& p) {
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

State load_state() {
    State s;
    std::ifstream in(state_path());
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "setting") s.setting = std::atoi(v.c_str());
        else if (k == "custom") s.custom = v;
        else if (k == "backup") s.backup = v;
        else if (k == "time") s.time = std::atoll(v.c_str());
        else if (k == "backup_custom") s.backup_custom = v;
        else if (k == "stamp") s.stamp = v;
        else if (k == "uploaded") s.uploaded = v;
    }
    return s;
}

void save_state(const State& s) {
    const fs::path p = state_path();
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".new";  // not ".tmp": saves.cpp deletes those there as abandoned backups
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << "setting=" << s.setting << "\ncustom=" << s.custom << "\nbackup=" << s.backup << "\ntime=" << s.time
            << "\nbackup_custom=" << s.backup_custom << "\nstamp=" << s.stamp << "\nuploaded=" << s.uploaded << "\n";
        if (!out) return;
    }
    fs::rename(tmp, p, ec);
    if (ec) log("olsc: cannot write %s", utf8(p).c_str());
}

void update_state(const std::function<void(State&)>& f) {
    std::lock_guard lk(g_state_lock);
    State s = load_state();
    f(s);
    save_state(s);
}

State get_state() {
    std::lock_guard lk(g_state_lock);
    return load_state();
}

constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string b64_encode(const std::vector<uint8_t>& in) {
    std::string out;
    out.reserve(4 * ((in.size() + 2) / 3));
    for (size_t i = 0; i < in.size(); i += 3) {
        const uint32_t n = uint32_t(in[i]) << 16 | (i + 1 < in.size() ? uint32_t(in[i + 1]) << 8 : 0) |
                           (i + 2 < in.size() ? in[i + 2] : 0);
        out += kB64[n >> 18 & 63];
        out += kB64[n >> 12 & 63];
        out += i + 1 < in.size() ? kB64[n >> 6 & 63] : '=';
        out += i + 2 < in.size() ? kB64[n & 63] : '=';
    }
    return out;
}

// Empty on anything that is not padded base64.
std::vector<uint8_t> b64_decode(const std::string& in) {
    if (in.empty() || in.size() % 4) return {};
    std::vector<uint8_t> out;
    out.reserve(in.size() / 4 * 3);
    for (size_t i = 0; i < in.size(); i += 4) {
        uint32_t n = 0;
        int pad = 0;
        for (size_t k = 0; k < 4; k++) {
            const char ch = in[i + k];
            const char* p = ch ? std::strchr(kB64, ch) : nullptr;
            if (ch == '=' && i + 4 == in.size() && k >= 2) {
                pad++;
            } else if (!p || pad) {
                return {};
            }
            n = n << 6 | uint32_t(p ? p - kB64 : 0);
        }
        out.push_back(uint8_t(n >> 16));
        if (pad < 2) out.push_back(uint8_t(n >> 8));
        if (pad < 1) out.push_back(uint8_t(n));
    }
    return out;
}

// ---- the Island Backup ----------------------------------------------------------------------------------------

struct Backup {
    uint64_t id = 0;
    int64_t time = 0;
    std::vector<uint8_t> custom;
};

// The Island Backup, if its folder is still there (the settings screen's pruning or the player may have removed it).
bool current_backup(Backup& out) {
    const State s = get_state();
    if (s.backup.empty()) return false;
    const auto all = saves::list_backups();
    if (std::find(all.begin(), all.end(), s.backup) == all.end()) return false;
    out.id = uint64_t(s.time);
    out.time = s.time;
    out.custom = b64_decode(s.backup_custom);
    return true;
}

// Size and write time of main.dat: changes whenever the game saves.
std::string save_stamp() {
    const fs::path main = fs::u8path(saves::save_dir()) / "main.dat";
    std::error_code ec;
    const auto size = fs::file_size(main, ec);
    if (ec) return {};
    const auto t = fs::last_write_time(main, ec);
    if (ec) return {};
    // libc++ (Android, macOS) keeps file times in __int128, which to_string has no overload for; 64 bits are plenty here
    return std::to_string(size) + ":" + std::to_string(static_cast<long long>(t.time_since_epoch().count()));
}

std::atomic<bool> g_transfer{false};  // one backup or restore at a time

uint32_t make_backup() {
    if (!saves::has_save()) return kNoSave;
    const std::string stamp = save_stamp();
    std::string err;
    const std::string name = saves::backup_now(&err, true);
    if (name.empty()) {
        log("olsc: cannot back up the island: %s", err.c_str());
        return kNoSave;
    }
    const int64_t now = int64_t(std::time(nullptr));
    update_state([&](State& s) {
        s.backup = name;
        s.time = now;
        s.backup_custom = s.custom;
        s.stamp = stamp;
    });
    log("olsc: Island Backup saved as %s", name.c_str());
    return 0;
}

uint32_t restore() {
    const State s = get_state();
    std::string err;
    bool changed = false;
    if (s.backup.empty() || !saves::restore_backup(s.backup, &err, &changed)) {  // backs up the current save first
        log("olsc: cannot restore the Island Backup %s: %s", s.backup.c_str(), err.c_str());
        if (changed) ui::ui_must_quit();  // it failed half way: the game must not save over what is there
        return kBadBackup;
    }
    update_state([](State& st) { st.stamp = save_stamp(); });  // the restored save is the backup: nothing new
    log("olsc: restored the Island Backup %s", s.backup.c_str());
    ui::ui_must_quit();
    return 0;
}

uint32_t transfer(uint32_t (*work)()) {
    if (g_transfer.exchange(true)) return kBusy;
    const uint32_t rc = work();
    g_transfer = false;
    return rc;
}

// ---- the copy on Rustendo -------------------------------------------------------------------------------------
//
// Signed in to Rustendo, each Island Backup is also stored there (the website's /api/saves, one per account), as a
// zip of its folder with "<time>:<custom block base64>" as its info. The upload runs on its own thread after the
// backup, never inside the game's wait for it; one that failed (offline, server down) is retried at the next boot.
// The restore list offers the copy on Rustendo when it is newer than this computer's (another computer's island, or
// no local backup at all).

bool cloud_on() { return rustendo::active() && nextendo::signed_in(); }

fs::path temp_zip(const char* what) {
    std::error_code ec;
    return fs::temp_directory_path(ec) / (std::string("acnhrecomp_") + what + "_" +
                                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                                          ".zip");
}

std::atomic<bool> g_uploading{false};

void upload_now() {
    const State s = get_state();
    if (!cloud_on() || s.backup.empty() || s.uploaded == s.backup) return;
    const fs::path zip = temp_zip("upload");
    std::string err;
    std::string bytes;
    if (saves::zip_backup(s.backup, utf8(zip), &err)) {
        std::ifstream in(zip, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), {});
    }
    std::error_code ec;
    fs::remove(zip, ec);
    if (bytes.empty()) {
        log("olsc: cannot zip the Island Backup %s for Rustendo: %s", s.backup.c_str(), err.c_str());
        return;
    }
    if (!rustendo::cloud_save_put(nextendo::kAcnhTitleId, bytes, std::to_string(s.time) + ":" + s.backup_custom, err)) {
        log("olsc: Island Backup not stored on Rustendo (%s): retried at the next boot", err.c_str());
        return;
    }
    update_state([&](State& st) {
        if (st.backup == s.backup) st.uploaded = s.backup;
    });
    log("olsc: Island Backup %s stored on Rustendo (%zu KB)", s.backup.c_str(), bytes.size() / 1024);
}

void upload_async() {
    if (!cloud_on() || g_uploading.exchange(true)) return;
    std::thread([] {
        upload_now();
        g_uploading = false;
    }).detach();
}

std::atomic<int64_t> g_cloud_time{0};  // the restore list offered Rustendo's copy, made at this time; 0: the local one

// Rustendo's copy, when it is newer than `local_time` (0: no local backup). Blocking.
bool cloud_backup(int64_t local_time, Backup& out) {
    if (!cloud_on()) return false;
    bool found = false;
    rustendo::CloudSave c;
    if (!rustendo::cloud_save_info(nextendo::kAcnhTitleId, found, c) || !found) return false;
    const size_t colon = c.info.find(':');
    out.time = colon == std::string::npos ? int64_t(c.modified) : std::atoll(c.info.substr(0, colon).c_str());
    if (out.time <= local_time) return false;
    out.id = uint64_t(out.time);
    out.custom = colon == std::string::npos ? std::vector<uint8_t>() : b64_decode(c.info.substr(colon + 1));
    return true;
}

uint32_t restore_cloud() {
    std::string bytes, err;
    if (!rustendo::cloud_save_get(nextendo::kAcnhTitleId, bytes, err)) {
        log("olsc: cannot download the Island Backup from Rustendo: %s", err.c_str());
        return kBadBackup;
    }
    const fs::path zip = temp_zip("download");
    {
        std::ofstream out(zip, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), std::streamsize(bytes.size()));
        if (!out) err = "cannot write " + utf8(zip);
    }
    bool changed = false;
    const bool ok = err.empty() && saves::import_save(utf8(zip), &err, &changed);  // backs up the current save first
    std::error_code ec;
    fs::remove(zip, ec);
    if (!ok) {
        log("olsc: cannot restore the Island Backup from Rustendo: %s", err.c_str());
        if (changed) ui::ui_must_quit();  // it failed half way: the game must not save over what is there
        return kBadBackup;
    }
    update_state([](State& st) { st.stamp = save_stamp(); });  // the restored save is the backup: nothing new
    log("olsc: restored the Island Backup from Rustendo");
    ui::ui_must_quit();
    return 0;
}

bool backup_due() {
    const State s = get_state();
    return s.setting == 1 && !g_transfer.load() && saves::has_save() && save_stamp() != s.stamp;
}

void backup_if_changed() {
    if (!backup_due()) return;
    std::thread([] {
        if (const uint32_t rc = transfer(make_backup)) log("olsc: automatic Island Backup failed (%#x)", rc);
        upload_async();
    }).detach();
}

void write_info(BackupInfo& info, const Backup& b) {
    info = {.id = b.id, .time = b.time};
    std::memcpy(info.custom, b.custom.data(), std::min(b.custom.size(), sizeof info.custom));
}

// ---- IPC ------------------------------------------------------------------------------------------------------

// Logs every olsc call (few per session): ACNH aborts on a failed result, so the log must say which call it was.
std::shared_ptr<Service> traced(std::shared_ptr<Service> s) {
    for (auto& [id, fn] : s->cmds) {
        fn = [name = s->name, id = id, inner = fn](IpcCtx& ctx) {
            const uint32_t rc = inner(ctx);
            log("olsc: %s cmd %u -> %#x", name.c_str(), id, rc);
            return rc;
        };
    }
    return s;
}

// An async object (IAsyncResult and its subclasses): `work` runs on its own thread.
struct Async {
    const char* name = "";
    std::atomic<uint32_t> result{~0u};
    std::shared_ptr<EventState> event = std::make_shared<EventState>();
    std::mutex m;
    std::condition_variable cv;
    bool done() const { return result.load() != ~0u; }
    // ACNH aborts on a "not done" result, so a result asked for early waits for the worker. The IPC lock is held
    // meanwhile, so the game stalls for the copy at worst.
    bool wait() {
        if (!done()) log("olsc: %s asked before it finished, waiting", name);
        std::unique_lock lk(m);
        return cv.wait_for(lk, std::chrono::seconds(kMaxWaitSeconds), [this] { return done(); });
    }
};

std::shared_ptr<Service> make_async(const char* name, std::shared_ptr<Async> a, std::function<uint32_t()> work) {
    auto s = std::make_shared<Service>(name);
    a->name = name;
    std::thread([a, work] {
        const uint32_t rc = work();
        {
            std::lock_guard lk(a->m);
            a->result = rc;
        }
        a->cv.notify_all();
        a->event->signaled = true;
        notify_all();
    }).detach();
    // cmd 3 is GetSystemEvent: ACNH calls it first and attaches the handle (AttachReadableHandleToSystemEvent).
    // 0-2 are not seen yet; Cancel / GetResult / HasDone is a guess, and the trace log shows which ACNH uses.
    s->cmds[3] = [a](IpcCtx& ctx) {
        auto e = std::make_shared<KEvent>();
        e->state = a->event;
        ctx.out_copy.push_back(handle_add(e));
        return 0u;
    };
    s->cmds[0] = [](IpcCtx&) { return 0u; };  // Cancel: the work runs to its end
    s->cmds[1] = [a](IpcCtx&) { return a->wait() ? a->result.load() : kNotDone; };  // GetResult
    s->cmds[2] = [a](IpcCtx& ctx) {  // HasDone
        ctx.push<uint8_t>(a->done());
        return 0u;
    };
    return s;
}

// Newness / info-cache refreshes: nothing to fetch for a local backup.
std::shared_ptr<Service> make_done_async() {
    return make_async("olsc:IAsyncResult", std::make_shared<Async>(), [] { return 0u; });
}

std::shared_ptr<Service> make_transfer_async(uint32_t (*work)()) {
    auto s = make_async("olsc:IAsyncTransferSaveDataBackup", std::make_shared<Async>(), [work] { return transfer(work); });
    s->cmds[100] = [](IpcCtx& ctx) {  // GetProgress: no progress reported
        for (int i = 0; i < 0x30 / 4; i++) ctx.push<uint32_t>(0);
        return 0u;
    };
    return s;
}

std::shared_ptr<Service> make_list_async() {
    auto a = std::make_shared<Async>();
    auto items = std::make_shared<std::vector<Backup>>();
    auto s = make_async("olsc:IAsyncListDownloadableSaveDataBackupInfo", a, [items] {
        Backup b, cloud;
        const bool local = current_backup(b);
        if (cloud_backup(local ? b.time : 0, cloud)) {
            g_cloud_time = cloud.time;
            items->push_back(cloud);
        } else {
            g_cloud_time = 0;
            if (local) items->push_back(b);
        }
        return 0u;
    });
    s->cmds[100] = [a, items](IpcCtx& ctx) {  // GetCount
        if (!a->wait()) return kNotDone;
        ctx.push<uint32_t>(uint32_t(items->size()));
        return 0u;
    };
    s->cmds[101] = [a, items](IpcCtx& ctx) {  // List(offset) -> infos
        if (!a->wait()) return kNotDone;
        const uint32_t from = ctx.arg<uint32_t>(0);
        const Buffer out = ctx.out_buf(0);
        uint32_t n = 0;
        for (size_t k = from; k < items->size() && (n + 1) * sizeof(BackupInfo) <= out.size; k++, n++)
            write_info(as<BackupInfo>(out.addr)[n], (*items)[k]);
        ctx.push<uint32_t>(n);
        return 0u;
    };
    return s;
}

std::shared_ptr<Service> make_olsc(const char* name) {
    auto s = std::make_shared<Service>(name);
    s->cmds[0] = [](IpcCtx&) {  // Initialize
        backup_if_changed();
        upload_async();  // one that failed last time
        return 0u;
    };
    s->cmds[10] = [](IpcCtx& ctx) {           // UpdateDataNewnessAsync
        ctx.push_object(traced(make_done_async()));
        return 0u;
    };
    s->cmds[13] = [](IpcCtx& ctx) {  // GetSaveDataBackupSetting(uid) -> u8: asked at the title screen
        backup_if_changed();
        ctx.push<uint8_t>(uint8_t(get_state().setting));
        return 0u;
    };
    s->cmds[14] = [](IpcCtx& ctx) {  // SetSaveDataBackupSettingEnabled(bool, uid)
        const int setting = ctx.arg<uint8_t>(0) ? 1 : 2;
        update_state([setting](State& st) { st.setting = setting; });
        return 0u;
    };
    s->cmds[15] = [](IpcCtx& ctx) {  // SetCustomData(uid, buffer)
        const Buffer in = ctx.in_buf(0);
        std::vector<uint8_t> bytes;
        if (in.addr) {
            const auto* p = reinterpret_cast<const uint8_t*>(in.addr);
            bytes.assign(p, p + std::min<uint64_t>(in.size, sizeof BackupInfo::custom));
        }
        const std::string b64 = b64_encode(bytes);
        update_state([&](State& st) { st.custom = b64; });
        return 0u;
    };
    s->cmds[16] = [](IpcCtx&) {  // DeleteSaveDataBackupSetting(uid)
        update_state([](State& st) { st.setting = 0; });
        return 0u;
    };
    s->cmds[18] = [](IpcCtx& ctx) {  // GetSaveDataBackupInfoCache(uid) -> info
        Backup b;
        if (!current_backup(b)) return kNoCache;
        const Buffer out = ctx.out_buf(0);
        if (out.addr && out.size >= sizeof(BackupInfo)) write_info(*as<BackupInfo>(out.addr), b);
        return 0u;
    };
    s->cmds[19] = [](IpcCtx& ctx) {  // UpdateSaveDataBackupInfoCacheAsync(uid)
        ctx.push_object(traced(make_done_async()));
        return 0u;
    };
    s->cmds[25] = [](IpcCtx& ctx) {  // ListDownloadableSaveDataBackupInfoAsync
        ctx.push_object(traced(make_list_async()));
        return 0u;
    };
    s->cmds[26] = [](IpcCtx& ctx) {  // DownloadSaveDataBackupAsync(uid, backup id): there is only one backup
        ctx.push_object(traced(make_transfer_async(+[] { return g_cloud_time ? restore_cloud() : restore(); })));
        return 0u;
    };
    s->cmds[27] = [](IpcCtx& ctx) {  // UploadSaveDataBackupAsync(uid)
        ctx.push_object(traced(make_transfer_async(+[] {
            const uint32_t rc = make_backup();
            upload_async();
            return rc;
        })));
        return 0u;
    };
    return s;
}

}  // namespace

// The window is closing, or the player chose Quit game: the Island Backup now, on this thread, if the save changed. A main.dat written in the last
// 3 s may be a save still in progress, which would make a torn backup: the next boot backs it up instead.
void olsc_backup_on_exit() {
    try {
        // an import or a restore changed the save: not the island the player was on
        if (ui::ui_quit_pending() || !backup_due()) return;
        const fs::path main = fs::u8path(saves::save_dir()) / "main.dat";
        std::error_code ec;
        const auto t = fs::last_write_time(main, ec);
        if (ui::ui_quit_pending()) return;  // one that started meanwhile: backup_due waits for it
        if (ec || fs::file_time_type::clock::now() - t < std::chrono::seconds(3)) return;
        if (const uint32_t rc = transfer(make_backup)) log("olsc: Island Backup at exit failed (%#x)", rc);
    } catch (...) {
    }
}

static ServiceRegistrar r_olsc_u("olsc:u", [] { return traced(make_olsc("olsc:u")); });

}  // namespace nx
