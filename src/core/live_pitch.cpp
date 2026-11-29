#include "core/live_pitch.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <portaudio.h>
#include <pa_win_wasapi.h>

#include <algorithm>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include <signalsmith-stretch/signalsmith-stretch.h>

#include "app/logging.h"
#include "app/paths.h"
#include "core/audio_devices.h"

namespace ump {

namespace {

constexpr int kRate = Engine::AudioTap::kRate;
constexpr int kChannels = Engine::AudioTap::kChannels;
// VLC يسلّم الصوت قبل وقته بنحو ثانية: يبقى خامًا، ويُرقَّق قبيل خروجه بقليل
// (kAhead)، فيُسمع تغيير الدرجة في الحال لا بعد ثانية. وما زاد عن kMaxRaw يُرمى أقدمه.
constexpr std::size_t kMaxRaw = static_cast<std::size_t>(kRate) * 3;
constexpr std::size_t kAhead = kRate * 6 / 100;  // 60 م.ث جاهزة للخروج
constexpr std::size_t kChunk = kRate / 100;      // تُعالج 10 م.ث كل مرة

std::wstring lower(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return text;
}

// جهاز WASAPI الذي معرّفه في ويندوز يطابق معرّف VLC ({0.0.0.00000000}.{guid})
PaDeviceIndex findDevice(const std::string& deviceId) {
    const PaHostApiIndex wasapi = Pa_HostApiTypeIdToHostApiIndex(paWASAPI);
    if (wasapi < 0) {
        return Pa_GetDefaultOutputDevice();
    }
    const PaHostApiInfo* host = Pa_GetHostApiInfo(wasapi);
    const std::wstring wanted = lower(paths::toWide(deviceId.substr(deviceId.rfind('{') == std::string::npos
                                                                       ? 0
                                                                       : deviceId.rfind('{'))));
    if (!deviceId.empty()) {
        for (int i = 0; i < host->deviceCount; ++i) {
            const PaDeviceIndex index = Pa_HostApiDeviceIndexToDeviceIndex(wasapi, i);
            const PaDeviceInfo* info = Pa_GetDeviceInfo(index);
            if (!info || info->maxOutputChannels <= 0) {
                continue;
            }
            IMMDevice* device = nullptr;
            if (PaWasapi_GetIMMDevice(index, reinterpret_cast<void**>(&device)) != paNoError || !device) {
                continue;
            }
            LPWSTR id = nullptr;
            bool match = false;
            if (SUCCEEDED(device->GetId(&id)) && id) {
                match = lower(id).find(wanted) != std::wstring::npos;
                CoTaskMemFree(id);
            }
            // الجهاز ملك PortAudio: لا يُحرَّر هنا
            if (match) {
                return index;
            }
        }
    }
    return host->defaultOutputDevice;
}

}  // namespace

struct LivePitch::Impl {
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    std::mutex processMutex;  // المكتبة
    std::mutex bufferMutex;   // المخزن
    std::deque<float> raw;       // من VLC، تحت bufferMutex
    std::deque<float> buffered;  // مُرقَّق جاهز للخروج، تحت bufferMutex
    long long generation = 0;    // يزيد مع كل قفزة: ما عولج قبلها يُرمى
    std::thread worker;
    std::atomic<bool> running{false};
    void work();
    std::vector<std::vector<float>> in;
    std::vector<std::vector<float>> out;
    PaStream* stream = nullptr;
    double outputLatency = 0;
    std::atomic<double> semitones{0};
    std::atomic<bool> keepFormants{true};
    std::atomic<bool> changed{true};
    std::atomic<bool> paused{false};
    std::atomic<double> gainDb{0};
    float limiterGain = 1.0f;  // في خيط المعالجة وحده
    std::atomic<float> level{1.0f};
    std::atomic<bool> muted{false};
    // بلا ترقيق يخرج الملف نفسه مؤخَّرًا بقدر تأخير المكتبة (dry)، والمكتبة تعمل
    // معه فتبقى جاهزة: الانتقال بينهما مزج قصير بلا انقطاع ولا قفزة في الوقت
    std::vector<std::deque<float>> dry;
    float wetMix = 0.0f;  // في خيط المعالجة وحده: 0 الأصل، 1 المرقَّق
    // للتشخيص: OMNYA_LIVE_DUMP مسار ملف يُكتب فيه ما يخرج إلى الجهاز (float بقناتين)
    FILE* dump = nullptr;

