#include "gui/radio_tracker_dialog.h"

#include <shlobj.h>
#include <wx/dirdlg.h>
#include <wx/notebook.h>

#include <algorithm>
#include <functional>
#include <thread>

#include "gui/button_icons.h"
#include "app/output_folders.h"
#include "app/paths.h"
#include "app/settings.h"
#include "core/arabic_text.h"
#include "core/radio_sources.h"
#include "core/radio_tracker.h"

namespace {

using json = nlohmann::ordered_json;

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

template <typename Result>
void inBackground(const std::shared_ptr<bool>& alive, std::function<Result()> work,
                  std::function<void(const Result&)> done) {
    std::thread([alive, work = std::move(work), done = std::move(done)] {
        Result result = work();
        if (wxTheApp) {
            wxTheApp->CallAfter([alive, done, result] {
                if (*alive) {
                    done(result);
                }
            });
        }
    }).detach();
}

template <typename T>
int indexOf(const std::vector<T>& list, const T& value, int fallback = 0) {
    const auto found = std::find(list.begin(), list.end(), value);
    return found == list.end() ? fallback : static_cast<int>(found - list.begin());
}

// ---------------------------------------------------------- صيغ التسجيل وجودتها

// مرمّز الصوت لكل صيغة (core/formats.AUDIO_FORMATS)، بترتيب الأسماء.
const std::vector<std::pair<std::string, std::string>>& audioFormats() {
    static const std::vector<std::pair<std::string, std::string>> formats = [] {
        std::vector<std::pair<std::string, std::string>> list = {
            {".mp3", "libmp3lame"}, {".m4r", "aac"},     {".wav", "pcm_s16le"},  {".wma", "wmav2"},
            {".xwma", "wmav2"},     {".flac", "flac"},   {".aac", "aac"},        {".m4a", "aac"},
            {".m4b", "aac"},        {".m4p", "aac"},     {".ogg", "vorbis"},     {".oga", "vorbis"},
            {".opus", "libopus"},   {".aiff", "pcm_s16be"}, {".aif", "pcm_s16be"}, {".au", "pcm_s16be"},
            {".ac3", "ac3"},        {".eac3", "eac3"},   {".alac", "alac"},      {".tta", "tta"},
            {".wv", "wavpack"},     {".voc", "pcm_u8"},  {".weba", "libopus"},   {".caf", "pcm_s16le"},
            {".mp2", "mp2"},        {".mpa", "mp2"},     {".ts", "aac"},         {".tsa", "aac"},
            {".mus", "aac"},        {".ra", "real_144"}, {".ram", "real_144"},   {".snd", "pcm_s16be"},
            {".w64", "pcm_s16le"},  {".amr", "libopencore_amrnb"}};
        std::sort(list.begin(), list.end());
        return list;
    }();
    return formats;
}

// معدلات البت المسموح بها لكل مرمّز (core/formats.AUDIO_BITRATE_OPTIONS).
std::vector<long long> bitrateOptions(const std::string& codec) {
    static const std::map<std::string, std::vector<long long>> options = {
        {"libmp3lame", {32000, 40000, 48000, 56000, 64000, 80000, 96000, 112000, 128000, 160000, 192000, 224000,
                        256000, 320000}},
        {"mp2", {32000, 48000, 56000, 64000, 80000, 96000, 112000, 128000, 160000, 192000, 224000, 256000, 320000,
                 384000}},
        {"ac3", {32000, 40000, 48000, 56000, 64000, 80000, 96000, 112000, 128000, 160000, 192000, 224000, 256000,
                 320000, 384000, 448000, 512000, 576000, 640000}},
        {"eac3", {32000, 40000, 48000, 56000, 64000, 80000, 96000, 112000, 128000, 160000, 192000, 224000, 256000,
                  320000, 384000, 448000, 512000, 576000, 640000}},
        {"aac", {32000, 48000, 64000, 96000, 128000, 160000, 192000, 224000, 256000, 320000}},
        {"libopus", {16000, 32000, 64000, 96000, 128000, 160000, 192000, 256000, 320000, 510000}},
        {"libvorbis", {45000, 64000, 96000, 128000, 160000, 192000, 224000, 256000, 320000, 500000}},
        {"wmav2", {32000, 48000, 64000, 96000, 128000, 160000, 192000, 256000, 320000}},
        {"amr_nb", {4750, 5150, 5900, 6700, 7400, 7950, 10200, 12200}},
    };
    const auto found = options.find(codec);
    return found == options.end() ? std::vector<long long>() : found->second;
}

std::string durationText(const ump::I18n& i18n, int minutes) {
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

}  // namespace

// ===================================================================== المتتبع

RadioTrackerPanel::RadioTrackerPanel(wxWindow* parent, RadioHost& host)
    : wxPanel(parent),
      host_(host),
      i18n_(host.radioI18n()),
      settings_(host.radioSettings()),
      library_(host.radioStations()),
      resultsLabel_(host.radioI18n().t("tracker_results_label")) {
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("tracker_frequency_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    wxArrayString frequencyLabels;
    for (const auto& frequency : ump::radio_tracker::frequencies()) {
        frequencyLabels.Add(wxU8(i18n_.t("tracker_frequency_" + frequency)));
    }
    frequencyChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, frequencyLabels);
    frequencyChoice_->SetName(t("tracker_frequency_label"));
    frequencyChoice_->SetSelection(indexOf(ump::radio_tracker::frequencies(),
                                           settings_.text("radio_check_frequency", ump::radio_tracker::kDefaultFrequency),
                                           3));
    sizer->Add(frequencyChoice_, 0, wxEXPAND | wxALL, 10);
    autoReplaceCheck_ = new wxCheckBox(panel, wxID_ANY, t("tracker_auto_replace"));
    autoReplaceCheck_->SetValue(settings_.flag("radio_auto_replace", true));
    sizer->Add(autoReplaceCheck_, 0, wxLEFT | wxRIGHT, 10);

    checkButton_ = new wxButton(panel, wxID_ANY, t("tracker_btn_check"));
    sizer->Add(checkButton_, 0, wxALL, 10);
    status_ = new wxStaticText(panel, wxID_ANY, wxEmptyString);
    sizer->Add(status_, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("tracker_report_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    reportText_ = new wxTextCtrl(panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(560, 170),
                                 wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2);
    reportText_->SetName(t("tracker_report_label"));
    sizer->Add(reportText_, 1, wxEXPAND | wxALL, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("tracker_suggestions_label")), 0, wxLEFT | wxRIGHT, 10);
    suggestionsList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(560, 110), 0, nullptr, wxLB_SINGLE);
    suggestionsList_->SetName(t("tracker_suggestions_label"));
    sizer->Add(suggestionsList_, 1, wxEXPAND | wxALL, 10);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    applyButton_ = new wxButton(panel, wxID_ANY, t("tracker_btn_apply"));
    trySuggestionButton_ = new wxButton(panel, wxID_ANY, t("tracker_btn_try"));
    row->Add(applyButton_, 0, wxRIGHT, 6);
    row->Add(trySuggestionButton_, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("tracker_search_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    searchText_ = new wxTextCtrl(panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    searchText_->SetName(t("tracker_search_label"));
    sizer->Add(searchText_, 0, wxEXPAND | wxALL, 10);
    searchButton_ = new wxButton(panel, wxID_ANY, t("tracker_btn_search"));
    sizer->Add(searchButton_, 0, wxLEFT | wxRIGHT, 10);
    sizer->Add(new wxStaticText(panel, wxID_ANY, wxU8(resultsLabel_)), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    resultsList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(560, 110), 0, nullptr, wxLB_SINGLE);
    resultsList_->SetName(wxU8(resultsLabel_));
    sizer->Add(resultsList_, 1, wxEXPAND | wxALL, 10);
    row = new wxBoxSizer(wxHORIZONTAL);
    addButton_ = new wxButton(panel, wxID_ANY, t("tracker_btn_add"));
    tryResultButton_ = new wxButton(panel, wxID_ANY, t("tracker_btn_try"));
    row->Add(addButton_, 0, wxRIGHT, 6);
    row->Add(tryResultButton_, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);
    button_icons::decorate({{checkButton_, "refresh"}, {applyButton_, "add"}, {trySuggestionButton_, "play"},
                            {searchButton_, "search"}, {addButton_, "add"}, {tryResultButton_, "play"}});

    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizer(outer);

    frequencyChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        const auto& list = ump::radio_tracker::frequencies();
        const int index = frequencyChoice_->GetSelection();
        if (index >= 0 && index < static_cast<int>(list.size())) {
            settings_.setText("radio_check_frequency", list[static_cast<std::size_t>(index)]);
            settings_.save();
        }
    });
    autoReplaceCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        settings_.setFlag("radio_auto_replace", autoReplaceCheck_->GetValue());
        settings_.save();
    });
    checkButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { startCheck(); });
    applyButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { applySuggestion(); });
    trySuggestionButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { tryStation(selectedSuggestion()); });
    searchText_->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { search(); });
    searchButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { search(); });
    addButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { addResult(); });
    tryResultButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const auto* station = selectedResult();
        tryStation(station ? std::optional<ump::RadioStation>(*station) : std::nullopt);
    });
    suggestionsList_->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { refreshButtons(); });
    resultsList_->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { refreshButtons(); });
    Bind(wxEVT_CHAR_HOOK, &RadioTrackerPanel::onCharHook, this);
    host_.radioSetProgressListener([this](const std::string& stage) { onProgress(stage); });

    showReport();
    if (host_.radioCheckRunning()) {
        onProgress("links");
    }
}

