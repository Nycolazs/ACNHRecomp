// The SDL3 half of the PC hosts (Linux, Windows): the game window with an SDL-made Vulkan surface, every gamepad SDL
// knows + keyboard + mouse, SDL3 audio, the settings screen's hooks (fullscreen, volume, controller, pickers) and the
// main thread's event loop. platform_win.cpp adds memory, threads, time, files, the crash
// handler and main(), which calls sdl_start() and then sdl_main_loop() (platform_sdl.h).
//
// Anything that touches the window (creating it, its Vulkan surface) is done on the main thread; the game's threads
// ask for it and wait. Input is sampled on the main thread into a snapshot read_pad() copies.
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <nx/game.h>
#include <nx/runtime.h>

#include "brand.h"
#include "config.h"
#include "pad_choice.h"
#include "pad_keys.h"
#include "platform.h"
#include "platform_sdl.h"
#include "sdl_audio_frame.h"
#include "sdl_audio_queue.h"
#include "nfp_host.h"
#include "ui/amiibo_importer.h"
#include "ui/ui.h"

namespace nx {
void olsc_backup_on_exit();  // hle_olsc.cpp
void game_clock_save();     // game_clock.cpp: a faster clock's gained time into config.ini
}

namespace nx::plat {

namespace {

std::thread::id g_main_thread;

// Work for the main thread (window creation, surfaces), run between event polls.
std::mutex g_main_lock;
std::deque<std::function<void()>> g_main_work;

void run_on_main(std::function<void()> fn) {
    if (std::this_thread::get_id() == g_main_thread) {
        fn();
        return;
    }
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    {
        std::lock_guard lk(g_main_lock);
        g_main_work.push_back([&] {
            fn();
            std::lock_guard l2(m);
            done = true;
            cv.notify_one();
        });
    }
    std::unique_lock lk(m);
    cv.wait(lk, [&] { return done; });
}

SDL_Window* g_window = nullptr;
std::atomic<bool> g_held_back{false};  // made hidden, for picture_shown to show
int g_held_x = 0, g_held_y = 0;        // where: a window made hidden was shown elsewhere than it was asked to be
std::atomic<bool> g_minimized{false};
std::atomic<uint64_t> g_shown_count{0};  // window_shown_count
bool g_occluded = false;
std::atomic<uint32_t> g_pixel_w{0}, g_pixel_h{0};

std::mutex g_pad_lock;
PadState g_pad;

}  // namespace
void update_refresh_hz();  // below, with display_refresh_hz

bool sdl_start() {
    g_main_thread = std::this_thread::get_id();
    // One app id with the launcher: Wayland and the taskbars find the icon in io.github.acnhrecomp.desktop.
    SDL_SetAppMetadata(NX_PRODUCT_NAME, NX_VERSION_STRING, "io.github.acnhrecomp");
    // Controllers while another window is in front: only when the player asks (F1 > Controls; off by default).
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, nx::config_get_bool("input.background", false) ? "1" : "0");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return false;
    }
    return true;
}

// ---- window ---------------------------------------------------------------------------------------------------

bool headless() {
    static const bool on = std::getenv("NX_HEADLESS") != nullptr;
    return on;
}

void* sdl_native_window() {
    SDL_Window* w = g_window;
    return w ? SDL_GetPointerProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr) : nullptr;
}

void* create_window() {
    run_on_main([] {
        if (g_window) return;
        int w = 1280, h = 720;
        std::string r = setting("resolution");
        if (!r.empty()) std::sscanf(r.c_str(), "%dx%d", &w, &h);
        // NX_WINDOW_RECT=x,y,w,h[,max]: the launcher's window, which this one replaces in place (launcher/pipeline.cpp).
        int x = int(SDL_WINDOWPOS_CENTERED), y = int(SDL_WINDOWPOS_CENTERED);
        bool maximized = false;
        g_held_back = false;
        if (const char* e = std::getenv("NX_WINDOW_RECT")) {
            int rx, ry, rw, rh;
            char max[8] = {};
            if (std::sscanf(e, "%d,%d,%d,%d,%7s", &rx, &ry, &rw, &rh, max) >= 4 && rw > 0 && rh > 0)
                x = rx, y = ry, w = rw, h = rh, maximized = std::string(max) == "max";
            g_held_back = !headless();  // shown with the first picture (picture_shown): the launcher's stays till then
            g_held_x = rx, g_held_y = ry;
        }
        SDL_PropertiesID props = SDL_CreateProperties();
        const std::string title = nx_game_window_title(nx::game::kInfo.title);
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title.c_str());
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER,
                              SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_VULKAN |
                                  (maximized ? SDL_WINDOW_MAXIMIZED : 0) | (headless() || g_held_back ? SDL_WINDOW_HIDDEN : 0));
        g_window = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        if (!g_window) {
            log_line(SDL_GetError());
            return;
        }
        nx::plat::set_window_icon(g_window);
        if (!headless() && !g_held_back) {
            SDL_RaiseWindow(g_window);
            if (setting("fullscreen") == "1") SDL_SetWindowFullscreen(g_window, true);
        }
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(g_window, &pw, &ph);
        g_pixel_w = uint32_t(pw), g_pixel_h = uint32_t(ph);
        update_refresh_hz();
    });
    return g_window;  // the Vulkan surface is made from it (on the main thread, vulkan_create_surface)
}

