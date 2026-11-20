#pragma once

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/radio_library.h"

// أدلة محطات الراديو كلها في واجهة واحدة (core/radio_sources.py ومعها
// core/radio_directory.py): radio-browser.info، ودليل Icecast، وmp3quran.net،
// وSomaFM، وlaut.fm. لا يُرسل لأي دليل إلا نص البحث أو ما يُطلب منه، ورقم
// الإصدار في User-Agent، بلا أي معلومة عن المستخدم.
//
// كل الدوال هنا تنتظر الشبكة: تُستدعى من خيط في الخلفية لا من الواجهة.
namespace ump::radio_sources {

class DirectoryError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

constexpr const char* kRadioBrowser = "radiobrowser";
constexpr const char* kIcecast = "icecast";
constexpr const char* kMp3Quran = "mp3quran";
constexpr const char* kLautFm = "lautfm";
constexpr const char* kSomaFm = "somafm";
constexpr const char* kManual = "manual";

// بترتيب الظهور في البحث وفي قائمة المصادر.
const std::vector<std::string>& sources();
// مصادر تُعرض كاملة في نافذة الراديو مثل البلد.
const std::vector<std::string>& collections();
// الاسم الظاهر للمصدر (اسم موقعه).
std::string sourceName(const std::string& source);
std::string collectionKey(const std::string& source);

// إعدادات الراديو: الأدلة المستعملة، ودمج نسخ الإذاعة الواحدة، وأي نسخة تمثّلها.
void configure(const std::vector<std::string>& enabled, bool mergeCopies, const std::string& linkPreference);
std::vector<std::string> enabled();

// محطات البلد، أو المجموعة كاملة («@mp3quran»)، أو مجال من كل البلاد («#quran»).
std::vector<RadioStation> byCountry(const std::string& code);
// أشهر محطات العالم.
std::vector<RadioStation> worldTop();
std::vector<RadioCountry> countries();
// بحث في كل الأدلة المستعملة (للمتتبع حين يبحث عن بديل، ونافذته).
std::vector<RadioStation> search(const std::string& text);
// {المعرّف: المحطة كما في مصدرها الآن}. radio-browser لا يرد: DirectoryError.
// مصدر آخر لا يرد: محطاته لا ترجع، فيفحصها المتتبع من الجهاز.
std::map<std::string, RadioStation> byUuids(const std::vector<std::string>& uuids);
// مصدر المحطة من معرّفها («mp3quran:12»)؛ ما بلا بادئة من radio-browser.
std::string sourceOf(const std::string& uuid);

// radio-browser وحده يطلب أن يُبلَّغ بالتشغيل؛ الفشل لا يهم.
void reportClick(const std::string& uuid);

struct SearchResult {
    std::vector<RadioStation> stations;
    std::vector<std::string> failed;  // مصادر لم ترد
};
// بحث في المصادر كلها معًا أو بعضها بفهم النص (core/radio_query). mine:
// محطات المستخدم، يُبحث فيها على الجهاز أولًا. كلها لا ترد: DirectoryError.
SearchResult searchAll(const std::string& text, const std::vector<std::string>& wanted,
                       const std::vector<RadioStation>& mine, const std::string& countryCode = {});

}  // namespace ump::radio_sources
