#include "core/audio_recorder.h"

#include <windows.h>

#include <portaudio.h>
#include <pa_win_wasapi.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>

#include "app/logging.h"
#include "app/paths.h"
#include "core/audio_devices.h"
#include "core/media_formats.h"

namespace ump::recorder {
namespace {

namespace fs = std::filesystem;

constexpr double kFirstBlockTimeout = 6.0;
constexpr double kClipRatio = 0.976;
constexpr double kClipEventGapSeconds = 0.05;
constexpr int kMinClipRun = 3;
constexpr float kMixGain = 0.5f;
constexpr double kSecondaryWait = 0.1;
constexpr double kSecondaryMaxBacklog = 0.3;
constexpr double kSecondaryKeepBacklog = 0.1;
constexpr std::size_t kMaxQueuedBlocks = 4000;
// صمت الجهاز الأساسي بهذا الطول يعني أنه فُصل أو توقف
constexpr double kDeviceLostSeconds = 5.0;
// الجهاز الثاني ساكت بهذا الطول: لا يُنتظر، ويُكمل الأول وحده
constexpr double kSecondaryStallSeconds = 0.5;
// أقصى ما يُكتب في حقول الطول بـ32 بت، وبعده يصير الملف RF64
constexpr unsigned long long kMaxRiffSize = 0xFFFFFFFFull;

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double maxAbsFor(int bitDepth) { return bitDepth == 16 ? 32768.0 : 2147483648.0; }

}  // namespace

// ===================================================================== المجرى

struct AudioRecorder::Stream {
    PaStream* stream = nullptr;
    int channels = 1;
    double rate = 0;
    bool secondary = false;
    AudioRecorder* owner = nullptr;
    std::function<void(const float*, unsigned long, bool)> callback;

    static int onAudio(const void* input, void*, unsigned long frames, const PaStreamCallbackTimeInfo*,
                       PaStreamCallbackFlags flags, void* user) {
        auto* self = static_cast<Stream*>(user);
        if (input && self->callback) {
            self->callback(static_cast<const float*>(input), frames, (flags & paInputOverflow) != 0);
        }
        return paContinue;
    }

    ~Stream() {
        if (stream) {
            Pa_StopStream(stream);
            Pa_CloseStream(stream);
        }
    }
};

// يفتح مجرى إدخال float بالمعدل والقنوات. extra: 0 بلا شيء، 1 WASAPI مشترك
// بتحويل ويندوز، 2 WASAPI حصري.
std::unique_ptr<AudioRecorder::Stream> openStream(int device, int rate, int channels, int extra,
                                                  std::function<void(const float*, unsigned long, bool)> callback,
                                                  std::string* error) {
    auto stream = std::make_unique<AudioRecorder::Stream>();
    stream->channels = channels;
    stream->rate = rate;
    stream->callback = std::move(callback);
    PaStreamParameters input{};
    input.device = device;
    input.channelCount = channels;
    input.sampleFormat = paFloat32;
    const PaDeviceInfo* info = Pa_GetDeviceInfo(device);
    input.suggestedLatency = info ? info->defaultLowInputLatency : 0.05;
    PaWasapiStreamInfo wasapi{};
    wasapi.size = sizeof(wasapi);
    wasapi.hostApiType = paWASAPI;
    wasapi.version = 1;
    if (extra == 1) {
        wasapi.flags = paWinWasapiAutoConvert;
        input.hostApiSpecificStreamInfo = &wasapi;
    } else if (extra == 2) {
        wasapi.flags = paWinWasapiExclusive;
        input.hostApiSpecificStreamInfo = &wasapi;
    }
    PaError result = Pa_OpenStream(&stream->stream, &input, nullptr, rate, paFramesPerBufferUnspecified, paClipOff,
                                   &AudioRecorder::Stream::onAudio, stream.get());
    if (result == paNoError) {
        result = Pa_StartStream(stream->stream);
    }
    if (result != paNoError) {
        if (error) {
            *error = std::string(Pa_GetErrorText(result)) + " [PaErrorCode " + std::to_string(result) + "]";
        }
        if (stream->stream) {
            Pa_CloseStream(stream->stream);
            stream->stream = nullptr;
        }
        return nullptr;
    }
    return stream;
}

// ===================================================================== الكاتب

struct AudioRecorder::Writer {
    virtual ~Writer() = default;
    virtual void write(const dsp::Block& block) = 0;
    virtual void close() = 0;
};

namespace {

// WAV بعمق 16 أو 24 أو 32 بت، وطوله يُكتب في الترويسة عند الإغلاق. ترويسته
// تحجز مكان ds64 بقطعة JUNK، فإذا تعدى 4 جيجا صار RF64 بلا نقل البيانات.
class WavWriter : public AudioRecorder::Writer {
public:
    WavWriter(const fs::path& path, int rate, int channels, int bitDepth)
        : out_(path, std::ios::binary | std::ios::trunc), rate_(rate), channels_(channels), bitDepth_(bitDepth) {
        if (!out_) {
            throw Error("cannot create " + paths::pathToUtf8(path));
        }
        writeHeader(0);
    }