    static int callback(const void*, void* output, unsigned long frames, const PaStreamCallbackTimeInfo*,
                        PaStreamCallbackFlags, void* data) {
        auto* self = static_cast<Impl*>(data);
        auto* target = static_cast<float*>(output);
        const std::size_t wanted = static_cast<std::size_t>(frames) * kChannels;
        std::size_t copied = 0;
        if (!self->paused) {
            const float gain = self->muted ? 0.0f : self->level.load();
            std::lock_guard<std::mutex> lock(self->bufferMutex);
            copied = std::min(wanted, self->buffered.size());
            // انقطاع: كان صوت يجري ثم نقص المخزن عمّا يطلبه الجهاز
            if (copied < wanted && self->flowing) {
                ++self->underruns;
            }
            self->flowing = copied == wanted;
            self->maxBuffered = std::max(self->maxBuffered, (self->raw.size() + self->buffered.size()) / kChannels);
            self->maxReady = std::max(self->maxReady, self->buffered.size() / kChannels);
            self->heardFrames += static_cast<long long>(copied / kChannels);
            for (std::size_t i = 0; i < copied; ++i) {
                target[i] = self->buffered.front() * gain;
                self->buffered.pop_front();
            }
        }
        std::fill(target + copied, target + wanted, 0.0f);
        return paContinue;
    }

    std::string deviceId;
    bool failed = false;
    bool flowing = false;        // تحت bufferMutex
    long long underruns = 0;     // تحت bufferMutex
    std::size_t maxBuffered = 0; // تحت bufferMutex
    std::size_t maxReady = 0;    // تحت bufferMutex: ما سبق خروجه مُرقَّقًا
    long long heardFrames = 0;   // تحت bufferMutex: ما خرج إلى الجهاز منذ آخر قفزة
    bool openStream();

