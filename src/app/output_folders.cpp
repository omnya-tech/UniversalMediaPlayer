#include "app/output_folders.h"

#include <shlobj.h>

#include <map>
#include <vector>

#include "app/paths.h"
#include "app/settings.h"

namespace ump {
namespace {

std::filesystem::path documents() {
    PWSTR folder = nullptr;
    std::filesystem::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &folder))) {
        result = folder;
    }
    CoTaskMemFree(folder);
    return result;
}

}  // namespace

std::filesystem::path defaultOutputFolder(const Settings& settings, const std::string& kind) {
    const auto stored = settings.jsonValue("output_folders");
    if (stored.is_object() && stored.contains("root") && stored["root"].is_string() && stored.contains(kind) &&
        stored[kind].is_array() && !stored[kind].empty()) {
        auto path = paths::pathFromUtf8(stored["root"].get<std::string>());
        for (const auto& part : stored[kind]) {
            if (part.is_string()) {
                path /= paths::pathFromUtf8(part.get<std::string>());
            }
        }
        return path;
    }
    static const std::map<std::string, std::vector<std::string>> arabic = {
        {"root", {"مشغل الوسائط الشامل - Omnya"}},
        {"recordings", {"التسجيلات"}},
        {"converted", {"الملفات المحولة"}},
        {"editor_audio", {"محرر الوسائط", "صوت"}},
        {"editor_video", {"محرر الوسائط", "فيديو"}},
    };
    static const std::map<std::string, std::vector<std::string>> english = {
        {"root", {"Universal Media Player"}},
        {"recordings", {"Recordings"}},
        {"converted", {"Converted Files"}},
        {"editor_audio", {"Media Editor", "Audio"}},
        {"editor_video", {"Media Editor", "Video"}},
    };
    const auto& names = settings.language() == "en" ? english : arabic;
    auto path = documents() / paths::pathFromUtf8(names.at("root").front());
    const auto found = names.find(kind);
    if (found != names.end()) {
        for (const auto& part : found->second) {
            path /= paths::pathFromUtf8(part);
        }
    }
    return path;
}

std::filesystem::path outputFolder(const Settings& settings, const char* settingKey, const std::string& kind) {
    const std::string custom = settings.text(settingKey, "");
    std::filesystem::path folder = paths::pathFromUtf8(custom);
    std::error_code error;
    if (custom.empty() || !folder.is_absolute()) {
        folder = defaultOutputFolder(settings, kind);
    }
    std::filesystem::create_directories(folder, error);
    return folder;
}

}  // namespace ump
