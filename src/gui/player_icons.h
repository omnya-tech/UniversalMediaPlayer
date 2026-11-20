#pragma once

#include <wx/bitmap.h>
#include <wx/colour.h>

// أيقونات أزرار التحكم، مرسومة وقت التشغيل كما في gui/player_icons.py:
// حادّة مع تكبير الشاشة، وبلون نص الزر فتناسب الفاتح والداكن والتباين
// العالي، ولا ملفات صور تضيع من البناء. الاتجاه يتبع الزمن لا القراءة:
// التقديم لليمين حتى في الواجهة العربية.
namespace player_icons {

wxBitmap play(int size, double scale, const wxColour& colour);
wxBitmap pause(int size, double scale, const wxColour& colour);
wxBitmap stop(int size, double scale, const wxColour& colour);
wxBitmap rewind(int size, double scale, const wxColour& colour);
wxBitmap forward(int size, double scale, const wxColour& colour);
wxBitmap previous(int size, double scale, const wxColour& colour);
wxBitmap next(int size, double scale, const wxColour& colour);

}  // namespace player_icons
