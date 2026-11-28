#pragma once

#include <string>
#include <vector>

#include "core/radio_library.h"

// مجالات المحطات، والإذاعات الرسمية والخاصة (core/radio_categories.py).
namespace ump::radio_categories {

constexpr const char* kPrefix = "#";

struct Category {
    std::string id;
    std::vector<std::string> tags;         // وسوم الدليل، الأولى تُطلب أولًا
    std::vector<std::string> words;        // كلمات في الاسم أو الوسوم بعد التطبيع
    std::vector<std::string> collections;  // مصادر كاملة من هذا المجال
};

const std::vector<Category>& categories();
std::string categoryKey(const std::string& id);
// المجال من مفتاح («#quran»)، أو nullptr.
const Category* keyCategory(const std::string& key);
bool inCategory(const RadioStation& station, const Category& category);

bool isOfficial(const RadioStation& station);
// إذاعة تقليدية لها بث على الهواء: رسمية، أو في اسمها تردد أو FM.
bool isTraditional(const RadioStation& station);
// درجة المحطة في ترتيب الدليل: 0 التقليدية، و1 بقية المحطات، و2 محطات القرّاء
// والقنوات الشخصية على شبكات الإنترنت (qurango وmp3quran وOmniRadio).
int listingTier(const RadioStation& station);
// «all»، و«traditional» للإذاعات التقليدية، و«personal» لمحطات القرّاء والقنوات الشخصية.
const std::vector<std::string>& kinds();
bool ofKind(const RadioStation& station, const std::string& kind);

}  // namespace ump::radio_categories
