// اختبار قلب محرر الوسائط على ملفات تُصنع هنا (نغمة بسكوت، وفيديو قصير).
// الاستعمال: editor_core_test <مجلد فارغ للعمل>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <cstdio>
#include <fstream>
#include <iostream>

#include "app/i18n.h"
#include "core/converter.h"
#include "core/media_analysis.h"
#include "core/media_editor.h"
#include "core/time_input.h"

namespace fs = std::filesystem;
using namespace ump;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    std::cout << (ok ? "PASS " : "FAIL ") << what << "\n";
    if (!ok) {
        ++failures;
    }
}

bool approx(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

// نغمة 440 هرتز 30 ثانية، وسكوت من 10 إلى 13 ومن 20 إلى 22.
void writeToneWav(const fs::path& path) {
    const int rate = 44100;
    const int channels = 2;
    const int seconds = 30;
    const int frames = rate * seconds;
    std::ofstream out(path, std::ios::binary);
    const auto u32 = [&](unsigned v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&](unsigned short v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    out.write("RIFF", 4);
    u32(36 + frames * channels * 2);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(channels);
    u32(rate);
    u32(rate * channels * 2);
    u16(channels * 2);
    u16(16);
    out.write("data", 4);
    u32(frames * channels * 2);
    for (int i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        const bool silent = (t >= 10 && t < 13) || (t >= 20 && t < 22);
        const short sample = silent ? 0 : static_cast<short>(std::sin(2 * 3.14159265 * 440 * t) * 12000);
        for (int c = 0; c < channels; ++c) {
            u16(static_cast<unsigned short>(sample));
        }
    }
}

// تردد القناة الأولى في ملف WAV بعدّ مرات عبور الصفر صعودًا بين from وto ثانية
double wavFrequency(const fs::path& path, double from, double to) {
    std::ifstream in(path, std::ios::binary);
    char id[4];
    unsigned size = 0;
    in.seekg(12);
    int channels = 1;
    int rate = 44100;
    while (in.read(id, 4) && in.read(reinterpret_cast<char*>(&size), 4)) {
        if (std::string(id, 4) == "fmt ") {
            std::vector<char> fmt(size);
            in.read(fmt.data(), size);
            channels = *reinterpret_cast<unsigned short*>(&fmt[2]);
            rate = static_cast<int>(*reinterpret_cast<unsigned*>(&fmt[4]));
        } else if (std::string(id, 4) == "data") {
            const long long first = static_cast<long long>(from * rate);
            const long long last = static_cast<long long>(to * rate);
            in.seekg(first * channels * 2, std::ios::cur);
            short previous = 0;
            long long crossings = 0;
            for (long long i = first; i < last; ++i) {
                std::vector<short> frame(static_cast<std::size_t>(channels));
                if (!in.read(reinterpret_cast<char*>(frame.data()), channels * 2)) {
                    break;
                }
                if (previous < 0 && frame[0] >= 0) {
                    ++crossings;
                }
                previous = frame[0];
            }
            return crossings / (to - from);
        } else {
            in.seekg(size + (size & 1), std::ios::cur);
        }
    }
    return 0;
}

// عينات القناة الأولى بين from وto ثانية من WAV بـ 16 بت
std::vector<double> wavSamples(const fs::path& path, double from, double to, int* rateOut = nullptr) {
    std::ifstream in(path, std::ios::binary);
    char id[4];
    unsigned size = 0;
    in.seekg(12);
    int channels = 1;
    int rate = 44100;
    std::vector<double> samples;
    while (in.read(id, 4) && in.read(reinterpret_cast<char*>(&size), 4)) {
        if (std::string(id, 4) == "fmt ") {
            std::vector<char> fmt(size);
            in.read(fmt.data(), size);
            channels = *reinterpret_cast<unsigned short*>(&fmt[2]);
            rate = static_cast<int>(*reinterpret_cast<unsigned*>(&fmt[4]));
        } else if (std::string(id, 4) == "data") {
            in.seekg(static_cast<long long>(from * rate) * channels * 2, std::ios::cur);
            std::vector<short> frame(static_cast<std::size_t>(channels));
            for (long long i = static_cast<long long>(from * rate); i < static_cast<long long>(to * rate); ++i) {
                if (!in.read(reinterpret_cast<char*>(frame.data()), channels * 2)) {
                    break;
                }
                samples.push_back(frame[0] / 32768.0);
            }
            break;
        } else {
            in.seekg(size + (size & 1), std::ios::cur);
        }
    }
    if (rateOut) {
        *rateOut = rate;
    }
    return samples;
}

// طاقة الصوت بين lowHz وhighHz (تحويل فورييه على كل هرتز)
double bandEnergy(const std::vector<double>& samples, int rate, double lowHz, double highHz) {
    double total = 0;
    for (double hz = lowHz; hz <= highHz; hz += 2) {
        double re = 0;
        double im = 0;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const double phase = 2 * 3.14159265358979 * hz * static_cast<double>(i) / rate;
            re += samples[i] * std::cos(phase);
            im -= samples[i] * std::sin(phase);
        }
        total += re * re + im * im;
    }
    return total;
}

// فيديو 20 ثانية 320×240 بـ 25 إطارًا وإطار مفتاحي كل ثانية، وصوت AAC.
void writeVideo(const fs::path& path) {
    AVFormatContext* out = nullptr;
    avformat_alloc_output_context2(&out, nullptr, "mp4", path.string().c_str());
    const AVCodec* vcodec = avcodec_find_encoder_by_name("libx264");
    AVCodecContext* v = avcodec_alloc_context3(vcodec);
    v->width = 320;
    v->height = 240;
    v->pix_fmt = AV_PIX_FMT_YUV420P;
    v->time_base = {1, 25};
    v->framerate = {25, 1};
    v->gop_size = 25;
    v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_opt_set(v->priv_data, "preset", "ultrafast", 0);
    avcodec_open2(v, vcodec, nullptr);
    AVStream* vs = avformat_new_stream(out, nullptr);
    avcodec_parameters_from_context(vs->codecpar, v);
    vs->time_base = v->time_base;

    const AVCodec* acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    AVCodecContext* a = avcodec_alloc_context3(acodec);
    a->sample_rate = 44100;
    av_channel_layout_default(&a->ch_layout, 2);
    a->sample_fmt = AV_SAMPLE_FMT_FLTP;
    a->time_base = {1, 44100};
    a->bit_rate = 128000;
    a->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    avcodec_open2(a, acodec, nullptr);
    AVStream* as = avformat_new_stream(out, nullptr);
    avcodec_parameters_from_context(as->codecpar, a);
    as->time_base = a->time_base;

    avio_open(&out->pb, path.string().c_str(), AVIO_FLAG_WRITE);
    avformat_write_header(out, nullptr);
    AVPacket* packet = av_packet_alloc();
    const auto drain = [&](AVCodecContext* c, AVStream* s) {
        while (avcodec_receive_packet(c, packet) >= 0) {
            av_packet_rescale_ts(packet, c->time_base, s->time_base);
            packet->stream_index = s->index;
            av_interleaved_write_frame(out, packet);
        }
    };
    AVFrame* frame = av_frame_alloc();
    frame->format = v->pix_fmt;
    frame->width = v->width;
    frame->height = v->height;
    av_frame_get_buffer(frame, 0);
    AVFrame* audio = av_frame_alloc();
    audio->format = a->sample_fmt;
    audio->nb_samples = a->frame_size;
    audio->sample_rate = a->sample_rate;
    av_channel_layout_copy(&audio->ch_layout, &a->ch_layout);
    av_frame_get_buffer(audio, 0);
    long long samples = 0;
    for (int i = 0; i < 500; ++i) {
        av_frame_make_writable(frame);
        for (int y = 0; y < 240; ++y) {
            for (int x = 0; x < 320; ++x) {
                frame->data[0][y * frame->linesize[0] + x] = static_cast<uint8_t>(x + y + i * 3);
            }
        }
        for (int y = 0; y < 120; ++y) {
            for (int x = 0; x < 160; ++x) {
                frame->data[1][y * frame->linesize[1] + x] = 128;
                frame->data[2][y * frame->linesize[2] + x] = static_cast<uint8_t>(64 + i);
            }
        }
        frame->pts = i;
        avcodec_send_frame(v, frame);
        drain(v, vs);
        while (samples < (i + 1) * 44100LL / 25) {
            av_frame_make_writable(audio);
            for (int c = 0; c < 2; ++c) {
                auto* data = reinterpret_cast<float*>(audio->data[c]);
                for (int s = 0; s < audio->nb_samples; ++s) {
                    data[s] = static_cast<float>(std::sin(2 * 3.14159265 * 330 * (samples + s) / 44100.0) * 0.3);
                }
            }
            audio->pts = samples;
            samples += audio->nb_samples;
            avcodec_send_frame(a, audio);
            drain(a, as);
        }
    }
    avcodec_send_frame(v, nullptr);
    drain(v, vs);
    avcodec_send_frame(a, nullptr);
    drain(a, as);
    av_write_trailer(out);
    avio_closep(&out->pb);
    av_frame_free(&frame);
    av_frame_free(&audio);
    av_packet_free(&packet);
    avcodec_free_context(&v);
    avcodec_free_context(&a);
    avformat_free_context(out);
}

// فيديو متغيّر الإيقاع وصوته يبدأ متأخرًا: 5 إطارات/ث في أول 5 ثوانٍ ثم 25،
// ولمعان كل إطار 16 + رقمه؛ والنغمة تبدأ عند الثانية 1.
void writeVfrVideo(const fs::path& path) {
    AVFormatContext* out = nullptr;
    avformat_alloc_output_context2(&out, nullptr, "matroska", path.string().c_str());
    const AVCodec* vcodec = avcodec_find_encoder_by_name("libx264");
    AVCodecContext* v = avcodec_alloc_context3(vcodec);
    v->width = 320;
    v->height = 240;
    v->pix_fmt = AV_PIX_FMT_YUV420P;
    v->time_base = {1, 1000};
    v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_opt_set(v->priv_data, "preset", "ultrafast", 0);
    avcodec_open2(v, vcodec, nullptr);
    AVStream* vs = avformat_new_stream(out, nullptr);
    avcodec_parameters_from_context(vs->codecpar, v);
    vs->time_base = v->time_base;
    const AVCodec* acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    AVCodecContext* a = avcodec_alloc_context3(acodec);
    a->sample_rate = 44100;
    av_channel_layout_default(&a->ch_layout, 2);
    a->sample_fmt = AV_SAMPLE_FMT_FLTP;
    a->time_base = {1, 44100};
    a->bit_rate = 128000;
    a->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    avcodec_open2(a, acodec, nullptr);
    AVStream* as = avformat_new_stream(out, nullptr);
    avcodec_parameters_from_context(as->codecpar, a);
    as->time_base = a->time_base;
    avio_open(&out->pb, path.string().c_str(), AVIO_FLAG_WRITE);
    avformat_write_header(out, nullptr);
    AVPacket* packet = av_packet_alloc();
    const auto drain = [&](AVCodecContext* c, AVStream* s) {
        while (avcodec_receive_packet(c, packet) >= 0) {
            av_packet_rescale_ts(packet, c->time_base, s->time_base);
            packet->stream_index = s->index;
            av_interleaved_write_frame(out, packet);
        }
    };
    AVFrame* frame = av_frame_alloc();
    frame->format = v->pix_fmt;
    frame->width = v->width;
    frame->height = v->height;
    av_frame_get_buffer(frame, 0);
    AVFrame* audio = av_frame_alloc();
    audio->format = a->sample_fmt;
    audio->nb_samples = a->frame_size;
    audio->sample_rate = a->sample_rate;
    av_channel_layout_copy(&audio->ch_layout, &a->ch_layout);
    av_frame_get_buffer(audio, 0);
    long long samples = 44100;  // من الثانية 1
    for (int i = 0; i < 150; ++i) {
        const long long ms = i < 25 ? i * 200LL : 5000 + (i - 25) * 40LL;
        av_frame_make_writable(frame);
        for (int y = 0; y < 240; ++y) {
            memset(frame->data[0] + y * frame->linesize[0], 16 + i, 320);
        }
        for (int y = 0; y < 120; ++y) {
            memset(frame->data[1] + y * frame->linesize[1], 128, 160);
            memset(frame->data[2] + y * frame->linesize[2], 128, 160);
        }
        frame->pts = ms;
        avcodec_send_frame(v, frame);
        drain(v, vs);
        while (samples < (ms + 40) * 44100LL / 1000 && samples < 10 * 44100LL) {
            av_frame_make_writable(audio);
            for (int c = 0; c < 2; ++c) {
                auto* data = reinterpret_cast<float*>(audio->data[c]);
                for (int s = 0; s < audio->nb_samples; ++s) {
                    data[s] = static_cast<float>(std::sin(2 * 3.14159265 * 330 * (samples + s) / 44100.0) * 0.3);
                }
            }
            audio->pts = samples;
            samples += audio->nb_samples;
            avcodec_send_frame(a, audio);
            drain(a, as);
        }
    }
    avcodec_send_frame(v, nullptr);
    drain(v, vs);
    avcodec_send_frame(a, nullptr);
    drain(a, as);
    av_write_trailer(out);
    avio_closep(&out->pb);
    av_frame_free(&frame);
    av_frame_free(&audio);
    av_packet_free(&packet);
    avcodec_free_context(&v);
    avcodec_free_context(&a);
    avformat_free_context(out);
}

// ما في الناتج: لمعان وسط الإطار عند ثوانٍ معيّنة (من بداية الفيديو)، وأول
// لحظة يعلو فيها الصوت، ومدة الفيديو، وأبعاده ونسبة بكسله.
struct SyncReport {
    std::map<double, int> lumaAt;
    double audioOnset = -1;
    double videoEnd = 0;
    int width = 0;
    int height = 0;
    AVRational sar{0, 1};
};

SyncReport inspectSync(const fs::path& path, const std::vector<double>& moments) {
    SyncReport report;
    AVFormatContext* f = nullptr;
    if (avformat_open_input(&f, path.string().c_str(), nullptr, nullptr) < 0) {
        return report;
    }
    avformat_find_stream_info(f, nullptr);
    const int vi = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int ai = av_find_best_stream(f, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    AVCodecContext* contexts[2] = {nullptr, nullptr};
    for (int k = 0; k < 2; ++k) {
        const int index = k == 0 ? vi : ai;
        if (index < 0) {
            continue;
        }
        const AVCodec* decoder = avcodec_find_decoder(f->streams[index]->codecpar->codec_id);
        contexts[k] = avcodec_alloc_context3(decoder);
        avcodec_parameters_to_context(contexts[k], f->streams[index]->codecpar);
        avcodec_open2(contexts[k], decoder, nullptr);
    }
    if (vi >= 0) {
        report.width = f->streams[vi]->codecpar->width;
        report.height = f->streams[vi]->codecpar->height;
        report.sar = av_guess_sample_aspect_ratio(f, f->streams[vi], nullptr);
    }
    const double videoStart =
        vi >= 0 && f->streams[vi]->start_time != AV_NOPTS_VALUE ? f->streams[vi]->start_time * av_q2d(f->streams[vi]->time_base) : 0;
    std::map<double, double> best;  // اللحظة -> أقرب فرق
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    const auto take = [&](int k) {
        while (avcodec_receive_frame(contexts[k], frame) >= 0) {
            const int index = k == 0 ? vi : ai;
            const long long stamp = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
            const double t = stamp * av_q2d(f->streams[index]->time_base) - videoStart;
            if (k == 0) {
                report.videoEnd = std::max(report.videoEnd, t);
                for (const double moment : moments) {
                    // الإطار المعروض عند اللحظة: آخر إطار بدأ قبلها
                    if (t <= moment + 0.001 && (!best.count(moment) || moment - t < best[moment])) {
                        best[moment] = moment - t;
                        report.lumaAt[moment] = frame->data[0][(frame->height / 2) * frame->linesize[0] + frame->width / 2];
                    }
                }
            } else if (report.audioOnset < 0 && frame->format == AV_SAMPLE_FMT_FLTP) {
                const auto* data = reinterpret_cast<const float*>(frame->data[0]);
                for (int s = 0; s < frame->nb_samples; ++s) {
                    if (std::fabs(data[s]) > 0.1f) {
                        report.audioOnset = t + static_cast<double>(s) / frame->sample_rate;
                        break;
                    }
                }
            }
            av_frame_unref(frame);
        }
    };
    while (av_read_frame(f, packet) >= 0) {
        const int k = packet->stream_index == vi ? 0 : (packet->stream_index == ai ? 1 : -1);
        if (k >= 0 && contexts[k] && avcodec_send_packet(contexts[k], packet) >= 0) {
            take(k);
        }
        av_packet_unref(packet);
    }
    for (int k = 0; k < 2; ++k) {
        if (contexts[k]) {
            avcodec_send_packet(contexts[k], nullptr);
            take(k);
            avcodec_free_context(&contexts[k]);
        }
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
    avformat_close_input(&f);
    return report;
}

void convert(const fs::path& input, const fs::path& output, const std::string& ext, const I18n& i18n) {
    converter::Job job;
    job.input = input;
    job.output = output;
    job.extension = ext;
    std::atomic<bool> cancel{false};
    converter::convertFile(job, {}, cancel, i18n);
}

template <typename F>
void expectError(F&& f, const std::string& what) {
    try {
        f();
        check(false, what + " (no error)");
    } catch (const editor::Error& error) {
        check(true, what + ": " + error.what());
    }
}

}  // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::cout << std::unitbuf;
    av_log_set_level(AV_LOG_ERROR);
    if (argc < 2) {
        std::cerr << "usage: editor_core_test <folder>\n";
        return 2;
    }
    I18n i18n("ar");
    std::atomic<bool> cancel{false};
    const editor::Progress none;
    if (argc == 4 && std::string(argv[1]) == "--probe-cut") {
        // قياس: يقص ملفًا في منتصفه ويطبع معدل البث قبل القص وبعده
        const auto report = [](const fs::path& path) {
            AVFormatContext* f = nullptr;
            if (avformat_open_input(&f, path.string().c_str(), nullptr, nullptr) < 0) {
                std::cout << "cannot open\n";
                return;
            }
            avformat_find_stream_info(f, nullptr);
            const double seconds = f->duration > 0 ? f->duration / 1e6 : 0;
            const auto size = fs::file_size(path);
            std::cout << path.filename().string() << ": " << f->iformat->name << ", " << seconds << " s, container "
                      << f->bit_rate / 1000 << " kbps, size/duration " << (seconds > 0 ? size * 8 / seconds / 1000 : 0)
                      << " kbps";
            for (unsigned i = 0; i < f->nb_streams; ++i) {
                const auto* p = f->streams[i]->codecpar;
                std::cout << " | " << avcodec_get_name(p->codec_id) << " " << p->bit_rate / 1000 << " kbps " << p->sample_rate
                          << " Hz " << p->ch_layout.nb_channels << " ch";
            }
            std::cout << "\n";
            avformat_close_input(&f);
        };
        const fs::path source = fs::u8path(argv[2]);
        const fs::path outDir = fs::u8path(argv[3]);
        fs::create_directories(outDir);
        const auto ext = source.extension();
        const fs::path first = outDir / (L"part1" + ext.wstring());
        const fs::path second = outDir / (L"part2" + ext.wstring());
        report(source);
        editor::splitFile(source, editor::duration(source, i18n) / 2, first, second, cancel, none, i18n, true);
        report(first);
        report(second);
        editor::EnhanceOptions options;
        options.normalize = true;
        const fs::path enhanced = outDir / (L"enhanced" + ext.wstring());
        editor::enhanceFile(source, enhanced, options, cancel, none, i18n);
        report(enhanced);
        return 0;
    }
    const fs::path dir = argv[1];
    fs::create_directories(dir);

    // الوقت
    check(time_input::parse("1:30.5") && approx(*time_input::parse("1:30.5"), 90.5, 1e-9), "parse 1:30.5");
    check(time_input::parse("\xD9\xA1:\xD9\xA0\xD9\xA0") && *time_input::parse("\xD9\xA1:\xD9\xA0\xD9\xA0") == 60,
          "parse arabic digits");
    check(!time_input::parse("1:75"), "reject 1:75");
    check(time_input::formatPrecise(3725.25) == "1:02:05.3", "formatPrecise " + time_input::formatPrecise(3725.25));

    try {
    const fs::path wav = dir / "tone.wav";
    writeToneWav(wav);
    const fs::path mp3 = dir / "tone.mp3";
    const fs::path m4a = dir / "tone.m4a";
    const fs::path flac = dir / "tone.flac";
    convert(wav, mp3, ".mp3", i18n);
    convert(wav, m4a, ".m4a", i18n);
    convert(wav, flac, ".flac", i18n);
    const fs::path mp4 = dir / "video.mp4";
    writeVideo(mp4);

    check(approx(editor::duration(wav, i18n), 30, 0.05), "wav duration");
    check(approx(editor::duration(mp3, i18n), 30, 0.15), "mp3 duration " + std::to_string(editor::duration(mp3, i18n)));
    check(approx(editor::duration(mp4, i18n), 20, 0.1), "mp4 duration " + std::to_string(editor::duration(mp4, i18n)));
    check(editor::hasVideo(mp4, i18n) && !editor::hasVideo(mp3, i18n), "hasVideo");
    check(approx(editor::keyframeBefore(mp4, 7.3, i18n), 7.0, 0.05),
          "keyframeBefore 7.3 = " + std::to_string(editor::keyframeBefore(mp4, 7.3, i18n)));

    // قص ملف صوتي
    {
        const auto a = dir / "mp3 - 1.mp3";
        const auto b = dir / "mp3 - 2.mp3";
        const double point = editor::splitFile(mp3, 10, a, b, cancel, none, i18n, false);
        const double da = editor::duration(a, i18n);
        const double db = editor::duration(b, i18n);
        check(point == 10 && approx(da, 10, 0.1) && approx(da + db, 30, 0.2),
              "split mp3 " + std::to_string(da) + " + " + std::to_string(db));
        const auto merged = dir / "merged.mp3";
        editor::mergeFiles({a, b}, merged, cancel, none, i18n);
        check(approx(editor::duration(merged, i18n), 30, 0.2), "merge mp3 " + std::to_string(editor::duration(merged, i18n)));
    }
    // قص الفيديو السريع يقع على إطار مفتاحي، والدقيق بالثانية
    {
        const auto a = dir / "v - 1.mp4";
        const auto b = dir / "v - 2.mp4";
        const double point = editor::splitFile(mp4, 7.3, a, b, cancel, none, i18n, false);
        check(approx(point, 7.0, 0.05) && approx(editor::duration(a, i18n), 7.0, 0.1) &&
                  approx(editor::duration(b, i18n), 13.0, 0.15),
              "split mp4 fast at " + std::to_string(point) + ": " + std::to_string(editor::duration(a, i18n)) + " + " +
                  std::to_string(editor::duration(b, i18n)));
        const auto pa = dir / "vp - 1.mp4";
        const auto pb = dir / "vp - 2.mp4";
        const double precisePoint = editor::splitFile(mp4, 7.3, pa, pb, cancel, none, i18n, true);
        check(precisePoint == 7.3 && approx(editor::duration(pa, i18n), 7.3, 0.1) && approx(editor::duration(pb, i18n), 12.7, 0.15),
              "split mp4 precise: " + std::to_string(editor::duration(pa, i18n)) + " + " +
                  std::to_string(editor::duration(pb, i18n)));
        const auto merged = dir / "vmerged.mp4";
        editor::mergeFiles({a, b}, merged, cancel, none, i18n);
        check(approx(editor::duration(merged, i18n), 20, 0.15), "merge mp4 " + std::to_string(editor::duration(merged, i18n)));
        expectError([&] { editor::mergeFiles({mp4, mp3}, dir / "bad.mp4", cancel, none, i18n); }, "merge video+audio");
    }
    // مقاطع وحذف جزء
    {
        const auto out = dir / "segments.mp3";
        editor::extractSegments(mp3, {{1, 3}, {5, 8}}, out, cancel, none, i18n, false);
        check(approx(editor::duration(out, i18n), 5, 0.15), "segments " + std::to_string(editor::duration(out, i18n)));
        const auto cut = dir / "cut.flac";
        editor::cutOut(flac, 5, 10, cut, cancel, none, i18n, false);
        check(approx(editor::duration(cut, i18n), 25, 0.15), "cutOut flac " + std::to_string(editor::duration(cut, i18n)));
        const auto cutVideo = dir / "cut.mp4";
        editor::cutOut(mp4, 5, 10, cutVideo, cancel, none, i18n, true);
        check(approx(editor::duration(cutVideo, i18n), 15, 0.15), "cutOut mp4 precise " + std::to_string(editor::duration(cutVideo, i18n)));
        expectError([&] { editor::cutOut(mp3, 0, 40, dir / "all.mp3", cancel, none, i18n, false); }, "cut everything");
    }
    // حذف السكوت والتقسيم التلقائي
    {
        const auto out = dir / "nosilence.wav";
        const auto [before, after] = editor::removeSilence(wav, out, std::nullopt, 1.0, 0.2, cancel, none, i18n, false);
        check(approx(before, 30, 0.1) && approx(after, 25.8, 0.4) && approx(editor::duration(out, i18n), after, 0.15),
              "removeSilence " + std::to_string(before) + " -> " + std::to_string(after));
        const auto silences = analysis::findSilencesWith(wav, -40.0, 1.0, 6.0, cancel, {}, {});
        check(silences.size() == 2, "silences found " + std::to_string(silences.size()));
        const auto points = editor::silencePoints(silences);
        std::vector<fs::path> outs = {dir / "auto 1.mp3", dir / "auto 2.mp3", dir / "auto 3.mp3"};
        const auto actual = editor::splitIntoParts(mp3, points, outs, cancel, none, i18n, false);
        check(actual.size() == 2 && approx(editor::duration(outs[0], i18n), 11.5, 0.3), "splitIntoParts at silences");
        check(editor::equalPoints(30, 10) == std::vector<double>({10, 20}), "equalPoints");
    }
    // تخطي السكوت لا يأكل حرفًا قصيرًا عاليًا بين سكتتين (القلقلة في «د»)
    {
        const fs::path burst = dir / "qalqala.wav";
        const int rate = 16000;
        std::vector<short> samples;
        const auto add = [&](double seconds, double hz, double amplitude) {
            const int count = static_cast<int>(seconds * rate);
            for (int i = 0; i < count; ++i) {
                const double noise = ((i * 1103515245u + 12345u) % 2000) / 1000.0 - 1.0;  // وشيش خفيف
                samples.push_back(static_cast<short>(amplitude * std::sin(2 * 3.14159265 * hz * i / rate) + 40 * noise));
            }
        };
        for (int repeat = 0; repeat < 6; ++repeat) {
            add(1.5, 220, 9000);   // تلاوة
            add(0.5, 0, 0);        // وقفة
            add(0.03, 1800, 400);  // «د» قصيرة خفيفة (كانت تُؤكل)
            add(0.5, 0, 0);        // وقفة
        }
        add(1.5, 220, 9000);
        {
            std::ofstream out(burst, std::ios::binary);
            const auto u32 = [&](unsigned v) { out.write(reinterpret_cast<const char*>(&v), 4); };
            const auto u16 = [&](unsigned short v) { out.write(reinterpret_cast<const char*>(&v), 2); };
            out.write("RIFF", 4);
            u32(36 + static_cast<unsigned>(samples.size() * 2));
            out.write("WAVEfmt ", 8);
            u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
            out.write("data", 4);
            u32(static_cast<unsigned>(samples.size() * 2));
            out.write(reinterpret_cast<const char*>(samples.data()), static_cast<std::streamsize>(samples.size() * 2));
        }
        // المستوى الأقصى: سكتات من 0.3 ثانية وهامش 12 ديسيبل
        const auto found = analysis::findSilences(burst, 0.3, 12, cancel, {});
        bool eaten = false;
        for (int repeat = 0; repeat < 6; ++repeat) {
            const double letter = repeat * 2.53 + 1.5 + 0.5;
            for (const auto& [a, b] : found) {
                if (a + 0.04 < letter && b - 0.04 > letter + 0.03) {
                    eaten = true;
                }
            }
        }
        check(!eaten && found.size() >= 10, "skip keeps a short loud letter between pauses (" +
                                                std::to_string(found.size()) + " pauses)");
    }
    // الفصول
    {
        const auto out = dir / "chapters.mp3";
        const int count = editor::writeChapters(mp3, {{5, "\xD8\xA3"}, {15, ""}}, out, cancel, none, i18n);
        const auto chapters = editor::readChapters(out);
        check(count == 3 && chapters.size() == 3 && approx(chapters[1].start, 5, 0.01),
              "writeChapters " + std::to_string(chapters.size()));
        if (chapters.size() == 3) {
            const auto outputs = editor::chapterOutputs(dir / "book", ".mp3", chapters);
            const auto name = outputs[1].filename().u8string();
            check(std::string(name.begin(), name.end()) == "book - 02 \xD8\xA3.mp3", "chapterOutputs");
            editor::splitByChapters(out, chapters, outputs, cancel, none, i18n, false);
            check(approx(editor::duration(outputs[2], i18n), 15, 0.2), "splitByChapters");
        }
        const auto m4aChapters = dir / "chapters.m4a";
        editor::writeChapters(m4a, {{10, "x"}}, m4aChapters, cancel, none, i18n);
        check(editor::readChapters(m4aChapters).size() == 2, "writeChapters m4a");
    }
    // استخراج الصوت وتحسينه
    {
        const auto out = editor::extractAudio(mp4, dir / "extracted", cancel, none, i18n);
        check(out.extension() == ".m4a" && approx(editor::duration(out, i18n), 20, 0.15) && !editor::hasVideo(out, i18n),
              "extractAudio " + out.filename().string());
        editor::EnhanceOptions options;
        options.clean = "denoise";
        options.normalize = true;
        options.gainDb = 3;
        options.fadeIn = 2;
        options.fadeOut = 3;
        const auto enhanced = dir / "enhanced.mp3";
        editor::enhanceFile(mp3, enhanced, options, cancel, none, i18n);
        check(approx(editor::duration(enhanced, i18n), 30, 0.3), "enhance mp3 " + std::to_string(editor::duration(enhanced, i18n)));
        // الترقيق والتضخيم: المدة كما هي (بلا تسريع)
        editor::EnhanceOptions pitch;
        pitch.pitchSemitones = 4;
        const auto higher = dir / "higher.mp3";
        editor::enhanceFile(mp3, higher, pitch, cancel, none, i18n);
        check(approx(editor::duration(higher, i18n), 30, 0.3), "pitch up keeps length " + std::to_string(editor::duration(higher, i18n)));
        pitch.pitchSemitones = -5;
        const auto lower = dir / "lower.wav";
        editor::enhanceFile(wav, lower, pitch, cancel, none, i18n);
        check(approx(editor::duration(lower, i18n), 30, 0.3), "pitch down keeps length " + std::to_string(editor::duration(lower, i18n)));
        // الطبقة تتغير فعلًا بقدر الدرجات: 440 هرتز −5 = 329.6، و+4 = 554.4
        const double lowerHz = wavFrequency(lower, 2, 8);
        check(approx(lowerHz, 329.63, 3.5), "pitch -5 gives " + std::to_string(lowerHz) + " Hz");
        pitch.pitchSemitones = 4;
        const auto higherWav = dir / "higher.wav";
        editor::enhanceFile(wav, higherWav, pitch, cancel, none, i18n);
        const double higherHz = wavFrequency(higherWav, 2, 8);
        check(approx(higherHz, 554.37, 5.5), "pitch +4 gives " + std::to_string(higherHz) + " Hz");
        check(approx(editor::duration(higherWav, i18n), editor::duration(wav, i18n), 0.01), "pitch keeps exact length");
        // ديوان كامل: 440 تصير 880
        pitch.pitchSemitones = 12;
        const auto octaveWav = dir / "octave.wav";
        editor::enhanceFile(wav, octaveWav, pitch, cancel, none, i18n);
        const double octaveHz = wavFrequency(octaveWav, 2, 8);
        check(approx(octaveHz, 880, 9), "pitch +12 gives " + std::to_string(octaveHz) + " Hz");
        // طابع الصوت: صوت كالكلام بطبقة 150 هرتز ورنّتين عند 700 و1200. بعد الترقيق
        // 6 درجات تبقى الطاقة عند 700 مع حفظ الطابع، وتصعد معه بدونه (إلى قرب 990)
        {
            const fs::path voice = dir / "voice.wav";
            const int rate = 16000;
            std::vector<short> samples;
            double y1 = 0, y2 = 0, z1 = 0, z2 = 0;
            const auto resonator = [&](double hz, double width, double& a1, double& a2) {
                const double r = std::exp(-3.14159265358979 * width / rate);
                a1 = 2 * r * std::cos(2 * 3.14159265358979 * hz / rate);
                a2 = -r * r;
            };
            double a1, a2, b1, b2;
            resonator(700, 80, a1, a2);
            resonator(1200, 100, b1, b2);
            for (int i = 0; i < rate * 4; ++i) {
                const double pulse = (i % (rate / 150) == 0) ? 1.0 : 0.0;
                const double y = pulse + a1 * y1 + a2 * y2;
                y2 = y1;
                y1 = y;
                const double z = y + b1 * z1 + b2 * z2;
                z2 = z1;
                z1 = z;
                samples.push_back(static_cast<short>(std::clamp(z * 600.0, -32000.0, 32000.0)));
            }
            std::ofstream out(voice, std::ios::binary);
            const auto u32 = [&](unsigned v) { out.write(reinterpret_cast<const char*>(&v), 4); };
            const auto u16 = [&](unsigned short v) { out.write(reinterpret_cast<const char*>(&v), 2); };
            out.write("RIFF", 4);
            u32(36 + static_cast<unsigned>(samples.size() * 2));
            out.write("WAVEfmt ", 8);
            u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
            out.write("data", 4);
            u32(static_cast<unsigned>(samples.size() * 2));
            out.write(reinterpret_cast<const char*>(samples.data()), static_cast<std::streamsize>(samples.size() * 2));
            out.close();
            editor::EnhanceOptions shift;
            shift.pitchSemitones = 6;
            shift.keepFormants = true;
            const auto kept = dir / "voice_kept.wav";
            editor::enhanceFile(voice, kept, shift, cancel, none, i18n);
            shift.keepFormants = false;
            const auto moved = dir / "voice_moved.wav";
            editor::enhanceFile(voice, moved, shift, cancel, none, i18n);
            // نسبة الطاقة حول 700 إلى حولها بعد الصعود (990): الأعلى = الطابع في مكانه
            const auto ratio = [&](const fs::path& path) {
                int r = 0;
                const auto part = wavSamples(path, 1.0, 2.0, &r);
                return bandEnergy(part, r, 620, 780) / std::max(1e-12, bandEnergy(part, r, 910, 1070));
            };
            const double keptRatio = ratio(kept);
            const double movedRatio = ratio(moved);
            check(keptRatio > movedRatio * 1.5, "keep formants: energy near 700 Hz " + std::to_string(keptRatio) +
                                                    " vs moved " + std::to_string(movedRatio));
        }
        pitch.pitchSemitones = -5;
        // العينة: عشر ثوانٍ من الثانية 5، صوتًا فقط
        const auto sample = dir / "sample.wav";
        editor::enhancePreview(mp4, 5, 10, sample, pitch, cancel, i18n);
        check(approx(editor::duration(sample, i18n), 10, 0.3) && !editor::hasVideo(sample, i18n),
              "preview 10s " + std::to_string(editor::duration(sample, i18n)));
        editor::EnhanceOptions fadeOnly;
        fadeOnly.fadeOut = 3;
        const auto plain = dir / "plain_sample.wav";
        editor::enhancePreview(mp3, 0, 10, plain, fadeOnly, cancel, i18n);
        check(approx(editor::duration(plain, i18n), 10, 0.3), "preview with fade-out only");
        const auto enhancedVideo = dir / "enhanced.mp4";
        options = {};
        options.level = true;
        editor::enhanceFile(mp4, enhancedVideo, options, cancel, none, i18n);
        check(editor::hasVideo(enhancedVideo, i18n) && approx(editor::duration(enhancedVideo, i18n), 20, 0.3),
              "enhance mp4 keeps video");
    }
    // معدل البث: ما يُعاد ترميزه يأخذ معدل الأصل ومرمّزه
    {
        const auto info = [](const fs::path& path, AVMediaType type) {
            AVFormatContext* f = nullptr;
            std::pair<AVCodecID, long long> result{AV_CODEC_ID_NONE, 0};
            if (avformat_open_input(&f, path.string().c_str(), nullptr, nullptr) < 0) {
                return result;
            }
            avformat_find_stream_info(f, nullptr);
            const int index = av_find_best_stream(f, type, -1, -1, nullptr, 0);
            if (index >= 0) {
                result = {f->streams[index]->codecpar->codec_id, f->streams[index]->codecpar->bit_rate};
            }
            avformat_close_input(&f);
            return result;
        };
        const auto first = dir / "precise1.mp4";
        const auto second = dir / "precise2.mp4";
        editor::splitFile(mp4, 10, first, second, cancel, none, i18n, true);
        const long long source = info(mp4, AVMEDIA_TYPE_VIDEO).second;
        const long long cut = info(first, AVMEDIA_TYPE_VIDEO).second;
        check(source > 0 && cut > source * 6 / 10,
              "precise video cut keeps bitrate " + std::to_string(cut / 1000) + " of " + std::to_string(source / 1000));
        // رسالة opus في .oga تبقى opus بعد التحسين
        const auto opus = dir / "voice.opus";
        convert(wav, opus, ".opus", i18n);
        const auto oga = dir / "voice.oga";
        fs::copy_file(opus, oga, fs::copy_options::overwrite_existing);
        editor::EnhanceOptions level;
        level.normalize = true;
        const auto enhancedOga = dir / "voice_enhanced.oga";
        editor::enhanceFile(oga, enhancedOga, level, cancel, none, i18n);
        check(info(enhancedOga, AVMEDIA_TYPE_AUDIO).first == AV_CODEC_ID_OPUS, "oga opus stays opus");
    }
    // البيانات والغلاف
    {
        const auto copy = dir / "tags.mp3";
        fs::copy_file(mp3, copy, fs::copy_options::overwrite_existing);
        std::map<std::string, std::string> values = {{"title", "\xD8\xB9\xD9\x86\xD9\x88\xD8\xA7\xD9\x86"}, {"artist", "Artist"}};
        const fs::path cover = fs::path(argv[0]).parent_path() / "cover.png";
        const bool haveCover = fs::exists(cover);
        const auto coverText = cover.u8string();
        const std::string coverArg = haveCover ? std::string(coverText.begin(), coverText.end()) : std::string("keep");
        editor::writeTags(copy, values, coverArg, cancel, i18n);
        auto tags = editor::readTags(copy, i18n);
        check(tags.values["title"] == values["title"] && tags.values["artist"] == "Artist", "tags mp3");
        check(!haveCover || tags.hasCover, "cover mp3");
        if (haveCover) {
            editor::saveCover(copy, dir / "saved.png", i18n);
            check(fs::file_size(dir / "saved.png") == fs::file_size(cover), "saveCover");
            editor::writeTags(copy, values, "remove", cancel, i18n);
            check(!editor::readTags(copy, i18n).hasCover, "remove cover");
        }
        check(approx(editor::duration(copy, i18n), 30, 0.15), "tags keep audio");
        const auto copy4 = dir / "tags.m4a";
        fs::copy_file(m4a, copy4, fs::copy_options::overwrite_existing);
        editor::writeTags(copy4, values, "keep", cancel, i18n);
        tags = editor::readTags(copy4, i18n);
        check(tags.values["title"] == values["title"], "tags m4a");
        // المحول ينقل البيانات والغلاف
        const auto tagged = dir / "tagged.mp3";
        fs::copy_file(mp3, tagged, fs::copy_options::overwrite_existing);
        values["album"] = "Album";
        editor::writeTags(tagged, values, coverArg, cancel, i18n);
        for (const std::string ext : {".m4a", ".flac", ".ogg", ".opus", ".wav", ".mp3"}) {
            const auto converted = dir / ("converted_tags" + ext);
            convert(tagged, converted, ext, i18n);
            const auto result = editor::readTags(converted, i18n);
            check(result.values.at("title") == values["title"] && result.values.at("artist") == "Artist" &&
                      result.values.at("album") == "Album",
                  "converter keeps tags " + ext);
            if (haveCover && (ext == ".m4a" || ext == ".flac" || ext == ".mp3")) {
                check(result.hasCover, "converter keeps cover " + ext);
            }
            check(approx(editor::duration(converted, i18n), 30, 0.2), "converted length " + ext);
        }
        // وبجودة مختارة (إعادة ترميز لا نسخ)
        {
            converter::Job job;
            job.input = tagged;
            job.output = dir / "converted_tags_96.mp3";
            job.extension = ".mp3";
            job.audioBitrate = 96000;
            converter::convertFile(job, {}, cancel, i18n);
            const auto result = editor::readTags(job.output, i18n);
            check(result.values.at("title") == values["title"] && (!haveCover || result.hasCover),
                  "converter re-encode keeps tags and cover");
        }
    }
        // تحويل فيديو متغيّر الإيقاع وصوته متأخر: كل إطار في موعده والصوت في مكانه
        {
            const fs::path vfr = dir / "vfr_late_audio.mkv";
            writeVfrVideo(vfr);
            for (const std::string ext : {".avi", ".webm", ".mp4"}) {
                converter::Job job;
                job.input = vfr;
                job.output = dir / ("vfr_converted" + ext);
                job.extension = ext;
                job.video = true;
                job.videoBitrate = 2000000;
                converter::convertFile(job, {}, cancel, i18n);
                const auto report = inspectSync(job.output, {2.1, 4.9, 7.1, 9.5});
                // الإطار المعروض عند 2.1 رقمه 10، وعند 4.9 رقمه 24، وعند 7.1 رقمه 77، وعند 9.5 رقمه 137
                const auto frameNear = [&](double moment, int expected) {
                    const auto found = report.lumaAt.find(moment);
                    const int value = found == report.lumaAt.end() ? -1 : found->second;
                    check(std::abs(value - expected) <= 4,
                          "vfr " + ext + " frame at " + std::to_string(moment) + " luma " + std::to_string(value) +
                              " expected " + std::to_string(expected));
                };
                frameNear(2.1, 16 + 10);
                frameNear(4.9, 16 + 24);
                frameNear(7.1, 16 + 77);
                frameNear(9.5, 16 + 137);
                check(approx(report.audioOnset, 1.0, 0.1), "late audio stays late " + ext + ": " + std::to_string(report.audioOnset));
                check(approx(report.videoEnd, 9.96, 0.2), "vfr video length " + ext + ": " + std::to_string(report.videoEnd));
            }
            // حجم مخصص: بكسل مربع
            converter::Job job;
            job.input = vfr;
            job.output = dir / "vfr_scaled.mp4";
            job.extension = ".mp4";
            job.video = true;
            job.width = 640;
            job.height = 360;
            converter::convertFile(job, {}, cancel, i18n);
            const auto report = inspectSync(job.output, {7.1});
            check(report.width == 640 && report.height == 360, "custom size 640x360");
            check(report.sar.num == report.sar.den || report.sar.num == 0, "custom size square pixels " +
                                                       std::to_string(report.sar.num) + ":" + std::to_string(report.sar.den));
            check(std::abs((report.lumaAt.count(7.1) ? report.lumaAt.at(7.1) : -100) - (16 + 77)) <= 4, "scaled frame in place");
        }
    } catch (const std::exception& error) {
        std::cout << "EXCEPTION " << error.what() << std::endl;
        ++failures;
    }
    std::cout << (failures ? "FAILURES: " + std::to_string(failures) : std::string("ALL PASSED")) << "\n";
    return failures ? 1 : 0;
}
