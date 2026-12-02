// The settings screen's frame: Dear ImGui over the presented picture (ui.h). The pages are in settings.cpp.
//
// Drawn with dynamic rendering straight into the swapchain image after the game's frame was blitted there, so it
// costs nothing while closed and needs no extra image. Input does not go through ImGui's SDL backend (it calls SDL
// from the thread that draws, and SDL wants its video calls on the main thread on macOS): the main thread queues
// what happened and this file feeds ImGui on the presenter's thread.
//
// Size: everything is laid out in "design pixels" for a 1280x720 window and scaled by the window's size, so the
// same screen reads the same on a 13" laptop, a 4K monitor or (later) a phone; below an aspect of 1.2 the pages
// stack vertically (settings.cpp).
#include "ui/ui.h"

#if !defined(__ANDROID__)
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"  // the edited field's text (typing_preview)
#include "backends/imgui_impl_vulkan.h"

#include <nx/runtime.h>

#include "config.h"
#include "mods.h"
#include "platform.h"
#include "ui/i18n.h"
#include "ui/settings.h"
#include "ui/theme.h"
#include "ui/ui_internal.h"

#include "Fredoka-600.inc"  // CMakeLists.txt: assets/fonts compiled in
#include "Nunito-700.inc"
#include "Lucide-launcher.inc"

namespace nx::nvn {
std::mutex& vk_queue_mutex();  // nvn_vk.cpp: held around every use of the game's queue
int hdr_ui_params(float& ui_nits, bool& gamma22);  // nvn_present.cpp: 0 SDR, 1 scRGB, 2 HDR10
void screenshot_request(const std::string& stem = std::string());  // nvn_screenshot.cpp: F12
uint64_t ffx_fg_presents();                        // nvn_temporal.cpp: AMD frame generation's presents, 0 when off
}  // namespace nx::nvn

