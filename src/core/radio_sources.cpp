#include "core/radio_sources.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <thread>

#include <nlohmann/json.hpp>

#include "app/paths.h"
#include "core/arabic_text.h"
#include "core/http_client.h"
#include "core/radio_categories.h"
#include "core/radio_links.h"
#include "core/radio_query.h"

namespace ump::radio_sources {
namespace {

using json = nlohmann::json;

constexpr const char* kDiscoveryHost = "all.api.radio-browser.info";
const std::vector<std::string> kFallbackServers = {"de1.api.radio-browser.info", "de2.api.radio-browser.info",
                                                   "fi1.api.radio-browser.info", "nl1.api.radio-browser.info"};
constexpr double kServersMaxAge = 3600;
constexpr int kRounds = 3;
constexpr int kBrowserSearchLimit = 100;
constexpr int kWorldTopLimit = 1000;

constexpr const char* kIcecastUrl = "https://dir.xiph.org/yp.xml";
constexpr const char* kMp3QuranUrl = "https://www.mp3quran.net/api/v3/radios";
constexpr const char* kSomaFmUrl = "https://somafm.com/channels.json";
constexpr const char* kLautFmSearchUrl = "https://api.laut.fm/search/stations";
constexpr const char* kLautFmStationUrl = "https://api.laut.fm/station/";
constexpr std::size_t kUuidsPerRequest = 300;
constexpr int kLautFmLimit = 100;
constexpr std::size_t kSearchLimit = 300;
constexpr std::size_t kBrowserRequests = 4;
constexpr std::size_t kCategoryTags = 3;
constexpr int kSomaFmWorkers = 8;

double now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// ------------------------------------------------------------------ الإعدادات

std::mutex configMutex;
std::vector<std::string> enabledSources;  // فارغ: كلها
bool mergeCopiesSetting = true;
std::string linkPreferenceSetting = "stable";

bool isEnabled(const std::string& source) {
    const auto list = enabled();
    return std::find(list.begin(), list.end(), source) != list.end();
}

// ------------------------------------------------------------------ أدوات

std::string clean(const std::string& text) { return arabic::join(arabic::split(text)); }

std::string upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string str(const json& item, const char* key) {
    if (!item.is_object()) {
        return {};
    }
    const auto it = item.find(key);
    if (it == item.end() || it->is_null()) {
        return {};
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    if (it->is_number_integer()) {
        return std::to_string(it->get<long long>());
    }
    if (it->is_boolean()) {
        return it->get<bool>() ? "True" : "False";
    }
    return it->dump();
}

long long toInt(const json& item, const char* key, long long fallback = 0) {
    if (!item.is_object()) {
        return fallback;
    }
    const auto it = item.find(key);
    if (it == item.end()) {
        return fallback;
    }
    if (it->is_number()) {
        return it->get<long long>();
    }
    if (it->is_boolean()) {
        return it->get<bool>() ? 1 : 0;
    }
    if (it->is_string()) {
        const std::string text = clean(it->get<std::string>());
        try {
            std::size_t used = 0;
            const long long number = std::stoll(text, &used);
            return used == text.size() ? number : 0;
        } catch (const std::exception&) {
            return 0;
        }
    }
    return 0;
}

json parseJson(const std::string& body) {
    try {
        return json::parse(body);
    } catch (const std::exception& error) {
        throw DirectoryError(error.what());
    }
}

json getJson(const std::string& url) {
    try {
        return parseJson(http::get(url));
    } catch (const http::Error& error) {
        throw DirectoryError(error.what());
    }
}

std::string sha1Prefix(const std::string& text) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    std::string result;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0) != 0) {
        return result;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[20] = {};
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())),
                       static_cast<ULONG>(text.size()), 0);
        BCryptFinishHash(hash, digest, sizeof(digest), 0);
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    char hex[3] = {};
    for (int i = 0; i < 8; ++i) {
        std::snprintf(hex, sizeof(hex), "%02x", digest[i]);
        result += hex;
    }
    return result;
}

// «2026-01-15T06:59:16Z» إلى ثوانٍ منذ 1970؛ 0 لو لا يُفهم.
double isoTime(const std::string& text) {
    std::tm moment{};
    char zone = 0;
    if (std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%c", &moment.tm_year, &moment.tm_mon, &moment.tm_mday,
                    &moment.tm_hour, &moment.tm_min, &moment.tm_sec, &zone) != 7 ||
        zone != 'Z') {
        return 0.0;
    }
    moment.tm_year -= 1900;
    moment.tm_mon -= 1;
    const std::time_t value = _mkgmtime(&moment);
    return value < 0 ? 0.0 : static_cast<double>(value);
}

// ------------------------------------------------------------------ radio-browser

std::mutex serversMutex;
std::vector<std::string> discovered;
double discoveredTime = 0;
bool discoveredValid = false;

