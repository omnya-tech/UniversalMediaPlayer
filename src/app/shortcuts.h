#pragma once

#include <string>
#include <vector>

namespace ump {

class Settings;
class I18n;

// جدول اختصارات النافذة الرئيسية، منقول كما هو من core/shortcuts.py:
// المعرّف، والتركيبة الافتراضية بصيغة wx ("Ctrl+Shift+U")، وهل هو ثابت لا
// يغيّره المستخدم. ما غيّره المستخدم من خيارات النسخة البايثون محفوظ في
// custom_shortcuts بالملف المشترك، فتظهر تركيبته هنا أيضًا.
namespace shortcuts {

// التركيبة الآن: ما اختاره المستخدم، أو الافتراضية للثابت ولما لم يغيّره.
// "" للمعرّف غير المعروف.
std::string current(const std::string& id, const Settings& settings);

// للقوائم: مثل current، لكن "" لحرف وحده إن أطفأ المستخدم اختصارات
// الحرف الواحد (KeyboardMixin._shortcut).
std::string forMenu(const std::string& id, const Settings& settings);

// هل التركيبة حرف أو رقم وحده بلا مفتاح مساعد.
bool isSingleKey(const std::string& combo);

struct Info {
    std::string id;
    std::string labelKey;  // اسم الأمر في الترجمة
    std::string defaultCombo;
    bool fixed = false;
};

// الجدول كله بترتيبه (لدليل الاختصارات).
std::vector<Info> all();

// التركيبة كما تُكتب في الرسائل والدليل: «Ctrl + Shift + U».
std::string display(const std::string& combo, const I18n& i18n);

}  // namespace shortcuts
}  // namespace ump
