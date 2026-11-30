#include "ui/amiibo_importer.h"

#include <atomic>
#include <mutex>
#include <string>

#include "imgui.h"

#include <nx/runtime.h>

#include "nfp_host.h"
#include "platform.h"
#include "ui/i18n.h"
#include "ui/theme.h"
#include "ui/settings.h"

namespace nx::ui {

namespace {

// The page is drawn on the render thread, the answer read on the host's main thread (amiibo_importer_poll).
std::atomic<uint32_t> g_tag_pick{0};  // the pending request (plat::pick_result), 0: none
std::mutex g_status_lock;
std::string g_status;

void set_status(std::string text) {
    std::lock_guard lk(g_status_lock);
    g_status = std::move(text);
}

std::string status() {
    std::lock_guard lk(g_status_lock);
    return g_status;
}

}  // namespace

void amiibo_importer_poll() {
    const uint32_t id = g_tag_pick;
    std::string picked;
    if (!id || !plat::pick_result(id, picked)) return;
    g_tag_pick = 0;
    if (picked.empty()) {
        nx::log("amiibo: file pick cancelled");
        set_status(tr("amiibo.cancelled"));
    } else if (picked.rfind("error:", 0) == 0) {  // Android: the file could not be copied, or is no Amiibo dump
        nx::log("amiibo: file pick failed: %s", picked.c_str() + 6);
        set_status(tr("amiibo.load_fail") + std::string(" (") + (picked.c_str() + 6) + ")");
    } else {
        nx::log("amiibo: picked %s", picked.c_str());
        std::string err;
        if (nfp_host::load_tag_file(picked, &err)) {
            set_status(trf("amiibo.loaded", picked));
            nfp_host::signal_activate_if_pending();
        } else {
            nx::log("amiibo: %s not loaded: %s", picked.c_str(), err.empty() ? "?" : err.c_str());
            set_status(err.empty() ? tr("amiibo.load_fail") : tr("amiibo.load_fail") + std::string(" (") + err + ")");
        }
    }
}

void settings_page_amiibo(float scale) {
    ImGui::TextWrapped("%s", tr("amiibo.desc"));
    ImGui::Spacing();

    float bw = std::min(ImGui::GetContentRegionAvail().x, 320.0f * scale);
    ImGui::SeparatorText(tr("amiibo.tag_section"));
    ImGui::TextWrapped("%s", tr("amiibo.tag_hint"));
    ImGui::Spacing();

    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
#if defined(__ANDROID__)
    const bool waiting = g_tag_pick != 0;  // one at a time: a double tap opened two pickers
#else
    const bool waiting = false;  // a file dialog that never answers must not take the button away
#endif
    ImGui::BeginDisabled(waiting);
    if (theme_button(tr("amiibo.choose"), ImVec2(bw, 0))) {
        nx::log("amiibo: choosing a .bin file");
        g_tag_pick = plat::pick_file(tr("amiibo.pick_title"), "bin");
    }
    ImGui::EndDisabled();
    ImGui::PopStyleColor();
    settings_nav_item();
    ImGui::SameLine();
    ImGui::BeginDisabled(!nfp_host::has_tag());
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
    if (theme_button(tr("amiibo.clear"), ImVec2(bw, 0))) {
        nfp_host::clear_tag();
        set_status(tr("amiibo.cleared"));
    }
    ImGui::PopStyleColor();
    settings_nav_item();
    ImGui::EndDisabled();

    if (std::string text = status(); !text.empty()) {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", text.c_str());
    }
}

}  // namespace nx::ui