std::vector<std::string> discoverServers() {
    static const bool started = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    std::vector<std::string> names;
    if (!started) {
        return names;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* result = nullptr;
    if (getaddrinfo(kDiscoveryHost, "443", &hints, &result) != 0) {
        return names;
    }
    std::set<std::string> found;
    for (addrinfo* item = result; item; item = item->ai_next) {
        char host[NI_MAXHOST] = {};
        if (getnameinfo(item->ai_addr, static_cast<socklen_t>(item->ai_addrlen), host, sizeof(host), nullptr, 0,
                        NI_NAMEREQD) != 0) {
            continue;
        }
        const std::string name = lower(host);
        const std::string suffix = ".api.radio-browser.info";
        if (name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            found.insert(name);
        }
    }
    freeaddrinfo(result);
    names.assign(found.begin(), found.end());
    std::shuffle(names.begin(), names.end(), std::mt19937(std::random_device{}()));
    return names;
}

std::vector<std::string> servers() {
    std::vector<std::string> list;
    {
        std::lock_guard<std::mutex> lock(serversMutex);
        if (!discoveredValid || now() - discoveredTime > kServersMaxAge) {
            discovered = discoverServers();
            discoveredTime = now();
            discoveredValid = true;
        }
        list = discovered;
    }
    for (const auto& name : kFallbackServers) {
        if (std::find(list.begin(), list.end(), name) == list.end()) {
            list.push_back(name);
        }
    }
    return list;
}

json browserRequest(const std::string& path, const std::vector<std::pair<std::string, std::string>>& params = {},
                    const std::string& formBody = {}) {
    const std::string query = params.empty() ? std::string() : "?" + http::urlencode(params);
    std::string lastError = "no server";
    for (int round = 0; round < kRounds; ++round) {
        if (round) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000 * round));
        }
        for (const auto& server : servers()) {
            http::Request request;
            request.url = "https://" + server + path + query;
            request.formBody = formBody;
            try {
                return json::parse(http::fetch(request));
            } catch (const std::exception& error) {
                lastError = error.what();
            }
        }
    }
    {
        // كل الخوادم فشلت: ربما تغيّرت، فتُكتشف من جديد في الطلب التالي
        std::lock_guard<std::mutex> lock(serversMutex);
        discoveredValid = false;
    }
    throw DirectoryError(lastError);
}

RadioStation browserStation(const json& data) {
    RadioStation s;
    s.uuid = str(data, "stationuuid");
    s.name = clean(str(data, "name"));
    std::string url = str(data, "url_resolved");
    if (url.empty()) {
        url = str(data, "url");
    }
    s.url = radio_links::permanentUrl(clean(url));
    s.country = str(data, "country");
    s.countrycode = upper(str(data, "countrycode"));
    s.language = str(data, "language");
    s.codec = str(data, "codec");
    s.bitrate = toInt(data, "bitrate");
    s.tags = str(data, "tags");
    s.clickcount = toInt(data, "clickcount");
    s.ok = toInt(data, "lastcheckok", 1) != 0;
    s.source = kRadioBrowser;
    s.homepage = clean(str(data, "homepage"));
    s.changed = isoTime(str(data, "lastchangetime_iso8601"));
    return s;
}

std::vector<RadioStation> browserStations(const json& data) {
    std::vector<RadioStation> result;
    if (!data.is_array()) {
        return result;
    }
    for (const auto& item : data) {
        if (!item.is_object()) {
            continue;
        }
        RadioStation station = browserStation(item);
        if (!station.url.empty() && !station.name.empty() && !station.uuid.empty()) {
            result.push_back(std::move(station));
        }
    }
    return result;
}

std::vector<RadioStation> browserSearch(const std::string& name, const std::string& countryCode,
                                        const std::string& tag) {
    std::vector<std::pair<std::string, std::string>> params = {
        {"hidebroken", "true"}, {"order", "clickcount"}, {"reverse", "true"},
        {"limit", std::to_string(kBrowserSearchLimit)}};
    if (!clean(name).empty()) {
        params.emplace_back("name", clean(name));
    }
    if (!clean(tag).empty()) {
        params.emplace_back("tag", clean(tag));
    }
    if (!countryCode.empty()) {
        params.emplace_back("countrycode", countryCode);
    }
    return browserStations(browserRequest("/json/stations/search", params));
}

std::vector<RadioStation> browserByCountry(const std::string& code) {
    return browserStations(browserRequest("/json/stations/bycountrycodeexact/" + http::quote(code),
                                          {{"hidebroken", "true"}, {"order", "clickcount"}, {"reverse", "true"}}));
}

// ------------------------------------------------------------------ القوائم المحفوظة