void release_window(void*) {}

void picture_shown() {
    if (!g_held_back) return;
    g_held_back = false;
    std::lock_guard lk(g_main_lock);  // not waited for: the presenting thread goes on
    g_main_work.push_back([] {
        if (!g_window) return;
        if (!(SDL_GetWindowFlags(g_window) & SDL_WINDOW_MAXIMIZED)) SDL_SetWindowPosition(g_window, g_held_x, g_held_y);
        SDL_ShowWindow(g_window);
        SDL_RaiseWindow(g_window);
        if (setting("fullscreen") == "1") SDL_SetWindowFullscreen(g_window, true);
    });
}
uint64_t window_generation() { return 1; }
uint64_t window_shown_count() { return g_shown_count; }
bool window_minimized() { return g_minimized; }

void window_size(uint32_t& w, uint32_t& h) {
    w = g_pixel_w;
    h = g_pixel_h;
}

void screen_size(uint32_t& w, uint32_t& h) { window_size(w, h); }
float default_render_scale() { return 1.0f; }

// ---- input: first SDL gamepad + keyboard (sampled on the main thread) -----------------------------------------

// Input options from config.ini (the settings screen writes them), re-read when the config changes.
struct InputOptions {
    bool xbox_layout = false;  // confirm on the bottom face button (Xbox/PlayStation habit)
    int deadzone = 7849;       // of 32767
    bool rumble = true;
    SDL_Scancode keys[22] = {};  // the order of kKeyNames
    SDL_Scancode keys2[22] = {};  // the second key of each (input.key2.<name>; none by default)
};
const char* const kKeyNames[22][2] = {
    {"move_up", "W"},     {"move_down", "S"},  {"move_left", "A"},  {"move_right", "D"},  {"cam_up", "I"},
    {"cam_down", "K"},    {"cam_left", "J"},   {"cam_right", "L"},  {"a", "Space"},       {"b", "Left Shift"},
    {"x", "X"},           {"y", "F"},          {"l", "Q"},          {"r", "E"},           {"zl", "Z"},
    {"zr", "C"},          {"plus", "Return"},  {"minus", "Escape"}, {"dpad_up", "Up"},    {"dpad_down", "Down"},
    {"dpad_left", "Left"}, {"dpad_right", "Right"},
};
const InputOptions& input_options() {
    static InputOptions o;
    static uint64_t gen = 0;
    if (uint64_t g = nx::config_generation(); g != gen) {
        gen = g;
        o.xbox_layout = nx::config_get("input.layout", "console") == "xbox";
        o.deadzone = std::clamp(nx::config_get_int("input.deadzone", 24), 5, 50) * 32767 / 100;
        o.rumble = nx::config_get_bool("input.rumble", true);
        for (int k = 0; k < 22; k++) {
            std::string name = nx::config_get(std::string("input.key.") + kKeyNames[k][0], kKeyNames[k][1]);
            SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
            o.keys[k] = sc != SDL_SCANCODE_UNKNOWN ? sc : SDL_GetScancodeFromName(kKeyNames[k][1]);
            o.keys2[k] = SDL_GetScancodeFromName(nx::config_get(std::string("input.key2.") + kKeyNames[k][0], "").c_str());
        }
    }
    return o;
}

SDL_Gamepad* g_gamepad = nullptr;  // the one that drives player 1 (sample_gamepads)

