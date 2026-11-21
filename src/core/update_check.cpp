#include "core/update_check.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/http_client.h"
#include "core/http_stream.h"

#ifndef UMP_VERSION
#define UMP_VERSION "1.6.0"
#endif

namespace ump::update_check {
namespace {

using json = nlohmann::json;

constexpr const char* kLatestUrl = "https://api.github.com/repos/omnya-tech/UniversalMediaPlayer/releases/latest";
constexpr const char* kInfoName = "update.json";
constexpr std::size_t kMaxInfoBytes = 64 * 1024;
constexpr long long kMaxPackageBytes = 600LL * 1024 * 1024;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool startsWith(const std::string& text, const std::string& prefix) { return text.rfind(prefix, 0) == 0; }

// حزمة كما يصفها update.json، أو لا شيء إن لم يُوثق بوصفها.
std::optional<Package> readPackage(const json& info) {
    if (!info.is_object() || !info.contains("url") || !info["url"].is_string()) {
        return std::nullopt;
    }
    const std::string url = info["url"].get<std::string>();
    if (!startsWith(url, "https://")) {
        return std::nullopt;
    }
    if (!info.contains("sha256") || !info["sha256"].is_string() || !info.contains("size") ||
        !info["size"].is_number_integer()) {
        return std::nullopt;
    }
    const std::string checksum = lower(info["sha256"].get<std::string>());
    static const std::regex sha("^[0-9a-f]{64}$");
    const long long size = info["size"].get<long long>();
    if (!std::regex_match(checksum, sha) || size <= 0 || size > kMaxPackageBytes) {
        return std::nullopt;
    }
    return Package{url, checksum, size};
}

// ملف التحديث لمن يقبله إصداره، وإلا المثبّت الكامل.
std::optional<Package> choosePackage(const json& info) {
    if (!info.is_object()) {
        return std::nullopt;
    }
    if (info.contains("update")) {
        if (const auto update = readPackage(info["update"])) {
            const auto from = info["update"].contains("from") && info["update"]["from"].is_string()
                                  ? parseVersion(info["update"]["from"].get<std::string>())
                                  : std::nullopt;
            const auto mine = parseVersion(currentVersion());
            if (from && mine && *mine >= *from) {
                return update;
            }
        }
    }
    return info.contains("full") ? readPackage(info["full"]) : std::nullopt;
}

// المثبّت الكامل من ملفات الإصدار (لا ملف التحديث)، وإلا أول ‎.exe، وإلا أول ‎.zip.
std::string installerUrl(const json& assets) {
    std::vector<std::pair<std::string, std::string>> names;
    if (assets.is_array()) {
        for (const auto& asset : assets) {
            names.emplace_back(lower(asset.value("name", "")), asset.value("browser_download_url", ""));
        }
    }
    for (const auto& [name, url] : names) {
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".exe") == 0 && name.find("setup") != std::string::npos &&
            !url.empty()) {
            return url;
        }
    }
    for (const std::string extension : {".exe", ".zip"}) {
        for (const auto& [name, url] : names) {
            if (name.size() > 4 && name.compare(name.size() - 4, 4, extension) == 0 &&
                name.find("_update_") == std::string::npos && !url.empty()) {
                return url;
            }
        }
    }
    return {};
}

class Sha256 {
public:
    Sha256() {
        BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (algorithm_) {
            BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0);
        }
    }
    ~Sha256() {
        if (hash_) BCryptDestroyHash(hash_);
        if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0);
    }
    void update(const char* data, int size) {
        if (hash_) BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), static_cast<ULONG>(size), 0);
    }
    std::string hex() {
        unsigned char digest[32] = {};
        if (!hash_ || BCryptFinishHash(hash_, digest, sizeof(digest), 0) != 0) {
            return {};
        }
        std::string text;
        char part[3] = {};
        for (const unsigned char byte : digest) {
            std::snprintf(part, sizeof(part), "%02x", byte);
            text += part;
        }
        return text;
    }

private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

}  // namespace

const std::string& currentVersion() {
    static const std::string version = UMP_VERSION;
    return version;
}

std::optional<std::array<int, 3>> parseVersion(const std::string& text) {
    static const std::regex pattern(R"((\d+)(?:\.(\d+))?(?:\.(\d+))?)");
    std::smatch match;
    if (!std::regex_search(text, match, pattern)) {
        return std::nullopt;
    }
    std::array<int, 3> parts{};
    for (int i = 0; i < 3; ++i) {
        parts[static_cast<std::size_t>(i)] = match[i + 1].matched ? std::stoi(match[i + 1].str()) : 0;
    }
    return parts;
}

