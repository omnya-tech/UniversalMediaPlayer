#include "core/media_probe.h"

extern "C" {
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <tuple>

#include "app/paths.h"
#include "core/formats.h"

namespace ump::media_probe {
namespace {

enum class Kind { None, Audio, Video };
struct Result {
    Kind kind = Kind::None;
    std::string format;
    int audioChannels = 0;
};

const std::set<std::string> kNonMediaExtensions = {
    ".txt",  ".log",  ".ini",  ".cfg",  ".json", ".xml",  ".html", ".htm", ".css", ".js",     ".py",
    ".md",   ".csv",  ".tsv",  ".rtf",  ".doc",  ".docx", ".xls",  ".xlsx", ".ppt", ".pptx",   ".odt",
    ".ods",  ".odp",  ".pdf",  ".epub", ".chm",  ".jpg",  ".jpeg", ".png", ".bmp", ".gif",    ".tif",
    ".tiff", ".webp", ".ico",  ".svg",  ".heic", ".psd",  ".raw",  ".zip", ".rar", ".7z",     ".tar",
    ".gz",   ".bz2",  ".xz",   ".iso",  ".cab",  ".exe",  ".dll",  ".msi", ".bat", ".cmd",    ".ps1",
    ".lnk",  ".sys",  ".tmp",  ".srt",  ".ass",  ".ssa",  ".sub",  ".vtt", ".lrc", ".nfo",    ".cue",
    ".sfv",  ".md5",  ".m3u",  ".m3u8", ".pls",  ".db",   ".dat_old", ".torrent", ".url"};

const std::set<std::string> kNonMediaFormats = {"tty", "image2", "srt", "ass", "webvtt", "subviewer",
                                                "microdvd", "lrc", "ico", "apng", "gif", "webp"};

std::mutex cacheMutex;
std::map<std::tuple<std::string, long long, unsigned long long>, Result> cache;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool knownExtension(const std::string& ext) {
    return formats::isAudioExtension(ext) || formats::isVideoExtension(ext);
}

Result probeUncached(const std::string& path) {
    Result result;
    {
        std::ifstream file(paths::pathFromUtf8(path), std::ios::binary);
        unsigned char head[4096] = {};
        file.read(reinterpret_cast<char*>(head), sizeof(head));
        if (!looksLikeMediaBytes(head, static_cast<std::size_t>(file.gcount()))) {
            return result;
        }
    }
    AVFormatContext* context = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "probesize", "1000000", 0);
    av_dict_set(&options, "analyzeduration", "2000000", 0);
    const int opened = avformat_open_input(&context, path.c_str(), nullptr, &options);
    av_dict_free(&options);
    if (opened < 0) {
        return result;
    }
    avformat_find_stream_info(context, nullptr);
    std::string name = context->iformat && context->iformat->name ? context->iformat->name : "";
    name = name.substr(0, name.find(','));
    const bool pipe = name.size() > 5 && name.compare(name.size() - 5, 5, "_pipe") == 0;
    if (!kNonMediaFormats.count(name) && !pipe) {
        bool audio = false;
        bool video = false;
        for (unsigned i = 0; i < context->nb_streams; ++i) {
            const AVStream* stream = context->streams[i];
            if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                if (!audio) {
                    result.audioChannels = stream->codecpar->ch_layout.nb_channels;
                }
                audio = true;
            } else if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
                       !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
                video = true;
            }
        }
        // الصورة الثابتة فيديو بلا مدة؛ والفيديو الحقيقي له مدة
        video = video && context->duration > 0;
        result.kind = video ? Kind::Video : audio ? Kind::Audio : Kind::None;
        result.format = result.kind == Kind::None ? std::string() : name;
    }
    avformat_close_input(&context);
    return result;
}

