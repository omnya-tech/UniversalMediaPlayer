#include "gui/options_dialog.h"

#include <wx/listctrl.h>
#include <wx/notebook.h>
#include <wx/radiobox.h>
#include <wx/scrolwin.h>
#include <wx/statline.h>

#include <algorithm>

#include "app/settings.h"
#include "app/shortcuts.h"
#include "core/audio_devices.h"
#include "core/media_formats.h"
#include "gui/editor_hotkeys.h"
#include "gui/value_choice.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

const std::vector<std::string> kThemes = {"system", "light", "dark"};
const std::vector<std::string> kOnEnded = {"none", "next_file", "repeat_file"};
const std::vector<std::string> kSkipLevels = {"light", "medium", "strong", "max"};
const std::vector<int> kSeekMinValues = {0, 60, 300, 600, 1800};
const std::vector<int> kSampleRates = {44100, 48000, 96000};
const std::vector<int> kBitDepths = {16, 24, 32};
const std::vector<std::string> kEnhanceLevels = {"off", "clean", "denoise"};
const std::vector<int> kEditorProgressSteps = {10, 25, 50, 0};
const std::vector<std::string> kShortcutModifiers = {"", "Shift", "Ctrl", "Ctrl+Shift", "Ctrl+Alt"};

// مقادير التقديم: (النوع، مفتاح العنوان، المقادير بالثواني)
const std::vector<std::tuple<std::string, std::string, std::vector<int>>> kSeekStepRows = {
    {"normal", "options_seek_step_normal", {1, 2, 3, 5, 10, 15, 20, 30, 45, 60}},
    {"ctrl", "options_seek_step_ctrl", {15, 20, 30, 45, 60, 90, 120, 180, 300, 600}},
    {"shift", "options_seek_step_shift", {60, 120, 180, 300, 600, 900, 1200, 1800}},
    {"alt", "options_seek_step_alt", {60, 120, 300, 600, 900, 1200, 1800, 2700, 3600}},
    {"ctrl_shift", "options_seek_step_ctrl_shift", {300, 600, 900, 1200, 1800, 2700, 3600, 5400, 7200}},
};
const std::map<std::string, int> kSeekDefaults = {
    {"normal", 10}, {"ctrl", 60}, {"shift", 300}, {"alt", 600}, {"ctrl_shift", 1800}};

std::vector<std::string> shortcutKeys() {
    std::vector<std::string> keys;
    for (char c = 'A'; c <= 'Z'; ++c) {
        keys.emplace_back(1, c);
    }
    for (char d = '0'; d <= '9'; ++d) {
        keys.emplace_back(1, d);
    }
    for (int n = 3; n <= 12; ++n) {
        if (n != 11) {
            keys.push_back("F" + std::to_string(n));
        }
    }
    return keys;
}

std::pair<std::string, std::string> splitCombo(const std::string& combo) {
    const auto plus = combo.rfind('+');
    if (plus == std::string::npos) {
        return {std::string(), combo};
    }
    return {combo.substr(0, plus), combo.substr(plus + 1)};
}

std::string joinCombo(const std::string& modifiers, const std::string& key) {
    return modifiers.empty() ? key : modifiers + "+" + key;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string commandName(const ump::I18n& i18n, const std::string& labelKey) {
    std::string text = i18n.t(labelKey);
    // بلا «...» ولا «…» في آخره
    while (!text.empty() && (text.back() == '.' || text.back() == ' ')) {
        text.pop_back();
    }
    const std::string ellipsis = "\xE2\x80\xA6";
    while (text.size() >= ellipsis.size() && text.compare(text.size() - ellipsis.size(), ellipsis.size(), ellipsis) == 0) {
        text.erase(text.size() - ellipsis.size());
        while (!text.empty() && text.back() == ' ') {
            text.pop_back();
        }
    }
    return text;
}

}  // namespace

OptionsDialog::OptionsDialog(wxWindow* parent, const ump::I18n& i18n, ump::Settings& settings, RadioSettings radioSettings)
    : wxDialog(parent, wxID_ANY, wxU8(i18n.t("options_dialog_title")), wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      i18n_(i18n),
      settings_(settings),
      radioSettings_(std::move(radioSettings)) {
    Freeze();
    auto* outerPanel = new wxPanel(this);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    notebook_ = new wxNotebook(outerPanel, wxID_ANY);

    auto* general = scrollableTab();
    auto* playback = scrollableTab();
    auto* accessibility = scrollableTab();
    buildGeneralTab(general);
    buildPlaybackTab(playback);
    buildAccessibilityTab(accessibility);
    const std::pair<wxScrolledWindow*, const char*> pages[] = {
        {general, "options_tab_general"},         {playback, "options_tab_playback_nav"},
        {accessibility, "options_tab_accessibility"}, {scrollableTab(), "options_tab_converter"},
        {scrollableTab(), "options_tab_recorder"},  {scrollableTab(), "options_tab_editor"},
        {scrollableTab(), "options_tab_shortcuts"},
    };
    int index = 0;
    for (const auto& [page, title] : pages) {
        notebook_->AddPage(page, wxU8(i18n_.t(title)));
        if (index >= 3) {
            lazyPanels_[index] = page;
        }
        ++index;
    }
    notebook_->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxBookCtrlEvent& event) {
        ensureTabBuilt(event.GetSelection());
        event.Skip();
    });
    outer->Add(notebook_, 1, wxEXPAND | wxALL, 10);

    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    auto* save = new wxButton(outerPanel, wxID_OK, wxU8(i18n_.t("options_save_button")));
    // اختصاران بنفس المفاتيح لا يُحفظان: التحقق قبل إغلاق النافذة
    save->Bind(wxEVT_BUTTON, &OptionsDialog::onSave, this);
    auto* cancel = new wxButton(outerPanel, wxID_CANCEL, wxU8(i18n_.t("options_cancel_button")));
    save->SetDefault();
    buttons->Add(cancel, 0, wxRIGHT, 8);
    buttons->Add(save);
    outer->Add(buttons, 0, wxALIGN_RIGHT | wxALL, 12);
    outerPanel->SetSizer(outer);
    auto* dialogSizer = new wxBoxSizer(wxVERTICAL);
    dialogSizer->Add(outerPanel, 1, wxEXPAND);
    SetSizerAndFit(dialogSizer);
    SetSize(FromDIP(wxSize(650, 560)));
    bindTabNavigation();
    notebook_->SetSelection(0);
    Thaw();
    // التركيز على شريط التبويبات: القارئ يعلن اسم التبويب وعددها
    notebook_->SetFocus();
}