namespace nx::ui {

namespace {

// ---- input queue (main thread -> presenter) -------------------------------------------------------------------

struct Input {
    // MouseAt: x, y as fractions of the window (SDL's mouse is in points; the screen's pixels per point differ from
    // one display to another, and the window can move between them), made pixels of the UI's image when fed.
    enum Kind { Key, Char, MousePos, MouseAt, MouseButton, Wheel, Focus } kind;
    int key = 0;  // ImGuiKey or mouse button
    bool down = false;
    float x = 0, y = 0;
    char text[32] = {};
};

std::mutex g_in_lock;
std::deque<Input> g_in;
std::atomic<bool> g_visible{std::getenv("NX_UI_OPEN") != nullptr};  // NX_UI_OPEN=1: open from the start (tests)
std::atomic<bool> g_first_hint{true};  // the "F1: settings" hint at startup
std::atomic<bool> g_hdr_panel{false};  // F2: the HDR settings over the game (settings.cpp hdr_panel_draw), mouse only
// A short message over the game (ui_notice: "Screenshot saved"), shown for a few seconds from when it was set.
std::mutex g_notice_lock;
std::string g_notice;
std::atomic<int64_t> g_notice_ns{0};
std::atomic<float> g_notice_seconds{2.5f};
int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::atomic<int64_t> g_picture_ns{0};  // when the game's first picture was shown: the hint's clock starts there
std::atomic<bool> g_capture{false};     // a key binding is being chosen (settings.cpp)
std::atomic<int> g_captured{0};
std::atomic<bool> g_text_field{false};  // a text field has the keyboard (ui_text_field)
std::atomic<bool> g_wants_mouse{false};  // it is over a window (ui_wants_mouse)

void push(const Input& in) {
    std::lock_guard lk(g_in_lock);
    if (g_in.size() < 512) g_in.push_back(in);
}

#if !defined(__ANDROID__)
// The keys' names in the player's keyboard layout, by scancode, for the Controls page (ui_key_label). The bindings are
// key positions named as on a US keyboard: a German keyboard's Y is the "Z" key, an AZERTY's A the "Q" key. SDL's
// keymap is the main thread's, so the names are read there (ui_event) and the pages take them under the lock.
std::mutex g_key_names_lock;
std::vector<std::string> g_key_names;  // "" where SDL has no name

void read_key_names() {
    std::vector<std::string> names(SDL_SCANCODE_COUNT);
    for (int sc = 1; sc < SDL_SCANCODE_COUNT; sc++)
        if (const char* n = SDL_GetKeyName(SDL_GetKeyFromScancode(SDL_Scancode(sc), SDL_KMOD_NONE, false)); n)
            names[sc] = n;
    std::lock_guard lk(g_key_names_lock);
    g_key_names = std::move(names);
}

Input mouse_at(SDL_WindowID id, float x, float y) {
    int w = 0, h = 0;
    SDL_Window* win = SDL_GetWindowFromID(id);
    if (!win || !SDL_GetWindowSize(win, &w, &h) || w <= 0 || h <= 0) return {Input::MousePos, 0, false, x, y};
    return {Input::MouseAt, 0, false, x / float(w), y / float(h)};
}

ImGuiKey imgui_key(SDL_Scancode sc) {
    switch (sc) {
        case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
        case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
        case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
        case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
        case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
        case SDL_SCANCODE_PAGEUP: return ImGuiKey_PageUp;
        case SDL_SCANCODE_PAGEDOWN: return ImGuiKey_PageDown;
        case SDL_SCANCODE_HOME: return ImGuiKey_Home;
        case SDL_SCANCODE_END: return ImGuiKey_End;
        case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
        case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
        case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
        case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
        case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
        case SDL_SCANCODE_ESCAPE: return ImGuiKey_Escape;
        case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
        case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
        case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
        case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
        case SDL_SCANCODE_A: return ImGuiKey_A;
        case SDL_SCANCODE_C: return ImGuiKey_C;
        case SDL_SCANCODE_V: return ImGuiKey_V;
        case SDL_SCANCODE_X: return ImGuiKey_X;
        default: return ImGuiKey_None;
    }
}
#endif

// ---- Vulkan ---------------------------------------------------------------------------------------------------

struct Vk {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkQueue queue = VK_NULL_HANDLE;
    PFN_vkCreateImageView CreateImageView = nullptr;
    PFN_vkDestroyImageView DestroyImageView = nullptr;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
    PFN_vkCmdBeginRendering CmdBeginRendering = nullptr;
    PFN_vkCmdEndRendering CmdEndRendering = nullptr;
    // Without dynamic rendering (the Adreno 6xx's own Vulkan 1.1 driver): a render pass and a framebuffer per image.
    PFN_vkCreateRenderPass CreateRenderPass = nullptr;
    PFN_vkDestroyRenderPass DestroyRenderPass = nullptr;
    PFN_vkCreateFramebuffer CreateFramebuffer = nullptr;
    PFN_vkDestroyFramebuffer DestroyFramebuffer = nullptr;
    PFN_vkCmdBeginRenderPass CmdBeginRenderPass = nullptr;
    PFN_vkCmdEndRenderPass CmdEndRenderPass = nullptr;
    bool dynamic = true;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
} g_vk;

bool g_vk_ok = false;           // functions loaded
bool g_imgui_ok = false;        // ImGui's Vulkan backend initialized
VkFormat g_format = VK_FORMAT_UNDEFINED;
std::map<VkImage, VkImageView> g_views;
VkRenderPass g_pass = VK_NULL_HANDLE;                   // render pass mode: loads and stores the swapchain image
std::map<VkImage, std::pair<VkFramebuffer, VkExtent2D>> g_framebuffers;

VkRenderPass make_pass(VkFormat format) {
    VkAttachmentDescription a{};
    a.format = format;
    a.samples = VK_SAMPLE_COUNT_1_BIT;
    a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 1;
    ci.pAttachments = &a;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    VkRenderPass rp = VK_NULL_HANDLE;
    g_vk.CreateRenderPass(g_vk.device, &ci, nullptr, &rp);
    return rp;
}

PFN_vkVoidFunction load_raw(const char* name) {
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(g_vk.gipa(g_vk.instance, "vkGetDeviceProcAddr"));
    if (PFN_vkVoidFunction f = gdpa ? gdpa(g_vk.device, name) : nullptr) return f;
    return g_vk.gipa(g_vk.instance, name);
}

// The queue is the game's: the replay thread submits and the presenter thread presents on it, both under
// nvn::vk_queue_mutex(). ImGui's backend submits its font upload and waits for the queue (or the device) to idle on
// its own: without the lock that raced the presenter's vkQueuePresentKHR (Vulkan wants a queue externally
// synchronized) and lost the device when the settings screen opened (#36).
PFN_vkQueueSubmit g_raw_submit = nullptr;
PFN_vkQueueWaitIdle g_raw_queue_idle = nullptr;
PFN_vkDeviceWaitIdle g_raw_device_idle = nullptr;

VKAPI_ATTR VkResult VKAPI_CALL locked_submit(VkQueue q, uint32_t n, const VkSubmitInfo* si, VkFence f) {
    std::lock_guard lk(nvn::vk_queue_mutex());
    return g_raw_submit(q, n, si, f);
}
VKAPI_ATTR VkResult VKAPI_CALL locked_queue_idle(VkQueue q) {
    std::lock_guard lk(nvn::vk_queue_mutex());
    return g_raw_queue_idle(q);
}
VKAPI_ATTR VkResult VKAPI_CALL locked_device_idle(VkDevice d) {
    std::lock_guard lk(nvn::vk_queue_mutex());
    return g_raw_device_idle(d);
}

// HDR swapchain (nvn_present.cpp hdr_ui_params): ImGui writes sRGB-encoded colours, which scRGB takes as linear light
// at 80 nits (light, washed out) and HDR10 as PQ (wrong). ImGui 1.91 has no custom shaders, but it makes its modules
// through this loader: its fragment module becomes tools/shaders/hdr/imgui_hdr.frag, with the brightness, the output
// and the gamma as the defaults of its specialization constants 0, 1, 2. Made again when they change (init_imgui).
struct UiHdr {
    int mode = 0;  // 0 SDR, 1 scRGB, 2 HDR10
    float nits = 0;
    bool gamma22 = true;
    bool operator==(const UiHdr& o) const { return mode == o.mode && nits == o.nits && gamma22 == o.gamma22; }
};
UiHdr g_ui_hdr;  // what the modules were made with
PFN_vkCreateShaderModule g_create_module = nullptr;

#include "ui/ui_hdr_spirv.inc"

UiHdr ui_hdr_now() {
    UiHdr h;
    h.mode = nx::nvn::hdr_ui_params(h.nits, h.gamma22);
    if (!h.mode) h.nits = 0, h.gamma22 = true;
    return h;
}

VKAPI_ATTR VkResult VKAPI_CALL create_module(VkDevice device, const VkShaderModuleCreateInfo* ci,
                                             const VkAllocationCallbacks* alloc, VkShaderModule* out) {
    // Its fragment module: OpEntryPoint's execution model 4 (Fragment).
    bool fragment = false;
    const uint32_t* w = ci->pCode;
    for (size_t i = 5, n = ci->codeSize / 4; i < n && (w[i] >> 16);) {
        if ((w[i] & 0xffff) == 15) {
            fragment = i + 1 < n && w[i + 1] == 4;
            break;
        }
        i += w[i] >> 16;
    }
    if (!fragment || !g_ui_hdr.mode) return g_create_module(device, ci, alloc, out);
    std::vector<uint32_t> code(kImguiHdrFrag, kImguiHdrFrag + sizeof kImguiHdrFrag / 4);
    uint32_t spec_of[3] = {0, 0, 0};  // result ids of SpecId 0, 1, 2
    for (size_t i = 5; i < code.size() && (code[i] >> 16); i += code[i] >> 16)
        if ((code[i] & 0xffff) == 71 && (code[i] >> 16) == 4 && code[i + 2] == 1 && code[i + 3] < 3)  // OpDecorate SpecId
            spec_of[code[i + 3]] = code[i + 1];
    for (size_t i = 5; i < code.size() && (code[i] >> 16); i += code[i] >> 16) {
        if ((code[i] & 0xffff) != 50 || (code[i] >> 16) != 4) continue;  // OpSpecConstant type id value
        const uint32_t id = code[i + 2];
        if (id == spec_of[0]) std::memcpy(&code[i + 3], &g_ui_hdr.nits, 4);
        else if (id == spec_of[1]) code[i + 3] = g_ui_hdr.mode == 2 ? 1 : 0;
        else if (id == spec_of[2]) code[i + 3] = g_ui_hdr.gamma22 ? 1 : 0;
    }
    VkShaderModuleCreateInfo hdr = *ci;
    hdr.codeSize = code.size() * 4;
    hdr.pCode = code.data();
    return g_create_module(device, &hdr, alloc, out);
}

PFN_vkVoidFunction load(const char* name, void* user) {
    (void)user;
    if (std::strcmp(name, "vkCreateShaderModule") == 0) {  // HDR: ImGui's fragment module (create_module)
        g_create_module = reinterpret_cast<PFN_vkCreateShaderModule>(load_raw(name));
        return reinterpret_cast<PFN_vkVoidFunction>(&create_module);
    }
    PFN_vkVoidFunction f = load_raw(name);
    if (!f) return f;
    if (std::strcmp(name, "vkQueueSubmit") == 0)
        return g_raw_submit = reinterpret_cast<PFN_vkQueueSubmit>(f), reinterpret_cast<PFN_vkVoidFunction>(locked_submit);
    if (std::strcmp(name, "vkQueueWaitIdle") == 0)
        return g_raw_queue_idle = reinterpret_cast<PFN_vkQueueWaitIdle>(f),
               reinterpret_cast<PFN_vkVoidFunction>(locked_queue_idle);
    if (std::strcmp(name, "vkDeviceWaitIdle") == 0)
        return g_raw_device_idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(f),
               reinterpret_cast<PFN_vkVoidFunction>(locked_device_idle);
    return f;
}

template <typename F>
F dev_fn(const char* name) {
    return reinterpret_cast<F>(load(name, nullptr));
}

VkImageView view_for(VkImage image, VkFormat format) {
    auto it = g_views.find(image);
    if (it != g_views.end()) return it->second;
    VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ci.image = image;
    ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ci.format = format;
    ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView v = VK_NULL_HANDLE;
    if (g_vk.CreateImageView(g_vk.device, &ci, nullptr, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    g_views[image] = v;
    return v;
}

void barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
             VkAccessFlags dst, VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from, b.newLayout = to;
    b.srcAccessMask = src, b.dstAccessMask = dst;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    g_vk.CmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// ---- fonts and style (theme.h) --------------------------------------------------------------------------------

float g_font_scale = 0;
std::string g_font_lang;
ImFont* g_font_body = nullptr;
ImFont* g_font_title = nullptr;

void build_fonts(float scale) {
    // The Importer's fonts and Lucide's icons, compiled in; a font of the player's choice (fonts/ui.ttf) still takes
    // the text's place.
    const std::string user_font = plat::data_root() + "/fonts/ui.ttf";
    std::error_code ec;
    const bool own = std::filesystem::is_regular_file(std::filesystem::u8path(user_font), ec);
    theme_set_embedded_fonts(own ? nullptr : kNunito_700, own ? 0 : int(sizeof kNunito_700), kFredoka_600,
                             int(sizeof kFredoka_600));
    theme_set_embedded_icons(kLucide_launcher, int(sizeof kLucide_launcher));
    ThemeFonts f = theme_build_fonts(scale, user_font);
    g_font_body = f.body, g_font_title = f.title;
    g_font_scale = scale, g_font_lang = ui_language();
    unsigned char* px = nullptr;
    int w = 0, h = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    static int logged = 0;
    if (logged++ < 4) log("ui: fonts at scale %.2f: atlas %dx%d", double(scale), w, h);
    if (g_imgui_ok && w > 0 && h > 0) ImGui_ImplVulkan_CreateFontsTexture();  // never a zero-sized texture
}

bool init_imgui(VkFormat format) {
    if (!g_vk_ok) return false;
    const UiHdr hdr = ui_hdr_now();  // its shader's constants: made again when the HDR settings change
    if (g_imgui_ok && format == g_format && hdr == g_ui_hdr) return true;
    g_ui_hdr = hdr;
    if (g_imgui_ok) {
        g_vk.DeviceWaitIdle(g_vk.device);
        ImGui_ImplVulkan_Shutdown();
        g_imgui_ok = false;
    }
    if (!ImGui::GetCurrentContext()) {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;  // our own config.ini keeps what matters
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.ConfigNavMoveSetMousePos = false;
        ui_set_language(config_get("ui.language", "auto"));
    }
    // The device's own version: on a Vulkan 1.1 device (the Adreno 6xx's driver) ImGui must not take 1.3 paths.
    const uint32_t api = g_vk.dynamic ? VK_API_VERSION_1_3 : VK_API_VERSION_1_1;
    if (!ImGui_ImplVulkan_LoadFunctions(api, load, nullptr)) {
        log("ui: Vulkan functions for ImGui missing: no settings screen");
        return false;
    }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = api;
    ii.CheckVkResultFn = [](VkResult r) {
        if (r != VK_SUCCESS) log("ui: Vulkan call in ImGui's backend failed: %d", int(r));
    };
    ii.Instance = g_vk.instance;
    ii.PhysicalDevice = g_vk.physical;
    ii.Device = g_vk.device;
    ii.QueueFamily = g_vk.family;
    ii.Queue = g_vk.queue;
    ii.DescriptorPoolSize = 16;
    ii.MinImageCount = 2;
    // ImGui rotates this many vertex/index buffer sets and destroys a set's buffers at once when it outgrows them:
    // more sets than frames the runtime keeps in flight (up to 8 slots, nvn_frames.cpp kMaxSlots), or a growing
    // settings screen frees a buffer the GPU is still reading (a GPU hang opening it over a dialogue, HDR scRGB).
    ii.ImageCount = 10;
    ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    static VkFormat fmt;
    fmt = format;
    if (g_vk.dynamic) {
        ii.UseDynamicRendering = true;
        ii.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &fmt;
    } else {
        if (g_pass) g_vk.DestroyRenderPass(g_vk.device, g_pass, nullptr);
        g_pass = make_pass(format);
        ii.UseDynamicRendering = false;
        ii.RenderPass = g_pass;
    }
    if (!ImGui_ImplVulkan_Init(&ii)) {
        log("ui: ImGui Vulkan backend failed: no settings screen");
        return false;
    }
    g_imgui_ok = true;
    g_format = format;
    g_font_scale = 0;  // fonts rebuilt for the new backend
    log("ui: settings screen ready (format %d)", int(format));
    return true;
}

void feed_input(ImGuiIO& io) {
    std::deque<Input> in;
    {
        std::lock_guard lk(g_in_lock);
        in.swap(g_in);
    }
    for (const Input& e : in) switch (e.kind) {
            case Input::Key: io.AddKeyEvent(ImGuiKey(e.key), e.down); break;
            case Input::Char: io.AddInputCharactersUTF8(e.text); break;
            case Input::MousePos: io.AddMousePosEvent(e.x, e.y); break;
            case Input::MouseAt: io.AddMousePosEvent(e.x * io.DisplaySize.x, e.y * io.DisplaySize.y); break;
            case Input::MouseButton: io.AddMouseButtonEvent(e.key, e.down); break;
            case Input::Wheel: io.AddMouseWheelEvent(e.x, e.y); break;
            case Input::Focus: io.AddFocusEvent(e.down); break;
        }
}

#if defined(__ANDROID__)
// The phone's keyboard covers the lower half of the screen, often the field being typed in (TextInput.java): the
// field's text and cursor show at the top as well, over everything, while it is edited.
void typing_preview(float scale) {
    const ImGuiInputTextState* st = ImGui::GetInputTextState(ImGui::GetActiveID());
    if (!st || (st->Flags & ImGuiInputTextFlags_Password) || st->TextA.Size < 1) return;
    const ImGuiIO& io = ImGui::GetIO();
    const char* text = st->TextA.Data;
    const int len = std::clamp(st->TextLen, 0, st->TextA.Size - 1);
    const int cursor = std::clamp(st->GetCursorPos(), 0, len);
    const float lh = ImGui::GetTextLineHeight(), pad = 14.0f * scale, margin = 24.0f * scale;
    const float before = ImGui::CalcTextSize(text, text + cursor).x, all = ImGui::CalcTextSize(text, text + len).x;
    const float w = std::max(1.0f, std::min(std::max(all + pad * 2 + 2.0f * scale, 240.0f * scale), io.DisplaySize.x - margin * 2));
    const float h = lh + 16.0f * scale;
    const ImVec2 p(std::floor((io.DisplaySize.x - w) * 0.5f), margin);
    const float shift = std::max(0.0f, before - (w - pad * 2) + 2.0f * scale);  // longer than the pill: the cursor stays in
    const ImU32 ink = IM_COL32(107, 79, 54, 255);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 249, 232, 245), h * 0.5f);
    dl->PushClipRect(ImVec2(p.x + pad, p.y), ImVec2(p.x + w - pad + 2.0f * scale, p.y + h), true);
    const ImVec2 t(p.x + pad - shift, p.y + (h - lh) * 0.5f);
    dl->AddText(t, ink, text, text + len);
    if (st->CursorAnim <= 0.0f || std::fmod(st->CursorAnim, 1.20f) <= 0.80f)  // blinking as the field's own
        dl->AddLine(ImVec2(t.x + before, t.y), ImVec2(t.x + before, t.y + lh), ink, std::max(1.0f, 1.5f * scale));
    dl->PopClipRect();
}
#endif

void draw_fps_overlay(float scale) {
    // The game's own frames a second (plat::game_frames: not the 30 fps repeats on a 60 Hz screen nor the generated
    // frames, which made it read 60 while the game ran at 30), and the pictures shown when frame generation adds some.
    using clock = std::chrono::steady_clock;
    static auto last = clock::now();
    static uint64_t frames0 = plat::game_frames(), shown = 0, amd0 = nx::nvn::ffx_fg_presents();
    static float s_fps = 0.0f, s_shown = 0.0f;
    shown++;
    const auto now = clock::now();
    const float dt = std::chrono::duration<float>(now - last).count();
    if (dt >= 1.0f) {  // a second: steadier than the 0.25 s it was
        const uint64_t frames = plat::game_frames();
        // AMD's frame generation presents through its own swapchain: its count (this overlay is drawn once a game
        // frame there, its UI layer laid over the generated ones too); the built-in one presents through ours.
        const uint64_t amd = nx::nvn::ffx_fg_presents();
        s_fps = float(frames - frames0) / dt;
        s_shown = amd ? float(amd - amd0) / dt : float(shown) / dt;
        frames0 = frames, shown = 0, amd0 = amd, last = now;
    }
    ImGuiIO& io = ImGui::GetIO();
    // Frame generation: the pictures shown a second after the game's, in light yellow ("60 fps · 120").
    char fps[48], gen[32] = "";
    std::snprintf(fps, sizeof(fps), "%.0f fps", s_fps);
    // Only with frame generation on: a high-refresh screen shows the game's frames more than once (vsync repeats).
    const bool generating = nx::nvn::ffx_fg_presents() || config_get("video.frame_gen", "off") == "builtin";
    if (generating && s_shown > s_fps * 1.5f) std::snprintf(gen, sizeof(gen), " · %.0f", s_shown);
    const ImVec2 fs = ImGui::CalcTextSize(fps), gs = ImGui::CalcTextSize(gen);
    const ImVec2 pad(10.0f * scale, 5.0f * scale);
    const float margin = 12.0f * scale;
    const ImVec2 p1(io.DisplaySize.x - margin, margin + fs.y + pad.y * 2.0f);
    const ImVec2 p0(p1.x - fs.x - gs.x - pad.x * 2.0f, margin);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(20, 18, 15, 190), 8.0f * scale);
    dl->AddText(ImVec2(p0.x + pad.x, p0.y + pad.y), IM_COL32(255, 252, 240, 245), fps);
    if (gen[0]) dl->AddText(ImVec2(p0.x + pad.x + fs.x, p0.y + pad.y), IM_COL32(255, 236, 140, 245), gen);
}

}  // namespace

