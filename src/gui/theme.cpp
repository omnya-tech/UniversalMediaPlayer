#include "gui/theme.h"

#include <wx/settings.h>

#include <windows.h>

#include <cstring>

namespace theme {
namespace {

bool g_dark = false;
bool g_highContrast = false;

struct Rgb {
    const char* name;
    unsigned char r, g, b;
};

// _PALETTES في gui/theme.py. الشريط العلوي داكن في المظهرين.
constexpr Rgb kLight[] = {
    {"main_bg", 240, 243, 246},      {"header_bg", 30, 35, 45},
    {"controls_bg", 250, 252, 255},  {"header_text", 255, 255, 255},
    {"header_secondary", 170, 185, 205},
    {"time_text", 40, 50, 65},       {"time_playing", 0, 120, 215},
    {"time_idle", 0, 0, 0},          {"time_remaining", 100, 110, 125},
    {"volume_text", 0, 120, 0},      {"button_bg", 255, 255, 255},
    {"button_fg", 30, 35, 45},       {"play_fg", 0, 84, 166},
    {"seek_target", 230, 120, 0},    {"badge", 255, 190, 80},
};

constexpr Rgb kDark[] = {
    {"main_bg", 20, 20, 20},         {"header_bg", 30, 35, 45},
    {"controls_bg", 35, 40, 50},     {"header_text", 255, 255, 255},
    {"header_secondary", 170, 185, 205},
    {"time_text", 100, 180, 255},    {"time_playing", 100, 180, 255},
    {"time_idle", 255, 255, 255},    {"time_remaining", 180, 190, 205},
    {"volume_text", 120, 220, 120},  {"button_bg", 55, 60, 75},
    {"button_fg", 255, 255, 255},    {"play_fg", 255, 255, 255},
    {"seek_target", 255, 170, 60},   {"badge", 255, 190, 80},
};

bool windowsHighContrast() {
    HIGHCONTRASTW info{};
    info.cbSize = sizeof(info);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, info.cbSize, &info, 0)) {
        return (info.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return false;
}

}  // namespace

void apply(wxApp& app, const std::string& setting) {
    g_highContrast = windowsHighContrast();
    bool dark = false;
    if (setting == "dark") {
        dark = true;
    } else if (setting == "light") {
        dark = false;
    } else {
        dark = wxSystemSettings::GetAppearance().IsDark();
    }
    dark = dark && !g_highContrast;
    if (dark) {
        // «دائمًا»: الافتراضي لا يقلب شيئًا ما دام ويندوز نفسه فاتحًا.
        dark = app.MSWEnableDarkMode(wxApp::DarkMode_Always);
    }
    g_dark = dark;
}

bool isDark() { return g_dark; }

bool customColoursAllowed() { return !g_highContrast; }

wxColour colour(const char* name) {
    if (!customColoursAllowed()) {
        return wxNullColour;
    }
    const auto lookup = [name](const auto& palette) -> wxColour {
        for (const auto& entry : palette) {
            if (std::strcmp(entry.name, name) == 0) {
                return wxColour(entry.r, entry.g, entry.b);
            }
        }
        return wxNullColour;
    };
    return g_dark ? lookup(kDark) : lookup(kLight);
}

}  // namespace theme
