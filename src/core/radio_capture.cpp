#include "core/radio_capture.h"

#include <windows.h>
#include <bcrypt.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mathematics.h>
}

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <regex>
#include <thread>

#include <nlohmann/json.hpp>

#include "app/logging.h"
#include "app/paths.h"
#include "core/arabic_text.h"
#include "core/http_stream.h"
#include "core/radio_links.h"

namespace ump::radio_capture {
namespace {

constexpr int kOpenTimeoutSeconds = 15;
constexpr int kReadTimeoutSeconds = 30;
constexpr int kMaxBackoffSeconds = 60;
constexpr int kIoBufferSize = 32768;

// بث لا يُحفظ بهذه الطريقة أصلًا (HLS): إعادة المحاولة لن تغيّر شيئًا
struct UnsupportedStream : std::runtime_error {
    using std::runtime_error::runtime_error;
};

double now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool endsWith(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string sha1Hex16(const std::string& text) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    unsigned char digest[20] = {};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0) {
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())),
                           static_cast<ULONG>(text.size()), 0);
            BCryptFinishHash(hash, digest, sizeof(digest), 0);
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    std::string result;
    char hex[3] = {};
    for (int i = 0; i < 8; ++i) {
        std::snprintf(hex, sizeof(hex), "%02x", digest[i]);
        result += hex;
    }
    return result;
}

// ترميز الإذاعة: (صيغة الملف عند FFmpeg، الامتداد)
std::pair<const char*, const char*> containerFor(const std::string& codec) {
    if (codec == "mp3") {
        return {"mp3", ".mp3"};
    }
    if (codec == "aac") {
        return {"adts", ".aac"};
    }
    if (codec == "opus") {
        return {"ogg", ".opus"};
    }
    if (codec == "vorbis") {
        return {"ogg", ".ogg"};
    }
    if (codec == "flac") {
        return {"flac", ".flac"};
    }
    return {"matroska", ".mka"};
}

double fileModified(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return 0;
    }
    ULARGE_INTEGER value{};
    value.LowPart = data.ftLastWriteTime.dwLowDateTime;
    value.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return (static_cast<double>(value.QuadPart) - 116444736000000000.0) / 1e7;
}

std::string segmentName(double when) {
    const std::time_t value = static_cast<std::time_t>(when);
    std::tm moment{};
    localtime_s(&moment, &value);
    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y%m%d-%H%M%S", &moment);
    return text;
}

// أول رابط في قائمة m3u أو pls.
std::string playlistTarget(const std::string& text) {
    std::size_t start = 0;
    while (start < text.size()) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = arabic::join(arabic::split(text.substr(start, end - start)));
        start = end + 1;
        if (lower(line).rfind("file", 0) == 0 && line.find('=') != std::string::npos) {
            line = arabic::join(arabic::split(line.substr(line.find('=') + 1)));
        }
        const std::string lowered = lower(line);
        if ((lowered.rfind("http://", 0) == 0 || lowered.rfind("https://", 0) == 0) &&
            line.find(' ') == std::string::npos) {
            return line;
        }
    }
    return {};
}

struct FormatCloser {
    void operator()(AVFormatContext* context) const {
        if (context) {
            avformat_close_input(&context);
        }
    }
};

// ملف خرج يُكتب بنسخ الحزم كما هي.
class Output {
public:
    bool open(const std::filesystem::path& path, const AVStream* source) {
        close();
        const std::string codec = avcodec_get_name(source->codecpar->codec_id);
        const auto [format, extension] = containerFor(codec);
        (void)extension;
        const std::string utf8 = paths::pathToUtf8(path);
        if (avformat_alloc_output_context2(&context_, nullptr, format, utf8.c_str()) < 0 || !context_) {
            return false;
        }
        stream_ = avformat_new_stream(context_, nullptr);
        if (!stream_ || avcodec_parameters_copy(stream_->codecpar, source->codecpar) < 0) {
            close();
            return false;
        }
        stream_->codecpar->codec_tag = 0;
        stream_->time_base = source->time_base;
        if (avio_open(&context_->pb, utf8.c_str(), AVIO_FLAG_WRITE) < 0) {
            close();
            return false;
        }
        if (avformat_write_header(context_, nullptr) < 0) {
            close();
            return false;
        }
        headerWritten_ = true;
        return true;
    }

    bool isOpen() const { return context_ != nullptr; }