    void reconfigure(int rate, int channels) {
        rate_ = rate;
        channels_ = channels;
        out_.seekp(0);
        writeHeader(0);
    }

    void write(const dsp::Block& block) override {
        const double maxAbs = maxAbsFor(bitDepth_);
        const int bytes = bitDepth_ / 8;
        std::string buffer;
        buffer.reserve(block.data.size() * static_cast<std::size_t>(bytes));
        for (const float value : block.data) {
            const double scaled = std::clamp(static_cast<double>(value) * maxAbs, -maxAbs, maxAbs - 1.0);
            if (bitDepth_ == 16) {
                const auto sample = static_cast<int16_t>(std::lround(scaled));
                buffer.append(reinterpret_cast<const char*>(&sample), 2);
            } else {
                const auto sample = static_cast<int32_t>(std::llround(scaled));
                // 24 بت: أعلى ثلاثة بايتات من العينة
                buffer.append(reinterpret_cast<const char*>(&sample) + (bitDepth_ == 24 ? 1 : 0), static_cast<std::size_t>(bytes));
            }
        }
        out_.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        if (!out_) {
            throw Error("write failed");
        }
        dataBytes_ += buffer.size();
    }

    void close() override {
        if (!out_.is_open()) {
            return;
        }
        out_.clear();
        out_.seekp(0);
        writeHeader(dataBytes_);
        out_.close();
    }

private:
    void writeHeader(unsigned long long dataBytes) {
        const auto u32 = [&](uint32_t value) { out_.write(reinterpret_cast<const char*>(&value), 4); };
        const auto u16 = [&](uint16_t value) { out_.write(reinterpret_cast<const char*>(&value), 2); };
        const auto u64 = [&](uint64_t value) { out_.write(reinterpret_cast<const char*>(&value), 8); };
        const uint16_t blockAlign = static_cast<uint16_t>(channels_ * bitDepth_ / 8);
        // RIFF(12) + ds64/JUNK(36) + fmt(24) + data(8)
        const unsigned long long riffSize = 72 + dataBytes;
        const bool large = riffSize > kMaxRiffSize;
        out_.write(large ? "RF64" : "RIFF", 4);
        u32(large ? 0xFFFFFFFFu : static_cast<uint32_t>(riffSize));
        out_.write("WAVE", 4);
        out_.write(large ? "ds64" : "JUNK", 4);
        u32(28);
        u64(large ? riffSize : 0);
        u64(large ? dataBytes : 0);
        u64(large && blockAlign ? dataBytes / blockAlign : 0);
        u32(0);
        out_.write("fmt ", 4);
        u32(16);
        u16(1);  // PCM
        u16(static_cast<uint16_t>(channels_));
        u32(static_cast<uint32_t>(rate_));
        u32(static_cast<uint32_t>(rate_) * blockAlign);
        u16(blockAlign);
        u16(static_cast<uint16_t>(bitDepth_));
        out_.write("data", 4);
        u32(large ? 0xFFFFFFFFu : static_cast<uint32_t>(dataBytes));
    }

