// The app's icon on its windows (computers): the taskbar's and the title bar's on Windows and Linux (X11), the Dock's
// on macOS for the game started by the launcher. Wayland takes it from the .desktop file named after the app id.
// From assets/acnhrecomp.png, as 128x128 RGBA (app_icon_pixels.cpp).
#include <SDL3/SDL.h>

#include "brand.h"

namespace nx::plat {

void set_window_icon(SDL_Window* window) {
    if (!window) return;
    SDL_Surface* s = SDL_CreateSurfaceFrom(kAppIconSize, kAppIconSize, SDL_PIXELFORMAT_ABGR8888,
                                           const_cast<unsigned char*>(kAppIconRgba), kAppIconSize * 4);
    if (!s) return;
    SDL_SetWindowIcon(window, s);
    SDL_DestroySurface(s);
}

}  // namespace nx::plat
