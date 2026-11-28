// مواعيد تسجيل الراديو (gui/schedule_dialog.py) وإعادة الاتصال بالبث حين ينقطع
// (gui/reconnect_mixin.py). جزء من MainWindow في ملف مستقل.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <functional>
#include <thread>

#include "gui/button_icons.h"
#include "app/paths.h"
#include "core/formats.h"
#include "gui/main_window.h"
#include "gui/radio_window.h"
#include "gui/radio_tracker_dialog.h"
#include "gui/timeshift_dialog.h"

namespace {

namespace schedule = ump::radio_schedule;

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

constexpr int kCheckIntervalMs = 15 * 1000;
// مهلة بعد آخر تسجيل قبل إغلاق البرنامج أو إطفاء الجهاز
constexpr int kAfterActionDelayMs = 5 * 1000;
constexpr int kDaysAhead = 7;
constexpr int kMinuteStep = 5;

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::tm localTime(double when) {
    const std::time_t value = static_cast<std::time_t>(when);
    std::tm moment{};
    localtime_s(&moment, &value);
    return moment;
}

std::string timeOfDay(const ump::I18n& i18n, double when) {
    const std::tm moment = localTime(when);
    const int hour = moment.tm_hour % 12 ? moment.tm_hour % 12 : 12;
    char minute[8] = {};
    std::snprintf(minute, sizeof(minute), "%02d", moment.tm_min);
    return i18n.format("clock_time", {{"hour", std::to_string(hour)},
                                      {"minute", minute},
                                      {"period", i18n.t(moment.tm_hour < 12 ? "clock_am" : "clock_pm")}});
}

std::string weekday(const ump::I18n& i18n, double when) {
    // بايثون: الاثنين 0؛ C: الأحد 0
    return i18n.t("weekday_" + std::to_string((localTime(when).tm_wday + 6) % 7));
}

std::string dayText(const ump::I18n& i18n, double when, double now) {
    const std::tm day = localTime(when);
    const std::pair<int, const char*> named[] = {{0, "day_today"}, {1, "day_tomorrow"}};
    for (const auto& [offset, key] : named) {
        const std::tm other = localTime(now + offset * 86400.0);
        if (day.tm_year == other.tm_year && day.tm_yday == other.tm_yday) {
            return i18n.t(key);
        }
    }
    char date[16] = {};
    std::strftime(date, sizeof(date), "%Y-%m-%d", &day);
    return i18n.format("day_with_date", {{"weekday", weekday(i18n, when)}, {"date", date}});
}

std::string durationText(const ump::I18n& i18n, int minutes) {
    if (minutes <= 0) {
        return i18n.t("schedule_until_stopped");
    }
    const int hours = minutes / 60;
    const int rest = minutes % 60;
    std::vector<std::string> parts;
    if (hours) {
        parts.push_back(i18n.countPhrase("count_hours", hours));
    }
    if (rest || !hours) {
        parts.push_back(i18n.countPhrase("count_minutes", rest));
    }
    return parts.size() == 1 ? parts[0] : i18n.format("duration_join", {{"first", parts[0]}, {"second", parts[1]}});
}

std::string describe(const ump::I18n& i18n, const schedule::Schedule& item) {
    const std::string clock = timeOfDay(i18n, item.start);
    std::string when;
    if (item.repeat == "daily") {
        when = i18n.format("schedule_when_daily", {{"time", clock}});
    } else if (item.repeat == "weekly") {
        when = i18n.format("schedule_when_weekly", {{"weekday", weekday(i18n, item.start)}, {"time", clock}});
    } else {
        when = i18n.format("schedule_when_once", {{"day", dayText(i18n, item.start, nowSeconds())}, {"time", clock}});
    }
    std::string text = i18n.format("schedule_item",
                                   {{"name", item.name}, {"when", when}, {"duration", durationText(i18n, item.minutes)}});
    if (item.after != "stay") {
        text = i18n.format("schedule_item_then", {{"item", text}, {"action", i18n.t("schedule_then_" + item.after)}});
    }
    if (schedule::isAlarm(item)) {
        text = i18n.format("schedule_item_alarm", {{"item", text}});
    }
    return text;
}

double localMidnight(double when) {
    std::tm moment = localTime(when);
    moment.tm_hour = 0;
    moment.tm_min = 0;
    moment.tm_sec = 0;
    moment.tm_isdst = -1;
    return static_cast<double>(std::mktime(&moment));
}

// إضافة موعد: كل اختيار من قائمة، فلا تنسيق وقت يُكتب.
class ScheduleEditDialog : public wxDialog {
public:
    ScheduleEditDialog(wxWindow* parent, const ump::I18n& i18n, ump::Settings& settings,
                       std::vector<std::pair<std::string, std::string>> stations,
                       std::function<void(const std::string&)> announce)
        : wxDialog(parent, wxID_ANY, wxU8(i18n.t("schedule_add_title"))),
          i18n_(i18n),
          stations_(std::move(stations)),
          announce_(std::move(announce)),
          now_(nowSeconds()) {
        auto* panel = new wxPanel(this);
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        const auto choice = [&](const char* key, const wxArrayString& items) {
            const wxString label = wxU8(i18n_.t(key));
            sizer->Add(new wxStaticText(panel, wxID_ANY, label), 0, wxLEFT | wxTOP | wxRIGHT, 10);
            auto* control = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, items);
            control->SetName(label);
            control->SetSelection(0);
            sizer->Add(control, 0, wxEXPAND | wxALL, 10);
            return control;
        };
        wxArrayString kinds;
        kinds.Add(wxU8(i18n_.t("schedule_kind_record")));
        kinds.Add(wxU8(i18n_.t("schedule_kind_play")));
        kindChoice_ = choice("schedule_kind_label", kinds);
        wxArrayString names;
        for (const auto& [url, name] : stations_) {
            names.Add(wxU8(name));
        }
        stationChoice_ = choice("schedule_station_label", names);
        const double midnight = localMidnight(now_);
        wxArrayString days;
        for (int d = 0; d < kDaysAhead; ++d) {
            days_.push_back(localMidnight(midnight + d * 86400.0 + 43200.0));
            days.Add(wxU8(dayText(i18n_, days_.back() + 43200.0, now_)));
        }
        dayChoice_ = choice("schedule_day_label", days);
        wxArrayString hours;
        for (int h = 0; h < 24; ++h) {
            wxString text = wxU8(timeOfDay(i18n_, midnight + h * 3600.0));
            text.Replace(":00", "");
            hours.Add(text);
        }
        hourChoice_ = choice("schedule_hour_label", hours);
        wxArrayString minutes;
        for (int m = 0; m < 60; m += kMinuteStep) {
            minutes.Add(wxString::Format("%02d", m));
        }
        minuteChoice_ = choice("schedule_minute_label", minutes);
        durationChoice_ = choice("schedule_duration_label", wxArrayString());
        fillDurations(false);
        wxArrayString repeatLabels;
        for (const auto& repeat : schedule::repeats()) {
            repeatLabels.Add(wxU8(i18n_.t("schedule_repeat_" + repeat)));
        }
        repeatChoice_ = choice("schedule_repeat_label", repeatLabels);
        wxArrayString afterLabels;
        for (const auto& action : schedule::afterActions()) {
            afterLabels.Add(wxU8(i18n_.t("schedule_after_" + action)));
        }
        afterChoice_ = choice("schedule_after_label", afterLabels);

