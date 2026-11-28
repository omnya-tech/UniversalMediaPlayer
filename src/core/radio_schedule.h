#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// مواعيد تسجيل الراديو (core/radio_schedule.py) ومهامها في «جدولة المهام» في
// ويندوز (core/windows_tasks.py). الموعد قاموس في الإعدادات (radio_schedules)
// بصيغة النسخة البايثون نفسها:
//   {"id"، "url"، "name"، "start" (ثوانٍ منذ 1970)، "minutes"، "repeat"، "after"}
namespace ump::radio_schedule {

struct Schedule {
    std::string id;
    std::string url;
    std::string name;
    double start = 0;
    int minutes = 60;
    std::string repeat = "once";  // once وdaily وweekly
    std::string after = "stay";   // stay وclose وshutdown
    // record: تسجيل. play: منبّه يشغّل المحطة ويرفع صوتها تدريجيًا، والمدة صفر
    // معناها أن تبقى المحطة حتى يوقفها المستخدم.
    std::string kind = "record";
};

const std::vector<std::string>& repeats();
const std::vector<std::string>& afterActions();
const std::vector<int>& durations();
constexpr const char* kLaunchArgument = "--scheduled-recording";

Schedule newSchedule(const std::string& url, const std::string& name, double start, int minutes,
                     const std::string& repeat, const std::string& after, const std::string& kind = "record");
inline bool isAlarm(const Schedule& schedule) { return schedule.kind == "play"; }
Schedule fromJson(const nlohmann::ordered_json& item);
nlohmann::ordered_json toJson(const Schedule& schedule);

double endOf(const Schedule& schedule);
enum class State { Waiting, Active, Over };
State state(const Schedule& schedule, double now);
// بعد انتهاء مرته: المتكرر إلى أول مرة لم تنتهِ، والذي لا يتكرر false (يُحذف).
bool advance(Schedule& schedule, double now);
bool isValid(const Schedule& schedule, double now);

// المهام في ويندوز تطابق المواعيد (تفتح البرنامج قبل الموعد بدقيقة). false لو
// فشلت إضافة مهمة. يستدعي schtasks: من خيط في الخلفية.
bool syncWindowsTasks(const std::vector<Schedule>& schedules);

}  // namespace ump::radio_schedule
