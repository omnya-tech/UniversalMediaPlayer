#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ump {

// سطر ترجمة يُقرأ بقارئ الشاشة (core/subtitles.py).
struct Cue {
    double start = 0.0;
    double end = 0.0;
    std::string text;  // UTF-8 بلا رموز تنسيق
};

namespace subtitles {

// نص يُقرأ: بلا رموز تنسيق (<i> و{\an8})، وسطوره مضمومة بمسافة.
std::string cleanText(const std::string& text);

// SRT وWebVTT، وASS/SSA (أسطر Dialogue).
std::vector<Cue> parseSrt(const std::string& text);
std::vector<Cue> parseAss(const std::string& text);

// ملف ترجمة كامل: يُجرَّب UTF-8 ثم UTF-16 ثم العربية (1256) ثم 1252.
std::vector<Cue> parseFile(const std::filesystem::path& path);

// ملفات الترجمة بجانب الفيلم: فيلم.srt أولًا ثم فيلم.ar.srt وأمثالها.
std::vector<std::filesystem::path> externalFiles(const std::filesystem::path& media);

// أول ملف ترجمة بجانب الفيلم فيه سطور.
std::vector<Cue> loadExternal(const std::filesystem::path& media);

// رقم السطر المعروض الآن، أو لا شيء بين السطور.
std::optional<int> cueIndexAt(const std::vector<Cue>& cues, double position);

}  // namespace subtitles
}  // namespace ump
