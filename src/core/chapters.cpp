#include "core/chapters.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <fstream>

namespace ump::chapters {
namespace {

std::uint32_t bigEndian(const unsigned char* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) |
           std::uint32_t(p[3]);
}

std::uint32_t synchsafe(const unsigned char* p) {
    return (std::uint32_t(p[0] & 0x7F) << 21) | (std::uint32_t(p[1] & 0x7F) << 14) |
           (std::uint32_t(p[2] & 0x7F) << 7) | std::uint32_t(p[3] & 0x7F);
}

std::string wideToUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

// نص إطار ID3 (TIT2): البايت الأول ترميزه.
std::string decodeText(const unsigned char* data, std::size_t size) {
    if (size < 1) {
        return {};
    }
    const unsigned char encoding = data[0];
    const unsigned char* text = data + 1;
    std::size_t length = size - 1;
    if (encoding == 1 || encoding == 2) {  // UTF-16 بعلامة ترتيب، أو UTF-16BE
        bool bigEndianOrder = encoding == 2;
        if (length >= 2 && encoding == 1) {
            if (text[0] == 0xFE && text[1] == 0xFF) {
                bigEndianOrder = true;
                text += 2;
                length -= 2;
            } else if (text[0] == 0xFF && text[1] == 0xFE) {
                text += 2;
                length -= 2;
            }
        }
        std::wstring wide;
        for (std::size_t i = 0; i + 1 < length; i += 2) {
            const wchar_t c = bigEndianOrder ? wchar_t((text[i] << 8) | text[i + 1])
                                             : wchar_t(text[i] | (text[i + 1] << 8));
            if (c == 0) {
                break;
            }
            wide.push_back(c);
        }
        return wideToUtf8(wide);
    }
    std::string raw(reinterpret_cast<const char*>(text), length);
    raw = raw.substr(0, raw.find('\0'));
    if (encoding == 3) {  // UTF-8
        return raw;
    }
    // ISO-8859-1: كل بايت حرف يونيكود بنفس الرقم.
    std::wstring wide;
    for (unsigned char c : raw) {
        wide.push_back(static_cast<wchar_t>(c));
    }
    return wideToUtf8(wide);
}

std::string trim(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

}  // namespace

std::vector<Chapter> readId3Chapters(const std::filesystem::path& path) {
    std::vector<Chapter> result;
    std::ifstream file(path, std::ios::binary);
    unsigned char header[10] = {};
    if (!file.read(reinterpret_cast<char*>(header), 10) || header[0] != 'I' || header[1] != 'D' ||
        header[2] != '3') {
        return result;
    }
    const int version = header[3];  // 3 = ID3v2.3، 4 = ID3v2.4
    if (version < 3 || version > 4) {
        return result;
    }
    const std::uint32_t tagSize = synchsafe(header + 6);
    if (tagSize == 0 || tagSize > 64u * 1024 * 1024) {
        return result;
    }
    std::vector<unsigned char> tag(tagSize);
    if (!file.read(reinterpret_cast<char*>(tag.data()), tagSize)) {
        return result;
    }
    std::size_t pos = 0;
    if (header[5] & 0x40) {  // ترويسة ممتدة
        if (tag.size() < 4) {
            return result;
        }
        const std::uint32_t extended = version == 4 ? synchsafe(tag.data()) : bigEndian(tag.data()) + 4;
        pos = extended;
    }
    const auto frameSize = [version](const unsigned char* p) {
        return version == 4 ? synchsafe(p) : bigEndian(p);
    };
    while (pos + 10 <= tag.size()) {
        const unsigned char* frame = tag.data() + pos;
        if (frame[0] == 0) {
            break;  // حشو
        }
        const std::string id(reinterpret_cast<const char*>(frame), 4);
        const std::uint32_t size = frameSize(frame + 4);
        const std::size_t bodyStart = pos + 10;
        if (size == 0 || bodyStart + size > tag.size()) {
            break;
        }
        if (id == "CHAP") {
            const unsigned char* body = tag.data() + bodyStart;
            // معرّف العنصر نص ينتهي بصفر، ثم أربع أرقام: البداية والنهاية بالمللي ثانية.
            std::size_t p = 0;
            while (p < size && body[p] != 0) {
                ++p;
            }
            ++p;
            if (p + 16 <= size) {
                Chapter chapter;
                chapter.start = bigEndian(body + p) / 1000.0;
                chapter.end = bigEndian(body + p + 4) / 1000.0;
                // إطارات فرعية بعد الأرقام: TIT2 عنوان الفصل.
                std::size_t sub = p + 16;
                while (sub + 10 <= size) {
                    const std::string subId(reinterpret_cast<const char*>(body + sub), 4);
                    const std::uint32_t subSize = frameSize(body + sub + 4);
                    if (subSize == 0 || sub + 10 + subSize > size) {
                        break;
                    }
                    if (subId == "TIT2") {
                        chapter.title = trim(decodeText(body + sub + 10, subSize));
                    }
                    sub += 10 + subSize;
                }
                result.push_back(std::move(chapter));
            }
        }
        pos = bodyStart + size;
    }
    return normalize(std::move(result));
}

std::vector<Chapter> normalize(std::vector<Chapter> chapters) {
    for (auto& chapter : chapters) {
        chapter.start = std::max(0.0, chapter.start);
        chapter.end = std::max(chapter.start, chapter.end);
    }
    std::stable_sort(chapters.begin(), chapters.end(),
                     [](const Chapter& a, const Chapter& b) { return a.start < b.start; });
    if (chapters.size() <= 1) {
        chapters.clear();
    }
    return chapters;
}

std::optional<int> indexAt(const std::vector<Chapter>& chapters, double position) {
    std::optional<int> index;
    for (std::size_t i = 0; i < chapters.size(); ++i) {
        // هامش صغير: بعد القفز لبداية فصل قد يرجع الموضع جزءًا من الثانية.
        if (position + 0.25 >= chapters[i].start) {
            index = static_cast<int>(i);
        } else {
            break;
        }
    }
    return index;
}

std::optional<int> nextIndex(const std::vector<Chapter>& chapters, double position) {
    const auto current = indexAt(chapters, position);
    const int target = current ? *current + 1 : 0;
    if (target < static_cast<int>(chapters.size())) {
        return target;
    }
    return std::nullopt;
}

int previousIndex(const std::vector<Chapter>& chapters, double position) {
    const auto current = indexAt(chapters, position);
    if (!current) {
        return 0;
    }
    if (position - chapters[static_cast<std::size_t>(*current)].start > kRestartThreshold ||
        *current == 0) {
        return *current;
    }
    return *current - 1;
}

}  // namespace ump::chapters