        // الافتراضي: رأس الساعة التالية؛ والمدة وما بعد التسجيل من إعدادات الراديو
        const std::tm nextHour = localTime(now_ + 3600);
        dayChoice_->SetSelection(nextHour.tm_yday == localTime(now_).tm_yday ? 0 : 1);
        hourChoice_->SetSelection(nextHour.tm_hour);
        const auto& list = durationValues_;
        recordMinutes_ = static_cast<int>(settings.number("radio_schedule_minutes", 60));
        const auto minutesIt = std::find(list.begin(), list.end(), recordMinutes_);
        durationChoice_->SetSelection(minutesIt == list.end() ? 3 : static_cast<int>(minutesIt - list.begin()));
        const auto& actions = schedule::afterActions();
        const auto afterIt = std::find(actions.begin(), actions.end(), settings.text("radio_schedule_after", "stay"));
        afterChoice_->SetSelection(afterIt == actions.end() ? 0 : static_cast<int>(afterIt - actions.begin()));

        auto* buttons = new wxStdDialogButtonSizer();
        auto* ok = new wxButton(panel, wxID_OK, wxU8(i18n_.t("schedule_btn_save")));
        button_icons::setIcon(ok, "clock");
        ok->SetDefault();
        buttons->AddButton(ok);
        buttons->AddButton(new wxButton(panel, wxID_CANCEL, wxU8(i18n_.t("btn_cancel"))));
        buttons->Realize();
        sizer->Add(buttons, 0, wxALIGN_RIGHT | wxALL, 10);
        panel->SetSizer(sizer);
        auto* outer = new wxBoxSizer(wxVERTICAL);
        outer->Add(panel, 1, wxEXPAND);
        SetSizerAndFit(outer);
        CenterOnParent();
        SetEscapeId(wxID_CANCEL);
        ok->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { onOk(); });
        // المنبّه: مدته «حتى أوقفها» أولًا، وما بعده لا يُختار حينها
        kindChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
            const bool alarm = kindChoice_->GetSelection() == 1;
            fillDurations(alarm);
            const auto& list = durationValues_;
            const auto it = std::find(list.begin(), list.end(), alarm ? 0 : recordMinutes_);
            durationChoice_->SetSelection(it == list.end() ? 0 : static_cast<int>(it - list.begin()));
            syncAfter();
        });
        durationChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { syncAfter(); });
        kindChoice_->SetFocus();
    }

    std::optional<schedule::Schedule> result() const { return result_; }

