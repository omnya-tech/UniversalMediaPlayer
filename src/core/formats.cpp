#include "core/formats.h"

#include "core/media_probe.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <unordered_set>

#include "app/logging.h"
#include "app/paths.h"

namespace ump::formats {
namespace {

const std::unordered_set<std::string> kAudioExtensions = {
    ".mp3",  ".wav", ".flac", ".m4a", ".m4b", ".m4p", ".aac", ".ogg",  ".wma",
    ".oga",  ".opus", ".aiff", ".aif", ".ape", ".alac", ".amr", ".caf",  ".au",
    ".mid",  ".midi", ".ac3",  ".eac3", ".dts", ".mka", ".weba", ".tta", ".wv",
    ".mpc",  ".spx",  ".dsf",  ".dff", ".voc", ".gsm", ".mpa",  ".mp2", ".tsa",
    ".mus",  ".ra",   ".ram",  ".snd", ".tak", ".shn", ".dsd",  ".oma", ".qcp",
    ".xwma", ".mlp",  ".thd",  ".vqf", ".w64", ".8svx", ".cda", ".dss", ".s3m",
    ".xm",   ".it",   ".mod"};

const std::unordered_set<std::string> kVideoExtensions = {
    ".mp4",  ".mkv",  ".avi",  ".mov",  ".wmv", ".flv",  ".webm", ".mpg",  ".mpeg",
    ".mpe",  ".mp4v", ".m4v",  ".3gp",  ".3g2", ".3gpp", ".3gp2", ".ts",   ".mts",
    ".m2ts", ".m2t",  ".vob",  ".ogv",  ".ogm", ".rm",   ".rmvb", ".asf",  ".divx",
    ".f4v",  ".mxf",  ".qt",   ".wtv",  ".y4m", ".nut",  ".mas",  ".npa",  ".swf",
    ".h264", ".h265", ".hevc", ".vp9",  ".av1", ".amv",  ".bik",  ".csf",  ".dav",
    ".drc",  ".ifo",  ".m1v",  ".m2v",  ".nsv", ".roq",  ".svi",  ".viv",  ".vivo",
    ".xvid", ".yuv",  ".dat",  ".dv",   ".dvr-ms", ".gxf", ".nuv", ".rec", ".xesc"};

const std::unordered_set<std::string> kPlaylistExtensions = {".m3u", ".m3u8", ".pls"};

const std::unordered_set<std::string> kSubtitleExtensions = {".srt", ".vtt", ".ass", ".ssa"};

std::string lowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string trim(std::string text) {
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), notSpace));
    text.erase(std::find_if(text.rbegin(), text.rend(), notSpace).base(), text.end());
    return text;
}

bool hasScheme(const std::string& text) {
    const auto position = text.find("://");
    if (position == std::string::npos || position == 0) {
        return false;
    }
    for (std::size_t i = 0; i < position; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') {
            return false;
        }
    }
    return true;
}

bool isValidUtf8(const std::string& text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::size_t extra = 0;
        if (c < 0x80) {
            ++i;
            continue;
        } else if ((c & 0xE0) == 0xC0 && c >= 0xC2) {
            extra = 1;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
        } else if ((c & 0xF8) == 0xF0 && c <= 0xF4) {
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= text.size()) {
            return false;
        }
        for (std::size_t k = 1; k <= extra; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) {
                return false;
            }
        }
        i += extra + 1;
    }
    return true;
}

// سطر ليس UTF-8 صالحًا يُفسَّر بصفحة ترميز ويندوز الحالية (CP_ACP).
std::string toUtf8FromLegacy(const std::string& text) {
    if (text.empty() || isValidUtf8(text)) {
        return text;
    }
    const int size = MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0);
    if (size <= 0) {
        return text;
    }
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return paths::toUtf8(wide);
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// file:///C:/Music/a%20b.mp3 ← C:\Music\a b.mp3 ، وfile://server/share/x ← \\server\share\x
std::string fileUriToPath(const std::string& uri) {
    std::string rest = uri.substr(7);  // بعد "file://"
    std::string decoded;
    decoded.reserve(rest.size());
    for (std::size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '%' && i + 2 < rest.size()) {
            const int high = hexValue(rest[i + 1]);
            const int low = hexValue(rest[i + 2]);
            if (high >= 0 && low >= 0) {
                decoded.push_back(static_cast<char>(high * 16 + low));
                i += 2;
                continue;
            }
        }
        decoded.push_back(rest[i]);
    }
    std::string path;
    if (!decoded.empty() && decoded[0] == '/') {
        // file:///C:/... : نحذف الشرطة قبل حرف القرص.
        path = decoded.substr(1);
    } else {
        // file://server/share: مسار شبكة.
        path = "//" + decoded;
    }
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}

}  // namespace

