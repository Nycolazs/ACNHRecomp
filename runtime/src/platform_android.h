// Shared between the Android platform files (platform_android*.cpp).
#pragma once

#include <android/input.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>

#include <string>
#include <vector>

namespace nx::plat {

ANativeWindow* android_window();                   // platform_android.cpp: the current window, or null
int32_t on_input(android_app*, AInputEvent* e);    // platform_android_input.cpp: the glue's input callback
// platform_android_input.cpp: the touches the settings screen took that ended, counted; whether one is on it now.
uint64_t ui_taps();
bool ui_finger_down();
// A physical game controller (android.view.InputDevice): its device id, as input events name it, and its ids and name.
struct GamepadInfo {
    int32_t id;
    int vendor, product;
    std::string name;
};
// platform_android_input.cpp, every 2 s from android_main: the controllers connected. One hides the touch controls;
// the first names controller_name / controller_kind (the settings screen, the button icons).
void set_gamepads(std::vector<GamepadInfo> pads);

}  // namespace nx::plat
