#include "core/audio_dsp.h"

#include <signalsmith-stretch/signalsmith-stretch.h>

extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace ump::dsp {
namespace {

constexpr double kPi = 3.14159265358979323846;

// FFT مركّبة بطول قوة للعدد 2 (Cooley-Tukey).
void fft(std::vector<std::complex<float>>& values, bool inverse) {
    const std::size_t n = values.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(values[i], values[j]);
        }
    }
    for (std::size_t length = 2; length <= n; length <<= 1) {
        const double angle = 2 * kPi / static_cast<double>(length) * (inverse ? 1 : -1);
        const std::complex<float> step(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)));
        for (std::size_t i = 0; i < n; i += length) {
            std::complex<float> w(1, 0);
            for (std::size_t k = 0; k < length / 2; ++k) {
                const auto u = values[i + k];
                const auto v = values[i + k + length / 2] * w;
                values[i + k] = u + v;
                values[i + k + length / 2] = u - v;
                w *= step;
            }
        }
    }
    if (inverse) {
        for (auto& value : values) {
            value /= static_cast<float>(n);
        }
    }
}

std::string layoutName(int channels) { return channels == 1 ? "mono" : "stereo"; }

}  // namespace

// ===================================================================== FilterChain

struct FilterChain::Impl {
    AVFilterGraph* graph = nullptr;
    AVFilterContext* source = nullptr;
    AVFilterContext* sink = nullptr;
    int sampleRate = 0;
    int channels = 1;
    long long pts = 0;
    bool flushed = false;
};

FilterChain::FilterChain(int sampleRate, int channels, const std::vector<std::pair<std::string, std::string>>& filters,
                         int outRate)
    : impl_(std::make_unique<Impl>()) {
    impl_->sampleRate = sampleRate;
    impl_->channels = channels;
    impl_->graph = avfilter_graph_alloc();
    const std::string layout = layoutName(channels);
    const std::string sourceArgs = "sample_rate=" + std::to_string(sampleRate) + ":sample_fmt=flt:channel_layout=" +
                                   layout + ":time_base=1/" + std::to_string(sampleRate);
    if (avfilter_graph_create_filter(&impl_->source, avfilter_get_by_name("abuffer"), "in", sourceArgs.c_str(), nullptr,
                                     impl_->graph) < 0) {
        throw std::runtime_error("abuffer");
    }
    AVFilterContext* previous = impl_->source;
    int index = 0;
    for (const auto& [name, args] : filters) {
        AVFilterContext* node = nullptr;
        const std::string label = name + std::to_string(index++);
        if (avfilter_graph_create_filter(&node, avfilter_get_by_name(name.c_str()), label.c_str(), args.c_str(),
                                         nullptr, impl_->graph) < 0 ||
            avfilter_link(previous, 0, node, 0) < 0) {
            throw std::runtime_error("filter " + name);
        }
        previous = node;
    }
    AVFilterContext* format = nullptr;
    const std::string formatArgs = "sample_fmts=flt:channel_layouts=" + layout +
                                   ":sample_rates=" + std::to_string(outRate > 0 ? outRate : sampleRate);
    if (avfilter_graph_create_filter(&format, avfilter_get_by_name("aformat"), "format", formatArgs.c_str(), nullptr,
                                     impl_->graph) < 0 ||
        avfilter_link(previous, 0, format, 0) < 0 ||
        avfilter_graph_create_filter(&impl_->sink, avfilter_get_by_name("abuffersink"), "out", nullptr, nullptr,
                                     impl_->graph) < 0 ||
        avfilter_link(format, 0, impl_->sink, 0) < 0 || avfilter_graph_config(impl_->graph, nullptr) < 0) {
        throw std::runtime_error("filter graph");
    }
}

FilterChain::~FilterChain() { avfilter_graph_free(&impl_->graph); }

Block FilterChain::push(const Block& block) {
    if (block.empty()) {
        return Block{{}, impl_->channels};
    }
    AVFrame* frame = av_frame_alloc();
    frame->format = AV_SAMPLE_FMT_FLT;
    frame->sample_rate = impl_->sampleRate;
    av_channel_layout_default(&frame->ch_layout, impl_->channels);
    frame->nb_samples = static_cast<int>(block.frames());
    frame->pts = impl_->pts;
    impl_->pts += frame->nb_samples;
    av_frame_get_buffer(frame, 0);
    std::memcpy(frame->data[0], block.data.data(), block.data.size() * sizeof(float));
    av_buffersrc_add_frame(impl_->source, frame);
    av_frame_free(&frame);
    return pull();
}