static void read_gamepad(SDL_Gamepad* pad, const InputOptions& opt, PadState& p) {
    // SDL names buttons by position (south/east/...). Console layout: the game's A is the east button, as on a
    // Switch controller. Xbox layout: A is the bottom one (confirm where Xbox and PlayStation players expect it).
    struct Map {
        SDL_GamepadButton b;
        uint64_t bit;
    };
    static const Map map[] = {
        {SDL_GAMEPAD_BUTTON_NORTH, kX},          {SDL_GAMEPAD_BUTTON_WEST, kY},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kL},  {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kR},
        {SDL_GAMEPAD_BUTTON_START, kPlus},       {SDL_GAMEPAD_BUTTON_BACK, kMinus},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, kStickL}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kStickR},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kLeft},   {SDL_GAMEPAD_BUTTON_DPAD_UP, kUp},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kRight}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kDown},
    };
    for (const Map& m : map)
        if (SDL_GetGamepadButton(pad, m.b)) p.buttons |= m.bit;
    bool east = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST), south = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH);
    if (opt.xbox_layout ? south : east) p.buttons |= kA;
    if (opt.xbox_layout ? east : south) p.buttons |= kB;
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 12000) p.buttons |= kZL;
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 12000) p.buttons |= kZR;
    auto axis = [&](SDL_GamepadAxis a, bool invert) {
        int v = SDL_GetGamepadAxis(pad, a);
        if (v > -opt.deadzone && v < opt.deadzone) return 0;
        v = std::clamp(v, -kStickMax, kStickMax);
        return invert ? -v : v;
    };
    p.lx = axis(SDL_GAMEPAD_AXIS_LEFTX, false);
    p.ly = axis(SDL_GAMEPAD_AXIS_LEFTY, true);  // SDL: down is positive; Horizon: up is positive
    p.rx = axis(SDL_GAMEPAD_AXIS_RIGHTX, false);
    p.ry = axis(SDL_GAMEPAD_AXIS_RIGHTY, true);
}

