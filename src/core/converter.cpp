#include "core/converter.h"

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
#include <cmath>
#include <map>
#include <set>

#include "app/logging.h"
#include "app/paths.h"
#include "core/media_formats.h"

namespace ump::converter {
namespace {

namespace fs = std::filesystem;

std::string avError(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof(text));
    return text;
}

struct InputCloser {
    void operator()(AVFormatContext* context) const {
        if (context) {
            avformat_close_input(&context);
        }
    }
};
using Input = std::unique_ptr<AVFormatContext, InputCloser>;

struct CodecCloser {
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
};
using Codec = std::unique_ptr<AVCodecContext, CodecCloser>;

Input openInput(const fs::path& path) {
    AVFormatContext* raw = nullptr;
    const std::string utf8 = paths::pathToUtf8(path);
    const int result = avformat_open_input(&raw, utf8.c_str(), nullptr, nullptr);
    if (result < 0) {
        throw Error(avError(result));
    }
    Input input(raw);
    avformat_find_stream_info(raw, nullptr);
    return input;
}

double durationOf(const AVFormatContext* context) {
    if (context->duration > 0) {
        return static_cast<double>(context->duration) / AV_TIME_BASE;
    }
    double longest = 0;
    for (unsigned i = 0; i < context->nb_streams; ++i) {
        const AVStream* stream = context->streams[i];
        if (stream->duration > 0) {
            longest = std::max(longest, stream->duration * av_q2d(stream->time_base));
        }
    }
    return longest;
}

// المرمّز بالاسم، أو أقرب بديل موجود في هذه النسخة من FFmpeg.
const AVCodec* findEncoder(const std::string& name) {
    static const std::map<std::string, std::vector<std::string>> fallbacks = {
        {"libx264", {"h264_mf", "mpeg4"}},       {"libx265", {"libx264", "hevc_mf", "mpeg4"}},
        {"libvpx-vp9", {"libvpx"}},              {"libsvtav1", {"libvpx-vp9", "libvpx"}},
        {"libopus", {"opus"}},                    {"vorbis", {"libvorbis"}},
        {"libwebp_anim", {"libwebp"}},           {"mp3", {"libmp3lame"}},
        {"libopencore_amrnb", {}},
    };
    if (const AVCodec* codec = avcodec_find_encoder_by_name(name.c_str())) {
        return codec;
    }
    if (const auto found = fallbacks.find(name); found != fallbacks.end()) {
        for (const auto& other : found->second) {
            if (const AVCodec* codec = avcodec_find_encoder_by_name(other.c_str())) {
                return codec;
            }
        }
    }
    return nullptr;
}

// القيم التي يقبلها المرمّز (فارغة: كل القيم).
template <typename T>
std::vector<T> supported(const AVCodec* codec, AVCodecConfig config, T) {
    const void* values = nullptr;
    int count = 0;
    std::vector<T> result;
    if (avcodec_get_supported_config(nullptr, codec, config, 0, &values, &count) >= 0 && values) {
        const T* list = static_cast<const T*>(values);
        result.assign(list, list + count);
    }
    return result;
}

// معدلات الإطارات التي تقبلها MPEG-1 وMPEG-2 (وMXF)
AVRational standardRate(AVRational rate) {
    static const AVRational rates[] = {{24000, 1001}, {24, 1},       {25, 1}, {30000, 1001},
                                       {30, 1},       {50, 1},       {60000, 1001}, {60, 1}};
    AVRational best = rates[0];
    for (const auto& candidate : rates) {
        if (std::abs(av_q2d(candidate) - av_q2d(rate)) < std::abs(av_q2d(best) - av_q2d(rate))) {
            best = candidate;
        }
    }
    return best;
}

class Output {
public:
    Output(const fs::path& path, const std::string& container) : path_(path) {
        const std::string utf8 = paths::pathToUtf8(path);
        if (avformat_alloc_output_context2(&context_, nullptr, container.c_str(), utf8.c_str()) < 0 || !context_) {
            throw Error("muxer " + container);
        }
    }
    ~Output() { close(); }

    AVFormatContext* get() const { return context_; }
    bool globalHeader() const { return (context_->oformat->flags & AVFMT_GLOBALHEADER) != 0; }

    void begin() {
        if (!(context_->oformat->flags & AVFMT_NOFILE)) {
            const std::string utf8 = paths::pathToUtf8(path_);
            const int result = avio_open(&context_->pb, utf8.c_str(), AVIO_FLAG_WRITE);
            if (result < 0) {
                throw Error(avError(result));
            }
        }
        const int result = avformat_write_header(context_, nullptr);
        if (result < 0) {
            throw Error(avError(result));
        }
        started_ = true;
    }

    void write(AVPacket* packet) {
        const int result = av_interleaved_write_frame(context_, packet);
        if (result < 0) {
            throw Error(avError(result));
        }
    }

    void finish() {
        if (started_) {
            av_write_trailer(context_);
            started_ = false;
        }
        close();
    }

private:
    void close() {
        if (context_) {
            if (context_->pb && !(context_->oformat->flags & AVFMT_NOFILE)) {
                avio_closep(&context_->pb);
            }
            avformat_free_context(context_);
            context_ = nullptr;
        }
    }