Block FilterChain::flush() {
    if (impl_->flushed) {
        return Block{{}, impl_->channels};
    }
    impl_->flushed = true;
    av_buffersrc_add_frame(impl_->source, nullptr);
    return pull();
}

Block FilterChain::pull() {
    Block out{{}, impl_->channels};
    AVFrame* frame = av_frame_alloc();
    while (av_buffersink_get_frame(impl_->sink, frame) >= 0) {
        const auto* samples = reinterpret_cast<const float*>(frame->data[0]);
        out.data.insert(out.data.end(), samples, samples + static_cast<std::size_t>(frame->nb_samples) * impl_->channels);
        av_frame_unref(frame);
    }
    av_frame_free(&frame);
    return out;
}

// ===================================================================== NoiseReducer

namespace {
constexpr double kReductionDb = 15.0;
constexpr double kFrameSeconds = 0.021;
constexpr double kSubWindowSeconds = 0.3;
constexpr std::size_t kSubWindows = 8;
constexpr float kBias = 2.0f;
constexpr double kRiseDbPerSecond = 6.0;
constexpr float kPowerSmoothing = 0.8f;
constexpr float kDecisionDirected = 0.98f;
}  // namespace

NoiseReducer::NoiseReducer(int sampleRate, int channels) : sampleRate_(sampleRate), channels_(channels) {
    n_ = 1 << static_cast<int>(std::lround(std::log2(sampleRate * kFrameSeconds)));
    hop_ = n_ / 2;
    window_.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i) {
        // sqrt(hanning(n + 1)[:n])
        const double hann = 0.5 - 0.5 * std::cos(2 * kPi * i / n_);
        window_[static_cast<std::size_t>(i)] = static_cast<float>(std::sqrt(hann));
    }
    gainFloor_ = static_cast<float>(std::pow(10.0, -kReductionDb / 20.0));
    const double framesPerSecond = static_cast<double>(sampleRate) / hop_;
    subLength_ = std::max(1, static_cast<int>(std::lround(kSubWindowSeconds * framesPerSecond)));
    maxRise_ = static_cast<float>(std::pow(10.0, kRiseDbPerSecond / 10.0 / framesPerSecond));
    overlap_.assign(static_cast<std::size_t>(n_ * channels_), 0.0f);
}

std::vector<float> NoiseReducer::gains(const std::vector<float>& power) {
    const std::size_t bins = power.size();
    if (power_.empty()) {
        power_ = power;
        currentMin_ = power;
        noise_.resize(bins);
        for (std::size_t i = 0; i < bins; ++i) {
            noise_[i] = std::max(power[i] * kBias, 1e-20f);
        }
        previousSnr_.assign(bins, 1.0f);
    }
    for (std::size_t i = 0; i < bins; ++i) {
        power_[i] = kPowerSmoothing * power_[i] + (1 - kPowerSmoothing) * power[i];
        currentMin_[i] = std::min(currentMin_[i], power_[i]);
    }
    if (++subCount_ >= subLength_) {
        subMinima_.push_back(currentMin_);
        while (subMinima_.size() > kSubWindows) {
            subMinima_.pop_front();
        }
        currentMin_ = power_;
        subCount_ = 0;
    }
    std::vector<float> result(bins);
    for (std::size_t i = 0; i < bins; ++i) {
        float tracked = currentMin_[i];
        for (const auto& minimum : subMinima_) {
            tracked = std::min(tracked, minimum[i]);
        }
        noise_[i] = std::max(std::min(tracked * kBias, noise_[i] * maxRise_), 1e-20f);
        const float snrNow = power[i] / noise_[i];
        const float prior = kDecisionDirected * previousSnr_[i] + (1 - kDecisionDirected) * std::max(snrNow - 1, 0.0f);
        const float gain = std::max(prior / (1 + prior), gainFloor_);
        previousSnr_[i] = gain * gain * snrNow;
        result[i] = gain;
    }
    return result;
}

