#include "app/i18n.h"

#include <iterator>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ump {
namespace {

struct Entry {
    const char* key;
    const char* arabic;
    const char* english;
};

// النصوص الأولى للنسخة القابلة للتشغيل. تُنقل بقية نصوص الإصدار 1.6.0
// إلى ملفات ترجمة على مراحل، والمفاتيح هنا هي نفس مفاهيمها.
constexpr Entry kStrings[] = {
    {"app_title", "مشغل الوسائط الشامل", "Universal Media Player"},
    {"app_subtitle", "Omnya Technology", "Omnya Technology"},
    {"file", "ملف", "File"},
    {"open_file", "فتح ملف...", "Open file..."},
    {"open_folder", "فتح مجلد...", "Open folder..."},
    {"open_url", "فتح رابط...", "Open URL..."},
    {"recent_files", "الملفات الأخيرة", "Recent files"},
    {"exit", "خروج", "Exit"},
    {"playback", "التشغيل", "Playback"},
    {"play", "تشغيل", "Play"},
    {"pause", "إيقاف مؤقت", "Pause"},
    {"stop", "إيقاف", "Stop"},
    {"previous", "السابق", "Previous"},
    {"next", "التالي", "Next"},
    {"mute", "كتم الصوت", "Mute"},
    {"unmute", "إلغاء الكتم", "Unmute"},
    {"volume", "مستوى الصوت", "Volume"},
    {"seek", "موضع التشغيل", "Seek"},
    {"playlist", "قائمة التشغيل", "Playlist"},
    {"empty_playlist", "لا توجد ملفات في قائمة التشغيل", "The playlist is empty"},
    {"status_ready", "جاهز", "Ready"},
    {"status_playing", "يُشغّل", "Playing"},
    {"status_paused", "متوقف مؤقتًا", "Paused"},
    {"status_stopped", "متوقف", "Stopped"},
    {"status_ended", "انتهى", "Ended"},
    {"status_opening", "جارٍ الفتح...", "Opening..."},
    {"open_failed", "تعذّر فتح الملف", "Could not open the file"},
    {"unsupported", "صيغة غير مدعومة", "Unsupported format"},
    {"about", "عن البرنامج", "About"},
    {"about_text", "مشغل الوسائط الشامل — نسخة C++ قيد البناء\nOmnya Technology\nGPL v3",
     "Universal Media Player — C++ build in progress\nOmnya Technology\nGPL v3"},
    {"help", "مساعدة", "Help"},
    {"user_guide", "دليل الاستخدام", "User guide"},
    {"language", "اللغة", "Language"},
    {"arabic", "العربية", "Arabic"},
    {"english", "English", "English"},
    {"settings", "الخيارات", "Options"},
    {"tools", "الأدوات", "Tools"},
    {"converter", "محوّل الصيغ", "Format converter"},
    {"editor", "محرر الوسائط", "Media editor"},
    {"recorder", "المسجّل", "Recorder"},
    {"radio", "الراديو", "Radio"},
    {"no_media", "لم يُفتح ملف بعد", "No file opened yet"},
    {"track_of", "{index} من {count}", "{index} of {count}"},
    {"resume", "الاستكمال من آخر موضع", "Resume from last position"},
    {"resume_off", "فتح البرنامج بلا استكمال", "Start without resuming"},
    {"choose_folder", "اختر مجلدًا", "Choose a folder"},
    {"choose_file", "اختر ملف وسائط", "Choose a media file"},
    {"media_files", "ملفات الوسائط", "Media files"},
    {"all_files", "كل الملفات", "All files"},
    {"announce_opened", "فُتح: {name}", "Opened: {name}"},
    {"announce_stopped", "توقف التشغيل", "Playback stopped"},
    {"announce_ended", "انتهى الملف", "The file ended"},
    {"announce_next", "الملف التالي: {name}", "Next: {name}"},
    {"announce_previous", "الملف السابق: {name}", "Previous: {name}"},
    {"announce_volume", "مستوى الصوت {value}", "Volume {value}"},
    {"announce_muted", "الصوت مكتوم", "Muted"},
    {"announce_unmuted", "الصوت غير مكتوم", "Unmuted"},
    {"announce_seek", "{time}", "{time}"},
    {"announce_resume", "استكمال من {time}", "Resuming from {time}"},
    {"announce_no_previous", "لا ملف سابق", "No previous file"},
    {"announce_no_next", "لا ملف تالٍ", "No next file"},
    {"announce_playlist_loaded", "قائمة التشغيل: {count} ملفًا", "Playlist: {count} files"},
    {"file_not_found", "الملف غير موجود", "File not found"},
    {"error", "خطأ", "Error"},
    {"ok", "حسنًا", "OK"},
    {"cancel", "إلغاء", "Cancel"},
    {"close", "إغلاق", "Close"},
    {"track_number", "المقطع {index}", "Track {index}"},
    {"url_prompt", "أدخل رابط البث", "Enter a stream URL"},
    {"live_stream", "بث مباشر", "Live stream"},
    {"seconds", "ثانية", "seconds"},
    {"minutes", "دقيقة", "minutes"},
    {"hours", "ساعة", "hours"},
    {"playlist_clear", "تفريغ القائمة", "Clear playlist"},
    {"show_playlist", "إظهار قائمة التشغيل", "Show playlist"},
    {"hide_playlist", "إخفاء قائمة التشغيل", "Hide playlist"},
    {"playlist_play", "تشغيل المحدد", "Play selected"},
    {"playlist_remove", "إزالة من القائمة", "Remove from playlist"},
    {"playlist_empty_list", "القائمة فارغة", "The playlist is empty"},
    {"seek_back_10", "رجوع {seconds} ث", "Back {seconds} s"},
    {"seek_forward_10", "تقدّم {seconds} ث", "Forward {seconds} s"},
    {"status_error_open", "تعذّر فتح الملف", "Could not open the file"},
    {"announce_playlist_position", "المقطع {index} من {count}", "Track {index} of {count}"},
    {"announce_time_status", "الوقت {current}", "Time {current}"},
    {"announce_remaining_only", "المتبقي {remaining}", "Remaining {remaining}"},
    {"announce_duration", "المدة {total}", "Duration {total}"},
    {"announce_playback_speed", "السرعة {speed}", "Speed {speed}"},
    {"announce_seek_position", "{time}", "{time}"},
    {"announce_accessibility_enabled", "الإعلانات مفعّلة", "Announcements on"},
    {"announce_accessibility_disabled", "الإعلانات متوقفة", "Announcements off"},
    {"announce_smart_rewind", "رجوع {amount} لتتذكر ما قبل التوقف",
     "Back {amount} to recall what came before the pause"},
    {"announce_repeat_file", "إعادة الملف", "Repeating the file"},
    {"info_audio", "صوت", "Audio"},
    {"info_video", "فيديو", "Video"},
    {"speed", "السرعة", "Speed"},
    {"speed_up", "زيادة السرعة", "Increase speed"},
    {"speed_down", "خفض السرعة", "Decrease speed"},
    {"speed_reset", "إعادة السرعة الطبيعية", "Reset speed"},
    {"go_to_time", "الذهاب إلى وقت...", "Go to time..."},
    {"goto_prompt", "أدخل الوقت (دقيقة:ثانية أو ساعة:دقيقة:ثانية)",
     "Enter a time (minutes:seconds or hours:minutes:seconds)"},
    {"goto_invalid", "وقت غير صالح", "Invalid time"},
    {"goto_done", "انتقل إلى {time}", "Jumped to {time}"},
    {"video_title", "الفيديو", "Video"},
    {"recent_empty", "لا توجد ملفات حديثة", "No recent files"},
    {"open_folder_failed", "تعذّر فتح المجلد", "Could not open the folder"},
    {"no_file_open", "لم يُفتح ملف بعد", "No file opened yet"},
    {"menu_show_playlist", "قائمة التشغيل", "Playlist"},
    {"menu_time_status", "الإعلان عن الوقت الحالي", "Announce current time"},
    {"menu_announce_remaining", "الإعلان عن الوقت المتبقي", "Announce remaining time"},
    {"menu_announce_duration", "الإعلان عن المدة الكلية", "Announce total duration"},
    {"menu_toggle_accessibility", "تشغيل/إيقاف إعلانات قارئ الشاشة",
     "Toggle screen reader announcements"},
    {"playback_speed", "سرعة التشغيل", "Playback speed"},
    {"volume_percent", "{value}%", "{value}%"},
    {"player_ready", "جاهز", "Ready"},
    {"loading", "جارٍ التحميل...", "Loading..."},
    {"file_loaded_info", "{format}  |  {position}", "{format}  |  {position}"},
    {"folder_loaded", "المجلد: {count} ملفًا", "Folder: {count} files"},
    {"untitled", "بلا عنوان", "Untitled"},
    {"options_placeholder", "الإعدادات ستُضاف في مرحلة لاحقة",
     "Settings will be added in a later phase"},
    {"language_arabic", "العربية", "Arabic"},
    {"language_english", "English", "English"},
    // نصوص خاصة بنسخة C++ (panel_video ناقص من نصوص النسخة البايثون نفسها)
    {"panel_video", "الفيديو", "Video"},
    {"title_error", "خطأ", "Error"},
    {"cpp_not_ported", "«{feature}»: الميزة دي لسه ما اتنقلتش لنسخة C++.",
     "\"{feature}\" has not been ported to the C++ version yet."},
};

// نصوص النسخة البايثون نفسها (يولّدها tools/gen_strings.py): الواجهتان
// تقولان الكلام نفسه بالحرف.
constexpr Entry kPythonStrings[] = {
#include "app/strings_python.inc"
};

const Entry* findEntry(const std::string& key) {
    static const std::unordered_map<std::string_view, const Entry*> index = [] {
        std::unordered_map<std::string_view, const Entry*> map;
        map.reserve(std::size(kPythonStrings) + std::size(kStrings));
        for (const auto& entry : kPythonStrings) {
            map.emplace(entry.key, &entry);
        }
        // نصوص C++ للمفاتيح التي لا تعرفها النسخة البايثون فقط.
        for (const auto& entry : kStrings) {
            map.emplace(entry.key, &entry);
        }
        return map;
    }();
    const auto found = index.find(key);
    return found == index.end() ? nullptr : found->second;
}
}  // namespace

