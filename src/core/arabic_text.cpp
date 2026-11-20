#include "core/arabic_text.h"

#include <windows.h>

#include <algorithm>

namespace ump::arabic {

std::wstring widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr,
                        nullptr);
    return result;
}

std::size_t length(const std::string& text) {
    std::size_t count = 0;
    for (const unsigned char c : text) {
        count += (c & 0xC0) != 0x80;
    }
    return count;
}

bool isWordChar(wchar_t ch) {
    if (ch == L'_') {
        return true;
    }
    if (ch < 128) {
        return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
    }
    WORD type = 0;
    if (!GetStringTypeW(CT_CTYPE1, &ch, 1, &type)) {
        return false;
    }
    return (type & (C1_ALPHA | C1_DIGIT)) != 0;
}

bool hasArabic(const std::string& text) {
    for (const wchar_t ch : widen(text)) {
        if (ch >= 0x0600 && ch <= 0x06FF) {
            return true;
        }
    }
    return false;
}

namespace {

std::wstring lowerWide(const std::wstring& text) {
    if (text.empty()) {
        return text;
    }
    const int size = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(),
                                   static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr, 0);
    if (size <= 0) {
        return text;
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), static_cast<int>(text.size()),
                  result.data(), size, nullptr, nullptr, 0);
    return result;
}

// NormalizeString في kernel32 من ويندوز 8، وفي Normaliz.dll قبله (ويندوز 7):
// يُبحث عنها وقت التشغيل فلا يرفض ويندوز 7 تشغيل البرنامج.
using NormalizeFn = int(WINAPI*)(NORM_FORM, LPCWSTR, int, LPWSTR, int);

NormalizeFn normalizeFunction() {
    static const NormalizeFn function = [] {
        for (const wchar_t* dll : {L"kernel32.dll", L"normaliz.dll"}) {
            HMODULE module = GetModuleHandleW(dll);
            if (!module) {
                module = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            }
            if (!module) {
                module = LoadLibraryW(dll);
            }
            if (module) {
                if (auto found = reinterpret_cast<NormalizeFn>(GetProcAddress(module, "NormalizeString"))) {
                    return found;
                }
            }
        }
        return NormalizeFn(nullptr);
    }();
    return function;
}

std::wstring nfkc(const std::wstring& text) {
    const NormalizeFn normalizeString = normalizeFunction();
    if (text.empty() || !normalizeString) {
        return text;
    }
    int size = normalizeString(NormalizationKC, text.data(), static_cast<int>(text.size()), nullptr, 0);
    for (int attempt = 0; attempt < 4 && size > 0; ++attempt) {
        std::wstring result(static_cast<std::size_t>(size), L'\0');
        const int written = normalizeString(NormalizationKC, text.data(), static_cast<int>(text.size()),
                                            result.data(), size);
        if (written > 0) {
            result.resize(static_cast<std::size_t>(written));
            return result;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            break;
        }
        size = -written;
    }
    return text;
}

bool isMark(wchar_t ch) {
    return (ch >= 0x0610 && ch <= 0x061A) || (ch >= 0x064B && ch <= 0x065F) || ch == 0x0670 ||
           (ch >= 0x06D6 && ch <= 0x06ED);
}

// ما يصير إليه الحرف بعد التطبيع؛ 0: يُحذف، و-1: يبقى كما هو.
int translate(wchar_t ch) {
    switch (ch) {
        case 0x0623:  // أ
        case 0x0625:  // إ
        case 0x0622:  // آ
        case 0x0671:  // ٱ
            return 0x0627;
        case 0x0629:  // ة
            return 0x0647;
        case 0x0649:  // ى
        case 0x0626:  // ئ
            return 0x064A;
        case 0x0624:  // ؤ
            return 0x0648;
        case 0x0640:  // ـ
            return 0;
        default:
            break;
    }
    if (ch >= 0x0660 && ch <= 0x0669) {
        return L'0' + (ch - 0x0660);
    }
    if (ch >= 0x06F0 && ch <= 0x06F9) {
        return L'0' + (ch - 0x06F0);
    }
    return -1;
}

}  // namespace

std::string foldCase(const std::string& text) { return narrow(lowerWide(widen(text))); }

std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> words;
    std::string current;
    for (const char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
            if (!current.empty()) {
                words.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        words.push_back(std::move(current));
    }
    return words;
}

std::string join(const std::vector<std::string>& words, const std::string& separator) {
    std::string text;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (i) {
            text += separator;
        }
        text += words[i];
    }
    return text;
}

std::string normalize(const std::string& text) {
    const std::wstring source = lowerWide(nfkc(widen(text)));
    std::wstring result;
    result.reserve(source.size());
    bool space = true;  // لا مسافة في أول النص
    for (const wchar_t original : source) {
        if (isMark(original)) {
            continue;
        }
        wchar_t ch = original;
        const int mapped = translate(ch);
        if (mapped == 0) {
            continue;
        }
        if (mapped > 0) {
            ch = static_cast<wchar_t>(mapped);
        }
        if (isWordChar(ch)) {
            result.push_back(ch);
            space = false;
        } else if (!space) {
            result.push_back(L' ');
            space = true;
        }
    }
    while (!result.empty() && result.back() == L' ') {
        result.pop_back();
    }
    return narrow(result);
}

const std::unordered_set<std::string>& genericWords() {
    static const std::unordered_set<std::string> words = {
        "اذاعه", "الاذاعه", "راديو", "الراديو", "محطه", "المحطه", "بث", "مباشر", "قناه",
        "اف", "ام", "fm", "am", "radio", "station", "live", "online", "stream", "the",
    };
    return words;
}

std::string stableFragment(const std::string& text, std::size_t minimum) {
    static const std::wstring variable = L"أإآٱاءئؤـ";
    static const std::wstring variableAtEnd = L"ةهىي";
    std::wstring best;
    for (const auto& raw : split(text)) {
        if (genericWords().count(normalize(raw))) {
            continue;
        }
        std::wstring word = widen(raw);
        while (!word.empty() && variableAtEnd.find(word.back()) != std::wstring::npos) {
            word.pop_back();
        }
        std::wstring part;
        const auto consider = [&] {
            std::wstring clean;
            for (const wchar_t ch : part) {
                if (isWordChar(ch)) {
                    clean.push_back(ch);
                }
            }
            if (clean.size() > best.size()) {
                best = clean;
            }
            part.clear();
        };
        for (const wchar_t ch : word) {
            if (variable.find(ch) != std::wstring::npos) {
                consider();
            } else {
                part.push_back(ch);
            }
        }
        consider();
    }
    return best.size() >= minimum ? narrow(best) : std::string();
}

}  // namespace ump::arabic
