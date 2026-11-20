#pragma once

#include <functional>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include "core/chapters.h"

namespace ump {

enum class PlayerState {
    Idle,
    Opening,
    Buffering,
    Playing,
    Paused,
    Stopped,
    Ended,
    Error,
};

// غلاف رقيق حول libVLC، بنفس سلوك core/engine.py: فتح ملف أو رابط،
// تشغيل/إيقاف/استكمال، صوت وكتم، سرعة، وإخراج الفيديو في نافذة.
// كل الدوال تُستدعى من خيط الواجهة، ما عدا معالجات الأحداث التي قد
// تُستدعى من خيوط VLC: على المستمع إعادة نشرها إلى خيط الواجهة.
class Engine {
public:
    using StateHandler = std::function<void(PlayerState)>;
    using ErrorHandler = std::function<void(const std::string&)>;
    using LengthHandler = std::function<void(double)>;
    using MediaHandler = std::function<void()>;

    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // صوت فقط بلا نافذة فيديو (audio_only في PlayerEngine)، قبل initialize.
    void setAudioOnly(bool audioOnly);
    bool initialize(std::string* error);
    void shutdown();
    bool available() const;
    // إصدار libVLC، أو "" إن لم يُحمَّل.
    std::string version() const;

    // mrl: مسار محلي UTF-8 أو رابط بث. startSeconds للاستكمال.
    bool open(const std::string& mrl, double startSeconds = 0.0);
    void play();
    void pause();
    void togglePause();
    void stop();
    // يغلق الملف ويفلته (release_file): ويندوز لا يكتب في ملف يقفله VLC.
    void close();

    bool isPlaying() const;
    bool isPaused() const;
    bool hasMedia() const;

    // نافذة إخراج الفيديو (HWND). يُطبَّق على المشغل الحالي وفورًا.
    void setVideoWindow(void* hwnd);
    bool hasVideoOutput() const;

    // «يُذاع الآن» في البث (ICY)، وإلا اسم المحطة؛ "" لغير البث.
    std::string streamTitle() const;

    // فصول الملف كما يقرؤها VLC (m4b وmp4 وmkv)، بعد بدء التشغيل.
    std::vector<Chapter> chapters() const;

    double position() const;  // ثوانٍ
    double length() const;    // ثوانٍ، 0 للبث المباشر
    void seek(double seconds);
    void seekRelative(double deltaSeconds, double minimum, double maximum);

    int volume() const;
    void setVolume(int percent);
    bool muted() const;
    void setMuted(bool muted);

    double rate() const;
    void setRate(double rate);
    // المعادل (PlayerEngine.set_equalizer): لا شيء يطفيه، وإلا التضخيم
    // المسبق وقيم النطاقات بالديسيبل. يُطبَّق على كل ملف يُفتح بعده.
    struct Equalizer {
        double preamp = 0.0;
        std::vector<double> bands;
    };
    void setEqualizer(const std::optional<Equalizer>& equalizer);

    // المرور السريع فوق السكوت (begin_fast_silence): مكتوم بأربعة أضعاف
    // السرعة، ثم السرعة والكتم كما كانا.
    static constexpr double kSilenceRate = 4.0;
    void beginFastSilence();
    void endFastSilence();
    bool inFastSilence() const;

    // أجهزة الصوت في ويندوز الآن: (المعرّف، الاسم). "" معرّف جهاز ويندوز
    // الافتراضي. الجهاز يُطبَّق فورًا ويبقى للملفات التالية.
    std::vector<std::pair<std::string, std::string>> audioDevices() const;
    void setAudioDevice(const std::string& id);
    std::string audioDevice() const;
    // قيم نمط جاهز من libvlc بترتيبه (get_equalizer_preset_values).
    std::optional<Equalizer> presetValues(int index) const;

    void setStateHandler(StateHandler handler);
    void setErrorHandler(ErrorHandler handler);
    void setLengthHandler(LengthHandler handler);
    void setMediaHandler(MediaHandler handler);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace ump
