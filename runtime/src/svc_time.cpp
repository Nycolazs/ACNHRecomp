// time:u / time:a / time:s: clocks, time zone, and the shared memory the SDK reads the clocks from.
#include <atomic>
#include <ctime>

#include <nx/guest.h>

#include "game_clock.h"
#include "ipc.h"
#include "nextendo.h"
#include "types/calendar.h"
#include "types/clock.h"

namespace nx {

namespace {

// UUID of the steady clock source (any constant works; the SDK compares system clock time points against it).
constexpr uint64_t kSourceLo = 0x4E58525443524543ull, kSourceHi = 0x484144455354494Dull;

int64_t unix_now() { return game_clock_unix_seconds(); }
// The network clock: real UTC while Nextendo online is active (a console's is synced; the island services compare
// token times against it), else the game clock as before, so time travel offline is unchanged.
int64_t network_now() { return nextendo::online_services_active() ? game_clock_real_unix_seconds() : unix_now(); }

int64_t steady_seconds() { return int64_t(system_tick() / 19200000); }

// Portable UTC <-> calendar helpers (MSVC and bionic spell these differently).
void utc_tm(time_t t, std::tm& out) {
#if defined(_WIN32)
    gmtime_s(&out, &t);
#else
    gmtime_r(&t, &out);
#endif
}

int64_t utc_from_tm(std::tm& tm) {
#if defined(_WIN32)
    return int64_t(_mkgmtime(&tm));
#else
    return int64_t(timegm(&tm));
#endif
}

// Seconds west of UTC, like _get_timezone (so local = utc - offset).
long utc_offset_west() {
    time_t now = std::time(nullptr);
    std::tm lt{}, gt{};
#if defined(_WIN32)
    localtime_s(&lt, &now);
#else
    localtime_r(&now, &lt);
#endif
    utc_tm(now, gt);
    lt.tm_isdst = 0;
    return long(utc_from_tm(gt) - utc_from_tm(lt));
}

std::atomic<bool> g_time_shm_live{false};  // set on the game's thread, read from the settings screen

std::shared_ptr<KSharedMemory> time_shared_memory() {
    static std::shared_ptr<KSharedMemory> shm = [] {
        auto s = make_shared_memory("time", 0x1000);
        auto* shm = as<TimeSharedMemory>(s->host);
        for (auto& v : shm->steady.value) v = {0, kSourceLo, kSourceHi};

        for (auto* clock : {&shm->local, &shm->network})
            for (auto& v : clock->value)
                v = {(clock == &shm->network ? network_now() : unix_now()) - steady_seconds(), 0, kSourceLo, kSourceHi};
        g_time_shm_live = true;
        return s;
    }();
    return shm;
}

std::shared_ptr<Service> system_clock(bool network = false) {
    auto s = std::make_shared<Service>("ISystemClock");
    auto now = network ? network_now : unix_now;
    s->cmds[0] = [now](IpcCtx& c) { c.push<int64_t>(now()); return 0u; };  // GetCurrentTime
    s->cmds[2] = [now](IpcCtx& c) {                                         // GetSystemClockContext
        c.push<int64_t>(now() - steady_seconds());
        c.push<int64_t>(0);
        c.push<uint64_t>(kSourceLo);
        c.push<uint64_t>(kSourceHi);
        return 0u;
    };
    return s;
}

std::shared_ptr<Service> steady_clock() {
    auto s = std::make_shared<Service>("ISteadyClock");
    s->cmds[0] = [](IpcCtx& c) {  // GetCurrentTimePoint
        c.push<int64_t>(steady_seconds());
        c.push<uint64_t>(kSourceLo);
        c.push<uint64_t>(kSourceHi);
        return 0u;
    };
    return s;
}

// Calendar conversion in UTC (the host's local offset is applied as the "rule").
void push_calendar(IpcCtx& c, int64_t t) {
    long offset = utc_offset_west();
    time_t lt = time_t(t - offset);
    std::tm tm{};
    utc_tm(lt, tm);
    c.push(calendar_time(tm));
    c.push(CalendarAdditionalInfo{
        .day_of_week = tm.tm_wday,
        .day_of_year = tm.tm_yday,
        .time_zone = "UTC",
        .is_dst = 0,
        .utc_offset = int32_t(-offset),
    });
}

std::shared_ptr<Service> time_zone() {
    auto s = std::make_shared<Service>("ITimeZoneService");
    s->cmds[0] = [](IpcCtx& c) {  // GetDeviceLocationName
        char name[0x24] = "UTC";
        for (char ch : name) c.push<char>(ch);
        return 0u;
    };
    s->cmds[100] = [](IpcCtx& c) { push_calendar(c, c.arg<int64_t>(0)); return 0u; };  // ToCalendarTime (rule in buffer)
    s->cmds[101] = [](IpcCtx& c) { push_calendar(c, c.arg<int64_t>(0)); return 0u; };  // ToCalendarTimeWithMyRule
    s->cmds[201] = [](IpcCtx& c) {  // ToPosixTimeWithMyRule(CalendarTime) -> count, times in buffer
        const auto calendar = c.arg<CalendarTime>(0);
        std::tm tm{};
        tm.tm_year = calendar.year - 1900;
        tm.tm_mon = calendar.month - 1;
        tm.tm_mday = calendar.day;
        tm.tm_hour = calendar.hour;
        tm.tm_min = calendar.minute;
        tm.tm_sec = calendar.second;
        long offset = utc_offset_west();
        int64_t t = utc_from_tm(tm) + offset;
        Buffer out = c.out_buf(0);
        if (out.addr && out.size >= 8) st<int64_t>(out.addr, t);
        c.push<uint32_t>(1);
        return 0u;
    };
    return s;
}

void time_static(Service& s) {
    s.cmds[0] = [](IpcCtx& c) { c.push_object(system_clock()); return 0u; };  // GetStandardUserSystemClock
    s.cmds[1] = [](IpcCtx& c) { c.push_object(system_clock(true)); return 0u; };  // GetStandardNetworkSystemClock
    s.cmds[2] = [](IpcCtx& c) { c.push_object(steady_clock()); return 0u; };  // GetStandardSteadyClock
    s.cmds[3] = [](IpcCtx& c) { c.push_object(time_zone()); return 0u; };     // GetTimeZoneService
    s.cmds[4] = [](IpcCtx& c) { c.push_object(system_clock()); return 0u; };  // GetStandardLocalSystemClock
    s.cmds[5] = [](IpcCtx& c) { c.push_object(system_clock(true)); return 0u; };  // GetEphemeralNetworkSystemClock
    s.cmds[20] = [](IpcCtx& c) {                                              // GetSharedMemoryNativeHandle
        c.out_copy.push_back(handle_add(time_shared_memory()));
        return 0u;
    };
    s.cmds[100] = [](IpcCtx& c) { c.push<uint8_t>(0); return 0u; };  // IsStandardUserSystemClockAutomaticCorrectionEnabled
    s.cmds[300] = [](IpcCtx& c) { c.push<int64_t>(unix_now()); return 0u; };  // CalculateMonotonicSystemClockBaseTimePoint
}

ServiceRegistrar r_time_u("time:u", [] { auto s = std::make_shared<Service>("time:u"); time_static(*s); return s; });
ServiceRegistrar r_time_a("time:a", [] { auto s = std::make_shared<Service>("time:a"); time_static(*s); return s; });
ServiceRegistrar r_time_s("time:s", [] { auto s = std::make_shared<Service>("time:s"); time_static(*s); return s; });

}  // namespace

void nx_time_refresh_shared_clocks() {
    if (!g_time_shm_live) return;
    auto* shm = as<TimeSharedMemory>(time_shared_memory()->host);
    for (auto* clock : {&shm->local, &shm->network})
        for (auto& v : clock->value) v.offset = (clock == &shm->network ? network_now() : unix_now()) - steady_seconds();
}

}  // namespace nx
