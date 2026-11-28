#include "core/radio_library.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>

#include "app/logging.h"
#include "core/radio_categories.h"

namespace ump {
namespace {

using Lock = std::lock_guard<std::recursive_mutex>;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

template <typename T>
T value(const nlohmann::ordered_json& item, const char* key, T fallback) {
    const auto it = item.find(key);
    if (it == item.end() || it->is_null()) {
        return fallback;
    }
    try {
        return it->get<T>();
    } catch (const std::exception&) {
        return fallback;
    }
}

}  // namespace

RadioLibrary::RadioLibrary(std::filesystem::path path) : path_(std::move(path)) {
    std::ifstream in(path_, std::ios::binary);
    if (!in) {
        data_ = nlohmann::ordered_json::object();
        return;
    }
    try {
        data_ = nlohmann::ordered_json::parse(in);
    } catch (const std::exception& error) {
        logging::warning(std::string("تعذّرت قراءة مكتبة المحطات: ") + error.what());
        data_ = nlohmann::ordered_json::object();
    }
    if (!data_.is_object()) {
        data_ = nlohmann::ordered_json::object();
    }
}

RadioStation RadioLibrary::fromJson(const nlohmann::ordered_json& item) {
    RadioStation s;
    s.uuid = value<std::string>(item, "uuid", "");
    s.name = value<std::string>(item, "name", "");
    s.url = value<std::string>(item, "url", "");
    s.country = value<std::string>(item, "country", "");
    s.countrycode = value<std::string>(item, "countrycode", "");
    s.language = value<std::string>(item, "language", "");
    s.codec = value<std::string>(item, "codec", "");
    s.bitrate = value<long long>(item, "bitrate", 0);
    s.tags = value<std::string>(item, "tags", "");
    s.clickcount = value<long long>(item, "clickcount", 0);
    s.ok = value<bool>(item, "ok", true);
    s.source = value<std::string>(item, "source", "radiobrowser");
    s.homepage = value<std::string>(item, "homepage", "");
    s.changed = value<double>(item, "changed", 0.0);
    return s;
}

nlohmann::ordered_json RadioLibrary::toJson(const RadioStation& s) {
    // بترتيب حقول Station في النسخة البايثون (asdict)
    nlohmann::ordered_json item = nlohmann::ordered_json::object();
    item["uuid"] = s.uuid;
    item["name"] = s.name;
    item["url"] = s.url;
    item["country"] = s.country;
    item["countrycode"] = s.countrycode;
    item["language"] = s.language;
    item["codec"] = s.codec;
    item["bitrate"] = s.bitrate;
    item["tags"] = s.tags;
    item["clickcount"] = s.clickcount;
    item["ok"] = s.ok;
    item["source"] = s.source;
    item["homepage"] = s.homepage;
    item["changed"] = s.changed;
    return item;
}

bool RadioLibrary::save() {
    std::lock_guard<std::mutex> saving(saveMutex_);
    std::string text;
    {
        Lock lock(mutex_);
        if (!data_.contains("version")) {
            data_["version"] = 1;
        }
        text = data_.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
    }
    std::error_code error;
    std::filesystem::create_directories(path_.parent_path(), error);
    auto temp = path_;
    temp += L".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out.good()) {
            return false;
        }
    }
    return MoveFileExW(temp.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

const std::vector<RadioStation>& RadioLibrary::cached() const {
    if (!cache_) {
        std::vector<RadioStation> list;
        const auto it = data_.find("stations");
        if (it != data_.end() && it->is_array()) {
            list.reserve(it->size());
            for (const auto& item : *it) {
                if (!item.is_object()) {
                    continue;
                }
                RadioStation station = fromJson(item);
                if (!station.uuid.empty() && !station.url.empty()) {
                    list.push_back(std::move(station));
                }
            }
        }
        cache_ = std::move(list);
    }
    return *cache_;
}

nlohmann::ordered_json& RadioLibrary::stationsArray() {
    auto& list = data_["stations"];
    if (!list.is_array()) {
        list = nlohmann::ordered_json::array();
    }
    return list;
}

std::size_t RadioLibrary::size() const {
    Lock lock(mutex_);
    return cached().size();
}

std::vector<RadioStation> RadioLibrary::stations(const std::string& key) const {
    std::vector<RadioStation> result;
    {
        Lock lock(mutex_);
        const auto* category = radio_categories::keyCategory(key);
        const bool collection = !category && !key.empty() && key.rfind(kCollectionPrefix, 0) == 0;
        for (const auto& station : cached()) {
            if (category) {
                if (!radio_categories::inCategory(station, *category)) {
                    continue;
                }
            } else if (collection) {
                if (station.source != key.substr(1)) {
                    continue;
                }
            } else if (!key.empty() && key != kWorld && station.countrycode != key) {
                continue;
            }
            result.push_back(station);
        }
    }
    std::stable_sort(result.begin(), result.end(), [](const RadioStation& a, const RadioStation& b) {
        if (a.clickcount != b.clickcount) {
            return a.clickcount > b.clickcount;
        }
        return lower(a.name) < lower(b.name);
    });
    return result;
}

std::optional<RadioStation> RadioLibrary::get(const std::string& uuid) const {
    Lock lock(mutex_);
    for (const auto& station : cached()) {
        if (station.uuid == uuid) {
            return station;
        }
    }
    return std::nullopt;
}

std::vector<RadioStation> RadioLibrary::favorites() const {
    Lock lock(mutex_);
    std::vector<RadioStation> result;
    const auto it = data_.find("favorites");
    if (it == data_.end() || !it->is_array()) {
        return result;
    }
    const auto& all = cached();
    for (const auto& uuid : *it) {
        if (!uuid.is_string()) {
            continue;
        }
        const auto found = std::find_if(all.begin(), all.end(),
                                        [&](const RadioStation& s) { return s.uuid == uuid.get<std::string>(); });
        if (found != all.end()) {
            result.push_back(*found);
        }
    }
    return result;
}

bool RadioLibrary::findByUrl(const std::string& url, RadioStation* out) const {
    for (const auto& station : stations()) {
        if (station.url == url) {
            if (out) {
                *out = station;
            }
            return true;
        }
    }
    return false;
}

bool RadioLibrary::isFavorite(const std::string& uuid) const {
    Lock lock(mutex_);
    const auto it = data_.find("favorites");
    if (it == data_.end() || !it->is_array()) {
        return false;
    }
    return std::any_of(it->begin(), it->end(),
                       [&](const auto& item) { return item.is_string() && item.template get<std::string>() == uuid; });
}

void RadioLibrary::setFavorite(const std::string& uuid, bool favorite) {
    Lock lock(mutex_);
    if (favorite && !get(uuid)) {
        return;  // المفضلة من محطاتي وحدها
    }
    auto& list = data_["favorites"];
    if (!list.is_array()) {
        list = nlohmann::ordered_json::array();
    }
    nlohmann::ordered_json kept = nlohmann::ordered_json::array();
    bool present = false;
    for (const auto& item : list) {
        if (item.is_string() && item.get<std::string>() == uuid) {
            present = true;
            if (!favorite) {
                continue;
            }
        }
        kept.push_back(item);
    }
    if (favorite && !present) {
        kept.push_back(uuid);
    }
    list = kept;
}

int RadioLibrary::moveFavorite(const std::string& uuid, int step) {
    Lock lock(mutex_);
    auto& list = data_["favorites"];
    if (!list.is_array()) {
        return -1;
    }
    int index = -1;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i].is_string() && list[i].get<std::string>() == uuid) {
            index = static_cast<int>(i);
        }
    }
    const int target = index + step;
    if (index < 0 || target < 0 || target >= static_cast<int>(list.size())) {
        return index;
    }
    std::swap(list[static_cast<std::size_t>(index)], list[static_cast<std::size_t>(target)]);
    return target;
}