void RadioTrackerPanel::focusFirst() { checkButton_->SetFocus(); }

RadioTrackerPanel::~RadioTrackerPanel() {
    *alive_ = false;
    host_.radioSetProgressListener({});
}

void RadioTrackerPanel::startCheck() {
    if (!library_.size()) {
        say(i18n_.t("tracker_empty"));
        return;
    }
    if (host_.radioStartCheck(false)) {
        onProgress("links");
    }
}

void RadioTrackerPanel::onProgress(const std::string& stage) {
    const bool running = stage != "done" && stage != "failed";
    checkButton_->Enable(!running);
    if (stage == "done") {
        showReport();
        std::string text = ump::radio_tracker::summary(library_.report(), i18n_);
        if (text.empty()) {
            text = i18n_.t("tracker_report_all_good");
        }
        say(i18n_.format("tracker_done", {{"details", text}}));
    } else if (stage == "failed") {
        say(i18n_.t("radio_load_error"));
    } else {
        const std::string label = i18n_.format(
            "tracker_stage_" + stage,
            {{"stations", i18n_.countPhrase("count_stations", static_cast<long long>(library_.size()))}});
        // كل مرحلة تُعلن مرة، لا مع كل محطة
        if (wxU8(label) != status_->GetLabel()) {
            say(label);
        }
    }
}

