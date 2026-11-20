#pragma once

#include <wx/app.h>
#include <wx/colour.h>

#include <string>

// مظهر البرنامج كما في gui/theme.py: يتبع ويندوز، أو فاتح، أو داكن.
// يُحسم مرة واحدة عند البدء (قبل أي نافذة: الوضع الداكن في ويندوز لا
// يُفعَّل بعدها). والتباين العالي يتقدم على كل اختيار: لا لون من البرنامج.
namespace theme {

// setting: قيمة ui_theme ("system" أو "light" أو "dark").
void apply(wxApp& app, const std::string& setting);

bool isDark();
bool customColoursAllowed();

// لون من لوحة المظهر الحالي، أو wxNullColour (لون النظام) في التباين العالي.
// الأسماء نفسها في _PALETTES: main_bg، header_bg، controls_bg، header_text...
wxColour colour(const char* name);

}  // namespace theme