    fs::path path_;
    AVFormatContext* context_ = nullptr;
    bool started_ = false;
};

// ---------------------------------------------------------------- بيانات الملف والغلاف

// صورة الغلاف داخل الملف (JPEG أو PNG)، أو لا شيء
const AVStream* coverOf(const AVFormatContext* in) {
    for (unsigned i = 0; i < in->nb_streams; ++i) {
        const AVStream* stream = in->streams[i];
        const auto id = stream->codecpar->codec_id;
        if ((stream->disposition & AV_DISPOSITION_ATTACHED_PIC) && stream->attached_pic.size > 0 &&
            (id == AV_CODEC_ID_MJPEG || id == AV_CODEC_ID_PNG)) {
            return stream;
        }
    }
    return nullptr;
}

// صيغ تحفظ الغلاف (والملف صوت فقط)
bool coverFits(const Job& job, const std::string& container) {
    static const std::set<std::string> containers = {"mp3", "flac", "mp4"};
    return !job.video && containers.count(container) > 0;
}

// العنوان والفنان والألبوم وغيرها من الأصل. ogg وopus يحفظانها في مسار الصوت.
void carryTags(const AVFormatContext* in, AVFormatContext* out, AVStream* outAudio) {
    static const std::set<std::string> technical = {"encoder",  "major_brand", "minor_version", "compatible_brands",
                                                    "handler_name", "vendor_id", "duration", "creation_time"};
    std::map<std::string, std::string> merged;
    const auto take = [&](const AVDictionary* dictionary) {
        const AVDictionaryEntry* entry = nullptr;
        while ((entry = av_dict_iterate(dictionary, entry))) {
            std::string key = entry->key;
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!technical.count(key) && key.rfind("id3v2_priv", 0) != 0 && entry->value && *entry->value) {
                merged.emplace(key, entry->value);
            }
        }
    };
    for (unsigned i = 0; i < in->nb_streams; ++i) {
        if (in->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            take(in->streams[i]->metadata);
            break;
        }
    }
    take(in->metadata);
    const std::string format = out->oformat && out->oformat->name ? out->oformat->name : "";
    const bool inStream = outAudio && (format == "ogg" || format == "opus" || format == "oga" || format == "spx");
    for (const auto& [key, value] : merged) {
        av_dict_set(&out->metadata, key.c_str(), value.c_str(), 0);
        if (inStream) {
            av_dict_set(&outAudio->metadata, key.c_str(), value.c_str(), 0);
        }
    }
}

AVStream* addCover(const AVStream* cover, AVFormatContext* out) {
    AVStream* stream = avformat_new_stream(out, nullptr);
    if (!stream || avcodec_parameters_copy(stream->codecpar, cover->codecpar) < 0) {
        return nullptr;
    }
    stream->codecpar->codec_tag = 0;
    stream->disposition = AV_DISPOSITION_ATTACHED_PIC;
    stream->time_base = AVRational{1, 90000};
    // FFmpeg المبني بلا zlib لا يعرف أبعاد PNG: تُقرأ من رأس الصورة
    const AVPacket& picture = cover->attached_pic;
    if (stream->codecpar->width <= 0 && stream->codecpar->codec_id == AV_CODEC_ID_PNG && picture.size >= 24) {
        const uint8_t* head = picture.data;
        stream->codecpar->width = (head[16] << 24) | (head[17] << 16) | (head[18] << 8) | head[19];
        stream->codecpar->height = (head[20] << 24) | (head[21] << 16) | (head[22] << 8) | head[23];
    }
    return stream;
}

// الغلاف قبل الصوت: mp3 ينتظر الصور قبل أن يكتب أي صوت
void writeCover(Output& output, const AVStream* cover, AVStream* outCover) {
    if (!cover || !outCover) {
        return;
    }
    AVPacket* packet = av_packet_alloc();
    if (av_packet_ref(packet, &cover->attached_pic) >= 0) {
        packet->stream_index = outCover->index;
        packet->pts = packet->dts = 0;
        packet->pos = -1;
        packet->flags |= AV_PKT_FLAG_KEY;
        output.write(packet);
    }
    av_packet_free(&packet);
}

// m4a بالغلاف يحتاج مُخرج mp4 (ipod لا يكتب الصور)، والامتداد كما هو
std::string containerFor(const Job& job, const std::string& container, const AVFormatContext* in) {
    return container == "ipod" && !job.video && coverOf(in) ? "mp4" : container;
}

// ---------------------------------------------------------------- النسخ المباشر

