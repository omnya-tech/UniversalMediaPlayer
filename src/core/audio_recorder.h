#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "app/i18n.h"
#include "core/audio_dsp.h"

// مسجّل الصوت (core/audio_recorder.py) على PortAudio: من المايكروفون أو أي
// جهاز إدخال، ودمج جهازين اختياري، إلى WAV أو ترميز مباشر لصيغة أخرى.
namespace ump::recorder {

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Options {
    int device = -1;
    int sampleRate = 48000;
    int channels = 1;
    std::filesystem::path path;
    int bitDepth = 16;          // 16 أو 24 أو 32
    std::string extension = ".wav";
    long long audioBitrate = 0;
    int secondaryDevice = -1;   // -1: جهاز واحد
    std::string enhance = "off";
    bool exclusive = false;
    std::string voiceGate = "off";
    double gatePause = 1.0;
};

class AudioRecorder {
public:
    using Level = std::function<void(double rms, double peak)>;
    // fatal: التسجيل لا يكمل (يُحفظ ما سُجّل)، وغيره تنبيه والتسجيل مستمر.
    using ErrorHandler = std::function<void(const std::string& message, bool fatal)>;

    AudioRecorder(const I18n& i18n, Level onLevel, ErrorHandler onError);
    ~AudioRecorder();

    void start(const Options& options);
    // يرجع المدة المكتوبة بالثواني.
    double stop();
    void pause() { paused_ = true; }
    void resume() { paused_ = false; }

    bool recording() const { return recording_; }
    bool paused() const { return paused_; }
    double elapsedSeconds() const;
    bool lastHadNoAudio() const { return noAudio_; }
    int clipEvents() const { return clipEvents_; }
    bool hadClipping() const { return clipEvents_ >= 3; }
    double skippedSilenceSeconds() const;
    bool exclusiveRequested() const { return exclusiveRequested_; }
    bool usedExclusive() const { return usedExclusive_; }
    // عينات آخر تسجيل (لفحص المايكروفون فقط، حين keepSamples).
    void keepSamples(bool keep) { keepSamples_ = keep; }
    const std::vector<float>& keptSamples() const { return kept_; }

    struct Stream;
    struct Writer;

private:
    friend struct Stream;
    void openPrimary(const Options& options);
    bool probeExclusive(int device, int rate, int channels);
    std::string describeOpenFailure(const std::string& error) const;
    void onPrimary(const float* data, unsigned long frames, int channels, bool overflow);
    void onSecondary(const float* data, unsigned long frames, int channels, bool overflow);
    dsp::Block formatChannels(const float* data, unsigned long frames, int channels) const;
    void writerLoop();
    void trackClipping(const dsp::Block& block);
    dsp::Block takeSecondary(std::size_t count);
    dsp::Block mix(const dsp::Block& first, const dsp::Block& second);
    void write(const dsp::Block& block);
    void checkPrimaryAlive();

    const I18n& i18n_;
    Level onLevel_;
    ErrorHandler onError_;

    std::unique_ptr<Stream> primary_;
    std::unique_ptr<Stream> secondary_;
    std::unique_ptr<Writer> writer_;
    std::unique_ptr<dsp::FilterChain> rateConverter_;
    std::unique_ptr<dsp::VoiceEnhancer> enhancer_;
    std::unique_ptr<dsp::VoiceGate> gate_;
    dsp::TrackBalancer balancePrimary_;
    dsp::TrackBalancer balanceSecondary_;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<dsp::Block> primaryQueue_;
    std::deque<dsp::Block> secondaryQueue_;
    dsp::Block secondaryBuffer_;
    std::thread writerThread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> firstBlock_{false};
    std::atomic<bool> recording_{false};

    int sampleRate_ = 48000;
    int captureRate_ = 48000;
    int channels_ = 1;
    int bitDepth_ = 16;
    bool hasDual_ = false;
    bool exclusiveRequested_ = false;
    bool usedExclusive_ = false;
    bool noAudio_ = false;
    std::atomic<long long> framesWritten_{0};
    // آخر وصول للصوت من كل جهاز، لكشف فصله أثناء التسجيل
    std::atomic<double> lastPrimaryAt_{0};
    std::atomic<double> lastSecondaryAt_{0};
    bool primaryLostReported_ = false;
    bool secondaryLostReported_ = false;
    double startTime_ = 0;

    // المحاذاة بين الجهازين
    long long primaryFramesIn_ = 0;
    long long primaryFramesTaken_ = 0;
    bool secondaryStarted_ = false;
    long long secondaryPrefilled_ = 0;
    int secondaryUnderruns_ = 0;
    int secondaryOverruns_ = 0;
    int inputOverflows_ = 0;

    // التشبّع
    long long clippedSamples_ = 0;
    std::atomic<int> clipEvents_{0};
    long long samplesSeen_ = 0;
    long long clipLastSample_ = -1000000000;
    int clipRun_ = 0;

    bool keepSamples_ = false;
    std::vector<float> kept_;
};

}  // namespace ump::recorder
