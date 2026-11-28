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
    if (!favorite) {
        setFavoriteGroup(uuid, "");
    }
}

int RadioLibrary::moveFavorite(const std::string& uuid, int step, const std::string& group) {
    Lock lock(mutex_);
    auto& list = data_["favorites"];
    if (!list.is_array()) {
        return -1;
    }
    // أماكن المفضلة الظاهرة (كلها، أو محطات المجموعة) في القائمة الكاملة
    const auto& all = cached();
    std::vector<std::size_t> shown;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (!list[i].is_string()) {
            continue;
        }
        const std::string id = list[i].get<std::string>();
        if (std::none_of(all.begin(), all.end(), [&](const RadioStation& s) { return s.uuid == id; })) {
            continue;
        }
        if (group.empty() || favoriteGroup(id) == group) {
            shown.push_back(i);
        }
    }
    int index = -1;
    for (std::size_t i = 0; i < shown.size(); ++i) {
        if (list[shown[i]].get<std::string>() == uuid) {
            index = static_cast<int>(i);
        }
    }
    const int target = index + step;
    if (index < 0 || target < 0 || target >= static_cast<int>(shown.size())) {
        return index;
    }
    std::swap(list[shown[static_cast<std::size_t>(index)]], list[shown[static_cast<std::size_t>(target)]]);
    return target;
}

std::vector<std::string> RadioLibrary::favoriteGroups() const {
    Lock lock(mutex_);
    std::vector<std::string> names;
    const auto it = data_.find("favorite_groups");
    if (it != data_.end() && it->is_object()) {
        const auto list = it->find("names");
        if (list != it->end() && list->is_array()) {
            for (const auto& name : *list) {
                if (name.is_string() && !name.get<std::string>().empty()) {
                    names.push_back(name.get<std::string>());
                }
            }
        }
    }
    return names;
}

std::string RadioLibrary::favoriteGroup(const std::string& uuid) const {
    Lock lock(mutex_);
    const auto it = data_.find("favorite_groups");
    if (it == data_.end() || !it->is_object()) {
        return {};
    }
    const auto members = it->find("members");
    if (members == it->end() || !members->is_object()) {
        return {};
    }
    const auto found = members->find(uuid);
    return found != members->end() && found->is_string() ? found->get<std::string>() : std::string();
}

bool RadioLibrary::addFavoriteGroup(const std::string& group) {
    Lock lock(mutex_);
    if (group.empty()) {
        return false;
    }
    auto& groups = data_["favorite_groups"];
    if (!groups.is_object()) {
        groups = nlohmann::ordered_json::object();
    }
    auto& names = groups["names"];
    if (!names.is_array()) {
        names = nlohmann::ordered_json::array();
    }
    for (const auto& name : names) {
        if (name.is_string() && name.get<std::string>() == group) {
            return false;
        }
    }
    names.push_back(group);
    return true;
}

void RadioLibrary::setFavoriteGroup(const std::string& uuid, const std::string& group) {
    Lock lock(mutex_);
    if (group.empty()) {
        const auto it = data_.find("favorite_groups");
        if (it != data_.end() && it->is_object()) {
            const auto members = it->find("members");
            if (members != it->end() && members->is_object()) {
                members->erase(uuid);
            }
        }
        return;
    }
    addFavoriteGroup(group);
    auto& members = data_["favorite_groups"]["members"];
    if (!members.is_object()) {
        members = nlohmann::ordered_json::object();
    }
    members[uuid] = group;
}

bool RadioLibrary::renameFavoriteGroup(const std::string& from, const std::string& to) {
    Lock lock(mutex_);
    const auto names = favoriteGroups();
    if (to.empty() || from == to || std::find(names.begin(), names.end(), from) == names.end() ||
        std::find(names.begin(), names.end(), to) != names.end()) {
        return false;
    }
    auto& groups = data_["favorite_groups"];
    for (auto& name : groups["names"]) {
        if (name.is_string() && name.get<std::string>() == from) {
            name = to;
        }
    }
    auto& members = groups["members"];
    if (members.is_object()) {
        for (auto& item : members.items()) {
            if (item.value().is_string() && item.value().get<std::string>() == from) {
                item.value() = to;
            }
        }
    }
    return true;
}

