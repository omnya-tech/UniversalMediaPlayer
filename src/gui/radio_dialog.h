#pragma once

#include <wx/wx.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/i18n.h"
#include "core/radio_library.h"

namespace ump {
class Settings;
}

// ما تحتاجه نوافذ الراديو من النافذة الرئيسية (RadioMixin في النسخة البايثون).
class RadioHost {
public:
    virtual ~RadioHost() = default;
    virtual ump::I18n& radioI18n() = 0;
    virtual ump::Settings& radioSettings() = 0;
    virtual ump::RadioLibrary& radioStations() = 0;
    // رابط البث المسموع الآن، أو "".
    virtual std::string radioLiveUrl() const = 0;
    // المحطة تُسمع الآن أو تُفتح.
    virtual bool radioIsPlaying(const std::string& url) const = 0;
    // ring: القائمة التي شُغّلت منها، فيتنقل فيها Page Down وPage Up.
    virtual void radioPlay(const ump::RadioStation& station, const std::vector<ump::RadioStation>& ring) = 0;
    virtual void radioStopPlayback() = 0;
    // يوقف المسموعة أيًّا كانت ويعلن ذلك.
    virtual void radioStopCurrent() = 0;
    virtual void radioCopyLink(const ump::RadioStation& station) = 0;
    virtual void radioAnnounce(const std::string& text) = 0;
    virtual void radioNotPorted(const std::string& feature) = 0;
    // متتبع الروابط: يبدأ الفحص في الخلفية (false لو فحص آخر يعمل)، ومراحله
    // تصل لمستمع واحد (نافذة المتتبع وهي مفتوحة).
    virtual bool radioStartCheck(bool automatic) = 0;
    virtual bool radioCheckRunning() const = 0;
    virtual void radioSetProgressListener(std::function<void(const std::string&)> listener) = 0;
    virtual void radioOpenTracker() = 0;
    // محطات الحفظ في الخلفية (الرجوع في البث ولو لم تُسمع).
    virtual bool radioIsBackground(const std::string& url) const = 0;
    virtual void radioToggleBackground(const ump::RadioStation& station) = 0;

    // ---- نافذة الراديو الواحدة
    // ما يُسمع الآن لشريط «الآن يُذاع»
    struct NowPlaying {
        std::string url;
        std::string station;
        std::string title;   // ما يُذاع الآن (عنوان البث)
        double behind = 0;   // متأخر عن البث بالثواني (البث المؤجل)
        bool recording = false;
    };
    virtual NowPlaying radioNowPlaying() const = 0;
    virtual void radioToggleRecording() = 0;
    virtual void radioSavePast() = 0;
    virtual void radioGoLive() = 0;
    virtual void radioShowTimeshift() = 0;
    // التالية أو السابقة في القائمة التي شُغّلت منها المحطة
    virtual void radioCycle(int step) = 0;
    virtual void radioQuickRecord() = 0;
    // آخر ما سُمع من المحطات، الأحدث أولًا
    virtual std::vector<ump::RadioStation> radioRecent() = 0;
    // التسجيلات الجارية: (الرابط، الوصف)
    virtual std::vector<std::pair<std::string, std::string>> radioActiveRecordings() = 0;
    virtual void radioStopRecording(const std::string& url) = 0;
    // المواعيد: (المعرّف، الوصف)، والإضافة بنافذتها
    virtual std::vector<std::pair<std::string, std::string>> radioScheduleList() = 0;
    virtual bool radioAddSchedule(wxWindow* parent) = 0;
    virtual void radioRemoveSchedule(const std::string& id) = 0;
    virtual std::filesystem::path radioRecordingsDir() = 0;
    virtual void radioPlayFile(const std::string& path) = 0;
    // إعدادات الراديو حُفظت من تبويبها
    virtual void radioSettingsSaved(bool enabled) = 0;

    // سجل ما أُذيع، الأحدث أولًا، والرجوع إلى لحظة إذاعته في البث المحفوظ
    struct AiredEntry {
        std::string label;
        double when = 0;
        std::string url;
        std::string station;
        std::string title;
    };
    virtual std::vector<AiredEntry> radioAired() = 0;
    virtual void radioGoToAired(const AiredEntry& entry) = 0;
    virtual void radioClearAired() = 0;
    // المحطة رقم number في المفضلة (Ctrl+Alt+1 إلى 9)
    virtual void radioPlayFavorite(int number) = 0;
    virtual void radioShowSleepTimer() = 0;
    // المواعيد للتصدير والاستيراد؛ الاستيراد يرجع عدد المضاف
    virtual nlohmann::ordered_json radioExportSchedules() = 0;
    virtual std::size_t radioImportSchedules(const nlohmann::ordered_json& list) = 0;
};

// سطر المحطة: الاسم ثم البلد والصيغة والجودة، و«لا تعمل» إن كانت.
std::string stationLabel(const ump::I18n& i18n, const ump::RadioStation& station, bool showCountry = true);
