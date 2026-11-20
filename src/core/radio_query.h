#pragma once

#include <string>
#include <vector>

#include "core/radio_library.h"

namespace ump {

// اسم البلد بلغة الواجهة (core/country_names.country_name)؛ وإلا الاسم من
// الدليل، وإلا الرمز.
std::string countryName(const std::string& code, const std::string& language,
                        const std::string& fallback = {});

namespace radio_query {

// فهم نص البحث عن محطة (core/radio_query.py): ما يُكتب بالعربية يجد المحطات
// بأسمائها اللاتينية في الأدلة، واسم البلد بالعربية يصير بلد البحث.
struct Query {
    std::string text;
    std::vector<std::string> words;       // مطبَّعة بلا «ال»
    std::vector<std::string> originals;   // كما كُتبت بلا «ال» ولا علامات
    std::vector<std::vector<std::string>> forms;  // الكلمة ومرادفاتها
    std::string country;

    bool empty() const { return words.empty() && country.empty(); }
    // وسوم radio-browser: أول صورة لكل كلمة من كلمات الأنواع.
    std::vector<std::string> tags() const;
};

std::string stripPrefix(const std::string& word);
// كلمات النص مطبَّعة وبلا «ال».
std::vector<std::string> wordsOf(const std::string& text);
bool isTagWord(const std::string& word);
// أول صورة لاتينية بين صور الكلمة («mohammed» من «محمد»)، أو "".
std::string firstLatin(const std::vector<std::string>& forms);

Query parse(const std::string& text, const std::string& country = {});

// كم كلمة من البحث في اسم المحطة أو وسومها.
int match(const Query& query, const RadioStation& station);
// كل كلمات البحث في الاسم نفسه.
bool nameMatch(const Query& query, const RadioStation& station);

}  // namespace radio_query
}  // namespace ump
