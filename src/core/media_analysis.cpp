#include "core/media_analysis.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <optional>
#include <cmath>
#include <limits>
#include <memory>

#include "app/logging.h"
#include "app/paths.h"

namespace ump::analysis {
namespace {

// ثوابت core/silence.py
constexpr int kAnalysisRate = 16000;
constexpr double kWindowSeconds = 0.02;
constexpr int kWindow = 320;  // kAnalysisRate * kWindowSeconds
constexpr double kPreEmphasis = 0.95;
constexpr double kPartialEverySeconds = 20.0;
constexpr double kQuietPercentile = 10.0;
constexpr double kSpeechPercentile = 80.0;
constexpr double kMinShare = 0.3;
constexpr double kLowestDb = -50.0;
constexpr double kHighestDb = -20.0;
constexpr int kSmoothWindows = 9;
constexpr int kMergeWindows = 5;
constexpr double kLetterShare = 0.75;

double percentile(std::vector<double> values, double p) {
    // مثل numpy.percentile (الاستيفاء الخطي).
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const double rank = p / 100.0 * (values.size() - 1);
    const auto low = static_cast<std::size_t>(std::floor(rank));
    const auto high = std::min(values.size() - 1, low + 1);
    return values[low] + (values[high] - values[low]) * (rank - low);
}

double autoThresholdDb(const std::vector<double>& levels, double marginDb) {
    if (levels.empty()) {
        return kLowestDb;
    }
    std::vector<double> decibels;
    decibels.reserve(levels.size());
    for (double level : levels) {
        decibels.push_back(20.0 * std::log10(std::max(level, 1e-6)));
    }
    const double quiet = percentile(decibels, kQuietPercentile);
    const double speech = percentile(decibels, kSpeechPercentile);
    const double share = std::max(kMinShare, marginDb / 24.0);
    const double threshold = quiet + std::max(marginDb, (speech - quiet) * share);
    return std::clamp(threshold, kLowestDb, kHighestDb);
}

// متوسط القدرة على نوافذ متجاورة (np.convolve mode="same").
std::vector<double> smoothed(const std::vector<double>& levels) {
    const int n = static_cast<int>(levels.size());
    std::vector<double> result(levels.size());
    const int half = kSmoothWindows / 2;
    for (int i = 0; i < n; ++i) {
        double sum = 0.0;
        for (int k = i - half; k <= i + half; ++k) {
            if (k >= 0 && k < n) {
                sum += levels[static_cast<std::size_t>(k)] * levels[static_cast<std::size_t>(k)];
            }
        }
        result[static_cast<std::size_t>(i)] = std::sqrt(sum / kSmoothWindows);
    }
    return result;
}

std::vector<Silence> silencesFrom(const std::vector<double>& raw, double minSilence,
                                  double marginDb, bool complete, std::optional<double> fixedDb = std::nullopt) {
    // الحد التلقائي من الملف نفسه بتنعيم ودمج للسكتات المتقاربة؛ والثابت كما هو
    const bool automatic = !fixedDb.has_value();
    const double thresholdDb = automatic ? autoThresholdDb(raw, marginDb) : *fixedDb;
    std::vector<double> levels = raw.empty() || !automatic ? raw : smoothed(raw);
    if (complete) {
        levels.push_back(std::numeric_limits<double>::infinity());
    }
    const double limit = std::pow(10.0, thresholdDb / 20.0);
    std::vector<std::pair<int, int>> runs;
    int runStart = -1;
    for (int index = 0; index < static_cast<int>(levels.size()); ++index) {
        const bool quiet = levels[static_cast<std::size_t>(index)] < limit;
        if (quiet && runStart < 0) {
            runStart = index;
        } else if (!quiet && runStart >= 0) {
            // سكتتان بينهما أقل من 0.1 ثانية سكتة واحدة.
            if (automatic && !runs.empty() && runStart - runs.back().second <= kMergeWindows) {
                runs.back().second = index;
            } else {
                runs.emplace_back(runStart, index);
            }
            runStart = -1;
        }
    }
    // التنعيم والدمج والحد العالي في «الأقصى» يُدخلون في السكوت حرفًا قصيرًا أو
    // خفيفًا (القلقلة في «د» من «صدق» مثلًا): كل سكتة تُقسم عند أي نافذة صوتها
    // الحقيقي يعلو على هدوء الخلفية بثلاثة أرباع المسافة إلى الحد، فلا يبقى في
    // السكوت إلا ما قرب من الخلفية فعلًا (والنَّفَس والصدى الخفيفان معه).
    if (automatic && !raw.empty()) {
        std::vector<double> decibels;
        decibels.reserve(raw.size());
        for (double level : raw) {
            decibels.push_back(20.0 * std::log10(std::max(level, 1e-6)));
        }
        const double quiet = percentile(decibels, kQuietPercentile);
        const double cutDb = std::min(thresholdDb, quiet + std::max(4.0, (thresholdDb - quiet) * kLetterShare));
        const double cut = std::pow(10.0, cutDb / 20.0);
        std::vector<std::pair<int, int>> split;
        for (const auto& [a, b] : runs) {
            int start = -1;
            for (int index = a; index <= b; ++index) {
                const bool loud = index >= b || index >= static_cast<int>(raw.size()) ||
                                  raw[static_cast<std::size_t>(index)] >= cut;
                if (!loud && start < 0) {
                    start = index;
                } else if (loud && start >= 0) {
                    split.emplace_back(start, index);
                    start = -1;
                }
            }
        }
        runs = std::move(split);
    }
    std::vector<Silence> result;
    for (const auto& [a, b] : runs) {
        if ((b - a) * kWindowSeconds >= minSilence) {
            result.emplace_back(a * kWindowSeconds, b * kWindowSeconds);
        }
    }
    return result;
}

struct FormatCloser {
    void operator()(AVFormatContext* context) const { avformat_close_input(&context); }
};
struct CodecCloser {
    void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
};
struct SwrCloser {
    void operator()(SwrContext* context) const { swr_free(&context); }
};

std::unique_ptr<AVFormatContext, FormatCloser> openInput(const std::filesystem::path& path) {
    AVFormatContext* raw = nullptr;
    // FFmpeg يأخذ المسار UTF-8 على ويندوز.
    const std::string utf8 = paths::toUtf8(path.wstring());
    if (avformat_open_input(&raw, utf8.c_str(), nullptr, nullptr) < 0) {
        return nullptr;
    }
    std::unique_ptr<AVFormatContext, FormatCloser> context(raw);
    if (avformat_find_stream_info(context.get(), nullptr) < 0) {
        return nullptr;
    }
    return context;
}

std::string trimText(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

}  // namespace

SkipLevel skipLevel(const std::string& name) {
    if (name == "light") return {1.5, 4, 0.4};
    if (name == "strong") return {0.5, 9, 0.25};
    if (name == "max") return {0.3, 12, 0.2};
    return {0.8, 6, 0.3};  // medium
}

std::vector<Silence> findSilences(const std::filesystem::path& path, double minSilence,
                                  double marginDb, const std::atomic<bool>& cancel,
                                  const std::function<void(std::vector<Silence>)>& partial) {
    return findSilencesWith(path, std::nullopt, minSilence, marginDb, cancel, partial, {});
}

std::vector<Silence> findSilencesWith(const std::filesystem::path& path, std::optional<double> fixedDb,
                                      double minSilence, double marginDb, const std::atomic<bool>& cancel,
                                      const std::function<void(std::vector<Silence>)>& partial,
                                      const std::function<void(double)>& progress) {
    auto format = openInput(path);
    if (!format) {
        return {};
    }
    const int streamIndex = av_find_best_stream(format.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (streamIndex < 0) {
        return {};
    }
    AVStream* stream = format->streams[streamIndex];
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        return {};
    }
    std::unique_ptr<AVCodecContext, CodecCloser> decoder(avcodec_alloc_context3(codec));
    if (!decoder || avcodec_parameters_to_context(decoder.get(), stream->codecpar) < 0 ||
        avcodec_open2(decoder.get(), codec, nullptr) < 0) {
        return {};
    }

    // أحادي float بمعدل 16000: يكفي لقياس المستوى، وحروف الصفير تبقى فيه.
    SwrContext* rawSwr = nullptr;
    AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
    if (swr_alloc_set_opts2(&rawSwr, &mono, AV_SAMPLE_FMT_FLT, kAnalysisRate,
                            &decoder->ch_layout, decoder->sample_fmt, decoder->sample_rate, 0,
                            nullptr) < 0 ||
        swr_init(rawSwr) < 0) {
        swr_free(&rawSwr);
        return {};
    }
    std::unique_ptr<SwrContext, SwrCloser> resampler(rawSwr);

    std::vector<double> levels;
    std::vector<float> pending;
    std::vector<float> pendingHigh;
    float previousSample = 0.0f;
    double nextPartial = kPartialEverySeconds;
    std::vector<float> converted;

    const auto consume = [&](const float* samples, int count) {
        for (int i = 0; i < count; ++i) {
            const float sample = samples[i];
            pending.push_back(sample);
            // تقوية الترددات العالية في التحليل وحده: الصفير يعلو فوق الوشيش.
            pendingHigh.push_back(sample - static_cast<float>(kPreEmphasis) * previousSample);
            previousSample = sample;
        }
        const std::size_t whole = pending.size() / kWindow * kWindow;
        for (std::size_t start = 0; start < whole; start += kWindow) {
            double plain = 0.0;
            double high = 0.0;
            for (int i = 0; i < kWindow; ++i) {
                plain += double(pending[start + i]) * pending[start + i];
                high += double(pendingHigh[start + i]) * pendingHigh[start + i];
            }
            levels.push_back(std::max(std::sqrt(plain / kWindow), std::sqrt(high / kWindow)));
        }
        pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(whole));
        pendingHigh.erase(pendingHigh.begin(), pendingHigh.begin() + static_cast<std::ptrdiff_t>(whole));
        if (partial && levels.size() * kWindowSeconds >= nextPartial) {
            nextPartial += nextPartial < 120 ? kPartialEverySeconds : 120.0;
            partial(silencesFrom(levels, minSilence, marginDb, false, fixedDb));
        }
    };