bool tryRemux(const Job& job, const std::string& container, const std::string& videoEncoder,
              const std::string& audioEncoder, const std::function<void(double)>& progress,
              const std::atomic<bool>& cancel) {
    Input input = openInput(job.input);
    const std::string muxer = containerFor(job, container, input.get());
    Output output(job.output, muxer);
    std::map<int, AVStream*> mapping;
    for (unsigned i = 0; i < input->nb_streams; ++i) {
        const AVStream* stream = input->streams[i];
        std::string wanted;
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && job.video &&
            !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
            wanted = videoEncoder;
        } else if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && !audioEncoder.empty()) {
            wanted = audioEncoder;
        } else {
            continue;
        }
        // المرمّز داخل الملف لازم يكون هو ما تطلبه الصيغة الجديدة
        const AVCodec* encoder = avcodec_find_encoder_by_name(wanted.c_str());
        if (!encoder || encoder->id != stream->codecpar->codec_id) {
            return false;
        }
        AVStream* out = avformat_new_stream(output.get(), nullptr);
        if (!out || avcodec_parameters_copy(out->codecpar, stream->codecpar) < 0) {
            return false;
        }
        out->codecpar->codec_tag = 0;
        out->time_base = stream->time_base;
        mapping[static_cast<int>(i)] = out;
    }
    if (mapping.empty()) {
        return false;
    }
    AVStream* outAudio = nullptr;
    for (const auto& [index, stream] : mapping) {
        if (input->streams[index]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            outAudio = stream;
        }
    }
    carryTags(input.get(), output.get(), outAudio);
    const AVStream* cover = coverFits(job, muxer) ? coverOf(input.get()) : nullptr;
    AVStream* outCover = cover ? addCover(cover, output.get()) : nullptr;
    output.begin();
    writeCover(output, cover, outCover);
    const double total = durationOf(input.get());
    std::map<int, long long> firstPts;
    std::map<int, long long> lastDts;
    AVPacket* packet = av_packet_alloc();
    try {
        while (av_read_frame(input.get(), packet) >= 0) {
            if (cancel) {
                throw Cancelled();
            }
            const auto found = mapping.find(packet->stream_index);
            if (found == mapping.end()) {
                av_packet_unref(packet);
                continue;
            }
            const int index = packet->stream_index;
            const AVRational base = input->streams[index]->time_base;
            if (!firstPts.count(index) && packet->pts != AV_NOPTS_VALUE) {
                firstPts[index] = packet->pts;
            }
            if (firstPts.count(index) && packet->pts != AV_NOPTS_VALUE) {
                packet->pts -= firstPts[index];
                if (packet->dts != AV_NOPTS_VALUE) {
                    packet->dts -= firstPts[index];
                }
            }
            if (lastDts.count(index) && packet->dts != AV_NOPTS_VALUE && packet->dts <= lastDts[index]) {
                packet->dts = lastDts[index] + 1;
                if (packet->pts != AV_NOPTS_VALUE && packet->pts < packet->dts) {
                    packet->pts = packet->dts;
                }
            }
            if (packet->dts != AV_NOPTS_VALUE) {
                lastDts[index] = packet->dts;
            }
            const double moment = packet->pts != AV_NOPTS_VALUE ? packet->pts * av_q2d(base) : -1;
            av_packet_rescale_ts(packet, base, found->second->time_base);
            packet->stream_index = found->second->index;
            packet->pos = -1;
            output.write(packet);
            if (progress && total > 0 && moment >= 0) {
                progress(std::clamp(moment / total, 0.0, 1.0));
            }
        }
    } catch (...) {
        av_packet_free(&packet);
        throw;
    }
    av_packet_free(&packet);
    output.finish();
    if (progress) {
        progress(1.0);
    }
    return true;
}

// ---------------------------------------------------------------- إعادة الترميز

struct Encoder {
    Codec context;
    AVStream* stream = nullptr;
};

