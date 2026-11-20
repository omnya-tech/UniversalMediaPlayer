#pragma once

#include <filesystem>
#include <string>

namespace ump::paths {

// %APPDATA%\Omnya — نفس مجلد بيانات النسخة البايثون، فتُقرأ إعدادات
// المستخدم ومواضعه المحفوظة كما هي.
std::filesystem::path appDataDir();
std::filesystem::path settingsFile();
std::filesystem::path logFile();
std::filesystem::path tokenFile();
std::filesystem::path exeDir();

std::string toUtf8(const std::wstring& text);
std::wstring toWide(const std::string& text);
std::string pathToUtf8(const std::filesystem::path& path);
std::filesystem::path pathFromUtf8(const std::string& text);

}  // namespace ump::paths