void ui_vulkan_ready(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical, VkDevice device,
                     uint32_t family, VkQueue queue, bool dynamic_rendering) {
    g_vk.gipa = gipa, g_vk.instance = instance, g_vk.physical = physical, g_vk.device = device;
    g_vk.dynamic = dynamic_rendering;
    g_vk.family = family, g_vk.queue = queue;
    g_vk.CreateImageView = dev_fn<PFN_vkCreateImageView>("vkCreateImageView");
    g_vk.DestroyImageView = dev_fn<PFN_vkDestroyImageView>("vkDestroyImageView");
    g_vk.CmdPipelineBarrier = dev_fn<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    g_vk.CmdBeginRendering = dev_fn<PFN_vkCmdBeginRendering>("vkCmdBeginRendering");
    if (!g_vk.CmdBeginRendering) g_vk.CmdBeginRendering = dev_fn<PFN_vkCmdBeginRendering>("vkCmdBeginRenderingKHR");
    g_vk.CmdEndRendering = dev_fn<PFN_vkCmdEndRendering>("vkCmdEndRendering");
    if (!g_vk.CmdEndRendering) g_vk.CmdEndRendering = dev_fn<PFN_vkCmdEndRendering>("vkCmdEndRenderingKHR");
    g_vk.DeviceWaitIdle = dev_fn<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle");
    g_vk.CreateRenderPass = dev_fn<PFN_vkCreateRenderPass>("vkCreateRenderPass");
    g_vk.DestroyRenderPass = dev_fn<PFN_vkDestroyRenderPass>("vkDestroyRenderPass");
    g_vk.CreateFramebuffer = dev_fn<PFN_vkCreateFramebuffer>("vkCreateFramebuffer");
    g_vk.DestroyFramebuffer = dev_fn<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer");
    g_vk.CmdBeginRenderPass = dev_fn<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass");
    g_vk.CmdEndRenderPass = dev_fn<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass");
    g_vk_ok = g_vk.CreateImageView && g_vk.CmdPipelineBarrier &&
              (g_vk.dynamic ? g_vk.CmdBeginRendering && g_vk.CmdEndRendering
                            : g_vk.CreateRenderPass && g_vk.CreateFramebuffer && g_vk.CmdBeginRenderPass);
    if (!g_vk_ok) log("ui: Vulkan functions missing: no settings screen");
}

