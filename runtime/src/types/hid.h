// nn::hid's states, as the game reads them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

struct AnalogStickState {
    int32_t x;
    int32_t y;
};

// NpadFullKeyState, NpadJoyDualState, NpadHandheldState and the others
struct NpadState {
    int64_t sampling_number;
    uint64_t buttons;
    AnalogStickState analog_stick_l;
    AnalogStickState analog_stick_r;
    uint32_t attributes;  // bit 0: connected
    uint8_t _pad_24[0x4];
};
static_assert(offsetof(NpadState, analog_stick_l) == 0x10);
static_assert(offsetof(NpadState, attributes) == 0x20);
static_assert(sizeof(NpadState) == 0x28);

struct MouseState {
    int64_t sampling_number;
    int32_t x;
    int32_t y;
    int32_t delta_x;
    int32_t delta_y;
    int32_t wheel_delta_x;
    int32_t wheel_delta_y;
    uint32_t buttons;
    uint32_t attributes;
};
static_assert(sizeof(MouseState) == 0x28);

struct KeyboardState {
    int64_t sampling_number;
    uint32_t modifiers;
    uint32_t attributes;  // bit 0: connected
    uint8_t keys[32];  // a bit per USB usage
};
static_assert(offsetof(KeyboardState, keys) == 0x10);

struct DebugPadState {
    int64_t sampling_number;
    uint32_t attributes;
    uint32_t buttons;
    AnalogStickState analog_stick_l;
    AnalogStickState analog_stick_r;
};
static_assert(sizeof(DebugPadState) == 0x20);

struct TouchState {
    uint64_t delta_time;
    uint32_t attributes;  // 1: start, 2: end
    uint32_t finger_id;
    int32_t x;  // 1280x720 screen; past it beside (or above and below) the 16:9 UI of another aspect
    int32_t y;
    uint32_t diameter_x;
    uint32_t diameter_y;
    uint32_t rotation_angle;
    uint8_t _reserved_24[0x4];
};
static_assert(offsetof(TouchState, x) == 0x10);
static_assert(sizeof(TouchState) == 0x28);

template <int N>
struct TouchScreenState {
    int64_t sampling_number;
    int32_t count;
    uint8_t _reserved_c[0x4];
    TouchState touches[N];
};
static_assert(offsetof(TouchScreenState<1>, touches) == 0x10);

struct VibrationDeviceInfo {
    uint32_t device_type;  // 1: linear resonant actuator
    uint32_t position;  // 1: left
};

struct VibrationValue {
    float amplitude_low;
    float frequency_low;
    float amplitude_high;
    float frequency_high;
};

struct NpadControllerColor {
    uint32_t main;  // RGBA8
    uint32_t sub;
};

struct ControllerSupportResultInfo {
    int8_t player_count;
    uint8_t _pad_1[0x3];
    uint32_t selected_id;
};

}  // namespace nx
