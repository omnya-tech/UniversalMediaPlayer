#pragma once

#include <string>

namespace ump {

class I18n;
class Settings;

// دليل المستخدم ودليل الاختصارات كما في gui/user_guide.py. النصوص نفسها
// مأخوذة من النسخة البايثون (tools/gen_guide.py)، ومقادير التقديم
// والاختصارات التي غيّرها المستخدم تُكتب كما ضبطها.
namespace guide {

// صفحة HTML كاملة (F1).
std::string userGuideHtml(const I18n& i18n, const Settings& settings, const std::string& version);

// دليل الاختصارات مستندًا نصيًا منسقًا (Ctrl+Shift+H).
std::string shortcutsText(const I18n& i18n, const Settings& settings, const std::string& version);

}  // namespace guide
}  // namespace ump