void NoiseReducer::frame(const float* block, std::vector<float>& out) {
    const std::size_t n = static_cast<std::size_t>(n_);
    const std::size_t bins = n / 2 + 1;
    std::vector<std::vector<std::complex<float>>> spectra(static_cast<std::size_t>(channels_));
    std::vector<float> power(bins, 0.0f);
    for (int c = 0; c < channels_; ++c) {
        auto& spectrum = spectra[static_cast<std::size_t>(c)];
        spectrum.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            spectrum[i] = std::complex<float>(block[i * channels_ + c] * window_[i], 0);
        }
        fft(spectrum, false);
        for (std::size_t k = 0; k < bins; ++k) {
            power[k] += std::norm(spectrum[k]) / channels_;
        }
    }
    const auto gain = gains(power);
    out.assign(n * channels_, 0.0f);
    for (int c = 0; c < channels_; ++c) {
        auto& spectrum = spectra[static_cast<std::size_t>(c)];
        for (std::size_t k = 0; k < bins; ++k) {
            spectrum[k] *= gain[k];
        }
        for (std::size_t k = bins; k < n; ++k) {
            spectrum[k] = std::conj(spectrum[n - k]);  // الطيف الحقيقي متناظر
        }
        fft(spectrum, true);
        for (std::size_t i = 0; i < n; ++i) {
            out[i * channels_ + c] = spectrum[i].real() * window_[i];
        }
    }
}

Block NoiseReducer::process(const Block& block) {
    samplesIn_ += static_cast<long long>(block.frames());
    pending_.insert(pending_.end(), block.data.begin(), block.data.end());
    Block out{{}, channels_};
    const std::size_t frameValues = static_cast<std::size_t>(n_ * channels_);
    const std::size_t hopValues = static_cast<std::size_t>(hop_ * channels_);
    std::vector<float> filtered;
    std::size_t offset = 0;
    while (pending_.size() - offset >= frameValues) {
        frame(pending_.data() + offset, filtered);
        for (std::size_t i = 0; i < frameValues; ++i) {
            overlap_[i] += filtered[i];
        }
        out.data.insert(out.data.end(), overlap_.begin(), overlap_.begin() + static_cast<std::ptrdiff_t>(hopValues));
        std::move(overlap_.begin() + static_cast<std::ptrdiff_t>(hopValues), overlap_.end(), overlap_.begin());
        std::fill(overlap_.end() - static_cast<std::ptrdiff_t>(hopValues), overlap_.end(), 0.0f);
        offset += hopValues;
    }
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(offset));
    samplesOut_ += static_cast<long long>(out.frames());
    return out;
}

Block NoiseReducer::flush() {
    const long long remaining = samplesIn_ - samplesOut_;
    if (remaining <= 0) {
        return Block{{}, channels_};
    }
    Block silence{std::vector<float>(static_cast<std::size_t>(n_ * channels_), 0.0f), channels_};
    Block tail = process(silence);
    samplesIn_ -= n_;
    tail.data.resize(std::min(tail.data.size(), static_cast<std::size_t>(remaining * channels_)));
    return tail;
}

// ===================================================================== VoiceEnhancer

VoiceEnhancer::VoiceEnhancer(int sampleRate, int channels, const std::string& level)
    : highpass_(sampleRate, channels, {{"highpass", "f=80:poles=2"}, {"highpass", "f=80:poles=2"}}),
      limiter_(sampleRate, channels, {{"alimiter", "limit=0.95:level=false:attack=5:release=50"}}) {
    if (level == "denoise") {
        denoiser_ = std::make_unique<NoiseReducer>(sampleRate, channels);
    }
}

bool VoiceEnhancer::isActive(const std::string& level) { return level == "clean" || level == "denoise"; }

Block VoiceEnhancer::process(const Block& block) {
    used_ = true;
    if (block.empty()) {
        return block;
    }
    Block data = highpass_.push(block);
    if (denoiser_) {
        data = denoiser_->process(data);
    }
    return limiter_.push(data);
}

Block VoiceEnhancer::flush() {
    if (!used_) {
        return Block{};
    }
    Block data = highpass_.flush();
    if (denoiser_) {
        Block processed = denoiser_->process(data);
        Block tail = denoiser_->flush();
        processed.data.insert(processed.data.end(), tail.data.begin(), tail.data.end());
        data = processed;
    }
    Block out = limiter_.push(data);
    Block tail = limiter_.flush();
    out.data.insert(out.data.end(), tail.data.begin(), tail.data.end());
    return out;
}

// ===================================================================== VoiceGate

namespace {
struct Sensitivity {
    double minDb;
    double marginDb;
};
std::optional<Sensitivity> sensitivity(const std::string& level) {
    if (level == "high") {
        return Sensitivity{-55.0, 9.0};
    }
    if (level == "medium") {
        return Sensitivity{-48.0, 12.0};
    }
    if (level == "low") {
        return Sensitivity{-38.0, 16.0};
    }
    return std::nullopt;
}
}  // namespace