wxScrolledWindow* OptionsDialog::scrollableTab() {
    // كل التبويبات قابلة للتمرير: الخطوط الكبيرة والشاشات الصغيرة
    auto* page = new wxScrolledWindow(notebook_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    page->SetScrollRate(0, 20);
    return page;
}

wxBoxSizer* OptionsDialog::section(wxWindow* panel, wxBoxSizer* sizer, const std::string& title) {
    // عنوان قسم خفيف وخط تحته، بلا إطار يعلنه القارئ عند كل دخول وخروج
    auto* header = new wxStaticText(panel, wxID_ANY, wxU8(title));
    wxFont font = header->GetFont();
    font.SetWeight(wxFONTWEIGHT_BOLD);
    header->SetFont(font);
    sizer->Add(header, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    sizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    auto* body = new wxBoxSizer(wxVERTICAL);
    sizer->Add(body, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 18);
    return body;
}

void OptionsDialog::hint(wxWindow* panel, wxBoxSizer* sizer, const std::string& text) {
    auto* label = new wxStaticText(panel, wxID_ANY, wxU8(text));
    label->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    wxFont font = label->GetFont();
    font.SetPointSize(std::max(7, font.GetPointSize() - 1));
    label->SetFont(font);
    sizer->Add(label, 0, wxLEFT | wxRIGHT | wxBOTTOM, 4);
}

void OptionsDialog::describe(wxWindow* control, const std::string& name, const std::string& description) {
    // الاسم للقارئ، والوصف تلميح ونص مساعدة: أثر الخيار لا اسمه فقط
    if (!name.empty()) {
        control->SetName(wxU8(name));
    }
    if (!description.empty()) {
        control->SetToolTip(wxU8(description));
        control->SetHelpText(wxU8(description));
    }
}

// ---------------------------------------------------------------- عام

void OptionsDialog::buildGeneralTab(wxScrolledWindow* panel) {
    const auto t = [this](const char* key) { return i18n_.t(key); };
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    auto* langBox = section(panel, sizer, t("options_language_label"));
    wxArrayString languages;
    languages.Add(wxU8(t("options_language_ar")));
    languages.Add(wxU8(t("options_language_en")));
    language_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, languages);
    language_->SetSelection(settings_.language() == "ar" ? 0 : 1);
    describe(language_, t("options_language_label"), t("options_language_hint"));
    langBox->Add(language_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 4);
    langBox->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("options_restart_note"))), 0, wxALL, 8);

    auto* themeBox = section(panel, sizer, t("options_theme_label"));
    wxArrayString themes;
    for (const auto& name : kThemes) {
        themes.Add(wxU8(i18n_.t("options_theme_" + name)));
    }
    theme_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, themes);
    theme_->SetName(wxU8(t("options_theme_label")));
    initialTheme_ = settings_.text("ui_theme", "system");
    const auto themeIt = std::find(kThemes.begin(), kThemes.end(), initialTheme_);
    theme_->SetSelection(themeIt == kThemes.end() ? 0 : static_cast<int>(themeIt - kThemes.begin()));
    themeBox->Add(theme_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 4);
    auto* themeNote = new wxStaticText(panel, wxID_ANY, wxU8(t("options_theme_note")));
    themeNote->Wrap(560);
    themeBox->Add(themeNote, 0, wxALL, 8);

    auto* recentBox = section(panel, sizer, t("options_max_recent_label"));
    maxRecent_ = new ValueChoice(panel, {3, 5, 10, 15, 20, 25, 30, 40, 50}, settings_.maxRecentFiles());
    describe(maxRecent_, t("options_max_recent_label"), t("options_max_recent_hint"));
    recentBox->Add(maxRecent_, 0, wxALL, 8);

    auto* windowsBox = section(panel, sizer, t("options_windows_integration_section_label"));
    auto* defaultApps = new wxButton(panel, wxID_ANY, wxU8(t("options_open_default_apps_button")));
    defaultApps->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { wxLaunchDefaultBrowser("ms-settings:defaultapps"); });
    windowsBox->Add(defaultApps, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    auto* micSettings = new wxButton(panel, wxID_ANY, wxU8(t("options_open_mic_settings_button")));
    micSettings->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { wxLaunchDefaultBrowser("ms-settings:privacy-microphone"); });
    windowsBox->Add(micSettings, 0, wxALL, 8);

    auto* soundBox = section(panel, sizer, t("options_notification_sound_section_label"));
    completionSound_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_enable_completion_sound_label")));
    completionSound_->SetValue(settings_.flag("enable_completion_sound", true));
    soundBox->Add(completionSound_, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    mediaKeys_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_enable_global_media_keys_label")));
    mediaKeys_->SetValue(settings_.flag("enable_global_media_keys", true));
    soundBox->Add(mediaKeys_, 0, wxALL, 8);

    auto* updatesBox = section(panel, sizer, t("options_updates_section_label"));
    checkUpdates_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_check_updates_label")));
    checkUpdates_->SetValue(settings_.flag("check_updates_on_startup", true));
    updatesBox->Add(checkUpdates_, 0, wxALL, 8);

    // يُطبَّق بعد الحفظ في النافذة الرئيسية: الإيقاف يوقف المحطة والتسجيلات
    auto* radioBox = section(panel, sizer, t("options_radio_section_label"));
    radioEnabled_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_radio_enabled_label")));
    radioEnabled_->SetValue(settings_.flag("radio_enabled", true));
    radioBox->Add(radioEnabled_, 0, wxALL, 8);
    radioSettingsButton_ = new wxButton(panel, wxID_ANY, wxU8(t("menu_radio_settings")));
    radioSettingsButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (radioSettings_ && radioSettings_()) {
            radioEnabled_->SetValue(settings_.flag("radio_enabled", true));
        }
        radioSettingsButton_->SetFocus();
    });
    radioBox->Add(radioSettingsButton_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 8);

    sizer->AddSpacer(10);
    panel->SetSizer(sizer);
}

// ---------------------------------------------------------------- التشغيل والتنقل