// The swapchain's preTransform as quarter turns (Android: 1, the landscape picture in a portrait image). The screen is
// laid out upright and its vertices turned into the image as the present pass does (nvn_present.cpp kRot): drawn
// straight into the portrait image, it came out sideways in a corner.
std::atomic<int> g_quarter{0};
void ui_set_rotation(int quarter_turns) { g_quarter = quarter_turns & 3; }

namespace {
void rotate_draw_data(ImDrawData* dd, int r, float uw, float uh) {
    auto map = [&](float x, float y) -> ImVec2 {
        switch (r) {
            case 1: return ImVec2(uh - y, x);
            case 2: return ImVec2(uw - x, uh - y);
            case 3: return ImVec2(y, uw - x);
            default: return ImVec2(x, y);
        }
    };
    for (int n = 0; n < dd->CmdListsCount; n++) {
        ImDrawList* l = dd->CmdLists[n];
        for (ImDrawVert& v : l->VtxBuffer) v.pos = map(v.pos.x, v.pos.y);
        for (ImDrawCmd& c : l->CmdBuffer) {
            ImVec2 a = map(c.ClipRect.x, c.ClipRect.y), b = map(c.ClipRect.z, c.ClipRect.w);
            c.ClipRect = ImVec4(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
        }
    }
    const bool side = r == 1 || r == 3;
    dd->DisplayPos = ImVec2(0, 0);
    dd->DisplaySize = side ? ImVec2(uh, uw) : ImVec2(uw, uh);
}
}  // namespace

// The mods' windows (modkit): over the game, mouse only, as the HDR panel
static std::string mods_label(const char* label, const char* id) { return std::string(label) + "###" + id; }

static void mods_draw() {
    mk_ui ui{};
    ui.begin = [](void*, const char* title, const char* id) {
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, ImGui::GetIO().DisplaySize.y * 0.8f));
        ImGui::Begin(mods_label(title, id).c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav);
    };
    ui.end = [](void*) { ImGui::End(); };
    ui.text = [](void*, const char* text) { ImGui::TextUnformatted(text); };
    ui.button = [](void*, const char* label, const char* id) { return int(ImGui::Button(mods_label(label, id).c_str())); };
    ui.checkbox = [](void*, const char* label, const char* id, int value) {
        bool on = value != 0;
        return int(ImGui::Checkbox(mods_label(label, id).c_str(), &on));
    };
    ui.section = [](void*, const char* label, const char* id) { return int(ImGui::TreeNode(mods_label(label, id).c_str())); };
    ui.end_section = [](void*) { ImGui::TreePop(); };
    ui.input = [](void*, const char* label, const char* id, char* text, size_t size) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
        return int(ImGui::InputText(mods_label(label, id).c_str(), text, size));
    };
    ui.number = [](void*, const char* label, const char* id, double* value, double step, int whole) {
        ImGui::PushID(id);
        ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
        bool changed = ImGui::Button("-");
        if (changed) *value -= step;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        // A whole number only once Enter is pressed: 1 on the way to 12 may not be good
        if (whole)
            changed |= ImGui::InputScalar("##value", ImGuiDataType_Double, value, nullptr, nullptr, "%.0f", ImGuiInputTextFlags_EnterReturnsTrue);
        else
            changed |= ImGui::DragScalar("##value", ImGuiDataType_Double, value, float(step), nullptr, nullptr, "%.3f");
        ImGui::SameLine();
        if (ImGui::Button("+")) *value += step, changed = true;
        ImGui::PopItemFlag();
        ImGui::SameLine();
        ImGui::TextUnformatted(label);
        ImGui::PopID();
        return int(changed);
    };
    ui.color = [](void*, const char* label, const char* id, double rgba[4]) {
        float c[4] = {float(rgba[0]), float(rgba[1]), float(rgba[2]), float(rgba[3])};
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
        const bool changed = ImGui::ColorEdit4(mods_label(label, id).c_str(), c, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        if (changed) std::copy(c, c + 4, rgba);
        return int(changed);
    };
    ImGui::GetIO().ConfigDragClickToInputText = true;
    mods_draw_ui(ui);
    ImGui::GetIO().ConfigDragClickToInputText = false;
}

