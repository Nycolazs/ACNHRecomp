// ACNH's drawn touch controls (runtime/src/touch_layout.cpp): the right stick on by default only where it is clear of
// the buttons and of the stick's half, buttons and saved layouts as without it; and where
// a touch on no control goes. Exit 0 when all pass.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <nx/game.h>

#include "config.h"
#include "touch_layout.h"

// What touch_layout.cpp reads: the game's id and the settings (config.cpp's, without the file).
namespace nx {
namespace game {
const Info kInfo = {"acnh", "Animal Crossing: New Horizons", 0, "", ""};
}

static std::map<std::string, std::string> g_config;
std::string config_get(const std::string& key, const std::string& fallback) {
    auto it = g_config.find(key);
    return it == g_config.end() ? fallback : it->second;
}
int config_get_int(const std::string& key, int fallback) {
    auto it = g_config.find(key);
    return it == g_config.end() ? fallback : std::atoi(it->second.c_str());
}
bool config_get_bool(const std::string& key, bool fallback) {
    auto it = g_config.find(key);
    return it == g_config.end() || it->second.empty() ? fallback : it->second == "1" || it->second == "true";
}
void config_set(const std::string& key, const std::string& value) { g_config[key] = value; }
}  // namespace nx

using namespace nx::plat;

static int g_failed = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_failed++;                                              \
        }                                                            \
    } while (0)

static const TouchButton* right_stick(const TouchButton* b, size_t n) {
    for (size_t k = 0; k < n; k++)
        if (b[k].button == kTouchRightStick) return &b[k];
    return nullptr;
}

static void set(const char* key, const char* value) { nx::config_set(key, value); }
static void unset(const char* key) { nx::g_config.erase(key); }

// What the buttons alone answer at (x, y): touch_hit as it was before the right stick.
static uint64_t button_hit(float x, float y, float aspect) {
    size_t n = 0;
    const TouchButton* b = touch_buttons(n, aspect);
    uint64_t best = 0;
    float best_d = 1e9f;
    for (size_t k = 0; k < std::min<size_t>(n, 15); k++) {
        const float d = std::hypot((x - b[k].x) * aspect, y - b[k].y) / b[k].r;
        if (d < 1.35f && d < best_d) best = b[k].button, best_d = d;
    }
    return best;
}

// Every point that hit a button, or (the left half) the stick, still does; the right stick takes only the rest.
static void check_hits(float aspect, bool left_half) {
    int stolen = 0, half = 0;
    for (float y = 0.005f; y < 1; y += 0.01f)
        for (float x = 0.0025f; x < 1; x += 0.005f) {
            const uint64_t was = button_hit(x, y, aspect), is = touch_hit(x, y, aspect);
            if (was ? is != was : is && is != kTouchRightStick) stolen++;
            if (!was && is && x < 0.5f) half++;
        }
    CHECK(stolen == 0);
    if (left_half) CHECK(half == 0);
}

