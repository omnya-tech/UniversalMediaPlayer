#include "core/time_input.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "core/arabic_text.h"

namespace ump::time_input {
namespace {

bool allDigits(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

}  // namespace

std::optional<double> parse(const std::string& raw) {
    // الأرقام العربية الهندية إلى لاتينية، والنقطتان العريضة والفاصلة العشرية العربية نقطتان
    std::wstring wide = arabic::widen(raw);
    std::string cleaned;
    for (const wchar_t ch : wide) {
        if (ch >= L'٠' && ch <= L'٩') {
            cleaned.push_back(static_cast<char>('0' + (ch - L'٠')));
        } else if (ch == L'：' || ch == L'٫') {
            cleaned.push_back(':');
        } else if (ch < 0x80) {
            cleaned.push_back(static_cast<char>(ch));
        } else {
            return std::nullopt;
        }
    }
    const auto first = cleaned.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return std::nullopt;
    }
    cleaned = cleaned.substr(first, cleaned.find_last_not_of(" \t\r\n") - first + 1);
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const auto colon = cleaned.find(':', start);
        parts.push_back(cleaned.substr(start, colon == std::string::npos ? std::string::npos : colon - start));
        if (colon == std::string::npos) {
            break;
        }
        start = colon + 1;
    }
    if (parts.size() > 3) {
        return std::nullopt;
    }
    std::vector<long long> values;
    double fraction = 0;
    for (std::size_t index = 0; index < parts.size(); ++index) {
        std::string part = parts[index];
        const auto a = part.find_first_not_of(" \t");
        part = a == std::string::npos ? std::string() : part.substr(a, part.find_last_not_of(" \t") - a + 1);
        if (part.empty()) {
            part = "0";
        }
        // كسر الثانية في الجزء الأخير فقط
        if (index + 1 == parts.size() && std::count(part.begin(), part.end(), '.') == 1) {
            const auto dot = part.find('.');
            std::string whole = part.substr(0, dot);
            const std::string decimals = part.substr(dot + 1);
            if (!allDigits(whole.empty() ? "0" : whole) || !allDigits(decimals)) {
                return std::nullopt;
            }
            fraction = std::stod("0." + decimals);
            part = whole.empty() ? "0" : whole;
        }
        if (!allDigits(part) || part.size() > 12) {
            return std::nullopt;
        }
        values.push_back(std::stoll(part));
    }
    double seconds = 0;
    if (values.size() == 1) {
        seconds = static_cast<double>(values[0]);
    } else if (values.size() == 2) {
        if (values[1] >= 60) {
            return std::nullopt;
        }
        seconds = static_cast<double>(values[0] * 60 + values[1]);
    } else {
        if (values[1] >= 60 || values[2] >= 60) {
            return std::nullopt;
        }
        seconds = static_cast<double>(values[0] * 3600 + values[1] * 60 + values[2]);
    }
    return seconds + fraction;
}

std::string formatForInput(double seconds) {
    const long long total = std::max(0LL, static_cast<long long>(seconds));
    const long long hours = total / 3600;
    const long long minutes = (total % 3600) / 60;
    const long long secs = total % 60;
    char text[64] = {};
    if (hours) {
        std::snprintf(text, sizeof(text), "%lld:%02lld:%02lld", hours, minutes, secs);
    } else {
        std::snprintf(text, sizeof(text), "%lld:%02lld", minutes, secs);
    }
    return text;
}

std::string formatPrecise(double seconds) {
    const long long tenths = std::llround(std::max(0.0, seconds) * 10);
    std::string text = formatForInput(static_cast<double>(tenths / 10));
    if (tenths % 10) {
        text += "." + std::to_string(tenths % 10);
    }
    return text;
}

}  // namespace ump::time_input