std::string extensionOf(const std::string& path) {
    if (isStreamUrl(path)) {
        // الرابط قد ينتهي بـ "?query" أو "/live": نبحث في آخر مقطع فقط.
        const auto query = path.find_first_of("?#");
        const std::string clean = query == std::string::npos ? path : path.substr(0, query);
        const auto slash = clean.find_last_of('/');
        const std::string name = slash == std::string::npos ? clean : clean.substr(slash + 1);
        const auto dot = name.find_last_of('.');
        if (dot == std::string::npos) {
            return {};
        }
        return lowerAscii(name.substr(dot));
    }
    const std::filesystem::path fsPath = paths::pathFromUtf8(path);
    return lowerAscii(paths::toUtf8(fsPath.extension().wstring()));
}

bool isAudioExtension(const std::string& extension) {
    return !extension.empty() && kAudioExtensions.count(lowerAscii(extension)) > 0;
}

bool isVideoExtension(const std::string& extension) {
    return !extension.empty() && kVideoExtensions.count(lowerAscii(extension)) > 0;
}

bool isSupportedExtension(const std::string& extension) {
    return isAudioExtension(extension) || isVideoExtension(extension);
}

bool isPlaylistExtension(const std::string& extension) {
    return !extension.empty() && kPlaylistExtensions.count(lowerAscii(extension)) > 0;
}

bool isSubtitleExtension(const std::string& extension) {
    return !extension.empty() && kSubtitleExtensions.count(lowerAscii(extension)) > 0;
}

bool isStreamUrl(const std::string& text) {
    if (text.empty() || !hasScheme(text)) {
        return false;
    }
    const std::string scheme = lowerAscii(text.substr(0, text.find("://")));
    return scheme == "http" || scheme == "https" || scheme == "rtsp" || scheme == "rtsps" ||
           scheme == "rtmp" || scheme == "rtmps" || scheme == "mms" || scheme == "mmsh" ||
           scheme == "mmst" || scheme == "udp" || scheme == "rist" || scheme == "srt";
}

bool isMediaFile(const std::string& path) {
    if (path.empty()) {
        return false;
    }
    std::error_code error;
    const auto fsPath = paths::pathFromUtf8(path);
    if (!std::filesystem::is_regular_file(fsPath, error)) {
        return false;
    }
    // بامتداده المعروف، أو بمحتواه لو امتداده مجهول (core/media_probe.py)
    return media_probe::isMediaFile(path);
}

