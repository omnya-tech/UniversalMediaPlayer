#include "gui/timeshift_dialog.h"

#include <wx/statline.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <ctime>

#include "gui/button_icons.h"
#include "app/settings.h"
#include "core/arabic_text.h"
#include "gui/dialogs.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

constexpr double kStepSeconds = 15 * 60;
constexpr double kLiveMarginSeconds = 8;
const std::vector<long long> kTimeshiftHours = {1, 3, 6, 12, 24, 48};

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::tm localTime(double seconds) {
    const std::time_t value = static_cast<std::time_t>(seconds);
    std::tm result{};
    localtime_s(&result, &value);
    return result;
}

// أوقات كل ربع ساعة يغطيها المحفوظ، وأول ما حُفظ؛ الأحدث أولًا.
std::vector<double> timeMarks(const std::vector<ump::radio_capture::Segment>& found, double now) {
    std::vector<double> marks;
    for (const auto& segment : found) {
        const double limit = std::min(segment.end, now - kLiveMarginSeconds);
        if (segment.start < limit) {
            marks.push_back(segment.start);
        }
        for (double mark = (std::floor(segment.start / kStepSeconds) + 1) * kStepSeconds; mark < segment.end;
             mark += kStepSeconds) {
            if (mark < limit) {
                marks.push_back(mark);
            }
        }
    }
    std::sort(marks.begin(), marks.end(), std::greater<>());
    marks.erase(std::unique(marks.begin(), marks.end()), marks.end());
    return marks;
}

}  // namespace

std::string broadcastClock(const ump::I18n& i18n, double when, double now, bool seconds) {
    const std::tm moment = localTime(when);
    const int hour = moment.tm_hour % 12 ? moment.tm_hour % 12 : 12;
    char minute[8] = {};
    char second[8] = {};
    std::snprintf(minute, sizeof(minute), "%02d", moment.tm_min);
    std::snprintf(second, sizeof(second), "%02d", moment.tm_sec);
    const std::string period = i18n.t(moment.tm_hour < 12 ? "clock_am" : "clock_pm");
    const std::string text =
        seconds ? i18n.format("clock_time_seconds",
                              {{"hour", std::to_string(hour)}, {"minute", minute}, {"second", second}, {"period", period}})
                : i18n.format("clock_time", {{"hour", std::to_string(hour)}, {"minute", minute}, {"period", period}});
    const std::tm today = localTime(now);
    if (moment.tm_yday == today.tm_yday && moment.tm_year == today.tm_year) {
        return text;
    }
    const std::tm yesterday = localTime(now - 86400);
    if (moment.tm_yday == yesterday.tm_yday && moment.tm_year == yesterday.tm_year) {
        return i18n.format("clock_yesterday", {{"time", text}});
    }
    char date[16] = {};
    std::strftime(date, sizeof(date), "%Y-%m-%d", &moment);
    return i18n.format("clock_date", {{"time", text}, {"date", date}});
}

std::vector<std::pair<std::string, std::string>> timeshiftStations(const ump::Settings& settings) {
    std::vector<std::pair<std::string, std::string>> stations;
    const auto value = settings.jsonValue("timeshift_stations");
    if (!value.is_array()) {
        return stations;
    }
    for (const auto& item : value) {
        if (item.is_object() && item.contains("url") && item["url"].is_string()) {
            const std::string name = item.contains("name") && item["name"].is_string() ? item["name"].get<std::string>()
                                                                                        : std::string();
            stations.emplace_back(item["url"].get<std::string>(), name);
        }
    }
    return stations;
}

void setTimeshiftStations(ump::Settings& settings, const std::vector<std::pair<std::string, std::string>>& stations) {
    auto list = nlohmann::ordered_json::array();
    for (const auto& [url, name] : stations) {
        list.push_back({{"url", url}, {"name", name}});
    }
    settings.setJsonValue("timeshift_stations", list);
    settings.save();
}

