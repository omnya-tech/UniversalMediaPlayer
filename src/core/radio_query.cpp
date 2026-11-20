#include "core/radio_query.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "core/arabic_text.h"

namespace ump {
namespace {

struct CountryEntry {
    const char* code;
    const char* name;
};

constexpr CountryEntry kCountries[] = {
#include "core/country_names.inc"
};

}  // namespace

std::string countryName(const std::string& code, const std::string& language, const std::string& fallback) {
    std::string upper = code;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (language == "ar") {
        for (const auto& entry : kCountries) {
            if (upper == entry.code) {
                return entry.name;
            }
        }
    }
    return !fallback.empty() ? fallback : upper;
}

namespace radio_query {
namespace {

using arabic::hasArabic;
using arabic::widen;

const std::vector<std::string> kPrefixes = {"وال", "بال", "فال", "كال", "لل", "ال"};

const std::vector<std::vector<std::string>>& synonyms() {
    static const std::vector<std::vector<std::string>> groups = {
        {"quran", "coran", "koran", "kuran", "quraan", "qoran", "قران", "قرءان"},
        {"recitation", "tilawa", "tilawat", "تلاوه", "تلاوات"},
        {"islamic", "islam", "islamique", "اسلامي", "اسلاميه", "اسلام"},
        {"religious", "religion", "ديني", "دينيه"},
        {"nasheed", "anasheed", "anachid", "اناشيد", "نشيد", "انشاد"},
        {"news", "info", "actualites", "اخبار", "اخباريه", "اخباري"},
        {"sport", "sports", "رياضه", "رياضيه", "رياضي"},
        {"music", "musique", "musica", "موسيقي", "موسيقيه"},
        {"songs", "hits", "اغاني", "اغنيه", "اغنيات"},
        {"tarab", "طرب"},
        {"jazz", "جاز"},
        {"classical", "classique", "كلاسيك", "كلاسيكي", "كلاسيكيه"},
        {"rock", "روك"},
        {"pop", "بوب"},
        {"kids", "children", "enfants", "اطفال"},
        {"culture", "culturelle", "ثقافه", "ثقافيه", "ثقافي"},
        {"talk", "حوار", "حواريه"},
        {"mohammed", "mohamed", "muhammad", "mohamad", "mohammad", "mohamad", "محمد"},
    };
    return groups;
}

// الكلمة ← رقم مجموعتها في synonyms().
const std::unordered_map<std::string, std::size_t>& groupOf() {
    static const auto map = [] {
        std::unordered_map<std::string, std::size_t> result;
        const auto& groups = synonyms();
        for (std::size_t g = 0; g < groups.size(); ++g) {
            for (const auto& word : groups[g]) {
                result[word] = g;  // كما في بايثون: الأخيرة تغلب
            }
        }
        return result;
    }();
    return map;
}

const std::unordered_set<std::string>& tagWords() {
    static const auto words = [] {
        std::unordered_set<std::string> result;
        const auto& groups = synonyms();
        for (std::size_t g = 0; g + 1 < groups.size(); ++g) {  // الأخيرة أسماء لا أنواع
            result.insert(groups[g].begin(), groups[g].end());
        }
        return result;
    }();
    return words;
}

const std::unordered_set<std::string>& genericSet() {
    static const auto words = [] {
        std::unordered_set<std::string> result;
        for (const auto& word : arabic::genericWords()) {
            result.insert(word);
            result.insert(stripPrefix(word));
        }
        for (const char* word : {"كريم", "fm", "am", "radio", "radios", "station", "live", "online", "stream",
                                 "webradio", "web", "من", "في", "علي", "عن", "الي", "مع", "و", "of", "de",
                                 "du", "la", "le", "el", "al"}) {
            result.insert(word);
        }
        return result;
    }();
    return words;
}

// [(كلمات اسم البلد، الرمز)] الأطول أولًا.
const std::vector<std::pair<std::vector<std::string>, std::string>>& countryPhrases() {
    static const auto phrases = [] {
        std::vector<std::pair<std::vector<std::string>, std::string>> result;
        for (const auto& entry : kCountries) {
            auto words = wordsOf(entry.name);
            if (!words.empty()) {
                result.emplace_back(std::move(words), entry.code);
            }
        }
        std::stable_sort(result.begin(), result.end(),
                         [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
        return result;
    }();
    return phrases;
}

std::string removeNonWord(const std::string& text) {
    std::wstring result;
    for (const wchar_t ch : widen(text)) {
        if (arabic::isWordChar(ch)) {
            result.push_back(ch);
        }
    }
    return arabic::narrow(result);
}

// ------------------------------------------------------------ الهيكل الساكن

const std::map<wchar_t, std::wstring>& arabicSounds() {
    static const std::map<wchar_t, std::wstring> sounds = {
        {L'ب', L"bp"}, {L'ت', L"t"},   {L'ث', L"tTs"}, {L'ج', L"jg"}, {L'ح', L"h"},
        {L'خ', L"Khk"}, {L'د', L"d"},  {L'ذ', L"Dzd"}, {L'ر', L"r"},  {L'ز', L"z"},
        {L'س', L"s"},   {L'ش', L"S"},  {L'ص', L"s"},   {L'ض', L"dD"}, {L'ط', L"t"},
        {L'ظ', L"zD"},  {L'غ', L"Gg"}, {L'ف', L"f"},   {L'ق', L"qkg"}, {L'ك', L"kq"},
        {L'ل', L"l"},   {L'م', L"m"},  {L'ن', L"n"},   {L'ه', L"h"},
    };
    return sounds;
}

constexpr std::size_t kSkeletonMinimum = 3;

using Skeleton = std::vector<std::wstring>;

std::optional<Skeleton> arabicSkeleton(const std::string& word) {
    if (!hasArabic(word)) {
        return std::nullopt;
    }
    std::wstring letters = widen(word);
    if (letters.size() > 2 && letters.back() == L'ه') {
        letters.pop_back();
    }
    Skeleton sounds;
    for (const wchar_t ch : letters) {
        const auto found = arabicSounds().find(ch);
        if (found == arabicSounds().end()) {
            continue;
        }
        if (sounds.empty() || sounds.back() != found->second) {
            sounds.push_back(found->second);
        }
    }
    return sounds;
}

void replaceAll(std::wstring& text, const std::wstring& from, const std::wstring& to) {
    std::size_t position = 0;
    while ((position = text.find(from, position)) != std::wstring::npos) {
        text.replace(position, from.size(), to);
        position += to.size();
    }
}

std::wstring latinSkeleton(const std::string& word) {
    std::wstring text = widen(arabic::foldCase(word));
    static const std::pair<const wchar_t*, const wchar_t*> digraphs[] = {
        {L"sch", L"S"}, {L"sh", L"S"}, {L"ch", L"S"}, {L"kh", L"K"}, {L"gh", L"G"}, {L"th", L"T"},
        {L"dh", L"D"},  {L"dj", L"j"}, {L"ph", L"f"}, {L"ck", L"k"}, {L"c", L"k"},  {L"x", L"ks"}};
    for (const auto& [from, to] : digraphs) {
        replaceAll(text, from, to);
    }
    static const std::wstring silent = L"aeiouyw'";
    std::wstring result;
    for (const wchar_t ch : text) {
        if (!arabic::isWordChar(ch) || (ch >= L'0' && ch <= L'9') || ch == L'_' ||
            silent.find(ch) != std::wstring::npos) {
            continue;
        }
        if (result.empty() || result.back() != ch) {
            result.push_back(ch);
        }
    }
    return result;
}

bool skeletonMatches(const Skeleton& arabicLetters, const std::wstring& latin) {
    if (arabicLetters.size() < kSkeletonMinimum || arabicLetters.size() != latin.size()) {
        return false;
    }
    for (std::size_t i = 0; i < latin.size(); ++i) {
        if (arabicLetters[i].find(latin[i]) == std::wstring::npos) {
            return false;
        }
    }
    return true;
}

std::string stationText(const RadioStation& station) {
    std::string tags = station.tags;
    std::replace(tags.begin(), tags.end(), ',', ' ');
    return arabic::join(wordsOf(station.name + " " + tags));
}

bool contains(const std::string& text, const std::string& form) {
    // الكلمات القصيرة كلمة كاملة، والطويلة جزء من كلمة أيضًا (quran في quranradio)
    if (arabic::length(form) <= 3) {
        const auto words = arabic::split(text);
        return std::find(words.begin(), words.end(), form) != words.end();
    }
    return text.find(form) != std::string::npos;
}

bool wordFound(const std::string& text, const std::vector<std::string>& forms,
               const std::optional<Skeleton>& skeleton, const std::vector<std::wstring>& latin) {
    for (const auto& form : forms) {
        if (contains(text, form)) {
            return true;
        }
    }
    if (!skeleton) {
        return false;
    }
    return std::any_of(latin.begin(), latin.end(), [&](const auto& s) { return skeletonMatches(*skeleton, s); });
}

std::vector<std::optional<Skeleton>> skeletons(const Query& query) {
    // للكلمة صورها المعروفة: الهيكل الساكن لها يخطئ (قرن ← Ukraine)
    std::vector<std::optional<Skeleton>> result;
    for (const auto& word : query.words) {
        result.push_back(groupOf().count(word) ? std::nullopt : arabicSkeleton(word));
    }
    return result;
}

std::vector<std::wstring> latinSkeletons(const std::string& text) {
    std::vector<std::wstring> result;
    for (const auto& word : arabic::split(text)) {
        if (!hasArabic(word)) {
            result.push_back(latinSkeleton(word));
        }
    }
    return result;
}

}  // namespace

std::vector<std::string> Query::tags() const {
    std::vector<std::string> result;
    for (const auto& word : words) {
        if (tagWords().count(word)) {
            result.push_back(synonyms()[groupOf().at(word)][0]);
        }
    }
    return result;
}

std::string stripPrefix(const std::string& word) {
    if (hasArabic(word)) {
        const std::size_t letters = arabic::length(word);
        for (const auto& prefix : kPrefixes) {
            if (word.rfind(prefix, 0) == 0 && letters - arabic::length(prefix) >= 2) {
                return word.substr(prefix.size());
            }
        }
    }
    return word;
}

std::vector<std::string> wordsOf(const std::string& text) {
    std::vector<std::string> words;
    for (const auto& word : arabic::split(arabic::normalize(text))) {
        words.push_back(stripPrefix(word));
    }
    return words;
}

bool isTagWord(const std::string& word) { return tagWords().count(word) > 0; }

std::string firstLatin(const std::vector<std::string>& forms) {
    const std::vector<std::string>* candidates = &forms;
    for (const auto& form : forms) {
        if (const auto found = groupOf().find(form); found != groupOf().end()) {
            candidates = &synonyms()[found->second];
            break;
        }
    }
    for (const auto& form : *candidates) {
        if (!hasArabic(form)) {
            return form;
        }
    }
    return {};
}

Query parse(const std::string& text, const std::string& country) {
    // [(الكلمة مطبَّعة بلا «ال»، الكلمة كما كُتبت بلا «ال» ولا علامات)]
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const auto& raw : arabic::split(text)) {
        for (const auto& word : wordsOf(raw)) {
            std::string plain = removeNonWord(raw);
            if (hasArabic(plain)) {
                const std::size_t letters = arabic::length(plain);
                for (const auto& prefix : kPrefixes) {
                    if (plain.rfind(prefix, 0) == 0 && letters - arabic::length(prefix) >= 2) {
                        plain = plain.substr(prefix.size());
                        break;
                    }
                }
            }
            pairs.emplace_back(word, plain.empty() ? word : plain);
        }
    }
    std::string foundCountry = country;
    if (foundCountry.empty()) {
        for (const auto& [phrase, code] : countryPhrases()) {
            const std::size_t size = phrase.size();
            for (std::size_t start = 0; start + size <= pairs.size(); ++start) {
                bool same = true;
                for (std::size_t i = 0; i < size && same; ++i) {
                    same = pairs[start + i].first == phrase[i];
                }
                if (same) {
                    foundCountry = code;
                    pairs.erase(pairs.begin() + static_cast<std::ptrdiff_t>(start),
                                pairs.begin() + static_cast<std::ptrdiff_t>(start + size));
                    break;
                }
            }
            if (!foundCountry.empty()) {
                break;
            }
        }
    }
    std::vector<std::pair<std::string, std::string>> significant;
    for (const auto& pair : pairs) {
        if (!genericSet().count(pair.first)) {
            significant.push_back(pair);
        }
    }
    // بحث كله كلمات عامة («راديو») يبقى كما هو
    if (significant.empty() && foundCountry.empty()) {
        significant = pairs;
    }
    Query query;
    query.text = text;
    query.country = foundCountry;
    for (const auto& [word, original] : significant) {
        query.words.push_back(word);
        query.originals.push_back(original);
        std::set<std::string> forms{word};
        if (const auto found = groupOf().find(word); found != groupOf().end()) {
            forms.insert(synonyms()[found->second].begin(), synonyms()[found->second].end());
        }
        query.forms.emplace_back(forms.begin(), forms.end());
    }
    return query;
}

int match(const Query& query, const RadioStation& station) {
    if (!query.country.empty() && station.countrycode != query.country) {
        return 0;
    }
    const std::string text = stationText(station);
    const auto latin = latinSkeletons(text);
    const auto skeletonList = skeletons(query);
    int count = 0;
    for (std::size_t i = 0; i < query.forms.size(); ++i) {
        count += wordFound(text, query.forms[i], skeletonList[i], latin) ? 1 : 0;
    }
    return count;
}

bool nameMatch(const Query& query, const RadioStation& station) {
    if (query.forms.empty()) {
        return false;
    }
    const std::string name = arabic::join(wordsOf(station.name));
    const auto latin = latinSkeletons(name);
    const auto skeletonList = skeletons(query);
    for (std::size_t i = 0; i < query.forms.size(); ++i) {
        if (!wordFound(name, query.forms[i], skeletonList[i], latin)) {
            return false;
        }
    }
    return true;
}

}  // namespace radio_query
}  // namespace ump