std::string streamDisplayName(const std::string& url) {
    // آخر جزء من المسار، وإلا اسم الموقع (stream_display_name): الرابط كامل
    // طويل ومزعج في قارئ الشاشة.
    const auto scheme = url.find("://");
    if (scheme == std::string::npos) {
        return url;
    }
    const std::string rest = url.substr(scheme + 3);
    const auto pathStart = rest.find('/');
    std::string host = rest.substr(0, pathStart);
    if (const auto at = host.rfind('@'); at != std::string::npos) {
        host = host.substr(at + 1);
    }
    if (const auto colon = host.rfind(':'); colon != std::string::npos && host.find(']') == std::string::npos) {
        host = host.substr(0, colon);
    }
    std::string path = pathStart == std::string::npos ? std::string() : rest.substr(pathStart);
    if (const auto query = path.find_first_of("?#"); query != std::string::npos) {
        path = path.substr(0, query);
    }
    while (!path.empty() && path.back() == '/') {
        path.pop_back();
    }
    std::string tail = path.substr(path.find_last_of('/') == std::string::npos ? 0 : path.find_last_of('/') + 1);
    // فك ترميز %xx
    std::string decoded;
    for (std::size_t i = 0; i < tail.size(); ++i) {
        if (tail[i] == '%' && i + 2 < tail.size() && std::isxdigit(static_cast<unsigned char>(tail[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(tail[i + 2]))) {
            decoded.push_back(static_cast<char>(std::stoi(tail.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        } else {
            decoded.push_back(tail[i]);
        }
    }
    std::string lowered = lowerAscii(decoded);
    for (const char* generic : {"stream", "live", "listen", ";", "index.m3u8", "playlist.m3u8"}) {
        if (lowered == generic) {
            decoded.clear();
        }
    }
    if (!decoded.empty()) {
        return host.empty() ? decoded : decoded + " (" + host + ")";
    }
    return host.empty() ? url : host;
}

std::string displayName(const std::string& path) {
    // اسم الملف بامتداده (os.path.basename) كما في النسخة البايثون.
    if (path.empty()) {
        return {};
    }
    if (isStreamUrl(path)) {
        return streamDisplayName(path);
    }
    const auto fsPath = paths::pathFromUtf8(path);
    return paths::toUtf8(fsPath.filename().wstring());
}

std::string formatTime(double seconds) {
    if (seconds < 0 || seconds != seconds) {
        seconds = 0;
    }
    const long long total = static_cast<long long>(seconds + 0.5);
    const long long hours = total / 3600;
    const long long minutes = (total % 3600) / 60;
    const long long secs = total % 60;
    char buffer[32] = {};
    if (hours > 0) {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld:%02lld", hours, minutes, secs);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld", minutes, secs);
    }
    return buffer;
}

std::vector<std::string> listMediaInFolder(const std::filesystem::path& folder) {
    std::vector<std::string> files;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (error) {
            break;
        }
        std::error_code typeError;
        if (!entry.is_regular_file(typeError)) {
            continue;
        }
        const std::string utf8 = paths::pathToUtf8(entry.path());
        if (isMediaFile(utf8)) {
            files.push_back(utf8);
        }
    }
    std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
        return lowerAscii(a) < lowerAscii(b);
    });
    return files;
}

std::vector<std::string> parsePlaylistFile(const std::filesystem::path& file,
                                           std::map<std::string, std::string>* titles) {
    std::vector<std::string> entries;
    std::ifstream stream(file, std::ios::binary);
    if (!stream.is_open()) {
        logging::warning("تعذّر فتح ملف القائمة: " + paths::pathToUtf8(file));
        return entries;
    }
    const std::filesystem::path base = file.parent_path();
    const std::string extension = lowerAscii(paths::pathToUtf8(file.extension().wstring()));
    const bool isPls = extension == ".pls";
    const bool forceUtf8 = extension == ".m3u8";
    std::string line;
    bool firstLine = true;
    std::string pendingTitle;                       // m3u: #EXTINF قبل سطر العنصر
    std::map<std::string, std::string> plsTitles;   // pls: رقم العنصر → TitleN
    std::vector<std::pair<std::string, std::string>> plsEntries;  // (المسار، الرقم)
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (firstLine) {
            firstLine = false;
            if (line.rfind("\xEF\xBB\xBF", 0) == 0) {
                line.erase(0, 3);
            }
        }
        // m3u وpls القديمة تُكتب بترميز ويندوز (1256 للعربية مثلًا).
        if (!forceUtf8) {
            line = toUtf8FromLegacy(line);
        }
        line = trim(line);
        if (!isPls && lowerAscii(line.substr(0, 8)) == "#extinf:") {
            // #EXTINF:المدة,العنوان: العنوان قد يكون فيه فواصل
            const auto comma = line.find(',');
            pendingTitle = comma == std::string::npos ? std::string() : trim(line.substr(comma + 1));
            continue;
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        std::string value = line;
        std::string number;
        if (isPls) {
            const auto equals = line.find('=');
            if (equals == std::string::npos) {
                continue;
            }
            const std::string key = lowerAscii(trim(line.substr(0, equals)));
            if (key.rfind("title", 0) == 0) {
                plsTitles[key.substr(5)] = trim(line.substr(equals + 1));
                continue;
            }
            if (key.rfind("file", 0) != 0) {
                continue;
            }
            number = key.substr(4);
            value = trim(line.substr(equals + 1));
        }
        if (value.empty()) {
            continue;
        }
        if (lowerAscii(value.substr(0, 7)) == "file://") {
            value = fileUriToPath(value);
        }
        std::string resolved;
        if (isStreamUrl(value)) {
            resolved = value;
        } else {
            std::filesystem::path candidate = paths::pathFromUtf8(value);
            if (candidate.is_relative()) {
                candidate = base / candidate;
            }
            std::error_code error;
            if (std::filesystem::is_regular_file(candidate, error)) {
                resolved = paths::pathToUtf8(candidate.lexically_normal());
            }
        }
        if (!resolved.empty()) {
            entries.push_back(resolved);
            if (isPls) {
                plsEntries.emplace_back(resolved, number);
            } else if (titles && !pendingTitle.empty()) {
                (*titles)[resolved] = pendingTitle;
            }
        }
        pendingTitle.clear();
    }
    if (titles) {
        for (const auto& [path, number] : plsEntries) {
            const auto found = plsTitles.find(number);
            if (found != plsTitles.end() && !found->second.empty()) {
                (*titles)[path] = found->second;
            }
        }
    }
    return entries;
}

}  // namespace ump::formats
