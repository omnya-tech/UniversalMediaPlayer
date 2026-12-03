#include "core/radio_schedule.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>

#include "app/paths.h"
#include "core/arabic_text.h"

namespace ump::radio_schedule {
namespace {

constexpr const char* kFolder = "UniversalMediaPlayer";
constexpr const char* kPrefix = "Recording ";
// يُفتح البرنامج قبل الموعد بدقيقة: وقت للإقلاع وللاتصال بالإنترنت
constexpr double kLeadSeconds = 60;

double period(const std::string& repeat) {
    if (repeat == "daily") {
        return 86400;
    }
    if (repeat == "weekly") {
        return 7 * 86400;
    }
    return 0;
}

std::string newId() {
    GUID guid{};
    CoCreateGuid(&guid);
    char text[40] = {};
    std::snprintf(text, sizeof(text), "%08lx%04x%04x%02x%02x%02x%02x%02x%02x%02x%02x", guid.Data1, guid.Data2,
                  guid.Data3, guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5],
                  guid.Data4[6], guid.Data4[7]);
    return text;
}

std::string xmlEscape(const std::string& text) {
    std::string out;
    for (const char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out.push_back(c);
        }
    }
    return out;
}

std::string boundary(double when) {
    const std::time_t value = static_cast<std::time_t>(when);
    std::tm moment{};
    localtime_s(&moment, &value);
    char text[32] = {};
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S", &moment);
    return text;
}

std::string trigger(const Schedule& schedule) {
    const double when = schedule.start - kLeadSeconds;
    const std::string start = "<StartBoundary>" + boundary(when) + "</StartBoundary><Enabled>true</Enabled>";
    if (schedule.repeat == "daily") {
        return "<CalendarTrigger>" + start +
               "<ScheduleByDay><DaysInterval>1</DaysInterval></ScheduleByDay></CalendarTrigger>";
    }
    if (schedule.repeat == "weekly") {
        static const char* days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
        const std::time_t value = static_cast<std::time_t>(when);
        std::tm moment{};
        localtime_s(&moment, &value);
        return "<CalendarTrigger>" + start + "<ScheduleByWeek><DaysOfWeek><" + days[moment.tm_wday] +
               " /></DaysOfWeek><WeeksInterval>1</WeeksInterval></ScheduleByWeek></CalendarTrigger>";
    }
    return "<TimeTrigger>" + start + "</TimeTrigger>";
}

std::string taskXml(const Schedule& schedule) {
    const auto exe = paths::exeDir();
    wchar_t module[MAX_PATH * 4] = {};
    GetModuleFileNameW(nullptr, module, static_cast<DWORD>(std::size(module)));
    const std::string program = paths::toUtf8(module);
    return "<?xml version=\"1.0\" encoding=\"UTF-16\"?>\n"
           "<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\n"
           "  <RegistrationInfo><Description>" +
           xmlEscape("Universal Media Player: " + schedule.name) +
           "</Description></RegistrationInfo>\n"
           "  <Triggers>" +
           trigger(schedule) +
           "</Triggers>\n"
           "  <Principals>\n"
           "    <Principal id=\"Author\"><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal>\n"
           "  </Principals>\n"
           "  <Settings>\n"
           "    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\n"
           "    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\n"
           "    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\n"
           "    <StartWhenAvailable>false</StartWhenAvailable>\n"
           "    <Enabled>true</Enabled>\n"
           "    <WakeToRun>true</WakeToRun>\n"
           "    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\n"
           "  </Settings>\n"
           "  <Actions Context=\"Author\">\n"
           "    <Exec>\n"
           "      <Command>" +
           xmlEscape(program) +
           "</Command>\n"
           "      <Arguments>" +
           kLaunchArgument +
           "</Arguments>\n"
           "      <WorkingDirectory>" +
           xmlEscape(paths::pathToUtf8(exe)) +
           "</WorkingDirectory>\n"
           "    </Exec>\n"
           "  </Actions>\n"
           "</Task>\n";
}

