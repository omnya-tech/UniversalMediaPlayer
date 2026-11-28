#include "core/engine.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>

#include "app/logging.h"
#include "app/paths.h"
#include "core/formats.h"

#if UMP_HAVE_VLC
#include <vlc/vlc.h>
#endif

namespace ump {

#if UMP_HAVE_VLC

namespace {

// نفس حدود النسخة البايثون (_MIN/_MAX_PLAYBACK_SPEED).
constexpr double kMinRate = 0.5;
constexpr double kMaxRate = 2.0;

struct Handlers {
    Engine::StateHandler state;
    Engine::ErrorHandler error;
    Engine::LengthHandler length;
    Engine::MediaHandler media;
};

// VLC بجانب البرنامج في مجلد خاص بالمعمارية، حتى تجتمع نسختا 64 و32 بت
// في مجلد واحد. المجلد نفسه كاحتياط لتوزيعات قديمة.
std::filesystem::path findVlcDir() {
#ifdef _WIN64
    const wchar_t* const archFolder = L"vlc-x64";
#else
    const wchar_t* const archFolder = L"vlc-x86";
#endif
    const auto exe = paths::exeDir();
    for (const auto& dir : {exe / archFolder, exe}) {
        std::error_code error;
        if (std::filesystem::exists(dir / L"libvlc.dll", error)) {
            return dir;
        }
    }
    return {};
}

}  // namespace

struct Engine::Impl {
    bool audioOnly = false;
    libvlc_instance_t* instance = nullptr;
    libvlc_media_player_t* player = nullptr;
    libvlc_event_manager_t* events = nullptr;
    void* hwnd = nullptr;

    std::atomic<bool> shuttingDown{false};
    std::atomic<bool> hasMedia{false};
    std::atomic<int> state{static_cast<int>(PlayerState::Idle)};
    std::atomic<long long> lengthMs{0};
    std::atomic<int> volume{100};
    std::atomic<bool> muted{false};
    std::atomic<float> rate{1.0f};
    std::optional<Engine::Equalizer> equalizer;  // تحت apiMutex
    std::string audioDevice;                     // تحت apiMutex
    std::atomic<bool> fastSilence{false};
    std::atomic<bool> isStream{false};
    std::shared_ptr<Engine::AudioTap> tap;  // يُضبط قبل open

    std::atomic<int> tapChannels{AudioTap::kChannels};  // ما اتُّفق عليه مع VLC فعلًا

    // VLC يسلّم عينات 16 بت (صيغة مفكك PCM نفسه، فلا تحويل عنده)، وتُحوَّل هنا
    // إلى float بقناتين
    static void tapPlay(void* data, const void* samples, unsigned count, int64_t) {
        auto* self = static_cast<Impl*>(data);
        auto& tap = self->tap;
        if (!tap || !samples || !count) return;
        const int channels = self->tapChannels.load();
        const auto* input = static_cast<const int16_t*>(samples);
        thread_local std::vector<float> stereo;
        stereo.resize(static_cast<std::size_t>(count) * AudioTap::kChannels);
        constexpr float scale = 1.0f / 32768.0f;
        for (unsigned i = 0; i < count; ++i) {
            const float left = input[i * static_cast<unsigned>(channels)] * scale;
            const float right = channels > 1 ? input[i * static_cast<unsigned>(channels) + 1] * scale : left;
            stereo[i * 2] = left;
            stereo[i * 2 + 1] = right;
        }
        tap->play(stereo.data(), count);
    }
    static void tapPause(void* data, int64_t) {
        if (auto& tap = static_cast<Impl*>(data)->tap) tap->pause(true);
    }
    static void tapResume(void* data, int64_t) {
        if (auto& tap = static_cast<Impl*>(data)->tap) tap->pause(false);
    }
    static void tapFlush(void* data, int64_t) {
        if (auto& tap = static_cast<Impl*>(data)->tap) tap->flush();
    }
    static void tapDrain(void*) {}
    static void tapVolume(void* data, float level, bool mute) {
        if (auto& tap = static_cast<Impl*>(data)->tap) tap->volume(level, mute);
    }

