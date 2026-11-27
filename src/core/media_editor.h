#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "app/i18n.h"
#include "core/chapters.h"
#include "core/converter.h"

// محرر الوسائط (core/media_editor.py وcore/editor_extra.py وcore/audio_enhance.py
// وcore/tags.py): القص والدمج بنسخ الحزم كما هي، أو بإعادة الترميز للقص
// الدقيق، وتحسين الصوت، والفصول، واستخراج الصوت، وبيانات الملف وغلافه.
namespace ump::editor {

namespace fs = std::filesystem;
using Cancelled = converter::Cancelled;
using Progress = std::function<void(double)>;

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Source {
    fs::path path;
    double start = 0;
    std::optional<double> end;  // بلا قيمة: آخر الملف
};

double duration(const fs::path& path, const I18n& i18n);
bool hasVideo(const fs::path& path, const I18n& i18n);
// وقت آخر إطار مفتاحي عند الوقت أو قبله (من بداية الملف).
double keyframeBefore(const fs::path& path, double seconds, const I18n& i18n);

// المقاطع متتالية في ملف واحد بصيغة المقطع الأول.
void write(const std::vector<Source>& sources, const fs::path& output, const std::atomic<bool>& cancel,
           const Progress& progress, const I18n& i18n, bool precise = false, bool merging = false);

// يرجع وقت التقسيم الفعلي.
double splitFile(const fs::path& path, double at, const fs::path& first, const fs::path& second,
                 const std::atomic<bool>& cancel, const Progress& progress, const I18n& i18n, bool precise);
std::vector<double> splitIntoParts(const fs::path& path, const std::vector<double>& points,
                                   const std::vector<fs::path>& outputs, const std::atomic<bool>& cancel,
                                   const Progress& progress, const I18n& i18n, bool precise);
void extractSegments(const fs::path& path, const std::vector<std::pair<double, double>>& segments,
                     const fs::path& output, const std::atomic<bool>& cancel, const Progress& progress,
                     const I18n& i18n, bool precise);
void mergeFiles(const std::vector<fs::path>& paths, const fs::path& output, const std::atomic<bool>& cancel,
                const Progress& progress, const I18n& i18n);
// (المدة قبل، المدة بعد). threshold: بلا قيمة تلقائي.
std::pair<double, double> removeSilence(const fs::path& path, const fs::path& output, std::optional<double> threshold,
                                        double minSilence, double padding, const std::atomic<bool>& cancel,
                                        const Progress& progress, const I18n& i18n, bool precise);
void cutOut(const fs::path& path, double start, double end, const fs::path& output, const std::atomic<bool>& cancel,
            const Progress& progress, const I18n& i18n, bool precise);
// فصول من العلامات [(الثانية، الاسم)]؛ يرجع عددها.
int writeChapters(const fs::path& path, std::vector<std::pair<double, std::string>> marks, const fs::path& output,
                  const std::atomic<bool>& cancel, const Progress& progress, const I18n& i18n);
// مسار الصوت كما هو في ملف صوتي؛ يرجع مسار الناتج.
fs::path extractAudio(const fs::path& path, const fs::path& outputBase, const std::atomic<bool>& cancel,
                      const Progress& progress, const I18n& i18n);

// فصول الملف بـ FFmpeg (core/chapters.read_chapters): فارغة لو أقل من فصلين.
std::vector<Chapter> readChapters(const fs::path& path);
// «الكتاب - 01 المقدمة» لكل فصل (chapter_outputs).
std::vector<fs::path> chapterOutputs(const fs::path& base, const std::string& extension,
                                     const std::vector<Chapter>& chapters);
std::vector<double> splitByChapters(const fs::path& path, const std::vector<Chapter>& chapters,
                                    const std::vector<fs::path>& outputs, const std::atomic<bool>& cancel,
                                    const Progress& progress, const I18n& i18n, bool precise);
// امتدادات تقبل كتابة الفصول (CHAPTER_EXTENSIONS).
bool supportsChapters(const fs::path& path);

// نقاط التقسيم وحذف السكوت (core/silence.py).
std::vector<double> equalPoints(double duration, double partSeconds);
std::vector<double> silencePoints(const std::vector<std::pair<double, double>>& silences);
std::vector<double> pointsNearSilence(double duration, const std::vector<std::pair<double, double>>& silences,
                                      double partSeconds);
std::vector<std::pair<double, double>> keepSegments(double duration,
                                                    const std::vector<std::pair<double, double>>& silences,
                                                    double padding);

// تحسين الصوت (core/audio_enhance.py).
struct EnhanceOptions {
    std::string clean = "off";  // off وclean وdenoise
    bool level = false;
    bool normalize = false;
    int gainDb = 0;
    double fadeIn = 0;
    double fadeOut = 0;
    // الترقيق (موجب) والتضخيم (سالب) بأنصاف درجات، والسرعة كما هي
    int pitchSemitones = 0;
    // طابع الصوت كما هو مع الترقيق والتضخيم
    bool keepFormants = true;
    bool hasWork() const {
        return clean != "off" || level || normalize || gainDb != 0 || fadeIn > 0 || fadeOut > 0 || pitchSemitones != 0;
    }
};
void enhanceFile(const fs::path& path, const fs::path& output, const EnhanceOptions& options,
                 const std::atomic<bool>& cancel, const Progress& progress, const I18n& i18n);
// عينة للسماع قبل التنفيذ: seconds ثانية من start بالإعدادات نفسها، صوتًا فقط
// في ملف WAV (output). الظهور التدريجي فيها لو بدأت من أول الملف، والخفوت لا.
void enhancePreview(const fs::path& path, double start, double seconds, const fs::path& output,
                    const EnhanceOptions& options, const std::atomic<bool>& cancel, const I18n& i18n);

// بيانات الملف وغلافه (core/tags.py).
const std::vector<std::string>& tagFields();
bool supportsCover(const fs::path& path);
struct Tags {
    std::map<std::string, std::string> values;
    bool hasCover = false;
};
Tags readTags(const fs::path& path, const I18n& i18n);
void saveCover(const fs::path& path, const fs::path& image, const I18n& i18n);
// cover: "keep" أو "remove" أو مسار صورة.
void writeTags(const fs::path& path, const std::map<std::string, std::string>& tags, const std::string& cover,
               const std::atomic<bool>& cancel, const I18n& i18n);

}  // namespace ump::editor
