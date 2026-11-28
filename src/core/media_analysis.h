#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/subtitles.h"

// ما يحتاج FFmpeg لقراءة الملف نفسه: تحليل السكوت (core/silence.py)،
// والترجمة النصية داخل الفيلم (embedded_cues في core/subtitles.py).
namespace ump::analysis {

using Silence = std::pair<double, double>;  // (بداية، نهاية) بالثواني

// مستوى تخطي السكوت (SKIP_LEVELS): أقصر سكوت يُتخطى، وكم يعلو على أهدأ ما
// في الملف بالديسيبل، وكم يبقى من آخره قبل الكلام.
struct SkipLevel {
    double minSilence;
    double marginDb;
    double keep;
};
SkipLevel skipLevel(const std::string& name);
inline constexpr const char* kSkipLevelNames[] = {"light", "medium", "strong", "max"};
inline constexpr const char* kDefaultSkipLevel = "medium";

// فترات السكوت بالحساسية التلقائية (AUTO_THRESHOLD). partial تُستدعى بما
// وُجد حتى الآن كل 20 ثانية من الصوت في أول دقيقتين ثم كل دقيقتين، فيبدأ
// التخطي من أول الملف ولا ينتظر تحليله كله. cancel يوقف القراءة.
std::vector<Silence> findSilences(const std::filesystem::path& path, double minSilence,
                                  double marginDb, const std::atomic<bool>& cancel,
                                  const std::function<void(std::vector<Silence>)>& partial);

// مثلها بحد ثابت بالديسيبل (fixedDb) أو تلقائي (بلا قيمة)، وprogress بين 0 و1
// (حذف السكوت والتقسيم التلقائي في محرر الوسائط).
std::vector<Silence> findSilencesWith(const std::filesystem::path& path, std::optional<double> fixedDb,
                                      double minSilence, double marginDb, const std::atomic<bool>& cancel,
                                      const std::function<void(std::vector<Silence>)>& partial,
                                      const std::function<void(double)>& progress);

// علو الصوت بالديسيبل (متوسط طاقة النوافذ غير الصامتة) في أول maxSeconds من
// الملف، أو لا شيء لو قلّ الصوت عن خمس ثوانٍ. لتوحيد علو محطات الراديو.
std::optional<double> loudnessDb(const std::filesystem::path& path, double maxSeconds);

// أول ترجمة نصية داخل الفيلم (SRT أو ASS أو mov_text أو WebVTT)؛ الصور لا تُقرأ.
std::vector<Cue> embeddedCues(const std::filesystem::path& path);

}  // namespace ump::analysis
