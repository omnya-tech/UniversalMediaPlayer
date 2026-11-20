#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "app/i18n.h"

// محوّل صيغ الصوت والفيديو (core/converter.py) على FFmpeg: نسخ مباشر بلا
// إعادة ترميز حين يكفي، وإلا إعادة ترميز بالصيغة والجودة المختارتين.
namespace ump::converter {

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Cancelled : public std::runtime_error {
public:
    Cancelled() : std::runtime_error("cancelled") {}
};

struct MediaInfo {
    double duration = 0;
    unsigned long long fileSize = 0;
    std::string container;
    long long overallBitrate = 0;
    bool hasVideo = false;
    std::string videoCodec;
    int width = 0;
    int height = 0;
    double frameRate = 0;
    long long videoBitrate = 0;
    bool hasAudio = false;
    std::string audioCodec;
    int sampleRate = 0;
    int channels = 0;
    long long audioBitrate = 0;
};

MediaInfo probe(const std::filesystem::path& path, const I18n& i18n);

struct Job {
    std::filesystem::path input;
    std::filesystem::path output;
    std::string extension;
    bool video = false;
    long long audioBitrate = 0;  // 0: أعلى جودة
    long long videoBitrate = 0;  // 0: بلا معدل محدد
    int sampleRate = 0;          // 0: كالأصل
    int channels = 0;            // 0: كالأصل
    int width = 0;
    int height = 0;
    double frameRate = 0;
    int crf = -1;
};

// تحويل ملف واحد. progress بين 0 و1. cancel: يتوقف ويُحذف الناتج (Cancelled).
void convertFile(const Job& job, const std::function<void(double)>& progress, const std::atomic<bool>& cancel,
                 const I18n& i18n);

// ملف مسار لا يطابق ملفًا موجودًا: «اسم (2).mp3» وهكذا.
std::filesystem::path uniquePath(const std::filesystem::path& path);

// تحويل عدة ملفات بالترتيب في خيط بالخلفية. الردود من ذلك الخيط.
class BatchConverter {
public:
    struct Callbacks {
        std::function<void(int index, int total, const std::string& name, double fraction)> progress;
        std::function<void(int index, int total, const std::string& name, bool ok, const std::string& error)> fileDone;
        std::function<void(int succeeded, int failed, bool cancelled)> batchDone;
    };
    explicit BatchConverter(const I18n& i18n) : i18n_(i18n) {}
    ~BatchConverter();
    void start(std::vector<Job> jobs, Callbacks callbacks);
    void cancel() { *cancel_ = true; }

private:
    const I18n& i18n_;
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);
    std::thread thread_;
};

}  // namespace ump::converter
