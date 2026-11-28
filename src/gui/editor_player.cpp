#include "gui/editor_player.h"

#include <wx/app.h>
#include <wx/filename.h>

#include <algorithm>
#include <cstdio>

#include "app/i18n.h"
#include "app/logging.h"
#include "app/settings.h"
#include "core/media_probe.h"

namespace {

constexpr int kWatchMs = 150;
// قفزة المستخدم بعيدًا عن المقطع تلغي الوقوف عند نهايته
constexpr double kRangeBefore = 1.0;
constexpr double kRangeAfter = 1.5;

bool sameFile(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) {
        return false;
    }
    wxFileName first(wxString::FromUTF8(a));
    wxFileName second(wxString::FromUTF8(b));
    first.MakeAbsolute();
    second.MakeAbsolute();
    return first.GetFullPath().CmpNoCase(second.GetFullPath()) == 0;
}

}  // namespace

EditorPlayer::EditorPlayer(const ump::Settings& settings, const ump::I18n& i18n, Announce announce,
                           OnPlaying onPlaying, ReleaseElsewhere releaseElsewhere)
    : settings_(settings),
      i18n_(i18n),
      announce_(std::move(announce)),
      onPlaying_(std::move(onPlaying)),
      releaseElsewhere_(std::move(releaseElsewhere)) {
    timer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { watch(); });
}

EditorPlayer::~EditorPlayer() { close(); }

ump::Engine& EditorPlayer::engine() {
    if (!engine_) {
        engine_ = std::make_unique<ump::Engine>();
        engine_->setAudioOnly(true);
        // الصوت يمر من البرنامج ليُرقَّق أثناء التشغيل، على جهاز الصوت المختار
        live_ = std::make_shared<ump::LivePitch>(settings_.text("audio_device", ""));
        if (live_->ready()) {
            engine_->setAudioTap(live_);
        } else {
            live_.reset();
        }
        std::string error;
        initialized_ = engine_->initialize(&error);
        std::weak_ptr<bool> alive = alive_;
        engine_->setStateHandler([this, alive](ump::PlayerState state) {
            wxTheApp->CallAfter([this, alive, state] {
                if (auto flag = alive.lock(); flag && *flag) {
                    stateChanged(state);
                }
            });
        });
        // رسالة المحرك عربية دائمًا وللسجل: المستخدم يسمع نص الواجهة بلغته
        engine_->setErrorHandler([this, alive](const std::string&) {
            wxTheApp->CallAfter([this, alive] {
                if (auto flag = alive.lock(); flag && *flag) {
                    say(i18n_.t("status_error_open"));
                }
            });
        });
    }
    return *engine_;
}

void EditorPlayer::say(const std::string& text) {
    if (!closed_ && announce_ && !text.empty()) {
        announce_(text);
    }
}

bool EditorPlayer::isPlaying() const { return engine_ && state_ == ump::PlayerState::Playing; }

std::optional<double> EditorPlayer::position() const {
    if (path_.empty() || !engine_) {
        return std::nullopt;
    }
    // ما يُسمع الآن متأخر عن VLC بقدر الترقيق والمخزن: [ و] على المسموع
    const double heard = engine_->position() - (live_ ? live_->latencySeconds() : 0.0);
    return std::max(0.0, heard);
}

void EditorPlayer::setLiveGain(double decibels) {
    if (live_) {
        live_->setGain(decibels);
    }
}

void EditorPlayer::setLivePitch(double semitones, bool keepFormants) {
    if (live_) {
        live_->setPitch(semitones, keepFormants);
    }
}

int EditorPlayer::seekStep(const std::string& kind) const { return settings_.seekStep(kind); }

void EditorPlayer::open(const std::string& path, std::optional<double> seekTo,
                        std::optional<std::pair<double, double>> range, bool pauseAfter) {
    if (loading_) {
        // الأحدث هو ما يريده المستخدم: يُفتح بعد انتهاء الحالي
        pending_ = Pending{path, seekTo, range, pauseAfter};
        return;
    }
    range_.reset();
    auto& player = engine();
    if (!initialized_) {
        return;
    }
    if (live_) {
        live_->start();
        player.setAudioTapChannels(ump::media_probe::audioChannels(path));
    }
    loading_ = true;
    loadingPath_ = path;
    seekAfterPlay_ = seekTo && *seekTo > 0 && *seekTo <= 1.0 ? seekTo : std::nullopt;
    pauseAfter_ = pauseAfter;
    range_ = range;
    if (!player.open(path, seekTo.value_or(0.0))) {
        loading_ = false;
        loadingPath_.clear();
        path_.clear();
        range_.reset();
        return;
    }
    timer_.Start(kWatchMs);
}