void OptionsDialog::buildPlaybackTab(wxScrolledWindow* panel) {
    const auto t = [this](const char* key) { return i18n_.t(key); };
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    auto* box = section(panel, sizer, t("options_accessibility_resume_section_label"));
    autoResume_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_auto_resume_label")));
    autoResume_->SetValue(settings_.flag("auto_resume", true));
    describe(autoResume_, t("options_auto_resume_label"), t("options_auto_resume_hint"));
    box->Add(autoResume_, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    resumeOnStart_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_resume_on_start_label")));
    resumeOnStart_->SetValue(settings_.flag("resume_on_start", true));
    describe(resumeOnStart_, t("options_resume_on_start_label"), t("options_resume_on_start_hint"));
    box->Add(resumeOnStart_, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    smartRewind_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_smart_rewind_label")));
    smartRewind_->SetValue(settings_.flag("smart_rewind", true));
    smartRewind_->SetToolTip(wxU8(t("options_smart_rewind_hint")));
    box->Add(smartRewind_, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    folderNavigation_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_folder_navigation_label")));
    folderNavigation_->SetValue(settings_.flag("enable_folder_navigation", true));
    describe(folderNavigation_, t("options_folder_navigation_label"), t("options_folder_navigation_hint"));
    box->Add(folderNavigation_, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    wxArrayString endings;
    for (const auto& action : kOnEnded) {
        endings.Add(wxU8(i18n_.t("options_on_playback_ended_" + action)));
    }
    onEnded_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, endings);
    onEnded_->SetName(wxU8(t("options_on_playback_ended_label")));
    const auto ended = std::find(kOnEnded.begin(), kOnEnded.end(), settings_.onPlaybackEndedAction());
    onEnded_->SetSelection(ended == kOnEnded.end() ? 1 : static_cast<int>(ended - kOnEnded.begin()));
    auto* endedRow = new wxBoxSizer(wxHORIZONTAL);
    endedRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("options_on_playback_ended_label"))), 0,
                  wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    endedRow->Add(onEnded_);
    box->Add(endedRow, 0, wxALL, 8);

    wxArrayString levels;
    for (const auto& name : kSkipLevels) {
        levels.Add(wxU8(i18n_.t("options_skip_silence_" + name)));
    }
    skipSilence_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, levels);
    describe(skipSilence_, t("options_skip_silence_label"), t("options_skip_silence_hint"));
    const auto level = std::find(kSkipLevels.begin(), kSkipLevels.end(), settings_.text("skip_silence_level", "medium"));
    skipSilence_->SetSelection(level == kSkipLevels.end() ? 1 : static_cast<int>(level - kSkipLevels.begin()));
    auto* skipRow = new wxBoxSizer(wxHORIZONTAL);
    skipRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("options_skip_silence_label"))), 0,
                 wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    skipRow->Add(skipSilence_);
    box->Add(skipRow, 0, wxLEFT | wxRIGHT | wxBOTTOM, 8);

    // لكل نوع تقديم قائمة بمقادير جاهزة، كل منها بوحدته
    auto* seekBox = section(panel, sizer, t("options_seek_steps_section"));
    hint(panel, seekBox, t("options_seek_steps_hint"));
    for (const auto& [kind, labelKey, base] : kSeekStepRows) {
        const int current = settings_.seekStep(kind);
        std::vector<int> amounts = base;
        if (std::find(amounts.begin(), amounts.end(), current) == amounts.end()) {
            amounts.push_back(current);  // مقدار محفوظ ليس في القائمة يبقى ظاهرًا
            std::sort(amounts.begin(), amounts.end());
        }
        wxArrayString labels;
        for (const int seconds : amounts) {
            labels.Add(wxU8(seconds >= 60 && seconds % 60 == 0 ? i18n_.countPhrase("count_minutes", seconds / 60)
                                                              : i18n_.countPhrase("count_seconds", seconds)));
        }
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        auto* choice = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, labels);
        choice->SetName(wxU8(i18n_.t(labelKey)));
        choice->SetSelection(static_cast<int>(std::find(amounts.begin(), amounts.end(), current) - amounts.begin()));
        row->Add(new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t(labelKey))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
        row->Add(choice, 0, wxALIGN_CENTER_VERTICAL);
        seekBox->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, 8);
        seekSteps_[kind] = {choice, amounts};
    }
    auto* reset = new wxButton(panel, wxID_ANY, wxU8(t("options_seek_steps_reset")));
    reset->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        for (auto& [kind, entry] : seekSteps_) {
            const auto& amounts = entry.second;
            const auto found = std::find(amounts.begin(), amounts.end(), kSeekDefaults.at(kind));
            if (found != amounts.end()) {
                entry.first->SetSelection(static_cast<int>(found - amounts.begin()));
            }
        }
        wxMessageBox(wxU8(i18n_.t("options_seek_steps_reset_done")), wxU8(i18n_.t("options_dialog_title")),
                     wxICON_INFORMATION, this);
    });
    seekBox->Add(reset, 0, wxALL, 8);
    sizer->AddSpacer(15);
    panel->SetSizer(sizer);
}

// ---------------------------------------------------------------- إمكانية الوصول

void OptionsDialog::buildAccessibilityTab(wxScrolledWindow* panel) {
    const auto t = [this](const char* key) { return i18n_.t(key); };
    const auto key = [this](const char* id) { return ump::shortcuts::display(ump::shortcuts::current(id, settings_), i18n_); };
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    auto* intro = new wxStaticText(panel, wxID_ANY, wxU8(t("options_accessibility_intro_label")));
    intro->Wrap(580);
    sizer->Add(intro, 0, wxLEFT | wxTOP | wxRIGHT, 12);

    // المفتاح الرئيسي في أول التبويب
    auto* mainBox = section(panel, sizer, t("accessibility_status_title"));
    masterAnnounce_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("enable_screen_reader_announcements")));
    masterAnnounce_->SetValue(settings_.announceAccessibility());
    describe(masterAnnounce_, t("enable_screen_reader_announcements"), t("options_master_announce_hint"));
    mainBox->Add(masterAnnounce_, 0, wxALL, 8);

    wxBoxSizer* current = nullptr;
    const auto add = [&](const char* labelKey, const char* settingKey, const std::string& shortcut = {}) {
        std::string label = i18n_.t(labelKey);
        if (!shortcut.empty()) {
            label += " [" + shortcut + "]";
        }
        auto* checkbox = new wxCheckBox(panel, wxID_ANY, wxU8(label));
        checkbox->SetValue(settings_.flag(settingKey, true));
        current->Add(checkbox, 0, wxLEFT | wxRIGHT | wxTOP, 6);
        announceBoxes_.emplace_back(settingKey, checkbox);
    };
    current = section(panel, sizer, t("options_announce_section_on_open"));
    add("options_announce_file_loaded_label", "announce_file_loaded");
    add("options_announce_file_info_label", "announce_file_info");
    add("options_announce_playlist_position_label", "announce_playlist_position");
    add("options_announce_resume_position_label", "announce_resume_position");
    current->AddSpacer(4);

    current = section(panel, sizer, t("options_announce_section_navigation"));
    add("options_announce_navigation_blocked_label", "announce_navigation_blocked");
    add("options_announce_playback_label", "announce_playback_state", "Space / Ctrl+Space");
    add("options_announce_buffering_label", "announce_buffering");
    add("options_announce_chapter_change_label", "announce_chapter_change");
    current->AddSpacer(4);

    current = section(panel, sizer, t("options_announce_section_volume_seek"));
    add("options_announce_volume_label", "announce_volume_changes", "Up / Down");
    add("options_announce_mute_label", "announce_mute_toggle", key("mute"));
    // إعلان القفز خانة اختيار؛ القيمة المحفوظة نصية للتوافق
    announceSeek_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_announce_seek_label")));
    describe(announceSeek_, t("options_announce_seek_label"), t("options_announce_seek_hint"));
    const std::string seekMode = lower(settings_.text("announce_seek_mode", "enabled"));
    announceSeek_->SetValue(seekMode != "disabled" && seekMode != "false" && seekMode != "off" && seekMode != "0");
    current->Add(announceSeek_, 0, wxLEFT | wxRIGHT | wxTOP, 6);
    seekMinLabel_ = new wxStaticText(panel, wxID_ANY, wxU8(t("options_seek_min_label")));
    current->Add(seekMinLabel_, 0, wxLEFT | wxRIGHT | wxTOP, 6);
    wxArrayString mins;
    mins.Add(wxU8(t("options_seek_min_all")));
    for (const int minutes : {1, 5, 10, 30}) {
        mins.Add(wxU8(i18n_.countPhrase("count_minutes", minutes)));
    }
    seekMin_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, mins);
    describe(seekMin_, t("options_seek_min_label"), t("options_seek_min_hint"));
    const auto minIt = std::find(kSeekMinValues.begin(), kSeekMinValues.end(),
                                 static_cast<int>(settings_.number("announce_seek_min_seconds", 0)));
    seekMin_->SetSelection(minIt == kSeekMinValues.end() ? 0 : static_cast<int>(minIt - kSeekMinValues.begin()));
    current->Add(seekMin_, 0, wxALL, 6);
    announceSeek_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { updateSeekMinState(); });

    current = section(panel, sizer, t("options_announce_section_time_queries"));
    add("options_announce_time_status_label", "announce_time_status", key("time_status"));
    add("options_announce_duration_key_label", "announce_duration_announce", key("duration"));
    add("options_announce_remaining_time_label", "announce_remaining_time", key("remaining"));
    current->AddSpacer(4);

    current = section(panel, sizer, t("options_announce_section_extra"));
    add("options_announce_speed_label", "announce_playback_speed", "Alt+Up / Alt+Down");
    add("options_announce_bookmarks_label", "announce_bookmarks", key("bookmark_add") + " / F2");
    add("options_announce_sleep_timer_label", "announce_sleep_timer");
    add("options_announce_equalizer_label", "announce_equalizer", key("equalizer_next") + " / " + key("equalizer_previous"));
    add("options_announce_stream_title_label", "announce_stream_title", "N");
    add("options_announce_import_export_label", "announce_settings_import_export");
    add("options_announce_fullscreen_label", "announce_fullscreen", "F11");
    current->AddSpacer(4);

    sizer->AddSpacer(15);
    panel->SetSizer(sizer);
    masterAnnounce_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { updateAccessibilityState(); });
    updateAccessibilityState();
}