    void applyEqualizerLocked();

    std::mutex apiMutex;
    std::mutex handlerMutex;
    Handlers handlers;

    static void eventCallback(const libvlc_event_t* event, void* userData);
    void dispatch(const libvlc_event_t* event);

    void setState(PlayerState newState) {
        const int previous = state.exchange(static_cast<int>(newState));
        if (previous == static_cast<int>(newState)) {
            return;
        }
        Engine::StateHandler handler;
        {
            std::lock_guard<std::mutex> lock(handlerMutex);
            handler = handlers.state;
        }
        if (handler && !shuttingDown.load()) {
            handler(newState);
        }
    }

    void notifyError() {
        Engine::ErrorHandler handler;
        {
            std::lock_guard<std::mutex> lock(handlerMutex);
            handler = handlers.error;
        }
        if (handler && !shuttingDown.load()) {
            handler("تعذّر تشغيل الوسائط");
        }
    }

    void notifyLength() {
        Engine::LengthHandler handler;
        {
            std::lock_guard<std::mutex> lock(handlerMutex);
            handler = handlers.length;
        }
        if (handler && !shuttingDown.load()) {
            handler(lengthMs.load() / 1000.0);
        }
    }

    void notifyMedia() {
        Engine::MediaHandler handler;
        {
            std::lock_guard<std::mutex> lock(handlerMutex);
            handler = handlers.media;
        }
        if (handler && !shuttingDown.load()) {
            handler();
        }
    }