std::vector<RadioStation> parseIcecast(const std::string& xml) {
    const auto decode = [](std::string text) {
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] != '&') {
                out.push_back(text[i]);
                continue;
            }
            const auto end = text.find(';', i);
            if (end == std::string::npos || end - i > 10) {
                out.push_back('&');
                continue;
            }
            const std::string entity = text.substr(i + 1, end - i - 1);
            unsigned long code = 0;
            if (entity == "amp") {
                code = '&';
            } else if (entity == "lt") {
                code = '<';
            } else if (entity == "gt") {
                code = '>';
            } else if (entity == "quot") {
                code = '"';
            } else if (entity == "apos") {
                code = '\'';
            } else if (entity.size() > 1 && entity[0] == '#') {
                code = entity[1] == 'x' || entity[1] == 'X' ? std::strtoul(entity.c_str() + 2, nullptr, 16)
                                                             : std::strtoul(entity.c_str() + 1, nullptr, 10);
            }
            if (code == 0 || code > 0xFFFF) {
                out += text.substr(i, end - i + 1);
            } else {
                out += arabic::narrow(std::wstring(1, static_cast<wchar_t>(code)));
            }
            i = end;
        }
        return out;
    };
    const auto field = [&](const std::string& entry, const std::string& tag) {
        const std::string open = "<" + tag + ">";
        const auto start = entry.find(open);
        if (start == std::string::npos) {
            return std::string();
        }
        const auto end = entry.find("</" + tag + ">", start);
        if (end == std::string::npos) {
            return std::string();
        }
        return clean(decode(entry.substr(start + open.size(), end - start - open.size())));
    };
    static const std::map<std::string, std::string> codecs = {
        {"audio/mpeg", "MP3"}, {"audio/aac", "AAC"},  {"audio/aacp", "AAC+"}, {"application/ogg", "OGG"},
        {"audio/ogg", "OGG"},  {"audio/opus", "OPUS"}, {"audio/flac", "FLAC"}, {"video/webm", "WEBM"},
        {"audio/webm", "WEBM"}};
    if (xml.find("<directory") == std::string::npos && xml.find("<entry>") == std::string::npos) {
        throw DirectoryError("not an Icecast directory");
    }
    std::vector<RadioStation> stations;
    std::set<std::string> seen;
    std::size_t position = 0;
    while ((position = xml.find("<entry>", position)) != std::string::npos) {
        const auto end = xml.find("</entry>", position);
        if (end == std::string::npos) {
            break;
        }
        const std::string entry = xml.substr(position, end - position);
        position = end;
        const std::string url = field(entry, "listen_url");
        const std::string name = field(entry, "server_name");
        const std::string lowered = lower(url);
        if (name.empty() || (lowered.rfind("http://", 0) != 0 && lowered.rfind("https://", 0) != 0) ||
            seen.count(url)) {
            continue;
        }
        seen.insert(url);
        const std::string type = lower(field(entry, "server_type"));
        RadioStation s;
        s.uuid = std::string(kIcecast) + ":" + sha1Prefix(url);
        s.name = name;
        s.url = url;
        if (const auto found = codecs.find(type); found != codecs.end()) {
            s.codec = found->second;
        } else {
            s.codec = upper(type.substr(type.rfind('/') == std::string::npos ? 0 : type.rfind('/') + 1));
        }
        json bitrate = {{"b", field(entry, "bitrate")}};
        s.bitrate = toInt(bitrate, "b");
        s.tags = field(entry, "genre");
        std::replace(s.tags.begin(), s.tags.end(), ' ', ',');
        s.source = kIcecast;
        stations.push_back(std::move(s));
    }
    return stations;
}

std::vector<RadioStation> loadIcecast() {
    try {
        return parseIcecast(http::get(kIcecastUrl, "application/xml"));
    } catch (const http::Error& error) {
        throw DirectoryError(error.what());
    }
}

std::vector<RadioStation> loadMp3Quran() {
    // الاسم بالعربية، والإنجليزي في الوسوم، فيجدها البحث بأي اللغتين
    const auto radios = [](const char* language) {
        const json data = getJson(std::string(kMp3QuranUrl) + "?" + http::urlencode({{"language", language}}));
        std::vector<std::pair<std::string, json>> result;
        if (data.is_object() && data.contains("radios") && data["radios"].is_array()) {
            for (const auto& item : data["radios"]) {
                if (item.is_object()) {
                    result.emplace_back(str(item, "id"), item);
                }
            }
        }
        return result;
    };
    const auto arabicList = radios("ar");
    std::map<std::string, json> english;
    try {
        for (auto& [id, item] : radios("eng")) {
            english[id] = item;
        }
    } catch (const DirectoryError&) {
    }
    std::vector<RadioStation> stations;
    std::set<std::string> seen;
    for (const auto& [id, item] : arabicList) {
        if (seen.count(id)) {
            continue;
        }
        seen.insert(id);
        const std::string url = clean(str(item, "url"));
        const std::string name = clean(str(item, "name"));
        if (url.empty() || name.empty()) {
            continue;
        }
        const std::string other = english.count(id) ? clean(str(english[id], "name")) : std::string();
        RadioStation s;
        s.uuid = std::string(kMp3Quran) + ":" + id;
        s.name = name;
        s.url = url;
        s.language = "arabic";
        s.codec = "MP3";
        s.tags = other.empty() ? "quran" : "quran," + other;
        s.source = kMp3Quran;
        stations.push_back(std::move(s));
    }
    return stations;
}