// Every controller is open, and one of them drives player 1 (pad_choice.h): the first of SDL's list, unless it does not
// react and another one's button is pressed.
static void sample_gamepads(const InputOptions& opt, PadState& p) {
    static std::vector<SDL_Gamepad*> open;  // in SDL's order
    struct Refused {
        uint64_t next = 0, wait = 250'000'000;  // when it is tried again, and the time after that
    };
    static std::map<SDL_JoystickID, Refused> refused;
    static std::set<SDL_JoystickID> unknown;  // logged
    static PadChoice choice;
    auto name = [](const char* n) { return n ? n : "?"; };
    std::erase_if(open, [&](SDL_Gamepad* pad) {
        if (SDL_GamepadConnected(pad)) return false;
        nx::log("input: controller %s disconnected", name(SDL_GetGamepadName(pad)));
        if (pad == g_gamepad) g_gamepad = nullptr;
        SDL_CloseGamepad(pad);
        return true;
    });
    static uint64_t next_scan = 0;  // new controllers: looked for 4 times a second, not on every loop
    if (const uint64_t now = monotonic_ns(); now >= next_scan) {
        next_scan = now + 250'000'000;
        int n = 0;
        SDL_JoystickID* ids = SDL_GetJoysticks(&n);
        std::vector<SDL_Gamepad*> found;
        for (int i = 0; ids && i < n; i++) {
            const SDL_JoystickID id = ids[i];
            const auto known = std::find_if(open.begin(), open.end(), [&](SDL_Gamepad* g) { return SDL_GetGamepadID(g) == id; });
            if (known != open.end()) {
                found.push_back(*known);
                continue;
            }
            const unsigned vendor = SDL_GetJoystickVendorForID(id), product = SDL_GetJoystickProductForID(id);
            if (!SDL_IsGamepad(id)) {
                if (unknown.insert(id).second)
                    nx::log("input: %s (%04x:%04x) is no controller SDL has a layout for", name(SDL_GetJoystickNameForID(id)),
                            vendor, product);
                continue;
            }
            Refused& r = refused[id];
            if (now < r.next) continue;
            if (SDL_Gamepad* pad = SDL_OpenGamepad(id)) {
                refused.erase(id);
                nx::log("input: controller %s (%04x:%04x)", name(SDL_GetGamepadName(pad)), vendor, product);
                found.push_back(pad);
                continue;
            }
            if (!r.next)
                nx::log("input: %s (%04x:%04x) cannot be opened: %s", name(SDL_GetJoystickNameForID(id)), vendor, product,
                        SDL_GetError());
            r.wait = std::min<uint64_t>(r.wait * 2, 30'000'000'000);  // 0.5 s, 1 s, ... 30 s
            r.next = now + r.wait;
        }
        std::erase_if(refused, [&](const auto& r) { return !ids || std::find(ids, ids + n, r.first) == ids + n; });
        for (SDL_Gamepad* pad : open)  // not in the list any more, not yet closed above
            if (std::find(found.begin(), found.end(), pad) == found.end()) found.push_back(pad);
        open = std::move(found);
        SDL_free(ids);
    }
    std::vector<PadChoice::Pad> pads;
    std::vector<PadState> states(open.size());
    for (size_t i = 0; i < open.size(); i++) {
        read_gamepad(open[i], opt, states[i]);
        pads.push_back({SDL_GetGamepadID(open[i]), states[i].buttons & ~uint64_t(kZL | kZR),
                        SDL_GetGamepadAxis(open[i], SDL_GAMEPAD_AXIS_LEFT_TRIGGER),
                        SDL_GetGamepadAxis(open[i], SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)});
    }
    const uint32_t used = choice.choose(pads, SDL_GetTicks());
    SDL_Gamepad* pad = nullptr;
    for (size_t i = 0; i < open.size(); i++)
        if (pads[i].id == used) pad = open[i], p = states[i];
    if (pad && pad != g_gamepad && open.size() > 1) nx::log("input: player 1: %s", name(SDL_GetGamepadName(pad)));
    g_gamepad = pad;  // rumble and the button icons go by it too
}

PadKeys g_keys;
static_assert(PadKeys::kKeys == SDL_SCANCODE_COUNT);

static void sample_input() {
    PadState p;
    const InputOptions& opt = input_options();
    sample_gamepads(opt, p);
    // Keyboard: the bindings from config.ini (defaults laid out for ACNH: WASD left stick, IJKL camera, arrows
    // D-pad, Space A, Shift B, X X, F Y, Q/E L/R, Z/C ZL/ZR, Enter +, Esc -).
    // The keys also go to the game as a USB keyboard (hle_hid.cpp). While its text entry takes them, they type and
    // only the arrows, Enter and Backspace stay on the pad (cursor, confirm, delete); otherwise they drive the pad, a
    // button with a key that types only once it cannot be a first letter typed there (pad_keys.h).
    uint8_t usb[32] = {};
    uint64_t mods = 0;
    const bool focused = g_window && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS);
    const bool typing = nx::plat::keyboard_typing();
    g_keys.update(focused ? SDL_GetKeyboardState(nullptr) : nullptr, SDL_GetTicks(),
                  {nx::g_frame, nx::plat::keyboard_state_known(), typing});
    // The buttons of keys the settings screen acts on by itself are kept apart: it must not get both (ui_pad).
    uint64_t ui_keys = 0;
    auto press = [&](int key, uint64_t bit) { (nx::ui::ui_key_buttons(key) & bit ? ui_keys : p.buttons) |= bit; };
    // The settings screen's text fields and the game's text entry (hle_hid.cpp GetKeyCode): SDL only sends typed
    // characters while text input is on.
    static bool text_on = false;
    if (g_window && (nx::ui::ui_text_field() || typing) != text_on) {
        text_on = !text_on;
        if (text_on) SDL_StartTextInput(g_window);
        else SDL_StopTextInput(g_window);
    }
    if (focused && typing) {
        static const std::pair<int, uint64_t> keys[] = {
            {SDL_SCANCODE_UP, kUp},       {SDL_SCANCODE_DOWN, kDown},         {SDL_SCANCODE_LEFT, kLeft},
            {SDL_SCANCODE_RIGHT, kRight}, {SDL_SCANCODE_RETURN, kPlus},       {SDL_SCANCODE_KP_ENTER, kPlus},
            {SDL_SCANCODE_BACKSPACE, kB},
        };
        for (auto [key, bits] : keys)
            if (g_keys.button(key)) press(key, bits);
    } else if (focused && !nx::ui::ui_text_field()) {
        auto stick = [&](int i) { return g_keys.held(opt.keys[i]) || g_keys.held(opt.keys2[i]); };
        if (stick(2)) p.lx = -kStickMax;
        if (stick(3)) p.lx = kStickMax;
        if (stick(0)) p.ly = kStickMax;
        if (stick(1)) p.ly = -kStickMax;
        if (stick(6)) p.rx = -kStickMax;
        if (stick(7)) p.rx = kStickMax;
        if (stick(4)) p.ry = kStickMax;
        if (stick(5)) p.ry = -kStickMax;
        static const uint64_t bits[14] = {kA, kB, kX, kY, kL, kR, kZL, kZR, kPlus, kMinus, kUp, kDown, kLeft, kRight};
        for (int i = 0; i < 14; i++)
            for (int key : {int(opt.keys[8 + i]), int(opt.keys2[8 + i])})
                if (g_keys.button(key)) press(key, bits[i]);
        if (g_keys.button(SDL_SCANCODE_BACKSPACE) && opt.keys[17] == SDL_SCANCODE_ESCAPE)
            press(SDL_SCANCODE_BACKSPACE, kMinus);
    }
    if (focused) {
        for (int u = 4; u < 232; u++) {
            if (!g_keys.held(u)) continue;
            bool pad = typing && (u == SDL_SCANCODE_UP || u == SDL_SCANCODE_DOWN || u == SDL_SCANCODE_LEFT ||
                                  u == SDL_SCANCODE_RIGHT || u == SDL_SCANCODE_RETURN || u == SDL_SCANCODE_KP_ENTER ||
                                  u == SDL_SCANCODE_BACKSPACE);
            if (!pad) usb[u / 8] |= uint8_t(1u << (u % 8));
        }
        // KeyboardModifier bits: Control 0, Shift 1, LeftAlt 2, RightAlt 3, Gui 4, CapsLock 8, ScrollLock 9, NumLock 10.
        SDL_Keymod m = SDL_GetModState();
        mods = (m & SDL_KMOD_CTRL ? 1u : 0u) | (m & SDL_KMOD_SHIFT ? 2u : 0u) | (m & SDL_KMOD_LALT ? 4u : 0u) |
               (m & SDL_KMOD_RALT ? 8u : 0u) | (m & SDL_KMOD_GUI ? 16u : 0u) | (m & SDL_KMOD_CAPS ? 256u : 0u) |
               (m & SDL_KMOD_SCROLL ? 512u : 0u) | (m & SDL_KMOD_NUM ? 1024u : 0u);
    }
    if (focused && nx::ui::ui_visible()) nx::ui::amiibo_importer_poll();
    nx::nfp_host::poll();
    // The settings screen takes the input while it is open (and watches for its Minus + Plus combo).
    ui_keys &= ~p.buttons;
    p.buttons |= ui_keys;
    bool ui = nx::ui::ui_pad(p.buttons, p.lx, p.ly, ui_keys);
    p.buttons = nx::ui::ui_filter_game_buttons(p.buttons, ui);
    if (ui) p = PadState{}, std::memset(usb, 0, sizeof usb), mods = 0;
    nx::plat::set_keyboard(mods, usb);
    // The mouse: its left button touches the console's screen where the picture is (the game's own touch support).
    if (g_window) {
        float mx = 0, my = 0;
        int ww = 0, wh = 0;
        SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
        SDL_GetWindowSize(g_window, &ww, &wh);
        bool focus = SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS;
        nx::plat::set_mouse_touch(!ui && focus && (mb & SDL_BUTTON_LMASK) && ww > 0 && wh > 0, mx / float(ww), my / float(wh), !ui);
    }
    std::lock_guard lk(g_pad_lock);
    g_pad = p;
}

