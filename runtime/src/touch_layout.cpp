// Drawn touch controls (docs/nvn/ANDROID-PORT.md A4): a fixed layout of round buttons per game, hit-tested by
// platform_android_input.cpp and drawn by the NVN present pass (nvn_present.cpp) over the picture.
//
// Super Mario Bros. Wonder, landscape: A (jump, the big one) at the bottom right with B (jump), Y (dash, action) and
// X (action) around it; ZR (roll), R, L, + and - along the top. The left half is the stick (platform_android_input.cpp):
// it appears where the thumb lands, and pushed past its ring it also holds Y, so running needs no second thumb.
// ACNH adds a right stick, and the game's own touch screen away from the controls (touch_zone). Games without a layout
// here keep their own touch handling (Hades: zones around the thumb).
//
// Elsewhere touch_overlay() draws nothing, except with NX_OVERLAY_DEMO=1 (the buttons at rest), to check the look
// on the Mac with NX_PRESENT_TEST.
#include "touch_layout.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <nx/game.h>

#include "config.h"

namespace nx::plat {

namespace {

// x, y: 0..1 across the landscape screen; r: a fraction of the screen height.
const TouchButton kWonder[] = {
    {0.905f, 0.74f, 0.105f, kA},     {0.775f, 0.86f, 0.085f, kB},    {0.775f, 0.60f, 0.085f, kY},
    {0.905f, 0.47f, 0.075f, kX},     {0.955f, 0.25f, 0.055f, kZR},   {0.955f, 0.07f, 0.045f, kR},
    {0.045f, 0.07f, 0.045f, kL},     {0.545f, 0.07f, 0.040f, kPlus}, {0.455f, 0.07f, 0.040f, kMinus},
};

const char* const kNames[] = {"A", "B", "Y", "X", "ZR", "R", "L", "PLUS", "MINUS"};  // the order of kWonder

// Animal Crossing: New Horizons, landscape: the face buttons in the Switch's diamond at the bottom right (A talk and
// pick, B run and cancel, X pockets, Y pick up), L/R (tool ring, camera) and ZL/ZR (NookPhone, reactions) along the
// top corners, + and - at the top centre with the settings gear between them, and a small d-pad (tools, camera
// zoom) at the bottom left, under where the stick usually lands. The rest of the left half is the stick.
// Last, the right stick (the camera: up looks at the sky, for shooting stars), down and left of the face buttons as on
// a Switch Lite, clear of Y and B (touch_right_stick_fits; touch_buttons leaves it out when it is off).
const TouchButton kAcnh[] = {
    {0.915f, 0.700f, 0.080f, kA},     {0.835f, 0.845f, 0.080f, kB},     {0.835f, 0.555f, 0.080f, kX},
    {0.755f, 0.700f, 0.080f, kY},     {0.955f, 0.090f, 0.050f, kR},     {0.880f, 0.090f, 0.050f, kZR},
    {0.045f, 0.090f, 0.050f, kL},     {0.120f, 0.090f, 0.050f, kZL},    {0.560f, 0.070f, 0.040f, kPlus},
    {0.440f, 0.070f, 0.040f, kMinus}, {0.500f, 0.070f, 0.036f, kSettingsButton},
    {0.075f, 0.700f, 0.040f, kUp},    {0.075f, 0.900f, 0.040f, kDown},  {0.030f, 0.800f, 0.040f, kLeft},
    {0.120f, 0.800f, 0.040f, kRight}, {0.6935f, 0.865f, 0.095f, kTouchRightStick},
};

// kAcnh is drawn for 16:9. On another shape each button keeps its distance from its side of the screen (in screen
// heights, as a thumb measures it) and the clusters keep their corners: on a 20:9 phone the d-pad and the face
// buttons stay under the thumbs instead of spreading toward the middle. Settings > Controls > On-screen controls
// size (input.touch_size, or NX_TOUCH_SIZE: 50..150 %) scales every button and its distance from its corner (#42).
constexpr float kAcnhAspect = 16.0f / 9.0f;
constexpr size_t kAcnhCount = sizeof kAcnh / sizeof kAcnh[0];
constexpr size_t kAcnhDpadRight = 14, kAcnhRightStick = kAcnhCount - 1;
static_assert(kAcnhRightStick == 15);
// How far from its centre a button, and the right stick, answers (radii): a little past the drawn edge.
constexpr float kButtonReach = 1.35f, kStickReach = 1.2f;

int env_int(const char* name, int fallback);

float touch_size_scale() {
    static const int env = env_int("NX_TOUCH_SIZE", 0);
    const int pct = env ? env : config_get_int("input.touch_size", 100);
    return float(std::clamp(pct, 50, 150)) / 100.0f;
}

TouchButton fit_acnh(const TouchButton& b, float aspect, float s) {
    TouchButton o = b;
    float dx;  // in heights: from the left edge, the right edge or the middle
    if (b.x < 0.3f) {
        dx = b.x * kAcnhAspect * s;
        o.x = dx / aspect;
    } else if (b.x > 0.65f) {  // the right stick too: it stays beside the face buttons
        dx = (1.0f - b.x) * kAcnhAspect * s;
        o.x = 1.0f - dx / aspect;
    } else {
        dx = (b.x - 0.5f) * kAcnhAspect * s;
        o.x = 0.5f + dx / aspect;
    }
    o.y = b.y < 0.5f ? b.y * s : 1.0f - (1.0f - b.y) * s;
    o.r = b.r * s;
    return o;
}

// The layout editor (Settings > Controls > Edit layout, #42) moves groups of buttons: the face buttons and the d-pad
// as a whole, the others one by one. input.touch_layout = "FACE:dx,dy;DPAD:dx,dy;..." holds each moved group's offset
// from its place above, in screen heights (so it means the same on any screen shape); empty: the default layout.
const char* const kAcnhGroups[kAcnhCount] = {"FACE", "FACE", "FACE",  "FACE", "R",    "ZR",   "L",    "ZL",
                                             "PLUS", "MINUS", "GEAR", "DPAD", "DPAD", "DPAD", "DPAD", "RSTICK"};

const char* const kAcnhLabels[kAcnhCount] = {"A", "B", "X", "Y", "R", "ZR", "L", "ZL", "+", "-", "", "", "", "", "", ""};

struct Offset {
    std::string group;
    float dx, dy;
};

std::vector<Offset> parse_layout(const std::string& all) {
    std::vector<Offset> out;
    size_t pos = 0;
    while (pos < all.size()) {
        size_t end = all.find(';', pos);
        if (end == std::string::npos) end = all.size();
        std::string item = all.substr(pos, end - pos);
        pos = end + 1;
        size_t colon = item.find(':');
        float dx, dy;
        if (colon == std::string::npos || std::sscanf(item.c_str() + colon + 1, "%f,%f", &dx, &dy) != 2) continue;
        if (!(std::fabs(dx) < 5.0f && std::fabs(dy) < 1.0f)) continue;
        out.push_back({item.substr(0, colon), dx, dy});
    }
    return out;
}

// A group's offset, limited so that all its buttons stay on the screen whole (the group keeps its shape at an edge).
void clamp_offset(const char* group, float aspect, float s, float& dx, float& dy) {
    float lox = -1e9f, hix = 1e9f, loy = -1e9f, hiy = 1e9f;
    for (size_t k = 0; k < kAcnhCount; k++) {
        if (std::strcmp(kAcnhGroups[k], group) != 0) continue;
        const TouchButton b = fit_acnh(kAcnh[k], aspect, s);
        lox = std::max(lox, (b.r / aspect - b.x) * aspect), hix = std::min(hix, (1.0f - b.r / aspect - b.x) * aspect);
        loy = std::max(loy, b.r - b.y), hiy = std::min(hiy, 1.0f - b.r - b.y);
    }
    if (lox <= hix) dx = std::clamp(dx, lox, hix);
    if (loy <= hiy) dy = std::clamp(dy, loy, hiy);
}

// Settings > Controls > Confirm / cancel buttons = Xbox (input.layout): the drawn A and B trade places, A (confirm) at
// the bottom of the diamond and B (cancel, run) on the right, as the controller's buttons do (platform_android_input.cpp).
// Their letters go with them (touch_label).
std::atomic<bool> g_face_swapped{false};
// The right stick in the layout made last: clear of the buttons; clear of the left stick's half; on that half at 100 %
// because it was moved there (right_stick_put_on_half).
std::atomic<bool> g_rstick_off_buttons{false}, g_rstick_off_half{false}, g_rstick_moved_on_half{false};

bool off_left_stick_half(const TouchButton& rs, float aspect) {
    const float inner = rs.r * kStickReach / aspect;
    return touch_mirrored() ? rs.x + inner <= 0.5f : rs.x - inner >= 0.5f;
}

// Two buffers: a new shape, size or layout is written into the one not handed out last (the input and present threads
// read the layout without a lock; it changes only when a setting does).
const TouchButton* acnh_buttons(float aspect) {
    static TouchButton buf[2][kAcnhCount];
    static std::atomic<int> cur{-1};
    static std::mutex lock;
    static float made_aspect = 0, made_scale = 0;
    static std::string made_layout;
    static bool made_swap = false;
    if (!(aspect > 0.5f && aspect < 5.0f)) aspect = kAcnhAspect;
    const float s = touch_size_scale();
    const std::string layout = config_get("input.touch_layout", "");
    const bool swap = config_get("input.layout", "console") == "xbox";
    std::lock_guard lk(lock);
    int c = cur.load(std::memory_order_relaxed);
    if (c >= 0 && std::fabs(made_aspect - aspect) < 1e-3f && made_scale == s && made_layout == layout &&
        made_swap == swap)
        return buf[c];
    const int next = c == 0 ? 1 : 0;
    const std::vector<Offset> offsets = parse_layout(layout);
    for (size_t k = 0; k < kAcnhCount; k++) {
        TouchButton b = fit_acnh(kAcnh[k], aspect, s);
        for (const Offset& o : offsets)
            if (o.group == kAcnhGroups[k]) {
                float dx = o.dx, dy = o.dy;
                clamp_offset(kAcnhGroups[k], aspect, s, dx, dy);
                b.x += dx / aspect, b.y += dy;
            }
        if (swap && (b.button == kA || b.button == kB)) b.button = b.button == kA ? kB : kA;
        buf[next][k] = b;
    }
    const TouchButton& rs = buf[next][kAcnhRightStick];
    const TouchButton unmoved = fit_acnh(kAcnh[kAcnhRightStick], aspect, 1.0f);
    TouchButton moved = unmoved;
    for (const Offset& o : offsets)
        if (o.group == kAcnhGroups[kAcnhRightStick]) {
            float dx = o.dx, dy = o.dy;
            clamp_offset(kAcnhGroups[kAcnhRightStick], aspect, 1.0f, dx, dy);
            moved.x += dx / aspect;
        }
    bool off_buttons = true;
    for (size_t k = 0; k < kAcnhRightStick; k++) {
        const TouchButton& b = buf[next][k];
        off_buttons = off_buttons && std::hypot((b.x - rs.x) * aspect, b.y - rs.y) >= b.r + rs.r;
    }
    g_rstick_off_buttons.store(off_buttons, std::memory_order_relaxed);
    g_rstick_off_half.store(off_left_stick_half(rs, aspect), std::memory_order_relaxed);
    g_rstick_moved_on_half.store(off_left_stick_half(unmoved, aspect) && !off_left_stick_half(moved, aspect),
                                 std::memory_order_relaxed);
    made_aspect = aspect, made_scale = s, made_layout = layout, made_swap = swap;
    g_face_swapped.store(swap, std::memory_order_relaxed);
    cur.store(next, std::memory_order_release);
    return buf[next];
}

int env_int(const char* name, int fallback) {
    const char* e = std::getenv(name);
    return e && *e ? std::atoi(e) : fallback;
}

// The layout as the launcher set it (config.txt, which becomes the environment): NX_TOUCH_LAYOUT=A:x,y,r;B:... replaces
// the positions and radii of the named buttons, NX_TOUCH_SIZE (50..160, percent) scales every radius. Read once.
const std::vector<TouchButton>& wonder_buttons() {
    static const std::vector<TouchButton> v = [] {
        std::vector<TouchButton> out(std::begin(kWonder), std::end(kWonder));
        if (const char* e = std::getenv("NX_TOUCH_LAYOUT")) {
            std::string all = e;
            size_t pos = 0;
            while (pos < all.size()) {
                size_t end = all.find(';', pos);
                if (end == std::string::npos) end = all.size();
                std::string item = all.substr(pos, end - pos);
                pos = end + 1;
                size_t colon = item.find(':');
                float x, y, r;
                if (colon == std::string::npos || std::sscanf(item.c_str() + colon + 1, "%f,%f,%f", &x, &y, &r) != 3) continue;
                for (size_t k = 0; k < out.size(); k++)
                    if (item.compare(0, colon, kNames[k]) == 0 && x >= 0 && x <= 1 && y >= 0 && y <= 1 && r > 0.01f && r < 0.3f)
                        out[k].x = x, out[k].y = y, out[k].r = r;
            }
        }
        float scale = float(std::clamp(env_int("NX_TOUCH_SIZE", 100), 50, 160)) / 100.0f;
        for (auto& b : out) b.r *= scale;
        return out;
    }();
    return v;
}

}  // namespace

// NX_TOUCH_SHOW=0 (launcher: On-screen buttons off), or Settings > Controls > On-screen controls off (read live):
// nothing is drawn and touches are ignored, except by the settings screen.
bool touch_enabled() {
    static const bool env_on = [] {
        const char* e = std::getenv("NX_TOUCH_SHOW");
        return !(e && e[0] == '0');
    }();
    return env_on && config_get_bool("input.touch_controls", true);
}

// NX_TOUCH_MIRROR=1 (left-handed): the stick takes the right half of the screen instead of the left.
bool touch_mirrored() {
    static const bool on = [] {
        const char* e = std::getenv("NX_TOUCH_MIRROR");
        return e && e[0] == '1';
    }();
    return on;
}

bool touch_stick_hidden() { return config_get_bool("input.touch_stick_hide", false); }

bool touch_right_stick_fits(float aspect) {
    acnh_buttons(aspect);
    return g_rstick_off_buttons.load(std::memory_order_relaxed) && g_rstick_off_half.load(std::memory_order_relaxed);
}

namespace {
// Whether the player's own move put the right stick on the left stick's half (after acnh_buttons): what
// touch_layout_move noted, or, for a layout saved without that note, where its offset puts it at 100 %.
bool right_stick_put_on_half() {
    return config_get_bool("input.touch_rstick_half", g_rstick_moved_on_half.load(std::memory_order_relaxed));
}
}  // namespace

bool touch_right_stick_default(float aspect) {
    acnh_buttons(aspect);
    return (g_rstick_off_half.load(std::memory_order_relaxed) || right_stick_put_on_half()) &&
           (g_rstick_off_buttons.load(std::memory_order_relaxed) || config_get_bool("input.touch_rstick_kept", false));
}

// NX_TOUCH_OPACITY (10..100, default 85): the drawn buttons' brightness relative to the original look.
float touch_opacity_scale() {
    static const int env = env_int("NX_TOUCH_OPACITY", 0);
    int pct = env ? env : std::atoi(config_get("input.touch_opacity", "60").c_str());
    return float(std::clamp(pct, 10, 100)) / 85.0f;
}

const TouchButton* touch_buttons(size_t& count, float aspect) {
    static const bool wonder = std::strcmp(game::kInfo.id, "wonder") == 0;
    static const bool acnh = std::strcmp(game::kInfo.id, "acnh") == 0;
    if (acnh) {
        const TouchButton* b = acnh_buttons(aspect);
        const bool on = config_get_bool("input.touch_rstick", touch_right_stick_default(aspect));
        count = on ? kAcnhCount : kAcnhRightStick;  // it is the last one
        return b;
    }
    count = wonder ? wonder_buttons().size() : 0;
    return wonder ? wonder_buttons().data() : nullptr;
}

void touch_stick_rest(float aspect, bool mirrored, float& x, float& y, float& r) {
    static const bool acnh = std::strcmp(game::kInfo.id, "acnh") == 0;
    r = 0.12f;
    if (!(aspect > 0.5f && aspect < 5.0f)) aspect = kAcnhAspect;
    float dx = 0.15f * kAcnhAspect, cy = 0.72f;  // in heights from the side edge
    if (acnh) {
        // Beside the d-pad, not over it: its right arrow's outer edge, then the stick's radius and a gap.
        const TouchButton right = acnh_buttons(aspect)[kAcnhDpadRight];
        dx = right.x * aspect + right.r + r + 0.04f;
        cy = std::clamp(right.y - 0.14f, r, 1.0f - r);
    }
    x = mirrored ? 1.0f - dx / aspect : dx / aspect;
    y = cy;
}

// ACNH answers touches in its UI: the software keyboard, menus, dialogue choices, the design editor
// (games/acnh/pointer.cpp). The other games do not.
bool touch_screen_enabled() {
    static const bool acnh = std::strcmp(game::kInfo.id, "acnh") == 0;
    return acnh && config_get_bool("input.touch_screen", true);
}

// A thumb that just misses a button (the middle of the face buttons' diamond too) did nothing before and still does:
// in a menu it would press the item under it.
bool touch_screen_at(float x, float y, float aspect) {
    if (!touch_screen_enabled() || touch_hit(x, y, aspect)) return false;
    size_t n = 0;
    const TouchButton* b = touch_buttons(n, aspect);
    for (size_t k = 0; k < n; k++) {
        if (b[k].button == kTouchRightStick) continue;
        const float missed = b[k].r * kButtonReach + std::max(0.5f * b[k].r, 0.04f);
        if (std::hypot((x - b[k].x) * aspect, y - b[k].y) < missed) return false;
    }
    return true;
}

// The stick starts anywhere in its half, as it always did; what lands in the rest of the screen did nothing, and is the
// game's screen now. A tap in the stick's half reaches the game too, when it lifts (platform_android_input.cpp); only
// drags there do not, unless Smaller stick area leaves them room: the zone then ends a little past the stick's ring
// (touch_stick_rest, which follows the d-pad in the layout editor), from a third of the screen to half of it.
float touch_stick_zone(float aspect) {
    if (!touch_screen_enabled() || !config_get_bool("input.touch_stick_small", false)) return 0.5f;
    if (!(aspect > 0.5f && aspect < 5.0f)) aspect = kAcnhAspect;
    constexpr float kBeyondRing = 0.18f;  // screen heights
    float x, y, r;
    touch_stick_rest(aspect, false, x, y, r);
    return std::clamp((x * aspect + r + kBeyondRing) / aspect, 1.0f / 3.0f, 0.5f);
}

TouchZone touch_zone(float x, float y, float aspect) {
    const float zone = touch_stick_zone(aspect);
    if (touch_mirrored() ? x > 1.0f - zone : x < zone) return TouchZone::Stick;
    return touch_screen_at(x, y, aspect) ? TouchZone::Screen : TouchZone::None;
}

const char* touch_group(size_t index) {
    static const bool acnh = std::strcmp(game::kInfo.id, "acnh") == 0;
    return acnh && index < kAcnhCount ? kAcnhGroups[index] : nullptr;
}

const char* touch_label(size_t index) {
    if (index >= kAcnhCount) return "";
    // kAcnh's first two are A and B: with the Xbox layout they trade buttons, and so letters (acnh_buttons).
    if (index < 2 && g_face_swapped.load(std::memory_order_relaxed)) return kAcnhLabels[1 - index];
    return kAcnhLabels[index];
}

void touch_layout_move(const char* group, float dx, float dy, float aspect) {
    if (!(aspect > 0.5f && aspect < 5.0f)) aspect = kAcnhAspect;
    const bool shown = touch_right_stick_default(aspect);
    const bool was_off_half = g_rstick_off_half.load(std::memory_order_relaxed);
    std::vector<Offset> offsets = parse_layout(config_get("input.touch_layout", ""));
    bool found = false;
    for (Offset& o : offsets)
        if (o.group == group) o.dx += dx, o.dy += dy, found = true;
    if (!found) offsets.push_back({group, dx, dy});
    // Not past the edge: dragging back moves the group at once.
    for (Offset& o : offsets)
        if (o.group == group) clamp_offset(group, aspect, touch_size_scale(), o.dx, o.dy);
    std::string all;
    char item[64];
    for (const Offset& o : offsets) {
        std::snprintf(item, sizeof item, "%s%s:%.4f,%.4f", all.empty() ? "" : ";", o.group.c_str(), o.dx, o.dy);
        all += item;
    }
    config_set("input.touch_layout", all);
    // A right stick shown by default does not vanish when a group and it overlap, which takes nothing from the buttons
    // (touch_hit); apart again, nothing is kept. On the left stick's half only its own move from outside shows it, until
    // one brings it out: a move that stays there, where larger controls put it, says nothing.
    acnh_buttons(aspect);
    const bool off_half = g_rstick_off_half.load(std::memory_order_relaxed);
    if (std::strcmp(group, kAcnhGroups[kAcnhRightStick]) == 0 && (off_half || was_off_half)) {
        const std::string on = off_half ? "0" : "1";
        if (config_get("input.touch_rstick_half", "") != on) config_set("input.touch_rstick_half", on);
    }
    if (!shown) return;
    const std::string kept = g_rstick_off_buttons.load(std::memory_order_relaxed) ? "" : "1";
    if (config_get("input.touch_rstick_kept", "") != kept) config_set("input.touch_rstick_kept", kept);
}

void touch_layout_reset() {
    config_set("input.touch_layout", "");
    for (const char* key : {"input.touch_rstick_kept", "input.touch_rstick_half"})
        if (!config_get(key, "").empty()) config_set(key, "");
}

uint64_t touch_hit(float x, float y, float aspect) {
    size_t n = 0;
    const TouchButton* b = touch_buttons(n, aspect);
    uint64_t best = 0;
    float best_d = 1e9f;
    bool right_stick = false;  // only where no button is: those answer as without it, wherever the player put them
    for (size_t k = 0; k < n; k++) {
        float d = std::hypot((x - b[k].x) * aspect, y - b[k].y) / b[k].r;
        if (b[k].button == kTouchRightStick) right_stick = d < kStickReach;
        else if (d < kButtonReach && d < best_d) best = b[k].button, best_d = d;
    }
    return best ? best : right_stick ? kTouchRightStick : 0;
}

#if !defined(__ANDROID__)
size_t touch_overlay(OverlayShape* out, size_t max) {
    static const bool demo = std::getenv("NX_OVERLAY_DEMO") != nullptr;
    if (!demo) return 0;
    size_t n = 0, k = 0;
    const TouchButton* b = touch_buttons(n);
    for (; k < n && k < max; k++) out[k] = {b[k].x, b[k].y, b[k].r, 0.22f};
    float sx, sy, sr;
    touch_stick_rest(16.0f / 9.0f, false, sx, sy, sr);
    if (k < max) out[k++] = {sx, sy, sr, 0.10f};  // where the stick usually goes
    return k;
}
#endif

}  // namespace nx::plat