    void releasePlayerLocked() {
        if (!player) {
            return;
        }
        if (events) {
            libvlc_event_detach(events, libvlc_MediaPlayerMediaChanged, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerOpening, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerBuffering, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerPlaying, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerPaused, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerStopped, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerEndReached, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerEncounteredError, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerTimeChanged, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerLengthChanged, eventCallback, this);
            libvlc_event_detach(events, libvlc_MediaPlayerVout, eventCallback, this);
            events = nullptr;
        }
        libvlc_media_player_stop(player);
        libvlc_media_player_release(player);
        player = nullptr;
        hasMedia = false;
        lengthMs = 0;
        state = static_cast<int>(PlayerState::Idle);
    }
};

void Engine::Impl::eventCallback(const libvlc_event_t* event, void* userData) {
    auto* self = static_cast<Impl*>(userData);
    if (self) {
        self->dispatch(event);
    }
}

void Engine::Impl::dispatch(const libvlc_event_t* event) {
    if (shuttingDown.load()) {
        return;
    }
    switch (event->type) {
        case libvlc_MediaPlayerMediaChanged:
            hasMedia = true;
            notifyMedia();
            break;
        case libvlc_MediaPlayerOpening:
            setState(PlayerState::Opening);
            break;
        case libvlc_MediaPlayerBuffering:
            setState(PlayerState::Buffering);
            break;
        case libvlc_MediaPlayerPlaying:
            setState(PlayerState::Playing);
            break;
        case libvlc_MediaPlayerPaused:
            setState(PlayerState::Paused);
            break;
        case libvlc_MediaPlayerStopped:
            setState(PlayerState::Stopped);
            break;
        case libvlc_MediaPlayerEndReached:
            setState(PlayerState::Ended);
            break;
        case libvlc_MediaPlayerEncounteredError:
            setState(PlayerState::Error);
            notifyError();
            break;
        case libvlc_MediaPlayerLengthChanged: {
            const libvlc_time_t length = event->u.media_player_length_changed.new_length;
            lengthMs = length > 0 ? static_cast<long long>(length) : 0;
            notifyLength();
            break;
        }
        case libvlc_MediaPlayerTimeChanged:
            break;
        case libvlc_MediaPlayerVout:
            notifyMedia();
            break;
        default:
            break;
    }
}

Engine::Engine() : impl_(new Impl()) {}

Engine::~Engine() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool Engine::initialize(std::string* error) {
    if (!impl_) {
        return false;
    }
    if (impl_->instance) {
        return true;
    }

    // libvlc.dll مربوط بتحميل مؤجّل (/DELAYLOAD): نحمّله هنا من مجلده قبل
    // أول استدعاء، وإلا انهار البرنامج عند غيابه بدل أن يعمل بلا صوت.
    const auto vlcDir = findVlcDir();
    if (vlcDir.empty()) {
        if (error) {
            *error = "libvlc.dll غير موجود";
        }
        logging::error("لم يوجد libvlc.dll في مجلد vlc بجانب البرنامج");
        return false;
    }
    // LOAD_WITH_ALTERED_SEARCH_PATH: يجد libvlccore.dll في المجلد نفسه.
    if (!LoadLibraryExW((vlcDir / L"libvlc.dll").c_str(), nullptr,
                        LOAD_WITH_ALTERED_SEARCH_PATH)) {
        if (error) {
            *error = "تعذّر تحميل libvlc.dll";
        }
        logging::error("LoadLibrary libvlc.dll فشل، رمز " + std::to_string(GetLastError()));
        return false;
    }

    const auto pluginDir = vlcDir / L"plugins";
    if (std::filesystem::is_directory(pluginDir)) {
        SetEnvironmentVariableW(L"VLC_PLUGIN_PATH", pluginDir.c_str());
    }

    std::vector<const char*> arguments = {
        "--no-video-title-show",
        "--no-osd",
        "--intf=dummy",
    };
    if (impl_->audioOnly) {
        arguments.push_back("--no-video");
    }
    impl_->instance = libvlc_new(static_cast<int>(arguments.size()), arguments.data());
    if (!impl_->instance) {
        if (error) {
            *error = "تعذّر تحميل libVLC";
        }
        logging::error("libvlc_new فشل");
        return false;
    }
    logging::info("libVLC جاهز: " + std::string(libvlc_get_version()));
    return true;
}

void Engine::shutdown() {
    if (!impl_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->handlerMutex);
        impl_->handlers = {};
    }
    impl_->shuttingDown = true;
    {
        std::lock_guard<std::mutex> lock(impl_->apiMutex);
        impl_->releasePlayerLocked();
        if (impl_->instance) {
            libvlc_release(impl_->instance);
            impl_->instance = nullptr;
        }
    }
}

bool Engine::available() const { return impl_ && impl_->instance != nullptr; }

std::string Engine::version() const { return available() ? libvlc_get_version() : ""; }