void EditorPlayer::stateChanged(ump::PlayerState state) {
    if (closed_) {
        return;
    }
    if (state == ump::PlayerState::Buffering &&
        (state_ == ump::PlayerState::Playing || state_ == ump::PlayerState::Paused)) {
        return;
    }
    state_ = state;
    if (loading_ && (state == ump::PlayerState::Playing || state == ump::PlayerState::Error)) {
        loading_ = false;
        const std::string opened = loadingPath_;
        loadingPath_.clear();
        auto pending = std::move(pending_);
        pending_.reset();
        if (pending && !sameFile(pending->path, opened)) {
            open(pending->path, pending->seekTo, pending->range, pending->pauseAfter);
            return;
        }
        path_ = state == ump::PlayerState::Playing ? opened : std::string();
        if (state == ump::PlayerState::Playing && pauseAfter_) {
            pauseAfter_ = false;
            std::weak_ptr<bool> alive = alive_;
            const std::string path = opened;
            wxTheApp->CallAfter([this, alive, path] {
                if (auto flag = alive.lock(); flag && *flag && sameFile(path_, path) && engine_) {
                    engine_->pause();
                }
            });
        }
    }
    if (state == ump::PlayerState::Playing && seekAfterPlay_) {
        const double target = *seekAfterPlay_;
        seekAfterPlay_.reset();
        engine().seek(target);
    }
    if (onPlaying_) {
        onPlaying_(state == ump::PlayerState::Playing);
    }
}

std::optional<EditorPlayer::Resume> EditorPlayer::release(const std::string& path) {
    Resume resume;
    if (sameFile(path_, path) && engine_) {
        resume.mine = true;
        resume.position = engine_->position();
        resume.wasPlaying = state_ == ump::PlayerState::Playing;
        engine_->close();
        state_ = ump::PlayerState::Stopped;
        path_.clear();
        range_.reset();
    }
    if (releaseElsewhere_) {
        resume.other = releaseElsewhere_(path);
    }
    if (!resume.mine && !resume.other) {
        return std::nullopt;
    }
    return resume;
}

void EditorPlayer::reopen(const std::string& path, const Resume& resume) {
    if (resume.mine) {
        open(path, resume.position > 0 ? std::optional<double>(resume.position) : std::nullopt, std::nullopt,
             !resume.wasPlaying);
    }
    if (resume.other) {
        resume.other();
    }
}

void EditorPlayer::seekOrRestart(double seconds) {
    auto& player = engine();
    if (state_ == ump::PlayerState::Ended || state_ == ump::PlayerState::Stopped) {
        // VLC بعد نهاية الملف يحتاج تشغيلًا جديدًا ثم القفز
        player.stop();
        player.play();
        seekAfterPlay_ = seconds;
    } else {
        player.seek(seconds);
    }
}

void EditorPlayer::togglePlayPause() {
    auto& player = engine();
    if (state_ == ump::PlayerState::Ended || state_ == ump::PlayerState::Stopped) {
        seekOrRestart(0);
    } else {
        player.togglePause();
    }
}

double EditorPlayer::seekRelative(double delta) {
    auto& player = engine();
    double target = std::max(0.0, player.position() + delta);
    const double length = player.length();
    if (length > 0) {
        target = std::min(target, length);
    }
    seekOrRestart(target);
    return target;
}

std::optional<double> EditorPlayer::seekTo(double seconds) {
    auto& player = engine();
    const double length = player.length();
    if (length > 0 && seconds > length) {
        return std::nullopt;
    }
    seekOrRestart(seconds);
    // «تسمع من عنده»: الموقوف مؤقتًا يكمل من الوقت المطلوب
    if (state_ == ump::PlayerState::Paused) {
        player.play();
    }
    return seconds;
}

bool EditorPlayer::playRange(double start, double end) {
    if (!seekTo(start)) {
        return false;
    }
    range_ = std::make_pair(start, end);
    timer_.Start(kWatchMs);
    return true;
}

void EditorPlayer::watch() {
    if (closed_ || !range_ || !engine_ || loading_) {
        return;
    }
    const auto [start, end] = *range_;
    const double position = engine_->position();
    if (position < start - kRangeBefore || position > end + kRangeAfter) {
        range_.reset();
    } else if (position >= end) {
        range_.reset();
        engine_->pause();
        say(i18n_.t("announce_range_end"));
    }
}

void EditorPlayer::close() {
    if (closed_) {
        return;
    }
    if (live_ && engine_ && !path_.empty()) {
        char text[128] = {};
        std::snprintf(text, sizeof(text), "مشغّل المحرر عند الإغلاق: الموضع %.2f، وما خرج إلى الجهاز %.2f",
                      position().value_or(-1.0), live_->heardSeconds());
        ump::logging::info(text);
    }
    closed_ = true;
    *alive_ = false;
    timer_.Stop();
    if (engine_) {
        engine_->setStateHandler({});
        engine_->setErrorHandler({});
        engine_->close();
        engine_->shutdown();
        engine_.reset();
        live_.reset();
    }
    path_.clear();
}