// ---- settings screen hooks (platform.h) --------------------------------------------------------------------------

// The refresh rate of the window's display, read on the main thread when the window is made, when it moves (not only
// on SDL's display change event) and when its display's mode changes (nvn_vk.cpp presents each game frame for that
// many vsyncs).
std::atomic<int> g_refresh_hz{60};
std::atomic<uint64_t> g_display_generation{0};
void display_changed() { g_display_generation++; }
uint64_t display_generation() { return g_display_generation; }

void update_refresh_hz() {
    if (!g_window) return;
    struct Mode {
        SDL_DisplayID display = 0;
        int w = 0, h = 0;
        float hz = 0;
        bool operator==(const Mode&) const = default;
    };
    static Mode last;
    const SDL_DisplayID d = SDL_GetDisplayForWindow(g_window);
    const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(d);
    if (!m || m->refresh_rate <= 20) return;
    const Mode mode{d, m->w, m->h, m->refresh_rate};
    if (mode == last) return;
    g_refresh_hz = int(m->refresh_rate + 0.5f);
    const char* name = SDL_GetDisplayName(d);
    nx::log("platform: the window is on display %u (%s), %dx%d at %.2f Hz", unsigned(d), name ? name : "?", m->w, m->h,
            m->refresh_rate);
    if (last.display) display_changed(), g_shown_count++;
    last = mode;
}
int display_refresh_hz() { return g_refresh_hz.load(); }