VoiceGate::VoiceGate(int sampleRate, const std::string& level, double pause) : sampleRate_(sampleRate) {
    const auto chosen = sensitivity(level).value_or(Sensitivity{-48.0, 12.0});
    minDb_ = chosen.minDb;
    marginDb_ = chosen.marginDb;
    if (pause != 1.0 && pause != 0.5 && pause != 0.25) {
        pause = 1.0;
    }
    const double prerollSeconds = std::min(0.3, pause / 2);
    hang_ = static_cast<long long>(sampleRate * (pause - prerollSeconds));
    preroll_ = static_cast<long long>(sampleRate * prerollSeconds);
    bucketSize_ = static_cast<std::size_t>(sampleRate * 0.1);
    buckets_.assign(60, minDb_ - marginDb_);
}

bool VoiceGate::isActive(const std::string& level) { return sensitivity(level).has_value(); }

double VoiceGate::floorDb(double level, std::size_t samples) {
    bucketMin_ = bucketMin_ ? std::min(*bucketMin_, level) : level;
    bucketFill_ += samples;
    if (bucketFill_ >= bucketSize_) {
        buckets_.push_back(*bucketMin_);
        if (buckets_.size() > 60) {
            buckets_.pop_front();
        }
        bucketMin_.reset();
        bucketFill_ = 0;
    }
    const double floor = *std::min_element(buckets_.begin(), buckets_.end());
    return bucketMin_ ? std::min(floor, *bucketMin_) : floor;
}

Block VoiceGate::process(const Block& block) {
    const double rms = rmsOf(block);
    const double level = block.empty() ? -120.0 : 20 * std::log10(std::max(rms, 1e-6));
    const double floor = floorDb(level, block.frames());
    const bool speech = level > std::max(minDb_, floor + marginDb_);
    if (speech) {
        quiet_ = 0;
        if (active_) {
            return block;
        }
        active_ = true;
        Block out{{}, block.channels};
        for (const auto& waiting : waiting_) {
            out.data.insert(out.data.end(), waiting.data.begin(), waiting.data.end());
        }
        waiting_.clear();
        out.data.insert(out.data.end(), block.data.begin(), block.data.end());
        return out;
    }
    if (active_) {
        quiet_ += static_cast<long long>(block.frames());
        if (quiet_ <= hang_) {
            return block;
        }
        active_ = false;
    }
    waiting_.push_back(block);
    const auto total = [&] {
        long long sum = 0;
        for (const auto& item : waiting_) {
            sum += static_cast<long long>(item.frames());
        }
        return sum;
    };
    while (!waiting_.empty() && total() - static_cast<long long>(waiting_.front().frames()) >= preroll_) {
        skippedSamples_ += static_cast<long long>(waiting_.front().frames());
        waiting_.pop_front();
    }
    return Block{{}, block.channels};
}

// ===================================================================== TrackBalancer

double TrackBalancer::update(const Block& block, int sampleRate) {
    // كل مسار إلى -18 ديسيبل، بلا تضخيم للسكوت، وبتنعيم نصف ثانية
    const double rms = rmsOf(block);
    if (block.empty() || rms <= 0) {
        return gain_;
    }
    const double level = 20.0 * std::log10(rms);
    if (level < -50.0) {
        return gain_;
    }
    const double wanted = std::clamp(std::pow(10.0, (-18.0 - level) / 20.0), 0.25, 4.0);
    const double step = sampleRate > 0 ? 1.0 - std::exp(-(static_cast<double>(block.frames()) / sampleRate) / 0.5) : 1.0;
    gain_ += (wanted - gain_) * std::clamp(step, 0.0, 1.0);
    return gain_;
}

double rmsOf(const Block& block) {
    if (block.empty()) {
        return 0;
    }
    double sum = 0;
    for (const float value : block.data) {
        sum += static_cast<double>(value) * value;
    }
    return std::sqrt(sum / static_cast<double>(block.data.size()));
}

double peakOf(const Block& block) {
    double peak = 0;
    for (const float value : block.data) {
        peak = std::max(peak, static_cast<double>(std::fabs(value)));
    }
    return peak;
}