void OptionsDialog::updateAccessibilityState() {
    // المفتاح مقفول = كل الخانات تبان معطّلة، فيعرف المستخدم سبب السكوت
    const bool enabled = masterAnnounce_->GetValue();
    for (auto& [key, checkbox] : announceBoxes_) {
        checkbox->Enable(enabled);
    }
    announceSeek_->Enable(enabled);
    updateSeekMinState();
}

void OptionsDialog::updateSeekMinState() {
    const bool enabled = masterAnnounce_->GetValue() && announceSeek_->GetValue();
    seekMinLabel_->Enable(enabled);
    seekMin_->Enable(enabled);
}

// ---------------------------------------------------------------- التبويبات المؤجّلة

void OptionsDialog::ensureTabBuilt(int index) {
    if (!lazyPanels_.count(index) || builtTabs_.count(index)) {
        return;
    }
    builtTabs_.insert(index);
    wxScrolledWindow* panel = lazyPanels_[index];
    panel->Freeze();
    switch (index) {
        case 3:
            buildConverterTab();
            break;
        case 4:
            buildRecorderTab();
            break;
        case 5:
            buildEditorTab();
            break;
        default:
            buildShortcutsTab();
            break;
    }
    panel->Layout();
    panel->FitInside();
    panel->Thaw();
}

void OptionsDialog::refreshAudioBitrates(wxChoice* choice, wxStaticText* note, std::vector<long long>& values,
                                         const std::string& extension, bool video, long long preferred) {
    // معدلات الصيغة المختارة نفسها، وأولها «أعلى جودة متاحة» (gui/audio_bitrate_widget.py)
    const std::string codec = extension.empty() ? std::string() : ump::media_formats::audioCodecFor(extension, video);
    const auto options = codec.empty() ? std::vector<long long>() : ump::media_formats::bitrateOptions(codec);
    choice->Show(!options.empty());
    if (note) {
        note->Show(options.empty());
    }
    values.clear();
    if (options.empty()) {
        return;
    }
    wxArrayString labels;
    labels.Add(wxU8(i18n_.format("audio_bitrate_highest_choice", {{"value", std::to_string(options.back() / 1000)}})));
    values.push_back(0);
    for (const long long bps : options) {
        labels.Add(wxU8(i18n_.format("converter_bitrate_kbps_choice", {{"value", std::to_string(bps / 1000)}})));
        values.push_back(bps);
    }
    choice->Set(labels);
    int selection = 0;
    if (preferred > 0) {
        const long long closest = ump::media_formats::closestBitrate(options, preferred);
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (values[i] == closest) {
                selection = static_cast<int>(i);
            }
        }
    }
    choice->SetSelection(selection);
}

long long OptionsDialog::selectedBitrate(wxChoice* choice, const std::vector<long long>& values, long long fallback) const {
    const int index = choice->GetSelection();
    return index >= 0 && index < static_cast<int>(values.size()) ? values[static_cast<std::size_t>(index)] : fallback;
}

void OptionsDialog::refreshConverterFormats() {
    const bool video = converterType_->GetSelection() == 1;
    const wxString current = converterFormat_->GetStringSelection();
    converterFormat_->Clear();
    for (const auto& ext : ump::media_formats::extensions(video)) {
        converterFormat_->Append(wxU8(ext));
    }
    const int index = converterFormat_->FindString(current);
    converterFormat_->SetSelection(index != wxNOT_FOUND ? index : 0);
}

void OptionsDialog::buildConverterTab() {
    wxScrolledWindow* panel = lazyPanels_[3];
    const auto t = [this](const char* key) { return i18n_.t(key); };
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    auto* box = section(panel, sizer, t("options_converter_section_label"));
    wxArrayString types;
    types.Add(wxU8(t("converter_media_type_audio")));
    types.Add(wxU8(t("converter_media_type_video")));
    converterType_ = new wxRadioBox(panel, wxID_ANY, wxU8(t("converter_media_type_label")), wxDefaultPosition,
                                    wxDefaultSize, types);
    converterType_->SetName(wxU8(t("converter_media_type_label")));
    converterType_->SetSelection(settings_.flag("converter_default_is_video", true) ? 1 : 0);
    box->Add(converterType_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);

    auto* formatRow = new wxBoxSizer(wxHORIZONTAL);
    converterFormat_ = new wxChoice(panel, wxID_ANY);
    converterFormat_->SetName(wxU8(t("converter_target_format_label")));
    formatRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("converter_target_format_label"))), 0,
                   wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    formatRow->Add(converterFormat_);
    box->Add(formatRow, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    auto* bitrateRow = new wxBoxSizer(wxHORIZONTAL);
    converterAudioBitrate_ = new wxChoice(panel, wxID_ANY);
    converterAudioBitrate_->SetName(wxU8(t("converter_custom_audio_bitrate_label")));
    converterAudioNote_ = new wxStaticText(panel, wxID_ANY, wxU8(t("converter_audio_bitrate_not_applicable")));
    converterVideoBitrate_ = new ValueChoice(
        panel, {500, 750, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 6000, 8000, 10000, 12000, 15000, 20000}, 4000);
    converterVideoBitrate_->SetName(wxU8(t("converter_custom_video_bitrate_label")));
    bitrateRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("converter_custom_audio_bitrate_label"))), 0,
                    wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    bitrateRow->Add(converterAudioBitrate_, 0, wxRIGHT, 8);
    bitrateRow->Add(converterAudioNote_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16);
    bitrateRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("converter_custom_video_bitrate_label"))), 0,
                    wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    bitrateRow->Add(converterVideoBitrate_);
    box->Add(bitrateRow, 0, wxALL, 8);

    refreshConverterFormats();
    const int saved = converterFormat_->FindString(wxU8(settings_.text("converter_default_format", ".mp4")));
    if (saved != wxNOT_FOUND) {
        converterFormat_->SetSelection(saved);
    }
    const auto refreshBitrates = [this](long long preferred) {
        refreshAudioBitrates(converterAudioBitrate_, converterAudioNote_, converterBitrates_,
                             toU8(converterFormat_->GetStringSelection()), converterType_->GetSelection() == 1, preferred);
        lazyPanels_[3]->Layout();
    };
    refreshBitrates(settings_.number("converter_default_audio_bitrate", 0) * 1000);
    const auto current = [this] {
        return selectedBitrate(converterAudioBitrate_, converterBitrates_,
                               settings_.number("converter_default_audio_bitrate", 0) * 1000);
    };
    converterFormat_->Bind(wxEVT_CHOICE, [refreshBitrates, current](wxCommandEvent&) { refreshBitrates(current()); });
    converterType_->Bind(wxEVT_RADIOBOX, [this, refreshBitrates, current](wxCommandEvent&) {
        const long long preferred = current();
        refreshConverterFormats();
        refreshBitrates(preferred);
    });
    converterVideoBitrate_->SetValue(static_cast<double>(settings_.number("converter_default_video_bitrate", 4000)));
    sizer->AddSpacer(10);
    panel->SetSizer(sizer);
}