std::string plsTarget(const std::string& text) {
    std::size_t start = 0;
    while (start < text.size()) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string line = text.substr(start, end - start);
        start = end + 1;
        const auto equal = line.find('=');
        if (equal == std::string::npos) {
            continue;
        }
        const std::string key = lower(clean(line.substr(0, equal)));
        const std::string value = clean(line.substr(equal + 1));
        const std::string lowered = lower(value);
        if (key.rfind("file", 0) == 0 && (lowered.rfind("http://", 0) == 0 || lowered.rfind("https://", 0) == 0)) {
            return value;
        }
    }
    return {};
}

std::vector<RadioStation> loadSomaFm() {
    // القنوات بأعلى جودة MP3، والرابط من داخل ملف pls (رابط البث نفسه)
    const json data = getJson(kSomaFmUrl);
    std::vector<std::pair<json, json>> chosen;
    if (data.is_object() && data.contains("channels") && data["channels"].is_array()) {
        for (const auto& channel : data["channels"]) {
            if (!channel.is_object() || str(channel, "id").empty() || str(channel, "title").empty()) {
                continue;
            }
            std::vector<json> playlists;
            if (channel.contains("playlists") && channel["playlists"].is_array()) {
                for (const auto& p : channel["playlists"]) {
                    if (p.is_object() && !str(p, "url").empty()) {
                        playlists.push_back(p);
                    }
                }
            }
            std::stable_sort(playlists.begin(), playlists.end(), [](const json& a, const json& b) {
                const auto key = [](const json& p) {
                    return std::make_pair(str(p, "format") != "mp3", str(p, "quality") != "highest");
                };
                return key(a) < key(b);
            });
            if (!playlists.empty()) {
                chosen.emplace_back(channel, playlists.front());
            }
        }
    }
    std::vector<std::string> urls(chosen.size());
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> workers;
    for (int w = 0; w < kSomaFmWorkers; ++w) {
        workers.emplace_back([&] {
            for (std::size_t i = next++; i < chosen.size(); i = next++) {
                const std::string playlist = str(chosen[i].second, "url");
                try {
                    const std::string target = plsTarget(http::get(playlist, "*/*"));
                    urls[i] = target.empty() ? playlist : target;
                } catch (const std::exception&) {
                    urls[i] = playlist;
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    std::vector<RadioStation> stations;
    for (std::size_t i = 0; i < chosen.size(); ++i) {
        const auto& [channel, playlist] = chosen[i];
        RadioStation s;
        s.uuid = std::string(kSomaFm) + ":" + str(channel, "id");
        s.name = clean(str(channel, "title"));
        s.url = urls[i];
        s.language = "english";
        s.codec = upper(str(playlist, "format"));
        std::vector<std::string> genres;
        std::string genre = clean(str(channel, "genre"));
        std::size_t start = 0;
        while (start <= genre.size()) {
            const auto bar = genre.find('|', start);
            const std::string part = genre.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
            if (!part.empty()) {
                genres.push_back(part);
            }
            if (bar == std::string::npos) {
                break;
            }
            start = bar + 1;
        }
        s.tags = arabic::join(genres, ",");
        s.clickcount = toInt(channel, "listeners");
        s.source = kSomaFm;
        stations.push_back(std::move(s));
    }
    return stations;
}

double catalogMaxAge(const std::string& source) { return source == kIcecast ? 86400.0 : 7 * 86400.0; }

std::mutex catalogMutex;
std::map<std::string, std::pair<double, std::vector<RadioStation>>> catalogs;

std::filesystem::path cachePath(const std::string& source) {
    return paths::appDataDir() / L"radio_catalogs" / arabic::widen(source + ".json");
}

std::optional<std::pair<double, std::vector<RadioStation>>> readCache(const std::string& source) {
    std::ifstream in(cachePath(source), std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    try {
        const auto data = nlohmann::ordered_json::parse(in);
        std::vector<RadioStation> stations;
        if (data.contains("stations") && data["stations"].is_array()) {
            for (const auto& item : data["stations"]) {
                if (!item.is_object()) {
                    continue;
                }
                RadioStation station = RadioLibrary::fromJson(item);
                if (!station.uuid.empty() && !station.url.empty() && !station.name.empty()) {
                    stations.push_back(std::move(station));
                }
            }
        }
        const double when = data.contains("time") && data["time"].is_number() ? data["time"].get<double>() : 0.0;
        return std::make_pair(when, std::move(stations));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

void writeCache(const std::string& source, double when, const std::vector<RadioStation>& stations) {
    const auto path = cachePath(source);
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    nlohmann::ordered_json data = nlohmann::ordered_json::object();
    data["time"] = when;
    auto list = nlohmann::ordered_json::array();
    for (const auto& station : stations) {
        list.push_back(RadioLibrary::toJson(station));
    }
    data["stations"] = std::move(list);
    auto temp = path;
    temp += L".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << data.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
        if (!out.good()) {
            return;
        }
    }
    MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// قائمة المصدر كاملة: من الذاكرة، أو من الجهاز، أو من الإنترنت لو قدُمت.
std::vector<RadioStation> catalog(const std::string& source) {
    const double current = now();
    std::optional<std::pair<double, std::vector<RadioStation>>> cached;
    {
        std::lock_guard<std::mutex> lock(catalogMutex);
        if (const auto found = catalogs.find(source); found != catalogs.end()) {
            cached = found->second;
        }
    }
    if (!cached) {
        cached = readCache(source);
    }
    if (cached && current - cached->first < catalogMaxAge(source)) {
        std::lock_guard<std::mutex> lock(catalogMutex);
        catalogs[source] = *cached;
        return cached->second;
    }
    std::vector<RadioStation> stations;
    try {
        if (source == kIcecast) {
            stations = loadIcecast();
        } else if (source == kMp3Quran) {
            stations = loadMp3Quran();
        } else if (source == kSomaFm) {
            stations = loadSomaFm();
        }
    } catch (const DirectoryError&) {
        if (cached) {
            return cached->second;
        }
        throw;
    }
    if (stations.empty() && cached) {
        return cached->second;  // رد فارغ من خادم مضطرب لا يمحو المحفوظ
    }
    {
        std::lock_guard<std::mutex> lock(catalogMutex);
        catalogs[source] = {current, stations};
    }
    writeCache(source, current, stations);
    return stations;
}

// ------------------------------------------------------------------ laut.fm

std::optional<RadioStation> lautFmStation(const json& station) {
    if (!station.is_object()) {
        return std::nullopt;
    }
    const std::string name = str(station, "name");
    const std::string url = clean(str(station, "stream_url"));
    if (name.empty() || url.empty()) {
        return std::nullopt;
    }
    RadioStation s;
    s.uuid = std::string(kLautFm) + ":" + name;
    const std::string display = str(station, "display_name");
    s.name = clean(display.empty() ? name : display);
    s.url = url;
    s.codec = "MP3";
    std::vector<std::string> genres;
    if (station.contains("genres") && station["genres"].is_array()) {
        for (const auto& genre : station["genres"]) {
            if (genre.is_string() && !genre.get<std::string>().empty()) {
                genres.push_back(genre.get<std::string>());
            }
        }
    }
    s.tags = arabic::join(genres, ",");
    s.ok = !(station.contains("active") && station["active"].is_boolean() && !station["active"].get<bool>());
    s.source = kLautFm;
    return s;
}

std::vector<RadioStation> lautFmSearch(const std::string& text) {
    const json data = getJson(std::string(kLautFmSearchUrl) + "?" +
                              http::urlencode({{"query", text}, {"limit", std::to_string(kLautFmLimit)}}));
    std::vector<RadioStation> stations;
    std::set<std::string> seen;
    if (!data.is_object() || !data.contains("results") || !data["results"].is_array()) {
        return stations;
    }
    for (const auto& group : data["results"]) {
        if (!group.is_object() || !group.contains("items") || !group["items"].is_array()) {
            continue;
        }
        for (const auto& item : group["items"]) {
            if (!item.is_object() || !item.contains("station") || !item["station"].is_object()) {
                continue;
            }
            auto station = lautFmStation(item["station"]);
            if (!station || seen.count(station->uuid)) {
                continue;
            }
            seen.insert(station->uuid);
            stations.push_back(std::move(*station));
        }
    }
    return stations;
}

// ------------------------------------------------------------------ البحث

using radio_query::Query;

std::vector<RadioStation> matching(const std::vector<RadioStation>& stations, const Query& query) {
    std::vector<RadioStation> result;
    if (query.words.empty()) {
        for (const auto& s : stations) {
            if (query.country.empty() || s.countrycode == query.country) {
                result.push_back(s);
            }
        }
        return result;
    }
    // نصف كلمات البحث على الأقل، وواحدة على الأقل
    const int needed = std::max(1, static_cast<int>((query.words.size() + 1) / 2));
    for (const auto& s : stations) {
        if (radio_query::match(query, s) >= needed) {
            result.push_back(s);
        }
    }
    return result;
}

struct BrowserRequest {
    std::string name;
    std::string tag;
    bool wholeCountry = false;
    bool operator==(const BrowserRequest& other) const {
        return name == other.name && tag == other.tag && wholeCountry == other.wholeCountry;
    }
};

std::vector<BrowserRequest> browserRequests(const Query& query) {
    std::vector<BrowserRequest> requests;
    if (query.words.empty()) {
        if (!query.country.empty()) {
            requests.push_back({"", "", true});
        }
        return requests;
    }
    const auto add = [&](const BrowserRequest& request) {
        if (std::find(requests.begin(), requests.end(), request) == requests.end()) {
            requests.push_back(request);
        }
    };
    std::vector<std::string> names;
    for (std::size_t i = 0; i < query.words.size(); ++i) {
        if (!radio_query::isTagWord(query.words[i])) {
            names.push_back(query.originals[i]);
        }
    }
    const std::string text = arabic::join(names);
    if (!text.empty() && !arabic::hasArabic(text)) {
        add({text, "", false});
    } else if (!text.empty()) {
        const std::string fragment = arabic::stableFragment(text);
        if (!fragment.empty()) {
            add({fragment, "", false});
        }
    }
    for (std::size_t i = 0; i < query.words.size(); ++i) {
        if (!radio_query::isTagWord(query.words[i]) && arabic::hasArabic(query.originals[i])) {
            const std::string latin = radio_query::firstLatin(query.forms[i]);
            if (!latin.empty()) {
                add({latin, "", false});
            }
        }
    }
    const auto tags = query.tags();
    for (std::size_t i = 0; i < tags.size() && i < 2; ++i) {
        add({"", tags[i], false});
    }
    if (!tags.empty()) {
        add({tags[0], "", false});
    }
    const bool arabicText = std::any_of(query.originals.begin(), query.originals.end(),
                                        [](const std::string& o) { return arabic::hasArabic(o); });
    if (!query.country.empty() && arabicText) {
        // بحث عربي والبلد معروف: محطات البلد كلها، فتُطابق بأسمائها وحروفها الساكنة
        requests.insert(requests.begin(), BrowserRequest{"", "", true});
    }
    if (requests.empty()) {
        add({arabic::join(query.originals), "", false});
    }
    if (requests.size() > kBrowserRequests) {
        requests.resize(kBrowserRequests);
    }
    return requests;
}

std::vector<RadioStation> searchBrowser(const Query& query) {
    const auto requests = browserRequests(query);
    std::vector<std::future<std::vector<RadioStation>>> futures;
    for (const auto& request : requests) {
        futures.push_back(std::async(std::launch::async, [request, &query] {
            if (request.wholeCountry) {
                return browserByCountry(query.country);
            }
            return browserSearch(request.name, query.country, request.tag);
        }));
    }
    std::vector<RadioStation> found;
    std::size_t errors = 0;
    for (auto& future : futures) {
        try {
            auto part = future.get();
            found.insert(found.end(), part.begin(), part.end());
        } catch (const std::exception&) {
            ++errors;
        }
    }
    if (!requests.empty() && errors == requests.size()) {
        throw DirectoryError("radio-browser did not answer");
    }
    return matching(found, query);
}

std::vector<RadioStation> searchLautFm(const Query& query) {
    if (query.words.empty() || !query.country.empty()) {
        return {};
    }
    std::vector<std::string> latin;
    for (const auto& forms : query.forms) {
        const std::string word = radio_query::firstLatin(forms);
        if (!word.empty()) {
            latin.push_back(word);
        }
    }
    const std::string text = latin.empty() ? query.text : arabic::join(latin);
    return matching(lautFmSearch(text), query);
}

std::vector<RadioStation> searchSource(const std::string& source, const Query& query) {
    if (source == kRadioBrowser) {
        return searchBrowser(query);
    }
    if (source == kLautFm) {
        return searchLautFm(query);
    }
    if (!query.country.empty() || query.words.empty()) {
        return {};  // البلد معروف في radio-browser وحده
    }
    return matching(catalog(source), query);
}

std::string urlKey(const std::string& url) {
    std::string text = lower(clean(url));
    for (const char* scheme : {"https://", "http://"}) {
        if (text.rfind(scheme, 0) == 0) {
            text = text.substr(std::char_traits<char>::length(scheme));
        }
    }
    while (!text.empty() && (text.back() == '/' || text.back() == ';' || text.back() == '?')) {
        text.pop_back();
    }
    return text;
}

std::vector<RadioStation> merge(const std::vector<RadioStation>& stations, const Query& query) {
    using Order = std::tuple<bool, int, bool, bool, int, long long, long long>;
    const std::string wanted = arabic::join(query.words);
    const auto& order = sources();
    std::map<std::string, std::pair<Order, std::size_t>> best;
    std::vector<std::string> keys;  // ترتيب أول ظهور، كقاموس بايثون
    for (std::size_t i = 0; i < stations.size(); ++i) {
        const auto& station = stations[i];
        const bool exact = !wanted.empty() && arabic::join(radio_query::wordsOf(station.name)) == wanted;
        const auto position = std::find(order.begin(), order.end(), station.source);
        const Order rank{!exact,
                         -radio_query::match(query, station),
                         !radio_query::nameMatch(query, station),
                         !station.ok,
                         position == order.end() ? 99 : static_cast<int>(position - order.begin()),
                         -station.clickcount,
                         -station.bitrate};
        const std::string key = urlKey(station.url);
        const auto found = best.find(key);
        if (found == best.end()) {
            best.emplace(key, std::make_pair(rank, i));
            keys.push_back(key);
        } else if (rank < found->second.first) {
            found->second = {rank, i};
        }
    }
    std::vector<std::pair<Order, std::size_t>> ranked;
    for (const auto& key : keys) {
        ranked.push_back(best[key]);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<RadioStation> result;
    for (const auto& [rank, index] : ranked) {
        result.push_back(stations[index]);
    }
    bool mergeCopies = true;
    std::string preference;
    {
        std::lock_guard<std::mutex> lock(configMutex);
        mergeCopies = mergeCopiesSetting;
        preference = linkPreferenceSetting;
    }
    if (mergeCopies) {
        result = radio_links::collapse(result, {}, preference);
    }
    if (result.size() > kSearchLimit) {
        result.resize(kSearchLimit);
    }
    return result;
}

std::vector<RadioStation> categoryStations(const radio_categories::Category& category) {
    // الأشهر بكل وسم من وسوم المجال، والمصادر الكاملة منه، معًا
    std::vector<std::future<std::vector<RadioStation>>> jobs;
    if (isEnabled(kRadioBrowser)) {
        for (std::size_t i = 0; i < category.tags.size() && i < kCategoryTags; ++i) {
            const std::string tag = category.tags[i];
            jobs.push_back(std::async(std::launch::async, [tag] { return browserSearch("", "", tag); }));
        }
    }
    for (const auto& source : category.collections) {
        if (isEnabled(source)) {
            jobs.push_back(std::async(std::launch::async, [source] { return catalog(source); }));
        }
    }
    std::vector<RadioStation> found;
    std::size_t errors = 0;
    for (auto& job : jobs) {
        try {
            auto part = job.get();
            found.insert(found.end(), part.begin(), part.end());
        } catch (const std::exception&) {
            ++errors;
        }
    }
    if (!jobs.empty() && errors == jobs.size()) {
        throw DirectoryError("no source answered");
    }
    std::vector<RadioStation> unique;
    std::set<std::string> seen;
    for (auto& station : found) {
        if (radio_categories::inCategory(station, category) && !seen.count(station.uuid)) {
            seen.insert(station.uuid);
            unique.push_back(std::move(station));
        }
    }
    return unique;
}

}  // namespace

const std::vector<std::string>& sources() {
    static const std::vector<std::string> list = {kRadioBrowser, kMp3Quran, kSomaFm, kLautFm, kIcecast};
    return list;
}

const std::vector<std::string>& collections() {
    static const std::vector<std::string> list = {kMp3Quran, kSomaFm};
    return list;
}

std::string sourceName(const std::string& source) {
    if (source == kRadioBrowser) {
        return "radio-browser.info";
    }
    if (source == kIcecast) {
        return "Icecast (dir.xiph.org)";
    }
    if (source == kMp3Quran) {
        return "mp3quran.net";
    }
    if (source == kLautFm) {
        return "laut.fm";
    }
    if (source == kSomaFm) {
        return "SomaFM";
    }
    return source;
}

std::string collectionKey(const std::string& source) { return RadioLibrary::kCollectionPrefix + source; }

void configure(const std::vector<std::string>& wanted, bool mergeCopies, const std::string& linkPreference) {
    std::lock_guard<std::mutex> lock(configMutex);
    enabledSources.clear();
    for (const auto& source : sources()) {
        if (std::find(wanted.begin(), wanted.end(), source) != wanted.end()) {
            enabledSources.push_back(source);
        }
    }
    mergeCopiesSetting = mergeCopies;
    linkPreferenceSetting = linkPreference == "quality" ? "quality" : "stable";
}

std::vector<std::string> enabled() {
    std::lock_guard<std::mutex> lock(configMutex);
    return enabledSources.empty() ? sources() : enabledSources;
}

std::vector<RadioStation> byCountry(const std::string& code) {
    if (const auto* category = radio_categories::keyCategory(code)) {
        return categoryStations(*category);
    }
    if (code.rfind(RadioLibrary::kCollectionPrefix, 0) == 0) {
        const std::string source = code.substr(1);
        if (std::find(collections().begin(), collections().end(), source) != collections().end()) {
            return catalog(source);
        }
    }
    return browserByCountry(code);
}

std::vector<RadioStation> worldTop() {
    return browserStations(browserRequest("/json/stations/search", {{"hidebroken", "true"},
                                                                   {"order", "clickcount"},
                                                                   {"reverse", "true"},
                                                                   {"limit", std::to_string(kWorldTopLimit)}}));
}

std::vector<RadioCountry> countries() {
    const json data = browserRequest("/json/countries");
    std::vector<RadioCountry> result;
    if (!data.is_array()) {
        return result;
    }
    for (const auto& item : data) {
        const std::string code = upper(str(item, "iso_3166_1"));
        const long long count = toInt(item, "stationcount");
        if (code.size() == 2 && count) {
            const std::string name = str(item, "name");
            result.emplace_back(code, name.empty() ? code : name, count);
        }
    }
    return result;
}

void reportClick(const std::string& uuid) {
    if (uuid.empty() || sourceOf(uuid) != kRadioBrowser) {
        return;  // من غير radio-browser
    }
    try {
        browserRequest("/json/url/" + http::quote(uuid));
    } catch (const std::exception&) {
    }
}

std::string sourceOf(const std::string& uuid) {
    const auto colon = uuid.find(':');
    if (colon != std::string::npos) {
        const std::string prefix = uuid.substr(0, colon);
        if (prefix == kManual || std::find(sources().begin(), sources().end(), prefix) != sources().end()) {
            return prefix;
        }
    }
    return kRadioBrowser;
}

std::vector<RadioStation> search(const std::string& text) { return searchAll(text, {}, {}).stations; }

std::map<std::string, RadioStation> byUuids(const std::vector<std::string>& uuids) {
    std::map<std::string, std::vector<std::string>> groups;
    for (const auto& uuid : uuids) {
        if (!uuid.empty()) {
            groups[sourceOf(uuid)].push_back(uuid);
        }
    }
    std::map<std::string, RadioStation> found;
    // radio-browser بطلبات POST مجمّعة: آلاف المعرّفات لا تسعها خانة الرابط
    const auto& browser = groups[kRadioBrowser];
    for (std::size_t start = 0; start < browser.size(); start += kUuidsPerRequest) {
        const std::vector<std::string> chunk(
            browser.begin() + static_cast<std::ptrdiff_t>(start),
            browser.begin() + static_cast<std::ptrdiff_t>(std::min(browser.size(), start + kUuidsPerRequest)));
        const json data = browserRequest("/json/stations/byuuid", {}, http::urlencode({{"uuids", arabic::join(chunk, ",")}}));
        for (auto& station : browserStations(data)) {
            found[station.uuid] = station;
        }
    }
    for (const auto& [source, wanted] : groups) {
        if (source == kRadioBrowser || source == kManual || wanted.empty()) {
            continue;
        }
        if (source == kLautFm) {
            for (const auto& uuid : wanted) {
                try {
                    const auto station = lautFmStation(getJson(kLautFmStationUrl + http::quote(uuid.substr(uuid.find(':') + 1), "")));
                    if (station) {
                        found[station->uuid] = *station;
                    }
                } catch (const std::exception&) {
                }
            }
            continue;
        }
        try {
            std::map<std::string, RadioStation> current;
            for (auto& station : catalog(source)) {
                current[station.uuid] = std::move(station);
            }
            for (const auto& uuid : wanted) {
                if (const auto it = current.find(uuid); it != current.end()) {
                    found[uuid] = it->second;
                }
            }
        } catch (const std::exception&) {
        }
    }
    return found;
}

SearchResult searchAll(const std::string& text, const std::vector<std::string>& wanted,
                       const std::vector<RadioStation>& mine, const std::string& countryCode) {
    const Query query = radio_query::parse(text, countryCode);
    std::vector<std::string> chosen;
    const auto base = wanted.empty() ? enabled() : wanted;
    for (const auto& source : base) {
        if (std::find(sources().begin(), sources().end(), source) != sources().end()) {
            chosen.push_back(source);
        }
    }
    SearchResult result;
    if (query.empty()) {
        return result;
    }
    // المضافة برابطها لا مصدر لها: تظهر مع أي مصدر
    std::vector<RadioStation> found;
    for (const auto& station : matching(mine, query)) {
        if (station.source == kManual ||
            std::find(chosen.begin(), chosen.end(), station.source) != chosen.end()) {
            found.push_back(station);
        }
    }
    std::vector<std::future<std::vector<RadioStation>>> futures;
    for (const auto& source : chosen) {
        futures.push_back(std::async(std::launch::async, [source, &query] { return searchSource(source, query); }));
    }
    for (std::size_t i = 0; i < chosen.size(); ++i) {
        try {
            auto part = futures[i].get();
            found.insert(found.end(), part.begin(), part.end());
        } catch (const std::exception&) {
            result.failed.push_back(chosen[i]);
        }
    }
    if (!chosen.empty() && result.failed.size() == chosen.size() && found.empty()) {
        throw DirectoryError("all sources failed");
    }
    result.stations = merge(found, query);
    return result;
}

}  // namespace ump::radio_sources
