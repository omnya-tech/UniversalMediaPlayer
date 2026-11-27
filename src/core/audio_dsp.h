#pragma once

#include <complex>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// معالجة صوت المسجّل. الكتلة عينات float متداخلة القنوات بين -1 و1 (قيمة
// العينة الصحيحة مقسومة على أقصى قيمة لعمق البت).
namespace ump::dsp {

struct Block {
    std::vector<float> data;  // متداخلة: إطار بعد إطار
    int channels = 1;
    std::size_t frames() const { return channels > 0 ? data.size() / static_cast<std::size_t>(channels) : 0; }
    bool empty() const { return data.empty(); }
};

// سلسلة فلاتر FFmpeg (core/audio_filters.FilterChain): [(الاسم، المعاملات)].
// outRate يغيّر المعدل في آخرها. الفلاتر قد تحتجز عينات يُخرجها flush.
class FilterChain {
public:
    FilterChain(int sampleRate, int channels, const std::vector<std::pair<std::string, std::string>>& filters,
                int outRate = 0);
    ~FilterChain();
    FilterChain(const FilterChain&) = delete;
    FilterChain& operator=(const FilterChain&) = delete;
    Block push(const Block& block);
    Block flush();

private:
    Block pull();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// رفع طبقة الصوت أو خفضها بأنصاف الدرجات والسرعة كما هي (Signalsmith Stretch):
// يعمل على ترددات الصوت لا على قطع منه تُلصق متداخلة، فلا يخرج بنبرة الروبوت
// التي تتركها asetrate مع atempo. الناتج بطول الداخل نفسه بالضبط.
// keepFormants: رنّات الحلق والفم (طابع الصوت) تبقى مكانها، فيعلو الصوت أو ينخفض
// ويبقى صوت الشخص نفسه، لا رفيعًا كالطفل ولا غليظًا.
class PitchShifter {
public:
    PitchShifter(int sampleRate, int channels, double semitones, bool keepFormants = true);
    ~PitchShifter();
    PitchShifter(const PitchShifter&) = delete;
    PitchShifter& operator=(const PitchShifter&) = delete;
    Block push(const Block& block);
    Block flush();

private:
    Block run(const float* interleaved, int frames, bool silence);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// تقليل الضوضاء الثابتة بمرشح Wiener في مجال التردد (core/voice_enhance.NoiseReducer).
class NoiseReducer {
public:
    NoiseReducer(int sampleRate, int channels);
    Block process(const Block& block);
    Block flush();

private:
    std::vector<float> gains(const std::vector<float>& power);
    void frame(const float* block, std::vector<float>& out);

    int sampleRate_;
    int channels_;
    int n_;
    int hop_;
    std::vector<float> window_;
    float gainFloor_;
    int subLength_;
    float maxRise_;
    std::vector<float> pending_;
    std::vector<float> overlap_;
    long long samplesIn_ = 0;
    long long samplesOut_ = 0;
    std::vector<float> power_;
    std::vector<float> noise_;
    std::vector<float> currentMin_;
    std::deque<std::vector<float>> subMinima_;
    int subCount_ = 0;
    std::vector<float> previousSnr_;
    std::vector<std::complex<float>> spectrum_;
};

// تحسين صوت المايكروفون: «clean» تنقية (حذف ما تحت 80 هرتز ومحدد ناعم)،
// و«denoise» معها تقليل الضوضاء.
class VoiceEnhancer {
public:
    VoiceEnhancer(int sampleRate, int channels, const std::string& level);
    static bool isActive(const std::string& level);
    Block process(const Block& block);
    Block flush();

private:
    FilterChain highpass_;
    std::unique_ptr<NoiseReducer> denoiser_;
    FilterChain limiter_;
    bool used_ = false;
};

// التسجيل عند الكلام فقط (core/voice_gate.py).
class VoiceGate {
public:
    VoiceGate(int sampleRate, const std::string& level, double pause);
    static bool isActive(const std::string& level);
    // ما يُكتب من الكتلة: كلها، أو معها ما سبقها، أو لا شيء.
    Block process(const Block& block);
    double skippedSeconds() const { return static_cast<double>(skippedSamples_) / sampleRate_; }

private:
    double floorDb(double level, std::size_t samples);

    int sampleRate_;
    double minDb_;
    double marginDb_;
    long long hang_;
    long long preroll_;
    bool active_ = false;
    long long quiet_ = 0;
    std::deque<Block> waiting_;
    long long skippedSamples_ = 0;
    std::size_t bucketSize_;
    std::deque<double> buckets_;
    std::optional<double> bucketMin_;
    std::size_t bucketFill_ = 0;
};

// موازنة مستوى مسار في التسجيل المدمج (core/level_balance.TrackBalancer).
class TrackBalancer {
public:
    double update(const Block& block, int sampleRate);

private:
    double gain_ = 1.0;
};

double rmsOf(const Block& block);
double peakOf(const Block& block);

// فحص المايكروفون من تسجيل قصير (core/mic_check.py).
struct MicVerdict {
    std::string code;  // ok وclipping وtoo_low وsilent
    double peak = 0;
    double rms = 0;
    int clipEvents = 0;
    double clipPercent = 0;
};
MicVerdict analyseMic(const std::vector<float>& samples, int clipEvents);

}  // namespace ump::dsp
