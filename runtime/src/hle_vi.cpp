// nn::vi (display/layers) and nv:: (graphics driver setup) at the API level. The layer is the platform's window
// (Win32 window / Android surface); its handle is the "native window" the game hands to vkCreateViSurfaceNN, which
// the Vulkan bridge turns into the platform's surface.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

#include <nx/runtime.h>

#include "kernel.h"
#include "platform.h"
#include "vblank_rate.h"

namespace nx {

// NX_DISPLAY_HZ=<hz> (30..360; study fps-unlock-1710): the host vsync event and the present unit run at <hz> instead of
// 60. Experimental: Wonder's logic steps one 1/60 s unit per present interval, so above 60 the game runs fast.
uint64_t display_period_ns() {
    static const uint64_t p = [] {
        const char* e = std::getenv("NX_DISPLAY_HZ");
        int hz = e ? std::atoi(e) : 0;
        if (hz < 30 || hz > 360) return uint64_t(16'666'667);
        log("vi: display at %d Hz (NX_DISPLAY_HZ)", hz);
        return uint64_t(1'000'000'000ull / uint64_t(hz));
    }();
    return p;
}

// The real display's vblanks (plat::wait_vblank), when it refreshes at 60 Hz or a multiple of it (120, 240: every 2nd,
// 4th one is a 60 Hz tick). A timed 60 Hz tick drifts against the display's own (59.94 / 60.02 Hz panels): every so
// often a frame lands on the other side of a vblank and shows for 3 vblanks, the next for 1, a hitch felt in motion
// although the count stays at 30 fps. With them, the vsync event fires on the display's ticks, the present pacing
// uses their period, and each present is held until the vblank before its own (vblank_hold). Measured at the start, and
// again only when the window's display changes or its vblanks stop, with the timed tick until the new rate is known.
// NX_REAL_VSYNC=0: the timed tick, as before.
std::atomic<uint64_t> g_vblanks{0};       // real vblanks seen
std::atomic<int> g_per_tick{0};           // real vblanks per 60 Hz tick; 0: none (timed)
std::atomic<uint64_t> g_tick_period{0};   // the measured 60 Hz tick, ns
std::atomic<int> g_present_interval{2};   // the window's present interval, in ticks (nvn_queue.cpp)
std::mutex g_vb_lock;
std::condition_variable g_vb_cv;

uint64_t tick_period_ns() {
    uint64_t p = g_tick_period.load(std::memory_order_relaxed);
    return p ? p : display_period_ns();
}

void set_present_interval(int interval) { g_present_interval.store(interval, std::memory_order_relaxed); }

// Called right before an image is queued for display: it waits until the vblank before the one this image is due at
// (the previous image's + interval ticks), so it shows exactly there; a late image shows at the next vblank.
void vblank_hold() {
    const int k = g_per_tick.load(std::memory_order_relaxed), interval = g_present_interval.load(std::memory_order_relaxed);
    if (!k || interval <= 0) return;
    static uint64_t last = 0;
    const uint64_t seen = g_vblanks.load(std::memory_order_acquire);
    uint64_t due = last + uint64_t(interval) * uint64_t(k);
    if (!last || due <= seen) due = seen + 1;
    if (due - 1 > seen) {
        std::unique_lock lk(g_vb_lock);
        g_vb_cv.wait_for(lk, std::chrono::milliseconds(100), [&] {
            return g_vblanks.load(std::memory_order_acquire) >= due - 1 || !g_per_tick.load(std::memory_order_relaxed);
        });
    }
    // Its due vblank, unless the wait ended before it: the next frame is then counted from the vblank this one shows
    // at. Counted from its due one, each frame fell further behind and waited the whole 100 ms.
    last = std::min(due, g_vblanks.load(std::memory_order_acquire) + 1);
}

namespace {

constexpr uint64_t kFakeDisplay = kKernelBase - 0x1000;  // opaque pointers, never dereferenced by the game
constexpr uint64_t kFakeLayer = kKernelBase - 0x2000;

void ok(CPU& c) { c.x[0] = 0; }

void OpenDefaultDisplay(CPU& c) {
    st<uint64_t>(c.x[0], kFakeDisplay);
    c.x[0] = 0;
}

void CreateLayer(CPU& c) {
    void* w = plat::create_window();
    log("vi: layer created -> native window %p", w);
    plat::release_window(w);
    st<uint64_t>(c.x[0], kFakeLayer);
    c.x[0] = 0;
}

void GetNativeWindow(CPU& c) {  // (void** out, Layer*)
    st<uint64_t>(c.x[0], uint64_t(plat::create_window()));
    c.x[0] = 0;
}

void nv_noop(CPU&) {}

// The display's vsync: a kernel event a host thread signals every 1/60 s. The game gets it as an nn::os
// SystemEvent (AttachSystemEvent with our read/write handles, auto clear: each wait consumes one vsync).
std::shared_ptr<EventState> g_vsync = std::make_shared<EventState>();

void signal_vsync() {
    g_vsync->signaled = true;
    notify_all();
}

// The display's vblanks as measured at the start (vblank 0: none to tick on, then never asked for again).
struct Vblanks {
    uint64_t vblank = 0;      // the time of the last one
    double period = 0;        // ns
    int per_tick = 0;         // 0: not a multiple of 60 Hz, or not known
    uint64_t generation = 0;  // plat::display_generation() they were measured at
};

Vblanks first_vblanks() {
    Vblanks v;
    if (std::getenv("NX_DISPLAY_HZ")) return v;
    if (const char* e = std::getenv("NX_REAL_VSYNC"); e && e[0] == '0') return v;
    v.generation = plat::display_generation();
    uint64_t t0 = plat::wait_vblank(), t = t0;
    if (!t0) return v;
    for (int i = 0; i < 30; i++)
        if (!(t = plat::wait_vblank())) return v;
    v.vblank = t;
    v.period = double(t - t0) / 30.0;
    v.per_tick = vblanks_per_tick(v.period);
    if (v.per_tick)
        log("vi: vsync from the display's vblanks (%.2f Hz, %d per 60 Hz tick)", 1e9 / v.period, v.per_tick);
    else
        log("vi: the display refreshes at %.2f Hz, not a multiple of 60: timed vsync", 1e9 / v.period);
    return v;
}

// On a thread of its own while the timed tick goes on: the vblanks of the display the window is on now, for up to 10 s
// (vblank 0: still not known). `before`: as last measured.
Vblanks vblanks_again(Vblanks before) {
    Vblanks v;
    v.generation = plat::display_generation();
    VblankMeasure measure(plat::display_refresh_hz(), before.period);
    uint64_t until = plat::monotonic_ns() + 10'000'000'000, prev = 0;
    for (;;) {
        const uint64_t t = plat::wait_vblank();
        if (!t || t > until) break;
        if (t - prev < 300'000) plat::sleep_ns(1'000'000);  // a display that is off may not wait at all
        prev = t;
        if (const uint64_t now = plat::display_generation(); now != v.generation) {
            v.generation = now;
            measure = VblankMeasure(plat::display_refresh_hz(), before.period);
            until = t + 10'000'000'000;
        } else if (measure.vblank(t)) {
            v.vblank = t, v.period = measure.period(), v.per_tick = vblanks_per_tick(v.period);
            break;
        }
    }
    if (v.per_tick)
        log("vi: vsync from the display's vblanks (%.2f Hz now, %d per 60 Hz tick)", 1e9 / v.period, v.per_tick);
    else if (v.vblank)
        log("vi: the display refreshes at %.2f Hz now, not a multiple of 60: timed vsync", 1e9 / v.period);
    else
        log("vi: no steady vblanks yet (%.2f Hz measured, %d Hz reported): timed vsync, measured again later",
            measure.period() > 0 ? 1e9 / measure.period() : 0.0, plat::display_refresh_hz());
    return v;
}

// Drives the vsync event from the display's vblanks, until they stop or the window's display changes.
void vblank_vsync(const Vblanks& v) {
    VblankTicks ticks(v.period, v.per_tick, v.vblank);
    g_tick_period = ticks.tick_period();
    g_per_tick = v.per_tick;
    const char* why = "the display's vblanks stopped";
    for (;;) {
        uint64_t now = plat::wait_vblank();
        if (!now) break;
        if (plat::display_generation() != v.generation) {
            why = "the window's display changed";
            break;
        }
        const bool tick = ticks.vblank(now);
        {
            std::lock_guard lk(g_vb_lock);
            g_vblanks.fetch_add(1, std::memory_order_release);
        }
        g_vb_cv.notify_all();
        if (!tick) continue;
        g_tick_period.store(ticks.tick_period(), std::memory_order_relaxed);
        signal_vsync();
    }
    {
        std::lock_guard lk(g_vb_lock);
        g_per_tick = 0;
    }
    g_vb_cv.notify_all();
    g_tick_period = 0;
    log("vi: %s: timed vsync", why);
}

void vsync_thread() {
    plat::set_thread_name("vsync");
    Vblanks v = first_vblanks();
    const bool vblanks = v.vblank != 0;
    bool known = true;  // v is about the display the window is on now
    for (;;) {
        if (v.per_tick) vblank_vsync(v), known = false;
        // The timed tick, until the display has vblanks to tick on again: they are measured when it changes, and while
        // they are not known, after 2 s, 4 s, ... up to 512 s.
        constexpr uint64_t kFirstWait = 2'000'000'000, kLastWait = 512'000'000'000;
        std::thread measuring;
        std::atomic<bool> measured{false};
        Vblanks found;
        uint64_t next = plat::monotonic_ns(), again = next, wait = kFirstWait;
        for (;;) {
            next += display_period_ns();
            const uint64_t now = plat::monotonic_ns();
            if (int64_t d = int64_t(next - now); d > 0) plat::sleep_ns(d);
            signal_vsync();
            if (!vblanks) continue;
            if (measuring.joinable()) {
                if (!measured) continue;
                measuring.join();
                known = found.vblank != 0;
                if (known) {
                    v = found;
                    if (v.per_tick) break;
                } else {
                    v.generation = found.generation;
                    again = now + wait, wait = std::min(wait * 2, kLastWait);
                }
            } else if (plat::display_generation() != v.generation) {
                v.generation = plat::display_generation();
                known = false, again = now, wait = kFirstWait;
            }
            if (!known && now >= again) {
                measured = false;
                measuring = std::thread([&] {
                    plat::set_thread_name("vblanks");
                    found = vblanks_again(v);
                    measured = true;
                });
            }
        }
    }
}

void GetDisplayVsyncEvent(CPU& c) {  // (os::SystemEventType*, Display*)
    auto r = std::make_shared<KEvent>(), w = std::make_shared<KEvent>();
    r->state = w->state = g_vsync;
    uint32_t hr = handle_add(r), hw = handle_add(w);
    uint64_t attach = find_symbol("_ZN2nn2os17AttachSystemEventEPNS0_15SystemEventTypeEjbjbNS0_14EventClearModeE");
    uint64_t saved[8];
    for (int k = 0; k < 8; k++) saved[k] = c.x[k];
    c.x[1] = hr, c.x[2] = 1, c.x[3] = hw, c.x[4] = 1, c.x[5] = 1;  // x0: the SystemEventType; 1: AutoClear
    call(c, attach);
    for (int k = 0; k < 8; k++) c.x[k] = saved[k];
    static std::once_flag once;
    std::call_once(once, [] { std::thread(vsync_thread).detach(); });
    c.x[0] = 0;
}

}  // namespace

NX_HLE("_ZN2nn2vi10InitializeEv", ok);
NX_HLE("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", OpenDefaultDisplay);
NX_HLE("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", CreateLayer);
NX_HLE("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", GetNativeWindow);
NX_HLE("_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", GetDisplayVsyncEvent);
NX_HLE("_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nv_noop);
NX_HLE("_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nv_noop);
NX_HLE("_ZN2nv18InitializeGraphicsEPvm", nv_noop);

}  // namespace nx
