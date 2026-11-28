#include "core/radio_links.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <regex>
#include <set>

#include "core/arabic_text.h"
#include "core/radio_query.h"

namespace ump::radio_links {
namespace {

constexpr double kYear = 365.0 * 86400.0;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

struct UrlParts {
    std::string scheme;
    std::string host;
    std::string path;
    std::string query;
};

UrlParts splitUrl(const std::string& url) {
    UrlParts parts;
    std::string rest = url;
    const auto fragment = rest.find('#');
    if (fragment != std::string::npos) {
        rest.resize(fragment);
    }
    const auto question = rest.find('?');
    if (question != std::string::npos) {
        parts.query = rest.substr(question + 1);
        rest.resize(question);
    }
    const auto colon = rest.find(':');
    if (colon != std::string::npos && colon > 0 &&
        std::all_of(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(colon), [](unsigned char c) {
            return std::isalnum(c) || c == '+' || c == '-' || c == '.';
        })) {
        parts.scheme = lower(rest.substr(0, colon));
        rest = rest.substr(colon + 1);
    }
    if (rest.rfind("//", 0) == 0) {
        rest = rest.substr(2);
        const auto slash = rest.find('/');
        std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
        parts.path = slash == std::string::npos ? std::string() : rest.substr(slash);
        if (const auto at = authority.rfind('@'); at != std::string::npos) {
            authority = authority.substr(at + 1);
        }
        if (!authority.empty() && authority.front() == '[') {
            const auto close = authority.find(']');
            authority = authority.substr(1, close == std::string::npos ? std::string::npos : close - 1);
        } else if (const auto port = authority.find(':'); port != std::string::npos) {
            authority.resize(port);
        }
        parts.host = lower(authority);
    } else {
        parts.path = rest;
    }
    return parts;
}

std::string domain(const std::string& host) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= host.size()) {
        const auto dot = host.find('.', start);
        const std::string part = host.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!part.empty()) {
            parts.push_back(part);
        }
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    const auto tail = [&](std::size_t count) {
        count = std::min(count, parts.size());
        std::vector<std::string> last(parts.end() - static_cast<std::ptrdiff_t>(count), parts.end());
        return arabic::join(last, ".");
    };
    if (parts.size() >= 3 && parts.back().size() == 2) {
        const std::string& second = parts[parts.size() - 2];
        if (second == "co" || second == "com" || second == "org" || second == "net" || second == "gov" ||
            second == "ac") {
            return tail(3);
        }
    }
    return tail(2);
}

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

const RadioStation* mostStable(const std::vector<const RadioStation*>& members, double now) {
    const RadioStation* best = nullptr;
    double bestScore = 0;
    for (const auto* station : members) {
        const double score = stability(*station, now);
        if (!best || score > bestScore || (score == bestScore && station->uuid > best->uuid)) {
            best = station;
            bestScore = score;
        }
    }
    return best;
}

const RadioStation* bestQuality(const std::vector<const RadioStation*>& members, double now) {
    const RadioStation* best = nullptr;
    auto key = [&](const RadioStation* s) {
        return std::make_tuple(s->ok, s->bitrate, stability(*s, now), s->uuid);
    };
    for (const auto* station : members) {
        if (!best || key(station) > key(best)) {
            best = station;
        }
    }
    return best;
}

}  // namespace

std::string urlHost(const std::string& url) { return splitUrl(url).host; }

std::string permanentUrl(const std::string& url) {
    std::string trimmed = url;
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) {
        trimmed.pop_back();
    }
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) {
        trimmed.erase(trimmed.begin());
    }
    const UrlParts parts = splitUrl(trimmed);
    static const std::regex zeno(R"(^stream(-\d+)?\.zeno\.fm$)");
    static const std::regex radiojar(R"(^(n\d+|stream)\.radiojar\.com$)");
    std::string path = parts.path;
    while (!path.empty() && path.back() == '/') {
        path.pop_back();
    }
    const bool simplePath = std::count(path.begin(), path.end(), '/') == 1 && path.size() > 1;
    if (simplePath && std::regex_match(parts.host, zeno)) {
        return "https://stream.zeno.fm" + path;
    }
    if (simplePath && std::regex_match(parts.host, radiojar)) {
        return "https://stream.radiojar.com" + path;
    }
    return url;
}

std::string groupKey(const RadioStation& station) {
    static const std::regex quality(
        R"(\(\s*\d{2,3}\s*(k\w*)?\s*\)|\b\d{2,3}\s*(k|kb|kbps|kbit|kbits)\b|)"
        R"(\b(aac\+?|aacp|mp3|ogg|opus|flac|hls|hd|sd|lq|hq|low|high|mobile|backup|mirror)\b)",
        std::regex::icase);
    const std::string name = std::regex_replace(station.name, quality, " ");
    auto words = radio_query::wordsOf(name);
    if (words.empty()) {
        words = radio_query::wordsOf(station.name);
    }
    return station.countrycode + "\x1f" + arabic::join(words);
}