void RadioTrackerPanel::showReport() {
    const json report = library_.report();
    reportText_->SetValue(wxU8(ump::radio_tracker::formatReport(report, i18n_)));
    suggestions_.clear();
    if (report.is_object() && report.contains("suggestions") && report["suggestions"].is_array()) {
        for (const auto& item : report["suggestions"]) {
            if (item.is_object()) {
                suggestions_.push_back(item);
            }
        }
    }
    wxArrayString labels;
    for (const auto& item : suggestions_) {
        labels.Add(wxU8(suggestionLabel(item)));
    }
    suggestionsList_->Set(labels);
    suggestionsList_->SetName(wxU8(i18n_.t("tracker_suggestions_label") + " " +
                                   i18n_.countPhrase("count_stations", static_cast<long long>(suggestions_.size()))));
    if (!suggestions_.empty()) {
        suggestionsList_->SetSelection(0);
    }
    refreshButtons();
}

std::string RadioTrackerPanel::suggestionLabel(const json& suggestion) const {
    const auto station = ump::RadioLibrary::fromJson(suggestion.value("station", json::object()));
    const char* key = suggestion.value("kind", std::string()) == "better" ? "tracker_suggestion_better"
                                                                          : "tracker_suggestion_replacement";
    return i18n_.format(key, {{"name", suggestion.value("name", std::string())},
                              {"station", stationLabel(i18n_, station)}});
}

std::optional<ump::RadioStation> RadioTrackerPanel::selectedSuggestion() const {
    const int index = suggestionsList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(suggestions_.size())) {
        return std::nullopt;
    }
    return ump::RadioLibrary::fromJson(suggestions_[static_cast<std::size_t>(index)].value("station", json::object()));
}

const ump::RadioStation* RadioTrackerPanel::selectedResult() const {
    const int index = resultsList_->GetSelection();
    return index >= 0 && index < static_cast<int>(results_.size()) ? &results_[static_cast<std::size_t>(index)]
                                                                   : nullptr;
}

void RadioTrackerPanel::applySuggestion() {
    const int index = suggestionsList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(suggestions_.size())) {
        return;
    }
    const json suggestion = suggestions_[static_cast<std::size_t>(index)];
    ump::radio_tracker::applySuggestion(library_, suggestion);
    showReport();
    if (!suggestions_.empty()) {
        suggestionsList_->SetSelection(std::min(index, static_cast<int>(suggestions_.size()) - 1));
    }
    say(i18n_.format("tracker_applied", {{"name", suggestion.value("name", std::string())}}));
}

void RadioTrackerPanel::tryStation(const std::optional<ump::RadioStation>& station) {
    if (station) {
        host_.radioPlay(*station, {});
    }
}

void RadioTrackerPanel::search() {
    const std::string text = ump::arabic::join(ump::arabic::split(toU8(searchText_->GetValue())));
    if (text.empty()) {
        searchText_->SetFocus();
        return;
    }
    const int token = ++searchToken_;
    searchButton_->Disable();
    say(i18n_.t("radio_searching"));
    using Outcome = std::pair<bool, std::vector<ump::RadioStation>>;
    inBackground<Outcome>(
        alive_,
        [text] {
            try {
                return Outcome{false, ump::radio_sources::search(text)};
            } catch (const std::exception&) {
                return Outcome{true, {}};
            }
        },
        [this, token](const Outcome& outcome) { showResults(token, outcome.first, outcome.second); });
}