private:
    bool alarm() const { return kindChoice_->GetSelection() == 1; }
    int chosenMinutes() const {
        const int index = std::max(0, durationChoice_->GetSelection());
        return index < static_cast<int>(durationValues_.size()) ? durationValues_[static_cast<std::size_t>(index)] : 60;
    }
    void fillDurations(bool forAlarm) {
        durationValues_.clear();
        if (forAlarm) {
            durationValues_.push_back(0);
        }
        for (const int value : schedule::durations()) {
            durationValues_.push_back(value);
        }
        wxArrayString labels;
        for (const int value : durationValues_) {
            labels.Add(wxU8(durationText(i18n_, value)));
        }
        durationChoice_->Set(labels);
        durationChoice_->SetSelection(0);
    }
    void syncAfter() { afterChoice_->Enable(!(alarm() && chosenMinutes() == 0)); }

    double chosenStart() const {
        std::tm moment = localTime(days_[static_cast<std::size_t>(std::max(0, dayChoice_->GetSelection()))]);
        moment.tm_hour = hourChoice_->GetSelection();
        moment.tm_min = minuteChoice_->GetSelection() * kMinuteStep;
        moment.tm_sec = 0;
        moment.tm_isdst = -1;
        return static_cast<double>(std::mktime(&moment));
    }

    void onOk() {
        const auto& [url, name] = stations_[static_cast<std::size_t>(std::max(0, stationChoice_->GetSelection()))];
        const int minutes = chosenMinutes();
        const std::string after = alarm() && minutes == 0
                                      ? std::string("stay")
                                      : schedule::afterActions()[static_cast<std::size_t>(afterChoice_->GetSelection())];
        auto item = schedule::newSchedule(url, name, chosenStart(), minutes,
                                          schedule::repeats()[static_cast<std::size_t>(repeatChoice_->GetSelection())],
                                          after, alarm() ? "play" : "record");
        if (!schedule::isValid(item, nowSeconds())) {
            announce_(i18n_.t("schedule_err_past"));
            wxMessageBox(wxU8(i18n_.t("schedule_err_past")), wxU8(i18n_.t("schedule_add_title")), wxICON_WARNING, this);
            hourChoice_->SetFocus();
            return;
        }
        result_ = item;
        EndModal(wxID_OK);
    }

    const ump::I18n& i18n_;
    std::vector<std::pair<std::string, std::string>> stations_;
    std::function<void(const std::string&)> announce_;
    double now_;
    std::vector<double> days_;
    std::optional<schedule::Schedule> result_;
    std::vector<int> durationValues_;
    int recordMinutes_ = 60;
    wxChoice* kindChoice_ = nullptr;
    wxChoice* stationChoice_ = nullptr;
    wxChoice* dayChoice_ = nullptr;
    wxChoice* hourChoice_ = nullptr;
    wxChoice* minuteChoice_ = nullptr;
    wxChoice* durationChoice_ = nullptr;
    wxChoice* repeatChoice_ = nullptr;
    wxChoice* afterChoice_ = nullptr;
};

}  // namespace

