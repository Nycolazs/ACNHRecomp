// Shared between the Android platform files (platform_android*.cpp).
#pragma once

#include <android/input.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <jni.h>

#include <string>
#include <vector>

namespace nx::plat {

ANativeWindow* android_window();                   // platform_android.cpp: the current window, or null
void driver_trial_left();                          // platform_android.cpp: this start says nothing of the GPU driver
JavaVM* java_vm();                                 // platform_android.cpp; null before android_main
// platform_android_rumble.cpp: the controller (its device id) the player used last, whose motors plat::rumble drives
// (-1: the touch screen; nothing vibrates), and whether the app has the focus and is resumed: nothing vibrates unless
// both are (a pause may keep the focus).
void rumble_device(int32_t device);
void rumble_focused(bool focused);
void rumble_resumed(bool resumed);
int32_t on_input(android_app*, AInputEvent* e);    // platform_android_input.cpp: the glue's input callback
// platform_android_input.cpp: the app lost the focus or was paused: no touch, button or stick is held any more.
void input_lost();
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