TimeshiftDialog::TimeshiftDialog(wxWindow* parent, const ump::I18n& i18n, ump::Settings& settings,
                                 TimeshiftHooks hooks)
    : wxDialog(parent, wxID_ANY, wxU8(i18n.t("timeshift_dialog_title")), wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      i18n_(i18n),
      settings_(settings),
      hooks_(std::move(hooks)),
      background_(timeshiftStations(settings)) {
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("timeshift_station_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    stationChoice_ = new wxChoice(panel, wxID_ANY);
    stationChoice_->SetName(t("timeshift_station_label"));
    sizer->Add(stationChoice_, 0, wxEXPAND | wxALL, 10);
    sizer->Add(new wxStaticText(panel, wxID_ANY, t("timeshift_times_label")), 0, wxLEFT | wxRIGHT, 10);
    timesList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(520, 200), 0, nullptr, wxLB_SINGLE);
    timesList_->SetName(t("timeshift_times_label"));
    sizer->Add(timesList_, 1, wxEXPAND | wxALL, 10);
    playButton_ = new wxButton(panel, wxID_ANY, t("timeshift_btn_play"));
    sizer->Add(playButton_, 0, wxLEFT | wxRIGHT, 10);

    sizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxALL, 10);
    whileListeningCheck_ = new wxCheckBox(panel, wxID_ANY, t("timeshift_while_listening"));
    whileListeningCheck_->SetValue(settings_.flag("timeshift_while_listening", true));
    sizer->Add(whileListeningCheck_, 0, wxLEFT | wxRIGHT, 10);
    sizer->Add(new wxStaticText(panel, wxID_ANY, t("timeshift_keep_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    wxArrayString hours;
    for (const long long value : kTimeshiftHours) {
        hours.Add(wxU8(i18n_.countPhrase("count_hours", value)));
    }
    keepChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, hours);
    keepChoice_->SetName(t("timeshift_keep_label"));
    const auto keep = std::find(kTimeshiftHours.begin(), kTimeshiftHours.end(), settings_.number("timeshift_keep_hours", 12));
    keepChoice_->SetSelection(keep == kTimeshiftHours.end() ? 3 : static_cast<int>(keep - kTimeshiftHours.begin()));
    sizer->Add(keepChoice_, 0, wxEXPAND | wxALL, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("timeshift_background_label")), 0, wxLEFT | wxRIGHT, 10);
    backgroundList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(520, 90), 0, nullptr, wxLB_SINGLE);
    backgroundList_->SetName(t("timeshift_background_label"));
    sizer->Add(backgroundList_, 0, wxEXPAND | wxALL, 10);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    auto* addCurrentButton = new wxButton(panel, wxID_ANY, t("timeshift_btn_add_current"));
    removeButton_ = new wxButton(panel, wxID_ANY, t("timeshift_btn_remove"));
    row->Add(addCurrentButton, 0, wxRIGHT, 6);
    row->Add(removeButton_, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);

    usage_ = new wxStaticText(panel, wxID_ANY, wxEmptyString);
    sizer->Add(usage_, 0, wxALL, 10);
    auto* hint = new wxStaticText(panel, wxID_ANY,
                                  wxU8(i18n_.format("timeshift_hint", {{"shortcut", hooks_.timeStatusShortcut}})));
    hint->Wrap(520);
    sizer->Add(hint, 0, wxLEFT | wxRIGHT, 10);
    auto* closeButton = new wxButton(panel, wxID_CANCEL, t("btn_close"));
    button_icons::decorate({{playButton_, "play"}, {addCurrentButton, "add"}, {removeButton_, "remove"},
                            {closeButton, "clear"}});
    sizer->Add(closeButton, 0, wxALIGN_RIGHT | wxALL, 10);

    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(outer);
    CenterOnParent();
    SetEscapeId(wxID_CANCEL);

    stationChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { fillTimes(); });
    playButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { play(); });
    timesList_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { play(); });
    whileListeningCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        settings_.setFlag("timeshift_while_listening", whileListeningCheck_->GetValue());
        settings_.save();
    });
    keepChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        const int index = std::max(0, keepChoice_->GetSelection());
        settings_.setNumber("timeshift_keep_hours", kTimeshiftHours[static_cast<std::size_t>(index)]);
        settings_.save();
    });
    addCurrentButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { addCurrent(); });
    removeButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { removeSelected(); });
    Bind(wxEVT_CHAR_HOOK, &TimeshiftDialog::onCharHook, this);

    fillStations();
    fillBackground(0);
    if (!marks_.empty()) {
        timesList_->SetFocus();
    } else {
        stationChoice_->SetFocus();
    }
}