// ===================================================================== المواعيد

std::vector<schedule::Schedule> MainWindow::radioSchedules() const {
    std::vector<schedule::Schedule> list;
    const auto value = settings_.jsonValue("radio_schedules");
    if (value.is_array()) {
        for (const auto& item : value) {
            if (item.is_object()) {
                auto parsed = schedule::fromJson(item);
                if (!parsed.id.empty() && !parsed.url.empty()) {
                    list.push_back(parsed);
                }
            }
        }
    }
    return list;
}

void MainWindow::setRadioSchedules(const std::vector<schedule::Schedule>& schedules) {
    auto list = nlohmann::ordered_json::array();
    for (const auto& item : schedules) {
        list.push_back(schedule::toJson(item));
    }
    settings_.setJsonValue("radio_schedules", list);
    settings_.save();
}

void MainWindow::syncWindowsTasks() {
    // المهام في ويندوز تطابق المواعيد، في الخلفية. الراديو متوقف: لا يفتح ويندوز
    // البرنامج لموعد، والمواعيد نفسها باقية.
    if (closing_) {
        return;
    }
    const auto schedules = radioEnabled() ? radioSchedules() : std::vector<schedule::Schedule>();
    const auto alive = alive_;
    std::thread([this, alive, schedules] {
        bool ok = false;
        try {
            ok = schedule::syncWindowsTasks(schedules);
        } catch (const std::exception&) {
        }
        if (!ok && *alive && wxTheApp) {
            wxTheApp->CallAfter([this, alive] {
                if (*alive) {
                    announce(i18n_.t("schedule_task_failed"));
                }
            });
        }
    }).detach();
}

std::vector<std::pair<std::string, std::string>> MainWindow::schedulableStations() {
    // المحطة الحالية ثم المفضلة ثم المحفوظة في الخلفية
    std::vector<std::pair<std::string, std::string>> stations;
    const auto add = [&](const std::string& url, const std::string& name) {
        if (!url.empty() && std::none_of(stations.begin(), stations.end(), [&](const auto& s) { return s.first == url; })) {
            stations.emplace_back(url, name.empty() ? url : name);
        }
    };
    add(liveUrl(), liveUrl().empty() ? std::string() : liveName());
    for (const auto& station : radioLibrary().favorites()) {
        add(station.url, station.name);
    }
    for (const auto& [url, name] : timeshiftStations(settings_)) {
        add(url, name);
    }
    return stations;
}