    // حزمة بأوقات في قاعدة زمن الدخل sourceBase.
    void write(AVPacket* packet, AVRational sourceBase) {
        av_packet_rescale_ts(packet, sourceBase, stream_->time_base);
        packet->stream_index = stream_->index;
        packet->pos = -1;
        av_write_frame(context_, packet);
    }

    void close() {
        if (context_) {
            if (headerWritten_) {
                av_write_trailer(context_);
            }
            if (context_->pb) {
                avio_closep(&context_->pb);
            }
            avformat_free_context(context_);
        }
        context_ = nullptr;
        stream_ = nullptr;
        headerWritten_ = false;
    }

    ~Output() { close(); }

private:
    AVFormatContext* context_ = nullptr;
    AVStream* stream_ = nullptr;
    bool headerWritten_ = false;
};

}  // namespace

// ===================================================================== المقاطع

std::filesystem::path stationFolder(const std::filesystem::path& root, const std::string& url) {
    return root / arabic::widen(sha1Hex16(url));
}

void writeStationInfo(const std::filesystem::path& folder, const std::string& url, const std::string& name) {
    std::filesystem::create_directories(folder);
    nlohmann::ordered_json data = {{"url", url}, {"name", name}};
    std::ofstream out(folder / L"station.json", std::ios::binary | std::ios::trunc);
    out << data.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
}

std::pair<std::string, std::string> readStationInfo(const std::filesystem::path& folder) {
    std::ifstream in(folder / L"station.json", std::ios::binary);
    if (!in) {
        return {};
    }
    try {
        const auto data = nlohmann::json::parse(in);
        return {data.value("url", std::string()), data.value("name", std::string())};
    } catch (const std::exception&) {
        return {};
    }
}

std::vector<Segment> segments(const std::filesystem::path& folder, bool live) {
    static const std::wregex pattern(LR"(^(\d{8})-(\d{6})(\.\w+)$)");
    std::vector<Segment> found;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        const std::wstring name = entry.path().filename().wstring();
        std::wsmatch match;
        if (!std::regex_match(name, match, pattern)) {
            continue;
        }
        const std::wstring date = match[1].str();
        const std::wstring clock = match[2].str();
        std::tm moment{};
        moment.tm_year = std::stoi(date.substr(0, 4)) - 1900;
        moment.tm_mon = std::stoi(date.substr(4, 2)) - 1;
        moment.tm_mday = std::stoi(date.substr(6, 2));
        moment.tm_hour = std::stoi(clock.substr(0, 2));
        moment.tm_min = std::stoi(clock.substr(2, 2));
        moment.tm_sec = std::stoi(clock.substr(4, 2));
        moment.tm_isdst = -1;
        const std::time_t start = std::mktime(&moment);
        const double end = fileModified(entry.path());
        if (start > 0 && end > static_cast<double>(start)) {
            found.push_back({entry.path(), static_cast<double>(start), end});
        }
    }
    std::sort(found.begin(), found.end(), [](const Segment& a, const Segment& b) { return a.start < b.start; });
    if (live && !found.empty()) {
        found.back().end = std::max(found.back().end, now());
    }
    for (std::size_t i = 0; i + 1 < found.size(); ++i) {
        found[i].end = std::min(found[i].end, found[i + 1].start);
    }
    return found;
}

std::optional<std::pair<std::size_t, double>> locate(const std::vector<Segment>& found, double when) {
    for (std::size_t i = 0; i < found.size(); ++i) {
        if (when < found[i].end) {
            return std::make_pair(i, std::max(0.0, when - found[i].start));
        }
    }
    return std::nullopt;
}

int prune(const std::filesystem::path& folder, double keepSeconds) {
    const double limit = now() - keepSeconds;
    int removed = 0;
    for (const auto& segment : segments(folder)) {
        std::error_code error;
        if (segment.end < limit && std::filesystem::remove(segment.path, error)) {
            ++removed;  // المفتوح في المشغّل يُحذف في مرة قادمة
        }
    }
    return removed;
}

unsigned long long folderSize(const std::filesystem::path& folder) {
    unsigned long long total = 0;
    for (const auto& segment : segments(folder)) {
        std::error_code error;
        const auto size = std::filesystem::file_size(segment.path, error);
        if (!error) {
            total += size;
        }
    }
    return total;
}

