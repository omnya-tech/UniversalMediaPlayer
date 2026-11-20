#include "core/subtitles.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <regex>
#include <sstream>

namespace ump::subtitles {
namespace {

constexpr const wchar_t* kExtensions[] = {L".srt", L".vtt", L".ass", L".ssa"};

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), size,
                        nullptr, nullptr);
    return out;
}

// يفك البايتات بترميز معيّن؛ يفشل لو فيها ما لا يصح فيه.
bool decodeCodePage(const std::string& raw, UINT codePage, bool strict, std::string* out) {
    if (raw.empty()) {
        out->clear();
        return true;
    }
    const DWORD flags = strict ? MB_ERR_INVALID_CHARS : 0;
    const int size =
        MultiByteToWideChar(codePage, flags, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (size <= 0) {
        return false;
    }
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(codePage, flags, raw.data(), static_cast<int>(raw.size()), wide.data(), size);
    *out = toUtf8(wide);
    return true;
}

bool decodeUtf16(const std::string& raw, std::string* out) {
    std::size_t start = 0;
    bool bigEndian = false;
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF &&
        static_cast<unsigned char>(raw[1]) == 0xFE) {
        start = 2;
    } else if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFE &&
               static_cast<unsigned char>(raw[1]) == 0xFF) {
        start = 2;
        bigEndian = true;
    }
    if ((raw.size() - start) % 2) {
        return false;
    }
    std::wstring wide;
    for (std::size_t i = start; i + 1 < raw.size(); i += 2) {
        const auto a = static_cast<unsigned char>(raw[i]);
        const auto b = static_cast<unsigned char>(raw[i + 1]);
        wide.push_back(static_cast<wchar_t>(bigEndian ? (a << 8) | b : a | (b << 8)));
    }
    *out = toUtf8(wide);
    return true;
}

bool looksLikeSubtitles(const std::string& text) {
    return text.find("-->") != std::string::npos || text.find("Dialogue:") != std::string::npos;
}

std::string readText(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string text;
    // utf-8-sig
    std::string body = raw;
    if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
        static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF) {
        body.erase(0, 3);
    }
    if (decodeCodePage(body, CP_UTF8, true, &text) && looksLikeSubtitles(text)) {
        return text;
    }
    // utf-16 «ينجح» على أي بايتات زوجية؛ المقبول نص فيه سطور توقيت.
    if (decodeUtf16(raw, &text) && looksLikeSubtitles(text)) {
        return text;
    }
    for (UINT codePage : {1256u, 1252u}) {
        if (decodeCodePage(raw, codePage, true, &text) && looksLikeSubtitles(text)) {
            return text;
        }
    }
    decodeCodePage(raw, CP_UTF8, false, &text);
    return text;
}

double seconds(const std::string& hours, const std::string& minutes, const std::string& secs,
               const std::string& fraction) {
    std::string f = fraction.empty() ? "0" : fraction;
    while (f.size() < 3) {
        f.push_back('0');
    }
    f = f.substr(0, 3);
    return (hours.empty() ? 0 : std::stoi(hours)) * 3600.0 + std::stoi(minutes) * 60.0 +
           std::stoi(secs) + std::stoi(f) / 1000.0;
}

std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

void sortCues(std::vector<Cue>& cues) {
    std::stable_sort(cues.begin(), cues.end(),
                     [](const Cue& a, const Cue& b) { return a.start < b.start; });
}

}  // namespace

std::string cleanText(const std::string& input) {
    static const std::regex assTag(R"(\{[^}]*\})");
    static const std::regex htmlTag(R"(<[^>]+>)");
    std::string text = std::regex_replace(input, assTag, "");
    text = std::regex_replace(text, htmlTag, "");
    for (const char* code : {"\\N", "\\n", "\\h"}) {
        std::size_t pos = 0;
        while ((pos = text.find(code, pos)) != std::string::npos) {
            text.replace(pos, 2, " ");
        }
    }
    // المسافات المتتالية (والأسطر) مسافة واحدة.
    std::string result;
    bool space = false;
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            space = !result.empty();
        } else {
            if (space) {
                result.push_back(' ');
                space = false;
            }
            result.push_back(c);
        }
    }
    return result;
}