void MainWindow::checkSchedules() {
    // يبدأ ما حان وقته ويوقف ما انتهى؛ والمنتهي يتقدم أو يُحذف
    if (closing_) {
        return;
    }
    const double now = nowSeconds();
    std::vector<schedule::Schedule> kept;
    bool changed = false;
    bool removed = false;
    std::string after;
    for (auto item : radioSchedules()) {
        const auto current = schedule::state(item, now);
        const auto running = scheduledRunning_.find(item.id);
        if (schedule::isAlarm(item)) {
            const bool ringing = alarmsRunning_.count(item.id) > 0;
            if (current == schedule::State::Active && !ringing && radioEnabled()) {
                startAlarm(item);
            }
            if (current == schedule::State::Over) {
                if (ringing) {
                    finishAlarm(item);
                    if (item.after != "stay" && item.minutes > 0 && after != "shutdown") {
                        after = item.after;
                    }
                }
                changed = true;
                if (!schedule::advance(item, now)) {
                    removed = true;
                    continue;
                }
            }
            kept.push_back(item);
            continue;
        }
        if (current == schedule::State::Active && running == scheduledRunning_.end() && radioEnabled()) {
            startScheduled(item);
        }
        if (current == schedule::State::Over) {
            if (running != scheduledRunning_.end()) {
                const Recording recording = running->second;
                scheduledRunning_.erase(running);
                // البرنامج سيُغلق: الملف يُغلق كاملًا أولًا
                finishScheduled(recording, item.after != "stay");
                if (item.after != "stay" && after != "shutdown") {
                    after = item.after;
                }
            }
            changed = true;
            if (!schedule::advance(item, now)) {
                removed = true;
                continue;
            }
        }
        kept.push_back(item);
    }
    if (changed) {
        setRadioSchedules(kept);
    }
    if (removed) {
        syncWindowsTasks();
    }
    if (!after.empty() && scheduledRunning_.empty() && afterActionPending_.empty()) {
        afterActionPending_ = after;
        announce(i18n_.t("schedule_after_" + after + "_soon"));
        CallAfter([this] {
            auto* timer = new wxTimer();
            timer->Bind(wxEVT_TIMER, [this, timer](wxTimerEvent&) {
                timer->Stop();
                CallAfter([timer] { delete timer; });
                runAfterAction();
            });
            timer->StartOnce(kAfterActionDelayMs);
        });
    }
}

void MainWindow::startScheduled(const schedule::Schedule& item) {
    // مجلد التسجيلات واسم الملف من إعدادات الراديو
    const auto base = radioRecordBase(item.name, nowSeconds());
    auto running = ump::radio_capture::StreamCapture::startRecording(recordingUrl(item.url), base);
    scheduledRunning_[item.id] = Recording{running, item.name};
    announce(i18n_.format("schedule_started", {{"name", item.name}}));
}

void MainWindow::finishScheduled(const Recording& recording, bool wait) {
    recording.capture->stop(wait);
    const auto path = recording.capture->path();
    if (!path.empty()) {
        announce(i18n_.format("schedule_finished",
                              {{"name", recording.name}, {"folder", ump::paths::pathToUtf8(path.parent_path())}}));
        if (!wait) {
            convertRecording(path, recording.name);
        }
    } else {
        announce(i18n_.format("schedule_failed", {{"name", recording.name}}));
    }
}

void MainWindow::runAfterAction() {
    // بعد آخر تسجيل مجدول: إغلاق البرنامج أو إطفاء الجهاز
    const std::string action = afterActionPending_;
    afterActionPending_.clear();
    if (closing_ || !scheduledRunning_.empty()) {
        return;
    }
    if (action == "shutdown") {
        shutdownComputer();
    }
    if (action == "close" || action == "shutdown") {
        Close();
    }
}

void MainWindow::stopScheduledRecordings() {
    for (auto& [id, recording] : scheduledRunning_) {
        recording.capture->stop(true);
    }
    scheduledRunning_.clear();
}

void MainWindow::removeSchedule(const std::string& id) {
    auto schedules = radioSchedules();
    schedules.erase(std::remove_if(schedules.begin(), schedules.end(), [&](const auto& s) { return s.id == id; }),
                    schedules.end());
    setRadioSchedules(schedules);
    if (const auto running = scheduledRunning_.find(id); running != scheduledRunning_.end()) {
        const Recording recording = running->second;
        scheduledRunning_.erase(running);
        finishScheduled(recording, false);
    }
    if (alarmsRunning_.erase(id)) {
        alarmTimer_.Stop();
        alarmShare_ = 1.0;
        applyVolume();
    }
    syncWindowsTasks();
}

