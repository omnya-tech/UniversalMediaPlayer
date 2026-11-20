#include "core/radio_tracker.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <map>
#include <set>

#include "core/arabic_text.h"
#include "core/http_client.h"
#include "core/radio_links.h"
#include "core/radio_sources.h"

namespace ump::radio_tracker {
namespace {

using json = nlohmann::ordered_json;

constexpr int kStreamTimeoutSeconds = 10;
constexpr std::size_t kStreamReadBytes = 8192;
constexpr int kMaxPlaylistDepth = 2;
constexpr std::size_t kReportNamesLimit = 30;
constexpr std::size_t kMaxCandidatesTried = 5;
constexpr unsigned long kInvalidServerResponse = 12152;  // ERROR_WINHTTP_INVALID_SERVER_RESPONSE

const char* kKindBetter = "better";
const char* kKindReplacement = "replacement";

double now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool startsWith(const std::string& text, const std::string& prefix) { return text.rfind(prefix, 0) == 0; }

bool endsWith(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// بصمات حاويات الوسائط في أول البايتات (core/media_probe.looks_like_media_bytes).
bool looksLikeMedia(const std::string& head) {
    static const std::vector<std::pair<std::size_t, std::string>> signatures = {
        {0, "ID3"}, {0, "fLaC"}, {0, "OggS"}, {0, "RIFF"}, {0, "RF64"}, {0, "FORM"}, {0, "caff"},
        {0, std::string("\x1a" "E\xdf\xa3", 4)}, {0, "FLV"}, {0, "#!AMR"}, {0, "MAC "}, {0, "wvpk"},
        {0, ".snd"}, {0, ".RMF"}, {0, "TTA1"}, {0, "MPCK"}, {0, "MP+"}, {0, "DSD "}, {0, "FRM8"},
        {0, std::string("\x0bw", 2)}, {0, std::string("\x7f\xfe\x80\x01", 4)}, {0, std::string("\x00\x00\x01", 3)},
        {0, std::string("\x00\x00\x00\x01", 4)}, {0, "riff"}, {0, std::string("\x06\x0e+4", 4)},
        {0, "nut/multimedia"}, {0, std::string(".ra\xfd", 4)}, {0, std::string("\x1f\x07\x00", 3)},
        {0, std::string("0&\xb2u\x8e" "f\xcf\x11", 8)}, {0, std::string("\xb7\xd8\x00 7I\xda\x11", 8)},
        {4, "ftyp"}, {4, "moov"}, {4, "mdat"}, {4, "wide"}, {4, "free"}, {4, "skip"},
    };
    for (const auto& [offset, signature] : signatures) {
        if (head.size() >= offset + signature.size() && head.compare(offset, signature.size(), signature) == 0) {
            return true;
        }
    }
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(head[i]); };
    if (head.size() > 400 && ((byte(0) == 0x47 && byte(188) == 0x47) || (byte(4) == 0x47 && byte(196) == 0x47))) {
        return true;  // MPEG-TS
    }
    // mp3 وAAC بلا وسوم: إطار يبدأ بـ 11 بت من الآحاد، وقد تسبقه أصفار
    std::size_t start = 0;
    while (start < head.size() && head[start] == '\0') {
        ++start;
    }
    return head.size() - start > 1 && byte(start) == 0xFF && (byte(start + 1) & 0xE0) == 0xE0;
}

// أول رابط في قائمة m3u أو pls.
std::string playlistTarget(const std::string& text) {
    std::size_t start = 0;
    while (start < text.size()) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) {
            line.pop_back();
        }
        std::string rest = line;
        const std::string lowered = lower(line);
        if (startsWith(lowered, "file")) {
            std::size_t i = 4;
            while (i < lowered.size() && std::isdigit(static_cast<unsigned char>(lowered[i]))) {
                ++i;
            }
            if (i > 4 && i < lowered.size() && lowered[i] == '=') {
                rest = line.substr(i + 1);
            }
        }
        while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.front()))) {
            rest.erase(rest.begin());
        }
        const std::string restLower = lower(rest);
        if ((startsWith(restLower, "http://") || startsWith(restLower, "https://")) &&
            rest.find_first_of(" \t") == std::string::npos) {
            return rest;
        }
    }
    return {};
}