double stability(const RadioStation& station, double now) {
    static const std::regex tokenParams(
        R"((^|&)(rj-tok|rj-ttl|zs|token|tok|sid|session|sessionid|auth|hash|expires|)"
        R"(exp|e|st|key|signature|sig|listening-from-radio-garden|t|ts|timestamp)=)",
        std::regex::icase);
    static const std::regex ipHost(R"(^\d{1,3}(\.\d{1,3}){3}$)");
    const UrlParts parts = splitUrl(station.url);
    double score = station.ok ? 1000.0 : 0.0;
    if (!parts.query.empty()) {
        score -= std::regex_search(parts.query, tokenParams) ? 400 : 40;
    }
    if (std::regex_match(parts.host, ipHost)) {
        score -= 200;
    }
    const std::string homepage = urlHost(station.homepage);
    if (!homepage.empty() && !parts.host.empty() && domain(homepage) == domain(parts.host)) {
        score += 150;
    }
    const std::string path = lower(parts.path);
    for (const char* word : {"backup", "mirror", "relay", "proxy"}) {
        if (parts.host.find(word) != std::string::npos || path.find(word) != std::string::npos) {
            score -= 60;
            break;
        }
    }
    if (station.changed > 0) {
        score += std::min(5.0, std::max(0.0, (now - station.changed) / kYear)) * 20;
    }
    score += std::min(60.0, std::log10(static_cast<double>(std::max(0LL, station.clickcount)) + 1) * 15);
    if (lower(station.url).rfind("https://", 0) == 0) {
        score += 10;
    }
    score += static_cast<double>(std::min(station.bitrate, 320LL)) / 64.0;
    return score;
}

namespace {

// مفتاح البث نفسه، لتُدمج نسخ المحطة التي أضافها الناس بأسماء مختلفة قليلًا
// («القرآن» و«القران»، أو رقم في آخر الاسم) وهي تبث نفس البث. إن كان آخر
// المسار رمزًا مميزًا (كرمز radiojar أو اسم القارئ في qurango) كفى النطاق
// معه، فيُدمج stream وn0c وbackup. وإلا فالعنوان كاملًا بمنفذه، لأن «/;»
// و«/stream» تتكرر في محطات مختلفة على نفس الخدمة.
std::string streamKey(const RadioStation& station) {
    std::string url = lower(permanentUrl(station.url));
    if (const auto cut = url.find_first_of("?#"); cut != std::string::npos) {
        url.resize(cut);
    }
    if (const auto scheme = url.find("://"); scheme != std::string::npos) {
        url = url.substr(scheme + 3);
    }
    while (!url.empty() && (url.back() == '/' || url.back() == ';')) {
        url.pop_back();
    }
    const auto slash = url.find('/');
    if (url.empty() || slash == std::string::npos) {
        return url;
    }
    std::string path = url.substr(slash);
    std::string last = path.substr(path.rfind('/') + 1);
    if (const auto dot = last.rfind('.'); dot != std::string::npos) {
        last.resize(dot);
    }
    static const std::set<std::string> generic = {"stream", "listen", "live", "radio", "play", "main",
                                                  "high", "low", "mobile", "hq", "lq", "aac", "mp3", "audio"};
    const bool distinctive = last.size() >= 6 && !generic.count(last);
    if (!distinctive) {
        return url;
    }
    return domain(splitUrl(station.url).host) + path;
}

std::size_t findRoot(std::vector<std::size_t>& parent, std::size_t i) {
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

}  // namespace

std::vector<RadioStation> collapse(const std::vector<RadioStation>& stations, const std::set<std::string>& keep,
                                   const std::string& prefer) {
    const double now = nowSeconds();
    // تُجمع المحطة مع غيرها إن اتفقا في الاسم بعد التطبيع أو في البث نفسه
    std::vector<std::size_t> parent(stations.size());
    for (std::size_t i = 0; i < parent.size(); ++i) {
        parent[i] = i;
    }
    std::map<std::string, std::size_t> byName;
    std::map<std::string, std::size_t> byStream;
    const auto join = [&](std::map<std::string, std::size_t>& seen, const std::string& key, std::size_t i) {
        if (key.empty()) {
            return;
        }
        const auto [it, added] = seen.emplace(key, i);
        if (!added) {
            const std::size_t a = findRoot(parent, it->second);
            const std::size_t b = findRoot(parent, i);
            if (a != b) {
                parent[std::max(a, b)] = std::min(a, b);
            }
        }
    };
    for (std::size_t i = 0; i < stations.size(); ++i) {
        join(byName, groupKey(stations[i]), i);
        join(byStream, streamKey(stations[i]), i);
    }
    std::map<std::size_t, std::vector<const RadioStation*>> groups;
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < stations.size(); ++i) {
        const std::size_t root = findRoot(parent, i);
        auto& members = groups[root];
        if (members.empty()) {
            order.push_back(root);
        }
        members.push_back(&stations[i]);
    }
    std::vector<RadioStation> chosen;
    chosen.reserve(order.size());
    for (const auto& key : order) {
        const auto& members = groups[key];
        const RadioStation* pick = nullptr;
        for (const auto* station : members) {
            if (keep.count(station->uuid)) {
                pick = station;
                break;
            }
        }
        if (!pick) {
            pick = prefer == "quality" ? bestQuality(members, now) : mostStable(members, now);
        }
        chosen.push_back(*pick);
    }
    return chosen;
}

}  // namespace ump::radio_links