I18n::I18n(std::string language) : language_(std::move(language)) {
    if (language_ != "ar" && language_ != "en") {
        language_ = "ar";
    }
}

void I18n::setLanguage(const std::string& language) {
    if (language == "ar" || language == "en") {
        language_ = language;
    }
}

std::string I18n::t(const std::string& key) const {
    if (const Entry* entry = findEntry(key)) {
        return language_ == "ar" ? entry->arabic : entry->english;
    }
    return key;
}

std::string I18n::countPhrase(const std::string& keyBase, long long count) const {
    const long long number = count < 0 ? -count : count;
    const long long remainder = number % 100;
    const char* category = "other";
    if (number == 0) {
        category = "zero";
    } else if (number == 1) {
        category = "one";
    } else if (number == 2) {
        category = "two";
    } else if (remainder >= 3 && remainder <= 10) {
        category = "few";
    } else if (remainder >= 11 && remainder <= 99) {
        category = "many";
    }
    std::string key = keyBase + "_" + category;
    if (!findEntry(key)) {
        key = keyBase + "_other";
    }
    return format(key, {{"count", std::to_string(count)}});
}

std::string I18n::format(const std::string& key,
                         const std::unordered_map<std::string, std::string>& values) const {
    std::string text = t(key);
    for (const auto& [name, value] : values) {
        const std::string token = "{" + name + "}";
        std::size_t position = 0;
        while ((position = text.find(token, position)) != std::string::npos) {
            text.replace(position, token.size(), value);
            position += value.size();
        }
    }
    return text;
}

}  // namespace ump
