// Builds without Dear ImGui (or a platform without SDL3 yet): no settings screen; config.ini still applies.
#include "ui/amiibo_importer.h"
#include "ui/ui.h"

namespace nx::ui {

void ui_vulkan_ready(PFN_vkGetInstanceProcAddr, VkInstance, VkPhysicalDevice, VkDevice, uint32_t, VkQueue, bool) {}
void ui_set_rotation(int) {}
void ui_record(VkCommandBuffer, VkImage, VkFormat, VkExtent2D) {}
void ui_notice(const std::string&, float) {}
bool ui_quit_pending() { return false; }
void ui_screenshot_saved(const std::string&) {}
void ui_swapchain_changed() {}
void ui_picture_shown() {}
void ui_shutdown() {}
void ui_event(const SDL_Event&) {}
bool ui_pad(uint64_t, int32_t, int32_t, uint64_t) { return false; }
uint64_t ui_key_buttons(int) { return 0; }
uint64_t ui_filter_game_buttons(uint64_t buttons, bool) { return buttons; }
bool ui_visible() { return false; }
void ui_toggle() {}
void ui_open_online() {}
void ui_must_quit() {}
bool ui_touch(float, float, bool) { return false; }
bool ui_text_field() { return false; }
bool ui_wants_mouse() { return false; }
void ui_text_input(const char*) {}
void ui_text_key(TextKey) {}
void amiibo_importer_poll() {}

}  // namespace nx::ui
