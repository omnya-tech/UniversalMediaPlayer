#pragma once

#include <memory>
#include <string>

#include "core/engine.h"

namespace ump {

// صوت مشغّل المحرر يمر من هنا بدل مخرج VLC: يُرقَّق أو يُضخَّم أثناء التشغيل
// (Signalsmith Stretch)، والدرجة تتغير فورًا بلا انقطاع لأن الصوت يمر دائمًا
// من المكتبة، حتى بلا تغيير. يخرج إلى جهاز الصوت المختار في البرنامج.
class LivePitch : public Engine::AudioTap {
public:
    // deviceId: معرّف جهاز الصوت من إعداد audio_device (فارغ: جهاز ويندوز الافتراضي)
    explicit LivePitch(const std::string& deviceId);
    ~LivePitch() override;
    LivePitch(const LivePitch&) = delete;
    LivePitch& operator=(const LivePitch&) = delete;

    // هل فُتح جهاز الصوت؟ وإلا يبقى VLC يخرج الصوت بنفسه.
    bool ready() const;
    // يفتح جهاز الصوت (من خيط النافذة، قبل التشغيل). false: تعذّر فتحه.
    bool start();
    void setPitch(double semitones, bool keepFormants);
    // رفع الصوت أو خفضه بالديسيبل على ما يُسمع، ومحدد يمنع التشوّه عند الرفع
    // (كما يُحفظ الملف: volume ثم alimiter)
    void setGain(double decibels);
    // ما بين ما يُسمع الآن وموضع VLC: تأخير المكتبة وما ينتظر في المخزن
    double latencySeconds() const;
    // ما خرج فعلًا إلى الجهاز منذ آخر قفزة أو فتح، بالثواني (للسجل)
    double heardSeconds() const;

    void play(const float* interleaved, unsigned frames) override;
    void pause(bool paused) override;
    void flush() override;
    void volume(float level, bool mute) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ump
