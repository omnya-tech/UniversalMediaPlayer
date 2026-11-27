#include "core/media_editor.h"

#include <windows.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <climits>
#include <cmath>
#include <fstream>
#include <set>

#include "app/logging.h"
#include "app/paths.h"
#include "core/audio_dsp.h"
#include "core/media_analysis.h"
#include "core/media_formats.h"

namespace ump::editor {
namespace {

constexpr double kSeekMargin = 3.0;

std::string avError(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof(text));
    return text;
}

std::string lowerExtension(const fs::path& path) {
    std::string ext = paths::pathToUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

void checkCancel(const std::atomic<bool>& cancel) {
    if (cancel) {
        throw Cancelled();
    }
}

void cleanup(const fs::path& path) {
    std::error_code error;
    if (!path.empty()) {
        fs::remove(path, error);
    }
}

// ملف مفتوح للقراءة يُغلق وحده.
class Input {
public:
    Input(const fs::path& path, const I18n& i18n) : path_(path) {
        const std::string utf8 = paths::pathToUtf8(path);
        const int result = avformat_open_input(&context_, utf8.c_str(), nullptr, nullptr);
        if (result < 0) {
            throw Error(i18n.format("editor_err_open", {{"error", avError(result)}}));
        }
        avformat_find_stream_info(context_, nullptr);
    }
    ~Input() {
        if (context_) {
            avformat_close_input(&context_);
        }
    }
    AVFormatContext* get() const { return context_; }
    AVFormatContext* operator->() const { return context_; }

    // (الفيديو أو nullptr، الصوت أو nullptr)، وخطأ لو لا هذا ولا ذاك.
    std::pair<AVStream*, AVStream*> streams(const I18n& i18n) const {
        AVStream* video = nullptr;
        AVStream* audio = nullptr;
        for (unsigned i = 0; i < context_->nb_streams; ++i) {
            AVStream* stream = context_->streams[i];
            if (!video && stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
                !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
                video = stream;
            } else if (!audio && stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                audio = stream;
            }
        }
        if (!video && !audio) {
            throw Error(i18n.format("editor_err_no_media", {{"name", paths::pathToUtf8(path_.filename())}}));
        }
        return {video, audio};
    }

private:
    fs::path path_;
    AVFormatContext* context_ = nullptr;
};

double streamStart(const AVStream* stream) {
    return stream && stream->start_time != AV_NOPTS_VALUE ? stream->start_time * av_q2d(stream->time_base) : 0.0;
}

void seekBefore(AVFormatContext* context, const AVStream* stream, double origin, double seconds, bool anyFrame) {
    const double target = seconds - kSeekMargin;
    if (target <= 0) {
        return;
    }
    const auto ts = static_cast<long long>((origin + target) / av_q2d(stream->time_base));
    av_seek_frame(context, stream->index, ts, AVSEEK_FLAG_BACKWARD | (anyFrame ? AVSEEK_FLAG_ANY : 0));
}

// صيغة الحاوية الناتجة: من جداول الصيغ حسب الامتداد، وإلا صيغة الأصل.
std::string outputFormat(const fs::path& output, const AVFormatContext* input) {
    const std::string ext = lowerExtension(output);
    if (const auto* video = media_formats::videoFormat(ext)) {
        return video->container;
    }
    if (const auto* audio = media_formats::audioFormat(ext)) {
        return audio->container;
    }
    std::string name = input->iformat && input->iformat->name ? input->iformat->name : "";
    return name.substr(0, name.find(','));
}

class Output {
public:
    Output(const fs::path& path, const std::string& format, const I18n& i18n) : path_(path) {
        const std::string utf8 = paths::pathToUtf8(path);
        if (avformat_alloc_output_context2(&context_, nullptr, format.empty() ? nullptr : format.c_str(), utf8.c_str()) < 0 ||
            !context_) {
            throw Error(i18n.format("editor_err_create", {{"error", format}}));
        }
    }
    ~Output() { close(false); }
    AVFormatContext* get() const { return context_; }
    AVFormatContext* operator->() const { return context_; }
    bool globalHeader() const { return (context_->oformat->flags & AVFMT_GLOBALHEADER) != 0; }

    AVStream* copyOf(const AVStream* source) {
        AVStream* stream = avformat_new_stream(context_, nullptr);
        if (!stream || avcodec_parameters_copy(stream->codecpar, source->codecpar) < 0) {
            throw Error("stream copy");
        }
        stream->codecpar->codec_tag = 0;
        stream->time_base = source->time_base;
        av_dict_copy(&stream->metadata, source->metadata, 0);
        return stream;
    }

    void begin(const I18n& i18n) {
        if (!(context_->oformat->flags & AVFMT_NOFILE)) {
            const std::string utf8 = paths::pathToUtf8(path_);
            const int result = avio_open(&context_->pb, utf8.c_str(), AVIO_FLAG_WRITE);
            if (result < 0) {
                throw Error(i18n.format("editor_err_create", {{"error", avError(result)}}));
            }
        }
        const int result = avformat_write_header(context_, nullptr);
        if (result < 0) {
            throw Error(i18n.format("editor_err_create", {{"error", avError(result)}}));
        }
        started_ = true;
    }

    void write(AVPacket* packet) {
        const int result = av_interleaved_write_frame(context_, packet);
        if (result < 0) {
            throw Error(avError(result));
        }
    }

    void close(bool trailer = true) {
        if (!context_) {
            return;
        }
        if (started_ && trailer) {
            av_write_trailer(context_);
        }
        if (context_->pb && !(context_->oformat->flags & AVFMT_NOFILE)) {
            avio_closep(&context_->pb);
        }
        avformat_free_context(context_);
        context_ = nullptr;
    }

private:
    fs::path path_;
    AVFormatContext* context_ = nullptr;
    bool started_ = false;
};

// يجمع تقدّم عدة مقاطع في كسر واحد.
class ProgressTotal {
public:
    ProgressTotal(Progress callback, double total) : callback_(std::move(callback)), total_(std::max(total, 0.001)) {}
    void report(double inSegment) {
        last_ = std::min(1.0, std::max(last_, (done_ + inSegment) / total_));
        if (callback_) {
            callback_(last_);
        }
    }
    void finishSegment(double length) { done_ += length; }

private:
    Progress callback_;
    double total_;
    double done_ = 0;
    double last_ = 0;
};

double segmentLength(const Source& source, const I18n& i18n) {
    const double end = source.end ? *source.end : duration(source.path, i18n);
    return std::max(0.0, end - source.start);
}

// الخصائص التي يجب أن تتطابق لتُدمج الحزم بلا إعادة ترميز.
std::string signature(const fs::path& path, const I18n& i18n, bool* hasVideoStream) {
    Input input(path, i18n);
    const auto [video, audio] = input.streams(i18n);
    std::string text;
    *hasVideoStream = video != nullptr;
    if (video) {
        text += std::string(avcodec_get_name(video->codecpar->codec_id)) + "/" + std::to_string(video->codecpar->width) +
                "x" + std::to_string(video->codecpar->height);
    }
    text += "|";
    if (audio) {
        text += std::string(avcodec_get_name(audio->codecpar->codec_id)) + "/" +
                std::to_string(audio->codecpar->sample_rate) + "/" + std::to_string(audio->codecpar->ch_layout.nb_channels);
    }
    return text;
}

// ترتيب المسارات وأنواعها: ملفان بالترتيب نفسه تُنسخ إضافاتهما معًا.
std::string streamLayout(const AVFormatContext* context) {
    std::string text;
    for (unsigned i = 0; i < context->nb_streams; ++i) {
        const auto type = context->streams[i]->codecpar->codec_type;
        if (type == AVMEDIA_TYPE_VIDEO || type == AVMEDIA_TYPE_AUDIO || type == AVMEDIA_TYPE_SUBTITLE) {
            text += std::to_string(type) + ":" + avcodec_get_name(context->streams[i]->codecpar->codec_id) + ";";
        }
    }
    return text;
}

// ---------------------------------------------------------------- النسخ

double copySegments(Output& out, AVStream* outVideo, AVStream* outAudio, const std::vector<Source>& sources,
                    const std::map<int, AVStream*>& extras, const std::atomic<bool>& cancel, ProgressTotal& progress,
                    const I18n& i18n) {
    double nextStart = 0;
    const std::string format = out->oformat->name ? out->oformat->name : "";
    const bool dropDts = format == "matroska" || format == "webm";
    for (const auto& source : sources) {
        Input input(source.path, i18n);
        auto [video, audio] = input.streams(i18n);
        if (!outVideo) {
            video = nullptr;
        }
        if (!outAudio) {
            audio = nullptr;
        }
        std::map<int, AVStream*> mapping;
        std::set<int> mainIndexes;
        if (video) {
            mapping[video->index] = outVideo;
            mainIndexes.insert(video->index);
        }
        if (audio) {
            mapping[audio->index] = outAudio;
            mainIndexes.insert(audio->index);
        }
        for (const auto& [index, stream] : extras) {
            mapping[index] = stream;
        }
        const AVStream* main = video ? video : audio;
        const double origin = streamStart(main);
        double lower = source.start;
        if (video) {
            lower = source.start > 0 ? keyframeBefore(source.path, source.start, i18n) : 0.0;
            seekBefore(input.get(), video, origin, lower, false);
        } else {
            seekBefore(input.get(), audio, origin, source.start, true);
        }
        bool haveBase = false;
        double base = 0;
        double segmentEnd = nextStart;
        std::set<std::string> finished;
        AVPacket* packet = av_packet_alloc();
        while (av_read_frame(input.get(), packet) >= 0) {
            checkCancel(cancel);
            const auto found = mapping.find(packet->stream_index);
            if (packet->pts == AV_NOPTS_VALUE || packet->size == 0 || found == mapping.end()) {
                av_packet_unref(packet);
                continue;
            }
            const AVStream* in = input->streams[packet->stream_index];
            const double tb = av_q2d(in->time_base);
            const double t = packet->pts * tb - origin;
            const double dur = packet->duration * tb;
            const bool isVideo = video && packet->stream_index == video->index;
            bool skip = false;
            if (!mainIndexes.count(packet->stream_index)) {
                skip = t < lower - 0.001 || (source.end && t >= *source.end);
            } else if (isVideo) {
                if (t < lower - 0.001) {
                    skip = true;
                } else if (source.end && t >= *source.end) {
                    if (packet->dts != AV_NOPTS_VALUE && packet->dts * tb - origin >= *source.end + 1) {
                        finished.insert("video");
                    }
                    skip = true;
                }
            } else {
                const double middle = t + dur / 2;
                if (middle < lower) {
                    skip = true;
                } else if (source.end && middle >= *source.end) {
                    finished.insert("audio");
                    if (!video || finished.count("video")) {
                        av_packet_unref(packet);
                        break;
                    }
                    skip = true;
                }
            }
            if (skip) {
                av_packet_unref(packet);
                if (finished.size() == mainIndexes.size() && !mainIndexes.empty()) {
                    break;
                }
                continue;
            }
            if (!haveBase) {
                base = video ? lower : t;
                haveBase = true;
            }
            const double shift = nextStart - base;
            packet->pts = std::llround((t + shift) / tb);
            if (dropDts && isVideo) {
                packet->dts = AV_NOPTS_VALUE;
            } else if (packet->dts != AV_NOPTS_VALUE) {
                packet->dts = std::llround((packet->dts * tb - origin + shift) / tb);
            }
            AVStream* target = found->second;
            av_packet_rescale_ts(packet, in->time_base, target->time_base);
            packet->stream_index = target->index;
            packet->pos = -1;
            out.write(packet);
            segmentEnd = std::max(segmentEnd, t + shift + dur);
            progress.report(t - lower);
            av_packet_unref(packet);
            if (finished.size() == mainIndexes.size() && !mainIndexes.empty()) {
                break;
            }
        }
        av_packet_free(&packet);
        nextStart = segmentEnd;
        progress.finishSegment(segmentLength(source, i18n));
    }
    return nextStart;
}

// يصحّح عدد العينات في رأس FLAC بعد النسخ المباشر.
void fixFlacHeader(const fs::path& path, double seconds, int sampleRate) {
    const unsigned long long total = static_cast<unsigned long long>(std::llround(seconds * sampleRate));
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    unsigned char head[42] = {};
    file.read(reinterpret_cast<char*>(head), 42);
    if (file.gcount() < 42 || std::string(reinterpret_cast<char*>(head), 4) != "fLaC" || (head[4] & 0x7F) != 0) {
        return;
    }
    const int info = 8;
    head[info + 13] = static_cast<unsigned char>((head[info + 13] & 0xF0) | ((total >> 32) & 0x0F));
    for (int i = 0; i < 4; ++i) {
        head[info + 14 + i] = static_cast<unsigned char>((total >> (24 - 8 * i)) & 0xFF);
    }
    std::fill(head + info + 18, head + 42, 0);  // بصمة MD5 لم تعد تطابق
    file.seekp(0);
    file.write(reinterpret_cast<const char*>(head), 42);
}

// ---------------------------------------------------------------- إعادة الترميز

const AVCodec* encoderFor(const std::string& name, AVCodecID fallback) {
    const AVCodec* codec = name.empty() ? nullptr : avcodec_find_encoder_by_name(name.c_str());
    if (!codec && name == "libopus") {
        codec = avcodec_find_encoder_by_name("opus");
    }
    if (!codec && name == "vorbis") {
        codec = avcodec_find_encoder_by_name("libvorbis");
    }
    if (!codec) {
        codec = avcodec_find_encoder(fallback);
    }
    return codec;
}

class AudioEncoder {
public:
    AudioEncoder(Output& out, AVCodecContext* context, AVStream* stream) : out_(out), context_(context), stream_(stream) {
        frameSize_ = context->frame_size > 0 && !(context->codec->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE)
                         ? context->frame_size
                         : 1024;
        fifo_ = av_audio_fifo_alloc(context->sample_fmt, context->ch_layout.nb_channels, 4096);
    }
    ~AudioEncoder() {
        swr_free(&resampler_);
        av_audio_fifo_free(fifo_);
        avcodec_free_context(&context_);
    }

    void newSource(const AVCodecContext* decoder) {
        flushResampler();
        swr_alloc_set_opts2(&resampler_, &context_->ch_layout, context_->sample_fmt, context_->sample_rate,
                            &decoder->ch_layout, decoder->sample_fmt, decoder->sample_rate, 0, nullptr);
        swr_init(resampler_);
    }

    // يضيف إطارًا بعد قص ما يخرج منه عن [start، end) بدقة العينة. time بثوانٍ من بداية الملف.
    void add(const AVFrame* frame, double time, double start, std::optional<double> end) {
        const double frameEnd = time + static_cast<double>(frame->nb_samples) / frame->sample_rate;
        if (frameEnd <= start || (end && time >= *end)) {
            return;
        }
        const int first = std::max(0, static_cast<int>(std::lround((start - time) * frame->sample_rate)));
        int last = frame->nb_samples;
        if (end && frameEnd > *end) {
            last = static_cast<int>(std::lround((*end - time) * frame->sample_rate));
        }
        if (last <= first) {
            return;
        }
        // نسخة مقصوصة من الإطار: مؤشرات العينات من first
        const int bytes = av_get_bytes_per_sample(static_cast<AVSampleFormat>(frame->format));
        const bool planar = av_sample_fmt_is_planar(static_cast<AVSampleFormat>(frame->format));
        const int channels = frame->ch_layout.nb_channels;
        std::vector<const uint8_t*> planes(planar ? static_cast<std::size_t>(channels) : 1);
        for (std::size_t c = 0; c < planes.size(); ++c) {
            planes[c] = frame->extended_data[c] + static_cast<std::size_t>(first) * bytes * (planar ? 1 : channels);
        }
        convert(planes.data(), last - first);
        drain(false);
    }

    // كتل float متداخلة (لتحسين الصوت)
    void addInterleaved(const std::vector<float>& samples, int channels) {
        if (samples.empty()) {
            return;
        }
        const uint8_t* plane = reinterpret_cast<const uint8_t*>(samples.data());
        convert(&plane, static_cast<int>(samples.size() / channels));
        drain(false);
    }

    void prepareInterleaved(int rate, int channels) {
        flushResampler();
        AVChannelLayout layout{};
        av_channel_layout_default(&layout, channels);
        swr_alloc_set_opts2(&resampler_, &context_->ch_layout, context_->sample_fmt, context_->sample_rate, &layout,
                            AV_SAMPLE_FMT_FLT, rate, 0, nullptr);
        swr_init(resampler_);
        av_channel_layout_uninit(&layout);
    }

    void finish() {
        flushResampler();
        drain(true);
        encode(nullptr);
    }

private:
    void convert(const uint8_t** input, int count) {
        const int capacity = swr_get_out_samples(resampler_, count) + 64;
        uint8_t** buffer = nullptr;
        av_samples_alloc_array_and_samples(&buffer, nullptr, context_->ch_layout.nb_channels, capacity,
                                           context_->sample_fmt, 0);
        const int converted = swr_convert(resampler_, buffer, capacity, input, count);
        if (converted > 0) {
            av_audio_fifo_write(fifo_, reinterpret_cast<void**>(buffer), converted);
        }
        av_freep(&buffer[0]);
        av_freep(&buffer);
    }

    void flushResampler() {
        if (!resampler_) {
            return;
        }
        uint8_t** buffer = nullptr;
        av_samples_alloc_array_and_samples(&buffer, nullptr, context_->ch_layout.nb_channels, 4096,
                                           context_->sample_fmt, 0);
        int converted = 0;
        while ((converted = swr_convert(resampler_, buffer, 4096, nullptr, 0)) > 0) {
            av_audio_fifo_write(fifo_, reinterpret_cast<void**>(buffer), converted);
        }
        av_freep(&buffer[0]);
        av_freep(&buffer);
        swr_free(&resampler_);
        drain(false);
    }

    void drain(bool final) {
        while (av_audio_fifo_size(fifo_) >= frameSize_ || (final && av_audio_fifo_size(fifo_) > 0)) {
            const int count = std::min(frameSize_, av_audio_fifo_size(fifo_));
            AVFrame* frame = av_frame_alloc();
            frame->nb_samples = count;
            frame->format = context_->sample_fmt;
            frame->sample_rate = context_->sample_rate;
            av_channel_layout_copy(&frame->ch_layout, &context_->ch_layout);
            av_frame_get_buffer(frame, 0);
            av_audio_fifo_read(fifo_, reinterpret_cast<void**>(frame->data), count);
            frame->pts = written_;
            written_ += count;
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
            out_.write(packet);
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
    }

    Output& out_;
    AVCodecContext* context_;
    AVStream* stream_;
    SwrContext* resampler_ = nullptr;
    AVAudioFifo* fifo_ = nullptr;
    int frameSize_ = 1024;
    long long written_ = 0;
};

class VideoEncoder {
public:
    VideoEncoder(Output& out, AVCodecContext* context, AVStream* stream) : out_(out), context_(context), stream_(stream) {}
    ~VideoEncoder() {
        sws_freeContext(scaler_);
        av_frame_free(&scaled_);
        avcodec_free_context(&context_);
    }
    void add(const AVFrame* frame) {
        if (!scaled_) {
            scaled_ = av_frame_alloc();
            scaled_->format = context_->pix_fmt;
            scaled_->width = context_->width;
            scaled_->height = context_->height;
            av_frame_get_buffer(scaled_, 0);
        }
        scaler_ = sws_getCachedContext(scaler_, frame->width, frame->height, static_cast<AVPixelFormat>(frame->format),
                                       context_->width, context_->height, context_->pix_fmt, SWS_BICUBIC, nullptr,
                                       nullptr, nullptr);
        av_frame_make_writable(scaled_);
        sws_scale(scaler_, frame->data, frame->linesize, 0, frame->height, scaled_->data, scaled_->linesize);
        scaled_->pts = count_++;  // رقم الإطار لا وقته: الإيقاع ثابت
        encode(scaled_);
    }
    void finish() { encode(nullptr); }

private:
    void encode(AVFrame* frame) {
        if (avcodec_send_frame(context_, frame) < 0) {
            return;
        }
        AVPacket* packet = av_packet_alloc();
        while (avcodec_receive_packet(context_, packet) >= 0) {
            av_packet_rescale_ts(packet, context_->time_base, stream_->time_base);
            packet->stream_index = stream_->index;
            out_.write(packet);
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
    }

    Output& out_;
    AVCodecContext* context_;
    AVStream* stream_;
    SwsContext* scaler_ = nullptr;
    AVFrame* scaled_ = nullptr;
    long long count_ = 0;
};

// معدل بث المسار: من المسار نفسه، وإلا من معدل الملف كله بعد طرح المسارات المعروفة
// (ogg وwebm لا يكتبان معدل المسار)
long long streamBitrate(const AVFormatContext* container, const AVStream* stream) {
    if (stream->codecpar->bit_rate > 0) {
        return stream->codecpar->bit_rate;
    }
    if (!container || container->bit_rate <= 0) {
        return 0;
    }
    long long rest = container->bit_rate;
    int unknown = 0;
    for (unsigned i = 0; i < container->nb_streams; ++i) {
        const AVStream* other = container->streams[i];
        const auto type = other->codecpar->codec_type;
        if (type != AVMEDIA_TYPE_AUDIO && type != AVMEDIA_TYPE_VIDEO) {
            continue;
        }
        if (other->disposition & AV_DISPOSITION_ATTACHED_PIC) {
            continue;
        }
        if (other->codecpar->bit_rate > 0) {
            rest -= other->codecpar->bit_rate;
        } else {
            ++unknown;
        }
    }
    // مسار واحد مجهول المعدل: الباقي كله له
    return unknown == 1 && rest > 0 ? rest : 0;
}

std::unique_ptr<AudioEncoder> audioEncoderFor(Output& out, const fs::path& output, const AVStream* audio, bool video,
                                              const AVFormatContext* container) {
    const std::string ext = lowerExtension(output);
    std::string codecName;
    int forceRate = 0;
    int forceChannels = 0;
    long long defaultBitrate = 0;
    if (video) {
        if (const auto* format = media_formats::videoFormat(ext)) {
            codecName = format->audioCodec;
            forceRate = format->forceSampleRate;
            defaultBitrate = format->defaultBitrate;
        }
    } else if (const auto* format = media_formats::audioFormat(ext)) {
        codecName = format->codec;
        forceRate = format->forceSampleRate;
        forceChannels = format->forceChannels;
        defaultBitrate = format->defaultBitrate;
    }
    // مرمّز الأصل نفسه لو يقبله الملف الناتج: رسالة opus في .oga تبقى opus
    // لا vorbis، والناتج كالأصل
    const AVCodec* codec = nullptr;
    const AVCodecID sourceCodec = audio->codecpar->codec_id;
    const AVCodecDescriptor* descriptor = avcodec_descriptor_get(sourceCodec);
    const bool lossy = descriptor && (descriptor->props & AV_CODEC_PROP_LOSSY) && !(descriptor->props & AV_CODEC_PROP_LOSSLESS);
    // ogg وأمثاله لا تُجيب بنعم أو لا: الناتج بصيغة الأصل نفسها يقبل مرمّزه
    const int supported = avformat_query_codec(out->oformat, sourceCodec, FF_COMPLIANCE_EXPERIMENTAL);
    const bool sameContainer = container && container->iformat && container->iformat->name && out->oformat->name &&
                               std::string(container->iformat->name).find(out->oformat->name) != std::string::npos;
    if (lossy && (supported == 1 || (supported < 0 && sameContainer))) {
        codec = encoderFor(sourceCodec == AV_CODEC_ID_OPUS ? "libopus" : "", sourceCodec);
        if (codec) {
            // قيود الصيغة كانت لمرمّزها المعتاد (vorbis ستيريو في ogg)
            forceChannels = 0;
            forceRate = sourceCodec == AV_CODEC_ID_OPUS ? 48000 : forceRate;
        }
    }
    if (!codec) {
        codec = encoderFor(codecName, sourceCodec);
    }
    if (!codec) {
        throw Error("encoder");
    }
    AVCodecContext* context = avcodec_alloc_context3(codec);
    context->sample_rate = forceRate ? forceRate : audio->codecpar->sample_rate;
    if (forceChannels == 2) {
        av_channel_layout_default(&context->ch_layout, 2);
    } else {
        av_channel_layout_default(&context->ch_layout, std::max(1, audio->codecpar->ch_layout.nb_channels));
    }
    const void* formats = nullptr;
    int count = 0;
    context->sample_fmt = avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &formats, &count) >= 0 &&
                                  formats && count > 0
                              ? static_cast<const AVSampleFormat*>(formats)[0]
                              : AV_SAMPLE_FMT_FLTP;
    context->time_base = AVRational{1, context->sample_rate};
    // معدل الأصل نفسه، وإلا المعتاد للصيغة
    const long long sourceBitrate = streamBitrate(container, audio);
    const long long bitrate = sourceBitrate > 0 ? sourceBitrate : defaultBitrate;
    if (bitrate > 0) {
        context->bit_rate = bitrate;
    }
    context->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
    if (out.globalHeader()) {
        context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    const int opened = avcodec_open2(context, codec, nullptr);
    if (opened < 0) {
        avcodec_free_context(&context);
        throw Error(avError(opened));
    }
    AVStream* stream = avformat_new_stream(out.get(), nullptr);
    avcodec_parameters_from_context(stream->codecpar, context);
    stream->time_base = context->time_base;
    return std::make_unique<AudioEncoder>(out, context, stream);
}

std::unique_ptr<VideoEncoder> videoEncoderFor(Output& out, const fs::path& output, const AVStream* video,
                                              const AVFormatContext* container) {
    const auto* format = media_formats::videoFormat(lowerExtension(output));
    const AVCodec* codec = encoderFor(format ? format->videoCodec : std::string(), video->codecpar->codec_id);
    if (!codec) {
        throw Error("video encoder");
    }
    AVCodecContext* context = avcodec_alloc_context3(codec);
    AVRational rate = video->avg_frame_rate.num > 0 ? video->avg_frame_rate : video->r_frame_rate;
    if (rate.num <= 0 || rate.den <= 0) {
        rate = AVRational{25, 1};
    }
    rate = av_d2q(av_q2d(rate), 1001);
    context->width = video->codecpar->width;
    context->height = video->codecpar->height;
    AVPixelFormat pixel = av_get_pix_fmt(format && !format->pixelFormat.empty() ? format->pixelFormat.c_str() : "yuv420p");
    const void* formats = nullptr;
    int count = 0;
    if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_PIX_FORMAT, 0, &formats, &count) >= 0 && formats &&
        count > 0) {
        const auto* list = static_cast<const AVPixelFormat*>(formats);
        if (std::find(list, list + count, pixel) == list + count) {
            pixel = list[0];
        }
    }
    context->pix_fmt = pixel;
    context->time_base = av_inv_q(rate);
    context->framerate = rate;
    context->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
    if (out.globalHeader()) {
        context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    AVDictionary* options = nullptr;
    const std::string name = codec->name;
    // معدل بث الأصل نفسه ليبقى الناتج مثله، وإلا جودة ثابتة
    const long long bitrate = streamBitrate(container, video);
    if (name == "libx264" || name == "libx265") {
        av_dict_set(&options, "preset", "veryfast", 0);
    }
    if (bitrate > 0) {
        context->bit_rate = bitrate;
        context->rc_max_rate = bitrate * 3 / 2;
        context->rc_buffer_size = static_cast<int>(std::min<long long>(bitrate * 2, INT_MAX));
    } else if (name == "libx264" || name == "libx265") {
        av_dict_set(&options, "crf", "18", 0);
    } else if (media_formats::crfSupported(name)) {
        av_dict_set(&options, "crf", "30", 0);
    }
    const int opened = avcodec_open2(context, codec, &options);
    av_dict_free(&options);
    if (opened < 0) {
        avcodec_free_context(&context);
        throw Error(avError(opened));
    }
    AVStream* stream = avformat_new_stream(out.get(), nullptr);
    avcodec_parameters_from_context(stream->codecpar, context);
    stream->time_base = context->time_base;
    stream->avg_frame_rate = rate;
    return std::make_unique<VideoEncoder>(out, context, stream);
}

void encodeSegments(VideoEncoder* videoEncoder, AudioEncoder* audioEncoder, const std::vector<Source>& sources,
                    const std::atomic<bool>& cancel, ProgressTotal& progress, const I18n& i18n) {
    for (const auto& source : sources) {
        Input input(source.path, i18n);
        auto [video, audio] = input.streams(i18n);
        if (!videoEncoder) {
            video = nullptr;
        }
        if (!audioEncoder) {
            audio = nullptr;
        }
        const AVStream* main = video ? video : audio;
        const double origin = streamStart(main);
        seekBefore(input.get(), main, origin, source.start, false);
        AVCodecContext* videoDecoder = nullptr;
        AVCodecContext* audioDecoder = nullptr;
        const auto openDecoder = [](const AVStream* stream) {
            const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
            AVCodecContext* context = avcodec_alloc_context3(codec);
            avcodec_parameters_to_context(context, stream->codecpar);
            context->pkt_timebase = stream->time_base;
            avcodec_open2(context, codec, nullptr);
            return context;
        };
        if (video) {
            videoDecoder = openDecoder(video);
        }
        if (audio) {
            audioDecoder = openDecoder(audio);
            audioEncoder->newSource(audioDecoder);
        }
        std::set<int> done;
        const std::size_t wanted = (video ? 1u : 0u) + (audio ? 1u : 0u);
        AVPacket* packet = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        const auto handle = [&](AVCodecContext* decoder, const AVStream* stream, bool isVideo) {
            while (avcodec_receive_frame(decoder, frame) >= 0) {
                const long long stamp = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp
                                                                                       : frame->pts;
                if (stamp == AV_NOPTS_VALUE) {
                    av_frame_unref(frame);
                    continue;
                }
                const double t = stamp * av_q2d(stream->time_base) - origin;
                if (source.end && t >= *source.end) {
                    done.insert(stream->index);
                    av_frame_unref(frame);
                    break;
                }
                if (isVideo) {
                    if (t >= source.start) {
                        videoEncoder->add(frame);
                    }
                } else {
                    audioEncoder->add(frame, t, source.start, source.end);
                }
                progress.report(t - source.start);
                av_frame_unref(frame);
            }
        };
        while (done.size() < wanted && av_read_frame(input.get(), packet) >= 0) {
            checkCancel(cancel);
            if (video && packet->stream_index == video->index && !done.count(video->index)) {
                if (avcodec_send_packet(videoDecoder, packet) >= 0) {
                    handle(videoDecoder, video, true);
                }
            } else if (audio && packet->stream_index == audio->index && !done.count(audio->index)) {
                if (avcodec_send_packet(audioDecoder, packet) >= 0) {
                    handle(audioDecoder, audio, false);
                }
            }
            av_packet_unref(packet);
        }
        if (video && !done.count(video->index)) {
            avcodec_send_packet(videoDecoder, nullptr);
            handle(videoDecoder, video, true);
        }
        if (audio && !done.count(audio->index)) {
            avcodec_send_packet(audioDecoder, nullptr);
            handle(audioDecoder, audio, false);
        }
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&videoDecoder);
        avcodec_free_context(&audioDecoder);
        progress.finishSegment(segmentLength(source, i18n));
    }
    if (videoEncoder) {
        videoEncoder->finish();
    }
    if (audioEncoder) {
        audioEncoder->finish();
    }
}

void copyAll(Input& source, Output& out, const std::map<int, AVStream*>& mapping, double total,
             const std::atomic<bool>& cancel, const Progress& progress) {
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(source.get(), packet) >= 0) {
        checkCancel(cancel);
        const auto found = mapping.find(packet->stream_index);
        if (found == mapping.end() || packet->dts == AV_NOPTS_VALUE || packet->size == 0) {
            av_packet_unref(packet);
            continue;
        }
        const AVStream* in = source->streams[packet->stream_index];
        if (progress && total > 0 && packet->pts != AV_NOPTS_VALUE) {
            progress(std::min(0.99, packet->pts * av_q2d(in->time_base) / total));
        }
        av_packet_rescale_ts(packet, in->time_base, found->second->time_base);
        packet->stream_index = found->second->index;
        packet->pos = -1;
        out.write(packet);
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    if (progress) {
        progress(1.0);
    }
}

}  // namespace

// ===================================================================== الواجهة

double duration(const fs::path& path, const I18n& i18n) {
    Input input(path, i18n);
    const auto [video, audio] = input.streams(i18n);
    const AVStream* main = video ? video : audio;
    if (!video && main->duration > 0) {
        return main->duration * av_q2d(main->time_base);
    }
    if (input->duration > 0) {
        return static_cast<double>(input->duration) / AV_TIME_BASE;
    }
    if (main->duration > 0) {
        return main->duration * av_q2d(main->time_base);
    }
    double end = 0;
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(input.get(), packet) >= 0) {
        if (packet->stream_index == main->index && packet->pts != AV_NOPTS_VALUE) {
            end = std::max(end, (packet->pts + packet->duration) * av_q2d(main->time_base));
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    return end - streamStart(main);
}

bool hasVideo(const fs::path& path, const I18n& i18n) {
    Input input(path, i18n);
    return input.streams(i18n).first != nullptr;
}

double keyframeBefore(const fs::path& path, double seconds, const I18n& i18n) {
    Input input(path, i18n);
    AVStream* video = input.streams(i18n).first;
    if (!video || seconds <= 0) {
        return std::max(0.0, seconds);
    }
    const double origin = streamStart(video);
    const double tb = av_q2d(video->time_base);
    for (const double attempt : {seconds, 0.0}) {
        if (attempt > 0) {
            seekBefore(input.get(), video, origin, attempt, false);
        } else {
            av_seek_frame(input.get(), -1, 0, AVSEEK_FLAG_BACKWARD);
        }
        std::optional<double> best;
        AVPacket* packet = av_packet_alloc();
        while (av_read_frame(input.get(), packet) >= 0) {
            if (packet->stream_index == video->index && packet->pts != AV_NOPTS_VALUE) {
                const double t = packet->pts * tb - origin;
                if (t > seconds + 0.001) {
                    av_packet_unref(packet);
                    break;
                }
                if (packet->flags & AV_PKT_FLAG_KEY) {
                    best = t;
                }
            }
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
        if (best) {
            return std::max(0.0, *best);
        }
    }
    return 0.0;
}

void write(const std::vector<Source>& sources, const fs::path& output, const std::atomic<bool>& cancel,
           const Progress& progress, const I18n& i18n, bool precise, bool merging) {
    if (sources.empty()) {
        throw Error(i18n.t("editor_err_nothing"));
    }
    std::set<std::string> distinct;
    bool anyVideo = false;
    bool allVideo = true;
    std::set<fs::path> seen;
    for (const auto& source : sources) {
        if (!seen.insert(source.path).second) {
            continue;
        }
        bool video = false;
        distinct.insert(signature(source.path, i18n, &video));
        anyVideo = anyVideo || video;
        allVideo = allVideo && video;
    }
    if (distinct.size() > 1 && anyVideo) {
        throw Error(i18n.t(allVideo ? "editor_err_video_mismatch" : "editor_err_mixed_video_audio"));
    }
    const bool reencode = (precise && anyVideo && !merging) || distinct.size() > 1;
    double total = 0;
    for (const auto& source : sources) {
        total += segmentLength(source, i18n);
    }
    ProgressTotal progressTotal(progress, total);
    bool finished = false;
    try {
        Input templ(sources.front().path, i18n);
        const auto [video, audio] = templ.streams(i18n);
        std::error_code error;
        fs::create_directories(output.parent_path(), error);
        Output out(output, outputFormat(output, templ.get()), i18n);
        if (reencode) {
            auto videoEncoder = video ? videoEncoderFor(out, output, video, templ.get()) : nullptr;
            auto audioEncoder = audio ? audioEncoderFor(out, output, audio, video != nullptr, templ.get()) : nullptr;
            out.begin(i18n);
            encodeSegments(videoEncoder.get(), audioEncoder.get(), sources, cancel, progressTotal, i18n);
            out.close();
        } else {
            AVStream* outVideo = video ? out.copyOf(video) : nullptr;
            AVStream* outAudio = audio ? out.copyOf(audio) : nullptr;
            // المسارات الإضافية (صوت آخر وترجمات) لو كل الملفات بالمسارات نفسها
            std::map<int, AVStream*> extras;
            bool sameLayout = true;
            const std::string layout = streamLayout(templ.get());
            for (const auto& path : seen) {
                if (path != sources.front().path) {
                    Input other(path, i18n);
                    sameLayout = sameLayout && streamLayout(other.get()) == layout;
                }
            }
            if (sameLayout) {
                for (unsigned i = 0; i < templ->nb_streams; ++i) {
                    AVStream* stream = templ->streams[i];
                    const auto type = stream->codecpar->codec_type;
                    if (stream == video || stream == audio || (type != AVMEDIA_TYPE_AUDIO && type != AVMEDIA_TYPE_SUBTITLE)) {
                        continue;
                    }
                    if (avformat_query_codec(out->oformat, stream->codecpar->codec_id, FF_COMPLIANCE_NORMAL) == 1) {
                        extras[static_cast<int>(i)] = out.copyOf(stream);
                    }
                }
            }
            out.begin(i18n);
            const double copied = copySegments(out, outVideo, outAudio, sources, extras, cancel, progressTotal, i18n);
            out.close();
            if (!video && audio && audio->codecpar->codec_id == AV_CODEC_ID_FLAC) {
                fixFlacHeader(output, copied, audio->codecpar->sample_rate);
            }
        }
        finished = true;
        if (progress) {
            progress(1.0);
        }
    } catch (const Cancelled&) {
        cleanup(output);
        throw;
    } catch (const Error&) {
        cleanup(output);
        throw;
    } catch (const std::exception& unexpected) {
        logging::warning(std::string("فشل حفظ المقاطع: ") + unexpected.what());
        cleanup(output);
        throw Error(i18n.format("editor_err_unexpected", {{"error", unexpected.what()}}));
    }
    (void)finished;
}

double splitFile(const fs::path& path, double at, const fs::path& first, const fs::path& second,
                 const std::atomic<bool>& cancel, const Progress& progress, const I18n& i18n, bool precise) {
    const double total = duration(path, i18n);
    if (!(at > 0 && at < total)) {
        throw Error(i18n.t("editor_err_split_point"));
    }
    double point = at;
    if (!precise && hasVideo(path, i18n)) {
        point = keyframeBefore(path, at, i18n);
        if (point <= 0) {
            throw Error(i18n.t("editor_err_no_keyframe"));
        }
    }
    write({{path, 0.0, point}}, first, cancel,
          [&](double fraction) {
              if (progress) {
                  progress(fraction * point / total);
              }
          },
          i18n, precise);
    try {
        write({{path, point, std::nullopt}}, second, cancel,
              [&](double fraction) {
                  if (progress) {
                      progress((point + fraction * (total - point)) / total);
                  }
              },
              i18n, precise);
    } catch (...) {
        cleanup(first);
        throw;
    }
    return point;
}

std::vector<double> splitIntoParts(const fs::path& path, const std::vector<double>& points,
                                   const std::vector<fs::path>& outputs, const std::atomic<bool>& cancel,
                                   const Progress& progress, const I18n& i18n, bool precise) {
    const double total = duration(path, i18n);
    std::vector<double> wanted;
    for (const double point : points) {
        if (point > 0 && point < total) {
            wanted.push_back(point);
        }
    }
    std::sort(wanted.begin(), wanted.end());
    if (!precise && hasVideo(path, i18n)) {
        for (auto& point : wanted) {
            point = keyframeBefore(path, point, i18n);
        }
    }
    std::vector<double> actual;
    for (const double point : wanted) {
        if (point > 0 && (actual.empty() || point - actual.back() >= 0.5)) {
            actual.push_back(point);
        }
    }
    std::vector<std::optional<double>> bounds{0.0};
    for (const double point : actual) {
        bounds.emplace_back(point);
    }
    bounds.emplace_back(std::nullopt);
    std::vector<fs::path> written;
    try {
        for (std::size_t index = 0; index + 1 < bounds.size(); ++index) {
            const double start = *bounds[index];
            const double end = bounds[index + 1] ? *bounds[index + 1] : total;
            write({{path, start, bounds[index + 1]}}, outputs.at(index), cancel,
                  [&](double fraction) {
                      if (progress) {
                          progress((start + fraction * (end - start)) / total);
                      }
                  },
                  i18n, precise);
            written.push_back(outputs[index]);
        }
    } catch (...) {
        for (const auto& done : written) {
            cleanup(done);
        }
        throw;
    }
    return actual;
}

void extractSegments(const fs::path& path, const std::vector<std::pair<double, double>>& segments,
                     const fs::path& output, const std::atomic<bool>& cancel, const Progress& progress,
                     const I18n& i18n, bool precise) {
    const double total = duration(path, i18n);
    std::vector<Source> cleaned;
    for (const auto& [start, end] : segments) {
        const double from = std::max(0.0, start);
        const double to = std::min(end, total);
        if (to <= from) {
            throw Error(i18n.t("editor_err_segment"));
        }
        cleaned.push_back({path, from, to});
    }
    write(cleaned, output, cancel, progress, i18n, precise);
}

void mergeFiles(const std::vector<fs::path>& paths, const fs::path& output, const std::atomic<bool>& cancel,
                const Progress& progress, const I18n& i18n) {
    if (paths.size() < 2) {
        throw Error(i18n.t("editor_err_merge_count"));
    }
    std::vector<Source> sources;
    for (const auto& path : paths) {
        sources.push_back({path, 0.0, std::nullopt});
    }
    write(sources, output, cancel, progress, i18n, false, true);
}

std::vector<Chapter> readChapters(const fs::path& path) {
    std::vector<Chapter> result;
    AVFormatContext* context = nullptr;
    if (avformat_open_input(&context, paths::pathToUtf8(path).c_str(), nullptr, nullptr) < 0) {
        return result;
    }
    for (unsigned i = 0; i < context->nb_chapters; ++i) {
        const AVChapter* chapter = context->chapters[i];
        Chapter item;
        item.start = std::max(0.0, chapter->start * av_q2d(chapter->time_base));
        item.end = std::max(item.start, chapter->end * av_q2d(chapter->time_base));
        if (const AVDictionaryEntry* title = av_dict_get(chapter->metadata, "title", nullptr, 0)) {
            item.title = title->value;
            item.title.erase(0, item.title.find_first_not_of(" 	"));
            item.title.erase(item.title.find_last_not_of(" 	") + 1);
        }
        result.push_back(item);
    }
    avformat_close_input(&context);
    std::stable_sort(result.begin(), result.end(), [](const Chapter& a, const Chapter& b) { return a.start < b.start; });
    if (result.size() < 2) {
        result.clear();
    }
    return result;
}

std::vector<fs::path> chapterOutputs(const fs::path& base, const std::string& extension,
                                     const std::vector<Chapter>& chapters) {
    const int width = std::max<int>(2, static_cast<int>(std::to_string(chapters.size()).size()));
    std::vector<fs::path> names;
    const std::string stem = paths::pathToUtf8(base.filename());
    for (std::size_t index = 0; index < chapters.size(); ++index) {
        // الحروف الممنوعة في أسماء الملفات تصير مسافة (safe_name)
        std::string title;
        bool gap = false;
        for (const char c : chapters[index].title) {
            if (std::string("\\/:*?\"<>|").find(c) != std::string::npos) {
                gap = true;
                continue;
            }
            if (gap) {
                title.push_back(' ');
                gap = false;
            }
            title.push_back(c);
        }
        title.erase(0, title.find_first_not_of(' '));
        title.erase(title.find_last_not_of(' ') + 1);
        std::string number = std::to_string(index + 1);
        number.insert(0, static_cast<std::size_t>(std::max(0, width - static_cast<int>(number.size()))), '0');
        std::string label = title.empty() ? number : number + " " + title;
        names.push_back(base.parent_path() / paths::pathFromUtf8(stem + " - " + label + extension));
    }
    return names;
}

std::vector<double> splitByChapters(const fs::path& path, const std::vector<Chapter>& chapters,
                                    const std::vector<fs::path>& outputs, const std::atomic<bool>& cancel,
                                    const Progress& progress, const I18n& i18n, bool precise) {
    if (chapters.size() < 2) {
        throw Error(i18n.t("editor_err_no_chapters"));
    }
    std::vector<double> points;
    for (std::size_t i = 1; i < chapters.size(); ++i) {
        points.push_back(chapters[i].start);
    }
    return splitIntoParts(path, points, outputs, cancel, progress, i18n, precise);
}

bool supportsChapters(const fs::path& path) {
    static const std::set<std::string> extensions = {".mp3", ".m4a", ".m4b", ".mp4", ".mov", ".mkv", ".mka"};
    return extensions.count(lowerExtension(path)) > 0;
}

std::vector<double> equalPoints(double total, double part) {
    std::vector<double> points;
    for (double position = part; position < total - part / 4; position += part) {
        points.push_back(position);
    }
    return points;
}

std::vector<double> silencePoints(const std::vector<std::pair<double, double>>& silences) {
    std::vector<double> points;
    for (const auto& [start, end] : silences) {
        points.push_back((start + end) / 2);
    }
    return points;
}

std::vector<double> pointsNearSilence(double total, const std::vector<std::pair<double, double>>& silences,
                                      double part) {
    // كل نقطة قص عند أقرب سكوت لموضعها في حدود ربع الجزء
    const auto middles = silencePoints(silences);
    std::vector<double> points;
    double previous = 0;
    double target = part;
    while (target < total - part / 4) {
        const double window = part / 4;
        std::optional<double> best;
        for (const double middle : middles) {
            if (std::abs(middle - target) <= window && middle > previous + part / 2 &&
                (!best || std::abs(middle - target) < std::abs(*best - target))) {
                best = middle;
            }
        }
        const double point = best ? *best : target;
        points.push_back(point);
        previous = point;
        target = point + part;
    }
    return points;
}

std::vector<std::pair<double, double>> keepSegments(double total, const std::vector<std::pair<double, double>>& silences,
                                                    double padding) {
    std::vector<std::pair<double, double>> segments;
    double position = 0;
    for (const auto& [start, end] : silences) {
        const double cutStart = start + padding;
        const double cutEnd = end - padding;
        if (cutEnd <= cutStart) {
            continue;
        }
        if (cutStart > position) {
            segments.emplace_back(position, cutStart);
        }
        position = cutEnd;
    }
    if (position < total) {
        segments.emplace_back(position, total);
    }
    std::vector<std::pair<double, double>> merged;
    for (const auto& [start, end] : segments) {
        if (!merged.empty() && start <= merged.back().second) {
            merged.back().second = std::max(end, merged.back().second);
        } else if (end - start > 0.01) {
            merged.emplace_back(start, end);
        }
    }
    return merged;
}

std::pair<double, double> removeSilence(const fs::path& path, const fs::path& output, std::optional<double> threshold,
                                        double minSilence, double padding, const std::atomic<bool>& cancel,
                                        const Progress& progress, const I18n& i18n, bool precise) {
    const double total = duration(path, i18n);
    const auto silences = analysis::findSilencesWith(path, threshold, minSilence, 6.0, cancel, {}, [&](double fraction) {
        if (progress) {
            progress(fraction * 0.3);
        }
    });
    checkCancel(cancel);
    const auto segments = keepSegments(total, silences, padding);
    double kept = 0;
    for (const auto& [start, end] : segments) {
        kept += end - start;
    }
    if (silences.empty() || total - kept < 0.1) {
        throw Error(i18n.t("editor_err_no_silence"));
    }
    if (segments.empty()) {
        throw Error(i18n.t("editor_err_all_silence"));
    }
    extractSegments(path, segments, output, cancel,
                    [&](double fraction) {
                        if (progress) {
                            progress(0.3 + fraction * 0.7);
                        }
                    },
                    i18n, precise);
    return {total, kept};
}

void cutOut(const fs::path& path, double start, double end, const fs::path& output, const std::atomic<bool>& cancel,
            const Progress& progress, const I18n& i18n, bool precise) {
    const double total = duration(path, i18n);
    if (end <= start) {
        throw Error(i18n.t("editor_err_order"));
    }
    end = std::min(end, total);
    std::vector<std::pair<double, double>> segments;
    if (start > 0.05) {
        segments.emplace_back(0.0, start);
    }
    if (end < total - 0.05) {
        segments.emplace_back(end, total);
    }
    if (segments.empty()) {
        throw Error(i18n.t("editor_err_cut_all"));
    }
    extractSegments(path, segments, output, cancel, progress, i18n, precise);
}

int writeChapters(const fs::path& path, std::vector<std::pair<double, std::string>> marks, const fs::path& output,
                  const std::atomic<bool>& cancel, const Progress& progress, const I18n& i18n) {
    const double total = duration(path, i18n);
    marks.erase(std::remove_if(marks.begin(), marks.end(),
                               [&](const auto& mark) { return mark.first < 0 || mark.first >= total; }),
                marks.end());
    std::sort(marks.begin(), marks.end());
    if (marks.empty()) {
        throw Error(i18n.t("editor_err_no_bookmarks"));
    }
    if (marks.front().first > 0.5) {
        marks.insert(marks.begin(), {0.0, std::string()});
    }
    try {
        Input source(path, i18n);
        const auto [video, audio] = source.streams(i18n);
        Output out(output, outputFormat(output, source.get()), i18n);
        std::map<int, AVStream*> mapping;
        for (AVStream* stream : {video, audio}) {
            if (stream) {
                mapping[stream->index] = out.copyOf(stream);
            }
        }
        for (std::size_t index = 0; index < marks.size(); ++index) {
            const double start = marks[index].first;
            const double end = index + 1 < marks.size() ? marks[index + 1].first : total;
            auto* chapter = static_cast<AVChapter*>(av_mallocz(sizeof(AVChapter)));
            chapter->id = static_cast<long long>(index + 1);
            chapter->time_base = AVRational{1, 1000};
            chapter->start = static_cast<long long>(start * 1000);
            chapter->end = static_cast<long long>(end * 1000);
            const std::string title = marks[index].second.empty()
                                          ? i18n.format("chapter_default_title", {{"number", std::to_string(index + 1)}})
                                          : marks[index].second;
            av_dict_set(&chapter->metadata, "title", title.c_str(), 0);
            auto** grown = static_cast<AVChapter**>(
                av_realloc_array(out->chapters, out->nb_chapters + 1, sizeof(AVChapter*)));
            if (!grown) {
                av_dict_free(&chapter->metadata);
                av_free(chapter);
                throw Error("chapters");
            }
            out->chapters = grown;
            out->chapters[out->nb_chapters++] = chapter;
        }
        out.begin(i18n);
        copyAll(source, out, mapping, total, cancel, progress);
        out.close();
    } catch (const Cancelled&) {
        cleanup(output);
        throw;
    } catch (const Error&) {
        cleanup(output);
        throw;
    } catch (const std::exception& error) {
        cleanup(output);
        throw Error(i18n.format("editor_err_write", {{"error", error.what()}}));
    }
    return static_cast<int>(marks.size());
}

fs::path extractAudio(const fs::path& path, const fs::path& outputBase, const std::atomic<bool>& cancel,
                      const Progress& progress, const I18n& i18n) {
    Input probe(path, i18n);
    const AVStream* audio = probe.streams(i18n).second;
    if (!audio) {
        throw Error(i18n.t("editor_err_no_audio"));
    }
    const double total = duration(path, i18n);
    static const std::map<std::string, std::vector<std::pair<std::string, std::string>>> containers = {
        {"aac", {{"ipod", ".m4a"}, {"adts", ".aac"}}}, {"mp3", {{"mp3", ".mp3"}}},
        {"opus", {{"ogg", ".opus"}}},                 {"vorbis", {{"ogg", ".ogg"}}},
        {"flac", {{"flac", ".flac"}}},                {"ac3", {{"ac3", ".ac3"}}},
        {"eac3", {{"eac3", ".eac3"}}},                {"alac", {{"ipod", ".m4a"}}}};
    const std::string codec = avcodec_get_name(audio->codecpar->codec_id);
    const auto found = containers.find(codec);
    const std::vector<std::pair<std::string, std::string>> candidates =
        found != containers.end() ? found->second : std::vector<std::pair<std::string, std::string>>{{"matroska", ".mka"}};
    std::string lastError;
    for (const auto& [format, ext] : candidates) {
        fs::path output = outputBase;
        output += paths::pathFromUtf8(ext);
        try {
            Input source(path, i18n);
            Output out(output, format, i18n);
            std::map<int, AVStream*> mapping{{audio->index, out.copyOf(source->streams[audio->index])}};
            out.begin(i18n);
            copyAll(source, out, mapping, total, cancel, progress);
            out.close();
            return output;
        } catch (const Cancelled&) {
            cleanup(output);
            throw;
        } catch (const std::exception& error) {
            lastError = error.what();
            cleanup(output);
        }
    }
    throw Error(i18n.format("editor_err_write", {{"error", lastError}}));
}

namespace {

// التحسين على الملف كله، أو على مقطع منه (range) للعينة: صوتًا فقط بلا فيديو.
void enhanceRange(const fs::path& path, const fs::path& output, const EnhanceOptions& options,
                  std::optional<std::pair<double, double>> range, const std::atomic<bool>& cancel,
                  const Progress& progress, const I18n& i18n) {
    if (!options.hasWork()) {
        throw Error(i18n.t("editor_err_nothing_to_enhance"));
    }
    const double total = duration(path, i18n);
    // السلسلة بالترتيب لما اختاره المستخدم، ومحدد في آخرها بعد أي تعلية
    std::vector<std::pair<std::string, std::string>> filters;
    // طبقة الصوت أولًا: تغيير معدل العينة يرفع الصوت أو يخفضه ويسرّعه أو يبطئه،
    // ثم يُعاد المعدل، وatempo يعيد السرعة كما كانت
    std::optional<double> pitchFactor;
    if (options.pitchSemitones) {
        pitchFactor = std::pow(2.0, options.pitchSemitones / 12.0);
    }
    if (options.clean == "clean" || options.clean == "denoise") {
        filters.push_back({"highpass", "f=80:poles=2"});
        filters.push_back({"highpass", "f=80:poles=2"});
    }
    if (options.clean == "denoise") {
        filters.push_back({"afftdn", "nr=12:nf=-50:tn=1"});
    }
    if (options.level) {
        filters.push_back({"dynaudnorm", "f=250:g=15:p=0.9:m=15"});
    }
    if (options.normalize) {
        filters.push_back({"loudnorm", "I=-16:TP=-1.5:LRA=11"});
    }
    if (options.gainDb) {
        filters.push_back({"volume", "volume=" + std::to_string(options.gainDb) + "dB"});
    }
    if (options.fadeIn > 0) {
        filters.push_back({"afade", "t=in:st=0:d=" + std::to_string(options.fadeIn)});
    }
    if (options.fadeOut > 0 && total > 0) {
        const double fade = std::min(options.fadeOut, total);
        filters.push_back({"afade", "t=out:st=" + std::to_string(std::max(0.0, total - fade)) + ":d=" + std::to_string(fade)});
    }
    if (options.gainDb > 0 || options.level || options.normalize) {
        filters.push_back({"alimiter", "limit=0.97:level=false"});
    }
    try {
        Input source(path, i18n);
        const auto [video, audio] = source.streams(i18n);
        if (!audio) {
            throw Error(i18n.t("editor_err_no_audio"));
        }
        const int channels = audio->codecpar->ch_layout.nb_channels == 1 ? 1 : 2;
        const int rate = audio->codecpar->sample_rate;
        if (pitchFactor) {
            char text[64] = {};
            std::snprintf(text, sizeof(text), "%.6f", 1.0 / *pitchFactor);
            filters.insert(filters.begin(), {{"asetrate", std::to_string(static_cast<long long>(std::llround(rate * *pitchFactor)))},
                                             {"aresample", std::to_string(rate)},
                                             {"atempo", text}});
        }
        dsp::FilterChain chain(rate, channels, filters);
        // العينة صوت فقط: لا فيديو فيها
        const AVStream* keepVideo = range ? nullptr : video;
        Output out(output, range ? std::string("wav") : outputFormat(output, source.get()), i18n);
        AVStream* outVideo = keepVideo ? out.copyOf(keepVideo) : nullptr;
        auto encoder = audioEncoderFor(out, output, audio, keepVideo != nullptr, source.get());
        out.begin(i18n);
        encoder->prepareInterleaved(rate, channels);
        const AVCodec* codec = avcodec_find_decoder(audio->codecpar->codec_id);
        AVCodecContext* decoder = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(decoder, audio->codecpar);
        decoder->pkt_timebase = audio->time_base;
        avcodec_open2(decoder, codec, nullptr);
        SwrContext* toFloat = nullptr;
        AVChannelLayout layout{};
        av_channel_layout_default(&layout, channels);
        swr_alloc_set_opts2(&toFloat, &layout, AV_SAMPLE_FMT_FLT, rate, &decoder->ch_layout, decoder->sample_fmt,
                            decoder->sample_rate, 0, nullptr);
        swr_init(toFloat);
        av_channel_layout_uninit(&layout);
        const auto emit = [&](const dsp::Block& block) { encoder->addInterleaved(block.data, channels); };
        const auto convert = [&](AVFrame* frame) {
            const int capacity = swr_get_out_samples(toFloat, frame ? frame->nb_samples : 0) + 64;
            dsp::Block block{std::vector<float>(static_cast<std::size_t>(capacity) * channels), channels};
            uint8_t* plane = reinterpret_cast<uint8_t*>(block.data.data());
            const int produced = swr_convert(toFloat, &plane, capacity,
                                             frame ? const_cast<const uint8_t**>(frame->extended_data) : nullptr,
                                             frame ? frame->nb_samples : 0);
            if (produced > 0) {
                block.data.resize(static_cast<std::size_t>(produced) * channels);
                emit(chain.push(block));
            }
        };
        long long videoOrigin = AV_NOPTS_VALUE;
        AVPacket* packet = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        const double origin = streamStart(audio);
        if (range && range->first > 0) {
            seekBefore(source.get(), audio, origin, range->first, true);
        }
        bool rangeDone = false;
        // في العينة: ما قبل البداية يُتخطى وما بعد النهاية يوقف القراءة
        const auto inRange = [&](AVFrame* decoded) {
            if (!range || decoded->best_effort_timestamp == AV_NOPTS_VALUE) {
                return true;
            }
            const double t = decoded->best_effort_timestamp * av_q2d(audio->time_base) - origin;
            if (t >= range->second) {
                rangeDone = true;
                return false;
            }
            return t + static_cast<double>(decoded->nb_samples) / decoded->sample_rate > range->first;
        };
        while (!rangeDone && av_read_frame(source.get(), packet) >= 0) {
            checkCancel(cancel);
            if (keepVideo && packet->stream_index == video->index) {
                if (packet->dts != AV_NOPTS_VALUE) {
                    if (videoOrigin == AV_NOPTS_VALUE) {
                        videoOrigin = packet->dts;
                    }
                    packet->dts -= videoOrigin;
                    if (packet->pts != AV_NOPTS_VALUE) {
                        packet->pts -= videoOrigin;
                    }
                    av_packet_rescale_ts(packet, video->time_base, outVideo->time_base);
                    packet->stream_index = outVideo->index;
                    packet->pos = -1;
                    out.write(packet);
                }
            } else if (packet->stream_index == audio->index && avcodec_send_packet(decoder, packet) >= 0) {
                while (avcodec_receive_frame(decoder, frame) >= 0) {
                    if (!inRange(frame)) {
                        av_frame_unref(frame);
                        continue;
                    }
                    convert(frame);
                    if (progress && total > 0 && frame->best_effort_timestamp != AV_NOPTS_VALUE) {
                        progress(std::min(0.99, frame->best_effort_timestamp * av_q2d(audio->time_base) / total));
                    }
                    av_frame_unref(frame);
                }
            }
            av_packet_unref(packet);
        }
        avcodec_send_packet(decoder, nullptr);
        while (avcodec_receive_frame(decoder, frame) >= 0) {
            if (inRange(frame)) {
                convert(frame);
            }
            av_frame_unref(frame);
        }
        convert(nullptr);
        emit(chain.flush());
        encoder->finish();
        av_frame_free(&frame);
        av_packet_free(&packet);
        swr_free(&toFloat);
        avcodec_free_context(&decoder);
        out.close();
    } catch (const Cancelled&) {
        cleanup(output);
        throw;
    } catch (const Error&) {
        cleanup(output);
        throw;
    } catch (const std::exception& error) {
        cleanup(output);
        throw Error(i18n.format("editor_err_enhance", {{"error", error.what()}}));
    }
    if (progress) {
        progress(1.0);
    }
}

}  // namespace

void enhanceFile(const fs::path& path, const fs::path& output, const EnhanceOptions& options,
                 const std::atomic<bool>& cancel, const Progress& progress, const I18n& i18n) {
    enhanceRange(path, output, options, std::nullopt, cancel, progress, i18n);
}

void enhancePreview(const fs::path& path, double start, double seconds, const fs::path& output,
                    const EnhanceOptions& options, const std::atomic<bool>& cancel, const I18n& i18n) {
    EnhanceOptions sample = options;
    sample.fadeOut = 0;  // الخفوت في آخر الملف لا في العينة
    if (start > 0.5) {
        sample.fadeIn = 0;
    }
    if (!sample.hasWork()) {
        sample.fadeIn = 0.001;  // لا تغيير يُسمع في العينة (خفوت النهاية وحده): المقطع كما هو
    }
    const double total = duration(path, i18n);
    const double from = std::clamp(start, 0.0, std::max(0.0, total - 1.0));
    const double to = std::min(total, from + seconds);
    enhanceRange(path, output, sample, std::make_pair(from, to), cancel, {}, i18n);
}

// ===================================================================== البيانات والغلاف

const std::vector<std::string>& tagFields() {
    static const std::vector<std::string> fields = {"title", "artist", "album", "album_artist",
                                                    "date",  "genre",  "track", "comment"};
    return fields;
}

bool supportsCover(const fs::path& path) {
    static const std::set<std::string> extensions = {".mp3", ".flac", ".mp4", ".m4a", ".m4b", ".m4v", ".mov"};
    return extensions.count(lowerExtension(path)) > 0;
}

namespace {
AVStream* coverStream(AVFormatContext* context) {
    for (unsigned i = 0; i < context->nb_streams; ++i) {
        AVStream* stream = context->streams[i];
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && (stream->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
            return stream;
        }
    }
    return nullptr;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}
}  // namespace

Tags readTags(const fs::path& path, const I18n& i18n) {
    Tags tags;
    try {
        Input input(path, i18n);
        std::map<std::string, std::string> merged;
        const auto take = [&](AVDictionary* dictionary) {
            const AVDictionaryEntry* entry = nullptr;
            while ((entry = av_dict_iterate(dictionary, entry))) {
                merged.emplace(lower(entry->key), entry->value);
            }
        };
        for (unsigned i = 0; i < input->nb_streams; ++i) {
            if (input->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                take(input->streams[i]->metadata);
                break;
            }
        }
        take(input->metadata);
        for (const auto& field : tagFields()) {
            const auto found = merged.find(field);
            tags.values[field] = found == merged.end() ? std::string() : found->second;
        }
        tags.hasCover = coverStream(input.get()) != nullptr;
    } catch (const std::exception& error) {
        throw Error(i18n.format("tags_err_read", {{"error", error.what()}}));
    }
    return tags;
}

void saveCover(const fs::path& path, const fs::path& image, const I18n& i18n) {
    Input input(path, i18n);
    AVStream* stream = coverStream(input.get());
    if (!stream) {
        throw Error(i18n.t("tags_err_no_cover"));
    }
    if (stream->attached_pic.size > 0) {
        std::ofstream out(image, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(stream->attached_pic.data), stream->attached_pic.size);
        return;
    }
    throw Error(i18n.t("tags_err_no_cover"));
}

void writeTags(const fs::path& path, const std::map<std::string, std::string>& tags, const std::string& cover,
               const std::atomic<bool>& cancel, const I18n& i18n) {
    // نسخة كاملة بالبيانات الجديدة في ملف مؤقت بجانب الأصل، ولا تحل محله إلا بعد النجاح
    const std::string ext = lowerExtension(path);
    const bool newCover = cover != "keep" && cover != "remove";
    if (newCover && !supportsCover(path)) {
        throw Error(i18n.t("tags_err_cover_format"));
    }
    static const std::set<std::string> mp4Family = {".mp4", ".m4a", ".m4b", ".m4v", ".mov"};
    const fs::path temp = path.parent_path() / (L"." + path.filename().wstring() + L".tags" + path.extension().wstring());
    try {
        {
            Input source(path, i18n);
            AVStream* oldCover = coverStream(source.get());
            const bool keepOld = cover == "keep" && oldCover && supportsCover(path);
            std::string format = source->iformat && source->iformat->name ? source->iformat->name : "";
            format = format.substr(0, format.find(','));
            if (mp4Family.count(ext)) {
                format = newCover || keepOld ? "mp4" : (ext == ".m4a" || ext == ".m4b" ? "ipod" : "mp4");
            }
            Output out(temp, format, i18n);
            av_dict_copy(&out->metadata, source->metadata, 0);
            for (const auto& field : tagFields()) {
                const auto found = tags.find(field);
                std::string value = found == tags.end() ? std::string() : found->second;
                value.erase(0, value.find_first_not_of(" \t"));
                av_dict_set(&out->metadata, field.c_str(), value.empty() ? nullptr : value.c_str(), 0);
            }
            std::map<int, AVStream*> mapping;
            for (unsigned i = 0; i < source->nb_streams; ++i) {
                AVStream* stream = source->streams[i];
                if (stream == oldCover && !keepOld) {
                    continue;
                }
                const auto type = stream->codecpar->codec_type;
                if (type != AVMEDIA_TYPE_AUDIO && type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_SUBTITLE) {
                    continue;
                }
                AVStream* copy = out.copyOf(stream);
                if (type == AVMEDIA_TYPE_AUDIO) {
                    // OGG وOpus يحفظان البيانات داخل مسار الصوت
                    for (const auto& field : tagFields()) {
                        if (av_dict_get(copy->metadata, field.c_str(), nullptr, 0) || format == "ogg") {
                            const AVDictionaryEntry* value = av_dict_get(out->metadata, field.c_str(), nullptr, 0);
                            av_dict_set(&copy->metadata, field.c_str(), value ? value->value : nullptr, 0);
                        }
                    }
                }
                if (stream == oldCover) {
                    copy->disposition = AV_DISPOSITION_ATTACHED_PIC;
                }
                mapping[static_cast<int>(i)] = copy;
            }
            std::unique_ptr<Input> image;
            AVStream* coverOut = nullptr;
            AVStream* picture = nullptr;
            if (newCover) {
                image = std::make_unique<Input>(paths::pathFromUtf8(cover), i18n);
                for (unsigned i = 0; i < (*image)->nb_streams; ++i) {
                    if ((*image)->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                        picture = (*image)->streams[i];
                        break;
                    }
                }
                if (!picture) {
                    throw Error(i18n.t("tags_err_image"));
                }
                // FFmpeg المبني بلا zlib لا يفك PNG فلا يعرف أبعادها: تُقرأ من رأس الملف
                if (picture->codecpar->width <= 0 && picture->codecpar->codec_id == AV_CODEC_ID_PNG) {
                    std::ifstream file(paths::pathFromUtf8(cover), std::ios::binary);
                    unsigned char head[24] = {};
                    file.read(reinterpret_cast<char*>(head), 24);
                    if (file.gcount() == 24) {
                        picture->codecpar->width = (head[16] << 24) | (head[17] << 16) | (head[18] << 8) | head[19];
                        picture->codecpar->height = (head[20] << 24) | (head[21] << 16) | (head[22] << 8) | head[23];
                    }
                }
                coverOut = out.copyOf(picture);
                coverOut->disposition = AV_DISPOSITION_ATTACHED_PIC;
            }
            out.begin(i18n);
            AVPacket* packet = av_packet_alloc();
            while (av_read_frame(source.get(), packet) >= 0) {
                checkCancel(cancel);
                const auto found = mapping.find(packet->stream_index);
                AVStream* in = source->streams[packet->stream_index];
                const bool isCover = in == oldCover;
                if (found == mapping.end() || (packet->pts == AV_NOPTS_VALUE && packet->dts == AV_NOPTS_VALUE && !isCover) ||
                    (isCover && packet->size == 0)) {
                    av_packet_unref(packet);
                    continue;
                }
                av_packet_rescale_ts(packet, in->time_base, found->second->time_base);
                packet->stream_index = found->second->index;
                packet->pos = -1;
                out.write(packet);
                av_packet_unref(packet);
            }
            if (coverOut) {
                while (av_read_frame(image->get(), packet) >= 0) {
                    if (packet->stream_index == picture->index && packet->size > 0) {
                        packet->stream_index = coverOut->index;
                        packet->pts = packet->dts = 0;
                        out.write(packet);
                        av_packet_unref(packet);
                        break;
                    }
                    av_packet_unref(packet);
                }
            }
            av_packet_free(&packet);
            out.close();
        }
        if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            throw Error(i18n.t("tags_err_in_use"));
        }
    } catch (const Cancelled&) {
        cleanup(temp);
        throw;
    } catch (const Error&) {
        cleanup(temp);
        throw;
    } catch (const std::exception& error) {
        cleanup(temp);
        throw Error(i18n.format("tags_err_write", {{"error", error.what()}}));
    }
}

}  // namespace ump::editor