bool Engine::open(const std::string& mrl, double startSeconds) {
    if (!impl_ || !impl_->instance || mrl.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    impl_->releasePlayerLocked();
    impl_->isStream = formats::isStreamUrl(mrl);

    libvlc_media_t* media = nullptr;
    if (formats::isStreamUrl(mrl)) {
        media = libvlc_media_new_location(impl_->instance, mrl.c_str());
    } else {
        media = libvlc_media_new_path(impl_->instance, mrl.c_str());
    }
    if (!media) {
        logging::error("تعذّر إنشاء وسائط VLC: " + mrl);
        impl_->notifyError();
        return false;
    }
    if (startSeconds > 1.0) {
        char option[64] = {};
        std::snprintf(option, sizeof(option), ":start-time=%.3f", startSeconds);
        libvlc_media_add_option(media, option);
    }
    libvlc_media_add_option(media, ":no-video-title-show");

    impl_->player = libvlc_media_player_new_from_media(media);
    libvlc_media_release(media);
    if (!impl_->player) {
        logging::error("تعذّر إنشاء مشغل VLC");
        impl_->notifyError();
        return false;
    }

    impl_->hasMedia = true;
    impl_->events = libvlc_media_player_event_manager(impl_->player);
    if (impl_->events) {
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerMediaChanged,
                            Impl::eventCallback, impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerOpening, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerBuffering, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerPlaying, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerPaused, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerStopped, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerEndReached, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerEncounteredError,
                            Impl::eventCallback, impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerTimeChanged, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerLengthChanged, Impl::eventCallback,
                            impl_);
        libvlc_event_attach(impl_->events, libvlc_MediaPlayerVout, Impl::eventCallback, impl_);
    }

    if (impl_->hwnd) {
        libvlc_media_player_set_hwnd(impl_->player, impl_->hwnd);
    }
    // نافذة VLC الداخلية لا تلتقط لوحة المفاتيح والفأرة، فتبقى اختصارات
    // البرنامج تعمل بعد النقر على الفيديو.
    libvlc_video_set_key_input(impl_->player, 0);
    libvlc_video_set_mouse_input(impl_->player, 0);
    libvlc_audio_set_volume(impl_->player, impl_->volume.load());
    libvlc_audio_set_mute(impl_->player, impl_->muted.load() ? 1 : 0);
    impl_->fastSilence = false;
    impl_->applyEqualizerLocked();
    if (impl_->tap) {
        // الصوت للبرنامج: VLC يفك الملف ويوقّته، والبرنامج يعالجه ويخرجه
        libvlc_audio_set_callbacks(impl_->player, Impl::tapPlay, Impl::tapPause, Impl::tapResume, Impl::tapFlush,
                                   Impl::tapDrain, impl_);
        libvlc_audio_set_volume_callback(impl_->player, Impl::tapVolume);
        libvlc_audio_set_format(impl_->player, "S16N", AudioTap::kRate,
                                static_cast<unsigned>(impl_->tapChannels.load()));
        impl_->tap->flush();
        impl_->tap->pause(false);
    } else if (!impl_->audioDevice.empty()) {
        libvlc_audio_output_device_set(impl_->player, nullptr, impl_->audioDevice.c_str());
    }

    impl_->setState(PlayerState::Opening);
    if (libvlc_media_player_play(impl_->player) != 0) {
        logging::error("libvlc_media_player_play فشل: " + mrl);
        impl_->notifyError();
        return false;
    }
    libvlc_media_player_set_rate(impl_->player, impl_->rate.load());
    return true;
}

void Engine::play() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        libvlc_media_player_play(impl_->player);
        libvlc_media_player_set_rate(impl_->player, impl_->rate.load());
    }
}

void Engine::pause() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player && libvlc_media_player_get_state(impl_->player) == libvlc_Playing) {
        libvlc_media_player_pause(impl_->player);
    }
}

void Engine::togglePause() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        libvlc_media_player_pause(impl_->player);
    }
}

void Engine::stop() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        libvlc_media_player_stop(impl_->player);
    }
}

void Engine::setAudioOnly(bool audioOnly) {
    if (impl_) impl_->audioOnly = audioOnly;
}

void Engine::setAudioTap(std::shared_ptr<AudioTap> tap) {
    if (impl_) impl_->tap = std::move(tap);
}

void Engine::setAudioTapChannels(int channels) {
    if (impl_) impl_->tapChannels = channels == 1 ? 1 : AudioTap::kChannels;
}

void Engine::close() {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    impl_->releasePlayerLocked();
}

bool Engine::isPlaying() const {
    if (!impl_) return false;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    return impl_->player && libvlc_media_player_is_playing(impl_->player) == 1;
}

bool Engine::isPaused() const {
    if (!impl_) return false;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    return impl_->player && libvlc_media_player_get_state(impl_->player) == libvlc_Paused;
}

bool Engine::hasMedia() const { return impl_ && impl_->hasMedia.load(); }

void Engine::setVideoWindow(void* hwnd) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    impl_->hwnd = hwnd;
    if (impl_->player) {
        libvlc_media_player_set_hwnd(impl_->player, hwnd);
    }
}