    void applyPitchLocked() {
        if (!changed.exchange(false)) {
            return;
        }
        stretch.setTransposeSemitones(static_cast<float>(semitones.load()), 8000.0f / kRate);
        stretch.setFormantFactor(1.0f, keepFormants.load());
        stretch.setFormantBase(0.0f);
    }
};

void LivePitch::Impl::work() {
    std::vector<float> chunk;
    std::vector<float> processed;
    while (running) {
        long long started = 0;
        chunk.clear();
        {
            std::lock_guard<std::mutex> lock(bufferMutex);
            if (buffered.size() < kAhead * kChannels && raw.size() >= kChunk * kChannels) {
                chunk.assign(raw.begin(), raw.begin() + static_cast<long long>(kChunk * kChannels));
                raw.erase(raw.begin(), raw.begin() + static_cast<long long>(kChunk * kChannels));
                started = generation;
            }
        }
        if (chunk.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        processed.assign(chunk.size(), 0.0f);
        {
            std::lock_guard<std::mutex> lock(processMutex);
            applyPitchLocked();
            for (int c = 0; c < kChannels; ++c) {
                auto& channel = in[static_cast<std::size_t>(c)];
                channel.resize(kChunk);
                for (std::size_t i = 0; i < kChunk; ++i) {
                    // عينة غير صالحة تفسد حالة المكتبة كلها بعدها
                    const float value = chunk[i * kChannels + static_cast<std::size_t>(c)];
                    channel[i] = std::isfinite(value) ? value : 0.0f;
                }
                out[static_cast<std::size_t>(c)].assign(kChunk, 0.0f);
            }
            stretch.process(in, static_cast<int>(kChunk), out, static_cast<int>(kChunk));
            // الأصل مؤخَّرًا بقدر المكتبة نفسه
            const std::size_t delay = static_cast<std::size_t>(stretch.inputLatency() + stretch.outputLatency());
            for (int c = 0; c < kChannels; ++c) {
                auto& line = dry[static_cast<std::size_t>(c)];
                auto& channel = in[static_cast<std::size_t>(c)];
                for (std::size_t i = 0; i < kChunk; ++i) {
                    line.push_back(channel[i]);
                    float value = 0.0f;
                    if (line.size() > delay) {
                        value = line.front();
                        line.pop_front();
                    }
                    channel[i] = value;  // صار in هو الأصل المؤخَّر
                }
            }
            const float target = semitones.load() != 0.0 ? 1.0f : 0.0f;
            const float step = 1.0f / static_cast<float>(kChunk);
            // الرفع ثم المحدد: سقف 0.97، يهبط فورًا عند القمة ويعود في نحو 80 م.ث.
            // الأصل بلا رفع لا يمر بالمحدد، فيخرج كما هو تمامًا
            const double db = gainDb.load();
            const float gain = static_cast<float>(std::pow(10.0, db / 20.0));
            const float release = 1.0f - std::exp(-1.0f / (0.08f * kRate));
            for (std::size_t i = 0; i < kChunk; ++i) {
                if (wetMix < target) {
                    wetMix = std::min(target, wetMix + step);
                } else if (wetMix > target) {
                    wetMix = std::max(target, wetMix - step);
                }
                const bool untouched = wetMix == 0.0f && db == 0.0;
                float peak = 0.0f;
                for (int c = 0; c < kChannels; ++c) {
                    // الأصل وحده بلا ضرب: ما تخرجه المكتبة لا يمس الأصل
                    const float plain = in[static_cast<std::size_t>(c)][i];
                    const float shifted = out[static_cast<std::size_t>(c)][i];
                    const float mixed = wetMix == 0.0f   ? plain
                                        : wetMix == 1.0f ? shifted
                                                         : plain * (1.0f - wetMix) + shifted * wetMix;
                    out[static_cast<std::size_t>(c)][i] = mixed;
                    peak = std::max(peak, std::abs(mixed * gain));
                }
                if (untouched) {
                    limiterGain = 1.0f;
                    for (int c = 0; c < kChannels; ++c) {
                        processed[i * kChannels + static_cast<std::size_t>(c)] = out[static_cast<std::size_t>(c)][i];
                    }
                    continue;
                }
                const float wanted = peak > 0.97f ? 0.97f / peak : 1.0f;
                limiterGain = wanted < limiterGain ? wanted : limiterGain + (wanted - limiterGain) * release;
                for (int c = 0; c < kChannels; ++c) {
                    processed[i * kChannels + static_cast<std::size_t>(c)] =
                        out[static_cast<std::size_t>(c)][i] * gain * limiterGain;
                }
            }
        }
        std::lock_guard<std::mutex> lock(bufferMutex);
        if (started == generation) {
            buffered.insert(buffered.end(), processed.begin(), processed.end());
            if (dump) {
                std::fwrite(processed.data(), sizeof(float), processed.size(), dump);
            }
        }
    }
}

LivePitch::LivePitch(const std::string& deviceId) : impl_(std::make_unique<Impl>()) {
    impl_->deviceId = deviceId;
    impl_->stretch.presetDefault(kChannels, static_cast<float>(kRate));
    impl_->in.assign(kChannels, {});
    impl_->out.assign(kChannels, {});
    impl_->dry.assign(kChannels, {});
    if (const wchar_t* path = _wgetenv(L"OMNYA_LIVE_DUMP"); path && *path) {
        impl_->dump = _wfopen(path, L"wb");
    }
}

bool LivePitch::Impl::openStream() {
    // عند أول تشغيل فقط (فتح المحرر وحده لا يشغل جهاز الصوت)، ومن خيط النافذة:
    // كائنات أجهزة ويندوز (MMDevAPI) لا تُستعمل من خيط VLC
    if (stream || failed) {
        return stream != nullptr;
    }
    failed = true;
    if (!audio_devices::initialize()) {
        return false;
    }
    const PaDeviceIndex device = findDevice(deviceId);
    const PaDeviceInfo* info = device >= 0 ? Pa_GetDeviceInfo(device) : nullptr;
    if (!info) {
        return false;
    }
    PaStreamParameters output{};
    output.device = device;
    output.channelCount = kChannels;
    output.sampleFormat = paFloat32;
    output.suggestedLatency = info->defaultLowOutputLatency;
    PaWasapiStreamInfo wasapi{};
    wasapi.size = sizeof(wasapi);
    wasapi.hostApiType = paWASAPI;
    wasapi.version = 1;
    wasapi.flags = paWinWasapiAutoConvert;
    if (Pa_GetHostApiInfo(info->hostApi)->type == paWASAPI) {
        output.hostApiSpecificStreamInfo = &wasapi;
    }
    if (Pa_OpenStream(&stream, nullptr, &output, kRate, paFramesPerBufferUnspecified, paNoFlag, &Impl::callback,
                      this) != paNoError) {
        stream = nullptr;
        logging::warning("الترقيق الحي: تعذّر فتح جهاز الصوت");
        return false;
    }
    if (const PaStreamInfo* streamInfo = Pa_GetStreamInfo(stream)) {
        outputLatency = streamInfo->outputLatency;
    }
    if (Pa_StartStream(stream) != paNoError) {
        Pa_CloseStream(stream);
        stream = nullptr;
        return false;
    }
    failed = false;
    running = true;
    worker = std::thread([this] { work(); });
    logging::info(std::string("الترقيق الحي على: ") + info->name);
    return true;
}

LivePitch::~LivePitch() {
    impl_->running = false;
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
    if (impl_->stream) {
        char text[256] = {};
        std::snprintf(text, sizeof(text),
                      "الترقيق الحي: انقطع الصوت %lld مرة، وأكثر ما انتظر %.2f ث، وأكثر ما سبق خروجه مُرقَّقًا %.3f ث",
                      impl_->underruns, static_cast<double>(impl_->maxBuffered) / kRate,
                      static_cast<double>(impl_->maxReady) / kRate);
        logging::info(text);
        Pa_StopStream(impl_->stream);
        Pa_CloseStream(impl_->stream);
    }
    if (impl_->dump) {
        std::fclose(impl_->dump);
    }
}

bool LivePitch::start() { return impl_->openStream(); }

double LivePitch::heardSeconds() const {
    std::lock_guard<std::mutex> lock(impl_->bufferMutex);
    return static_cast<double>(impl_->heardFrames) / kRate;
}

bool LivePitch::ready() const { return audio_devices::initialize() && Pa_GetDefaultOutputDevice() >= 0; }

void LivePitch::setGain(double decibels) { impl_->gainDb = decibels; }

void LivePitch::setPitch(double semitones, bool keepFormants) {
    if (impl_->semitones.load() != semitones || impl_->keepFormants.load() != keepFormants) {
        impl_->semitones = semitones;
        impl_->keepFormants = keepFormants;
        impl_->changed = true;
    }
}

double LivePitch::latencySeconds() const {
    // ساعة VLC تمشي مع ما يُسمع رغم أنه يسلّم الصوت قبل وقته (قيس: موضعه مطروحًا منه
    // المخزن تأخر 1.4 ثانية عمّا خرج إلى الجهاز)، فيُطرح تأخير المكتبة والجهاز وحدهما
    const double library = static_cast<double>(impl_->stretch.inputLatency() + impl_->stretch.outputLatency()) / kRate;
    return library + impl_->outputLatency;
}

void LivePitch::play(const float* interleaved, unsigned frames) {
    if (!frames) {
        return;
    }
    if (!impl_->stream) {
        return;  // الجهاز يُفتح من خيط النافذة (start)، لا من خيط VLC
    }
    std::lock_guard<std::mutex> lock(impl_->bufferMutex);
    impl_->raw.insert(impl_->raw.end(), interleaved, interleaved + static_cast<std::size_t>(frames) * kChannels);
    if (impl_->raw.size() > kMaxRaw * kChannels) {
        impl_->raw.erase(impl_->raw.begin(),
                         impl_->raw.begin() + static_cast<long long>(impl_->raw.size() - kMaxRaw * kChannels));
    }
}

void LivePitch::pause(bool paused) {
    impl_->paused = paused;
    std::lock_guard<std::mutex> lock(impl_->bufferMutex);
    impl_->flowing = false;  // الإيقاف والاستئناف ليسا انقطاعًا
}

void LivePitch::flush() {
    // قفزة أو إيقاف: ما في المخزن لم يعد صالحًا
    {
        std::lock_guard<std::mutex> lock(impl_->bufferMutex);
        impl_->raw.clear();
        impl_->buffered.clear();
        ++impl_->generation;
        impl_->heardFrames = 0;
        impl_->flowing = false;  // القفز ليس انقطاعًا
    }
    std::lock_guard<std::mutex> lock(impl_->processMutex);
    impl_->stretch.reset();
    for (auto& line : impl_->dry) {
        line.clear();
    }
}

void LivePitch::volume(float level, bool mute) {
    impl_->level = std::clamp(level, 0.0f, 2.0f);
    impl_->muted = mute;
}

}  // namespace ump
