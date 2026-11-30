// The app's icon as pixels (brand.h): the windows' icon (app_icon.cpp) and the Project Dodo emblem the launcher and
// the settings screen draw (ui/theme.cpp, theme_logo).
#include "brand.h"

namespace nx {

const unsigned char kAppIconRgba[kAppIconSize * kAppIconSize * 4] = {
#include "app_icon_rgba.inc"
};

}  // namespace nx