std::string str(const json& item, const char* key) {
    const auto it = item.find(key);
    return it != item.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::vector<std::string> names(const json& report, const char* key) {
    std::vector<std::string> result;
    const auto it = report.find(key);
    if (it != report.end() && it->is_array()) {
        for (const auto& item : *it) {
            if (item.is_string()) {
                result.push_back(item.get<std::string>());
            }
        }
    }
    return result;
}

std::size_t countOf(const json& report, const char* key) {
    const auto it = report.find(key);
    return it != report.end() && it->is_array() ? it->size() : 0;
}

bool same(const RadioStation& a, const RadioStation& b) {
    return a.uuid == b.uuid && a.name == b.name && a.url == b.url && a.country == b.country &&
           a.countrycode == b.countrycode && a.language == b.language && a.codec == b.codec &&
           a.bitrate == b.bitrate && a.tags == b.tags && a.clickcount == b.clickcount && a.ok == b.ok &&
           a.source == b.source && a.homepage == b.homepage && a.changed == b.changed;
}

std::string key(const std::string& name) { return arabic::normalize(name); }

std::string coreWords(const std::string& name) {
    std::vector<std::string> kept;
    for (const auto& word : arabic::split(arabic::normalize(name))) {
        if (!arabic::genericWords().count(word)) {
            kept.push_back(word);
        }
    }
    return arabic::join(kept);
}

// محاولات البحث: الاسم كاملًا، ثم بلا الكلمات العامة، ثم أطول جزء ثابت الإملاء.
std::vector<std::string> queries(const std::string& name) {
    std::vector<std::string> list{name};
    std::vector<std::string> kept;
    for (const auto& word : arabic::split(name)) {
        if (!arabic::genericWords().count(arabic::normalize(word))) {
            kept.push_back(word);
        }
    }
    for (const auto& query : {arabic::join(kept), arabic::stableFragment(name)}) {
        if (!query.empty() && std::find(list.begin(), list.end(), query) == list.end()) {
            list.push_back(query);
        }
    }
    return list;
}

// محطات الدليل التي هي المحطة نفسها باسم مكتوب بإملاء آخر، الأثبت رابطًا أولًا.
std::vector<RadioStation> findCandidates(const RadioStation& station) {
    const std::string full = arabic::normalize(station.name);
    const std::string core = coreWords(station.name);
    std::map<std::string, RadioStation> found;
    std::vector<std::string> order;
    for (const auto& query : queries(station.name)) {
        for (const auto& candidate : radio_sources::search(query)) {
            if (candidate.uuid == station.uuid) {
                continue;
            }
            if (!station.countrycode.empty() && candidate.countrycode != station.countrycode) {
                continue;
            }
            if (arabic::normalize(candidate.name) == full || (!core.empty() && coreWords(candidate.name) == core)) {
                if (!found.count(candidate.uuid)) {
                    order.push_back(candidate.uuid);
                }
                found[candidate.uuid] = candidate;
            }
        }
    }
    std::vector<RadioStation> ranked;
    for (const auto& uuid : order) {
        ranked.push_back(found[uuid]);
    }
    const double moment = now();
    std::stable_sort(ranked.begin(), ranked.end(), [moment](const RadioStation& a, const RadioStation& b) {
        const auto rank = [moment](const RadioStation& s) {
            return std::make_tuple(!s.ok, -radio_links::stability(s, moment), -s.bitrate, -s.clickcount);
        };
        return rank(a) < rank(b);
    });
    return ranked;
}

json suggestion(const char* kind, const RadioStation& mine, const RadioStation& station) {
    json item = json::object();
    item["kind"] = kind;
    item["uuid"] = mine.uuid;
    item["name"] = mine.name;
    item["bitrate"] = mine.bitrate;
    item["station"] = RadioLibrary::toJson(station);
    return item;
}

std::string localTime(double when) {
    const std::time_t value = static_cast<std::time_t>(when);
    std::tm moment{};
    localtime_s(&moment, &value);
    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &moment);
    return text;
}

}  // namespace

