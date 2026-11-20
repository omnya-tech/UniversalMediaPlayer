#include "app/diagnostics.h"

#include <windows.h>
#include <mmsystem.h>

extern "C" {
#include <libavutil/avutil.h>
}

#include <algorithm>
#include <cstdio>
#include <deque>
#include <fstream>
#include <regex>
#include <thread>

#include "app/paths.h"
#include "app/settings.h"

namespace ump::diagnostics {
namespace {

std::string wideToUtf8(const std::wstring& text) { return paths::toUtf8(text); }

std::string windowsVersion() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (auto fn = reinterpret_cast<RtlGetVersionFn>(
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) {
        fn(&info);
    }
    // مثل platform.platform(): Windows-10-10.0.19044
    const unsigned major = info.dwMajorVersion == 10 && info.dwBuildNumber >= 22000 ? 11 : info.dwMajorVersion;
    char buffer[64] = {};
    std::snprintf(buffer, sizeof(buffer), "Windows-%u-%lu.%lu.%lu", major, info.dwMajorVersion,
                  info.dwMinorVersion, info.dwBuildNumber);
    return buffer;
}

std::string machine() {
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    switch (info.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: return "AMD64";
        case PROCESSOR_ARCHITECTURE_INTEL: return "x86";
        case PROCESSOR_ARCHITECTURE_ARM64: return "ARM64";
        default: return "غير متاح";
    }
}

std::string homeDir() {
    wchar_t buffer[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"USERPROFILE", buffer, MAX_PATH);
    return length ? wideToUtf8(buffer) : std::string();
}

std::string userName() {
    const std::string home = homeDir();
    const auto slash = home.find_last_of("\\/");
    return slash == std::string::npos ? home : home.substr(slash + 1);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

void replaceAllCaseInsensitive(std::string& text, const std::string& from, const std::string& to) {
    if (from.empty()) {
        return;
    }
    const std::string needle = lower(from);
    std::string haystack = lower(text);
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        haystack.replace(pos, from.size(), to);
        pos += to.size();
    }
}

}  // namespace

std::string redact(const std::string& text) {
    const std::string home = homeDir();
    std::string cleaned = text;
    if (!home.empty()) {
        replaceAllCaseInsensitive(cleaned, home, "<HOME>");
        std::string forward = home;
        std::replace(forward.begin(), forward.end(), '\\', '/');
        replaceAllCaseInsensitive(cleaned, forward, "<HOME>");
    }
    // مسارات مستخدمين آخرين أو بحروف مختلفة الحالة.
    static const std::regex userPath(R"([A-Za-z]:[\\/]+Users[\\/]+[^\\/\s"']+)", std::regex::icase);
    cleaned = std::regex_replace(cleaned, userPath, "<HOME>");
    // الاسم القصير جدًا يطابق كلمات عادية فيفسد النص.
    const std::string user = userName();
    if (user.size() > 2) {
        replaceAllCaseInsensitive(cleaned, user, "<USER>");
    }
    return cleaned;
}

bool containsPersonalInformation(const std::string& report) {
    const std::string home = homeDir();
    const std::string user = userName();
    const std::string lowered = lower(report);
    std::vector<std::string> suspects{"c:\\users\\", "appdata"};
    if (!home.empty()) {
        suspects.push_back(lower(home));
    }
    if (user.size() > 2) {
        suspects.push_back(lower(user));
    }
    return std::any_of(suspects.begin(), suspects.end(),
                       [&](const std::string& s) { return lowered.find(s) != std::string::npos; });
}

std::string buildReport(const std::string& appVersion, const Settings& settings,
                        const std::string& vlcVersion, const std::filesystem::path& logPath) {
    std::vector<std::string> lines = {
        "==============================================================",
        "تقرير تشخيصي - Universal Media Player " + appVersion + " (C++)",
        "==============================================================",
        "",
        "هذا الملف لا يحتوي على أي معلومات شخصية:",
        "لا اسم جهاز، ولا اسم مستخدم، ولا مسارات، ولا أسماء ملفاتك.",
        "",
        "[النظام]",
        "  ويندوز        : " + windowsVersion(),
        "  المعمارية     : " + machine(),
        std::string("  البرنامج      : C++ ") + (sizeof(void*) == 8 ? "64" : "32") + " بت",
        "  عدد الأنوية   : " + std::to_string(std::thread::hardware_concurrency()),
        "  مجمّد (exe)?  : True",
        "",
        "[أجهزة الإدخال الصوتي]",
    };
    const UINT inputs = waveInGetNumDevs();
    bool found = false;
    for (UINT i = 0; i < inputs; ++i) {
        WAVEINCAPSW caps{};
        if (waveInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) {
            continue;
        }
        found = true;
        lines.push_back("  [" + std::to_string(i) + "] " + wideToUtf8(caps.szPname) + " | MME | " +
                        std::to_string(caps.wChannels) + "ch");
    }
    if (!found) {
        lines.push_back("  لا توجد أجهزة إدخال");
    }
    lines.push_back("");
    lines.push_back("[محرك التشغيل]");
    lines.push_back(std::string("  libvlc متاحة  : ") + (vlcVersion.empty() ? "False" : "True"));
    if (!vlcVersion.empty()) {
        lines.push_back("  إصدار VLC     : " + vlcVersion);
    }
    lines.push_back("");
    lines.push_back("[محرك التحويل]");
    lines.push_back(std::string("  FFmpeg        : ") + av_version_info());
    lines.push_back("");
    lines.push_back("[الإعدادات المؤثرة]");
    for (const char* key : {"language", "auto_resume", "enable_folder_navigation",
                            "enable_global_media_keys", "on_playback_ended_action",
                            "announce_accessibility", "recorder_default_sample_rate",
                            "recorder_default_channels", "recorder_default_bit_depth",
                            "recorder_default_format", "converter_default_format"}) {
        std::string name = key;
        name.resize(std::max<std::size_t>(name.size(), 30), ' ');
        lines.push_back("  " + name + ": " + settings.rawValue(key));
    }
    // آخر 120 سطرًا من السجل: المهم دائمًا في الأخير.
    constexpr std::size_t kTail = 120;
    lines.push_back("");
    lines.push_back("[آخر " + std::to_string(kTail) + " سطر من السجل]");
    std::ifstream log(logPath, std::ios::binary);
    if (!log) {
        lines.push_back("  مفيش ملف سجل");
    } else {
        std::deque<std::string> tail;
        std::string line;
        while (std::getline(log, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            tail.push_back(line);
            if (tail.size() > kTail) {
                tail.pop_front();
            }
        }
        if (tail.empty()) {
            lines.push_back("  السجل فاضي");
        }
        for (const auto& entry : tail) {
            lines.push_back("  " + entry);
        }
    }
    lines.push_back("");
    std::string report;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i) {
            report += "\n";
        }
        report += lines[i];
    }
    return redact(report);
}

}  // namespace ump::diagnostics