void MainWindow::showSchedules() { showRadioWindow(RadioWindow::kRecord); }

std::vector<std::pair<std::string, std::string>> MainWindow::radioScheduleList() {
    auto shown = radioSchedules();
    std::sort(shown.begin(), shown.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
    std::vector<std::pair<std::string, std::string>> result;
    for (const auto& item : shown) {
        std::string label = describe(i18n_, item);
        if (scheduledRunning_.count(item.id)) {
            label = i18n_.format("schedule_item_recording", {{"item", label}});
        } else if (alarmsRunning_.count(item.id)) {
            label = i18n_.format("schedule_item_ringing", {{"item", label}});
        }
        result.emplace_back(item.id, label);
    }
    return result;
}

bool MainWindow::radioAddSchedule(wxWindow* parent) {
    const auto stations = schedulableStations();
    if (stations.empty()) {
        announce(i18n_.t("schedule_err_no_stations"), {}, true);
        wxMessageBox(wxU8(i18n_.t("schedule_err_no_stations")), wxU8(i18n_.t("schedule_dialog_title")), wxICON_INFORMATION,
                     parent);
        return false;
    }
    std::optional<schedule::Schedule> created;
    {
        ScheduleEditDialog edit(parent, i18n_, settings_, stations, [this](const std::string& text) { announce(text, {}, true); });
        if (edit.ShowModal() != wxID_OK) {
            return false;
        }
        created = edit.result();
    }
    if (!created) {
        return false;
    }
    auto schedules = radioSchedules();
    schedules.push_back(*created);
    setRadioSchedules(schedules);
    checkSchedules();
    syncWindowsTasks();
    announce(i18n_.format("schedule_added", {{"item", describe(i18n_, *created)}}), {}, true);
    return true;
}

void MainWindow::radioRemoveSchedule(const std::string& id) {
    std::string name;
    for (const auto& item : radioSchedules()) {
        if (item.id == id) {
            name = item.name;
        }
    }
    removeSchedule(id);
    announce(i18n_.format("schedule_removed", {{"name", name}}), {}, true);
}

// ===================================================================== إعادة الاتصال

bool MainWindow::isLiveStream() const {
    return !currentPath_.empty() && ump::formats::isStreamUrl(currentPath_) && engine_.length() <= 0 && !timeshift_;
}

bool MainWindow::tryReconnect() {
    // من نهاية التشغيل أو خطئه: true لو تولّى إعادة الاتصال
    if (!isLiveStream() || !settings_.flag("radio_reconnect", true)) {
        return false;
    }
    const std::string span = settings_.text("radio_reconnect_span", "normal");
    std::vector<int> delays = {2, 4, 8, 15, 30};
    if (span == "short") {
        delays = {2, 4, 8, 15};
    } else if (span == "long") {
        delays = {2, 4, 8, 15, 30, 60, 60, 60, 60};
    }
    if (reconnectAttempt_ >= static_cast<int>(delays.size())) {
        reconnectAttempt_ = 0;
        announce(i18n_.t("reconnect_failed"), "announce_playback_state");
        return true;
    }
    if (reconnectAttempt_ == 0) {
        announce(i18n_.t("reconnect_started"), "announce_playback_state");
    }
    const int delay = delays[static_cast<std::size_t>(reconnectAttempt_)];
    ++reconnectAttempt_;
    reconnectUrl_ = currentPath_;
    reconnectTimer_.StartOnce(delay * 1000);
    return true;
}

void MainWindow::reconnectNow() {
    if (closing_ || reconnectUrl_.empty() || currentPath_ != reconnectUrl_) {
        return;
    }
    // يُقال «عاد البث» مكان إعلانات فتح المحطة
    returningLive_ = i18n_.t("reconnect_done");
    openStream(reconnectUrl_);
}

void MainWindow::stopReconnecting() {
    reconnectTimer_.Stop();
    reconnectAttempt_ = 0;
    reconnectUrl_.clear();
}