void RadioTrackerPanel::showResults(int token, bool failed, const std::vector<ump::RadioStation>& stations) {
    if (token != searchToken_) {
        return;
    }
    searchButton_->Enable();
    if (failed) {
        say(i18n_.t("radio_load_error"));
        searchText_->SetFocus();
        return;
    }
    results_ = stations;
    wxArrayString labels;
    for (const auto& station : results_) {
        labels.Add(wxU8(resultLabel(station)));
    }
    resultsList_->Set(labels);
    refreshButtons();
    if (results_.empty()) {
        resultsList_->SetName(wxU8(resultsLabel_));
        say(i18n_.t("radio_no_results"));
        searchText_->SetFocus();
        return;
    }
    const std::string found = i18n_.format(
        "radio_found", {{"stations", i18n_.countPhrase("count_stations", static_cast<long long>(results_.size()))}});
    status_->SetLabel(wxU8(found));
    resultsList_->SetName(wxU8(resultsLabel_ + " " + found));
    resultsList_->SetSelection(0);
    refreshButtons();
    resultsList_->SetFocus();
}

std::string RadioTrackerPanel::resultLabel(const ump::RadioStation& station) const {
    std::string label = stationLabel(i18n_, station);
    if (library_.get(station.uuid)) {
        label = i18n_.format("tracker_already_mine", {{"station", label}});
    }
    return label;
}

void RadioTrackerPanel::addResult() {
    const auto* station = selectedResult();
    if (!station) {
        return;
    }
    const auto copy = *station;
    if (library_.get(copy.uuid)) {
        say(i18n_.format("tracker_add_exists", {{"name", copy.name}}));
        return;
    }
    library_.add({copy}, true);
    library_.save();
    resultsList_->SetString(static_cast<unsigned int>(resultsList_->GetSelection()), wxU8(resultLabel(copy)));
    say(i18n_.format("tracker_added", {{"name", copy.name}}));
}

void RadioTrackerPanel::refreshButtons() {
    const bool hasSuggestion = selectedSuggestion().has_value();
    const bool hasResult = selectedResult() != nullptr;
    applyButton_->Enable(hasSuggestion);
    trySuggestionButton_->Enable(hasSuggestion);
    addButton_->Enable(hasResult);
    tryResultButton_->Enable(hasResult);
}

void RadioTrackerPanel::say(const std::string& text) {
    status_->SetLabel(wxU8(text));
    host_.radioAnnounce(text);
}

void RadioTrackerPanel::onCharHook(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    wxWindow* focused = FindFocus();
    const bool enter = key == WXK_RETURN || key == WXK_NUMPAD_ENTER;
    if (enter && focused == suggestionsList_) {
        applySuggestion();
    } else if (enter && focused == resultsList_) {
        addResult();
    } else {
        event.Skip();
    }
}

// ===================================================================== إعدادات الراديو

RadioSettingsPanel::RadioSettingsPanel(wxWindow* parent, ump::Settings& settings, const ump::I18n& i18n,
                                       std::function<void(bool)> onSaved)
    : wxPanel(parent),
      settings_(settings),
      i18n_(i18n),
      onSaved_(std::move(onSaved)) {
    notebook_ = new wxNotebook(this, wxID_ANY);
    buildGeneral();
    buildSources();
    buildTracker();
    buildTimeshift();
    buildRecording();

    auto* save = new wxButton(this, wxID_ANY, wxU8(i18n_.t("radio_settings_save")));
    save->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const bool enabled = applyToSettings();
        if (onSaved_) {
            onSaved_(enabled);
        }
    });
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(notebook_, 1, wxEXPAND | wxALL, 10);
    outer->Add(save, 0, wxALIGN_RIGHT | wxALL, 10);
    SetSizer(outer);
    Bind(wxEVT_CHAR_HOOK, &RadioSettingsPanel::onCharHook, this);
    sync();
}

void RadioSettingsPanel::focusFirst() { notebook_->SetFocus(); }

wxPanel* RadioSettingsPanel::page(const std::string& title, wxBoxSizer*& sizer) {
    auto* panel = new wxPanel(notebook_);
    sizer = new wxBoxSizer(wxVERTICAL);
    panel->SetSizer(sizer);
    notebook_->AddPage(panel, wxU8(title));
    return panel;
}

wxCheckBox* RadioSettingsPanel::check(wxPanel* panel, wxBoxSizer* sizer, const char* key, bool value) {
    auto* box = new wxCheckBox(panel, wxID_ANY, wxU8(i18n_.t(key)));
    box->SetValue(value);
    sizer->Add(box, 0, wxALL, 8);
    return box;
}

wxChoice* RadioSettingsPanel::choice(wxPanel* panel, wxBoxSizer* sizer, const char* key,
                                      const wxArrayString& labels, int selected) {
    const wxString label = wxU8(i18n_.t(key));
    sizer->Add(new wxStaticText(panel, wxID_ANY, label), 0, wxLEFT | wxRIGHT | wxTOP, 8);
    auto* control = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, labels);
    control->SetName(label);
    control->SetSelection(std::max(0, selected));
    sizer->Add(control, 0, wxEXPAND | wxALL, 8);
    return control;
}

