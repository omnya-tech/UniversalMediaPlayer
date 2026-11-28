#pragma once

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

namespace ump {

// محطة كما في Station (core/radio_directory.py).
struct RadioStation {
    std::string uuid;
    std::string name;
    std::string url;
    std::string country;
    std::string countrycode;
    std::string language;
    std::string codec;
    long long bitrate = 0;
    std::string tags;
    long long clickcount = 0;
    bool ok = true;
    std::string source = "radiobrowser";
    std::string homepage;
    double changed = 0.0;
};

// بلد من قائمة الدليل: الرمز، والاسم الإنجليزي، وعدد المحطات.
using RadioCountry = std::tuple<std::string, std::string, long long>;

// مكتبة محطات المستخدم (core/radio_library.py)، في radio_stations.json المشترك
// مع النسخة البايثون. الملف يُحفظ كما هو: ما لا تعرفه هذه النسخة (تقرير
// المتتبع) يبقى بلا تغيير.
class RadioLibrary {
public:
    static constexpr const char* kWorld = "*";
    static constexpr const char* kCollectionPrefix = "@";

    explicit RadioLibrary(std::filesystem::path path);

    static RadioStation fromJson(const nlohmann::ordered_json& item);
    static nlohmann::ordered_json toJson(const RadioStation& station);

    bool save();
    std::size_t size() const;
    // المحطات (كلها، أو بلد، أو مجموعة مصدر «@mp3quran»، أو مجال «#quran»)،
    // الأكثر استماعًا أولًا.
    std::vector<RadioStation> stations(const std::string& key = {}) const;
    std::optional<RadioStation> get(const std::string& uuid) const;
    std::vector<RadioStation> favorites() const;
    bool findByUrl(const std::string& url, RadioStation* out) const;
    bool isFavorite(const std::string& uuid) const;
    void setFavorite(const std::string& uuid, bool favorite);
    // يحرّك المفضلة خطوة (سالبة لأعلى) ويرجع مكانها الجديد، أو -1. مع مجموعة:
    // تتبادل مع جارتها في المجموعة نفسها، والمكان داخل المجموعة.
    int moveFavorite(const std::string& uuid, int step, const std::string& group = {});

    // مجموعات المفضلة («قرآن» و«أخبار»...): للمحطة مجموعة واحدة أو لا شيء.
    // تُحفظ في favorite_groups: {"names": [...]، "members": {uuid: اسم}}.
    std::vector<std::string> favoriteGroups() const;
    std::string favoriteGroup(const std::string& uuid) const;
    // "" يخرجها من مجموعتها. الاسم الجديد يُضاف إلى المجموعات.
    void setFavoriteGroup(const std::string& uuid, const std::string& group);
    bool addFavoriteGroup(const std::string& group);
    bool renameFavoriteGroup(const std::string& from, const std::string& to);
    // تبقى محطاتها في المفضلة بلا مجموعة.
    void removeFavoriteGroup(const std::string& group);
    // المفضلة في المجموعة، أو كلها لو "".
    std::vector<RadioStation> favoritesIn(const std::string& group) const;

    // محطاتي والمفضلة ومجموعاتها، لنقلها إلى جهاز آخر أو حفظ نسخة منها.
    nlohmann::ordered_json exportData() const;
    // يضيف ما ليس عندك (ولو حذفته من قبل)، ويضم المفضلة والمجموعات إلى ما عندك
    // دون أن يحذف شيئًا. عدد المحطات المضافة والمفضلة المضافة.
    std::pair<std::size_t, std::size_t> importData(const nlohmann::ordered_json& data);

    // يضيف ما ليس في المكتبة ويرجع عدد المضاف. ما حذفه المستخدم لا يعود
    // بالإضافة التلقائية، ويعود لو أضافه بنفسه (force).
    std::size_t add(const std::vector<RadioStation>& stations, bool force = false,
                    std::vector<RadioStation>* added = nullptr);
    // يحذف المحطة ويذكرها، فلا تعيدها الإضافة التلقائية.
    void remove(const std::string& uuid);

    bool isLoaded(const std::string& key) const;
    void markLoaded(const std::string& key, double when);
    // قائمة بلاد الدليل من آخر تحميل، ووقته.
    std::pair<std::vector<RadioCountry>, double> countries() const;
    void setCountries(const std::vector<RadioCountry>& countries, double when);
    // {الرمز: الاسم الإنجليزي} للبلاد التي في المكتبة محطات منها.
    std::map<std::string, std::string> libraryCountries() const;
    std::vector<std::string> loadedKeys() const;

    // متتبع الروابط: محطة مكان أخرى (رابط جديد أو بديل)، والمفضلة تتبعها.
    void update(const std::string& uuid, const RadioStation& station);
    void markBroken(const std::string& uuid);
    // تقرير آخر فحص كما تحفظه النسخة البايثون (null لو لا فحص).
    nlohmann::ordered_json report() const;
    double lastCheck() const;
    void setReport(const nlohmann::ordered_json& report, double when);

private:
    // المحطات مقروءة من data_ مرة واحدة حتى يتغير شيء.
    const std::vector<RadioStation>& cached() const;
    nlohmann::ordered_json& stationsArray();

    std::filesystem::path path_;
    mutable std::recursive_mutex mutex_;
    std::mutex saveMutex_;  // الفحص في الخلفية والنافذة يحفظان
    nlohmann::ordered_json data_;
    mutable std::optional<std::vector<RadioStation>> cache_;
};

}  // namespace ump