std::filesystem::path saveRanges(const std::vector<Segment>& found,
                                 const std::vector<std::pair<double, double>>& ranges,
                                 const std::filesystem::path& recordBase) {
    Output out;
    std::filesystem::path path;
    long long lastDts = 0;
    bool wrote = false;
    for (const auto& [start, end] : ranges) {
        for (const auto& segment : found) {
            if (!(segment.end > start && segment.start < end)) {
                continue;
            }
            AVFormatContext* raw = nullptr;
            const std::string utf8 = paths::pathToUtf8(segment.path);
            if (avformat_open_input(&raw, utf8.c_str(), nullptr, nullptr) < 0) {
                continue;
            }
            std::unique_ptr<AVFormatContext, FormatCloser> source(raw);
            avformat_find_stream_info(raw, nullptr);
            const int index = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
            if (index < 0) {
                continue;
            }
            const AVStream* audio = raw->streams[index];
            if (!out.isOpen()) {
                const auto [format, extension] = containerFor(avcodec_get_name(audio->codecpar->codec_id));
                (void)format;
                path = recordBase;
                path += arabic::widen(extension);
                std::error_code error;
                std::filesystem::create_directories(path.parent_path(), error);
                if (!out.open(path, audio)) {
                    return {};
                }
            }
            bool haveBase = false;
            long long base = 0;
            AVPacket* packet = av_packet_alloc();
            while (av_read_frame(raw, packet) >= 0) {
                const bool usable = packet->stream_index == index && packet->size > 0 &&
                                    packet->dts != AV_NOPTS_VALUE && packet->pts != AV_NOPTS_VALUE;
                if (!usable) {
                    av_packet_unref(packet);
                    continue;
                }
                const double moment = segment.start + static_cast<double>(packet->pts) * av_q2d(audio->time_base);
                if (moment < start) {
                    av_packet_unref(packet);
                    continue;
                }
                if (moment >= end) {
                    av_packet_unref(packet);
                    break;
                }
                if (!haveBase) {
                    base = packet->dts - (wrote ? lastDts + 1 : 0);
                    haveBase = true;
                }
                packet->dts -= base;
                packet->pts -= base;
                if (wrote && packet->dts <= lastDts) {
                    av_packet_unref(packet);
                    continue;
                }
                lastDts = packet->dts;
                wrote = true;
                out.write(packet, audio->time_base);
                av_packet_unref(packet);
            }
            av_packet_free(&packet);
        }
    }
    out.close();
    if (!wrote) {
        std::error_code error;
        if (!path.empty()) {
            std::filesystem::remove(path, error);
        }
        return {};
    }
    return path;
}

std::string recordingCopy(const std::vector<RadioStation>& stations, const std::string& url, const std::string& which) {
    if (which != "highest" && which != "lowest") {
        return url;
    }
    const auto current = std::find_if(stations.begin(), stations.end(), [&](const auto& s) { return s.url == url; });
    if (current == stations.end()) {
        return url;
    }
    const std::string key = radio_links::groupKey(*current);
    const RadioStation* pick = nullptr;
    for (const auto& station : stations) {
        if (!station.ok || station.bitrate <= 0 || radio_links::groupKey(station) != key) {
            continue;
        }
        const auto rank = [](const RadioStation* s) { return std::make_pair(s->bitrate, s->clickcount); };
        if (!pick || (which == "highest" ? rank(&station) > rank(pick) : rank(&station) < rank(pick))) {
            pick = &station;
        }
    }
    return pick ? pick->url : url;
}

// ===================================================================== الحفظ

struct StreamCapture::State {
    std::string url;
    std::filesystem::path folder;
    std::filesystem::path recordBase;

    std::mutex mutex;
    std::condition_variable wake;
    bool stopRequested = false;
    bool finished = false;
    std::shared_ptr<http::Stream> stream;  // للقطع من خيط آخر
    std::filesystem::path path;
    double startedAt = 0;
    bool finite = false;

    // يكتبها خيط الحفظ وحده
    Output out;
    std::string signature;
    double segmentEnd = 0;
    long long offset = 0;
    bool haveLastDts = false;
    long long lastDts = 0;

    bool stopping() {
        std::lock_guard<std::mutex> lock(mutex);
        return stopRequested;
    }

    void run();
    bool captureOnce();
    std::shared_ptr<http::Stream> connect(std::string url, std::string* contentType);
    void openOutput(const AVStream* audio, double moment);
};