const std::vector<std::string>& frequencies() {
    static const std::vector<std::string> list = {"off", "startup", "daily", "weekly", "monthly"};
    return list;
}

bool isDue(const std::string& frequency, double lastCheck, double current, bool atStartup) {
    if (frequency == "startup") {
        return atStartup;
    }
    double period = 0;
    if (frequency == "daily") {
        period = 86400;
    } else if (frequency == "weekly") {
        period = 7 * 86400;
    } else if (frequency == "monthly") {
        period = 30 * 86400;
    }
    return period > 0 && current - lastCheck >= period;
}

bool checkStream(const std::string& url, int depth) {
    const std::string lowered = lower(url);
    if (!startsWith(lowered, "http://") && !startsWith(lowered, "https://")) {
        return true;  // rtsp وأمثاله لا يُفحص بهذه الطريقة: لا يُرفض بلا دليل
    }
    std::string contentType;
    std::string data;
    try {
        http::Request request;
        request.url = url;
        request.accept = "*/*";
        request.timeoutSeconds = kStreamTimeoutSeconds;
        request.maxBytes = kStreamReadBytes;
        request.contentType = &contentType;
        data = http::fetch(request);
    } catch (const http::Error& error) {
        // خوادم SHOUTcast القديمة ترد «ICY 200 OK» بدل HTTP: بث سليم
        return error.code() == kInvalidServerResponse;
    } catch (const std::exception&) {
        return false;
    }
    if (data.empty()) {
        return false;
    }
    contentType = lower(contentType.substr(0, contentType.find(';')));
    while (!contentType.empty() && std::isspace(static_cast<unsigned char>(contentType.back()))) {
        contentType.pop_back();
    }
    const std::string head = data.substr(0, 2048);
    std::string trimmed = head;
    trimmed.erase(0, std::min(trimmed.find_first_not_of(" \t\r\n"), trimmed.size()));
    static const std::set<std::string> playlistTypes = {
        "audio/x-mpegurl", "audio/mpegurl", "application/x-mpegurl", "application/vnd.apple.mpegurl",
        "audio/x-scpls", "application/pls+xml", "audio/scpls"};
    const std::string path = lowered.substr(0, lowered.find('?'));
    const bool playlist = playlistTypes.count(contentType) || endsWith(path, ".m3u") || endsWith(path, ".m3u8") ||
                          endsWith(path, ".pls") || startsWith(trimmed, "#EXTM3U") || startsWith(trimmed, "[playlist]");
    if (playlist) {
        if (head.find("#EXT-X-") != std::string::npos) {
            return true;  // HLS: القائمة نفسها تتجدد، ووجودها سليمة يكفي
        }
        const std::string target = playlistTarget(head);
        return !target.empty() && depth < kMaxPlaylistDepth && checkStream(target, depth + 1);
    }
    if (startsWith(contentType, "audio/") || startsWith(contentType, "video/") ||
        contentType == "application/ogg" || contentType == "application/aacp" || contentType == "application/x-ogg") {
        return true;
    }
    if (startsWith(contentType, "text/")) {
        return false;
    }
    return looksLikeMedia(data);
}