    std::ofstream out_;
    int rate_;
    int channels_;
    int bitDepth_;
    unsigned long long dataBytes_ = 0;
};

// ترميز مباشر أثناء الالتقاط (core/recording_encoder.py).
class EncoderWriter : public AudioRecorder::Writer {
public:
    EncoderWriter(const fs::path& path, const std::string& extension, long long bitrate, int inputRate,
                  int inputChannels)
        : inputRate_(inputRate), inputChannels_(inputChannels) {
        std::string codecName;
        std::string container;
        int forceRate = 0;
        int forceChannels = 0;
        if (const auto* format = media_formats::audioFormat(extension)) {
            codecName = format->codec;
            container = format->container;
            forceRate = format->forceSampleRate;
            forceChannels = format->forceChannels;
        } else if (extension == ".ts") {
            codecName = "aac";
            container = "mpegts";
        } else {
            throw Error("format " + extension);
        }
        const AVCodec* codec = avcodec_find_encoder_by_name(codecName.c_str());
        if (!codec && codecName == "libopus") {
            codec = avcodec_find_encoder_by_name("opus");
        }
        if (!codec && codecName == "vorbis") {
            codec = avcodec_find_encoder_by_name("libvorbis");
        }
        if (!codec) {
            throw Error("encoder " + codecName);
        }
        const std::string utf8 = paths::pathToUtf8(path);
        if (avformat_alloc_output_context2(&output_, nullptr, container.c_str(), utf8.c_str()) < 0 || !output_) {
            throw Error("muxer " + container);
        }
        context_ = avcodec_alloc_context3(codec);
        const int channels = forceChannels ? forceChannels : inputChannels;
        av_channel_layout_default(&context_->ch_layout, channels);
        // أعلى معدل يقبله المرمّز ولا يتعدى معدل الجهاز
        int rate = forceRate ? forceRate : inputRate;
        const void* rates = nullptr;
        int count = 0;
        if (!forceRate && avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_RATE, 0, &rates, &count) >= 0 &&
            rates && count > 0) {
            const int* list = static_cast<const int*>(rates);
            int best = 0;
            int lowest = list[0];
            for (int i = 0; i < count; ++i) {
                lowest = std::min(lowest, list[i]);
                if (list[i] <= inputRate) {
                    best = std::max(best, list[i]);
                }
            }
            rate = best ? best : lowest;
        }
        context_->sample_rate = rate;
        context_->time_base = AVRational{1, rate};
        const void* formats = nullptr;
        if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &formats, &count) >= 0 &&
            formats && count > 0) {
            context_->sample_fmt = static_cast<const AVSampleFormat*>(formats)[0];
        } else {
            context_->sample_fmt = AV_SAMPLE_FMT_FLTP;
        }
        const long long resolved = media_formats::smartBitrate(codecName, bitrate, channels, "", 0);
        if (resolved > 0) {
            context_->bit_rate = resolved;
        } else if (const auto* format = media_formats::audioFormat(extension); format && format->defaultBitrate) {
            context_->bit_rate = format->defaultBitrate;
        }
        context_->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
        if (output_->oformat->flags & AVFMT_GLOBALHEADER) {
            context_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        if (avcodec_open2(context_, codec, nullptr) < 0) {
            throw Error("open encoder " + codecName);
        }
        stream_ = avformat_new_stream(output_, nullptr);
        avcodec_parameters_from_context(stream_->codecpar, context_);
        stream_->time_base = context_->time_base;
        if (avio_open(&output_->pb, utf8.c_str(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(output_, nullptr) < 0) {
            throw Error("cannot create " + utf8);
        }
        reconfigure(inputRate, inputChannels);
        fifo_ = av_audio_fifo_alloc(context_->sample_fmt, context_->ch_layout.nb_channels, 4096);
        frameSize_ = context_->frame_size > 0 && !(codec->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE)
                         ? context_->frame_size
                         : 1024;
    }

    void reconfigure(int rate, int channels) {
        swr_free(&resampler_);
        inputRate_ = rate;
        inputChannels_ = channels;
        AVChannelLayout layout{};
        av_channel_layout_default(&layout, channels);
        swr_alloc_set_opts2(&resampler_, &context_->ch_layout, context_->sample_fmt, context_->sample_rate, &layout,
                            AV_SAMPLE_FMT_FLT, rate, 0, nullptr);
        swr_init(resampler_);
        av_channel_layout_uninit(&layout);
    }

    void write(const dsp::Block& block) override {
        convert(reinterpret_cast<const uint8_t*>(block.data.data()), static_cast<int>(block.frames()));
        pull(false);
    }

    void close() override {
        if (!output_) {
            return;
        }
        convert(nullptr, 0);
        pull(true);
        encode(nullptr);
        const int trailer = av_write_trailer(output_);
        avio_closep(&output_->pb);
        avformat_free_context(output_);
        output_ = nullptr;
        if (trailer < 0) {
            throw Error("write failed");
        }
    }

    ~EncoderWriter() override {
        if (output_) {
            if (output_->pb) {
                avio_closep(&output_->pb);
            }
            avformat_free_context(output_);
        }
        avcodec_free_context(&context_);
        swr_free(&resampler_);
        if (fifo_) {
            av_audio_fifo_free(fifo_);
        }
    }

private:
    void convert(const uint8_t* input, int frames) {
        const int capacity = swr_get_out_samples(resampler_, frames) + 64;
        uint8_t** buffer = nullptr;
        av_samples_alloc_array_and_samples(&buffer, nullptr, context_->ch_layout.nb_channels, capacity,
                                           context_->sample_fmt, 0);
        const uint8_t* inputs[1] = {input};
        int converted = 0;
        do {
            converted = swr_convert(resampler_, buffer, capacity, input ? inputs : nullptr, input ? frames : 0);
            if (converted > 0) {
                av_audio_fifo_write(fifo_, reinterpret_cast<void**>(buffer), converted);
            }
            input = nullptr;
            frames = 0;
        } while (converted > 0 && !inputs[0]);
        av_freep(&buffer[0]);
        av_freep(&buffer);
    }

    void pull(bool flush) {
        while (av_audio_fifo_size(fifo_) >= frameSize_ || (flush && av_audio_fifo_size(fifo_) > 0)) {
            const int count = std::min(frameSize_, av_audio_fifo_size(fifo_));
            AVFrame* frame = av_frame_alloc();
            frame->nb_samples = count;
            frame->format = context_->sample_fmt;
            frame->sample_rate = context_->sample_rate;
            av_channel_layout_copy(&frame->ch_layout, &context_->ch_layout);
            av_frame_get_buffer(frame, 0);
            av_audio_fifo_read(fifo_, reinterpret_cast<void**>(frame->data), count);
            frame->pts = samples_;
            samples_ += count;
            encode(frame);
            av_frame_free(&frame);
        }
    }

    void encode(AVFrame* frame) {
        if (avcodec_send_frame(context_, frame) < 0) {
            return;
        }
        AVPacket* packet = av_packet_alloc();
        while (avcodec_receive_packet(context_, packet) >= 0) {
            av_packet_rescale_ts(packet, context_->time_base, stream_->time_base);
            packet->stream_index = stream_->index;
            const int written = av_interleaved_write_frame(output_, packet);
            av_packet_unref(packet);
            if (written < 0) {
                av_packet_free(&packet);
                throw Error("write failed");
            }
        }
        av_packet_free(&packet);
    }

    AVFormatContext* output_ = nullptr;
    AVCodecContext* context_ = nullptr;
    AVStream* stream_ = nullptr;
    SwrContext* resampler_ = nullptr;
    AVAudioFifo* fifo_ = nullptr;
    int frameSize_ = 1024;
    long long samples_ = 0;
    int inputRate_;
    int inputChannels_;
};

}  // namespace

// ===================================================================== المسجّل

AudioRecorder::AudioRecorder(const I18n& i18n, Level onLevel, ErrorHandler onError)
    : i18n_(i18n), onLevel_(std::move(onLevel)), onError_(std::move(onError)) {
    audio_devices::initialize();
}

AudioRecorder::~AudioRecorder() {
    if (recording_) {
        stop();
    }
}

double AudioRecorder::elapsedSeconds() const {
    return sampleRate_ > 0 ? static_cast<double>(framesWritten_) / sampleRate_ : 0.0;
}

double AudioRecorder::skippedSilenceSeconds() const { return gate_ ? gate_->skippedSeconds() : 0.0; }

dsp::Block AudioRecorder::formatChannels(const float* data, unsigned long frames, int channels) const {
    dsp::Block block{{}, channels_};
    block.data.resize(static_cast<std::size_t>(frames) * channels_);
    for (unsigned long i = 0; i < frames; ++i) {
        if (channels == channels_) {
            for (int c = 0; c < channels_; ++c) {
                block.data[i * channels_ + c] = data[i * channels + c];
            }
        } else if (channels == 1) {
            for (int c = 0; c < channels_; ++c) {
                block.data[i * channels_ + c] = data[i];
            }
        } else {
            float sum = 0;
            for (int c = 0; c < channels; ++c) {
                sum += data[i * channels + c];
            }
            block.data[i] = sum / static_cast<float>(channels);
        }
    }
    return block;
}

void AudioRecorder::onPrimary(const float* data, unsigned long frames, int channels, bool overflow) {
    lastPrimaryAt_ = now();
    firstBlock_ = true;
    if (overflow) {
        ++inputOverflows_;
    }
    if (paused_ || stop_) {
        return;
    }
    auto block = formatChannels(data, frames, channels);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        primaryFramesIn_ += static_cast<long long>(frames);
        if (primaryQueue_.size() < kMaxQueuedBlocks) {
            primaryQueue_.push_back(std::move(block));
        }
    }
    wake_.notify_all();
}

