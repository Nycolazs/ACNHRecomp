#include <cstdlib>
// Android host (NativeActivity): memory (mmap at fixed addresses), pthreads, the app's window (ANativeWindow),
// game controllers + touch, AAudio, the Vulkan loader and android surface, a signal crash handler and
// android_main. Game data lives in the app's external files dir (see docs/ANDROID.md):
//   <files>/analysis/{main,sdk}.bin   module images (tools/nso2bin.py)
//   <files>/extract/romfs/...         the RomFS
//   <files>/user/...                  saves
//   <files>/config.txt                optional: resolution=WxH
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include <nx/game.h>
#include <nx/runtime.h>

#include "kernel.h"
#include "platform.h"
#include "platform_android.h"
#include "config.h"
#include "touch_layout.h"
#include "ui/ui.h"

// Android input: game controllers and touch (split from platform_android.cpp).
namespace nx::plat {

// ---- input: game controllers + touch --------------------------------------------------------------------------
// Touch, a drawn layout (touch_layout.cpp): its buttons and right stick first; then the left half is the virtual stick
// (relative to where the finger went down), and the rest the game's own touch screen (ACNH), which a tap on the stick's
// half reaches too. Without a drawn layout: left half = virtual stick; right half = four buttons in a diamond around
// the thumb (Y attack up-left, X special up-right, B dash down-left, A interact down-right), top corners L / R, top
// centre +.

namespace {
std::mutex g_in;
PadState g_pad_buttons;  // controller state
struct Touch {
    int32_t id;
    float x0, y0, x, y;
    bool left;        // the stick
    uint64_t button;  // a drawn button, kTouchRightStick: the right stick
    bool run = false;      // the stick: holding the run button (read_pad)
    uint64_t past_ns = 0;  // the stick: when it went past the run distance, 0 while inside it
    float reach = 1;       // the right stick: a full push (pixels)
    bool screen = false;   // the game's touch screen
    uint64_t down_ns = 0;  // when it went down, and how far from there it has been (pixels)
    float moved = 0;
};
std::vector<Touch> g_touches;
float g_w = 1, g_h = 1;
bool g_gamepad = false;  // the last input came from a controller: the drawn touch controls hide
bool g_pad_connected = false;  // a controller is connected (platform_android.cpp polls the system's input devices)
std::string g_pad_name, g_pad_kind;  // the first one's (controller_name, controller_kind)
std::atomic<uint64_t> g_ui_taps{0};     // ui_taps
std::atomic<bool> g_ui_finger{false};  // ui_finger_down

// The button the on-screen stick holds to run (read_pad): Wonder's Y (dash), ACNH's B.
uint64_t run_button() {
    static const uint64_t run = std::strcmp(nx::game::kInfo.id, "acnh") == 0 ? kB : kY;
    return run;
}

// Settings > Controls > Confirm / cancel buttons (input.layout), as on the other hosts (platform_sdl.cpp): "console"
// keeps the game's A on the right face button, "xbox" puts it on the bottom one. Read again when the config changes.
bool xbox_layout() {
    static uint64_t gen = ~0ull;
    static bool xbox = false;
    if (uint64_t g = config_generation(); g != gen) {
        gen = g;
        xbox = config_get("input.layout", "console") == "xbox";
    }
    return xbox;
}

// Settings > Controls > Swap X and Y (input.swap_xy). Android names the face buttons by position as Xbox labels them,
// BUTTON_X the left one and BUTTON_Y the top one, but that holds only where the system has a key layout for the
// controller or its driver reports them the Xbox way. Linux's own codes call the top button BTN_X (BTN_NORTH) and the
// left one BTN_Y (BTN_WEST), and Android's generic key layout turns those into BUTTON_X and BUTTON_Y: on a controller
// whose driver follows them and that Android has no layout for, X and Y arrive swapped while A and B are right
// (Discord, 0.10.0). Which controllers do differs between phones and Android versions, so the player chooses; the
// desktop hosts have SDL's controller database for this.
bool swap_xy() {
    static uint64_t gen = ~0ull;
    static bool swap = false;
    if (uint64_t g = config_generation(); g != gen) {
        gen = g;
        swap = config_get_bool("input.swap_xy", false);
    }
    return swap;
}

uint64_t key_to_button(int32_t k) {
    switch (k) {
        // Android names the face buttons by position, as Xbox labels them: BUTTON_A is the bottom one, BUTTON_B the
        // right one. Console layout: bottom = Nintendo B, right = Nintendo A; Xbox layout: the other way round.
        // BUTTON_X (left) is Nintendo Y and BUTTON_Y (top) Nintendo X with either layout, as on the desktop
        // (platform_sdl.cpp: the Xbox layout moves A and B only); swap_xy above for controllers that say otherwise.
        case AKEYCODE_BUTTON_A: return xbox_layout() ? kA : kB;
        case AKEYCODE_BUTTON_B: return xbox_layout() ? kB : kA;
        case AKEYCODE_BUTTON_X: return swap_xy() ? kX : kY;
        case AKEYCODE_BUTTON_Y: return swap_xy() ? kY : kX;
        case AKEYCODE_BUTTON_L1: return kL;
        case AKEYCODE_BUTTON_R1: return kR;
        case AKEYCODE_BUTTON_L2: return kZL;
        case AKEYCODE_BUTTON_R2: return kZR;
        case AKEYCODE_BUTTON_START: return kPlus;
        case AKEYCODE_BUTTON_SELECT: return kMinus;
        case AKEYCODE_BUTTON_THUMBL: return kStickL;
        case AKEYCODE_BUTTON_THUMBR: return kStickR;
        case AKEYCODE_DPAD_LEFT: return kLeft;
        case AKEYCODE_DPAD_UP: return kUp;
        case AKEYCODE_DPAD_RIGHT: return kRight;
        case AKEYCODE_DPAD_DOWN: return kDown;
        case AKEYCODE_BACK: return kMinus;
        default: return 0;
    }
}

// The game's touch screen has one finger at a time, as the PC's has one mouse: a second one there does nothing.
bool screen_held() {
    return std::any_of(g_touches.begin(), g_touches.end(), [](const Touch& t) { return t.screen; });
}

// A drag has been 0.05 screen heights (3 mm on a phone) or more from where it went down, also if it came back: a swipe
// that ends on a menu item is no tap. A finger that only rests, however long, is none (typing with two thumbs).
bool is_drag(const Touch& t) {
    constexpr float kDrag = 0.05f;
    return t.moved > kDrag * g_h;
}

void touch_screen_move(const Touch& t) { finger_move(t.x / g_w, t.y / g_h, is_drag(t)); }

// Touches whose end was not seen: the game's screen drops its own. Taps that ended still reach it.
void clear_touches() {
    for (const Touch& t : g_touches)
        if (t.screen) finger_cancel();
    g_touches.clear();
}

// Nothing more from the touches until new ones (the settings opened, the controls went off, the app lost the focus): not
// even what the game has not seen yet. Under g_in, then g_touch_lock (hle_hid.cpp).
void drop_touches() {
    g_touches.clear();
    fingers_clear();
}

// A finger lifted from the stick that was a tap, down a moment and still, so the stick was not pushed: it taps the
// game's screen where it went down. The keys of the game's keyboard and menu items in the stick's half answer so, in
// the order the fingers lift, also while another one rests on the game's screen (finger_tap); during its drag (is_drag)
// they do not. In the world a tap does nothing; while a message waits for its next page (the ▼) it turns the page, as
// A does.
void stick_tap(const Touch& t) {
    constexpr uint64_t kTapNs = 300'000'000;
    constexpr float kStill = 0.02f;  // screen heights: a sixth of the stick's way, about Android's own touch slop
    if (!t.left || t.moved > kStill * g_h || monotonic_ns() - t.down_ns > kTapNs) return;
    const float x = t.x0 / g_w, y = t.y0 / g_h;
    if (touch_screen_at(x, y, g_w / g_h)) finger_tap(x, y);
}

uint64_t touch_button(float x, float y) {
    float nx_ = x / g_w, ny = y / g_h;
    if (ny < 0.2f) return nx_ < 0.6f ? (nx_ < 0.45f ? kL : kPlus) : (nx_ > 0.85f ? kR : kZR);
    bool up = ny < 0.6f, right = nx_ > 0.8f;
    if (up) return right ? kX : kY;
    return right ? kA : kB;
}

}  // namespace

int32_t on_input(android_app*, AInputEvent* e) {
    std::lock_guard lk(g_in);
    int32_t type = AInputEvent_getType(e);
    int32_t src = AInputEvent_getSource(e);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        // The layout changed (the settings screen) while A or B was held: its release now names the other button.
        static bool layout_was = xbox_layout(), swap_was = swap_xy();
        if (xbox_layout() != layout_was) layout_was = !layout_was, g_pad_buttons.buttons &= ~(kA | kB);
        if (swap_xy() != swap_was) swap_was = !swap_was, g_pad_buttons.buttons &= ~(kX | kY);
        uint64_t b = key_to_button(AKeyEvent_getKeyCode(e));
        if (!b) return 0;
        g_gamepad = true;
        rumble_device(AInputEvent_getDeviceId(e));
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN)
            g_pad_buttons.buttons |= b;
        else if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP)
            g_pad_buttons.buttons &= ~b;
        return 1;
    }
    if (type != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) {
        g_gamepad = true;
        rumble_device(AInputEvent_getDeviceId(e));
        auto axis = [&](int32_t a) {
            float v = AMotionEvent_getAxisValue(e, a, 0);
            return std::fabs(v) < 0.15f ? 0 : int32_t(std::clamp(v, -1.f, 1.f) * kStickMax);
        };
        g_pad_buttons.lx = axis(AMOTION_EVENT_AXIS_X);
        g_pad_buttons.ly = -axis(AMOTION_EVENT_AXIS_Y);
        g_pad_buttons.rx = axis(AMOTION_EVENT_AXIS_Z);
        g_pad_buttons.ry = -axis(AMOTION_EVENT_AXIS_RZ);
        float hx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0);
        float hy = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0);
        g_pad_buttons.buttons &= ~(kLeft | kRight | kUp | kDown | kZL | kZR);
        if (hx < -0.5f) g_pad_buttons.buttons |= kLeft;
        if (hx > 0.5f) g_pad_buttons.buttons |= kRight;
        if (hy < -0.5f) g_pad_buttons.buttons |= kUp;
        if (hy > 0.5f) g_pad_buttons.buttons |= kDown;
        if (AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_LTRIGGER, 0) > 0.4f ||
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_BRAKE, 0) > 0.4f)
            g_pad_buttons.buttons |= kZL;
        if (AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RTRIGGER, 0) > 0.4f ||
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_GAS, 0) > 0.4f)
            g_pad_buttons.buttons |= kZR;
        return 1;
    }
    if ((src & AINPUT_SOURCE_TOUCHSCREEN) != AINPUT_SOURCE_TOUCHSCREEN) return 0;
    {  // The settings screen, while open, takes the first finger as its mouse (whatever the on-screen controls).
        int32_t kind0 = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
        bool up = kind0 == AMOTION_EVENT_ACTION_UP || kind0 == AMOTION_EVENT_ACTION_CANCEL;
        if (nx::ui::ui_touch(AMotionEvent_getX(e, 0), AMotionEvent_getY(e, 0), !up)) {
            drop_touches();
            if (up) g_ui_taps.fetch_add(1, std::memory_order_relaxed);
            g_ui_finger.store(!up, std::memory_order_relaxed);
            return 1;
        }
    }
    if (!touch_enabled()) {  // NX_TOUCH_SHOW=0, or turned off in the settings
        drop_touches();
        return 0;
    }
    int32_t action = AMotionEvent_getAction(e);
    int32_t kind = action & AMOTION_EVENT_ACTION_MASK;
    size_t index = size_t((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    if (ANativeWindow* w = android_window()) {
        g_w = float(ANativeWindow_getWidth(w));
        g_h = float(ANativeWindow_getHeight(w));
    }
    if (kind == AMOTION_EVENT_ACTION_DOWN || kind == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        float x = AMotionEvent_getX(e, index), y = AMotionEvent_getY(e, index);
        g_gamepad = false;
        rumble_device(-1);
        // The first finger of a gesture: no other is down. A touch left from one whose end was not seen here (the
        // controls turned off meanwhile) would otherwise keep its button held, or share the new finger's id.
        if (kind == AMOTION_EVENT_ACTION_DOWN) clear_touches();
        size_t drawn = 0;
        const TouchButton* layout = touch_buttons(drawn, g_w / g_h);
        if (drawn) {  // a drawn layout (touch_layout.cpp): its buttons first, the rest of the left half is the stick
            Touch t{AMotionEvent_getPointerId(e, index), x, y, x, y, false, touch_hit(x / g_w, y / g_h, g_w / g_h)};
            t.down_ns = monotonic_ns();
            const TouchZone zone = t.button ? TouchZone::None : touch_zone(x / g_w, y / g_h, g_w / g_h);
            t.left = zone == TouchZone::Stick;
            // Not one that starts on a bar beside the picture: it would keep the others from the game's screen.
            t.screen = zone == TouchZone::Screen && !screen_held() && finger_down(x / g_w, y / g_h);
            if (t.button == kTouchRightStick) t.reach = std::max(1.0f, layout[drawn - 1].r * g_h);  // the last one
            if (t.button || t.left || t.screen) g_touches.push_back(t);
        } else {
            bool left = x < g_w * 0.5f;
            g_touches.push_back({AMotionEvent_getPointerId(e, index), x, y, x, y, left, left ? 0 : touch_button(x, y)});
        }
    } else if (kind == AMOTION_EVENT_ACTION_UP || kind == AMOTION_EVENT_ACTION_POINTER_UP ||
               kind == AMOTION_EVENT_ACTION_CANCEL) {
        int32_t id = AMotionEvent_getPointerId(e, index);
        // Cancelled: the system took the gesture (a swipe from the edge) or, from Android 13 on, one finger of it (a
        // palm: MotionEvent.FLAG_CANCELED, not in the NDK's headers).
        constexpr int32_t kFlagCanceled = 0x20;
        const bool cancelled = kind == AMOTION_EVENT_ACTION_CANCEL || (AMotionEvent_getFlags(e) & kFlagCanceled);
        auto it = std::find_if(g_touches.begin(), g_touches.end(), [&](const Touch& t) { return t.id == id; });
        if (it != g_touches.end()) {
            Touch t = *it;
            g_touches.erase(it);
            t.x = AMotionEvent_getX(e, index);
            t.y = AMotionEvent_getY(e, index);
            t.moved = std::max(t.moved, std::hypot(t.x - t.x0, t.y - t.y0));
            if (t.screen && cancelled) finger_cancel();
            else if (t.screen) touch_screen_move(t), finger_up();
            else if (!cancelled) stick_tap(t);
        }
        if (kind == AMOTION_EVENT_ACTION_UP || kind == AMOTION_EVENT_ACTION_CANCEL) clear_touches();
    } else if (kind == AMOTION_EVENT_ACTION_MOVE) {
        for (size_t k = 0; k < AMotionEvent_getPointerCount(e); k++) {
            int32_t id = AMotionEvent_getPointerId(e, k);
            for (auto& t : g_touches)
                if (t.id == id) {
                    t.x = AMotionEvent_getX(e, k);
                    t.y = AMotionEvent_getY(e, k);
                    t.moved = std::max(t.moved, std::hypot(t.x - t.x0, t.y - t.y0));
                    if (t.screen) touch_screen_move(t);
                }
        }
    }
    return 1;
}

uint64_t ui_taps() { return g_ui_taps.load(std::memory_order_relaxed); }
bool ui_finger_down() { return g_ui_finger.load(std::memory_order_relaxed); }

bool headless() {  // NX_HEADLESS (platform.h)
    static const bool on = std::getenv("NX_HEADLESS") != nullptr;
    return on;
}

bool read_player_pad(int, PadState&) { return false; }  // player 1 only on this host

void read_pad(PadState& p) {
    std::lock_guard lk(g_in);
    p.buttons |= g_pad_buttons.buttons;
    if (g_pad_buttons.lx || g_pad_buttons.ly) {
        p.lx = g_pad_buttons.lx;
        p.ly = g_pad_buttons.ly;
    }
    p.rx = g_pad_buttons.rx;
    p.ry = g_pad_buttons.ry;
    float radius = std::max(1.f, g_h * 0.12f);
    size_t drawn = 0;
    touch_buttons(drawn, g_w / g_h);
    // A drawn layout's stick pushed past its ring also holds the run button (Wonder: Y, dash; ACNH: B, run), so running
    // needs no second thumb on the right side. In ACNH's menus B is also Cancel, and in its software keyboard Delete:
    // the stick pushed to its edge there (0.9 of the ring before, which any full push reached) backed out of menus and
    // deleted the name being typed, a letter each time the thumb crossed that line (Discord, 0.8 and 0.9). So it runs
    // only past the ring (kRunOn) and after a moment there (kRunDelayNs): a push across a menu or the keyboard is
    // over before that. It stops back inside the ring (kRunOff), not at the same line, so a thumb resting near it does
    // not press B again and again. Never while the game says its text entry is open (2.0.7: games/acnh/v2_0_7.cpp);
    // input.touch_run = 0 (Settings > Controls) turns it off.
    constexpr float kRunOn = 1.3f, kRunOff = 1.1f;
    constexpr uint64_t kRunDelayNs = 250'000'000;
    const uint64_t run = run_button();
    const bool can_run = drawn && config_get_bool("input.touch_run", true) &&
                         !(keyboard_state_known() && keyboard_typing());
    const uint64_t now = monotonic_ns();
    for (auto& t : g_touches) {
        if (t.left) {
            float dx = (t.x - t.x0) / radius, dy = (t.y - t.y0) / radius;
            p.lx = int32_t(std::clamp(dx, -1.f, 1.f) * kStickMax);
            p.ly = int32_t(std::clamp(-dy, -1.f, 1.f) * kStickMax);
            const float d = std::hypot(dx, dy);
            if (!can_run || (t.run ? d < kRunOff : d <= kRunOn)) {
                t.run = false;
                t.past_ns = 0;
            } else if (!t.run) {
                if (!t.past_ns) t.past_ns = now;
                t.run = now - t.past_ns >= kRunDelayNs;
            }
            if (t.run) p.buttons |= run;
        } else if (t.button == kTouchRightStick) {  // from where it went down, as the stick
            p.rx = int32_t(std::clamp((t.x - t.x0) / t.reach, -1.f, 1.f) * kStickMax);
            p.ry = int32_t(std::clamp((t.y0 - t.y) / t.reach, -1.f, 1.f) * kStickMax);
        } else {
            p.buttons |= t.button;
        }
    }
    input_script(p);  // NX_INPUT_SCRIPT (config.txt): scripted runs on the phone, as on the Mac
    // The gear opens and closes the settings screen; it is not a pad button.
    static bool gear_held = false;
    bool gear = p.buttons & kSettingsButton;
    if (gear && !gear_held) nx::ui::ui_toggle();
    gear_held = gear;
    p.buttons &= ~kSettingsButton;
    // The settings screen takes the controller while it is open (and watches for its Minus + Plus combo).
    bool ui = nx::ui::ui_pad(p.buttons, p.lx, p.ly);
    p.buttons = nx::ui::ui_filter_game_buttons(p.buttons, ui);
    // A finger may be down with no event to come: the settings opened with the controller, or it rests.
    if (ui) p = PadState{}, drop_touches();
}

// Their ends may go elsewhere or nowhere: held, they would stay so when the player comes back.
void input_lost() {
    std::lock_guard lk(g_in);
    drop_touches();
    g_pad_buttons = PadState{};  // its sticks too
}

namespace {
// What kind of controller, for the button icons and the settings screen's hints (controller_kind): by its maker's USB
// id, else by its name; "generic" for the rest, which glyphs.cpp shows with Xbox icons, as on the desktop.
std::string kind_of(const GamepadInfo& pad) {
    switch (pad.vendor) {
        case 0x045e: return "xbox";         // Microsoft
        case 0x054c: return "playstation";  // Sony
        case 0x057e: return "switch";       // Nintendo
    }
    std::string n = pad.name;
    for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    auto has = [&](const char* w) { return n.find(w) != std::string::npos; };
    if (has("xbox")) return "xbox";
    if (has("dualsense") || has("dualshock") || has("playstation") || has("ps4") || has("ps5") ||
        n == "wireless controller")
        return "playstation";
    if (has("pro controller") || has("joy-con") || has("nintendo") || has("switch")) return "switch";
    return "generic";
}

}  // namespace

// The controllers connected: one hides the touch controls at once (as on its first input); none brings them back.
void set_gamepads(std::vector<GamepadInfo> pads) {
    std::lock_guard lk(g_in);
    static std::string seen;  // the controllers logged last: each change once
    std::string ids;
    for (const GamepadInfo& p : pads)
        ids += std::to_string(p.id) + ":" + std::to_string(p.vendor) + ":" + std::to_string(p.product) + ":" + p.name + ";";
    if (ids != seen) {
        seen = ids;
        for (const GamepadInfo& p : pads)
            nx::log("input: controller \"%s\" (%04x:%04x, device %d, %s)", p.name.c_str(), p.vendor & 0xffff,
                    p.product & 0xffff, p.id, kind_of(p).c_str());
    }
    g_pad_name = pads.empty() ? std::string() : pads[0].name.empty() ? std::string("Controller") : pads[0].name;
    g_pad_kind = pads.empty() ? std::string() : kind_of(pads[0]);
    const bool connected = !pads.empty();
    if (connected == g_pad_connected) return;
    g_pad_connected = connected;
    g_gamepad = connected;
    nx::log("input: a controller %s: touch controls %s", connected ? "connected" : "disconnected",
            connected ? "hidden" : "shown");
}

std::string controller_name() {
    std::lock_guard lk(g_in);
    return g_pad_name;
}

std::string controller_kind() {
    std::lock_guard lk(g_in);
    return g_pad_kind;
}

// The drawn layout's buttons (brighter while pressed) and the stick under the thumb; nothing while a controller is
// in use or for games without a drawn layout.
size_t touch_overlay(OverlayShape* out, size_t max) {
    size_t n = 0, k = 0;
    std::lock_guard lk(g_in);
    if (ANativeWindow* w = android_window()) {  // the layout fits the screen's shape (touch_layout.cpp)
        g_w = float(ANativeWindow_getWidth(w));
        g_h = float(ANativeWindow_getHeight(w));
    }
    const TouchButton* b = touch_buttons(n, g_w / g_h);
    if (!n) return 0;
    if (g_gamepad || !touch_enabled()) return 0;
    const float shade = touch_opacity_scale();
    const Touch* stick = nullptr;
    const Touch* rstick = nullptr;
    uint64_t held = 0;
    for (const auto& t : g_touches) {
        if (t.left) stick = &t;
        if (t.button == kTouchRightStick) rstick = &t;
        held |= t.button | (t.run ? run_button() : 0);
    }
    // A button's letters ("A", "ZR", "+") in the glyphs present.frag draws: "ABXYRLZ+-"; nothing for the d-pad and gear.
    auto label_code = [](const char* t) {
        static const char kGlyphs[] = "ABXYRLZ+-";
        uint32_t code = 0;
        for (int c = 0; c < 2 && t[c]; c++) {
            const char* at = std::strchr(kGlyphs, t[c]);
            if (!at) return 0u;  // a letter there is no glyph for: none rather than half a label
            code |= uint32_t(at - kGlyphs + 1) << (8 * c);
        }
        return code;
    };
    // A stick under the thumb: its ring (radius r, screen heights) where the thumb went down, the knob where it is.
    auto held_stick = [&](const Touch& t, float r, float knob, float ring_alpha) {
        float dx = (t.x - t.x0) / g_h, dy = (t.y - t.y0) / g_h;
        float len = std::hypot(dx, dy), s = len > r ? r / len : 1.f;
        out[k++] = {t.x0 / g_w, t.y0 / g_h, r, std::min(1.0f, ring_alpha * shade)};
        out[k++] = {(t.x0 / g_h + dx * s) * g_h / g_w, t.y0 / g_h + dy * s, knob, std::min(1.0f, 0.45f * shade)};
    };
    for (size_t i = 0; i < n && k < max; i++) {
        if (b[i].button == kTouchRightStick) {  // a ring with its knob, not a button
            if (k + 2 > max) continue;
            if (rstick) {
                held_stick(*rstick, b[i].r, b[i].r * 0.45f, 0.14f);
            } else {
                out[k++] = {b[i].x, b[i].y, b[i].r, std::min(1.0f, 0.1f * shade)};
                out[k++] = {b[i].x, b[i].y, b[i].r * 0.45f, std::min(1.0f, 0.2f * shade)};
            }
            continue;
        }
        out[k++] = {b[i].x, b[i].y, b[i].r, std::min(1.0f, (held & b[i].button ? 0.5f : 0.2f) * shade), label_code(touch_label(i))};
    }
    if (stick && k + 2 <= max) {
        // The ring lights up while the stick holds the run button (read_pad), as that button does.
        held_stick(*stick, 0.12f, 0.055f, stick->run ? 0.3f : 0.14f);
    } else if (!stick && k < max && !touch_stick_hidden()) {  // Settings > Controls > Hide the stick at rest
        float sx, sy, sr;
        touch_stick_rest(g_w / g_h, touch_mirrored(), sx, sy, sr);
        out[k++] = {sx, sy, sr, std::min(1.0f, 0.08f * shade)};  // where the stick goes
    }
    return k;
}

}  // namespace nx::plat