void show_fatal(const char* text) {
    if (headless()) return;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, NX_PRODUCT_NAME, text, nullptr);
}


std::atomic<float> g_volume{-1.0f};  // master volume 0..1 (-1: not read from config.ini yet; audio_cb applies it)

void set_fullscreen(bool on) {
    run_on_main([on] {
        if (g_window) SDL_SetWindowFullscreen(g_window, on);
    });
}

void set_master_volume(float v) { g_volume = std::clamp(v, 0.0f, 1.0f); }

std::string controller_name() {
    SDL_Gamepad* pad = g_gamepad;
    const char* n = pad ? SDL_GetGamepadName(pad) : nullptr;
    return n ? n : "";
}

std::string controller_kind() {
    SDL_Gamepad* pad = g_gamepad;
    if (!pad) return "";
    switch (SDL_GetGamepadType(pad)) {
        case SDL_GAMEPAD_TYPE_XBOX360:
        case SDL_GAMEPAD_TYPE_XBOXONE: return "xbox";
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5: return "playstation";
        default: {
            // The console's own pads, by SDL's name for their type ("switchpro", "joyconleft", ...).
            const char* t = SDL_GetGamepadStringForType(SDL_GetGamepadType(pad));
            std::string s = t ? t : "";
            return s.rfind("switch", 0) == 0 || s.rfind("joycon", 0) == 0 ? "switch" : "generic";
        }
    }
}

void rumble(float low_freq, float high_freq, uint32_t duration_ms) {
    uint16_t low16 = static_cast<uint16_t>(std::clamp(low_freq, 0.0f, 1.0f) * 65535.0f);
    uint16_t high16 = static_cast<uint16_t>(std::clamp(high_freq, 0.0f, 1.0f) * 65535.0f);
    std::lock_guard lk(g_main_lock);
    g_main_work.push_back([low16, high16, duration_ms] {
        if (g_gamepad) SDL_RumbleGamepad(g_gamepad, low16, high16, duration_ms);
    });
}

void open_path(const std::string& path) {
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(std::filesystem::u8path(path), ec);
    std::u8string g = (ec ? std::filesystem::u8path(path) : p).generic_u8string();
    std::string url = (g.size() > 1 && g[1] == u8':' ? "file:///" : "file://") + std::string(g.begin(), g.end());
    run_on_main([url] { SDL_OpenURL(url.c_str()); });
}

namespace {
std::mutex g_pick_lock;
bool g_pick_done = false;
uint32_t g_pick_id = 0;  // the latest request's: an older dialog's late answer is ignored
std::string g_pick_path;
void SDLCALL picked(void* id, const char* const* list, int) {
    std::lock_guard lk(g_pick_lock);
    if (uint32_t(reinterpret_cast<uintptr_t>(id)) != g_pick_id) return;
    g_pick_path = list && list[0] ? list[0] : "";
    g_pick_done = true;
}
uint32_t new_pick() {
    std::lock_guard lk(g_pick_lock);
    g_pick_done = false;
    return ++g_pick_id;
}
}  // namespace

uint32_t pick_path(bool zip, const std::string& title) {
    const uint32_t id = new_pick();
    run_on_main([id, zip, title] {
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, g_window);
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
        if (zip) {
            static const SDL_DialogFileFilter filter = {"ZIP", "zip"};
            SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, const_cast<SDL_DialogFileFilter*>(&filter));
            SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
        }
        SDL_ShowFileDialogWithProperties(zip ? SDL_FILEDIALOG_OPENFILE : SDL_FILEDIALOG_OPENFOLDER, picked,
                                         reinterpret_cast<void*>(uintptr_t(id)), props);
        SDL_DestroyProperties(props);
    });
    return id;
}

uint32_t pick_file(const std::string& title, const char* extension) {
    const uint32_t id = new_pick();
    run_on_main([id, title, extension] {
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, g_window);
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
        // SDL reads the filter until its callback, after this returns: one for each extension, kept (main thread only).
        static std::map<std::string, SDL_DialogFileFilter> filters;
        auto [filter, added] = filters.try_emplace(extension);
        if (added) filter->second = {filter->first.c_str(), filter->first.c_str()};
        SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, &filter->second);
        SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
        SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFILE, picked, reinterpret_cast<void*>(uintptr_t(id)), props);
        SDL_DestroyProperties(props);
    });
    return id;
}