// schtasks بلا نافذة: (رمز الخروج، المخرجات).
std::pair<int, std::string> runSchtasks(const std::wstring& arguments) {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &security, 0)) {
        return {-1, {}};
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;
    PROCESS_INFORMATION process{};
    const std::wstring tool = paths::systemTool(L"schtasks.exe").wstring();
    if (tool.empty()) {
        CloseHandle(writePipe);
        CloseHandle(readPipe);
        return {-1, {}};
    }
    std::wstring command = L"\"" + tool + L"\" " + arguments;
    const BOOL started = CreateProcessW(tool.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                        nullptr, &startup, &process);
    CloseHandle(writePipe);
    if (!started) {
        CloseHandle(readPipe);
        return {-1, {}};
    }
    std::string output;
    char buffer[4096];
    DWORD read = 0;
    while (ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
        output.append(buffer, read);
    }
    WaitForSingleObject(process.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(readPipe);
    return {static_cast<int>(code), output};
}

std::wstring taskName(const std::string& id) { return arabic::widen(std::string(kFolder) + "\\" + kPrefix + id); }

std::set<std::string> existingIds() {
    const auto [code, output] = runSchtasks(L"/query /fo csv /nh");
    std::set<std::string> ids;
    if (code != 0) {
        return ids;
    }
    const std::string prefix = std::string("\\") + kFolder + "\\" + kPrefix;
    std::size_t start = 0;
    while (start < output.size()) {
        auto end = output.find('\n', start);
        if (end == std::string::npos) {
            end = output.size();
        }
        std::string line = output.substr(start, end - start);
        start = end + 1;
        std::string name = line.substr(0, line.find(','));
        name.erase(std::remove(name.begin(), name.end(), '"'), name.end());
        name = arabic::join(arabic::split(name));
        if (name.rfind(prefix, 0) == 0) {
            ids.insert(name.substr(prefix.size()));
        }
    }
    return ids;
}

bool createTask(const Schedule& schedule) {
    wchar_t folder[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, folder);
    const std::filesystem::path path = std::filesystem::path(folder) / (L"ump-task-" + arabic::widen(schedule.id) + L".xml");
    {
        // UTF-16 كما تطلب schtasks
        const std::wstring text = arabic::widen(taskXml(schedule));
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        const unsigned char bom[] = {0xFF, 0xFE};
        out.write(reinterpret_cast<const char*>(bom), 2);
        out.write(reinterpret_cast<const char*>(text.data()), static_cast<std::streamsize>(text.size() * 2));
    }
    const auto [code, output] =
        runSchtasks(L"/create /tn \"" + taskName(schedule.id) + L"\" /xml \"" + path.wstring() + L"\" /f");
    std::error_code error;
    std::filesystem::remove(path, error);
    return code == 0;
}

}  // namespace

const std::vector<std::string>& repeats() {
    static const std::vector<std::string> list = {"once", "daily", "weekly"};
    return list;
}

const std::vector<std::string>& afterActions() {
    static const std::vector<std::string> list = {"stay", "close", "shutdown"};
    return list;
}

const std::vector<int>& durations() {
    static const std::vector<int> list = {15, 30, 45, 60, 90, 120, 180, 240, 360};
    return list;
}

Schedule newSchedule(const std::string& url, const std::string& name, double start, int minutes,
                     const std::string& repeat, const std::string& after, const std::string& kind) {
    Schedule schedule;
    schedule.kind = kind == "play" ? "play" : "record";
    schedule.id = newId();
    schedule.url = url;
    schedule.name = name;
    schedule.start = start;
    schedule.minutes = minutes;
    schedule.repeat = std::find(repeats().begin(), repeats().end(), repeat) != repeats().end() ? repeat : "once";
    schedule.after = std::find(afterActions().begin(), afterActions().end(), after) != afterActions().end() ? after : "stay";
    return schedule;
}

Schedule fromJson(const nlohmann::ordered_json& item) {
    Schedule schedule;
    const auto text = [&](const char* key, const std::string& fallback) {
        return item.contains(key) && item[key].is_string() ? item[key].get<std::string>() : fallback;
    };
    schedule.id = text("id", "");
    schedule.url = text("url", "");
    schedule.name = text("name", schedule.url);
    schedule.start = item.contains("start") && item["start"].is_number() ? item["start"].get<double>() : 0.0;
    schedule.minutes = item.contains("minutes") && item["minutes"].is_number() ? item["minutes"].get<int>() : 60;
    schedule.repeat = text("repeat", "once");
    schedule.after = text("after", "stay");
    if (std::find(afterActions().begin(), afterActions().end(), schedule.after) == afterActions().end()) {
        schedule.after = "stay";
    }
    schedule.kind = text("kind", "record") == "play" ? "play" : "record";
    return schedule;
}

nlohmann::ordered_json toJson(const Schedule& schedule) {
    nlohmann::ordered_json item = nlohmann::ordered_json::object();
    item["id"] = schedule.id;
    item["url"] = schedule.url;
    item["name"] = schedule.name;
    item["start"] = schedule.start;
    item["minutes"] = schedule.minutes;
    item["repeat"] = schedule.repeat;
    item["after"] = schedule.after;
    if (schedule.kind != "record") {
        item["kind"] = schedule.kind;
    }
    return item;
}

double endOf(const Schedule& schedule) {
    // منبّه بلا مدة: دقيقة يبدأ فيها، ثم تبقى المحطة حتى يوقفها المستخدم
    return schedule.start + std::max(schedule.minutes, isAlarm(schedule) ? 1 : 0) * 60.0;
}

State state(const Schedule& schedule, double now) {
    if (now < schedule.start) {
        return State::Waiting;
    }
    return now < endOf(schedule) ? State::Active : State::Over;
}

bool advance(Schedule& schedule, double now) {
    const double step = period(schedule.repeat);
    if (step <= 0) {
        return false;
    }
    while (endOf(schedule) <= now) {
        schedule.start += step;
    }
    return true;
}

bool isValid(const Schedule& schedule, double now) { return schedule.repeat != "once" || endOf(schedule) > now; }

bool syncWindowsTasks(const std::vector<Schedule>& schedules) {
    std::set<std::string> wanted;
    for (const auto& schedule : schedules) {
        wanted.insert(schedule.id);
    }
    const auto present = existingIds();
    for (const auto& id : present) {
        if (!wanted.count(id)) {
            runSchtasks(L"/delete /tn \"" + taskName(id) + L"\" /f");
        }
    }
    bool ok = true;
    for (const auto& schedule : schedules) {
        if (!present.count(schedule.id)) {
            ok = createTask(schedule) && ok;
        }
    }
    return ok;
}

}  // namespace ump::radio_schedule