std::vector<Cue> parseSrt(const std::string& input) {
    static const std::regex timing(
        R"((\d+):(\d{2}):(\d{2})[,.](\d{1,3})\s*-->\s*(\d+):(\d{2}):(\d{2})[,.](\d{1,3}))");
    static const std::regex vttShort(
        R"((?:(\d+):)?(\d{2}):(\d{2})\.(\d{3})\s*-->\s*(?:(\d+):)?(\d{2}):(\d{2})\.(\d{3}))");
    std::string text;
    text.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '\r') {
            text.push_back('\n');
            if (i + 1 < input.size() && input[i + 1] == '\n') {
                ++i;
            }
        } else {
            text.push_back(input[i]);
        }
    }
    std::vector<Cue> cues;
    // كتل يفصلها سطر فارغ.
    std::vector<std::string> lines;
    const auto flush = [&] {
        for (std::size_t index = 0; index < lines.size(); ++index) {
            std::smatch m;
            if (!std::regex_search(lines[index], m, timing) &&
                !std::regex_search(lines[index], m, vttShort)) {
                continue;
            }
            const double start = seconds(m[1], m[2], m[3], m[4]);
            const double end = seconds(m[5], m[6], m[7], m[8]);
            std::string spoken;
            for (std::size_t j = index + 1; j < lines.size(); ++j) {
                spoken += lines[j] + " ";
            }
            spoken = cleanText(spoken);
            if (!spoken.empty()) {
                cues.push_back({start, end, spoken});
            }
            break;
        }
        lines.clear();
    };
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (trim(line).empty()) {
            flush();
        } else {
            lines.push_back(line);
        }
    }
    flush();
    sortCues(cues);
    return cues;
}

std::vector<Cue> parseAss(const std::string& text) {
    std::vector<Cue> cues;
    std::istringstream stream(text);
    std::string line;
    const auto assTime = [](std::string value) {
        value = trim(value);
        const auto a = value.find(':');
        const auto b = value.find(':', a + 1);
        if (a == std::string::npos || b == std::string::npos) {
            throw std::invalid_argument("time");
        }
        return std::stoi(value.substr(0, a)) * 3600.0 + std::stoi(value.substr(a + 1, b - a - 1)) * 60.0 +
               std::stod(value.substr(b + 1));
    };
    while (std::getline(stream, line)) {
        if (line.rfind("Dialogue:", 0) != 0) {
            continue;
        }
        // النص آخر حقل بعد تسع فواصل.
        std::vector<std::string> fields;
        std::string rest = line.substr(9);
        for (int i = 0; i < 9; ++i) {
            const auto comma = rest.find(',');
            if (comma == std::string::npos) {
                break;
            }
            fields.push_back(rest.substr(0, comma));
            rest = rest.substr(comma + 1);
        }
        if (fields.size() < 9) {
            continue;
        }
        try {
            const double start = assTime(fields[1]);
            const double end = assTime(fields[2]);
            const std::string spoken = cleanText(rest);
            if (!spoken.empty()) {
                cues.push_back({start, end, spoken});
            }
        } catch (const std::exception&) {
            continue;
        }
    }
    sortCues(cues);
    return cues;
}

std::vector<Cue> parseFile(const std::filesystem::path& path) {
    const std::string text = readText(path);
    std::wstring extension = path.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(), ::towlower);
    if (extension == L".ass" || extension == L".ssa") {
        return parseAss(text);
    }
    return parseSrt(text);
}

std::vector<std::filesystem::path> externalFiles(const std::filesystem::path& media) {
    std::vector<std::filesystem::path> result;
    auto base = media;
    base.replace_extension();
    std::error_code error;
    for (const wchar_t* ext : kExtensions) {
        auto candidate = base;
        candidate += ext;
        if (std::filesystem::is_regular_file(candidate, error)) {
            result.push_back(candidate);
        }
    }
    // فيلم.ar.srt وأمثالها، مرتبة بالاسم.
    const std::wstring stem = base.filename().wstring() + L".";
    std::vector<std::filesystem::path> tagged;
    for (const auto& entry : std::filesystem::directory_iterator(media.parent_path(), error)) {
        if (!entry.is_regular_file(error)) {
            continue;
        }
        const std::wstring name = entry.path().filename().wstring();
        if (name.size() <= stem.size() || _wcsnicmp(name.c_str(), stem.c_str(), stem.size()) != 0) {
            continue;
        }
        std::wstring extension = entry.path().extension().wstring();
        std::transform(extension.begin(), extension.end(), extension.begin(), ::towlower);
        for (const wchar_t* ext : kExtensions) {
            if (extension == ext &&
                std::find(result.begin(), result.end(), entry.path()) == result.end()) {
                tagged.push_back(entry.path());
            }
        }
    }
    std::sort(tagged.begin(), tagged.end());
    result.insert(result.end(), tagged.begin(), tagged.end());
    return result;
}

std::vector<Cue> loadExternal(const std::filesystem::path& media) {
    for (const auto& file : externalFiles(media)) {
        auto cues = parseFile(file);
        if (!cues.empty()) {
            return cues;
        }
    }
    return {};
}

std::optional<int> cueIndexAt(const std::vector<Cue>& cues, double position) {
    // آخر سطر بدأ قبل الموضع، إن كان لم ينته بعد.
    const auto it = std::upper_bound(cues.begin(), cues.end(), position,
                                     [](double value, const Cue& cue) { return value < cue.start; });
    if (it == cues.begin()) {
        return std::nullopt;
    }
    const int index = static_cast<int>(it - cues.begin()) - 1;
    const auto& cue = cues[static_cast<std::size_t>(index)];
    if (cue.start <= position && position < cue.end) {
        return index;
    }
    return std::nullopt;
}

}  // namespace ump::subtitles
