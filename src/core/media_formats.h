#pragma once

#include <string>
#include <vector>

// جداول صيغ الصوت والفيديو (core/formats.py)، من media_formats.inc المولَّد.
namespace ump::media_formats {

struct AudioFormat {
    std::string extension;
    std::string codec;
    std::string container;
    long long defaultBitrate = 0;
    int forceSampleRate = 0;
    int forceChannels = 0;
    bool strict = false;
};

struct VideoFormat {
    std::string extension;
    std::string videoCodec;
    std::string audioCodec;  // "" بلا صوت (GIF وغيرها)
    std::string container;
    std::string pixelFormat;
    long long defaultBitrate = 0;
    int forceSampleRate = 0;
    bool strict = false;
};

constexpr long long kHighestBitrate = 0;  // «أعلى جودة متاحة»

const std::vector<AudioFormat>& audioFormats();
const std::vector<VideoFormat>& videoFormats();
const AudioFormat* audioFormat(const std::string& extension);
const VideoFormat* videoFormat(const std::string& extension);
// الامتدادات مرتبة (get_supported_target_extensions).
std::vector<std::string> extensions(bool video);
// مرمّز الصوت للامتداد، أو "".
std::string audioCodecFor(const std::string& extension, bool video);
bool targetSupportsAudio(const std::string& extension, bool video);
bool crfSupported(const std::string& videoCodec);

std::vector<long long> bitrateOptions(const std::string& codec);
std::vector<int> sampleRateOptions(const std::string& codec);
long long closestBitrate(const std::vector<long long>& options, long long wanted);
// المعدل الفعلي من المحفوظ (0 أعلى ما يدعمه المرمّز)، و«أعلى جودة» ذكية من أصل بفقد.
long long smartBitrate(const std::string& codec, long long stored, int channels, const std::string& sourceCodec,
                       long long sourceBitrate);
int supportedSampleRate(const std::string& codec, int wanted);

}  // namespace ump::media_formats