void AudioRecorder::onSecondary(const float* data, unsigned long frames, int channels, bool overflow) {
    lastSecondaryAt_ = now();
    if (overflow) {
        ++inputOverflows_;
    }
    if (paused_ || stop_) {
        return;
    }
    auto block = formatChannels(data, frames, channels);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!secondaryStarted_) {
        // صمت بطول ما سجّله الأول قبله، فتقع كل عينة أمام نظيرتها
        secondaryStarted_ = true;
        const double ratio = captureRate_ > 0 ? static_cast<double>(sampleRate_) / captureRate_ : 1.0;
        const long long lead = static_cast<long long>(std::llround(primaryFramesIn_ * ratio)) -
                               static_cast<long long>(frames) - secondaryPrefilled_;
        if (lead > 0) {
            secondaryQueue_.push_back(dsp::Block{std::vector<float>(static_cast<std::size_t>(lead) * channels_, 0.0f), channels_});
        }
    }
    if (secondaryQueue_.size() < kMaxQueuedBlocks) {
        secondaryQueue_.push_back(std::move(block));
    }
}

bool AudioRecorder::probeExclusive(int device, int rate, int channels) {
    // بعض التعريفات تقبل الحصري ثم ترسل بمعدل غير المعلن: يُقاس نصف ثانية
    std::atomic<long long> frames{0};
    std::atomic<double> first{0};
    std::string error;
    auto stream = openStream(
        device, rate, channels, 2,
        [&](const float*, unsigned long count, bool) {
            if (first == 0) {
                first = now();
                return;
            }
            frames += static_cast<long long>(count);
        },
        &error);
    if (!stream) {
        logging::info("الوضع الحصري رفض " + std::to_string(rate) + " هرتز: " + error);
        return false;
    }
    const double deadline = now() + kFirstBlockTimeout;
    while (first == 0 && now() < deadline) {
        Sleep(10);
    }
    if (first == 0) {
        return false;
    }
    Sleep(600);
    const double elapsed = now() - first;
    stream.reset();
    const double measured = elapsed > 0 ? frames / elapsed : 0;
    const bool ok = std::abs(measured - rate) <= rate * 0.03;
    if (!ok) {
        logging::warning("الوضع الحصري أرسل " + std::to_string(static_cast<long long>(measured)) + " عينة/ث بدل " +
                         std::to_string(rate));
    }
    return ok;
}

