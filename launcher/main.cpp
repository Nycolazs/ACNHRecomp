// The launcher's window and frame loop (launcher.h): SDL3 + Dear ImGui with the SDL_Renderer backend.
//
// The look is the settings screen's (ui/theme.h), laid out in design pixels for 1280x720 times the window's scale.
// On high-density displays the fonts are rasterized at the real pixel size and drawn scaled down, so text stays
// sharp. The loop sleeps in SDL_WaitEventTimeout while nothing happens.
//
// Tests: NX_LAUNCHER_SIZE=WxH (window size), NX_LAUNCHER_LANG=<code>, NX_LAUNCHER_PAGE=<page> (pages.cpp),
// NX_LAUNCHER_SHOT=<file.bmp> (saves the window after NX_LAUNCHER_SHOT_AFTER seconds, default 1, and exits),
// NX_LAUNCHER_INI=<file> (another launcher.ini), NX_LAUNCHER_SCRIPT=<script> (runs in place of setup_acnh.py),
// NX_LAUNCHER_SCROLL=<0..1> (the page scrolled that far), NX_LAUNCHER_SEARCH=keys|base|update|dlc|ptbr (that card
// of the files page searched); NX_LAUNCHER_PAGE=prepare|preparing with NX_LAUNCHER_PREPARE_IN / _DLC / _OUT (the
// picks; "preparing" starts at once), NX_LAUNCHER_PAGE=choose with NX_LAUNCHER_PICK (that folder chosen as the
// game folder), NX_LAUNCHER_ZIG and NX_LAUNCHER_SHADER_TOOL (the tools), NX_PREPARE_SKIP_RECOMP=1
// (prepare.h: no recompile, synthetic modules).
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "imgui.h"
#include "backends/imgui_impl_sdl3.h"
#include "backends/imgui_impl_sdlrenderer3.h"

#include "brand.h"
#include "launcher.h"
#include "prepare_job.h"
#include "ui/i18n.h"
#include "ui/theme.h"

#include "Fredoka-600.inc"  // launcher.cmake: assets/fonts compiled in
#include "Nunito-700.inc"
#include "Lucide-launcher.inc"

using namespace launcher;

int main(int argc, char** argv) {
    launcher::update_cleanup();  // the files the last update renamed aside, now that they no longer run
    (void)argc, (void)argv;
    SDL_SetAppMetadata(NX_PRODUCT_NAME, NX_VERSION_STRING, "io.github.acnhrecomp");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    // ImGui's SDL backend discovers and polls gamepads once this subsystem is available.
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        std::fprintf(stderr, "SDL gamepad: %s\n", SDL_GetError());
    settings().load(launcher_ini_path());
    const char* lang_env = std::getenv("NX_LAUNCHER_LANG");
    nx::ui::ui_set_language(lang_env ? lang_env : settings().get("launcher.language", "auto"));

    const char* shot = std::getenv("NX_LAUNCHER_SHOT");
    double shot_after = std::getenv("NX_LAUNCHER_SHOT_AFTER") ? std::atof(std::getenv("NX_LAUNCHER_SHOT_AFTER")) : 1.0;
    int w = 1180, h = 760;
    if (const char* s = std::getenv("NX_LAUNCHER_SIZE")) {
        std::sscanf(s, "%dx%d", &w, &h);
    } else if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
        // Most of a small screen, never more than the design size on a big one.
        float fit = std::min(1.0f, std::min(m->w * 0.85f / w, m->h * 0.85f / h));
        w = int(w * fit), h = int(h * fit);
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (shot ? SDL_WINDOW_HIDDEN : 0);
    SDL_Window* window = SDL_CreateWindow(NX_PRODUCT_NAME, w, h, flags);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    nx::plat::set_window_icon(window);
    SDL_SetWindowMinimumSize(window, 360, 480);
    if (settings().get("launcher.fullscreen", "0") == "1" && !SDL_SetWindowFullscreen(window, true))
        std::fprintf(stderr, "SDL fullscreen: %s\n", SDL_GetError());
    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        std::fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetRenderVSync(renderer, 1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // launcher.ini keeps what matters
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigNavMoveSetMousePos = false;
    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);
    pages_init(window);
    nx::ui::theme_set_embedded_fonts(kNunito_700, int(sizeof kNunito_700), kFredoka_600, int(sizeof kFredoka_600));
    nx::ui::theme_set_embedded_icons(kLucide_launcher, int(sizeof kLucide_launcher));

    float font_scale = 0;
    std::string font_lang;
    nx::ui::ThemeFonts fonts;
    const auto t0 = std::chrono::steady_clock::now();
    bool run = true;
    int settle = 0;  // frames still drawn at full rate after an event (hover, popups opening)
    while (run) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, pages_busy() || shot || settle > 0 ||
                                         (io.BackendFlags & ImGuiBackendFlags_HasGamepad) ? 16 : 250)) {
            settle = 8;
            do {
                ImGui_ImplSDL3_ProcessEvent(&e);
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) pages_close_requested();
                if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) pages_drop(e.drop.data, e.drop.x, e.drop.y);
                if (e.type == SDL_EVENT_DROP_BEGIN || e.type == SDL_EVENT_DROP_POSITION) pages_drag(true, e.drop.x, e.drop.y);
                if (e.type == SDL_EVENT_DROP_COMPLETE || e.type == SDL_EVENT_MOUSE_MOTION) pages_drag(false, 0, 0);
            } while (SDL_PollEvent(&e));
        } else if (settle > 0) {
            settle--;
        }
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) continue;
        int ww = 0, wh = 0;
        SDL_GetWindowSize(window, &ww, &wh);
        float density = std::max(1.0f, SDL_GetWindowPixelDensity(window));
        float scale = nx::ui::theme_scale(float(ww), float(wh));
        if (std::fabs(scale * density - font_scale) > 0.04f || font_lang != nx::ui::ui_language()) {
            ImGui_ImplSDLRenderer3_DestroyFontsTexture();  // recreated by the next NewFrame
            fonts = nx::ui::theme_build_fonts(scale * density, "");
            io.FontGlobalScale = 1.0f / density;
            nx::ui::theme_apply_style(scale);
            pages_style(scale);
            font_scale = scale * density, font_lang = nx::ui::ui_language();
        }
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        ImGui::PushFont(fonts.body);
        run = pages_draw(scale, fonts.title, fonts.icons);
        ImGui::PopFont();
        ImGui::Render();
        SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(renderer, 251, 244, 220, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        if (shot && std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > shot_after) {
            if (SDL_Surface* s = SDL_RenderReadPixels(renderer, nullptr)) {
                if (!SDL_SaveBMP(s, shot)) std::fprintf(stderr, "SDL_SaveBMP: %s\n", SDL_GetError());
                SDL_DestroySurface(s);
            }
            run = false;
        }
        SDL_RenderPresent(renderer);
    }

    setup_cancel();      // never leave the setup running without its window
    prepare_shutdown();  // nor the preparation: stopped, its files left as they are for the next run
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