void ui_record(VkCommandBuffer cb, VkImage image, VkFormat format, VkExtent2D extent) {
    static bool open_checked = false;  // NX_UI_OPEN read here too: Android sets config.txt's variables after static init
    if (!open_checked) open_checked = true, g_visible = g_visible || std::getenv("NX_UI_OPEN") != nullptr;
    const int quarter = g_quarter.load();
    const bool sideways = quarter == 1 || quarter == 3;
    const float up_w = float(sideways ? extent.height : extent.width), up_h = float(sideways ? extent.width : extent.height);
    using clock = std::chrono::steady_clock;
    // The hint comes a second after the game's first picture (not over the black frames of its boot), for 8 s.
    const int64_t pic = g_picture_ns;
    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now().time_since_epoch()).count();
    const float hint_t = pic ? float(now_ns - pic) / 1e9f - 1.0f : -1.0f;
    if (hint_t > 8.0f) g_first_hint = false;
    const bool hint = g_first_hint && pic;
    const bool show_fps = config_show_fps();
    static bool was_visible = false;
    static clock::time_point opened_at;
    const bool visible = g_visible.load();
    const bool opened = visible && !was_visible;
    if (opened) opened_at = clock::now();
    was_visible = visible;
    const float notice_t = g_notice_ns ? float(now_ns - g_notice_ns) / 1e9f : -1.0f;
    const bool notice = notice_t >= 0 && notice_t < g_notice_seconds;
    const bool mods = mods_have_ui();
    if ((!visible && !hint && !show_fps && !g_hdr_panel && !notice && !mods) || !extent.width || !extent.height) return;
    if (!init_imgui(format)) return;
    ImGuiIO& io = ImGui::GetIO();
    float scale = theme_scale(up_w, up_h);
    if (std::fabs(scale - g_font_scale) > 0.04f || g_font_lang != ui_language()) {
        build_fonts(scale);
        theme_apply_style(scale);
    }
    io.DisplaySize = ImVec2(up_w, up_h);
    static auto last = clock::now();
    auto now = clock::now();
    io.DeltaTime = std::clamp(std::chrono::duration<float>(now - last).count(), 1.0f / 240.0f, 0.25f);
    last = now;
    feed_input(io);
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    g_text_field = io.WantTextInput;
    g_wants_mouse = io.WantCaptureMouse;
    ImGui::PushFont(g_font_body);
    if (g_visible) {
        float opening = std::clamp(std::chrono::duration<float>(now - opened_at).count() / 0.22f, 0.0f, 1.0f);
        if (!settings_draw(scale, g_font_title, opening)) g_visible = false;  // closed from the screen
#if defined(__ANDROID__)
        if (g_visible) typing_preview(scale);
#endif
    } else {
        if (hint) settings_hint(scale, hint_t);
        if (g_hdr_panel) hdr_panel_draw(scale);
        if (mods) mods_draw();
    }
    if (notice) {  // a pill at the top centre, fading out over its last half second
        std::string text;
        {
            std::lock_guard lk(g_notice_lock);
            text = g_notice;
        }
        const float a = std::clamp((g_notice_seconds - notice_t) / 0.5f, 0.0f, 1.0f);
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
        const float pad = 14.0f * scale, h = ts.y + 16.0f * scale, w = ts.x + pad * 2;
        const ImVec2 p(std::floor((io.DisplaySize.x - w) * 0.5f), 24.0f * scale);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 252, 240, int(240 * a)), h * 0.5f);  // the Importer's paper
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), IM_COL32(241, 230, 194, int(255 * a)), h * 0.5f, 0, 1.5f * scale);
        dl->AddText(ImVec2(p.x + pad, p.y + (h - ts.y) * 0.5f), IM_COL32(107, 84, 68, int(255 * a)), text.c_str());
    }
    if (show_fps) {
        draw_fps_overlay(scale);
    }
    ImGui::PopFont();
    ImGui::Render();
    ImDrawData* dd = ImGui::GetDrawData();
    if (!dd || dd->CmdListsCount == 0) return;
    if (quarter) rotate_draw_data(dd, quarter, up_w, up_h);
    VkImageView view = view_for(image, format);
    if (!view) return;
    barrier(cb, image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    if (g_vk.dynamic) {
        VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, extent};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        g_vk.CmdBeginRendering(cb, &ri);
        ImGui_ImplVulkan_RenderDrawData(dd, cb);
        g_vk.CmdEndRendering(cb);
    } else {
        auto& fb = g_framebuffers[image];
        if (fb.first && (fb.second.width != extent.width || fb.second.height != extent.height))
            g_vk.DestroyFramebuffer(g_vk.device, fb.first, nullptr), fb.first = VK_NULL_HANDLE;
        if (!fb.first) {
            VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fci.renderPass = g_pass;
            fci.attachmentCount = 1;
            fci.pAttachments = &view;
            fci.width = extent.width, fci.height = extent.height, fci.layers = 1;
            g_vk.CreateFramebuffer(g_vk.device, &fci, nullptr, &fb.first);
            fb.second = extent;
        }
        VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = g_pass;
        bi.framebuffer = fb.first;
        bi.renderArea = {{0, 0}, extent};
        g_vk.CmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        ImGui_ImplVulkan_RenderDrawData(dd, cb);
        g_vk.CmdEndRenderPass(cb);
    }
    barrier(cb, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
}