void RadioLibrary::removeFavoriteGroup(const std::string& group) {
    Lock lock(mutex_);
    const auto it = data_.find("favorite_groups");
    if (it == data_.end() || !it->is_object()) {
        return;
    }
    auto& groups = *it;
    auto& names = groups["names"];
    if (names.is_array()) {
        nlohmann::ordered_json kept = nlohmann::ordered_json::array();
        for (const auto& name : names) {
            if (!(name.is_string() && name.get<std::string>() == group)) {
                kept.push_back(name);
            }
        }
        names = std::move(kept);
    }
    auto& members = groups["members"];
    if (members.is_object()) {
        nlohmann::ordered_json kept = nlohmann::ordered_json::object();
        for (const auto& item : members.items()) {
            if (!(item.value().is_string() && item.value().get<std::string>() == group)) {
                kept[item.key()] = item.value();
            }
        }
        members = std::move(kept);
    }
}

nlohmann::ordered_json RadioLibrary::exportData() const {
    Lock lock(mutex_);
    nlohmann::ordered_json data = nlohmann::ordered_json::object();
    auto stations = nlohmann::ordered_json::array();
    for (const auto& station : cached()) {
        stations.push_back(toJson(station));
    }
    data["stations"] = std::move(stations);
    const auto favorites = data_.find("favorites");
    data["favorites"] = favorites != data_.end() && favorites->is_array() ? *favorites : nlohmann::ordered_json::array();
    const auto groups = data_.find("favorite_groups");
    data["favorite_groups"] = groups != data_.end() && groups->is_object() ? *groups : nlohmann::ordered_json::object();
    return data;
}

std::pair<std::size_t, std::size_t> RadioLibrary::importData(const nlohmann::ordered_json& data) {
    Lock lock(mutex_);
    std::vector<RadioStation> stations;
    const auto list = data.find("stations");
    if (list != data.end() && list->is_array()) {
        for (const auto& item : *list) {
            if (item.is_object()) {
                auto station = fromJson(item);
                if (!station.uuid.empty() && !station.url.empty()) {
                    stations.push_back(std::move(station));
                }
            }
        }
    }
    const std::size_t added = add(stations, true);
    std::size_t favoritesAdded = 0;
    const auto favorites = data.find("favorites");
    if (favorites != data.end() && favorites->is_array()) {
        for (const auto& uuid : *favorites) {
            if (uuid.is_string() && !isFavorite(uuid.get<std::string>()) && get(uuid.get<std::string>())) {
                setFavorite(uuid.get<std::string>(), true);
                ++favoritesAdded;
            }
        }
    }
    const auto groups = data.find("favorite_groups");
    if (groups != data.end() && groups->is_object()) {
        const auto names = groups->find("names");
        if (names != groups->end() && names->is_array()) {
            for (const auto& name : *names) {
                if (name.is_string()) {
                    addFavoriteGroup(name.get<std::string>());
                }
            }
        }
        const auto members = groups->find("members");
        if (members != groups->end() && members->is_object()) {
            for (const auto& item : members->items()) {
                // مجموعتك للمحطة تبقى كما هي
                if (item.value().is_string() && isFavorite(item.key()) && favoriteGroup(item.key()).empty()) {
                    setFavoriteGroup(item.key(), item.value().get<std::string>());
                }
            }
        }
    }
    return {added, favoritesAdded};
}

std::vector<RadioStation> RadioLibrary::favoritesIn(const std::string& group) const {
    Lock lock(mutex_);
    auto list = favorites();
    if (!group.empty()) {
        list.erase(std::remove_if(list.begin(), list.end(),
                                  [&](const RadioStation& s) { return favoriteGroup(s.uuid) != group; }),
                   list.end());
    }
    return list;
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
    // المجموعة تتبع المحطة حين يستبدلها المتتبع
    if (replacement.uuid != uuid) {
        const std::string group = favoriteGroup(uuid);
        if (!group.empty()) {
            setFavoriteGroup(uuid, "");
            setFavoriteGroup(replacement.uuid, group);
        }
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