json check(RadioLibrary& library, const Options& options) {
    const auto step = [&](const char* stage) {
        if (options.cancel && options.cancel()) {
            throw Cancelled();
        }
        if (options.progress) {
            options.progress(stage);
        }
    };
    json report = json::object();
    report["when"] = now();
    report["checked"] = 0;
    report["ok"] = 0;
    for (const char* name : {"updated", "replaced", "broken", "unreachable", "added", "suggestions"}) {
        report[name] = json::array();
    }
    int ok = 0;
    const auto mine = library.stations();
    report["checked"] = mine.size();

    step("links");
    std::vector<std::string> uuids;
    for (const auto& station : mine) {
        uuids.push_back(station.uuid);
    }
    const auto current = radio_sources::byUuids(uuids);
    std::vector<std::pair<RadioStation, std::optional<RadioStation>>> dead;
    for (const auto& station : mine) {
        const auto found = current.find(station.uuid);
        if (found == current.end() || !found->second.ok) {
            dead.emplace_back(station, found == current.end() ? std::nullopt
                                                              : std::optional<RadioStation>(found->second));
            continue;
        }
        const RadioStation& fresh = found->second;
        if (fresh.url != station.url) {
            // رابط جديد في الدليل: يُعتمد بعد أن يعمل من هذا الجهاز
            if (!checkStream(fresh.url)) {
                dead.emplace_back(station, fresh);
                continue;
            }
            report["updated"].push_back(station.name);
        }
        ++ok;
        if (!same(fresh, station)) {
            library.update(station.uuid, fresh);
        }
    }

    step("replacements");
    for (const auto& [station, fresh] : dead) {
        step("replacements");
        // يُجرَّب رابطها في الدليل ثم المحفوظ
        std::vector<std::string> ownLinks;
        if (fresh) {
            ownLinks.push_back(fresh->url);
        }
        if (std::find(ownLinks.begin(), ownLinks.end(), station.url) == ownLinks.end()) {
            ownLinks.push_back(station.url);
        }
        std::string working;
        for (const auto& url : ownLinks) {
            if (checkStream(url)) {
                working = url;
                break;
            }
        }
        if (!working.empty()) {
            ++ok;
            if (working != station.url) {
                report["updated"].push_back(station.name);
            }
            RadioStation kept = fresh ? *fresh : station;
            kept.url = working;
            kept.ok = true;
            library.update(station.uuid, kept);
            continue;
        }
        // تعذّر بحث واحد لا يُسقط الفحص كله ولا يُتلف المحطة بلا دليل
        std::vector<RadioStation> candidates;
        try {
            candidates = findCandidates(station);
        } catch (const radio_sources::DirectoryError&) {
            report["unreachable"].push_back(station.name);
            continue;
        }
        std::optional<RadioStation> best;
        for (std::size_t i = 0; i < candidates.size() && i < kMaxCandidatesTried; ++i) {
            step("replacements");
            if (checkStream(candidates[i].url)) {
                best = candidates[i];
                best->ok = true;
                break;
            }
        }
        if (!best) {
            library.markBroken(station.uuid);
            report["broken"].push_back(station.name);
        } else if (options.autoReplace) {
            library.update(station.uuid, *best);
            report["replaced"].push_back(station.name);
        } else {
            library.markBroken(station.uuid);
            report["suggestions"].push_back(suggestion(kKindReplacement, station, *best));
        }
    }
    report["ok"] = ok;

    step("countries");
    for (const auto& loadedKey : library.loadedKeys()) {
        step("countries");
        std::vector<RadioStation> freshList;
        try {
            freshList = loadedKey == RadioLibrary::kWorld ? radio_sources::worldTop()
                                                          : radio_sources::byCountry(loadedKey);
        } catch (const std::exception&) {
            continue;  // بلد تعذّر: يُراجع في الفحص التالي
        }
        // الجديد باسم محطة عند المستخدم نسخة أخرى منها لا محطة جديدة: لا يُضاف
        std::set<std::string> mineNames;
        for (const auto& station : library.stations(loadedKey)) {
            mineNames.insert(key(station.name));
        }
        std::vector<RadioStation> wanted;
        for (const auto& candidate : freshList) {
            if (!mineNames.count(key(candidate.name))) {
                wanted.push_back(candidate);
            }
        }
        std::vector<RadioStation> added;
        library.add(wanted, false, &added);
        for (const auto& station : added) {
            report["added"].push_back(station.name);
        }
        if (loadedKey == RadioLibrary::kWorld) {
            continue;
        }
        std::map<std::string, std::vector<RadioStation>> byName;
        for (const auto& candidate : freshList) {
            byName[key(candidate.name)].push_back(candidate);
        }
        for (const auto& station : library.stations(loadedKey)) {
            if (!station.bitrate) {
                continue;
            }
            const RadioStation* better = nullptr;
            for (const auto& candidate : byName[key(station.name)]) {
                if (!candidate.ok || candidate.bitrate <= station.bitrate || library.get(candidate.uuid)) {
                    continue;
                }
                if (!better || std::make_pair(candidate.bitrate, candidate.clickcount) >
                                   std::make_pair(better->bitrate, better->clickcount)) {
                    better = &candidate;
                }
            }
            if (better && checkStream(better->url)) {
                report["suggestions"].push_back(suggestion(kKindBetter, station, *better));
            }
        }
    }

    library.setReport(report, report["when"].get<double>());
    library.save();
    return report;
}