namespace {
const std::vector<std::string> kReconnectSpans = {"short", "normal", "long"};
const std::vector<std::string> kLinkPreferences = {"stable", "quality"};
const std::vector<long long> kTimeshiftHours = {1, 3, 6, 12, 24, 48};
const std::vector<long long> kFreeSpaceGb = {1, 2, 5, 10, 20};
const std::vector<std::string> kRecordQualities = {"original", "convert"};
const std::vector<std::string> kRecordSources = {"same", "highest", "lowest"};
const std::vector<std::string> kFileNameOrders = {"station_first", "date_first"};
const std::vector<long long> kSavePastMinutes = {5, 10, 15, 30, 60};
const std::vector<long long> kScheduleMinutes = {15, 30, 45, 60, 90, 120, 180, 240, 360};
const std::vector<std::string> kScheduleAfter = {"stay", "close", "shutdown"};
}  // namespace

void RadioSettingsPanel::buildGeneral() {
    wxBoxSizer* sizer = nullptr;
    wxPanel* panel = page(i18n_.t("radio_settings_tab_general"), sizer);
    enabledCheck_ = check(panel, sizer, "options_radio_enabled_label", settings_.flag("radio_enabled", true));
    resumeCheck_ = check(panel, sizer, "radio_settings_resume", settings_.flag("radio_resume_station", true));
    pageKeysCheck_ = check(panel, sizer, "radio_settings_page_keys", settings_.flag("radio_page_keys", true));
    playOnSelectCheck_ = check(panel, sizer, "radio_settings_play_on_select", settings_.flag("radio_play_on_select", false));
    announceTitleCheck_ = check(panel, sizer, "radio_settings_announce_title",
                                settings_.flag("announce_stream_title", true));
    windowTitleCheck_ = check(panel, sizer, "radio_settings_window_title",
                              settings_.flag("radio_title_in_window", true));
    normalizeCheck_ = check(panel, sizer, "radio_settings_normalize", settings_.flag("radio_normalize", true));
    alarmFadeCheck_ = check(panel, sizer, "radio_settings_alarm_fade", settings_.flag("radio_alarm_fade", true));
    reconnectCheck_ = check(panel, sizer, "radio_settings_reconnect", settings_.flag("radio_reconnect", true));
    wxArrayString spans;
    for (const auto& span : kReconnectSpans) {
        spans.Add(wxU8(i18n_.t("radio_settings_reconnect_" + span)));
    }
    reconnectChoice_ = choice(panel, sizer, "radio_settings_reconnect_span", spans,
                              indexOf(kReconnectSpans, settings_.text("radio_reconnect_span", "normal"), 1));
    reconnectCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { sync(); });
}

void RadioSettingsPanel::buildSources() {
    wxBoxSizer* sizer = nullptr;
    wxPanel* panel = page(i18n_.t("radio_settings_tab_sources"), sizer);
    sizer->Add(new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("radio_settings_sources_label"))), 0, wxALL, 8);
    auto enabled = settings_.textList("radio_sources");
    const auto& all = ump::radio_sources::sources();
    if (!settings_.hasList("radio_sources") ||
        std::none_of(enabled.begin(), enabled.end(),
                     [&](const std::string& s) { return std::find(all.begin(), all.end(), s) != all.end(); })) {
        enabled = all;
    }
    for (const auto& source : all) {
        auto* box = new wxCheckBox(panel, wxID_ANY, wxU8(ump::radio_sources::sourceName(source)));
        box->SetValue(std::find(enabled.begin(), enabled.end(), source) != enabled.end());
        sizer->Add(box, 0, wxLEFT | wxRIGHT | wxBOTTOM, 8);
        sourceChecks_.emplace_back(source, box);
    }
    mergeCheck_ = check(panel, sizer, "radio_settings_merge", settings_.flag("radio_merge_copies", true));
    wxArrayString links;
    for (const auto& preference : kLinkPreferences) {
        links.Add(wxU8(i18n_.t("radio_settings_link_" + preference)));
    }
    linkChoice_ = choice(panel, sizer, "radio_settings_link_label", links,
                         indexOf(kLinkPreferences, settings_.text("radio_link_preference", "stable")));
    mergeCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { sync(); });
    auto* hint = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("radio_settings_sources_hint")));
    hint->Wrap(480);
    sizer->Add(hint, 0, wxALL, 8);
}