std::size_t RadioLibrary::add(const std::vector<RadioStation>& stations, bool force,
                              std::vector<RadioStation>* addedStations) {
    Lock lock(mutex_);
    std::set<std::string> present;
    for (const auto& station : cached()) {
        present.insert(station.uuid);
    }
    auto& removed = data_["removed"];
    if (!removed.is_array()) {
        removed = nlohmann::ordered_json::array();
    }
    std::set<std::string> removedSet;
    for (const auto& item : removed) {
        if (item.is_string()) {
            removedSet.insert(item.get<std::string>());
        }
    }
    auto& list = stationsArray();
    std::size_t added = 0;
    bool restored = false;
    for (const auto& station : stations) {
        if (station.uuid.empty() || station.url.empty() || present.count(station.uuid)) {
            continue;
        }
        if (removedSet.count(station.uuid)) {
            if (!force) {
                continue;
            }
            removedSet.erase(station.uuid);
            restored = true;
        }
        list.push_back(toJson(station));
        present.insert(station.uuid);
        ++added;
        if (addedStations) {
            addedStations->push_back(station);
        }
    }
    if (restored) {
        removed = nlohmann::ordered_json::array();
        for (const auto& uuid : removedSet) {
            removed.push_back(uuid);
        }
    }
    if (added) {
        cache_.reset();
    }
    return added;
}

