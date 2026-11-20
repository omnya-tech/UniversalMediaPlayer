#pragma once

#include <string>
#include <unordered_set>
#include <vector>

namespace ump::arabic {

// تحويل بين UTF-8 وUTF-16 (نصوص ويندوز).
std::wstring widen(const std::string& text);
std::string narrow(const std::wstring& text);

// عدد الحروف (لا البايتات) في نص UTF-8.
std::size_t length(const std::string& text);

// حرف من حروف الكلمة كما في \w عند بايثون: حرف أو رقم أو «_».
bool isWordChar(wchar_t ch);
bool hasArabic(const std::string& text);

// النص بحروف صغيرة (casefold تقريبًا).
std::string foldCase(const std::string& text);

// تقسيم على المسافات كما في str.split().
std::vector<std::string> split(const std::string& text);
std::string join(const std::vector<std::string>& words, const std::string& separator = " ");

// النص بإملاء موحد (core/arabic_text.normalize_arabic): الهمزات والتاء المربوطة
// والألف المقصورة موحدة، بلا حركات ولا تطويل ولا علامات، بحروف صغيرة.
std::string normalize(const std::string& text);

// الكلمات العامة («اذاعه»، «راديو»، «fm»...) بعد التطبيع.
const std::unordered_set<std::string>& genericWords();

// أطول جزء ثابت الإملاء من الكلمات غير العامة (stable_fragment)، أو "".
std::string stableFragment(const std::string& text, std::size_t minimum = 3);

}  // namespace ump::arabic
