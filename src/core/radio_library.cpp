#include "core/radio_library.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>

#include "app/logging.h"

namespace ump {
namespace {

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

bool RadioLibrary::save() {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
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

std::size_t RadioLibrary::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find("stations");
    return it != data_.end() && it->is_array() ? it->size() : 0;
}

std::vector<RadioStation> RadioLibrary::stations(const std::string& key) const {
    std::vector<RadioStation> result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = data_.find("stations");
        if (it == data_.end() || !it->is_array()) {
            return result;
        }
        const bool collection = !key.empty() && key.rfind(kCollectionPrefix, 0) == 0;
        for (const auto& item : *it) {
            if (!item.is_object()) {
                continue;
            }
            RadioStation station = fromJson(item);
            if (station.uuid.empty() || station.url.empty()) {
                continue;
            }
            if (collection) {
                if (station.source != key.substr(1)) {
                    continue;
                }
            } else if (!key.empty() && key != kWorld && station.countrycode != key) {
                continue;
            }
            result.push_back(std::move(station));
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

std::vector<RadioStation> RadioLibrary::favorites() const {
    std::vector<RadioStation> result;
    const auto all = stations();
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find("favorites");
    if (it == data_.end() || !it->is_array()) {
        return result;
    }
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
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find("favorites");
    if (it == data_.end() || !it->is_array()) {
        return false;
    }
    return std::any_of(it->begin(), it->end(),
                       [&](const auto& item) { return item.is_string() && item.template get<std::string>() == uuid; });
}

void RadioLibrary::setFavorite(const std::string& uuid, bool favorite) {
    std::lock_guard<std::mutex> lock(mutex_);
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

}  // namespace ump