MicVerdict analyseMic(const std::vector<float>& samples, int clipEvents) {
    MicVerdict verdict;
    verdict.clipEvents = clipEvents;
    if (samples.empty()) {
        verdict.code = "silent";
        return verdict;
    }
    double sum = 0;
    std::size_t clipped = 0;
    for (const float value : samples) {
        const double magnitude = std::fabs(value);
        verdict.peak = std::max(verdict.peak, magnitude);
        sum += magnitude * magnitude;
        clipped += magnitude >= 0.976 ? 1 : 0;
    }
    verdict.rms = std::sqrt(sum / static_cast<double>(samples.size()));
    verdict.clipPercent = static_cast<double>(clipped) / static_cast<double>(samples.size()) * 100.0;
    if (verdict.rms < 0.002) {
        verdict.code = "silent";
    } else if (clipEvents > 0 && verdict.clipPercent >= 0.01) {
        verdict.code = "clipping";
    } else if (verdict.rms < 0.02 || verdict.peak < 0.35) {
        verdict.code = "too_low";
    } else {
        verdict.code = "ok";
    }
    return verdict;
}

// ===================================================================== طبقة الصوت

struct PitchShifter::Impl {
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    int channels = 1;
    long long skip = 0;      // تأخير المكتبة: أول ما يخرج منها قبل الصوت الحقيقي
    long long fed = 0;       // ما دخل من الصوت الحقيقي
    long long emitted = 0;   // ما خرج منه بعد التأخير
    std::vector<std::vector<float>> in;
    std::vector<std::vector<float>> out;
};

PitchShifter::PitchShifter(int sampleRate, int channels, double semitones, bool keepFormants)
    : impl_(std::make_unique<Impl>()) {
    impl_->channels = std::max(1, channels);
    impl_->stretch.presetDefault(impl_->channels, static_cast<float>(sampleRate));
    // حد النغمية الموصى به للكلام: ما فوق 8 كيلوهرتز يُنقل كما هو بلا تنغيم
    impl_->stretch.setTransposeSemitones(static_cast<float>(semitones), 8000.0f / static_cast<float>(sampleRate));
    if (keepFormants) {
        // الطابع لا يتحرك مع الطبقة، والمكتبة تقدّر طبقة الصوت الأساسية بنفسها
        impl_->stretch.setFormantFactor(1.0f, true);
        impl_->stretch.setFormantBase(0.0f);
    }
    impl_->skip = impl_->stretch.inputLatency() + impl_->stretch.outputLatency();
    impl_->in.assign(static_cast<std::size_t>(impl_->channels), {});
    impl_->out.assign(static_cast<std::size_t>(impl_->channels), {});
}

PitchShifter::~PitchShifter() = default;

Block PitchShifter::run(const float* interleaved, int frames, bool silence) {
    Impl& d = *impl_;
    const auto count = static_cast<std::size_t>(frames);
    for (int c = 0; c < d.channels; ++c) {
        auto& channel = d.in[static_cast<std::size_t>(c)];
        channel.assign(count, 0.0f);
        if (!silence) {
            for (std::size_t i = 0; i < count; ++i) {
                channel[i] = interleaved[i * static_cast<std::size_t>(d.channels) + static_cast<std::size_t>(c)];
            }
        }
        d.out[static_cast<std::size_t>(c)].assign(count, 0.0f);
    }
    d.stretch.process(d.in, frames, d.out, frames);
    Block block{{}, d.channels};
    block.data.reserve(count * static_cast<std::size_t>(d.channels));
    for (std::size_t i = 0; i < count; ++i) {
        // التأخير أولًا، ثم لا يزيد الناتج عن طول الداخل
        if (d.skip > 0) {
            --d.skip;
            continue;
        }
        if (d.emitted >= d.fed) {
            break;
        }
        for (int c = 0; c < d.channels; ++c) {
            block.data.push_back(d.out[static_cast<std::size_t>(c)][i]);
        }
        ++d.emitted;
    }
    return block;
}

Block PitchShifter::push(const Block& block) {
    const int frames = static_cast<int>(block.frames());
    if (frames <= 0) {
        return Block{{}, impl_->channels};
    }
    impl_->fed += frames;
    return run(block.data.data(), frames, false);
}

Block PitchShifter::flush() {
    // سكوت بطول التأخير يُخرج آخر الصوت الحقيقي من المكتبة
    Block result{{}, impl_->channels};
    long long left = impl_->stretch.inputLatency() + impl_->stretch.outputLatency() + 1;
    while (left > 0 && impl_->emitted < impl_->fed) {
        const int frames = static_cast<int>(std::min<long long>(left, 4096));
        Block part = run(nullptr, frames, true);
        result.data.insert(result.data.end(), part.data.begin(), part.data.end());
        left -= frames;
    }
    return result;
}

}  // namespace ump::dsp