bool pick_result(uint32_t id, std::string& path) {
    std::lock_guard lk(g_pick_lock);
    path.clear();
    if (id != g_pick_id) return true;  // another request replaced it
    if (!g_pick_done) return false;
    g_pick_done = false;
    path = g_pick_path;
    return true;
}

bool read_player_pad(int, PadState&) { return false; }  // player 1 only on this host

void read_pad(PadState& p) {
    {
        std::lock_guard lk(g_pad_lock);
        p.buttons |= g_pad.buttons;
        if (g_pad.lx) p.lx = g_pad.lx;
        if (g_pad.ly) p.ly = g_pad.ly;
        if (g_pad.rx) p.rx = g_pad.rx;
        if (g_pad.ry) p.ry = g_pad.ry;
    }
    input_script(p);
}

// ---- audio: SDL3 stream, s16 stereo 48 kHz, fed from the queue of submitted buffers ----------------------------

namespace {
AudioDone g_done = nullptr;
SDL_AudioStream* g_stream = nullptr;
std::mutex g_audio;
SdlAudioQueue g_pending;
int g_audio_frame_bytes = 4;

// Master volume (settings screen, live) and the mute while the window is in the background (audio.mute_background).
void apply_gain(int16_t* pcm, int count) {
    float v = g_volume.load(std::memory_order_relaxed);
    if (v < 0) {
        v = std::clamp(nx::config_get_int("audio.volume", 100), 0, 100) / 100.0f;
        g_volume = v;
    }
    if (g_window && !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS) &&
        nx::config_get_bool("audio.mute_background", false))
        v = 0;
    if (v >= 0.999f) return;
    for (int i = 0; i < count; i++) pcm[i] = int16_t(float(pcm[i]) * v);
}

void SDLCALL audio_cb(void*, SDL_AudioStream* s, int additional, int) {
    uint8_t buf[4096];
    // SDL rejects partial source frames; S16 5.1 frames are 12 bytes, not 4096-byte aligned.
    const int max_chunk = int(sizeof buf) - int(sizeof buf) % g_audio_frame_bytes;
    while (additional > 0) {
        int n = sdl_audio_frame_chunk(additional, max_chunk, g_audio_frame_bytes);
        int filled = 0;
        std::array<void*, SdlAudioQueue::kCapacity> finished;
        size_t finished_count = 0;
        {
            std::lock_guard lk(g_audio);
            while (filled < n && !g_pending.empty()) {
                AudioPending& p = g_pending.front();
                size_t take = std::min(size_t(n - filled), p.size - p.pos);
                std::memcpy(buf + filled, p.data + p.pos, take);
                filled += int(take);
                p.pos += take;
                if (p.pos == p.size) {
                    finished[finished_count++] = p.ctx;
                    g_pending.pop_front();
                }
            }
        }
        if (filled < n) std::memset(buf + filled, 0, size_t(n - filled));  // underrun: silence
        apply_gain(reinterpret_cast<int16_t*>(buf), n / 2);
        if (!SDL_PutAudioStreamData(s, buf, n)) log("audio: SDL_PutAudioStreamData: %s", SDL_GetError());
        for (size_t i = 0; i < finished_count; i++) g_done(finished[i]);
        additional -= n;
    }
}
}  // namespace

bool audio_open(AudioDone done, int channels) {
    g_done = done;
    // Headless test runs (and NX_MUTE=1) are silent: no device, the callers pace themselves with a timer.
    if (headless() || std::getenv("NX_MUTE")) return false;
    g_audio_frame_bytes = channels * int(sizeof(int16_t));
    SDL_AudioSpec spec{SDL_AUDIO_S16LE, Uint8(channels), 48000};
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_cb, nullptr);
    if (!g_stream) {
        log("audio: %s", SDL_GetError());
        return false;
    }
    SDL_ResumeAudioStreamDevice(g_stream);
    return true;
}

bool audio_submit(const void* data, size_t bytes, void* ctx) {
    if (!g_stream) return false;
    std::lock_guard lk(g_audio);
    if (!g_pending.push_back({static_cast<const uint8_t*>(data), bytes, 0, ctx})) {
        log("audio: SDL pending queue full");
        return false;
    }
    return true;
}

uint32_t audio_queued() {
    std::lock_guard lk(g_audio);
    return uint32_t(g_pending.size());
}

void audio_pause(bool paused) {
    if (!g_stream) return;
    if (paused)
        SDL_PauseAudioStreamDevice(g_stream);
    else
        SDL_ResumeAudioStreamDevice(g_stream);
}

