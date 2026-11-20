#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ump {
class I18n;
class Settings;
}

// الاختصارات الشبحية لمحرر الوسائط (gui/editor_hotkeys.py): اختصارات عامة
// (RegisterHotKey) تعمل والبرنامج في الخلفية. كل اختصار (المساعدة، المفتاح)
// بالأسماء المحفوظة في الملف المشترك (editor_hotkey_<الفعل>).
namespace ump::editor_hotkeys {

using Combo = std::pair<std::string, std::string>;

struct ModifierChoice {
    const char* name;   // المحفوظ: ctrl+alt+shift
    int flags;          // wxMOD_*
    const char* label;  // المعروض: Ctrl+Alt+Shift
};
const std::vector<ModifierChoice>& modifierChoices();
// (الاسم المحفوظ والمعروض، رمز المفتاح لـ RegisterHotKey)
const std::vector<std::pair<std::string, int>>& keyChoices();

// الأفعال بترتيب عرضها.
const std::vector<std::string>& actions();
Combo defaultCombo(const std::string& action);
constexpr int kIdBase = 0xB320;
int idFor(const std::string& action);
// الفعل لرقم الاختصار، أو "".
std::string actionFor(int hotkeyId);

std::map<std::string, Combo> current(const Settings& settings);
std::string comboText(const Combo& combo);
int modifierFlags(const std::string& name);
int keyCode(const std::string& name);
std::vector<std::pair<std::string, std::string>> findDuplicates(const std::map<std::string, Combo>& mapping);
std::string helpText(const I18n& i18n, const std::map<std::string, Combo>& mapping);

}  // namespace ump::editor_hotkeys
