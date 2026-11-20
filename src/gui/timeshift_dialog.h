#pragma once

#include <wx/wx.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "app/i18n.h"
#include "core/radio_capture.h"

namespace ump {
class Settings;
}

// «9:05 ص» أو «9:05:30 ص»، ومعها «أمس» أو التاريخ (clock_text في
// gui/timeshift_mixin.py).
std::string broadcastClock(const ump::I18n& i18n, double when, double now, bool seconds = false);

// ما تحتاجه نافذة الرجوع من النافذة الرئيسية.
struct TimeshiftHooks {
    std::filesystem::path root;
    std::function<std::string()> liveUrl;
    std::function<std::string()> liveName;
    std::function<bool(const std::string&)> isCapturing;
    std::function<void()> restartBackground;
    std::function<void(const std::string&)> announce;
    std::string timeStatusShortcut;
};

// نافذة «الرجوع لوقت في البث» (gui/timeshift_dialog.py): محطة مما حُفظ بثه،
// ثم وقت من قائمة كل ربع ساعة، وإعدادات الحفظ والمحطات المحفوظة في الخلفية.
class TimeshiftDialog : public wxDialog {
public:
    TimeshiftDialog(wxWindow* parent, const ump::I18n& i18n, ump::Settings& settings, TimeshiftHooks hooks);
    // (الرابط، الاسم، الوقت) لو اختار المستخدم وقتًا.
    std::optional<std::tuple<std::string, std::string, double>> chosen() const { return chosen_; }

private:
    struct Station {
        std::string url;
        std::string name;
        std::vector<ump::radio_capture::Segment> found;
    };
    void fillStations();
    void fillTimes();
    void fillBackground(int select);
    void saveBackground();
    void play();
    void addCurrent();
    void removeSelected();
    void onCharHook(wxKeyEvent& event);

    const ump::I18n& i18n_;
    ump::Settings& settings_;
    TimeshiftHooks hooks_;
    std::vector<Station> stations_;
    std::vector<double> marks_;
    std::vector<std::pair<std::string, std::string>> background_;  // (الرابط، الاسم)
    std::optional<std::tuple<std::string, std::string, double>> chosen_;

    wxChoice* stationChoice_ = nullptr;
    wxListBox* timesList_ = nullptr;
    wxButton* playButton_ = nullptr;
    wxCheckBox* whileListeningCheck_ = nullptr;
    wxChoice* keepChoice_ = nullptr;
    wxListBox* backgroundList_ = nullptr;
    wxButton* removeButton_ = nullptr;
    wxStaticText* usage_ = nullptr;
};

// محطات الحفظ في الخلفية من الإعدادات (timeshift_stations) وحفظها.
std::vector<std::pair<std::string, std::string>> timeshiftStations(const ump::Settings& settings);
void setTimeshiftStations(ump::Settings& settings, const std::vector<std::pair<std::string, std::string>>& stations);