std::string AudioRecorder::describeOpenFailure(const std::string& error) const {
    if (error.find("-9992") != std::string::npos || error.find("Insufficient memory") != std::string::npos) {
        return i18n_.t("rec_err_device_busy");
    }
    if (error.find("-9996") != std::string::npos || error.find("Invalid device") != std::string::npos) {
        return i18n_.t("rec_err_device_gone");
    }
    if (error.find("Invalid number of channels") != std::string::npos) {
        return i18n_.t("rec_err_device_channels");
    }
    return i18n_.format("rec_err_open_primary", {{"error", error}});
}

void AudioRecorder::openPrimary(const Options& options) {
    // المعدل المطلوب أولًا (بالحصري إن طُلب)، ثم بإعدادات WASAPI المشتركة،
    // ثم بمعدلات أخرى، ثم بقناة واحدة: التنازل عن جودة الالتقاط أرخص من ألا يُسجَّل
    const PaDeviceInfo* info = Pa_GetDeviceInfo(options.device);
    const int nativeRate = info ? static_cast<int>(std::lround(info->defaultSampleRate)) : 0;
    const bool wasapi = audio_devices::isWasapi(options.device);
    struct Attempt {
        int rate;
        int channels;
        int extra;
    };
    std::vector<Attempt> attempts;
    const auto add = [&](int rate, int channels, int extra) {
        if (rate <= 0) {
            return;
        }
        for (const auto& existing : attempts) {
            if (existing.rate == rate && existing.channels == channels && existing.extra == extra) {
                return;
            }
        }
        attempts.push_back({rate, channels, extra});
    };
    if (exclusiveRequested_ && wasapi) {
        for (const int rate : {options.sampleRate, nativeRate}) {
            for (const int channels : {options.channels, 1}) {
                add(rate, channels, 2);
            }
        }
    }
    for (const int rate : {options.sampleRate, 48000, 44100, 16000}) {
        for (const int channels : {options.channels, 1}) {
            add(rate, channels, 0);
            if (wasapi) {
                add(rate, channels, 1);
            }
        }
    }
    std::string lastError = "no device";
    for (const auto& attempt : attempts) {
        if (attempt.extra == 2 && !probeExclusive(options.device, attempt.rate, attempt.channels)) {
            continue;
        }
        firstBlock_ = false;
        const int streamChannels = attempt.channels;
        auto stream = openStream(
            options.device, attempt.rate, attempt.channels, attempt.extra,
            [this, streamChannels](const float* data, unsigned long frames, bool overflow) {
                onPrimary(data, frames, streamChannels, overflow);
            },
            &lastError);
        if (!stream) {
            continue;
        }
        // ينتظر الجهاز يبدأ الإرسال فعلًا (البلوتوث يأخذ أكثر من ثانية)
        const double deadline = now() + kFirstBlockTimeout;
        while (!firstBlock_ && now() < deadline) {
            Sleep(10);
        }
        if (!firstBlock_ && attempt.extra == 2) {
            continue;
        }
        if (!firstBlock_) {
            logging::warning("الجهاز ما بعتش أي صوت خلال 6 ثوانٍ من فتح المجرى");
        }
        usedExclusive_ = attempt.extra == 2;
        captureRate_ = attempt.rate;
        channels_ = std::min(channels_, attempt.channels);
        primary_ = std::move(stream);
        if (exclusiveRequested_ && !usedExclusive_) {
            logging::warning("كرت الصوت رفض الوضع الحصري بكل المعدلات، التسجيل بالمشترك");
        }
        return;
    }
    throw Error(describeOpenFailure(lastError));
}

