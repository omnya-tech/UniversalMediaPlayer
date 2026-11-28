#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <wx/timer.h>

#include "core/engine.h"
#include "core/live_pitch.h"

namespace ump {
class I18n;
class Settings;
}

// محرك تشغيل محرر الوسائط وحده (gui/editor_player.py): صوت فقط بلا نافذة،
// مستقل عن المشغّل فلا يمس ما يُشغَّل فيه ولا قائمته ولا موضعه. زر «الموضع
// الحالي» والاختصارات الشبحية تقرأ موضعه هو: ما يسمعه المستخدم في المحرر.
class EditorPlayer {
public:
    using Announce = std::function<void(const std::string&)>;
    using OnPlaying = std::function<void(bool)>;
    // يفلت الملف من المشغّل قبل الكتابة فيه، ويرجع دالة تعيده (فارغة لو ليس فيه).
    using ReleaseElsewhere = std::function<std::function<void()>(const std::string&)>;

    struct Resume {
        bool mine = false;
        double position = 0;
        bool wasPlaying = false;
        std::function<void()> other;
    };

    EditorPlayer(const ump::Settings& settings, const ump::I18n& i18n, Announce announce, OnPlaying onPlaying,
                 ReleaseElsewhere releaseElsewhere);
    ~EditorPlayer();

    const std::string& currentPath() const { return path_; }
    bool isLoading() const { return loading_; }
    bool isPlaying() const;
    // الموضع بالثواني في الملف المفتوح، أو لا شيء بلا ملف.
    std::optional<double> position() const;
    int seekStep(const std::string& kind) const;

    void open(const std::string& path, std::optional<double> seekTo = std::nullopt,
              std::optional<std::pair<double, double>> range = std::nullopt, bool pauseAfter = false);
    std::optional<Resume> release(const std::string& path);
    void reopen(const std::string& path, const Resume& resume);

    // الترقيق والتضخيم على ما يُسمع الآن، بلا انقطاع (0: كما هو)
    void setLivePitch(double semitones, bool keepFormants);
    void setLiveGain(double decibels);

    void togglePlayPause();
    double seekRelative(double delta);
    std::optional<double> seekTo(double seconds);
    bool playRange(double start, double end);
    void close();

private:
    struct Pending {
        std::string path;
        std::optional<double> seekTo;
        std::optional<std::pair<double, double>> range;
        bool pauseAfter = false;
    };
    ump::Engine& engine();
    void stateChanged(ump::PlayerState state);
    void seekOrRestart(double seconds);
    void watch();
    void say(const std::string& text);

    const ump::Settings& settings_;
    const ump::I18n& i18n_;
    Announce announce_;
    OnPlaying onPlaying_;
    ReleaseElsewhere releaseElsewhere_;
    std::unique_ptr<ump::Engine> engine_;
    std::shared_ptr<ump::LivePitch> live_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::string path_;
    std::string loadingPath_;
    bool loading_ = false;
    bool initialized_ = false;
    ump::PlayerState state_ = ump::PlayerState::Idle;
    std::optional<Pending> pending_;
    std::optional<double> seekAfterPlay_;
    bool pauseAfter_ = false;
    std::optional<std::pair<double, double>> range_;
    wxTimer timer_;
    bool closed_ = false;
};