void TimeshiftDialog::fillStations() {
    // المحطات التي لها بث محفوظ؛ المسموعة الآن أولًا
    const std::string current = hooks_.liveUrl();
    std::vector<std::tuple<bool, std::string, Station>> found;
    unsigned long long total = 0;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(hooks_.root, error)) {
        if (!entry.is_directory()) {
            continue;
        }
        total += ump::radio_capture::folderSize(entry.path());
        const auto [url, name] = ump::radio_capture::readStationInfo(entry.path());
        if (url.empty()) {
            continue;
        }
        auto segments = ump::radio_capture::segments(entry.path(), hooks_.isCapturing(url));
        if (segments.empty()) {
            continue;
        }
        const std::string label = name.empty() ? url : name;
        found.emplace_back(url != current, ump::arabic::foldCase(label), Station{url, label, std::move(segments)});
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return std::tie(std::get<0>(a), std::get<1>(a)) < std::tie(std::get<0>(b), std::get<1>(b));
    });
    stations_.clear();
    wxArrayString labels;
    for (auto& item : found) {
        labels.Add(wxU8(std::get<2>(item).name));
        stations_.push_back(std::move(std::get<2>(item)));
    }
    stationChoice_->Set(labels);
    if (!stations_.empty()) {
        stationChoice_->SetSelection(0);
    }
    fillTimes();
    const unsigned long long megabytes = total ? std::max<unsigned long long>(1, total / (1024 * 1024)) : 0;
    usage_->SetLabel(wxU8(i18n_.format("timeshift_usage", {{"size", std::to_string(megabytes)}})));
}

void TimeshiftDialog::fillTimes() {
    const int index = stationChoice_->GetSelection();
    const double now = nowSeconds();
    marks_ = index >= 0 && index < static_cast<int>(stations_.size())
                 ? timeMarks(stations_[static_cast<std::size_t>(index)].found, now)
                 : std::vector<double>();
    wxArrayString labels;
    for (const double mark : marks_) {
        labels.Add(wxU8(i18n_.format("timeshift_time_item",
                                     {{"time", broadcastClock(i18n_, mark, now)}, {"ago", formatClock(now - mark)}})));
    }
    timesList_->Set(labels);
    if (!marks_.empty()) {
        timesList_->SetSelection(0);
        timesList_->SetName(wxU8(i18n_.t("timeshift_times_label")));
    } else {
        timesList_->SetName(wxU8(i18n_.t("timeshift_times_label") + " " + i18n_.t("timeshift_nothing_saved")));
    }
    playButton_->Enable(!marks_.empty());
}

void TimeshiftDialog::fillBackground(int select) {
    wxArrayString labels;
    for (const auto& [url, name] : background_) {
        labels.Add(wxU8(name.empty() ? url : name));
    }
    backgroundList_->Set(labels);
    if (!background_.empty()) {
        backgroundList_->SetSelection(std::clamp(select, 0, static_cast<int>(background_.size()) - 1));
    }
    removeButton_->Enable(!background_.empty());
}

void TimeshiftDialog::saveBackground() {
    setTimeshiftStations(settings_, background_);
    hooks_.restartBackground();
}

void TimeshiftDialog::play() {
    const int station = stationChoice_->GetSelection();
    const int mark = timesList_->GetSelection();
    if (station < 0 || station >= static_cast<int>(stations_.size()) || mark < 0 ||
        mark >= static_cast<int>(marks_.size())) {
        return;
    }
    const auto& chosen = stations_[static_cast<std::size_t>(station)];
    chosen_ = std::make_tuple(chosen.url, chosen.name, marks_[static_cast<std::size_t>(mark)]);
    EndModal(wxID_OK);
}

void TimeshiftDialog::addCurrent() {
    const std::string url = hooks_.liveUrl();
    if (url.empty()) {
        hooks_.announce(i18n_.t("radio_record_no_station"));
        return;
    }
    const std::string name = hooks_.liveName();
    if (std::any_of(background_.begin(), background_.end(), [&](const auto& s) { return s.first == url; })) {
        hooks_.announce(i18n_.format("timeshift_already_background", {{"name", name}}));
        return;
    }
    background_.emplace_back(url, name);
    saveBackground();
    fillBackground(static_cast<int>(background_.size()) - 1);
    hooks_.announce(i18n_.format("timeshift_added_background", {{"name", name}}));
}

void TimeshiftDialog::removeSelected() {
    const int index = backgroundList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(background_.size())) {
        return;
    }
    const auto station = background_[static_cast<std::size_t>(index)];
    background_.erase(background_.begin() + index);
    saveBackground();
    fillBackground(index);
    hooks_.announce(i18n_.format("timeshift_removed_background",
                                 {{"name", station.second.empty() ? station.first : station.second}}));
}

void TimeshiftDialog::onCharHook(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    wxWindow* focused = FindFocus();
    if ((key == WXK_RETURN || key == WXK_NUMPAD_ENTER) && focused == timesList_) {
        play();
    } else if ((key == WXK_DELETE || key == WXK_NUMPAD_DELETE) && focused == backgroundList_) {
        removeSelected();
    } else {
        event.Skip();
    }
}