void OptionsDialog::buildRecorderTab() {
    wxScrolledWindow* panel = lazyPanels_[4];
    const auto t = [this](const char* key) { return i18n_.t(key); };
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    auto* box = section(panel, sizer, t("options_recorder_section_label"));

    // نفس القائمة المجمّعة في نافذة المسجّل: الاسم المحفوظ يطابقها
    auto* deviceRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString devices;
    devices.Add(wxU8(t("options_recorder_default_device")));
    for (const auto& device : ump::audio_devices::groupDevices()) {
        devices.Add(wxU8(device.name));
    }
    recorderDevice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, devices);
    recorderDevice_->SetName(wxU8(t("recorder_device_label")));
    const std::string savedDevice = settings_.text("recorder_default_device_name", "");
    const int deviceIndex = savedDevice.empty() ? wxNOT_FOUND : recorderDevice_->FindString(wxU8(savedDevice));
    recorderDevice_->SetSelection(deviceIndex != wxNOT_FOUND ? deviceIndex : 0);
    deviceRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("recorder_device_label"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    deviceRow->Add(recorderDevice_, 1, wxALIGN_CENTER_VERTICAL);
    box->Add(deviceRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8);

    auto* row1 = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString rates;
    for (const int rate : kSampleRates) {
        rates.Add(wxU8(i18n_.format("sample_rate_value", {{"rate", std::to_string(rate)}})));
    }
    recorderRate_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, rates);
    recorderRate_->SetName(wxU8(t("recorder_sample_rate_label")));
    const auto rateIt = std::find(kSampleRates.begin(), kSampleRates.end(),
                                  static_cast<int>(settings_.number("recorder_default_sample_rate", 44100)));
    recorderRate_->SetSelection(rateIt == kSampleRates.end() ? 0 : static_cast<int>(rateIt - kSampleRates.begin()));
    wxArrayString channels;
    channels.Add(wxU8(t("recorder_channels_mono")));
    channels.Add(wxU8(t("recorder_channels_stereo")));
    recorderChannels_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, channels);
    recorderChannels_->SetName(wxU8(t("recorder_channels_label")));
    recorderChannels_->SetSelection(settings_.number("recorder_default_channels", 2) == 1 ? 0 : 1);
    row1->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("recorder_sample_rate_label"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    row1->Add(recorderRate_, 0, wxRIGHT, 16);
    row1->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("recorder_channels_label"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    row1->Add(recorderChannels_);
    box->Add(row1, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    auto* row2 = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString depths;
    for (const int depth : kBitDepths) {
        depths.Add(wxU8(i18n_.t("recorder_bit_depth_" + std::to_string(depth))));
    }
    recorderBitDepth_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, depths);
    recorderBitDepth_->SetName(wxU8(t("recorder_bit_depth_label")));
    const auto depthIt = std::find(kBitDepths.begin(), kBitDepths.end(),
                                   static_cast<int>(settings_.number("recorder_default_bit_depth", 16)));
    recorderBitDepth_->SetSelection(depthIt == kBitDepths.end() ? 0 : static_cast<int>(depthIt - kBitDepths.begin()));
    row2->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("recorder_bit_depth_label"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    row2->Add(recorderBitDepth_);
    box->Add(row2, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    auto* enhanceRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString enhance;
    for (const auto& level : kEnhanceLevels) {
        enhance.Add(wxU8(i18n_.t("recorder_enhance_" + level)));
    }
    recorderEnhance_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, enhance);
    recorderEnhance_->SetName(wxU8(t("recorder_enhance_label")));
    const auto enhanceIt = std::find(kEnhanceLevels.begin(), kEnhanceLevels.end(),
                                     settings_.text("recorder_enhance_level", "clean"));
    recorderEnhance_->SetSelection(enhanceIt == kEnhanceLevels.end() ? 1 : static_cast<int>(enhanceIt - kEnhanceLevels.begin()));
    enhanceRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("recorder_enhance_label"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    enhanceRow->Add(recorderEnhance_);
    box->Add(enhanceRow, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    recorderExclusive_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("recorder_exclusive_label")));
    recorderExclusive_->SetValue(settings_.flag("recorder_exclusive", true));
    box->Add(recorderExclusive_, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    auto* formatRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString formats;
    for (const auto& ext : ump::media_formats::extensions(false)) {
        formats.Add(wxU8(ext));
    }
    recorderFormat_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, formats);
    recorderFormat_->SetName(wxU8(t("recorder_format_label")));
    const std::string savedFormat = settings_.text("recorder_default_format", ".wav");
    const int formatIndex = recorderFormat_->FindString(wxU8(savedFormat));
    recorderFormat_->SetSelection(formatIndex != wxNOT_FOUND ? formatIndex : 0);
    recorderBitrate_ = new wxChoice(panel, wxID_ANY);
    recorderBitrate_->SetName(wxU8(t("converter_custom_audio_bitrate_label")));
    recorderBitrateNote_ = new wxStaticText(panel, wxID_ANY, wxU8(t("converter_audio_bitrate_not_applicable")));
    refreshAudioBitrates(recorderBitrate_, recorderBitrateNote_, recorderBitrates_, savedFormat, false,
                         settings_.number("recorder_default_audio_bitrate", 0));
    recorderFormat_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        const long long preferred =
            selectedBitrate(recorderBitrate_, recorderBitrates_, settings_.number("recorder_default_audio_bitrate", 0));
        refreshAudioBitrates(recorderBitrate_, recorderBitrateNote_, recorderBitrates_,
                             toU8(recorderFormat_->GetStringSelection()), false, preferred);
        lazyPanels_[4]->Layout();
    });
    formatRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("recorder_format_label"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    formatRow->Add(recorderFormat_, 0, wxRIGHT, 16);
    formatRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("converter_custom_audio_bitrate_label"))), 0,
                   wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    formatRow->Add(recorderBitrate_, 0, wxALIGN_CENTER_VERTICAL);
    formatRow->Add(recorderBitrateNote_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 4);
    box->Add(formatRow, 0, wxALL, 8);
    sizer->AddSpacer(10);
    panel->SetSizer(sizer);
}