void drain(Encoder& encoder, Output& output, AVFrame* frame) {
    int result = avcodec_send_frame(encoder.context.get(), frame);
    if (result < 0 && result != AVERROR_EOF) {
        return;  // إطار يرفضه المرمّز يُتخطى كما في النسخة البايثون
    }
    AVPacket* packet = av_packet_alloc();
    while ((result = avcodec_receive_packet(encoder.context.get(), packet)) >= 0) {
        av_packet_rescale_ts(packet, encoder.context->time_base, encoder.stream->time_base);
        packet->stream_index = encoder.stream->index;
        output.write(packet);
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
}

void transcode(const Job& job, const std::string& container, const std::string& videoCodecName,
               const std::string& audioCodecName, const std::string& pixelFormat, long long defaultAudioBitrate,
               int sampleRate, int channels, const std::function<void(double)>& progress,
               const std::atomic<bool>& cancel, const I18n& i18n) {
    Input input;
    try {
        input = openInput(job.input);
    } catch (const Error& error) {
        throw Error(i18n.format("conv_err_open_source", {{"error", error.what()}}));
    }
    int videoIndex = -1;
    int audioIndex = av_find_best_stream(input.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    for (unsigned i = 0; i < input->nb_streams; ++i) {
        const AVStream* stream = input->streams[i];
        if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
            videoIndex = static_cast<int>(i);
            break;
        }
    }
    if (!job.video) {
        videoIndex = -1;
    }
    if (audioIndex < 0 && videoIndex < 0) {
        throw Error(i18n.t("conv_err_no_valid_track_convert"));
    }
    if (audioCodecName.empty()) {
        audioIndex = -1;
    }
    std::unique_ptr<Output> output;
    try {
        output = std::make_unique<Output>(job.output, containerFor(job, container, input.get()));
    } catch (const Error& error) {
        throw Error(i18n.format("conv_err_create_output", {{"error", error.what()}}));
    }

    // ---- الفيديو
    Codec videoDecoder;
    Encoder video;
    SwsContext* scaler = nullptr;
    AVRational frameRate{25, 1};
    if (videoIndex >= 0) {
        const AVStream* source = input->streams[videoIndex];
        const AVCodec* decoder = avcodec_find_decoder(source->codecpar->codec_id);
        const AVCodec* encoder = findEncoder(videoCodecName);
        if (!decoder || !encoder) {
            throw Error(i18n.format("conv_err_unsupported_video", {{"ext", job.extension}}));
        }
        videoDecoder.reset(avcodec_alloc_context3(decoder));
        avcodec_parameters_to_context(videoDecoder.get(), source->codecpar);
        videoDecoder->thread_count = 0;
        if (avcodec_open2(videoDecoder.get(), decoder, nullptr) < 0) {
            throw Error(i18n.format("conv_err_open_source", {{"error", "video decoder"}}));
        }
        if (job.frameRate > 0) {
            frameRate = av_d2q(job.frameRate, 1001);
        } else if (source->avg_frame_rate.num > 0 && source->avg_frame_rate.den > 0) {
            frameRate = source->avg_frame_rate;
            // بعض الملفات تعلن إيقاعًا بالمئات خطأً، والإطارات توضع بطوابعها فيتكرر أغلبها
            if (av_q2d(frameRate) > 120) {
                frameRate = AVRational{30, 1};
            }
        }
        const std::string encoderName = encoder->name;
        if (job.frameRate <= 0 && (encoderName == "mpeg1video" || encoderName == "mpeg2video" || container == "mxf")) {
            const AVRational standard = standardRate(frameRate);
            if (std::abs(av_q2d(standard) - av_q2d(frameRate)) > 0.01) {
                frameRate = standard;
            }
        }
        video.context.reset(avcodec_alloc_context3(encoder));
        auto* context = video.context.get();
        int width = job.width > 0 ? job.width : videoDecoder->width;
        int height = job.height > 0 ? job.height : videoDecoder->height;
        AVPixelFormat format = av_get_pix_fmt(pixelFormat.empty() ? "yuv420p" : pixelFormat.c_str());
        const auto formats = supported<AVPixelFormat>(encoder, AV_CODEC_CONFIG_PIX_FORMAT, AV_PIX_FMT_NONE);
        if (!formats.empty() && std::find(formats.begin(), formats.end(), format) == formats.end()) {
            format = formats.front();
        }
        const AVPixFmtDescriptor* descriptor = av_pix_fmt_desc_get(format);
        if (descriptor && (descriptor->log2_chroma_w || descriptor->log2_chroma_h)) {
            width -= width % 2;
            height -= height % 2;
        }
        context->width = std::max(2, width);
        context->height = std::max(2, height);
        context->pix_fmt = format;
        context->time_base = av_inv_q(frameRate);
        context->framerate = frameRate;
        // بحجم مخصص تُعرض الصورة بالحجم المختار نفسه، فبكسلها مربع؛ وبلا تغيير
        // الحجم تبقى نسبة الأصل
        context->sample_aspect_ratio =
            job.width > 0 || job.height > 0 ? AVRational{1, 1} : videoDecoder->sample_aspect_ratio;
        context->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
        context->thread_count = 0;
        if (output->globalHeader()) {
            context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        AVDictionary* options = nullptr;
        if (encoderName == "libx264" || encoderName == "libx265") {
            av_dict_set(&options, "preset", "ultrafast", 0);
            av_dict_set(&options, "tune", "zerolatency", 0);
        } else if (encoderName == "libvpx-vp9" || encoderName == "libvpx") {
            av_dict_set(&options, "deadline", "realtime", 0);
            av_dict_set(&options, "cpu-used", "8", 0);
        }
        const bool crf = media_formats::crfSupported(encoderName);
        if (job.crf >= 0 && crf) {
            av_dict_set(&options, "crf", std::to_string(job.crf).c_str(), 0);
        } else if (job.videoBitrate > 0) {
            context->bit_rate = job.videoBitrate;
        } else if (encoderName == "libx264" || encoderName == "libx265") {
            // «كالأصل» ولم يصلح النسخ المباشر: جودة قريبة من الأصل
            av_dict_set(&options, "preset", "veryfast", 0);
            av_dict_set(&options, "crf", "18", 0);
        } else if (crf) {
            av_dict_set(&options, "crf", "30", 0);
            if (encoderName == "libvpx-vp9") {
                context->bit_rate = 0;
            }
        } else if (videoDecoder->bit_rate > 0 || input->bit_rate > 0) {
            context->bit_rate = videoDecoder->bit_rate > 0 ? videoDecoder->bit_rate : input->bit_rate;
        }
        const int opened = avcodec_open2(context, encoder, &options);
        av_dict_free(&options);
        if (opened < 0) {
            throw Error(i18n.format("conv_err_unexpected", {{"error", avError(opened)}}));
        }
        video.stream = avformat_new_stream(output->get(), nullptr);
        avcodec_parameters_from_context(video.stream->codecpar, context);
        video.stream->time_base = context->time_base;
        video.stream->avg_frame_rate = frameRate;
        video.stream->sample_aspect_ratio = context->sample_aspect_ratio;
    }

    // ---- الصوت
    Codec audioDecoder;
    Encoder audio;
    SwrContext* resampler = nullptr;
    AVAudioFifo* fifo = nullptr;
    if (audioIndex >= 0) {
        const AVStream* source = input->streams[audioIndex];
        const AVCodec* decoder = avcodec_find_decoder(source->codecpar->codec_id);
        const AVCodec* encoder = findEncoder(audioCodecName);
        if (!decoder || !encoder) {
            throw Error(i18n.format("conv_err_unsupported_audio", {{"ext", job.extension}}));
        }
        audioDecoder.reset(avcodec_alloc_context3(decoder));
        avcodec_parameters_to_context(audioDecoder.get(), source->codecpar);
        if (avcodec_open2(audioDecoder.get(), decoder, nullptr) < 0) {
            throw Error(i18n.format("conv_err_open_source", {{"error", "audio decoder"}}));
        }
        audio.context.reset(avcodec_alloc_context3(encoder));
        auto* context = audio.context.get();
        int rate = sampleRate > 0 ? sampleRate : (audioDecoder->sample_rate > 0 ? audioDecoder->sample_rate : 44100);
        rate = media_formats::supportedSampleRate(audioCodecName, rate);
        const auto rates = supported<int>(encoder, AV_CODEC_CONFIG_SAMPLE_RATE, 0);
        if (!rates.empty() && std::find(rates.begin(), rates.end(), rate) == rates.end()) {
            int best = rates.front();
            for (const int candidate : rates) {
                if (std::abs(candidate - rate) < std::abs(best - rate)) {
                    best = candidate;
                }
            }
            rate = best;
        }
        context->sample_rate = rate;
        int wantedChannels = channels > 0 ? channels : audioDecoder->ch_layout.nb_channels;
        if (wantedChannels <= 0) {
            wantedChannels = 2;
        }
        AVChannelLayout layout{};
        av_channel_layout_default(&layout, wantedChannels);
        const auto layouts = supported<AVChannelLayout>(encoder, AV_CODEC_CONFIG_CHANNEL_LAYOUT, AVChannelLayout{});
        bool layoutSupported = layouts.empty();
        for (const auto& candidate : layouts) {
            if (av_channel_layout_compare(&candidate, &layout) == 0) {
                layoutSupported = true;
            }
        }
        if (!layoutSupported) {
            av_channel_layout_uninit(&layout);
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            bool hasStereo = false;
            for (const auto& candidate : layouts) {
                if (av_channel_layout_compare(&candidate, &stereo) == 0) {
                    hasStereo = true;
                }
            }
            av_channel_layout_copy(&layout, hasStereo || layouts.empty() ? &stereo : &layouts.front());
        }
        av_channel_layout_copy(&context->ch_layout, &layout);
        av_channel_layout_uninit(&layout);
        const auto sampleFormats = supported<AVSampleFormat>(encoder, AV_CODEC_CONFIG_SAMPLE_FORMAT, AV_SAMPLE_FMT_NONE);
        context->sample_fmt = sampleFormats.empty() ? AV_SAMPLE_FMT_FLTP : sampleFormats.front();
        context->time_base = AVRational{1, rate};
        context->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
        const long long bitrate = media_formats::smartBitrate(
            audioCodecName, job.audioBitrate, context->ch_layout.nb_channels, decoder->name,
            audioDecoder->bit_rate > 0 ? audioDecoder->bit_rate : 0);
        if (bitrate > 0) {
            context->bit_rate = bitrate;
        } else if (defaultAudioBitrate > 0) {
            context->bit_rate = defaultAudioBitrate;
        }
        if (output->globalHeader()) {
            context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        const int opened = avcodec_open2(context, encoder, nullptr);
        if (opened < 0) {
            throw Error(i18n.format("conv_err_unexpected", {{"error", avError(opened)}}));
        }
        audio.stream = avformat_new_stream(output->get(), nullptr);
        avcodec_parameters_from_context(audio.stream->codecpar, context);
        audio.stream->time_base = context->time_base;
        if (swr_alloc_set_opts2(&resampler, &context->ch_layout, context->sample_fmt, context->sample_rate,
                                &audioDecoder->ch_layout, audioDecoder->sample_fmt, audioDecoder->sample_rate, 0,
                                nullptr) < 0 ||
            swr_init(resampler) < 0) {
            swr_free(&resampler);
            throw Error(i18n.format("conv_err_unexpected", {{"error", "resampler"}}));
        }
        fifo = av_audio_fifo_alloc(context->sample_fmt, context->ch_layout.nb_channels, 4096);
    }

    carryTags(input.get(), output->get(), audio.stream);
    const std::string muxer = output->get()->oformat->name ? output->get()->oformat->name : "";
    const AVStream* cover = coverFits(job, muxer) ? coverOf(input.get()) : nullptr;
    AVStream* outCover = cover ? addCover(cover, output->get()) : nullptr;
    output->begin();
    writeCover(*output, cover, outCover);
    const double total = durationOf(input.get());
    long long videoIndexOut = 0;
    double nextVideoTime = 0;
    double firstAudioTime = -1;
    long long audioSamples = 0;
    // بداية مشتركة للصوت والصورة: ما بدأ منهما متأخرًا يُسبق بصمت أو بتكرار
    // أول إطار، فيبقيان متزامنين كما في الأصل
    double origin = -1;
    for (const int index : {videoIndex, audioIndex}) {
        if (index >= 0 && input->streams[index]->start_time != AV_NOPTS_VALUE) {
            const double start = input->streams[index]->start_time * av_q2d(input->streams[index]->time_base);
            origin = origin < 0 ? start : std::min(origin, start);
        }
    }
    const auto timeOf = [&](const AVFrame* decoded, int index) {
        const long long stamp = decoded->best_effort_timestamp != AV_NOPTS_VALUE ? decoded->best_effort_timestamp
                                                                                 : decoded->pts;
        if (stamp == AV_NOPTS_VALUE) {
            return -1.0;
        }
        const double time = stamp * av_q2d(input->streams[index]->time_base);
        if (origin < 0) {
            origin = time;
        }
        return time - origin;
    };
    // فجوة أطول من هذا في الطوابع خلل في الملف، لا تُملأ
    constexpr double kMaxGapSeconds = 60.0;
    AVSampleFormat resamplerFormat = audioDecoder ? audioDecoder->sample_fmt : AV_SAMPLE_FMT_NONE;
    int resamplerRate = audioDecoder ? audioDecoder->sample_rate : 0;
    int resamplerChannels = audioDecoder ? audioDecoder->ch_layout.nb_channels : 0;
    const int frameSize = audio.context && audio.context->frame_size > 0 &&
                                  !(audio.context->codec->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE)
                              ? audio.context->frame_size
                              : 1024;

    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* scaled = av_frame_alloc();
    const auto cleanup = [&] {
        av_packet_free(&packet);
        av_frame_free(&frame);
        av_frame_free(&scaled);
        sws_freeContext(scaler);
        scaler = nullptr;
        swr_free(&resampler);
        if (fifo) {
            av_audio_fifo_free(fifo);
            fifo = nullptr;
        }
    };

    const auto encodeVideo = [&](AVFrame* decoded) {
        auto* context = video.context.get();
        // المحوِّل يتجدد إذا تغيّر حجم الأصل أو صيغته في منتصف الملف
        scaler = sws_getCachedContext(scaler, decoded->width, decoded->height,
                                      static_cast<AVPixelFormat>(decoded->format), context->width, context->height,
                                      context->pix_fmt, SWS_BICUBIC, nullptr, nullptr, nullptr);
        if (!scaler) {
            return;
        }
        if (!scaled->buf[0]) {
            scaled->format = context->pix_fmt;
            scaled->width = context->width;
            scaled->height = context->height;
            av_frame_get_buffer(scaled, 0);
        }
        av_frame_make_writable(scaled);
        sws_scale(scaler, decoded->data, decoded->linesize, 0, decoded->height, scaled->data, scaled->linesize);
        const double interval = 1.0 / av_q2d(frameRate);
        const double time = timeOf(decoded, videoIndex);
        if (time < 0 && decoded->best_effort_timestamp == AV_NOPTS_VALUE && decoded->pts == AV_NOPTS_VALUE) {
            // بلا طابع: في الموضع التالي
            scaled->pts = videoIndexOut++;
            drain(video, *output, scaled);
            nextVideoTime += interval;
            return;
        }
        if (time - nextVideoTime > kMaxGapSeconds) {
            nextVideoTime = time;
            videoIndexOut = std::max(videoIndexOut, static_cast<long long>(std::llround(time / interval)));
        }
        // كل إطار يقع في موعده بإيقاع ثابت: المتأخر يُكرَّر ما قبله والمزدحم
        // يُسقط، فلا ينزاح الفيديو متغيّر الإيقاع عن الصوت
        while (time >= nextVideoTime - interval / 2) {
            scaled->pts = videoIndexOut++;
            drain(video, *output, scaled);
            nextVideoTime += interval;
        }
        if (progress && total > 0 && time >= 0) {
            progress(std::clamp(time / total, 0.0, 1.0));
        }
    };

    const auto pullAudio = [&](bool flush) {
        auto* context = audio.context.get();
        while (av_audio_fifo_size(fifo) >= frameSize || (flush && av_audio_fifo_size(fifo) > 0)) {
            const int count = std::min(frameSize, av_audio_fifo_size(fifo));
            AVFrame* chunk = av_frame_alloc();
            chunk->nb_samples = count;
            chunk->format = context->sample_fmt;
            chunk->sample_rate = context->sample_rate;
            av_channel_layout_copy(&chunk->ch_layout, &context->ch_layout);
            av_frame_get_buffer(chunk, 0);
            av_audio_fifo_read(fifo, reinterpret_cast<void**>(chunk->data), count);
            chunk->pts = audioSamples;
            audioSamples += count;
            drain(audio, *output, chunk);
            av_frame_free(&chunk);
        }
    };

    const auto encodeAudio = [&](AVFrame* decoded) {
        auto* context = audio.context.get();
        const double time = timeOf(decoded, audioIndex);
        if (time >= 0 && firstAudioTime < 0) {
            firstAudioTime = time;
            // الصوت يبدأ بعد الصورة في الأصل: صمت بطول الفرق
            if (time > 0.01 && time <= kMaxGapSeconds && videoIndex >= 0) {
                const int silence = static_cast<int>(std::llround(time * context->sample_rate));
                uint8_t** gap = nullptr;
                if (av_samples_alloc_array_and_samples(&gap, nullptr, context->ch_layout.nb_channels, silence,
                                                       context->sample_fmt, 0) >= 0) {
                    av_samples_set_silence(gap, 0, silence, context->ch_layout.nb_channels, context->sample_fmt);
                    av_audio_fifo_write(fifo, reinterpret_cast<void**>(gap), silence);
                    av_freep(&gap[0]);
                    av_freep(&gap);
                }
            }
        }
        // صيغة الصوت تغيّرت في منتصف الملف (معدل أو قنوات): محوِّل جديد
        if (decoded->format != resamplerFormat || decoded->sample_rate != resamplerRate ||
            decoded->ch_layout.nb_channels != resamplerChannels) {
            SwrContext* fresh = nullptr;
            if (swr_alloc_set_opts2(&fresh, &context->ch_layout, context->sample_fmt, context->sample_rate,
                                    &decoded->ch_layout, static_cast<AVSampleFormat>(decoded->format),
                                    decoded->sample_rate, 0, nullptr) >= 0 &&
                swr_init(fresh) >= 0) {
                swr_free(&resampler);
                resampler = fresh;
                resamplerFormat = static_cast<AVSampleFormat>(decoded->format);
                resamplerRate = decoded->sample_rate;
                resamplerChannels = decoded->ch_layout.nb_channels;
            } else {
                swr_free(&fresh);
                return;
            }
        }
        const int capacity = swr_get_out_samples(resampler, decoded->nb_samples) + 32;
        uint8_t** buffer = nullptr;
        av_samples_alloc_array_and_samples(&buffer, nullptr, context->ch_layout.nb_channels, capacity,
                                           context->sample_fmt, 0);
        const int converted = swr_convert(resampler, buffer, capacity,
                                          const_cast<const uint8_t**>(decoded->extended_data), decoded->nb_samples);
        if (converted > 0) {
            av_audio_fifo_write(fifo, reinterpret_cast<void**>(buffer), converted);
        }
        av_freep(&buffer[0]);
        av_freep(&buffer);
        pullAudio(false);
        if (progress && total > 0 && videoIndex < 0 && time >= 0) {
            progress(std::clamp(time / total, 0.0, 1.0));
        }
    };

    try {
        while (av_read_frame(input.get(), packet) >= 0) {
            if (cancel) {
                throw Cancelled();
            }
            if (packet->stream_index == videoIndex && video.context) {
                if (avcodec_send_packet(videoDecoder.get(), packet) >= 0) {
                    while (avcodec_receive_frame(videoDecoder.get(), frame) >= 0) {
                        encodeVideo(frame);
                        av_frame_unref(frame);
                    }
                }
            } else if (packet->stream_index == audioIndex && audio.context) {
                if (avcodec_send_packet(audioDecoder.get(), packet) >= 0) {
                    while (avcodec_receive_frame(audioDecoder.get(), frame) >= 0) {
                        encodeAudio(frame);
                        av_frame_unref(frame);
                    }
                }
            }
            av_packet_unref(packet);
        }
        // ما بقي في المفككات والمرمّزات
        if (video.context) {
            avcodec_send_packet(videoDecoder.get(), nullptr);
            while (avcodec_receive_frame(videoDecoder.get(), frame) >= 0) {
                encodeVideo(frame);
                av_frame_unref(frame);
            }
            drain(video, *output, nullptr);
        }
        if (audio.context) {
            avcodec_send_packet(audioDecoder.get(), nullptr);
            while (avcodec_receive_frame(audioDecoder.get(), frame) >= 0) {
                encodeAudio(frame);
                av_frame_unref(frame);
            }
            // بقية المحوِّل
            auto* context = audio.context.get();
            uint8_t** buffer = nullptr;
            av_samples_alloc_array_and_samples(&buffer, nullptr, context->ch_layout.nb_channels, 4096,
                                               context->sample_fmt, 0);
            int converted = 0;
            while ((converted = swr_convert(resampler, buffer, 4096, nullptr, 0)) > 0) {
                av_audio_fifo_write(fifo, reinterpret_cast<void**>(buffer), converted);
            }
            av_freep(&buffer[0]);
            av_freep(&buffer);
            pullAudio(true);
            drain(audio, *output, nullptr);
        }
        output->finish();
    } catch (...) {
        cleanup();
        throw;
    }
    cleanup();
    if (progress) {
        progress(1.0);
    }
}

}  // namespace

MediaInfo probe(const fs::path& path, const I18n& i18n) {
    Input input;
    try {
        input = openInput(path);
    } catch (const Error& error) {
        throw Error(i18n.format("conv_err_analyze", {{"error", error.what()}}));
    }
    MediaInfo info;
    info.duration = durationOf(input.get());
    info.overallBitrate = input->bit_rate > 0 ? input->bit_rate : 0;
    if (input->iformat) {
        info.container = input->iformat->long_name ? input->iformat->long_name : input->iformat->name;
    }
    std::error_code error;
    info.fileSize = fs::file_size(path, error);
    for (unsigned i = 0; i < input->nb_streams; ++i) {
        const AVStream* stream = input->streams[i];
        const AVCodecParameters* par = stream->codecpar;
        if (par->codec_type == AVMEDIA_TYPE_VIDEO && !info.hasVideo && !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
            info.hasVideo = true;
            info.videoCodec = avcodec_get_name(par->codec_id);
            info.width = par->width;
            info.height = par->height;
            if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
                info.frameRate = av_q2d(stream->avg_frame_rate);
            }
            info.videoBitrate = par->bit_rate;
        } else if (par->codec_type == AVMEDIA_TYPE_AUDIO && !info.hasAudio) {
            info.hasAudio = true;
            info.audioCodec = avcodec_get_name(par->codec_id);
            info.sampleRate = par->sample_rate;
            info.channels = par->ch_layout.nb_channels;
            info.audioBitrate = par->bit_rate;
        }
    }
    if (!info.hasVideo && !info.hasAudio) {
        throw Error(i18n.t("conv_err_no_valid_track_probe"));
    }
    return info;
}

fs::path uniquePath(const fs::path& path) {
    std::error_code error;
    if (!fs::exists(path, error)) {
        return path;
    }
    for (int counter = 2;; ++counter) {
        fs::path candidate = path.parent_path() /
                             (path.stem().wstring() + L" (" + std::to_wstring(counter) + L")" + path.extension().wstring());
        if (!fs::exists(candidate, error)) {
            return candidate;
        }
    }
}

void convertFile(const Job& job, const std::function<void(double)>& progress, const std::atomic<bool>& cancel,
                 const I18n& i18n) {
    std::string container;
    std::string videoCodec;
    std::string audioCodec;
    std::string pixelFormat;
    long long defaultBitrate = 0;
    int sampleRate = job.sampleRate;
    int channels = job.channels;
    if (job.video) {
        const auto* format = media_formats::videoFormat(job.extension);
        if (!format) {
            throw Error(i18n.format("conv_err_unsupported_video", {{"ext", job.extension}}));
        }
        container = format->container;
        videoCodec = format->videoCodec;
        audioCodec = format->audioCodec;
        pixelFormat = format->pixelFormat;
        defaultBitrate = format->defaultBitrate;
        if (format->forceSampleRate) {
            sampleRate = format->forceSampleRate;
        }
    } else {
        const auto* format = media_formats::audioFormat(job.extension);
        if (!format) {
            throw Error(i18n.format("conv_err_unsupported_audio", {{"ext", job.extension}}));
        }
        container = format->container;
        audioCodec = format->codec;
        defaultBitrate = format->defaultBitrate;
        if (format->forceSampleRate) {
            sampleRate = format->forceSampleRate;
        }
        if (format->forceChannels) {
            channels = format->forceChannels;
        }
    }
    std::error_code error;
    fs::create_directories(job.output.parent_path(), error);

    // النسخ المباشر فقط لو المستخدم لم يختر جودة ولا تغييرًا بنفسه
    const bool noTransform = job.width <= 0 && job.height <= 0 && job.frameRate <= 0 && sampleRate <= 0 && channels <= 0;
    const bool keepsQuality = !job.audioBitrate && (!job.video || (job.videoBitrate <= 0 && job.crf < 0));
    if (noTransform && keepsQuality) {
        try {
            if (tryRemux(job, container, videoCodec, audioCodec, progress, cancel)) {
                return;
            }
        } catch (const Cancelled&) {
            fs::remove(job.output, error);
            throw;
        } catch (const std::exception&) {
        }
        fs::remove(job.output, error);
    }
    try {
        transcode(job, container, videoCodec, audioCodec, pixelFormat, defaultBitrate, sampleRate, channels, progress,
                  cancel, i18n);
    } catch (const Cancelled&) {
        logging::info("أُلغي تحويل الملف: " + paths::pathToUtf8(job.input));
        fs::remove(job.output, error);
        throw;
    } catch (const Error&) {
        fs::remove(job.output, error);
        throw;
    } catch (const std::exception& unexpected) {
        logging::warning("خطأ غير متوقع أثناء تحويل الملف: " + paths::pathToUtf8(job.input) + ": " + unexpected.what());
        fs::remove(job.output, error);
        throw Error(i18n.format("conv_err_unexpected", {{"error", unexpected.what()}}));
    }
}

BatchConverter::~BatchConverter() {
    *cancel_ = true;
    if (thread_.joinable()) {
        thread_.join();
    }
}

void BatchConverter::start(std::vector<Job> jobs, Callbacks callbacks) {
    if (thread_.joinable()) {
        thread_.join();
    }
    *cancel_ = false;
    thread_ = std::thread([this, jobs = std::move(jobs), callbacks = std::move(callbacks), cancel = cancel_] {
        const int total = static_cast<int>(jobs.size());
        int succeeded = 0;
        int failed = 0;
        bool cancelled = false;
        for (int index = 1; index <= total; ++index) {
            if (*cancel) {
                cancelled = true;
                break;
            }
            const auto& job = jobs[static_cast<std::size_t>(index - 1)];
            const std::string name = paths::pathToUtf8(job.input.filename());
            std::string message;
            bool ok = false;
            try {
                convertFile(
                    job,
                    [&](double fraction) {
                        if (callbacks.progress) {
                            callbacks.progress(index, total, name, fraction);
                        }
                    },
                    *cancel, i18n_);
                ok = true;
                ++succeeded;
            } catch (const Cancelled&) {
                cancelled = true;
            } catch (const std::exception& error) {
                message = error.what();
                ++failed;
            }
            if (callbacks.fileDone) {
                callbacks.fileDone(index, total, name, ok, message);
            }
            if (cancelled) {
                break;
            }
        }
        if (callbacks.batchDone) {
            callbacks.batchDone(succeeded, failed, cancelled);
        }
    });
}

}  // namespace ump::converter