// ---- Vulkan (the system loader, through SDL) ------------------------------------------------------------------

void* vulkan_get_instance_proc_addr() {
    static void* gipa = [] {
        if (!SDL_Vulkan_LoadLibrary(nullptr)) {
            log_line(SDL_GetError());
            return static_cast<void*>(nullptr);
        }
        return reinterpret_cast<void*>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    }();
    return gipa;
}

// The window system's surface extension (VK_KHR_xlib_surface, VK_KHR_wayland_surface, ...): SDL lists it next to
// VK_KHR_surface, which vk_bridge.cpp adds by itself.
const char* vulkan_surface_extension() {
    static const char* ext = [] {
        const char* found = "VK_KHR_xlib_surface";
        Uint32 n = 0;
        const char* const* names = SDL_Vulkan_GetInstanceExtensions(&n);
        for (Uint32 k = 0; names && k < n; k++)
            if (std::strcmp(names[k], VK_KHR_SURFACE_EXTENSION_NAME) != 0) found = names[k];
        log("platform: %s video driver, %s", SDL_GetCurrentVideoDriver(), found);
        return found;
    }();
    return ext;
}

int vulkan_create_surface(void* instance, void* native_window, uint64_t* surface, void* /*gipa: SDL's own*/) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    bool ok = false;
    run_on_main([&] {
        ok = native_window && SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(native_window),
                                                       static_cast<VkInstance>(instance), nullptr, &s);
        if (!ok) log("platform: SDL_Vulkan_CreateSurface: %s", SDL_GetError());
    });
    *surface = reinterpret_cast<uint64_t>(s);
    return ok ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}


void sdl_main_loop() {
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            nx::ui::ui_event(e);
            if (e.type == SDL_EVENT_KEY_DOWN) nx::plat::key_pressed(int(e.key.scancode), SDL_TextInputActive(g_window));
            if (e.type == SDL_EVENT_TEXT_INPUT) nx::plat::key_typed(e.text.text);
            switch (e.type) {
            case SDL_EVENT_QUIT:
                nx::log("platform: quit requested (window closed)");
                nx::olsc_backup_on_exit();
                nx::game_clock_save();
                exit_process(0);
            case SDL_EVENT_WINDOW_MINIMIZED:
            case SDL_EVENT_WINDOW_HIDDEN:
                g_minimized = true;
                break;
            case SDL_EVENT_WINDOW_RESTORED:
            case SDL_EVENT_WINDOW_SHOWN:
                g_minimized = false;
                g_shown_count++;
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                g_shown_count++;
                break;
            case SDL_EVENT_WINDOW_OCCLUDED:
                g_occluded = true;
                break;
            case SDL_EVENT_WINDOW_EXPOSED:  // also each time it has to be drawn again
                if (std::exchange(g_occluded, false)) g_shown_count++;
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                g_pixel_w = uint32_t(e.window.data1), g_pixel_h = uint32_t(e.window.data2);
                break;
            case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
            case SDL_EVENT_WINDOW_MOVED:
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
            case SDL_EVENT_WINDOW_RESIZED:
                update_refresh_hz();
                // Another display (its own pixels per point), or a size SDL reported in points only: the pixel size
                // read again, so video.aspect = auto and the swapchain follow the screen the window is on.
                if (g_window) {
                    int pw = 0, ph = 0;
                    if (SDL_GetWindowSizeInPixels(g_window, &pw, &ph) && pw > 0 && ph > 0)
                        g_pixel_w = uint32_t(pw), g_pixel_h = uint32_t(ph);
                }
                break;
            case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
            case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: {
                // However it changed (F11, the settings screen), the setting follows the window, so the settings
                // screen shows it and the next start opens the same way.
                const char* now = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ? "1" : "0";
                if (nx::config_get("video.fullscreen", "0") != now) nx::config_set("video.fullscreen", now), nx::config_save();
                break;
            }
            case SDL_EVENT_KEY_DOWN:
                if ((e.key.scancode == SDL_SCANCODE_F11 ||
                     (e.key.scancode == SDL_SCANCODE_RETURN && (e.key.mod & SDL_KMOD_ALT))) && g_window)
                    SDL_SetWindowFullscreen(g_window, !(SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN));
                break;
            default:
                break;
            }
        }
        std::deque<std::function<void()>> work;
        {
            std::lock_guard lk(g_main_lock);
            work.swap(g_main_work);
        }
        for (auto& fn : work) fn();
        sample_input();
        SDL_Delay(2);
    }
}

}  // namespace nx::plat