void ui_swapchain_changed() {
    if (!g_vk_ok) return;
    for (auto& [image, fb] : g_framebuffers) g_vk.DestroyFramebuffer(g_vk.device, fb.first, nullptr);
    g_framebuffers.clear();
    for (auto& [image, view] : g_views) g_vk.DestroyImageView(g_vk.device, view, nullptr);
    g_views.clear();
}

void ui_shutdown() {
    if (g_imgui_ok) {
        g_vk.DeviceWaitIdle(g_vk.device);
        ImGui_ImplVulkan_Shutdown();
        g_imgui_ok = false;
    }
    ui_swapchain_changed();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
}

// ---- main thread ----------------------------------------------------------------------------------------------

#if !defined(__ANDROID__)
// A key ImGui acts on, set to a button that does something else in the settings screen: only that button outside the
// text fields. With both, ImGui could move the focus first and A then activated another item, and Enter set to B
// activated an item and went back.
static bool key_is_other_button(SDL_Scancode key) {
    bool activates = false;  // else it moves the focus or cancels
    switch (key) {
        case SDL_SCANCODE_SPACE:
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: activates = true; break;
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_TAB:
        case SDL_SCANCODE_HOME:
        case SDL_SCANCODE_END:
        case SDL_SCANCODE_PAGEUP:
        case SDL_SCANCODE_PAGEDOWN: break;
        default: return false;
    }
    // While the game types, the platforms give these keys no such button (their fixed list): ImGui keeps them then.
    if (g_text_field || plat::keyboard_typing()) return false;
    auto set_to = [key](const char* name) { return SDL_GetScancodeFromName(config_get(name, "").c_str()) == key; };
    if (activates) return set_to("input.key.b") || set_to("input.key2.b");
    return set_to("input.key.a") || set_to("input.key2.a") || set_to("input.key.x") || set_to("input.key2.x");
}

