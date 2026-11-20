#pragma once

#include <filesystem>
#include <mutex>
#include <string>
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

// مكتبة محطات المستخدم (core/radio_library.py)، في radio_stations.json المشترك
// مع النسخة البايثون. الملف يُحفظ كما هو: ما لا تعرفه هذه النسخة (تقرير
// المتتبع والبلاد المحمّلة) يبقى بلا تغيير.
class RadioLibrary {
public:
    static constexpr const char* kWorld = "*";
    static constexpr const char* kCollectionPrefix = "@";

    explicit RadioLibrary(std::filesystem::path path);

    bool save();
    std::size_t size() const;
    // المحطات (كلها، أو بلد، أو مجموعة مصدر «@mp3quran»)، الأكثر استماعًا أولًا.
    std::vector<RadioStation> stations(const std::string& key = {}) const;
    std::vector<RadioStation> favorites() const;
    bool findByUrl(const std::string& url, RadioStation* out) const;
    bool isFavorite(const std::string& uuid) const;
    void setFavorite(const std::string& uuid, bool favorite);

private:
    static RadioStation fromJson(const nlohmann::ordered_json& item);

    std::filesystem::path path_;
    mutable std::mutex mutex_;
    nlohmann::ordered_json data_;
};

}  // namespace ump