bool Engine::hasVideoOutput() const {
    if (!impl_) return false;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (!impl_->player) return false;
    unsigned width = 0;
    unsigned height = 0;
    return libvlc_video_get_size(impl_->player, 0, &width, &height) == 0 && width > 0 &&
           height > 0;
}

std::vector<Chapter> Engine::chapters() const {
    std::vector<Chapter> result;
    if (!impl_) return result;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (!impl_->player) return result;
    libvlc_chapter_description_t** descriptions = nullptr;
    const int count =
        libvlc_media_player_get_full_chapter_descriptions(impl_->player, -1, &descriptions);
    if (count <= 0 || !descriptions) {
        return result;
    }
    for (int i = 0; i < count; ++i) {
        const auto* d = descriptions[i];
        Chapter chapter;
        chapter.start = d->i_time_offset / 1000.0;
        chapter.end = (d->i_time_offset + d->i_duration) / 1000.0;
        if (d->psz_name) {
            chapter.title = d->psz_name;
        }
        result.push_back(std::move(chapter));
    }
    libvlc_chapter_descriptions_release(descriptions, static_cast<unsigned>(count));
    return result;
}

std::string Engine::streamTitle() const {
    if (!impl_ || !impl_->isStream) return {};
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (!impl_->player) return {};
    libvlc_media_t* media = libvlc_media_player_get_media(impl_->player);
    if (!media) return {};
    std::string result;
    for (libvlc_meta_t meta : {libvlc_meta_NowPlaying, libvlc_meta_Title}) {
        char* raw = libvlc_media_get_meta(media, meta);
        std::string value = raw ? raw : "";
        libvlc_free(raw);
        const auto first = value.find_first_not_of(" \t\r\n");
        const auto last = value.find_last_not_of(" \t\r\n");
        value = first == std::string::npos ? std::string() : value.substr(first, last - first + 1);
        if (!value.empty() && value.find("://") == std::string::npos) {
            result = value;
            break;
        }
    }
    libvlc_media_release(media);
    return result;
}

double Engine::position() const {
    if (!impl_) return 0.0;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (!impl_->player) return 0.0;
    const libvlc_time_t time = libvlc_media_player_get_time(impl_->player);
    return time > 0 ? static_cast<double>(time) / 1000.0 : 0.0;
}

double Engine::length() const {
    if (!impl_) return 0.0;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (!impl_->player) return 0.0;
    const libvlc_time_t length = libvlc_media_player_get_length(impl_->player);
    return length > 0 ? static_cast<double>(length) / 1000.0 : 0.0;
}

void Engine::seek(double seconds) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (!impl_->player) return;
    const libvlc_time_t length = libvlc_media_player_get_length(impl_->player);
    libvlc_time_t target = static_cast<libvlc_time_t>(std::max(0.0, seconds) * 1000.0);
    if (length > 0) {
        target = std::min(target, length);
    }
    libvlc_media_player_set_time(impl_->player, target);
}

void Engine::seekRelative(double deltaSeconds, double minimum, double maximum) {
    const double length = this->length();
    const double upper = length > 0 ? length : maximum;
    const double target = std::clamp(position() + deltaSeconds, minimum, upper);
    seek(target);
}

int Engine::volume() const {
    if (!impl_) return 0;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        const int value = libvlc_audio_get_volume(impl_->player);
        if (value >= 0) {
            return std::clamp(value, 0, 100);
        }
    }
    return impl_->volume.load();
}

void Engine::setVolume(int percent) {
    if (!impl_) return;
    // فوق 100 تضخيم، لتوحيد علو المحطات الهادئة
    const int value = std::clamp(percent, 0, 200);
    impl_->volume = value;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        libvlc_audio_set_volume(impl_->player, value);
    }
}

bool Engine::muted() const {
    if (!impl_) return false;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        return libvlc_audio_get_mute(impl_->player) == 1;
    }
    return impl_->muted.load();
}

void Engine::setMuted(bool muted) {
    if (!impl_) return;
    impl_->muted = muted;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        libvlc_audio_set_mute(impl_->player, muted ? 1 : 0);
    }
}