void applySuggestion(RadioLibrary& library, const json& item) {
    RadioStation station = RadioLibrary::fromJson(item.value("station", json::object()));
    station.ok = true;
    library.update(str(item, "uuid"), station);
    json report = library.report();
    if (report.is_object() && report.contains("suggestions") && report["suggestions"].is_array()) {
        json kept = json::array();
        for (const auto& existing : report["suggestions"]) {
            if (existing != item) {
                kept.push_back(existing);
            }
        }
        report["suggestions"] = std::move(kept);
        library.setReport(report, library.lastCheck());
    }
    library.save();
}

bool hasChanges(const json& report) {
    for (const char* name : {"updated", "replaced", "broken", "unreachable", "added", "suggestions"}) {
        if (countOf(report, name)) {
            return true;
        }
    }
    return false;
}

std::string formatReport(const json& report, const I18n& i18n) {
    if (!report.is_object() || !report.contains("when")) {
        return i18n.t("tracker_report_none");
    }
    const double when = report["when"].is_number() ? report["when"].get<double>() : 0.0;
    const long long checked = report.value("checked", 0LL);
    std::vector<std::string> lines{
        i18n.format("tracker_report_when", {{"when", localTime(when)}}),
        i18n.format("tracker_report_checked", {{"stations", i18n.countPhrase("count_stations", checked)},
                                                {"ok", std::to_string(report.value("ok", 0LL))}})};
    const std::pair<const char*, const char*> sections[] = {
        {"updated", "tracker_report_updated"},         {"replaced", "tracker_report_replaced"},
        {"broken", "tracker_report_broken"},           {"unreachable", "tracker_report_unreachable"},
        {"added", "tracker_report_added"}};
    for (const auto& [name, textKey] : sections) {
        const auto list = names(report, name);
        if (list.empty()) {
            continue;
        }
        lines.emplace_back();
        lines.push_back(i18n.format(textKey, {{"stations", i18n.countPhrase("count_stations",
                                                                            static_cast<long long>(list.size()))}}));
        for (std::size_t i = 0; i < list.size() && i < kReportNamesLimit; ++i) {
            lines.push_back("- " + list[i]);
        }
        if (list.size() > kReportNamesLimit) {
            lines.push_back(i18n.format("tracker_report_more", {{"count", std::to_string(list.size() - kReportNamesLimit)}}));
        }
    }
    if (const std::size_t count = countOf(report, "suggestions")) {
        lines.emplace_back();
        lines.push_back(i18n.format("tracker_report_suggestions",
                                    {{"stations", i18n.countPhrase("count_stations", static_cast<long long>(count))}}));
    }
    if (!hasChanges(report)) {
        lines.push_back(i18n.t("tracker_report_all_good"));
    }
    return arabic::join(lines, "\n");
}

std::string summary(const json& report, const I18n& i18n) {
    std::vector<std::string> parts;
    const std::pair<const char*, const char*> items[] = {
        {"updated", "tracker_summary_updated"},         {"replaced", "tracker_summary_replaced"},
        {"broken", "tracker_summary_broken"},           {"unreachable", "tracker_summary_unreachable"},
        {"added", "tracker_summary_added"},             {"suggestions", "tracker_summary_suggestions"}};
    for (const auto& [name, textKey] : items) {
        if (const std::size_t count = countOf(report, name)) {
            parts.push_back(i18n.format(textKey, {{"stations", i18n.countPhrase("count_stations",
                                                                                static_cast<long long>(count))}}));
        }
    }
    if (parts.empty()) {
        return {};
    }
    return i18n.format("tracker_summary", {{"details", arabic::join(parts, i18n.t("list_separator"))}});
}

}  // namespace ump::radio_tracker
