#pragma once

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/i18n.h"
#include "core/radio_library.h"

// متتبع روابط الراديو (core/radio_tracker.py): يفحص محطات المكتبة كلها ويُصلحها.
// المحطة التي تغيّر رابطها في الدليل يُحدَّث رابطها، والتالفة يُبحث لها عن
// بديل يعمل، والبلاد المضافة تُراجع فتُضاف محطاتها الجديدة. والنتيجة تقرير
// يُحفظ في المكتبة بصيغة النسخة البايثون نفسها.
namespace ump::radio_tracker {

class Cancelled : public std::runtime_error {
public:
    Cancelled() : std::runtime_error("cancelled") {}
};

// موعد الفحص التلقائي: «off» و«startup» و«daily» و«weekly» و«monthly».
const std::vector<std::string>& frequencies();
constexpr const char* kDefaultFrequency = "weekly";
bool isDue(const std::string& frequency, double lastCheck, double now, bool atStartup);

// هل يخرج من الرابط صوت يصل لهذا الجهاز الآن؟ (core/stream_check.py)
bool checkStream(const std::string& url, int depth = 0);

struct Options {
    bool autoReplace = true;
    std::function<bool()> cancel;                          // true: يتوقف الفحص
    std::function<void(const std::string& stage)> progress;  // links وreplacements وcountries
};

// يفحص المكتبة ويحدّثها ويحفظها، ويرجع التقرير. تعذّر الدليل: DirectoryError.
nlohmann::ordered_json check(RadioLibrary& library, const Options& options);

// يستبدل محطة المستخدم بالمقترحة، ويحذف الاقتراح من التقرير.
void applySuggestion(RadioLibrary& library, const nlohmann::ordered_json& suggestion);

bool hasChanges(const nlohmann::ordered_json& report);
// نص التقرير سطرًا سطرًا، كما يقرؤه قارئ الشاشة في خانة نص.
std::string formatReport(const nlohmann::ordered_json& report, const I18n& i18n);
// جملة واحدة بعد الفحص التلقائي، أو "" لو لم يتغير شيء.
std::string summary(const nlohmann::ordered_json& report, const I18n& i18n);

}  // namespace ump::radio_tracker
