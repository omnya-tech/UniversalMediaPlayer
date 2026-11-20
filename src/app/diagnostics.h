#pragma once

#include <filesystem>
#include <string>

namespace ump {

class Settings;

// تقرير تشخيصي نصي كما في core/diagnostics.py، بلا أي معرّف شخصي: لا اسم
// جهاز ولا اسم مستخدم ولا مسارات ولا أسماء ملفات. الغالب أنه يُنشر في
// مجموعة عامة.
namespace diagnostics {

std::string buildReport(const std::string& appVersion, const Settings& settings,
                        const std::string& vlcVersion, const std::filesystem::path& logPath);

// يشيل مجلد المستخدم واسمه من النص (<HOME> و<USER>).
std::string redact(const std::string& text);

// فحص أخير قبل الحفظ: هل تسرّب ما يعرّف صاحب التقرير؟
bool containsPersonalInformation(const std::string& report);

}  // namespace diagnostics
}  // namespace ump