void AudioRecorder::start(const Options& options) {
    if (recording_) {
        throw Error(i18n_.t("rec_err_already_recording"));
    }
    const std::string extension = options.extension.empty() ? ".wav" : options.extension;
    bitDepth_ = options.bitDepth == 24 || options.bitDepth == 32 ? options.bitDepth : 16;
    const PaDeviceInfo* info = audio_devices::initialize() ? Pa_GetDeviceInfo(options.device) : nullptr;
    if (!info) {
        throw Error(i18n_.t("rec_err_device_gone"));
    }
    const int maxChannels = std::max(1, info->maxInputChannels);
    channels_ = maxChannels <= 1 ? 1 : std::min(options.channels, maxChannels);
    sampleRate_ = options.sampleRate;
    captureRate_ = options.sampleRate;
    exclusiveRequested_ = options.exclusive;
    usedExclusive_ = false;
    hasDual_ = false;
    primaryLostReported_ = false;
    secondaryLostReported_ = false;
    framesWritten_ = 0;
    clippedSamples_ = 0;
    clipEvents_ = 0;
    samplesSeen_ = 0;
    clipLastSample_ = -1000000000;
    clipRun_ = 0;
    inputOverflows_ = 0;
    primaryFramesIn_ = primaryFramesTaken_ = 0;
    secondaryStarted_ = false;
    secondaryPrefilled_ = 0;
    secondaryUnderruns_ = secondaryOverruns_ = 0;
    balancePrimary_ = dsp::TrackBalancer();
    balanceSecondary_ = dsp::TrackBalancer();
    kept_.clear();
    primaryQueue_.clear();
    secondaryQueue_.clear();
    rateConverter_.reset();
    enhancer_.reset();
    gate_.reset();
    stop_ = false;
    paused_ = false;

    std::error_code fsError;
    fs::create_directories(options.path.parent_path(), fsError);
    const int requestedChannels = channels_;
    try {
        if (extension == ".wav") {
            writer_ = std::make_unique<WavWriter>(options.path, sampleRate_, channels_, bitDepth_);
        } else {
            writer_ = std::make_unique<EncoderWriter>(options.path, extension, options.audioBitrate, sampleRate_, channels_);
        }
    } catch (const std::exception& error) {
        throw Error(extension == ".wav" ? i18n_.format("rec_err_create_file", {{"error", error.what()}})
                                        : i18n_.format("rec_err_direct_encode", {{"ext", extension}, {"error", error.what()}}));
    }

    try {
        openPrimary(options);
    } catch (...) {
        writer_->close();
        writer_.reset();
        fs::remove(options.path, fsError);
        throw;
    }
    sampleRate_ = captureRate_;
    if (usedExclusive_ && captureRate_ != options.sampleRate) {
        // الحصري فُتح بمعدل الجهاز: الملف يبقى بالمعدل المطلوب
        try {
            rateConverter_ = std::make_unique<dsp::FilterChain>(
                captureRate_, channels_, std::vector<std::pair<std::string, std::string>>{
                                             {"aresample", std::to_string(options.sampleRate) + ":filter_size=64"}},
                options.sampleRate);
            sampleRate_ = options.sampleRate;
        } catch (const std::exception&) {
            logging::warning("تعذّر تجهيز تحويل المعدل، الملف بمعدل الجهاز");
        }
    }
    // ترويسة الملف تتبع ما فُتح فعلًا
    if (auto* wav = dynamic_cast<WavWriter*>(writer_.get())) {
        wav->reconfigure(sampleRate_, channels_);
    } else if (auto* encoder = dynamic_cast<EncoderWriter*>(writer_.get())) {
        encoder->reconfigure(sampleRate_, channels_);
    }
    (void)requestedChannels;
    // تخطّي الصمت بمعدل الملف الفعلي، فطول الوقفة بالثواني كما اختير
    if (dsp::VoiceGate::isActive(options.voiceGate)) {
        gate_ = std::make_unique<dsp::VoiceGate>(sampleRate_, options.voiceGate, options.gatePause);
    }
    // التحسين للمايكروفون وحده: جهير صوت النظام حقيقي لا طنين
    if (dsp::VoiceEnhancer::isActive(options.enhance) && !audio_devices::looksLikeSystemAudio(info->name ? info->name : "")) {
        try {
            enhancer_ = std::make_unique<dsp::VoiceEnhancer>(sampleRate_, channels_, options.enhance);
        } catch (const std::exception&) {
            logging::warning("تعذّر تجهيز تحسين الصوت، التسجيل يكمّل بدونه");
        }
    }
    if (options.secondaryDevice >= 0 && options.secondaryDevice != options.device) {
        const PaDeviceInfo* second = Pa_GetDeviceInfo(options.secondaryDevice);
        std::string error = "device";
        if (second) {
            const int secondChannels = second->maxInputChannels <= 1 ? 1 : std::min(options.channels, second->maxInputChannels);
            for (const int extra : {0, 1}) {
                if (extra == 1 && !audio_devices::isWasapi(options.secondaryDevice)) {
                    continue;
                }
                secondary_ = openStream(
                    options.secondaryDevice, sampleRate_, secondChannels, extra,
                    [this, secondChannels](const float* data, unsigned long frames, bool overflow) {
                        onSecondary(data, frames, secondChannels, overflow);
                    },
                    &error);
                if (secondary_) {
                    break;
                }
            }
        }
        if (secondary_) {
            hasDual_ = true;
        } else {
            // الثانوي اختياري: التسجيل يكمل من الأساسي وحده، والمستخدم يعرف
            logging::warning("تعذّر فتح الجهاز الثانوي للدمج: " + error);
            if (onError_) {
                onError_(i18n_.format("rec_err_dual_failed", {{"error", describeOpenFailure(error)}}), false);
            }
        }
    }
    secondaryBuffer_ = dsp::Block{{}, channels_};
    recording_ = true;
    noAudio_ = false;
    startTime_ = now();
    lastPrimaryAt_ = startTime_;
    lastSecondaryAt_ = startTime_;
    writerThread_ = std::thread([this] { writerLoop(); });
}

