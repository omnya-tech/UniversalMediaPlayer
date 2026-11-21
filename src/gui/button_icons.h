#pragma once

#include <wx/bitmap.h>
#include <wx/button.h>

#include <initializer_list>
#include <string>
#include <utility>

// أيقونات صغيرة بجانب نص الأزرار في النوافذ، للمبصر (gui/button_icons.py).
// الزر يبقى بنصه، وقارئ الشاشة يقرأ النص وحده. تُرسم وقت التشغيل بحجم
// إعدادات العرض وبلون نص الزر، فتصلح في الفاتح والداكن والتباين العالي.
// الأنواع: add وremove وdelete وfavorite وrecord وup وdown وdownload وfolder
// وopen وsave وlink وrefresh وsearch وclock وclear وlist وplay وstop وpause.
namespace button_icons {

wxBitmap icon(wxButton* button, const std::string& kind);
// resize=false للأزرار ذات الحجم الثابت.
void setIcon(wxButton* button, const std::string& kind, bool resize = true);
void decorate(std::initializer_list<std::pair<wxButton*, const char*>> pairs);

}  // namespace button_icons