bool isNewer(const std::string& remote, const std::string& local) {
    const auto a = parseVersion(remote);
    const auto b = parseVersion(local);
    return a && b && *a > *b;
}

std::optional<Release> fetchLatestRelease() {
    json data;
    try {
        http::Request request;
        request.url = kLatestUrl;
        request.accept = "application/vnd.github+json";
        request.timeoutSeconds = 10;
        data = json::parse(http::fetch(request));
    } catch (const http::Error& error) {
        // 404: المستودع ليس فيه إصدار منشور بعد
        if (std::string(error.what()) == "HTTP 404") {
            return std::nullopt;
        }
        throw CheckError(error.what());
    } catch (const std::exception& error) {
        throw CheckError(error.what());
    }
    std::string version = data.value("tag_name", "");
    if (version.empty()) {
        version = data.value("name", "");
    }
    if (!parseVersion(version)) {
        throw CheckError("no version in the release");
    }
    while (!version.empty() && (version.front() == 'v' || version.front() == 'V')) {
        version.erase(0, 1);
    }
    Release release;
    release.version = version;
    release.pageUrl = data.value("html_url", std::string(kReleasesPage));
    release.notes = data.value("body", "");
    release.notes.erase(0, release.notes.find_first_not_of(" \t\r\n"));
    release.notes.erase(release.notes.find_last_not_of(" \t\r\n") + 1);
    const json assets = data.contains("assets") ? data["assets"] : json::array();
    release.installerUrl = installerUrl(assets);
    // update.json: فشل قراءته لا يمنع الإعلان عن الإصدار، فيبقى المثبّت الكامل
    std::string infoUrl;
    if (assets.is_array()) {
        for (const auto& asset : assets) {
            if (lower(asset.value("name", "")) == kInfoName) {
                infoUrl = asset.value("browser_download_url", "");
            }
        }
    }
    if (!infoUrl.empty()) {
        try {
            http::Request request;
            request.url = infoUrl;
            request.accept = "*/*";
            request.timeoutSeconds = 10;
            request.maxBytes = kMaxInfoBytes;
            if (const auto chosen = choosePackage(json::parse(http::fetch(request)))) {
                release.installerUrl = chosen->url;
                release.package = chosen;
            }
        } catch (const std::exception&) {
        }
    }
    return release;
}

void downloadPackage(const Package& package, const std::wstring& target, const std::function<void(int)>& progress,
                     const std::atomic<bool>& cancel) {
    const std::filesystem::path finalPath(target);
    const std::filesystem::path partial = finalPath.wstring() + L".part";
    std::error_code error;
    const auto discard = [&] { std::filesystem::remove(partial, error); };
    try {
        std::filesystem::create_directories(finalPath.parent_path(), error);
        http::Stream stream;
        stream.open(package.url, 30);
        // الرابط قد يحيل إلى غيره: يجب أن يكون آمنًا مثله
        if (!startsWith(stream.finalUrl(), "https://")) {
            throw DownloadError(true);
        }
        Sha256 digest;
        long long done = 0;
        int lastPercent = -1;
        {
            std::ofstream out(partial, std::ios::binary | std::ios::trunc);
            if (!out) {
                throw DownloadError(false);
            }
            std::vector<char> buffer(256 * 1024);
            while (true) {
                if (cancel) {
                    throw DownloadError(false);
                }
                const int count = stream.read(buffer.data(), static_cast<int>(buffer.size()));
                if (count < 0) {
                    throw DownloadError(false);
                }
                if (count == 0) {
                    break;
                }
                done += count;
                if (done > package.size) {
                    throw DownloadError(true);
                }
                digest.update(buffer.data(), count);
                out.write(buffer.data(), count);
                const int percent = static_cast<int>(done * 100 / package.size);
                if (progress && percent != lastPercent) {
                    lastPercent = percent;
                    progress(percent);
                }
            }
            if (!out) {
                throw DownloadError(false);
            }
        }
        if (done != package.size || digest.hex() != package.sha256) {
            throw DownloadError(true);
        }
        std::filesystem::rename(partial, finalPath, error);
        if (error) {
            std::filesystem::remove(finalPath, error);
            std::filesystem::rename(partial, finalPath, error);
            if (error) {
                throw DownloadError(false);
            }
        }
    } catch (const DownloadError&) {
        discard();
        throw;
    } catch (const std::exception&) {
        discard();
        throw DownloadError(false);
    }
}

}  // namespace ump::update_check