void AudioRecorder::trackClipping(const dsp::Block& block) {
    // السلسلة عند السقف بطول 3 عينات حدث، والأحداث القريبة حدث واحد
    const long long gap = std::max(1LL, static_cast<long long>(captureRate_ * kClipEventGapSeconds));
    const std::size_t frames = block.frames();
    for (std::size_t i = 0; i < frames; ++i) {
        bool hot = false;
        for (int c = 0; c < block.channels; ++c) {
            hot = hot || std::fabs(block.data[i * block.channels + c]) >= kClipRatio;
        }
        if (!hot) {
            clipRun_ = 0;
            continue;
        }
        ++clippedSamples_;
        if (++clipRun_ != kMinClipRun) {
            continue;
        }
        const long long position = samplesSeen_ + static_cast<long long>(i);
        if (position - clipLastSample_ > gap) {
            ++clipEvents_;
        }
        clipLastSample_ = position;
    }
    samplesSeen_ += static_cast<long long>(frames);
}

dsp::Block AudioRecorder::takeSecondary(std::size_t count) {
    // بالضبط count عينة من الجهاز الثاني، لتُدمج مع مثلها من الأول
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!secondaryStarted_) {
            secondaryPrefilled_ += static_cast<long long>(count);
            return dsp::Block{std::vector<float>(count * channels_, 0.0f), channels_};
        }
    }
    const bool stalled = now() - lastSecondaryAt_ > kSecondaryStallSeconds;
    if (stalled && !paused_ && !secondaryLostReported_) {
        // فُصل أو توقف: الأول يكمل وحده بلا انتظار، فلا يتأخر ولا يضيع صوته
        secondaryLostReported_ = true;
        logging::warning("الجهاز الثانوي توقف عن إرسال الصوت أثناء التسجيل");
        if (onError_) {
            onError_(i18n_.t("rec_err_second_device_lost"), false);
        }
    } else if (!stalled) {
        secondaryLostReported_ = false;
    }
    const double deadline = stalled ? 0.0 : now() + kSecondaryWait;
    while (true) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            while (!secondaryQueue_.empty()) {
                auto& part = secondaryQueue_.front().data;
                secondaryBuffer_.data.insert(secondaryBuffer_.data.end(), part.begin(), part.end());
                secondaryQueue_.pop_front();
            }
        }
        if (secondaryBuffer_.frames() >= count || now() >= deadline || stop_) {
            break;
        }
        Sleep(5);
    }
    long long pending = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending = std::max(0LL, primaryFramesIn_ - primaryFramesTaken_);
    }
    const double ratio = captureRate_ > 0 ? static_cast<double>(sampleRate_) / captureRate_ : 1.0;
    const long long ahead = static_cast<long long>(secondaryBuffer_.frames()) - static_cast<long long>(count) -
                            static_cast<long long>(std::llround(pending * ratio));
    if (ahead > sampleRate_ * kSecondaryMaxBacklog) {
        const long long excess = ahead - static_cast<long long>(sampleRate_ * kSecondaryKeepBacklog);
        secondaryBuffer_.data.erase(secondaryBuffer_.data.begin(),
                                    secondaryBuffer_.data.begin() + static_cast<std::ptrdiff_t>(excess * channels_));
        ++secondaryOverruns_;
    }
    dsp::Block taken{{}, channels_};
    const std::size_t available = std::min(count, secondaryBuffer_.frames());
    taken.data.assign(secondaryBuffer_.data.begin(), secondaryBuffer_.data.begin() + static_cast<std::ptrdiff_t>(available * channels_));
    secondaryBuffer_.data.erase(secondaryBuffer_.data.begin(),
                                secondaryBuffer_.data.begin() + static_cast<std::ptrdiff_t>(available * channels_));
    if (available < count) {
        if (!stop_ && !stalled) {
            ++secondaryUnderruns_;
        }
        taken.data.resize(count * channels_, 0.0f);
    }
    return taken;
}