void RadioSettingsPanel::buildTracker() {
    wxBoxSizer* sizer = nullptr;
    wxPanel* panel = page(i18n_.t("radio_settings_tab_tracker"), sizer);
    wxArrayString labels;
    for (const auto& frequency : ump::radio_tracker::frequencies()) {
        labels.Add(wxU8(i18n_.t("tracker_frequency_" + frequency)));
    }
    frequencyChoice_ = choice(panel, sizer, "tracker_frequency_label", labels,
                              indexOf(ump::radio_tracker::frequencies(),
                                      settings_.text("radio_check_frequency", ump::radio_tracker::kDefaultFrequency), 3));
    autoReplaceCheck_ = check(panel, sizer, "tracker_auto_replace", settings_.flag("radio_auto_replace", true));
}

void RadioSettingsPanel::buildTimeshift() {
    wxBoxSizer* sizer = nullptr;
    wxPanel* panel = page(i18n_.t("radio_settings_tab_timeshift"), sizer);
    whileListeningCheck_ = check(panel, sizer, "timeshift_while_listening",
                                 settings_.flag("timeshift_while_listening", true));
    wxArrayString hours;
    for (const long long value : kTimeshiftHours) {
        hours.Add(wxU8(i18n_.countPhrase("count_hours", value)));
    }
    keepChoice_ = choice(panel, sizer, "timeshift_keep_label", hours,
                         indexOf(kTimeshiftHours, settings_.number("timeshift_keep_hours", 12), 3));
    wxArrayString space;
    for (const long long value : kFreeSpaceGb) {
        space.Add(wxU8(i18n_.format("radio_settings_gigabytes", {{"count", std::to_string(value)}})));
    }
    freeChoice_ = choice(panel, sizer, "radio_settings_free_space", space,
                         indexOf(kFreeSpaceGb, settings_.number("radio_min_free_gb", 2), 1));
}

std::string RadioSettingsPanel::recorderFolder() const { return defaultRecorderFolder(settings_); }

std::string defaultRecorderFolder(const ump::Settings& settings_) {
    if (settings_.text("recorder_output_folder", "").empty()) {
        return ump::paths::pathToUtf8(ump::defaultOutputFolder(settings_, "recordings"));
    }
    // مجلد «التسجيلات» كما تحسبه النسخة البايثون (core/settings.py)
    const std::string custom = settings_.text("recorder_output_folder", "");
    if (!custom.empty()) {
        return custom;
    }
    const json stored = settings_.jsonValue("output_folders");
    if (stored.is_object() && stored.contains("root") && stored["root"].is_string() && stored.contains("recordings") &&
        stored["recordings"].is_array()) {
        auto path = ump::paths::pathFromUtf8(stored["root"].get<std::string>());
        for (const auto& part : stored["recordings"]) {
            if (part.is_string()) {
                path /= ump::paths::pathFromUtf8(part.get<std::string>());
            }
        }
        return ump::paths::pathToUtf8(path);
    }
    PWSTR documents = nullptr;
    std::filesystem::path root;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents))) {
        root = documents;
    }
    CoTaskMemFree(documents);
    const bool english = settings_.language() == "en";
    root /= ump::paths::pathFromUtf8(english ? "Universal Media Player" : "مشغل الوسائط الشامل - Omnya");
    root /= ump::paths::pathFromUtf8(english ? "Recordings" : "التسجيلات");
    return ump::paths::pathToUtf8(root);
}