void OptionsDialog::buildEditorTab() {
    wxScrolledWindow* panel = lazyPanels_[5];
    const auto t = [this](const char* key) { return i18n_.t(key); };
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    auto* general = section(panel, sizer, t("options_editor_general_section"));
    auto* modeRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString modes;
    modes.Add(wxU8(t("editor_video_mode_fast")));
    modes.Add(wxU8(t("editor_video_mode_precise")));
    editorVideoMode_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, modes);
    editorVideoMode_->SetName(wxU8(t("editor_video_mode_label")));
    editorVideoMode_->SetSelection(settings_.flag("editor_video_precise", false) ? 1 : 0);
    modeRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("editor_video_mode_label"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    modeRow->Add(editorVideoMode_, 0, wxALIGN_CENTER_VERTICAL);
    general->Add(modeRow, 0, wxLEFT | wxRIGHT | wxTOP, 8);

    auto* progressRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString steps;
    for (const int step : kEditorProgressSteps) {
        steps.Add(wxU8(step ? i18n_.format("options_editor_progress_every", {{"percent", std::to_string(step)}})
                            : t("options_editor_progress_off")));
    }
    editorProgress_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, steps);
    editorProgress_->SetName(wxU8(t("options_editor_progress_label")));
    const auto stepIt = std::find(kEditorProgressSteps.begin(), kEditorProgressSteps.end(),
                                  static_cast<int>(settings_.number("editor_progress_step", 25)));
    editorProgress_->SetSelection(stepIt == kEditorProgressSteps.end() ? 1 : static_cast<int>(stepIt - kEditorProgressSteps.begin()));
    progressRow->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("options_editor_progress_label"))), 0,
                     wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    progressRow->Add(editorProgress_, 0, wxALIGN_CENTER_VERTICAL);
    general->Add(progressRow, 0, wxALL, 8);

    auto* hotkeysBox = section(panel, sizer, t("options_editor_hotkeys_section"));
    editorHotkeys_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_editor_hotkeys_enable")));
    editorHotkeys_->SetValue(settings_.flag("enable_editor_hotkeys", true));
    hotkeysBox->Add(editorHotkeys_, 0, wxLEFT | wxRIGHT | wxTOP, 8);
    hint(panel, hotkeysBox, t("options_editor_hotkeys_hint"));

    // قائمتان لكل اختصار بدل «اضغط الاختصار»: القارئ يعترض بعض الضغطات
    auto* grid = new wxFlexGridSizer(3, 6, 8);
    wxArrayString modifiers;
    for (const auto& choice : ump::editor_hotkeys::modifierChoices()) {
        modifiers.Add(choice.label);
    }
    wxArrayString keys;
    for (const auto& [name, code] : ump::editor_hotkeys::keyChoices()) {
        keys.Add(wxU8(name));
    }
    for (const auto& action : ump::editor_hotkeys::actions()) {
        const std::string actionText = i18n_.t("ghost_action_" + action);
        auto* modifiersChoice = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, modifiers);
        modifiersChoice->SetName(wxU8(i18n_.format("options_editor_modifiers_name", {{"action", actionText}})));
        auto* keyChoice = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, keys);
        keyChoice->SetName(wxU8(i18n_.format("options_editor_key_name", {{"action", actionText}})));
        grid->Add(new wxStaticText(panel, wxID_ANY, wxU8(actionText)), 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(modifiersChoice);
        grid->Add(keyChoice);
        editorHotkeyChoices_[action] = {modifiersChoice, keyChoice};
    }
    setEditorHotkeyChoices(ump::editor_hotkeys::current(settings_));
    hotkeysBox->Add(grid, 0, wxALL, 8);
    auto* reset = new wxButton(panel, wxID_ANY, wxU8(t("options_editor_hotkeys_reset")));
    reset->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        std::map<std::string, std::pair<std::string, std::string>> defaults;
        for (const auto& action : ump::editor_hotkeys::actions()) {
            defaults[action] = ump::editor_hotkeys::defaultCombo(action);
        }
        setEditorHotkeyChoices(defaults);
        wxMessageBox(wxU8(i18n_.t("options_editor_hotkeys_reset_done")), wxU8(i18n_.t("options_dialog_title")),
                     wxICON_INFORMATION, this);
    });
    hotkeysBox->Add(reset, 0, wxLEFT | wxRIGHT | wxBOTTOM, 8);
    sizer->AddSpacer(10);
    panel->SetSizer(sizer);
}

void OptionsDialog::setEditorHotkeyChoices(const std::map<std::string, std::pair<std::string, std::string>>& mapping) {
    const auto& modifiers = ump::editor_hotkeys::modifierChoices();
    const auto& keys = ump::editor_hotkeys::keyChoices();
    for (auto& [action, choices] : editorHotkeyChoices_) {
        const auto& combo = mapping.at(action);
        for (std::size_t i = 0; i < modifiers.size(); ++i) {
            if (combo.first == modifiers[i].name) {
                choices.first->SetSelection(static_cast<int>(i));
            }
        }
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (combo.second == keys[i].first) {
                choices.second->SetSelection(static_cast<int>(i));
            }
        }
    }
}

std::map<std::string, std::pair<std::string, std::string>> OptionsDialog::editorHotkeyMapping() const {
    std::map<std::string, std::pair<std::string, std::string>> mapping;
    const auto& modifiers = ump::editor_hotkeys::modifierChoices();
    const auto& keys = ump::editor_hotkeys::keyChoices();
    for (const auto& [action, choices] : editorHotkeyChoices_) {
        const int m = std::max(0, choices.first->GetSelection());
        const int k = std::max(0, choices.second->GetSelection());
        mapping[action] = {modifiers[static_cast<std::size_t>(m)].name, keys[static_cast<std::size_t>(k)].first};
    }
    return mapping;
}

// ---------------------------------------------------------------- الاختصارات

