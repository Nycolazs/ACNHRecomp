// Drawn touch controls: the per-game button layout (touch_layout.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

#include "platform.h"

namespace nx::plat {

struct TouchButton {
    float x, y, r;  // centre across the landscape screen (0..1), radius as a fraction of its height
    uint64_t button;
};
// Not a pad button: the right stick's place in a drawn layout (touch_buttons). A finger that lands on it drives the
// right stick (platform_android_input.cpp) from where it went down, r being how far a full push goes.
constexpr uint64_t kTouchRightStick = 1ull << 62;
// The game's layout (count 0: the game handles touch its own way) for a screen of that shape (width / height).
const TouchButton* touch_buttons(size_t& count, float aspect = 16.0f / 9.0f);
// Where the stick's hint is drawn while no thumb is on it (x, y: 0..1 across the screen; r: of its height).
void touch_stick_rest(float aspect, bool mirrored, float& x, float& y, float& r);
// Launcher settings (config.txt NX_TOUCH_*): drawn and accepted at all, stick on the right half, brightness scale.
bool touch_enabled();
bool touch_mirrored();
float touch_opacity_scale();
// Settings > Controls > Hide the stick at rest: its ring is drawn only while a thumb is on it (input.touch_stick_hide).
bool touch_stick_hidden();
// Whether ACNH's right stick has its place free on a screen of that shape, clear of the buttons and of the left stick's
// half: on by default if so (Settings > Controls > Right stick, input.touch_rstick). A layout the player made, larger
// controls or a narrow screen may leave it none.
bool touch_right_stick_fits(float aspect);
// Whether it is on unless the player chose: it fits, or what keeps it from fitting is the player's doing in the layout
// editor. A button over it: one of them was moved there while it was on (input.touch_rstick_kept, never the setting
// itself). The left stick's half: a move of the right stick itself put it there, not larger controls
// (input.touch_rstick_half). touch_layout_reset takes both away.
bool touch_right_stick_default(float aspect);
// Settings > Controls > Touch the game's screen (input.touch_screen; ACNH only), and whether a touch at (x, y) may go
// there: on no drawn control, and not so close to a button that the thumb meant it.
bool touch_screen_enabled();
bool touch_screen_at(float x, float y, float aspect);
// Where a finger that landed on no drawn control goes: the (left) stick, the game's touch screen, or nowhere.
enum class TouchZone { None, Stick, Screen };
TouchZone touch_zone(float x, float y, float aspect);
// How far across the screen the stick's zone goes (0..1; from the right edge when mirrored): half of it, or less with
// Settings > Controls > Smaller stick area (input.touch_stick_small).
float touch_stick_zone(float aspect);
// The layout editor (settings.cpp): the group a button of touch_buttons() moves with ("FACE", "DPAD", "L", ...; nullptr:
// the game's layout cannot be edited), and moving a group by (dx, dy) screen heights on a screen of that shape (input.touch_layout, not saved).
const char* touch_group(size_t index);
const char* touch_label(size_t index);  // "A", "ZR", "+"; "" for the d-pad and the gear
void touch_layout_move(const char* group, float dx, float dy, float aspect);
void touch_layout_reset();  // every group back; the player's Right stick setting stays
// The button under (x, y) (0..1 across the screen; aspect = width / height), kTouchRightStick if only the right stick
// is, or 0.
uint64_t touch_hit(float x, float y, float aspect);

}  // namespace nx::plat
