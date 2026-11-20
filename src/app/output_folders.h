#pragma once

#include <filesystem>
#include <string>

namespace ump {
class Settings;

// مجلدات الحفظ كما تحسبها النسخة البايثون (Settings.resolve_output_folders):
// المجلد الرئيسي في «المستندات» وأسماء الفرعية محفوظة في output_folders.
// kind: recordings وconverted وeditor_audio وeditor_video.
std::filesystem::path defaultOutputFolder(const Settings& settings, const std::string& kind);
// مجلد اختاره المستخدم (settingKey) إن وُجد، وإلا الافتراضي؛ ويُنشأ.
std::filesystem::path outputFolder(const Settings& settings, const char* settingKey, const std::string& kind);

}  // namespace ump