void OptionsDialog::buildShortcutsTab() {
    wxScrolledWindow* panel = lazyPanels_[6];
    const auto t = [this](const char* key) { return i18n_.t(key); };
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    for (const auto& info : ump::shortcuts::all()) {
        shortcutMap_[info.id] = ump::shortcuts::current(info.id, settings_);
    }
    shortcutInitial_ = shortcutMap_;
    sizer->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("options_shortcuts_list_label"))), 0, wxLEFT | wxRIGHT | wxTOP, 12);
    shortcutsList_ = new wxListCtrl(panel, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(560, 260)),
                                    wxLC_REPORT | wxLC_SINGLE_SEL);
    shortcutsList_->SetName(wxU8(t("options_shortcuts_list_label")));
    shortcutsList_->InsertColumn(0, wxU8(t("options_shortcuts_col_command")), wxLIST_FORMAT_LEFT, FromDIP(300));
    shortcutsList_->InsertColumn(1, wxU8(t("options_shortcuts_col_keys")), wxLIST_FORMAT_LEFT, FromDIP(170));
    shortcutsList_->InsertColumn(2, wxU8(t("options_shortcuts_col_state")), wxLIST_FORMAT_LEFT, FromDIP(80));
    const auto all = ump::shortcuts::all();
    for (std::size_t row = 0; row < all.size(); ++row) {
        shortcutsList_->InsertItem(static_cast<long>(row), wxU8(commandName(i18n_, all[row].labelKey)));
        refreshShortcutRow(static_cast<int>(row));
    }
    sizer->Add(shortcutsList_, 1, wxEXPAND | wxALL, 12);

    auto* row = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString modifiers;
    for (const auto& modifier : kShortcutModifiers) {
        modifiers.Add(modifier.empty() ? wxU8(t("options_shortcuts_no_modifier")) : wxU8(modifier));
    }
    shortcutModifiers_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, modifiers);
    shortcutModifiers_->SetName(wxU8(t("options_shortcuts_modifiers")));
    wxArrayString keys;
    for (const auto& key : shortcutKeys()) {
        keys.Add(wxU8(key));
    }
    shortcutKey_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, keys);
    shortcutKey_->SetName(wxU8(t("options_shortcuts_key")));
    row->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("options_shortcuts_modifiers"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    row->Add(shortcutModifiers_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16);
    row->Add(new wxStaticText(panel, wxID_ANY, wxU8(t("options_shortcuts_key"))), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    row->Add(shortcutKey_, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 12);
    shortcutFixedNote_ = new wxStaticText(panel, wxID_ANY, wxString());
    sizer->Add(shortcutFixedNote_, 0, wxLEFT | wxRIGHT | wxTOP, 12);

    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    shortcutResetButton_ = new wxButton(panel, wxID_ANY, wxU8(t("options_shortcuts_reset_one")));
    auto* resetAll = new wxButton(panel, wxID_ANY, wxU8(t("options_shortcuts_reset_all")));
    buttons->Add(shortcutResetButton_, 0, wxRIGHT, 8);
    buttons->Add(resetAll);
    sizer->Add(buttons, 0, wxALL, 12);
    hint(panel, sizer, t("options_shortcuts_hint"));
    // من يضغط M أو S بالخطأ يطفئها، وتبقى أوامرها في القوائم
    singleKey_ = new wxCheckBox(panel, wxID_ANY, wxU8(t("options_single_key_label")));
    singleKey_->SetValue(settings_.singleLetterShortcuts());
    singleKey_->SetToolTip(wxU8(t("options_single_key_hint")));
    sizer->Add(singleKey_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
    panel->SetSizer(sizer);

    shortcutsList_->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent&) { showSelectedShortcut(); });
    shortcutModifiers_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { onShortcutChoice(); });
    shortcutKey_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { onShortcutChoice(); });
    shortcutResetButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const long row = shortcutsList_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
        const auto all = ump::shortcuts::all();
        if (row < 0 || row >= static_cast<long>(all.size()) || all[static_cast<std::size_t>(row)].fixed) {
            return;
        }
        shortcutMap_[all[static_cast<std::size_t>(row)].id] = all[static_cast<std::size_t>(row)].defaultCombo;
        refreshShortcutRow(static_cast<int>(row));
        showSelectedShortcut();
    });
    resetAll->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const auto all = ump::shortcuts::all();
        for (std::size_t row = 0; row < all.size(); ++row) {
            shortcutMap_[all[row].id] = all[row].defaultCombo;
            refreshShortcutRow(static_cast<int>(row));
        }
        showSelectedShortcut();
        wxMessageBox(wxU8(i18n_.t("options_shortcuts_reset_done")), wxU8(i18n_.t("options_dialog_title")),
                     wxICON_INFORMATION, this);
    });
    shortcutsList_->SetItemState(0, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED,
                                 wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED);
    showSelectedShortcut();
}

void OptionsDialog::refreshShortcutRow(int row) {
    const auto all = ump::shortcuts::all();
    const auto& info = all[static_cast<std::size_t>(row)];
    shortcutsList_->SetItem(row, 1, wxU8(ump::shortcuts::display(shortcutMap_[info.id], i18n_)));
    shortcutsList_->SetItem(row, 2, info.fixed ? wxU8(i18n_.t("options_shortcuts_fixed")) : wxString());
}

void OptionsDialog::showSelectedShortcut() {
    const long row = shortcutsList_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    const auto all = ump::shortcuts::all();
    if (row < 0 || row >= static_cast<long>(all.size())) {
        return;
    }
    const auto& info = all[static_cast<std::size_t>(row)];
    const bool editable = !info.fixed;
    shortcutModifiers_->Enable(editable);
    shortcutKey_->Enable(editable);
    shortcutResetButton_->Enable(editable);
    shortcutFixedNote_->SetLabel(editable ? wxString() : wxU8(i18n_.t("options_shortcuts_fixed_note")));
    if (editable) {
        const auto [modifiers, key] = splitCombo(shortcutMap_[info.id]);
        const auto m = std::find(kShortcutModifiers.begin(), kShortcutModifiers.end(), modifiers);
        shortcutModifiers_->SetSelection(m == kShortcutModifiers.end() ? 0 : static_cast<int>(m - kShortcutModifiers.begin()));
        const int k = shortcutKey_->FindString(wxU8(key));
        shortcutKey_->SetSelection(k);
    }
}

void OptionsDialog::onShortcutChoice() {
    const long row = shortcutsList_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    const auto all = ump::shortcuts::all();
    if (row < 0 || row >= static_cast<long>(all.size()) || all[static_cast<std::size_t>(row)].fixed ||
        shortcutKey_->GetSelection() < 0) {
        return;
    }
    shortcutMap_[all[static_cast<std::size_t>(row)].id] =
        joinCombo(kShortcutModifiers[static_cast<std::size_t>(std::max(0, shortcutModifiers_->GetSelection()))],
                  toU8(shortcutKey_->GetStringSelection()));
    refreshShortcutRow(static_cast<int>(row));
}

