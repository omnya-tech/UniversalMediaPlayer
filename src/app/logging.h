#pragma once

#include <filesystem>
#include <string>

namespace ump::logging {

// يفتح omnya.log للإضافة، ويدوّر الملف إذا تجاوز 2 ميجابايت.
bool init(const std::filesystem::path& file);

void info(const std::string& message);
void warning(const std::string& message);
void error(const std::string& message);

// يسجّل أي استثناء غير ملتقط قبل إنهاء العملية.
void installCrashHandler();

void shutdown();

}  // namespace ump::logging