std::shared_ptr<http::Stream> StreamCapture::State::connect(std::string url, std::string* contentType) {
    for (int depth = 0; depth < 3; ++depth) {
        auto stream = std::make_shared<http::Stream>();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopRequested) {
                return nullptr;
            }
            this->stream = stream;
        }
        stream->open(url, kOpenTimeoutSeconds);
        const std::string type = lower(stream->contentType());
        const std::string path = lower(url.substr(0, url.find('?')));
        const bool playlist = type.find("mpegurl") != std::string::npos || type.find("scpls") != std::string::npos ||
                              type.find("pls+xml") != std::string::npos || endsWith(path, ".pls") ||
                              endsWith(path, ".m3u") || endsWith(path, ".m3u8");
        if (!playlist) {
            *contentType = type;
            return stream;
        }
        // قائمة تشغيل (pls أو m3u): أول رابط فيها؛ وHLS لا يُحفظ بهذه الطريقة
        std::string text;
        char buffer[4096];
        int got = 0;
        while (text.size() < 65536 && (got = stream->read(buffer, sizeof(buffer))) > 0) {
            text.append(buffer, static_cast<std::size_t>(got));
        }
        if (text.find("#EXT-X-") != std::string::npos) {
            throw UnsupportedStream("HLS streams are not captured");
        }
        url = playlistTarget(text);
        if (url.empty()) {
            throw std::runtime_error("empty playlist");
        }
    }
    throw std::runtime_error("playlist too deep");
}

void StreamCapture::State::openOutput(const AVStream* audio, double moment) {
    out.close();
    const auto [format, extension] = containerFor(avcodec_get_name(audio->codecpar->codec_id));
    (void)format;
    std::filesystem::path target;
    if (!folder.empty()) {
        std::filesystem::create_directories(folder);
        target = folder / arabic::widen(segmentName(moment) + extension);
        // المقطع ينتهي عند رأس الساعة التالية
        segmentEnd = (std::floor(moment / kSegmentSeconds) + 1) * kSegmentSeconds;
    } else {
        target = recordBase;
        target += arabic::widen(extension);
        std::filesystem::path previous;
        {
            std::lock_guard<std::mutex> lock(mutex);
            previous = path;
        }
        if (!previous.empty()) {
            // الترميز تغيّر في منتصف التسجيل: جزء ثانٍ بجانب الأول
            target = previous.parent_path() / (previous.stem().wstring() + L" (2)" + arabic::widen(extension));
        }
        std::error_code error;
        std::filesystem::create_directories(target.parent_path(), error);
    }
    if (!out.open(target, audio)) {
        throw std::runtime_error("cannot write " + paths::pathToUtf8(target));
    }
    haveLastDts = false;
    std::lock_guard<std::mutex> lock(mutex);
    path = target;
    if (startedAt == 0) {
        startedAt = moment;
    }
}

namespace {
int readCallback(void* opaque, uint8_t* buffer, int size) {
    auto* stream = static_cast<http::Stream*>(opaque);
    const int got = stream->read(reinterpret_cast<char*>(buffer), size);
    if (got < 0) {
        return AVERROR(EIO);
    }
    return got == 0 ? AVERROR_EOF : got;
}
}  // namespace