    const auto drainFrame = [&](AVFrame* frame) {
        const int capacity = swr_get_out_samples(resampler.get(), frame ? frame->nb_samples : 0);
        if (capacity <= 0) {
            return;
        }
        converted.resize(static_cast<std::size_t>(capacity));
        auto* out = reinterpret_cast<uint8_t*>(converted.data());
        const int produced = swr_convert(resampler.get(), &out, capacity,
                                         frame ? const_cast<const uint8_t**>(frame->extended_data) : nullptr,
                                         frame ? frame->nb_samples : 0);
        if (produced > 0) {
            consume(converted.data(), produced);
        }
    };

    const double duration = stream->duration > 0 ? stream->duration * av_q2d(stream->time_base)
                                                 : (format->duration > 0 ? double(format->duration) / AV_TIME_BASE : 0.0);
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    while (!cancel && av_read_frame(format.get(), packet) >= 0) {
        if (packet->stream_index == streamIndex && avcodec_send_packet(decoder.get(), packet) >= 0) {
            while (avcodec_receive_frame(decoder.get(), frame) >= 0) {
                drainFrame(frame);
                if (progress && duration > 0 && frame->best_effort_timestamp != AV_NOPTS_VALUE) {
                    progress(std::min(1.0, frame->best_effort_timestamp * av_q2d(stream->time_base) / duration));
                }
            }
        }
        av_packet_unref(packet);
    }
    if (!cancel) {
        avcodec_send_packet(decoder.get(), nullptr);
        while (avcodec_receive_frame(decoder.get(), frame) >= 0) {
            drainFrame(frame);
        }
        drainFrame(nullptr);
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    if (cancel) {
        return {};
    }
    if (!pending.empty()) {
        double sum = 0.0;
        for (float sample : pending) {
            sum += double(sample) * sample;
        }
        levels.push_back(std::sqrt(sum / pending.size()));
    }
    return silencesFrom(levels, minSilence, marginDb, true, fixedDb);
}

std::optional<double> loudnessDb(const std::filesystem::path& path, double maxSeconds) {
    auto format = openInput(path);
    if (!format) {
        return std::nullopt;
    }
    const int streamIndex = av_find_best_stream(format.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (streamIndex < 0) {
        return std::nullopt;
    }
    AVStream* stream = format->streams[streamIndex];
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) {
        return std::nullopt;
    }
    std::unique_ptr<AVCodecContext, CodecCloser> decoder(avcodec_alloc_context3(codec));
    if (!decoder || avcodec_parameters_to_context(decoder.get(), stream->codecpar) < 0 ||
        avcodec_open2(decoder.get(), codec, nullptr) < 0) {
        return std::nullopt;
    }
    SwrContext* rawSwr = nullptr;
    AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
    if (swr_alloc_set_opts2(&rawSwr, &mono, AV_SAMPLE_FMT_FLT, kAnalysisRate, &decoder->ch_layout,
                            decoder->sample_fmt, decoder->sample_rate, 0, nullptr) < 0 ||
        swr_init(rawSwr) < 0) {
        swr_free(&rawSwr);
        return std::nullopt;
    }
    std::unique_ptr<SwrContext, SwrCloser> resampler(rawSwr);

    // نوافذ 400 ملّي ثانية، والصامت منها (تحت -50 ديسيبل) لا يُحسب
    constexpr int kBlock = kAnalysisRate * 2 / 5;
    const std::size_t limit = static_cast<std::size_t>(std::max(1.0, maxSeconds) * kAnalysisRate);
    std::vector<float> block;
    std::vector<float> converted;
    std::size_t total = 0;
    double energy = 0.0;
    int counted = 0;
    const auto consume = [&](const float* samples, int count) {
        for (int i = 0; i < count && total < limit; ++i, ++total) {
            block.push_back(samples[i]);
            if (static_cast<int>(block.size()) == kBlock) {
                double sum = 0.0;
                for (float sample : block) {
                    sum += double(sample) * sample;
                }
                const double mean = sum / kBlock;
                if (mean > 1e-5) {  // -50 ديسيبل
                    energy += mean;
                    ++counted;
                }
                block.clear();
            }
        }
    };
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    while (total < limit && av_read_frame(format.get(), packet) >= 0) {
        if (packet->stream_index == streamIndex && avcodec_send_packet(decoder.get(), packet) >= 0) {
            while (total < limit && avcodec_receive_frame(decoder.get(), frame) >= 0) {
                const int capacity = swr_get_out_samples(resampler.get(), frame->nb_samples);
                if (capacity <= 0) {
                    continue;
                }
                converted.resize(static_cast<std::size_t>(capacity));
                auto* out = reinterpret_cast<uint8_t*>(converted.data());
                const int produced = swr_convert(resampler.get(), &out, capacity,
                                                 const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
                if (produced > 0) {
                    consume(converted.data(), produced);
                }
            }
        }
        av_packet_unref(packet);
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    // خمس ثوانٍ من الصوت على الأقل
    if (counted < 12 || energy <= 0) {
        return std::nullopt;
    }
    return 10.0 * std::log10(energy / counted);
}

std::vector<Cue> embeddedCues(const std::filesystem::path& path) {
    std::vector<Cue> cues;
    auto format = openInput(path);
    if (!format) {
        return cues;
    }
    int streamIndex = -1;
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        const AVCodecParameters* parameters = format->streams[i]->codecpar;
        if (parameters->codec_type != AVMEDIA_TYPE_SUBTITLE) {
            continue;
        }
        const AVCodecID id = parameters->codec_id;
        if (id == AV_CODEC_ID_SUBRIP || id == AV_CODEC_ID_SRT || id == AV_CODEC_ID_ASS ||
            id == AV_CODEC_ID_SSA || id == AV_CODEC_ID_MOV_TEXT || id == AV_CODEC_ID_WEBVTT ||
            id == AV_CODEC_ID_TEXT) {
            streamIndex = static_cast<int>(i);
            break;
        }
    }
    if (streamIndex < 0) {
        return cues;
    }
    AVStream* stream = format->streams[streamIndex];
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    std::unique_ptr<AVCodecContext, CodecCloser> decoder(codec ? avcodec_alloc_context3(codec) : nullptr);
    if (!decoder || avcodec_parameters_to_context(decoder.get(), stream->codecpar) < 0 ||
        avcodec_open2(decoder.get(), codec, nullptr) < 0) {
        return cues;
    }
    const double timeBase = av_q2d(stream->time_base);
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(format.get(), packet) >= 0) {
        if (packet->stream_index == streamIndex && packet->pts != AV_NOPTS_VALUE && packet->size > 0) {
            const double start = packet->pts * timeBase;
            double end = start + packet->duration * timeBase;
            AVSubtitle subtitle{};
            int got = 0;
            std::string text;
            if (avcodec_decode_subtitle2(decoder.get(), &subtitle, &got, packet) >= 0 && got) {
                for (unsigned r = 0; r < subtitle.num_rects; ++r) {
                    const AVSubtitleRect* rect = subtitle.rects[r];
                    std::string raw = rect->ass ? rect->ass : (rect->text ? rect->text : "");
                    // سطر ASS كامل: الحقول قبل النص تُحذف.
                    if (raw.rfind("Dialogue:", 0) == 0 ||
                        std::count(raw.begin(), raw.end(), ',') >= 8) {
                        std::size_t pos = 0;
                        for (int k = 0; k < 8 && pos != std::string::npos; ++k) {
                            pos = raw.find(',', pos);
                            if (pos != std::string::npos) {
                                ++pos;
                            }
                        }
                        if (pos != std::string::npos) {
                            raw = raw.substr(pos);
                        }
                    }
                    text += " " + raw;
                }
                avsubtitle_free(&subtitle);
            }
            const std::string spoken = subtitles::cleanText(trimText(text));
            if (!spoken.empty()) {
                cues.push_back({start, end > start ? end : start + 3.0, spoken});
            }
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    std::stable_sort(cues.begin(), cues.end(),
                     [](const Cue& a, const Cue& b) { return a.start < b.start; });
    return cues;
}

}  // namespace ump::analysis