void RadioSettingsPanel::buildRecording() {
    wxBoxSizer* sizer = nullptr;
    wxPanel* panel = page(i18n_.t("radio_settings_tab_recording"), sizer);
    const wxString folderLabel = wxU8(i18n_.t("radio_settings_folder_label"));
    sizer->Add(new wxStaticText(panel, wxID_ANY, folderLabel), 0, wxLEFT | wxRIGHT | wxTOP, 8);
    customFolder_ = settings_.text("radio_recordings_folder", "");
    const bool absolute = !customFolder_.empty() && ump::paths::pathFromUtf8(customFolder_).is_absolute();
    folderText_ = new wxTextCtrl(panel, wxID_ANY, wxU8(absolute ? customFolder_ : recorderFolder()), wxDefaultPosition,
                                 wxDefaultSize, wxTE_READONLY);
    folderText_->SetName(folderLabel);
    sizer->Add(folderText_, 0, wxEXPAND | wxALL, 8);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    auto* browse = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("radio_settings_folder_browse")));
    auto* defaultFolder = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("radio_settings_folder_default")));
    row->Add(browse, 0, wxRIGHT, 6);
    row->Add(defaultFolder, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 8);
    browse->Bind(wxEVT_BUTTON, [this, folderLabel](wxCommandEvent&) {
        wxString title = folderLabel;
        title.Trim();
        if (title.EndsWith(":")) {
            title.RemoveLast();
        }
        wxDirDialog dialog(this, title, folderText_->GetValue());
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
        customFolder_ = toU8(dialog.GetPath());
        folderText_->SetValue(dialog.GetPath());
    });
    defaultFolder->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        customFolder_.clear();
        folderText_->SetValue(wxU8(recorderFolder()));
    });
    perStationCheck_ = check(panel, sizer, "radio_settings_per_station", settings_.flag("radio_folder_per_station", false));
    wxArrayString qualities;
    for (const auto& quality : kRecordQualities) {
        qualities.Add(wxU8(i18n_.t("radio_settings_quality_" + quality)));
    }
    qualityChoice_ = choice(panel, sizer, "radio_settings_quality_label", qualities,
                            indexOf(kRecordQualities, settings_.text("radio_record_quality", "original")));
    wxArrayString formatLabels;
    for (const auto& [extension, codec] : audioFormats()) {
        formats_.push_back(extension);
        formatLabels.Add(wxU8(extension));
    }
    std::string format = ump::arabic::foldCase(settings_.text("radio_record_format", ".mp3"));
    if (std::find(formats_.begin(), formats_.end(), format) == formats_.end()) {
        format = ".mp3";
    }
    formatChoice_ = choice(panel, sizer, "radio_settings_format_label", formatLabels, indexOf(formats_, format));
    const wxString bitrateLabel = wxU8(i18n_.t("radio_settings_bitrate_label"));
    sizer->Add(new wxStaticText(panel, wxID_ANY, bitrateLabel), 0, wxLEFT | wxRIGHT | wxTOP, 8);
    bitrateChoice_ = new wxChoice(panel, wxID_ANY);
    bitrateChoice_->SetName(bitrateLabel);
    sizer->Add(bitrateChoice_, 0, wxEXPAND | wxALL, 8);
    losslessNote_ = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("radio_settings_lossless_note")));
    sizer->Add(losslessNote_, 0, wxLEFT | wxRIGHT, 8);
    wxArrayString sources;
    for (const auto& source : kRecordSources) {
        sources.Add(wxU8(i18n_.t("radio_settings_source_" + source)));
    }
    sourceChoice_ = choice(panel, sizer, "radio_settings_source_label", sources,
                           indexOf(kRecordSources, settings_.text("radio_record_source", "same")));
    refreshBitrates(std::max(0LL, settings_.number("radio_record_bitrate", 128000)));
    auto* hint = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("radio_settings_quality_hint")));
    hint->Wrap(480);
    sizer->Add(hint, 0, wxALL, 8);
    qualityChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { sync(); });
    formatChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { refreshBitrates(chosenBitrate()); });
    wxArrayString orders;
    for (const auto& order : kFileNameOrders) {
        orders.Add(wxU8(i18n_.t("radio_settings_name_" + order)));
    }
    nameChoice_ = choice(panel, sizer, "radio_settings_name_label", orders,
                         indexOf(kFileNameOrders, settings_.text("radio_file_name_order", "station_first")));
    wxArrayString past;
    for (const long long minutes : kSavePastMinutes) {
        past.Add(wxU8(i18n_.countPhrase("count_minutes", minutes)));
    }
    savePastChoice_ = choice(panel, sizer, "radio_settings_save_past", past,
                             indexOf(kSavePastMinutes, settings_.number("radio_save_past_minutes", 5)));
    wxArrayString durations;
    for (const long long minutes : kScheduleMinutes) {
        durations.Add(wxU8(durationText(i18n_, static_cast<int>(minutes))));
    }
    scheduleMinutesChoice_ = choice(panel, sizer, "radio_settings_schedule_minutes", durations,
                                    indexOf(kScheduleMinutes, settings_.number("radio_schedule_minutes", 60), 3));
    wxArrayString after;
    for (const auto& action : kScheduleAfter) {
        after.Add(wxU8(i18n_.t("schedule_after_" + action)));
    }
    scheduleAfterChoice_ = choice(panel, sizer, "radio_settings_schedule_after", after,
                                  indexOf(kScheduleAfter, settings_.text("radio_schedule_after", "stay")));
}

void RadioSettingsPanel::refreshBitrates(long long preferred) {
    // القيم المسموح بها فعلًا لمرمّز الصيغة (gui/audio_bitrate_widget.py)؛
    // الأول «أعلى جودة متاحة» (0)، وصيغة بلا معدل بت: ملاحظة بدل القائمة
    const int index = formatChoice_->GetSelection();
    const std::string codec = index >= 0 ? audioFormats()[static_cast<std::size_t>(index)].second : std::string();
    const auto options = bitrateOptions(codec);
    bitrateChoice_->Show(!options.empty());
    losslessNote_->Show(options.empty());
    bitrateValues_.clear();
    if (!options.empty()) {
        wxArrayString labels;
        labels.Add(wxU8(i18n_.format("audio_bitrate_highest_choice", {{"value", std::to_string(options.back() / 1000)}})));
        bitrateValues_.push_back(0);
        for (const long long bps : options) {
            labels.Add(wxU8(i18n_.format("converter_bitrate_kbps_choice", {{"value", std::to_string(bps / 1000)}})));
            bitrateValues_.push_back(bps);
        }
        bitrateChoice_->Set(labels);
        int selected = 0;
        if (preferred > 0) {
            long long closest = options.front();
            for (const long long bps : options) {
                if (std::llabs(bps - preferred) < std::llabs(closest - preferred)) {
                    closest = bps;
                }
            }
            selected = indexOf(bitrateValues_, closest);
        }
        bitrateChoice_->SetSelection(selected);
    }
    sync();
    bitrateChoice_->GetParent()->Layout();
}

