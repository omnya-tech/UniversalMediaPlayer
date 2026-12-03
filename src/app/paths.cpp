#include "app/paths.h"

#include <windows.h>
#include <shlobj.h>

#include <system_error>

namespace ump::paths {
namespace {

std::filesystem::path knownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &raw)) && raw) {
        std::filesystem::path result(raw);
        CoTaskMemFree(raw);
        return result;
    }
    if (raw) {
        CoTaskMemFree(raw);
    }
    return {};
}

}  // namespace

std::filesystem::path appDataDir() {
    auto dir = knownFolder(FOLDERID_RoamingAppData);
    if (dir.empty()) {
        wchar_t buffer[MAX_PATH] = {};
        const DWORD length = GetEnvironmentVariableW(L"APPDATA", buffer, MAX_PATH);
        if (length > 0) {
            dir = std::wstring(buffer, length);
        }
    }
    dir /= L"Omnya";
    std::error_code error;
    std::filesystem::create_directories(dir, error);
    return dir;
}

std::filesystem::path settingsFile() { return appDataDir() / L"settings.json"; }

std::filesystem::path logFile() { return appDataDir() / L"omnya.log"; }

std::filesystem::path tokenFile() { return appDataDir() / L"ipc.token"; }

std::filesystem::path exeDir() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                                static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return std::filesystem::current_path();
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return std::filesystem::path(buffer).parent_path();
}

std::filesystem::path systemTool(const wchar_t* name) {
    wchar_t folder[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(folder) / name;
}

std::string toUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::wstring toWide(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::string pathToUtf8(const std::filesystem::path& path) { return toUtf8(path.wstring()); }

std::filesystem::path pathFromUtf8(const std::string& text) {
    return std::filesystem::path(toWide(text));
}

}  // namespace ump::paths