dsp::Block AudioRecorder::mix(const dsp::Block& first, const dsp::Block& second) {
    // كل مسار يأخذ معامله من مستواه، ثم يُجمعان بلا قصّ
    const double gainFirst = first.empty() ? 1.0 : balancePrimary_.update(first, sampleRate_);
    const double gainSecond = second.empty() ? 1.0 : balanceSecondary_.update(second, sampleRate_);
    const std::size_t values = std::max(first.data.size(), second.data.size());
    dsp::Block mixed{std::vector<float>(values, 0.0f), channels_};
    for (std::size_t i = 0; i < values; ++i) {
        const double a = i < first.data.size() ? first.data[i] * gainFirst : 0.0;
        const double b = i < second.data.size() ? second.data[i] * gainSecond : 0.0;
        mixed.data[i] = static_cast<float>(std::clamp((a + b) * kMixGain, -1.0, 1.0));
    }
    return mixed;
}

void AudioRecorder::write(const dsp::Block& block) {
    if (block.empty()) {
        return;
    }
    writer_->write(block);
    framesWritten_ += static_cast<long long>(block.frames());
    if (keepSamples_) {
        kept_.insert(kept_.end(), block.data.begin(), block.data.end());
    }
}

void AudioRecorder::writerLoop() {
    try {
        while (true) {
            dsp::Block block;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait_for(lock, std::chrono::milliseconds(200), [this] { return !primaryQueue_.empty() || stop_; });
                if (primaryQueue_.empty()) {
                    if (stop_) {
                        break;
                    }
                    lock.unlock();
                    checkPrimaryAlive();
                    continue;
                }
                block = std::move(primaryQueue_.front());
                primaryQueue_.pop_front();
                primaryFramesTaken_ += static_cast<long long>(block.frames());
            }
            // التشبّع يُرصد على ما خرج من كرت الصوت قبل أي معالجة
            trackClipping(block);
            if (rateConverter_) {
                block = rateConverter_->push(block);
                if (block.empty()) {
                    continue;
                }
            }
            if (enhancer_) {
                block = enhancer_->process(block);
                if (block.empty()) {
                    continue;
                }
            }
            dsp::Block chunk = hasDual_ ? mix(block, takeSecondary(block.frames())) : block;
            write(gate_ ? gate_->process(chunk) : chunk);
            if (onLevel_) {
                onLevel_(std::min(1.0, dsp::rmsOf(chunk) * 4), std::min(1.0, dsp::peakOf(chunk)));
            }
        }
        // ما احتجزه تحويل المعدل وتحسين الصوت في آخر التسجيل
        std::vector<dsp::Block> tails;
        if (rateConverter_) {
            tails.push_back(rateConverter_->flush());
        }
        if (enhancer_) {
            for (auto& tail : tails) {
                tail = enhancer_->process(tail);
            }
            tails.push_back(enhancer_->flush());
        }
        for (const auto& tail : tails) {
            write(gate_ ? gate_->process(tail) : tail);
        }
    } catch (const std::exception& error) {
        logging::warning(std::string("خطأ أثناء كتابة التسجيل: ") + error.what());
        stop_ = true;
        if (onError_) {
            onError_(i18n_.t("rec_err_write_failed"), true);
        }
    }
}

void AudioRecorder::checkPrimaryAlive() {
    // الجهاز بدأ يرسل ثم سكت تمامًا (فُصل، أو أخذه برنامج آخر): يتوقف التسجيل
    // ويُحفظ ما سُجّل، بدل عدّاد واقف والمستخدم يظن أنه يسجّل
    if (primaryLostReported_ || !firstBlock_ || paused_ || stop_ || now() - lastPrimaryAt_ < kDeviceLostSeconds) {
        return;
    }
    primaryLostReported_ = true;
    logging::warning("الجهاز الأساسي توقف عن إرسال الصوت أثناء التسجيل");
    if (onError_) {
        onError_(i18n_.t("rec_err_device_lost"), true);
    }
}

double AudioRecorder::stop() {
    if (!recording_) {
        return 0.0;
    }
    stop_ = true;
    wake_.notify_all();
    primary_.reset();
    secondary_.reset();
    if (writerThread_.joinable()) {
        writerThread_.join();
    }
    const double duration = elapsedSeconds();
    const double wall = now() - startTime_;
    noAudio_ = framesWritten_ == 0 && wall > 1.5;
    char summary[512] = {};
    std::snprintf(summary, sizeof(summary),
                  "REC_SUMMARY sr=%d capture_sr=%d ch=%d bits=%d dual=%d exclusive=%d enhance=%d written=%.2fs "
                  "wall=%.2fs clipped_samples=%lld clip_events=%d input_overflows=%d sec_underruns=%d sec_overruns=%d",
                  sampleRate_, captureRate_, channels_, bitDepth_, hasDual_ ? 1 : 0, usedExclusive_ ? 1 : 0,
                  enhancer_ ? 1 : 0, duration, wall, clippedSamples_, clipEvents_.load(), inputOverflows_,
                  secondaryUnderruns_, secondaryOverruns_);
    logging::info(summary);
    try {
        writer_->close();
    } catch (const std::exception& error) {
        logging::warning(std::string("فشل إغلاق ملف التسجيل: ") + error.what());
    }
    writer_.reset();
    recording_ = false;
    return duration;
}

}  // namespace ump::recorder