bool StreamCapture::State::captureOnce() {
    std::string contentType;
    const auto stream = connect(url, &contentType);
    if (!stream) {
        return false;
    }
    auto* buffer = static_cast<unsigned char*>(av_malloc(kIoBufferSize));
    AVIOContext* io = avio_alloc_context(buffer, kIoBufferSize, 0, stream.get(), readCallback, nullptr, nullptr);
    AVFormatContext* raw = avformat_alloc_context();
    raw->pb = io;
    raw->flags |= AVFMT_FLAG_CUSTOM_IO;
    const AVInputFormat* hint = nullptr;
    if (contentType.find("mpeg") != std::string::npos && contentType.find("mpegurl") == std::string::npos) {
        hint = av_find_input_format("mp3");
    } else if (contentType.find("aac") != std::string::npos) {
        hint = av_find_input_format("aac");
    } else if (contentType.find("ogg") != std::string::npos || contentType.find("opus") != std::string::npos) {
        hint = av_find_input_format("ogg");
    }
    bool wrote = false;
    const auto cleanup = [&] {
        if (raw) {
            avformat_close_input(&raw);
        }
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    };
    if (avformat_open_input(&raw, nullptr, hint, nullptr) < 0) {
        raw = nullptr;  // avformat_open_input يحرّره عند الفشل
        cleanup();
        throw std::runtime_error("cannot read stream");
    }
    try {
        avformat_find_stream_info(raw, nullptr);
        const int index = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        if (index < 0) {
            throw std::runtime_error("no audio in stream");
        }
        const AVStream* audio = raw->streams[index];
        if (raw->duration != AV_NOPTS_VALUE && raw->duration > 0) {
            // ملف على الإنترنت له مدة لا بث مباشر: يُسجَّل مرة ولا يُعاد الاتصال
            finite = true;
            if (!folder.empty()) {
                cleanup();
                return false;
            }
        }
        const AVCodecParameters* par = audio->codecpar;
        const std::string signature = std::string(avcodec_get_name(par->codec_id)) + "/" +
                                      std::to_string(par->sample_rate) + "/" +
                                      std::to_string(par->ch_layout.nb_channels);
        bool haveFirst = false;
        AVPacket* packet = av_packet_alloc();
        while (!stopping() && av_read_frame(raw, packet) >= 0) {
            if (packet->stream_index != index || packet->size == 0 || packet->dts == AV_NOPTS_VALUE) {
                av_packet_unref(packet);
                continue;
            }
            const double moment = now();
            if (!out.isOpen() || signature != this->signature || (!folder.empty() && moment >= segmentEnd)) {
                openOutput(audio, moment);
                this->signature = signature;
                haveFirst = false;
            }
            if (!haveFirst) {
                // تكملة الملف بعد انقطاع: الأوقات تستمر بعد آخر ما كُتب
                offset = haveLastDts ? lastDts + 1 - packet->dts : -packet->dts;
                haveFirst = true;
            }
            packet->dts += offset;
            if (packet->pts != AV_NOPTS_VALUE) {
                packet->pts += offset;
            }
            if (haveLastDts && packet->dts <= lastDts) {
                av_packet_unref(packet);
                continue;
            }
            lastDts = packet->dts;
            haveLastDts = true;
            out.write(packet, audio->time_base);
            wrote = true;
            av_packet_unref(packet);
        }
        av_packet_free(&packet);
    } catch (...) {
        cleanup();
        throw;
    }
    cleanup();
    return wrote;
}

void StreamCapture::State::run() {
    int retries = 0;
    while (!stopping()) {
        bool wrote = false;
        try {
            wrote = captureOnce();
        } catch (const UnsupportedStream& error) {
            logging::warning("حفظ البث (" + url + "): " + error.what());
            break;
        } catch (const std::exception& error) {
            logging::warning("حفظ البث (" + url + "): " + error.what());
        }
        if (stopping() || finite) {
            break;
        }
        retries = wrote ? 0 : retries + 1;
        const int wait = std::min(kMaxBackoffSeconds, 1 << std::min(retries, 6));
        std::unique_lock<std::mutex> lock(mutex);
        wake.wait_for(lock, std::chrono::seconds(wait), [this] { return stopRequested; });
    }
    out.close();
    std::lock_guard<std::mutex> lock(mutex);
    finished = true;
    stream.reset();
    wake.notify_all();
}

namespace {
std::shared_ptr<StreamCapture::State> launch(std::shared_ptr<StreamCapture::State> state) {
    std::thread([state] { state->run(); }).detach();
    return state;
}
}  // namespace

std::shared_ptr<StreamCapture> StreamCapture::startFolder(const std::string& url, const std::filesystem::path& folder) {
    auto state = std::make_shared<State>();
    state->url = url;
    state->folder = folder;
    std::shared_ptr<StreamCapture> capture(new StreamCapture());
    capture->state_ = launch(state);
    return capture;
}

std::shared_ptr<StreamCapture> StreamCapture::startRecording(const std::string& url,
                                                             const std::filesystem::path& recordBase) {
    auto state = std::make_shared<State>();
    state->url = url;
    state->recordBase = recordBase;
    std::shared_ptr<StreamCapture> capture(new StreamCapture());
    capture->state_ = launch(state);
    return capture;
}

StreamCapture::~StreamCapture() { stop(false); }

void StreamCapture::stop(bool wait) {
    std::shared_ptr<http::Stream> stream;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->stopRequested = true;
        stream = state_->stream;
        state_->wake.notify_all();
    }
    if (stream) {
        stream->abort();  // يقطع القراءة المنتظرة
    }
    if (wait) {
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->wake.wait_for(lock, std::chrono::seconds(kReadTimeoutSeconds + 5),
                              [this] { return state_->finished; });
    }
}

bool StreamCapture::running() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return !state_->finished && !state_->stopRequested;
}

std::filesystem::path StreamCapture::path() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->path;
}

double StreamCapture::startedAt() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->startedAt;
}

}  // namespace ump::radio_capture