void ui_event(const SDL_Event& e) {
    static bool key_names_read = false;  // and again when the player switches layouts
    if (!key_names_read || e.type == SDL_EVENT_KEYMAP_CHANGED) {
        key_names_read = true;
        read_key_names();
    }
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            bool down = e.type == SDL_EVENT_KEY_DOWN;
            if (down && !e.key.repeat && g_visible && g_capture.exchange(false)) {
                g_captured = int(e.key.scancode);
                return;
            }
            if (down && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F1) {
                ui_toggle();
                return;
            }
            if (down && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F8) {
                // The player saw something (a flicker): a log mark, and with NX_DEBUG_FILES=1 the frames that follow
                // traced draw by draw (nvn_draw_trace.cpp trace_draws) and dumped to frames/ (nvn_debug.cpp
                // dump_frames: 8 in a row; an SDR swapchain, its writer takes 4-byte texels).
                static int marks = 0;
                log("ui: F8 mark %d ================================================", ++marks);
                if (plat::debug_files()) {
                    if (FILE* f = plat::fopen_utf8(plat::data_root() + "/trace_draws", "wb")) std::fputs("20000", f), std::fclose(f);
                    if (FILE* f = plat::fopen_utf8(plat::data_root() + "/dump_frames", "wb")) std::fputs("8 1", f), std::fclose(f);
                }
                return;
            }
            // The screenshot key (F1 > Controls, input.key.screenshot; F12): an HDR PNG with HDR on, else SDR.
            static const SDL_Scancode shot = [] {
                SDL_Scancode sc = SDL_GetScancodeFromName(config_get("input.key.screenshot", "F12").c_str());
                return sc != SDL_SCANCODE_UNKNOWN ? sc : SDL_SCANCODE_F12;
            }();
            if (down && !e.key.repeat && e.key.scancode == shot) {
                nx::nvn::screenshot_request();
                return;
            }
            if (down && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F2) {
                g_hdr_panel = !g_hdr_panel;
                log("ui: HDR panel %s", g_hdr_panel ? "opened" : "closed");
                return;
            }
            // Keys are the game's unless one of a mod's fields is typed in; let go of always, or they would be held
            if (!g_visible && (down ? !ui_text_field() : !mods_have_ui())) return;
            if (ImGuiKey k = imgui_key(e.key.scancode); k != ImGuiKey_None && !(down && key_is_other_button(e.key.scancode)))
                push({Input::Key, k, down});
            Input mod{Input::Key, ImGuiMod_Ctrl, (e.key.mod & SDL_KMOD_CTRL) != 0};
            push(mod);
            Input sh{Input::Key, ImGuiMod_Shift, (e.key.mod & SDL_KMOD_SHIFT) != 0};
            push(sh);
            break;
        }
        case SDL_EVENT_TEXT_INPUT: {
            if (!ui_text_field()) return;
            Input in{Input::Char};
            std::snprintf(in.text, sizeof in.text, "%s", e.text.text);
            push(in);
            break;
        }
        case SDL_EVENT_MOUSE_MOTION:
            if (g_visible || g_hdr_panel || mods_have_ui()) push(mouse_at(e.motion.windowID, e.motion.x, e.motion.y));
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (!g_visible && !g_hdr_panel && !mods_have_ui()) return;
            int b = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 : 2;
            push(mouse_at(e.button.windowID, e.button.x, e.button.y));
            push({Input::MouseButton, b, e.type == SDL_EVENT_MOUSE_BUTTON_DOWN});
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            if (g_visible) push({Input::Wheel, 0, false, e.wheel.x, e.wheel.y});
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            push({Input::Focus, 0, e.type == SDL_EVENT_WINDOW_FOCUS_GAINED});
            break;
        default: break;
    }
}

#else
void ui_event(const SDL_Event&) {}
#endif

uint64_t ui_key_buttons(int scancode) {
#if !defined(__ANDROID__)
    // ui_pad's NpadButton bits. ImGui activates the item with A and with X (GamepadFaceUp, its "input" button).
    constexpr uint64_t a = 1ull << 0, b = 1ull << 1, x = 1ull << 2, l = 1ull << 6, r = 1ull << 7, zl = 1ull << 8,
                       zr = 1ull << 9;
    switch (imgui_key(SDL_Scancode(scancode))) {
        case ImGuiKey_Space:
        case ImGuiKey_Enter:
        case ImGuiKey_KeypadEnter: return a | x;
        case ImGuiKey_Escape: return b;
        case ImGuiKey_PageUp: return l | zl;  // settings.cpp's pages
        case ImGuiKey_PageDown: return r | zr;
        default: return 0;
    }
#else
    (void)scancode;
    return 0;
#endif
}

bool ui_touch(float x, float y, bool down) {
    static bool held = false;
    if (!g_visible && !held) return false;
    push({Input::MousePos, 0, false, x, y});
    if (down != held) push({Input::MouseButton, 0, down});
    held = down;
    return true;
}

void ui_text_input(const char* utf8) {
    if (!g_visible || !utf8) return;
    // In pieces that fit an Input's text, cut between characters (never inside one's UTF-8 bytes).
    const size_t len = std::strlen(utf8);
    for (size_t at = 0; at < len;) {
        size_t n = std::min(len - at, sizeof(Input::text) - 1);
        while (n > 0 && at + n < len && (static_cast<unsigned char>(utf8[at + n]) & 0xC0) == 0x80) n--;
        if (!n) break;  // not UTF-8
        Input in{Input::Char};
        std::memcpy(in.text, utf8 + at, n);
        push(in);
        at += n;
    }
}

void ui_text_key(TextKey key) {
    if (!g_visible) return;
    const ImGuiKey k = key == TextKey::Backspace ? ImGuiKey_Backspace : key == TextKey::Delete ? ImGuiKey_Delete
                                                                                                : ImGuiKey_Enter;
    push({Input::Key, k, true});
    push({Input::Key, k, false});
}

