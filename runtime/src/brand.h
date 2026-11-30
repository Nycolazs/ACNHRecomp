// The project's name as players see it: Project Dodo, "New Horizons Recomp" (formerly ACNHRecomp). Shown text only:
// window titles, dialogs, shortcuts, the bug report. The executables, the app id io.github.acnhrecomp, the data and
// config folders, the release assets and the repository keep their acnhrecomp names, so installed copies, saves and
// the 0.11.0 updater keep working.
#pragma once

#include <string>

#define NX_PRODUCT_NAME "Project Dodo"
#define NX_PRODUCT_TAGLINE "New Horizons Recomp"

// The game's window: "Project Dodo — Animal Crossing: New Horizons" (the dash as UTF-8 bytes, whatever the compiler's
// source code page).
inline std::string nx_game_window_title(const char* game) { return std::string(NX_PRODUCT_NAME " \xE2\x80\x94 ") + game; }
