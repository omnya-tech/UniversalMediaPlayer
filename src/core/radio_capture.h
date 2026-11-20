#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/radio_library.h"

// حفظ بث الراديو على الجهاز كما ترسله الإذاعة، بلا إعادة ترميز
// (core/radio_capture.py). أساس الرجوع في البث (مقاطع بالساعة في مجلد المحطة،
// واسم المقطع وقت بدايته 20261026-090000.mp3) والتسجيل النقي (ملف واحد).
// المجلدات والملفات بصيغة النسخة البايثون نفسها، فما حفظته إحداهما تقرؤه الأخرى.
namespace ump::radio_capture {

constexpr double kSegmentSeconds = 3600;

// مجلد المحطة: أول 16 حرفًا من SHA1 لرابطها.
std::filesystem::path stationFolder(const std::filesystem::path& root, const std::string& url);
void writeStationInfo(const std::filesystem::path& folder, const std::string& url, const std::string& name);
std::pair<std::string, std::string> readStationInfo(const std::filesystem::path& folder);

struct Segment {
    std::filesystem::path path;
    double start = 0;  // ثوانٍ منذ 1970
    double end = 0;
};

// مقاطع المجلد بالترتيب؛ live: الحفظ يعمل فآخر مقطع يمتد للحظة الحالية.
std::vector<Segment> segments(const std::filesystem::path& folder, bool live = false);
// (رقم المقطع، الثانية داخله) للوقت when، أو لا شيء لو بعد آخر ما حُفظ.
std::optional<std::pair<std::size_t, double>> locate(const std::vector<Segment>& found, double when);
int prune(const std::filesystem::path& folder, double keepSeconds);
unsigned long long folderSize(const std::filesystem::path& folder);
// عدة مدد [(البداية، النهاية)] من المقاطع في ملف واحد بصيغة الإذاعة (recordBase
// بلا امتداد). مسار الملف، أو "" لو لا شيء محفوظ فيها.
std::filesystem::path saveRanges(const std::vector<Segment>& found,
                                 const std::vector<std::pair<double, double>>& ranges,
                                 const std::filesystem::path& recordBase);

// رابط النسخة التي تُسجَّل: «highest» الأعلى جودة أو «lowest» الأقل من نسخ
// الإذاعة نفسها (core/radio_recording.recording_copy).
std::string recordingCopy(const std::vector<RadioStation>& stations, const std::string& url, const std::string& which);

// يحفظ البث في خيط خلفي حتى stop(). folder: الرجوع في البث (مقاطع بالساعة)؛
// recordBase: التسجيل في ملف واحد، والامتداد حسب ترميز الإذاعة.
class StreamCapture {
public:
    static std::shared_ptr<StreamCapture> startFolder(const std::string& url, const std::filesystem::path& folder);
    static std::shared_ptr<StreamCapture> startRecording(const std::string& url,
                                                         const std::filesystem::path& recordBase);
    ~StreamCapture();

    void stop(bool wait);
    bool running() const;
    // مسار آخر ملف فُتح للكتابة ("" لو لم يُكتب شيء بعد)، ووقت البدء.
    std::filesystem::path path() const;
    double startedAt() const;

    struct State;

private:
    StreamCapture() = default;
    std::shared_ptr<State> state_;
};

}  // namespace ump::radio_capture