bool ui_pad(uint64_t buttons, int32_t lx, int32_t ly, uint64_t own_keys) {
    // NpadButton bits (platform.h): A 0, B 1, X 2, Y 3, L 6, R 7, ZL 8, ZR 9, Plus 10, Minus 11, D-pad 12..15.
    static uint64_t prev = 0;
    uint64_t pressed = buttons & ~prev, released = prev & ~buttons;
    prev = buttons;
    constexpr uint64_t kPlus = 1ull << 10, kMinus = 1ull << 11;
    const bool toggled = (buttons & (kPlus | kMinus)) == (kPlus | kMinus) && (pressed & (kPlus | kMinus));
    if (toggled) ui_toggle();
    const bool captured = g_visible || toggled;
    static int sx = 0, sy = 0;
    auto axis = [](int32_t value, int state) {
        return value > 16000 ? 1 : value < -16000 ? -1 : std::abs(value) < 9000 ? 0 : state;
    };
    buttons &= ~own_keys;
    sx = g_visible ? axis(lx, sx) : 0;
    sy = g_visible ? axis(ly, sy) : 0;
    if (sx < 0) buttons |= 1ull << 12;
    if (sx > 0) buttons |= 1ull << 14;
    if (sy < 0) buttons |= 1ull << 15;
    if (sy > 0) buttons |= 1ull << 13;
    if (!g_visible || toggled) buttons = 0;
    static uint64_t sent = 0;
    pressed = buttons & ~sent;
    released = sent & ~buttons;
    sent = buttons;
    struct Map {
        uint64_t bit;
        ImGuiKey key;
    };
    // The game's A confirms whatever controller it is (the platform already mapped the physical button to it).
    static const Map map[] = {
        {1ull << 0, ImGuiKey_GamepadFaceDown},   {1ull << 1, ImGuiKey_GamepadFaceRight},
        {1ull << 2, ImGuiKey_GamepadFaceUp},     {1ull << 3, ImGuiKey_GamepadFaceLeft},
        {1ull << 6, ImGuiKey_GamepadL1},         {1ull << 7, ImGuiKey_GamepadR1},
        {1ull << 8, ImGuiKey_GamepadL2},         {1ull << 9, ImGuiKey_GamepadR2},
        {1ull << 10, ImGuiKey_GamepadStart},    {1ull << 11, ImGuiKey_GamepadBack},
        {1ull << 12, ImGuiKey_GamepadDpadLeft},  {1ull << 13, ImGuiKey_GamepadDpadUp},
        {1ull << 14, ImGuiKey_GamepadDpadRight}, {1ull << 15, ImGuiKey_GamepadDpadDown},
    };
    for (const Map& m : map) {
        if (pressed & m.bit) push({Input::Key, m.key, true});
        if (released & m.bit) push({Input::Key, m.key, false});
    }
    return captured;
}

uint64_t ui_filter_game_buttons(uint64_t buttons, bool captured) {
    using clock = std::chrono::steady_clock;
    constexpr uint64_t plus = 1ull << 10, minus = 1ull << 11, shortcut = plus | minus;
    constexpr auto shortcut_delay = std::chrono::milliseconds(200);
    constexpr auto tap_duration = std::chrono::milliseconds(50);
    static uint64_t previous = 0, pending = 0, forwarded = 0, blocked = 0;
    static clock::time_point pressed_at[2], tap_until[2];
    const auto now = clock::now();
    if (captured) {
        blocked |= buttons & shortcut;
        pending = forwarded = 0;
        tap_until[0] = tap_until[1] = clock::time_point{};
        previous = buttons;
        return buttons & ~shortcut;
    }
    blocked &= buttons;
    const uint64_t pressed = buttons & ~previous & shortcut & ~blocked;
    const uint64_t released = previous & ~buttons & shortcut;
    uint64_t output = buttons & ~shortcut;
    const uint64_t shortcut_buttons[] = {plus, minus};
    for (int i = 0; i < 2; ++i) {
        const uint64_t bit = shortcut_buttons[i];
        if (pressed & bit) {
            pending |= bit;
            pressed_at[i] = now;
        }
        if (released & bit) {
            if (pending & bit) tap_until[i] = now + tap_duration;
            pending &= ~bit;
            forwarded &= ~bit;
        } else if ((pending & bit) && now - pressed_at[i] >= shortcut_delay) {
            pending &= ~bit;
            forwarded |= bit;
        }
        if (now < tap_until[i]) output |= bit;  // Keep a quick tap visible to the game's next poll.
    }
    output |= buttons & forwarded & ~blocked;
    previous = buttons;
    return output;
}

bool ui_visible() { return g_visible; }

bool ui_text_field() { return (g_visible || mods_have_ui()) && g_text_field; }

bool ui_wants_mouse() { return mods_have_ui() && g_wants_mouse; }

void ui_begin_key_capture() {
    g_captured = 0;
    g_capture = true;
}

void ui_cancel_key_capture() {
    g_capture = false;
    g_captured = 0;
}

int ui_take_captured_key() { return g_captured.exchange(0); }

#if !defined(__ANDROID__)
std::string ui_key_label(const std::string& name) {
    SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
    std::lock_guard lk(g_key_names_lock);
    if (sc > SDL_SCANCODE_UNKNOWN && size_t(sc) < g_key_names.size() && !g_key_names[sc].empty()) return g_key_names[sc];
    return name;
}
#endif

bool ui_quit_pending() { return settings_swapping() || settings_quit_pending(); }

void ui_notice(const std::string& text, float seconds) {
    {
        std::lock_guard lk(g_notice_lock);
        g_notice = text;
        g_notice_seconds = seconds;
    }
    g_notice_ns = now_ns();
}

void ui_screenshot_saved(const std::string& file) {
    ui_notice(file.empty() ? std::string(tr("ui.screenshot_saved")) : std::string(tr("ui.screenshot_saved")) + " " + file);
}

void ui_picture_shown() {
    using namespace std::chrono;
    if (!g_picture_ns) g_picture_ns = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

void ui_open_online() {
    settings_show_online();
    g_visible = true;
}

void ui_must_quit() {
    settings_must_quit();
    g_visible = true;
}

void ui_toggle() {
    // After an import or a restore the save under the game is another one: F1, +/- or the gear must not close the
    // screen that only offers to quit, or the game would write the old island over the new save.
    if (g_visible && settings_quit_pending()) return;
    g_visible = !g_visible;
    g_first_hint = false;
    log("ui: settings %s", g_visible ? "opened" : "closed");
}

}  // namespace nx::ui