int main() {
    const float a = 16.0f / 9.0f;
    const float aspects[] = {1.1f, 4.0f / 3.0f, 16.0f / 10.0f, a, 2.0f, 20.0f / 9.0f, 21.0f / 9.0f};

    // Not set: the right stick is there exactly where it fits, and then it takes nothing from a button or the stick.
    for (const char* size : {"50", "75", "100", "125", "150"})
        for (float aspect : aspects) {
            set("input.touch_size", size);
            size_t n = 0;
            const TouchButton* b = touch_buttons(n, aspect);
            const TouchButton* rs = right_stick(b, n);
            CHECK(n == (touch_right_stick_fits(aspect) ? 16u : 15u));
            CHECK((rs != nullptr) == touch_right_stick_fits(aspect));
            check_hits(aspect, true);
            if (!rs) continue;
            CHECK(touch_hit(rs->x, rs->y, aspect) == kTouchRightStick);
            CHECK((1 - rs->x) * aspect >= rs->r && rs->y - rs->r >= 0 && rs->y + rs->r <= 1);
            for (size_t k = 0; k < n; k++) {
                if (&b[k] == rs) continue;
                CHECK(std::hypot((b[k].x - rs->x) * aspect, b[k].y - rs->y) >= b[k].r + rs->r);
                CHECK(touch_hit(b[k].x, b[k].y, aspect) == b[k].button);
            }
        }
    unset("input.touch_size");
    for (float aspect : aspects) CHECK(touch_right_stick_fits(aspect) == (aspect > 1.3f));
    set("input.touch_size", "150");
    CHECK(!touch_right_stick_fits(a));
    unset("input.touch_size");

    // The setting decides over that; off, the layout ends before the right stick and nothing answers there.
    size_t n = 0;
    const TouchButton at = *right_stick(touch_buttons(n, a), 16);
    set("input.touch_rstick", "0");
    touch_buttons(n, a);
    CHECK(n == 15 && touch_hit(at.x, at.y, a) == 0);
    unset("input.touch_rstick");

    // A layout saved before the right stick, its face buttons where the right stick goes: the buttons are where they
    // were, and there is no right stick, unless it is turned on: then a button it overlaps comes first.
    set("input.touch_layout", "FACE:-0.3000,0.0000;L:0.1000,0.2000");
    const TouchButton* b = touch_buttons(n, a);
    CHECK(n == 15);
    CHECK(std::fabs((b[0].x - 0.915f) * a + 0.3f) < 1e-3f && std::fabs(b[0].y - 0.700f) < 1e-4f);
    CHECK(std::fabs(b[6].y - 0.290f) < 1e-4f);
    check_hits(a, true);
    set("input.touch_rstick", "1");
    touch_buttons(n, a);
    CHECK(n == 16);
    check_hits(a, false);
    unset("input.touch_rstick");
    unset("input.touch_layout");

    // Every group in the layout editor (settings.cpp reads touch_group for each button), the right stick its own.
    b = touch_buttons(n, a);
    for (size_t k = 0; k < n; k++) CHECK(touch_group(k) != nullptr);
    touch_layout_move("RSTICK", -0.1f, -0.1f, a);
    b = touch_buttons(n, a);
    const TouchButton* moved = right_stick(b, n);
    CHECK(moved && std::fabs((moved->x - at.x) * a + 0.1f) < 1e-3f && std::fabs(moved->y - at.y + 0.1f) < 1e-3f);
    CHECK(std::fabs(b[0].x - 0.915f) < 1e-4f);  // A stays
    // Dragged over it, the face buttons do not make it vanish.
    touch_layout_move("FACE", -0.3f, 0.0f, a);
    touch_buttons(n, a);
    CHECK(n == 16);
    touch_layout_move("RSTICK", 5.0f, 0.9f, a);  // not off the screen
    moved = right_stick(touch_buttons(n, a), 16);
    CHECK(moved && (1 - moved->x) * a - moved->r >= -1e-4f && moved->y + moved->r <= 1 + 1e-4f);
    touch_layout_reset();

    // Its edits never write the player's setting. Reset takes away what they kept, so larger controls leave the right
    // stick out again, and with it none of the left half; a choice the player made stays, on or off.
    auto count = [&] { touch_buttons(n, a); return n; };
    CHECK(nx::config_get("input.touch_rstick", "unset") == "unset");
    CHECK(!touch_right_stick_default(1.1f) && touch_right_stick_default(a));
    for (const char* group : {"L", "FACE", "RSTICK"}) {
        touch_layout_move(group, -0.3f, 0.0f, a);
        CHECK(count() == 16);  // in view while it is arranged
        touch_layout_reset();
        set("input.touch_size", "150");
        CHECK(count() == 15);
        check_hits(a, true);
        unset("input.touch_size");
        CHECK(count() == 16);
    }
    touch_layout_move("L", 0.01f, 0.0f, a);  // not near it: nothing is kept, with no reset either
    set("input.touch_size", "150");
    CHECK(count() == 15);
    unset("input.touch_size");
    touch_layout_move("FACE", -0.3f, 0.0f, a);  // over it and back
    CHECK(touch_right_stick_default(a) && !touch_right_stick_fits(a));
    touch_layout_move("FACE", 0.3f, 0.0f, a);
    CHECK(nx::config_get("input.touch_rstick_kept", "").empty());
    touch_layout_reset();
    // With no reset: what was kept over a button does not let larger controls put it on the left half; only a move of
    // its own, or the player's choice, does. Back at 100 % it is there, over the button still.
    touch_layout_move("FACE", -0.3f, 0.0f, a);
    CHECK(nx::config_get("input.touch_rstick_kept", "") == "1" && count() == 16);
    set("input.touch_size", "150");
    CHECK(count() == 15 && !touch_right_stick_default(a));
    check_hits(a, true);
    set("input.touch_rstick", "1");
    CHECK(count() == 16);
    unset("input.touch_rstick");
    unset("input.touch_size");
    CHECK(count() == 16);
    for (float aspect : aspects)
        for (const char* size : {"50", "75", "100", "125", "150"}) {
            set("input.touch_size", size);
            check_hits(aspect, true);
        }
    unset("input.touch_size");
    touch_layout_reset();
    touch_layout_move("RSTICK", -0.4f, -0.1f, a);  // onto the left half: there, at any size
    CHECK(touch_right_stick_default(a) && !touch_right_stick_fits(a) && count() == 16);
    set("input.touch_size", "150");
    CHECK(count() == 16);
    unset("input.touch_size");
    check_hits(a, false);
    touch_layout_move("RSTICK", 0.4f, 0.1f, a);  // and back: not any more
    CHECK(touch_right_stick_fits(a) && count() == 16);
    set("input.touch_size", "150");
    CHECK(count() == 15);
    unset("input.touch_size");
    for (int k = 0; k < 40; k++) touch_layout_move("RSTICK", -0.01f, 0.0f, a);  // in small steps, as a finger drags it
    CHECK(!touch_right_stick_fits(a) && count() == 16);
    set("input.touch_size", "150");
    CHECK(count() == 16);
    touch_layout_reset();  // at that size
    CHECK(count() == 15);
    check_hits(a, true);
    unset("input.touch_size");
    CHECK(touch_right_stick_fits(a) && count() == 16);

    // A move that leaves it outside, however small, does not let larger controls put it on that half; the player's
    // choice does, and a move there says nothing more: without it, it is out again.
    for (float dx : {-0.01f, 0.01f}) {
        touch_layout_move("RSTICK", dx, 0.0f, a);
        CHECK(count() == 16);
        set("input.touch_size", "150");
        CHECK(count() == 15);
        check_hits(a, true);
        set("input.touch_rstick", "1");
        CHECK(count() == 16);
        touch_layout_move("RSTICK", dx, 0.0f, a);
        set("input.touch_rstick", "0");
        CHECK(count() == 15);
        unset("input.touch_rstick");
        CHECK(count() == 15);
        check_hits(a, true);
        unset("input.touch_size");
        CHECK(count() == 16);
        set("input.touch_rstick", "0");
        CHECK(count() == 15);
        unset("input.touch_rstick");
        touch_layout_reset();
    }

    // Saved layouts without the note. With no RSTICK (from before the right stick), as any other; with one, its place
    // at 100 % tells a move onto that half from larger controls.
    struct {
        const char* layout;
        unsigned at_100, at_150;
    } const saved[] = {{"", 16, 15},
                       {"L:0.1000,0.2000;DPAD:0.0500,-0.0500", 16, 15},
                       {"RSTICK:-0.0100,0.0000", 16, 15},
                       {"L:0.1000,0.2000;RSTICK:0.0100,0.0000", 16, 15},
                       {"RSTICK:-0.4000,-0.1000", 16, 16}};
    for (const auto& l : saved) {
        set("input.touch_layout", l.layout);
        CHECK(nx::config_get("input.touch_rstick_half", "").empty());
        CHECK(count() == l.at_100);
        if (l.at_150 == 15) check_hits(a, true);
        set("input.touch_size", "150");
        CHECK(count() == l.at_150);
        if (l.at_150 == 15) check_hits(a, true);
        unset("input.touch_size");
    }
    touch_layout_reset();
    CHECK(touch_right_stick_fits(a) && count() == 16);
    for (const char* chosen : {"0", "1"}) {
        set("input.touch_rstick", chosen);
        touch_layout_move("FACE", -0.3f, 0.0f, a);
        touch_layout_reset();
        CHECK(nx::config_get("input.touch_rstick", "") == chosen);
        set("input.touch_size", "150");
        CHECK(count() == (*chosen == '1' ? 16u : 15u));
        unset("input.touch_size");
    }
    unset("input.touch_rstick");
    CHECK(count() == 16);

    // A touch on no control. The stick's half is all of it, as before; beyond it, the game's screen, but nothing just
    // beside a button, the middle of the diamond included. Touch the game's screen off: nothing there, as before.
    for (const char* on : {"1", "0"})
        for (const char* size : {"50", "100", "150"})
            for (float aspect : aspects) {
                set("input.touch_screen", on);
                set("input.touch_size", size);
                CHECK(touch_screen_enabled() == (*on == '1'));
                CHECK(touch_stick_zone(aspect) == 0.5f);
                for (float y = 0.01f; y < 1; y += 0.02f) {
                    for (float x = 0.005f; x < 0.5f; x += 0.01f) CHECK(touch_zone(x, y, aspect) == TouchZone::Stick);
                    for (float x = 0.505f; x < 1; x += 0.01f) {
                        const TouchZone z = touch_zone(x, y, aspect);
                        CHECK(z == (touch_screen_at(x, y, aspect) ? TouchZone::Screen : TouchZone::None));
                        if (*on == '0' || touch_hit(x, y, aspect)) CHECK(z == TouchZone::None);
                    }
                }
                b = touch_buttons(n, aspect);
                CHECK(!touch_screen_at((b[0].x + b[3].x) / 2, b[0].y, aspect));      // the diamond's middle
                CHECK(!touch_screen_at((b[13].x + b[14].x) / 2, b[13].y, aspect));  // the d-pad's
            }
    set("input.touch_screen", "1");
    unset("input.touch_size");
    CHECK(touch_zone(0.6f, 0.4f, a) == TouchZone::Screen);
    CHECK(touch_screen_at(0.4f, 0.5f, a));  // where a tap on the stick's half goes
    // Smaller stick area: its ring still in it, at least a third of the screen; only with the touch screen on.
    set("input.touch_stick_small", "1");
    for (float aspect : aspects) {
        const float zone = touch_stick_zone(aspect);
        float sx, sy, sr;
        touch_stick_rest(aspect, false, sx, sy, sr);
        CHECK(zone > 0.333f && zone <= 0.5f);
        CHECK(sx + sr / aspect <= zone);
        CHECK(touch_zone(zone - 0.01f, 0.5f, aspect) == TouchZone::Stick);
    }
    CHECK(touch_stick_zone(a) < 0.48f && touch_zone(0.48f, 0.5f, a) == TouchZone::Screen);
    set("input.touch_screen", "0");
    CHECK(touch_stick_zone(a) == 0.5f);
    unset("input.touch_screen");
    unset("input.touch_stick_small");
    CHECK(touch_screen_enabled());

    // Hide the stick at rest: off unless set.
    CHECK(!touch_stick_hidden());
    set("input.touch_stick_hide", "1");
    CHECK(touch_stick_hidden());

    if (g_failed) std::printf("%d check(s) failed\n", g_failed);
    else std::printf("touch_layout: all checks passed\n");
    return g_failed ? 1 : 0;
}