long long RadioSettingsPanel::chosenBitrate() const {
    const int index = bitrateChoice_->GetSelection();
    if (!bitrateChoice_->IsShown() || index < 0 || index >= static_cast<int>(bitrateValues_.size())) {
        return 0;
    }
    return bitrateValues_[static_cast<std::size_t>(index)];
}

void RadioSettingsPanel::sync() {
    // ما لا يعمل إلا مع غيره يُعطَّل معه
    if (qualityChoice_ && formatChoice_ && bitrateChoice_) {
        const bool converting = qualityChoice_->GetSelection() == 1;
        formatChoice_->Enable(converting);
        bitrateChoice_->Enable(converting);
    }
    if (reconnectChoice_) {
        reconnectChoice_->Enable(reconnectCheck_->GetValue());
    }
    if (linkChoice_) {
        linkChoice_->Enable(mergeCheck_->GetValue());
    }
}

void RadioSettingsPanel::onCharHook(wxKeyEvent& event) {
    // Ctrl+Tab وCtrl+Shift+Tab بين التبويبات
    if (event.GetKeyCode() == WXK_TAB && event.ControlDown()) {
        const int count = static_cast<int>(notebook_->GetPageCount());
        const int step = event.ShiftDown() ? -1 : 1;
        notebook_->SetSelection(static_cast<std::size_t>((notebook_->GetSelection() + step + count) % count));
        return;
    }
    event.Skip();
}

bool RadioSettingsPanel::applyToSettings() {
    const auto pick = [](const auto& list, wxChoice* control) {
        const int index = std::max(0, control->GetSelection());
        return list[static_cast<std::size_t>(std::min(index, static_cast<int>(list.size()) - 1))];
    };
    settings_.setFlag("radio_resume_station", resumeCheck_->GetValue());
    settings_.setFlag("radio_page_keys", pageKeysCheck_->GetValue());
    settings_.setFlag("radio_play_on_select", playOnSelectCheck_->GetValue());
    settings_.setFlag("announce_stream_title", announceTitleCheck_->GetValue());
    settings_.setFlag("radio_title_in_window", windowTitleCheck_->GetValue());
    settings_.setFlag("radio_normalize", normalizeCheck_->GetValue());
    settings_.setFlag("radio_alarm_fade", alarmFadeCheck_->GetValue());
    settings_.setFlag("radio_reconnect", reconnectCheck_->GetValue());
    settings_.setText("radio_reconnect_span", pick(kReconnectSpans, reconnectChoice_));
    std::vector<std::string> sources;
    for (const auto& [source, box] : sourceChecks_) {
        if (box->GetValue()) {
            sources.push_back(source);
        }
    }
    // لا يُطفأ كل شيء: بلا دليل لا بحث
    settings_.setTextList("radio_sources", sources.empty() ? ump::radio_sources::sources() : sources);
    settings_.setFlag("radio_merge_copies", mergeCheck_->GetValue());
    settings_.setText("radio_link_preference", pick(kLinkPreferences, linkChoice_));
    settings_.setText("radio_check_frequency", pick(ump::radio_tracker::frequencies(), frequencyChoice_));
    settings_.setFlag("radio_auto_replace", autoReplaceCheck_->GetValue());
    settings_.setFlag("timeshift_while_listening", whileListeningCheck_->GetValue());
    settings_.setNumber("timeshift_keep_hours", pick(kTimeshiftHours, keepChoice_));
    settings_.setNumber("radio_min_free_gb", pick(kFreeSpaceGb, freeChoice_));
    settings_.setText("radio_recordings_folder", customFolder_);
    settings_.setFlag("radio_folder_per_station", perStationCheck_->GetValue());
    settings_.setText("radio_file_name_order", pick(kFileNameOrders, nameChoice_));
    settings_.setNumber("radio_save_past_minutes", pick(kSavePastMinutes, savePastChoice_));
    settings_.setNumber("radio_schedule_minutes", pick(kScheduleMinutes, scheduleMinutesChoice_));
    settings_.setText("radio_schedule_after", pick(kScheduleAfter, scheduleAfterChoice_));
    settings_.setText("radio_record_quality", pick(kRecordQualities, qualityChoice_));
    settings_.setText("radio_record_format", pick(formats_, formatChoice_));
    settings_.setNumber("radio_record_bitrate", chosenBitrate());
    settings_.setText("radio_record_source", pick(kRecordSources, sourceChoice_));
    settings_.save();
    return enabledCheck_->GetValue();
}
