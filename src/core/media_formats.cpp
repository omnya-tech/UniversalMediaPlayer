#include "core/media_formats.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>

namespace ump::media_formats {

const std::vector<AudioFormat>& audioFormats() {
    static const std::vector<AudioFormat> list = {
#define UMP_AUDIO_FORMAT(ext, codec, container, bitrate, rate, channels, strict) \
    {ext, codec, container, bitrate, rate, channels, strict != 0},
#include "core/media_formats.inc"
#undef UMP_AUDIO_FORMAT
    };
    return list;
}

const std::vector<VideoFormat>& videoFormats() {
    static const std::vector<VideoFormat> list = {
#define UMP_VIDEO_FORMAT(ext, vcodec, acodec, container, pix, bitrate, rate, strict) \
    {ext, vcodec, acodec, container, pix, bitrate, rate, strict != 0},
#include "core/media_formats.inc"
#undef UMP_VIDEO_FORMAT
    };
    return list;
}

namespace {

const std::map<std::string, std::vector<long long>>& bitrateTable() {
    static const std::map<std::string, std::vector<long long>> table = {
#define UMP_BITRATES(codec, ...) {codec, std::vector<long long> __VA_ARGS__},
#include "core/media_formats.inc"
#undef UMP_BITRATES
    };
    return table;
}

const std::map<std::string, std::vector<int>>& sampleRateTable() {
    static const std::map<std::string, std::vector<int>> table = {
#define UMP_SAMPLE_RATES(codec, ...) {codec, std::vector<int> __VA_ARGS__},
#include "core/media_formats.inc"
#undef UMP_SAMPLE_RATES
    };
    return table;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// مرمّزات سقفها لكل قناة لا للملف كله
long long highestBitrate(const std::string& codec, int channels) {
    const auto options = bitrateOptions(codec);
    if (options.empty()) {
        return 0;
    }
    long long ceiling = options.back();
    if (codec == "libopus") {
        ceiling = std::min(ceiling, 256000LL * std::max(1, channels));
    }
    long long best = options.front();
    for (const long long value : options) {
        if (value <= ceiling) {
            best = value;
        }
    }
    return best;
}

}  // namespace

const AudioFormat* audioFormat(const std::string& extension) {
    const std::string wanted = lower(extension);
    for (const auto& format : audioFormats()) {
        if (format.extension == wanted) {
            return &format;
        }
    }
    return nullptr;
}

const VideoFormat* videoFormat(const std::string& extension) {
    const std::string wanted = lower(extension);
    for (const auto& format : videoFormats()) {
        if (format.extension == wanted) {
            return &format;
        }
    }
    return nullptr;
}

std::vector<std::string> extensions(bool video) {
    std::vector<std::string> list;
    if (video) {
        for (const auto& format : videoFormats()) {
            list.push_back(format.extension);
        }
    } else {
        for (const auto& format : audioFormats()) {
            list.push_back(format.extension);
        }
    }
    std::sort(list.begin(), list.end());
    return list;
}

std::string audioCodecFor(const std::string& extension, bool video) {
    if (video) {
        const auto* format = videoFormat(extension);
        return format ? format->audioCodec : std::string();
    }
    const auto* format = audioFormat(extension);
    return format ? format->codec : std::string();
}

bool targetSupportsAudio(const std::string& extension, bool video) {
    if (!video) {
        return true;
    }
    const auto* format = videoFormat(extension);
    return format && !format->audioCodec.empty();
}

bool crfSupported(const std::string& videoCodec) {
    return videoCodec == "libx264" || videoCodec == "libx265" || videoCodec == "libvpx-vp9" ||
           videoCodec == "libsvtav1";
}

std::vector<long long> bitrateOptions(const std::string& codec) {
    const auto found = bitrateTable().find(codec);
    return found == bitrateTable().end() ? std::vector<long long>() : found->second;
}

std::vector<int> sampleRateOptions(const std::string& codec) {
    const auto found = sampleRateTable().find(codec);
    return found == sampleRateTable().end() ? std::vector<int>() : found->second;
}

long long closestBitrate(const std::vector<long long>& options, long long wanted) {
    if (options.empty()) {
        return wanted > 0 ? wanted : 192000;
    }
    if (wanted <= 0) {
        return options.back();
    }
    long long best = options.front();
    for (const long long value : options) {
        if (std::llabs(value - wanted) < std::llabs(best - wanted)) {
            best = value;
        }
    }
    return best;
}

long long smartBitrate(const std::string& codec, long long stored, int channels, const std::string& sourceCodec,
                       long long sourceBitrate) {
    const long long ceiling = highestBitrate(codec, channels);
    long long resolved = stored;
    if (!stored) {
        resolved = ceiling;
    } else if (ceiling && stored > ceiling) {
        resolved = ceiling;
    }
    if (stored || !resolved || !sourceBitrate) {
        return resolved;
    }
    // «أعلى جودة» من أصل بفقد تقف عند أقرب معدل يحفظ جودته
    static const std::set<std::string> lossy = {"mp3", "mp3float", "mp2", "mp2float", "aac", "aac_fixed", "vorbis",
                                                "libvorbis", "opus", "libopus", "wmav1", "wmav2", "ac3", "eac3",
                                                "amrnb", "amr_nb", "real_144", "cook", "atrac3", "dts", "dca"};
    if (!lossy.count(sourceCodec)) {
        return resolved;
    }
    for (const long long value : bitrateOptions(codec)) {
        if (value >= sourceBitrate) {
            return std::min(resolved, value);
        }
    }
    return resolved;
}

int supportedSampleRate(const std::string& codec, int wanted) {
    const auto options = sampleRateOptions(codec);
    if (options.empty() || !wanted || std::find(options.begin(), options.end(), wanted) != options.end()) {
        return wanted;
    }
    int best = 0;
    for (const int rate : options) {
        if (rate <= wanted) {
            best = std::max(best, rate);
        }
    }
    return best ? best : *std::min_element(options.begin(), options.end());
}

}  // namespace ump::media_formats