void RadioLibrary::remove(const std::string& uuid) {
    Lock lock(mutex_);
    auto& list = stationsArray();
    bool found = false;
    nlohmann::ordered_json kept = nlohmann::ordered_json::array();
    for (auto& item : list) {
        if (item.is_object() && item.value("uuid", std::string()) == uuid) {
            found = true;
            continue;
        }
        kept.push_back(std::move(item));
    }
    if (!found) {
        return;
    }
    list = std::move(kept);
    cache_.reset();
    auto& removed = data_["removed"];
    if (!removed.is_array()) {
        removed = nlohmann::ordered_json::array();
    }
    std::set<std::string> removedSet;
    for (const auto& item : removed) {
        if (item.is_string()) {
            removedSet.insert(item.get<std::string>());
        }
    }
    removedSet.insert(uuid);
    removed = nlohmann::ordered_json::array();
    for (const auto& item : removedSet) {  // مرتبة كما تحفظها النسخة البايثون
        removed.push_back(item);
    }
    setFavorite(uuid, false);
}

bool RadioLibrary::isLoaded(const std::string& key) const {
    Lock lock(mutex_);
    const auto it = data_.find("loaded");
    return it != data_.end() && it->is_object() && it->contains(key);
}

void RadioLibrary::markLoaded(const std::string& key, double when) {
    Lock lock(mutex_);
    auto& loaded = data_["loaded"];
    if (!loaded.is_object()) {
        loaded = nlohmann::ordered_json::object();
    }
    loaded[key] = when;
}

std::pair<std::vector<RadioCountry>, double> RadioLibrary::countries() const {
    Lock lock(mutex_);
    std::vector<RadioCountry> result;
    const auto it = data_.find("countries");
    if (it != data_.end() && it->is_array()) {
        for (const auto& item : *it) {
            if (!item.is_array() || item.size() != 3) {
                continue;
            }
            try {
                result.emplace_back(item[0].get<std::string>(), item[1].get<std::string>(),
                                    item[2].get<long long>());
            } catch (const std::exception&) {
            }
        }
    }
    return {result, value<double>(data_, "countries_time", 0.0)};
}

void RadioLibrary::setCountries(const std::vector<RadioCountry>& countries, double when) {
    Lock lock(mutex_);
    auto list = nlohmann::ordered_json::array();
    for (const auto& [code, name, count] : countries) {
        list.push_back(nlohmann::ordered_json::array({code, name, count}));
    }
    data_["countries"] = std::move(list);
    data_["countries_time"] = when;
}

std::vector<std::string> RadioLibrary::loadedKeys() const {
    Lock lock(mutex_);
    std::vector<std::string> keys;
    const auto it = data_.find("loaded");
    if (it != data_.end() && it->is_object()) {
        for (const auto& item : it->items()) {
            keys.push_back(item.key());
        }
    }
    return keys;
}

void RadioLibrary::update(const std::string& uuid, const RadioStation& replacement) {
    Lock lock(mutex_);
    auto& list = stationsArray();
    std::size_t index = list.size();
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i].is_object() && list[i].value("uuid", std::string()) == uuid) {
            index = i;
            break;
        }
    }
    if (index == list.size()) {
        return;
    }
    list.erase(list.begin() + static_cast<std::ptrdiff_t>(index));
    bool exists = false;
    if (replacement.uuid != uuid) {
        for (const auto& item : list) {
            if (item.is_object() && item.value("uuid", std::string()) == replacement.uuid) {
                exists = true;  // البديل موجود أصلًا: تكفي نسخة واحدة
                break;
            }
        }
    }
    if (!exists) {
        list.push_back(toJson(replacement));
    }
    cache_.reset();
    auto& favorites = data_["favorites"];
    if (favorites.is_array()) {
        nlohmann::ordered_json kept = nlohmann::ordered_json::array();
        std::set<std::string> seen;
        for (const auto& item : favorites) {
            if (!item.is_string()) {
                continue;
            }
            std::string value = item.get<std::string>();
            if (value == uuid) {
                value = replacement.uuid;
            }
            if (seen.insert(value).second) {
                kept.push_back(value);
            }
        }
        favorites = std::move(kept);
    }
}

void RadioLibrary::markBroken(const std::string& uuid) {
    Lock lock(mutex_);
    for (auto& item : stationsArray()) {
        if (item.is_object() && item.value("uuid", std::string()) == uuid) {
            item["ok"] = false;
            cache_.reset();
            return;
        }
    }
}

nlohmann::ordered_json RadioLibrary::report() const {
    Lock lock(mutex_);
    const auto it = data_.find("report");
    return it == data_.end() ? nlohmann::ordered_json() : *it;
}

double RadioLibrary::lastCheck() const {
    Lock lock(mutex_);
    return value<double>(data_, "last_check", 0.0);
}

void RadioLibrary::setReport(const nlohmann::ordered_json& report, double when) {
    Lock lock(mutex_);
    data_["report"] = report;
    data_["last_check"] = when;
}

std::map<std::string, std::string> RadioLibrary::libraryCountries() const {
    Lock lock(mutex_);
    std::map<std::string, std::string> result;
    for (const auto& station : cached()) {
        if (!station.countrycode.empty()) {
            result[station.countrycode] = station.country;
        }
    }
    return result;
}

}  // namespace ump