bool OptionsDialog::checkShortcutDuplicates() {
    // تركيبة واحدة لكل أمر
    const auto all = ump::shortcuts::all();
    std::map<std::string, std::size_t> seen;
    for (std::size_t row = 0; row < all.size(); ++row) {
        const std::string combo = lower(shortcutMap_[all[row].id]);
        const auto found = seen.find(combo);
        if (found == seen.end()) {
            seen[combo] = row;
            continue;
        }
        const auto& first = all[found->second];
        const auto& second = all[row];
        wxMessageBox(wxU8(i18n_.format("options_shortcuts_duplicate",
                                       {{"keys", ump::shortcuts::display(shortcutMap_[second.id], i18n_)},
                                        {"first", commandName(i18n_, first.labelKey)},
                                        {"second", commandName(i18n_, second.labelKey)}})),
                     wxU8(i18n_.t("title_error")), wxICON_ERROR, this);
        goToTab(6);
        shortcutsList_->SetItemState(static_cast<long>(row), wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED,
                                     wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED);
        shortcutsList_->SetFocus();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- التنقل والحفظ

void OptionsDialog::selectTab(int index) {
    ensureTabBuilt(index);
    goToTab(index);
}

void OptionsDialog::goToTab(int index) {
    if (index >= 0 && index < static_cast<int>(notebook_->GetPageCount())) {
        notebook_->SetSelection(static_cast<size_t>(index));
        notebook_->SetFocus();
    }
}

void OptionsDialog::bindTabNavigation() {
    // Ctrl+Tab للتالي، وCtrl+Shift+Tab للسابق، وCtrl مع رقم التبويب
    std::vector<wxAcceleratorEntry> entries;
    const int count = static_cast<int>(notebook_->GetPageCount());
    for (int index = 0; index < count; ++index) {
        const int id = wxWindow::NewControlId();
        Bind(wxEVT_MENU, [this, index](wxCommandEvent&) { goToTab(index); }, id);
        entries.emplace_back(wxACCEL_CTRL, '1' + index, id);
    }
    const int next = wxWindow::NewControlId();
    const int previous = wxWindow::NewControlId();
    Bind(wxEVT_MENU, [this, count](wxCommandEvent&) { goToTab((notebook_->GetSelection() + 1) % count); }, next);
    Bind(wxEVT_MENU, [this, count](wxCommandEvent&) { goToTab((notebook_->GetSelection() + count - 1) % count); }, previous);
    entries.emplace_back(wxACCEL_CTRL, WXK_TAB, next);
    entries.emplace_back(wxACCEL_CTRL | wxACCEL_SHIFT, WXK_TAB, previous);
    SetAcceleratorTable(wxAcceleratorTable(static_cast<int>(entries.size()), entries.data()));
}

void OptionsDialog::onSave(wxCommandEvent& event) {
    if (builtTabs_.count(6) && !checkShortcutDuplicates()) {
        return;
    }
    if (builtTabs_.count(kEditorTab)) {
        const auto mapping = editorHotkeyMapping();
        const auto duplicates = ump::editor_hotkeys::findDuplicates(mapping);
        if (!duplicates.empty()) {
            const auto& [first, second] = duplicates.front();
            wxMessageBox(wxU8(i18n_.format("options_editor_hotkeys_duplicate",
                                           {{"keys", ump::editor_hotkeys::comboText(mapping.at(first))},
                                            {"first", i18n_.t("ghost_action_" + first)},
                                            {"second", i18n_.t("ghost_action_" + second)}})),
                         wxU8(i18n_.t("title_error")), wxICON_ERROR, this);
            goToTab(kEditorTab);
            editorHotkeyChoices_[second].second->SetFocus();
            return;
        }
    }
    event.Skip();
}

bool OptionsDialog::radioEnabled() const { return radioEnabled_->GetValue(); }

bool OptionsDialog::applyToSettings() {
    const std::string oldLanguage = settings_.language();
    const std::string newLanguage = language_->GetSelection() == 0 ? "ar" : "en";
    settings_.setLanguage(newLanguage);
    const std::string newTheme = kThemes[static_cast<std::size_t>(std::max(0, theme_->GetSelection()))];
    themeChanged_ = newTheme != initialTheme_;
    settings_.setText("ui_theme", newTheme);
    settings_.setFlag("auto_resume", autoResume_->GetValue());
    settings_.setFlag("resume_on_start", resumeOnStart_->GetValue());
    settings_.setFlag("smart_rewind", smartRewind_->GetValue());
    settings_.setNumber("max_recent_files", static_cast<long long>(maxRecent_->GetValue()));
    settings_.setFlag("enable_folder_navigation", folderNavigation_->GetValue());
    settings_.setFlag("enable_completion_sound", completionSound_->GetValue());
    settings_.setFlag("enable_global_media_keys", mediaKeys_->GetValue());
    settings_.setFlag("check_updates_on_startup", checkUpdates_->GetValue());
    settings_.setText("on_playback_ended_action", kOnEnded[static_cast<std::size_t>(std::max(0, onEnded_->GetSelection()))]);
    settings_.setText("skip_silence_level", kSkipLevels[static_cast<std::size_t>(std::max(0, skipSilence_->GetSelection()))]);
    // المفتاح الرئيسي بمفتاح واحد
    settings_.setFlag("announce_accessibility", masterAnnounce_->GetValue());
    for (const auto& [key, checkbox] : announceBoxes_) {
        settings_.setFlag(key.c_str(), checkbox->GetValue());
    }
    settings_.setText("announce_seek_mode", announceSeek_->GetValue() ? "enabled" : "disabled");
    settings_.setNumber("announce_seek_min_seconds",
                        kSeekMinValues[static_cast<std::size_t>(std::max(0, seekMin_->GetSelection()))]);
    for (const auto& [kind, entry] : seekSteps_) {
        settings_.setNumber(("seek_step_" + kind).c_str(),
                            entry.second[static_cast<std::size_t>(std::max(0, entry.first->GetSelection()))]);
    }
    // التبويبات المؤجّلة تُحفظ فقط لو بُنيت: ما لم يُفتح لم يتغير
    if (builtTabs_.count(kEditorTab)) {
        settings_.setFlag("editor_video_precise", editorVideoMode_->GetSelection() == 1);
        settings_.setNumber("editor_progress_step",
                            kEditorProgressSteps[static_cast<std::size_t>(std::max(0, editorProgress_->GetSelection()))]);
        settings_.setFlag("enable_editor_hotkeys", editorHotkeys_->GetValue());
        for (const auto& [action, combo] : editorHotkeyMapping()) {
            settings_.setJsonValue(("editor_hotkey_" + action).c_str(), nlohmann::ordered_json::array({combo.first, combo.second}));
        }
    }
    if (builtTabs_.count(6)) {
        nlohmann::ordered_json custom = nlohmann::ordered_json::object();
        for (const auto& info : ump::shortcuts::all()) {
            const std::string& combo = shortcutMap_[info.id];
            if (!info.fixed && combo != info.defaultCombo) {
                custom[info.id] = combo;
            }
        }
        settings_.setJsonValue("custom_shortcuts", custom);
        const bool single = singleKey_->GetValue();
        const bool singleChanged = single != settings_.singleLetterShortcuts();
        settings_.setSingleLetterShortcuts(single);
        shortcutsChanged_ = shortcutMap_ != shortcutInitial_ || singleChanged;
    }
    if (builtTabs_.count(3)) {
        settings_.setFlag("converter_default_is_video", converterType_->GetSelection() == 1);
        settings_.setText("converter_default_format", toU8(converterFormat_->GetStringSelection()));
        // الصيغة بلا معدل بت (wav وflac): المحفوظ يبقى كما هو
        if (converterAudioBitrate_->IsShown()) {
            const long long bps = selectedBitrate(converterAudioBitrate_, converterBitrates_,
                                                  settings_.number("converter_default_audio_bitrate", 0) * 1000);
            settings_.setNumber("converter_default_audio_bitrate", bps / 1000);
        }
        settings_.setNumber("converter_default_video_bitrate", static_cast<long long>(converterVideoBitrate_->GetValue()));
    }
    if (builtTabs_.count(4)) {
        const int device = recorderDevice_->GetSelection();
        settings_.setText("recorder_default_device_name", device <= 0 ? std::string() : toU8(recorderDevice_->GetString(static_cast<unsigned>(device))));
        settings_.setNumber("recorder_default_sample_rate", kSampleRates[static_cast<std::size_t>(std::max(0, recorderRate_->GetSelection()))]);
        settings_.setNumber("recorder_default_channels", recorderChannels_->GetSelection() == 0 ? 1 : 2);
        settings_.setNumber("recorder_default_bit_depth", kBitDepths[static_cast<std::size_t>(std::max(0, recorderBitDepth_->GetSelection()))]);
        settings_.setText("recorder_default_format", toU8(recorderFormat_->GetStringSelection()));
        if (recorderBitrate_->IsShown()) {
            settings_.setNumber("recorder_default_audio_bitrate",
                                selectedBitrate(recorderBitrate_, recorderBitrates_,
                                                settings_.number("recorder_default_audio_bitrate", 0)));
        }
        settings_.setText("recorder_enhance_level", kEnhanceLevels[static_cast<std::size_t>(std::max(0, recorderEnhance_->GetSelection()))]);
        settings_.setFlag("recorder_exclusive", recorderExclusive_->GetValue());
    }
    settings_.save();
    return oldLanguage != newLanguage;
}