Result probe(const std::string& path) {
    std::error_code error;
    const auto fsPath = paths::pathFromUtf8(path);
    const auto size = std::filesystem::file_size(fsPath, error);
    if (error) {
        return {};
    }
    const auto stamp = std::filesystem::last_write_time(fsPath, error);
    const auto key = std::make_tuple(lower(path), error ? 0LL : static_cast<long long>(stamp.time_since_epoch().count()),
                                     static_cast<unsigned long long>(size));
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        const auto found = cache.find(key);
        if (found != cache.end()) {
            return found->second;
        }
    }
    const Result result = probeUncached(path);
    std::lock_guard<std::mutex> lock(cacheMutex);
    cache[key] = result;
    return result;
}

}  // namespace

bool looksLikeMediaBytes(const unsigned char* head, std::size_t size) {
    struct Signature {
        std::size_t offset;
        const char* bytes;
        std::size_t length;
    };
#define SIG(offset, text) {offset, text, sizeof(text) - 1}
    static const Signature signatures[] = {
        SIG(0, "ID3"), SIG(0, "fLaC"), SIG(0, "OggS"), SIG(0, "RIFF"), SIG(0, "RF64"), SIG(0, "FORM"),
        SIG(0, "caff"), SIG(0, "\x1a\x45\xdf\xa3"), SIG(0, "FLV"), SIG(0, "#!AMR"), SIG(0, "MAC "),
        SIG(0, "wvpk"), SIG(0, ".snd"), SIG(0, ".RMF"), SIG(0, "TTA1"), SIG(0, "MPCK"), SIG(0, "MP+"),
        SIG(0, "DSD "), SIG(0, "FRM8"), SIG(0, "\x0bw"), SIG(0, "\x7f\xfe\x80\x01"),
        {0, "\x00\x00\x01", 3}, {0, "\x00\x00\x00\x01", 4},  // MPEG وH.264 الخام
        SIG(0, "riff"), SIG(0, "\x06\x0e+4"), SIG(0, "nut/multimedia"), SIG(0, ".ra\xfd"),
        {0, "\x1f\x07\x00", 3},                                 // DV
        SIG(0, "0&\xb2u\x8e" "f\xcf\x11"),                      // ASF: wma وwmv
        {0, "\xb7\xd8\x00 7I\xda\x11", 8},                      // WTV
        SIG(4, "ftyp"), SIG(4, "moov"), SIG(4, "mdat"), SIG(4, "wide"), SIG(4, "free"), SIG(4, "skip"),
    };
#undef SIG
    for (const auto& signature : signatures) {
        if (size >= signature.offset + signature.length &&
            std::memcmp(head + signature.offset, signature.bytes, signature.length) == 0) {
            return true;
        }
    }
    // MPEG-TS: بايت التزامن كل 188
    if (size > 400 && ((head[0] == 0x47 && head[188] == 0x47) || (head[4] == 0x47 && head[196] == 0x47))) {
        return true;
    }
    // MP3 بلا ID3: إطار يبدأ بـ 0xFFE بعد أصفار
    std::size_t start = 0;
    while (start < size && head[start] == 0) {
        ++start;
    }
    return size - start > 1 && head[start] == 0xFF && (head[start + 1] & 0xE0) == 0xE0;
}

bool isMediaFile(const std::string& path) {
    const std::string ext = lower(formats::extensionOf(path));
    if (knownExtension(ext)) {
        return true;
    }
    std::error_code error;
    if (kNonMediaExtensions.count(ext) || !std::filesystem::is_regular_file(paths::pathFromUtf8(path), error)) {
        return false;
    }
    return probe(path).kind != Kind::None;
}

bool hasVideo(const std::string& path) {
    const Result result = probe(path);
    if (result.kind != Kind::None) {
        return result.kind == Kind::Video;
    }
    return formats::isVideoExtension(lower(formats::extensionOf(path)));
}

int audioChannels(const std::string& path) { return probe(path).audioChannels; }

std::string formatLabel(const std::string& path) {
    std::string ext = lower(formats::extensionOf(path));
    std::string label;
    if (knownExtension(ext)) {
        label = ext.empty() ? std::string() : ext.substr(1);
    } else {
        const Result result = probe(path);
        label = !result.format.empty() ? result.format : (ext.empty() ? std::string() : ext.substr(1));
    }
    std::transform(label.begin(), label.end(), label.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return label;
}

}  // namespace ump::media_probe