double Engine::rate() const {
    if (!impl_) return 1.0;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        const float value = libvlc_media_player_get_rate(impl_->player);
        if (value > 0.0f) {
            return value;
        }
    }
    return impl_->rate.load();
}

void Engine::Impl::applyEqualizerLocked() {
    if (!player) {
        return;
    }
    if (!equalizer) {
        libvlc_media_player_set_equalizer(player, nullptr);
        return;
    }
    libvlc_equalizer_t* eq = libvlc_audio_equalizer_new();
    if (!eq) {
        return;
    }
    libvlc_audio_equalizer_set_preamp(eq, static_cast<float>(equalizer->preamp));
    const unsigned count = libvlc_audio_equalizer_get_band_count();
    for (unsigned i = 0; i < count && i < equalizer->bands.size(); ++i) {
        libvlc_audio_equalizer_set_amp_at_index(eq, static_cast<float>(equalizer->bands[i]), i);
    }
    // libvlc يأخذ نسخة من القيم، فالكائن يُحرَّر بعدها مباشرة.
    libvlc_media_player_set_equalizer(player, eq);
    libvlc_audio_equalizer_release(eq);
}

void Engine::setEqualizer(const std::optional<Equalizer>& equalizer) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    impl_->equalizer = equalizer;
    impl_->applyEqualizerLocked();
}

std::optional<Engine::Equalizer> Engine::presetValues(int index) const {
    // libvlc.dll محمّل تحميلًا مؤجّلًا: لا نداء قبل أن يجهز المحرك.
    if (!available()) {
        return std::nullopt;
    }
    if (index < 0 || static_cast<unsigned>(index) >= libvlc_audio_equalizer_get_preset_count()) {
        return std::nullopt;
    }
    libvlc_equalizer_t* eq = libvlc_audio_equalizer_new_from_preset(static_cast<unsigned>(index));
    if (!eq) {
        return std::nullopt;
    }
    Equalizer values;
    values.preamp = libvlc_audio_equalizer_get_preamp(eq);
    const unsigned count = libvlc_audio_equalizer_get_band_count();
    for (unsigned i = 0; i < count; ++i) {
        values.bands.push_back(libvlc_audio_equalizer_get_amp_at_index(eq, i));
    }
    libvlc_audio_equalizer_release(eq);
    return values;
}

std::vector<std::pair<std::string, std::string>> Engine::audioDevices() const {
    std::vector<std::pair<std::string, std::string>> devices;
    if (!available()) return devices;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    // بلا ملف مفتوح: مشغل مؤقت فقط لمعرفة الأجهزة.
    libvlc_media_player_t* player = impl_->player;
    libvlc_media_player_t* temporary = nullptr;
    if (!player) {
        temporary = libvlc_media_player_new(impl_->instance);
        player = temporary;
    }
    if (!player) return devices;
    libvlc_audio_output_device_t* list = libvlc_audio_output_device_enum(player);
    for (auto* item = list; item; item = item->p_next) {
        if (item->psz_device && *item->psz_device) {
            const char* name = item->psz_description && *item->psz_description ? item->psz_description
                                                                                 : item->psz_device;
            devices.emplace_back(item->psz_device, name);
        }
    }
    if (list) {
        libvlc_audio_output_device_list_release(list);
    }
    if (temporary) {
        libvlc_media_player_release(temporary);
    }
    return devices;
}

void Engine::setAudioDevice(const std::string& id) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    impl_->audioDevice = id;
    if (impl_->player && impl_->instance) {
        libvlc_audio_output_device_set(impl_->player, nullptr, id.c_str());
    }
}

std::string Engine::audioDevice() const {
    if (!impl_) return {};
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    return impl_->audioDevice;
}

void Engine::beginFastSilence() {
    if (!impl_ || impl_->fastSilence) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (!impl_->player) return;
    impl_->fastSilence = true;
    libvlc_audio_set_mute(impl_->player, 1);
    libvlc_media_player_set_rate(impl_->player, static_cast<float>(kSilenceRate));
}

