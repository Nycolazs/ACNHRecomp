// Shared between the Android platform files (platform_android*.cpp).
#pragma once

#include <android/input.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <jni.h>

namespace nx::plat {

ANativeWindow* android_window();                   // platform_android.cpp: the current window, or null
JavaVM* java_vm();                                 // platform_android.cpp; null before android_main
// platform_android_rumble.cpp: the controller (its device id) the player used last, whose motors plat::rumble drives
// (-1: the touch screen; nothing vibrates), and whether the app is in front (no vibration otherwise).
void rumble_device(int32_t device);
void rumble_active(bool active);
int32_t on_input(android_app*, AInputEvent* e);    // platform_android_input.cpp: the glue's input callback
// platform_android_input.cpp: the app lost the focus or was paused: no touch, button or stick is held any more.
void input_lost();
// platform_android_input.cpp: the touches the settings screen took that ended, counted; whether one is on it now.
uint64_t ui_taps();
bool ui_finger_down();

}  // namespace nx::plat
