// The settings screen: Dear ImGui drawn over the presented picture (ui.cpp), with the pages in settings.cpp.
//
// Threads: the platform's main thread owns SDL events and the pad; the presenter draws. Events and pad edges are
// queued by the main thread (ui_event, ui_pad) and turned into ImGui input on the presenter's thread (ui_record), so
// ImGui is only ever touched by one thread.
#pragma once

#include <cstdint>
#include <string>

#include <vulkan/vulkan.h>

union SDL_Event;

namespace nx::ui {

// Presenter (nvn_vk.cpp), its thread.
void ui_vulkan_ready(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical, VkDevice device,
                     uint32_t family, VkQueue queue, bool dynamic_rendering);
// After the frame reached the swapchain image (left in PRESENT_SRC_KHR), before the command buffer is submitted.
void ui_set_rotation(int quarter_turns);  // the swapchain's preTransform, as quarter turns (Android)
void ui_record(VkCommandBuffer cb, VkImage image, VkFormat format, VkExtent2D extent);
void ui_picture_shown();      // the game's first frame with something on it was presented (the startup hint follows)
void ui_swapchain_changed();  // the swapchain's images were destroyed: drop their views
void ui_shutdown();

// Platform, main thread.
void ui_event(const SDL_Event& e);               // every SDL event (keys, mouse, text, gamepad)
// The pad as the game would see it this tick (NpadButton bits, sticks): the menu's toggle combo and navigation.
// Returns true when the menu has the input: the game must then see a neutral pad.
// own_keys: the buttons only held with keys it acts on by itself (ui_key_buttons). They count for the toggle combo
// but not for the navigation: one tap of Space activated an item as a key and, later, again as A.
bool ui_pad(uint64_t buttons, int32_t lx, int32_t ly, uint64_t own_keys = 0);
// The buttons (NpadButton bits) that do in the settings screen what this key (SDL_Scancode) already does there: the
// screen must not get both. Any other button does its own thing there, whichever key it is set to (Tab as A). The
// arrows are none of these: the screen goes by their D-pad buttons only.
uint64_t ui_key_buttons(int scancode);
// Hold Plus/Minus briefly so the settings shortcut can consume them before the game sees them.
uint64_t ui_filter_game_buttons(uint64_t buttons, bool captured);
bool ui_visible();
// A text field has the keyboard: its keys type there and must not drive the pad (Shift is B, which would close the menu).
bool ui_text_field();
// The mouse is over a mod's window: not a finger on the console's screen.
bool ui_wants_mouse();
void ui_toggle();
void ui_open_online();  // the settings screen, on its Online page: from any thread
void ui_must_quit();    // any thread: the save was swapped under the game; the settings screen opens and only offers to quit
// Any thread: a short message over the game for a few seconds (the screenshot key: "Screenshot saved: <file>").
void ui_notice(const std::string& text, float seconds = 2.5f);
bool ui_quit_pending();  // ui_must_quit was called, or the settings screen swapped the save itself (or is doing it)
void ui_screenshot_saved(const std::string& file);
// Touch screens (Android): one finger as the mouse, in pixels of the presented image. Returns true when the menu
// took the touch (it is open): the game must not see it.
bool ui_touch(float x, float y, bool down);
// The phone's system keyboard (Android: platform_android.cpp, TextInput.java), any thread, while ui_text_field(): text
// typed at the field's cursor (UTF-8), and the keys that edit it (each pressed and released).
enum class TextKey { Backspace, Delete, Enter };
void ui_text_input(const char* utf8);
void ui_text_key(TextKey key);

}  // namespace nx::ui