void Engine::endFastSilence() {
    if (!impl_ || !impl_->fastSilence) return;
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    impl_->fastSilence = false;
    if (!impl_->player) return;
    libvlc_media_player_set_rate(impl_->player, impl_->rate.load());
    libvlc_audio_set_mute(impl_->player, impl_->muted.load() ? 1 : 0);
}

bool Engine::inFastSilence() const { return impl_ && impl_->fastSilence; }

void Engine::setRate(double rate) {
    if (!impl_) return;
    const double value = std::clamp(rate, kMinRate, kMaxRate);
    impl_->rate = static_cast<float>(value);
    std::lock_guard<std::mutex> lock(impl_->apiMutex);
    if (impl_->player) {
        libvlc_media_player_set_rate(impl_->player, static_cast<float>(value));
    }
}

void Engine::setStateHandler(StateHandler handler) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->handlerMutex);
    impl_->handlers.state = std::move(handler);
}

void Engine::setErrorHandler(ErrorHandler handler) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->handlerMutex);
    impl_->handlers.error = std::move(handler);
}

void Engine::setLengthHandler(LengthHandler handler) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->handlerMutex);
    impl_->handlers.length = std::move(handler);
}

void Engine::setMediaHandler(MediaHandler handler) {
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->handlerMutex);
    impl_->handlers.media = std::move(handler);
}

#else  // !UMP_HAVE_VLC

// بناء بلا VLC: نفس الواجهة، وتشغيل صامت يوضّح السبب في السجل.
Engine::Engine() : impl_(nullptr) {}
Engine::~Engine() = default;
bool Engine::initialize(std::string* error) {
    if (error) *error = "لم يُبنَ المشروع مع VLC";
    logging::warning("VLC غير متاح في هذا البناء");
    return false;
}
void Engine::shutdown() {}
bool Engine::available() const { return false; }
bool Engine::open(const std::string&, double) { return false; }
void Engine::play() {}
void Engine::pause() {}
void Engine::togglePause() {}
void Engine::stop() {}
void Engine::setAudioOnly(bool) {}
void Engine::setAudioTap(std::shared_ptr<AudioTap>) {}
void Engine::setAudioTapChannels(int) {}
void Engine::close() {}
bool Engine::isPlaying() const { return false; }
bool Engine::isPaused() const { return false; }
bool Engine::hasMedia() const { return false; }
void Engine::setVideoWindow(void*) {}
bool Engine::hasVideoOutput() const { return false; }
std::string Engine::streamTitle() const { return {}; }
std::string Engine::version() const { return {}; }
std::vector<Chapter> Engine::chapters() const { return {}; }
double Engine::position() const { return 0.0; }
double Engine::length() const { return 0.0; }
void Engine::seek(double) {}
void Engine::seekRelative(double, double, double) {}
int Engine::volume() const { return 100; }
void Engine::setVolume(int) {}
bool Engine::muted() const { return false; }
void Engine::setMuted(bool) {}
double Engine::rate() const { return 1.0; }
void Engine::setRate(double) {}
void Engine::beginFastSilence() {}
void Engine::endFastSilence() {}
bool Engine::inFastSilence() const { return false; }
std::vector<std::pair<std::string, std::string>> Engine::audioDevices() const { return {}; }
void Engine::setAudioDevice(const std::string&) {}
std::string Engine::audioDevice() const { return {}; }
void Engine::setEqualizer(const std::optional<Equalizer>&) {}
std::optional<Engine::Equalizer> Engine::presetValues(int) const { return std::nullopt; }
void Engine::setStateHandler(StateHandler) {}
void Engine::setErrorHandler(ErrorHandler) {}
void Engine::setLengthHandler(LengthHandler) {}
void Engine::setMediaHandler(MediaHandler) {}

#endif  // UMP_HAVE_VLC

}  // namespace ump
