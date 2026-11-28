#include "gui/radio_window.h"

#include <windows.h>
#include <shellapi.h>
#include <wx/clipbrd.h>
#include <wx/filedlg.h>
#include <wx/notebook.h>
#include <wx/simplebook.h>
#include <wx/textdlg.h>

#include <fstream>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <functional>
#include <set>
#include <thread>
#include <tuple>

#include "app/paths.h"
#include "app/settings.h"
#include "core/arabic_text.h"
#include "core/radio_categories.h"
#include "core/radio_links.h"
#include "core/radio_query.h"
#include "core/radio_sources.h"
#include "gui/radio_tracker_dialog.h"
#include "gui/shortcut_strip.h"

namespace fs = std::filesystem;

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

constexpr double kCountriesMaxAge = 30 * 86400.0;  // قائمة البلاد تُحدَّث كل شهر
constexpr int kCountrySettleMs = 700;              // الأسهم تمر على البلاد
constexpr int kNowPlayingMs = 700;
constexpr int kPlayOnSelectMs = 500;
constexpr std::size_t kMaxSaved = 300;

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// عمل في الخلفية، ونتيجته للواجهة ما دامت النافذة مفتوحة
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

std::string behindClock(double seconds) {
    const long long total = std::max(0LL, static_cast<long long>(std::llround(seconds)));
    char text[32] = {};
    if (total >= 3600) {
        std::snprintf(text, sizeof(text), "%lld:%02lld:%02lld", total / 3600, (total % 3600) / 60, total % 60);
    } else {
        std::snprintf(text, sizeof(text), "%lld:%02lld", total / 60, total % 60);
    }
    return text;
}

// أوامر قائمة المحطة
enum MenuId {
    kMenuPlay = wxID_HIGHEST + 700,
    kMenuStop,
    kMenuFavorite,
    kMenuAddMine,
    kMenuBackground,
    kMenuCopy,
    kMenuRecord,
    kMenuSchedule,
    kMenuRename,
    kMenuUp,
    kMenuDown,
    kMenuRemove,
    kMenuSleep,
    kMenuGroupNone,
    kMenuGroupNew,
    kMenuGroupRename,
    kMenuGroupDelete,
    kMenuGroupFirst,  // «نقل إلى مجموعة» من هنا
    kMenuGroupLast = kMenuGroupFirst + 99,
};

}  // namespace

// ===================================================================== البناء

RadioWindow::RadioWindow(wxWindow* parent, RadioHost& host, int tab, int browseMode, const std::string& search)
    : wxDialog(parent, wxID_ANY, wxU8(host.radioI18n().t("radio_window_title")), wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      host_(host),
      i18n_(host.radioI18n()),
      settings_(host.radioSettings()),
      library_(host.radioStations()) {
    favorites_.kind = ListKind::Favorites;
    recent_.kind = ListKind::Recent;
    directory_.kind = ListKind::Directory;
    results_.kind = ListKind::Search;

    auto* outer = new wxBoxSizer(wxVERTICAL);
    buildNowPlaying(this, outer);
    notebook_ = new wxNotebook(this, wxID_ANY);
    notebook_->AddPage(buildMine(), wxU8(i18n_.t("radio_tab_mine")));
    notebook_->AddPage(buildBrowse(), wxU8(i18n_.t("radio_tab_browse")));
    notebook_->AddPage(buildRecord(), wxU8(i18n_.t("radio_tab_record")));
    tracker_ = new RadioTrackerPanel(notebook_, host_);
    notebook_->AddPage(tracker_, wxU8(i18n_.t("radio_tab_health")));
    radioSettings_ = new RadioSettingsPanel(notebook_, settings_, i18n_, [this](bool enabled) {
        host_.radioSettingsSaved(enabled);
        refreshAllLists();
    });
    notebook_->AddPage(radioSettings_, wxU8(i18n_.t("radio_tab_settings")));
    notebook_->AddPage(buildAired(), wxU8(i18n_.t("radio_tab_aired")));
    outer->Add(notebook_, 1, wxEXPAND | wxALL, 8);
    auto* closeButton = new wxButton(this, wxID_CANCEL, wxU8(i18n_.t("btn_close")));
    outer->Add(closeButton, 0, wxALIGN_RIGHT | wxLEFT | wxRIGHT | wxBOTTOM, 10);
    SetSizerAndFit(outer);
    SetMinSize(wxSize(640, 520));
    CenterOnParent();
    SetEscapeId(wxID_CANCEL);

    notebook_->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxBookCtrlEvent& event) {
        if (event.GetSelection() == kRecord) {
            refreshRecord();
        } else if (event.GetSelection() == kMine) {
            refreshFavorites();
            refreshRecent();
        } else if (event.GetSelection() == kAired) {
            refreshAired(true);
        }
        event.Skip();
    });
    Bind(wxEVT_CHAR_HOOK, &RadioWindow::onCharHook, this);
    // الاختصارات العامة مسرّعات: Ctrl+Alt يعدّه ويندوز AltGr فلا يصل كما يجب
    // إلى CHAR_HOOK، والمسرّع يلتقطه أيًّا كان العنصر الذي عليه التركيز
    struct Shortcut {
        int flags;
        int key;
        std::function<void()> action;
    };
    const std::vector<Shortcut> shortcuts = {
        {wxACCEL_CTRL | wxACCEL_SHIFT, 'S', [this] { host_.radioToggleRecording(); refreshNowPlaying(); }},
        {wxACCEL_CTRL | wxACCEL_ALT, 'S', [this] { host_.radioSavePast(); }},
        {wxACCEL_CTRL | wxACCEL_ALT, 'X', [this] { host_.radioStopCurrent(); refreshNowPlaying(); }},
        {wxACCEL_CTRL | wxACCEL_ALT, WXK_PAGEDOWN, [this] { host_.radioCycle(1); refreshNowPlaying(); }},
        {wxACCEL_CTRL | wxACCEL_ALT, WXK_PAGEUP, [this] { host_.radioCycle(-1); refreshNowPlaying(); }},
        {wxACCEL_CTRL | wxACCEL_ALT, 'L', [this] { host_.radioGoLive(); refreshNowPlaying(); }},
        {wxACCEL_CTRL | wxACCEL_SHIFT, 'G', [this] { host_.radioShowTimeshift(); }},
        {wxACCEL_CTRL, 'R', [this] { host_.radioQuickRecord(); }},
        {wxACCEL_CTRL, 'F', [this] { selectTab(kBrowse, kSearch); }},
        {wxACCEL_CTRL, '1', [this] { selectTab(kMine); }},
        {wxACCEL_CTRL, '2', [this] { selectTab(kBrowse); }},
        {wxACCEL_CTRL, '3', [this] { selectTab(kRecord); }},
        {wxACCEL_CTRL, '4', [this] { selectTab(kHealth); }},
        {wxACCEL_CTRL, '5', [this] { selectTab(kSettings); }},
        {wxACCEL_CTRL, '6', [this] { selectTab(kAired); }},
        {wxACCEL_CTRL | wxACCEL_ALT, 'T', [this] { host_.radioShowSleepTimer(); }},
    };
    // المفضلة السريعة كما في البرنامج: Ctrl+Alt+1 إلى 9
    std::vector<Shortcut> all = shortcuts;
    for (int number = 1; number <= 9; ++number) {
        all.push_back({wxACCEL_CTRL | wxACCEL_ALT, '0' + number, [this, number] {
                           host_.radioPlayFavorite(number);
                           refreshNowPlaying();
                       }});
    }
    std::vector<wxAcceleratorEntry> entries;
    for (const auto& shortcut : all) {
        const int id = wxWindow::NewControlId();
        entries.emplace_back(shortcut.flags, shortcut.key, id);
        Bind(wxEVT_MENU, [action = shortcut.action](wxCommandEvent&) { action(); }, id);
    }
    SetAcceleratorTable(wxAcceleratorTable(static_cast<int>(entries.size()), entries.data()));
    nowTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        refreshNowPlaying();
        if (notebook_->GetSelection() == kRecord) {
            refreshActive();
        } else if (notebook_->GetSelection() == kAired) {
            refreshAired();
        }
    });
    nowTimer_.Start(kNowPlayingMs);
    selectTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (pendingSelect_ && FindFocus() == pendingSelect_->list) {
            play(*pendingSelect_);
        }
        pendingSelect_ = nullptr;
    });
    settleTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { showCountry(pendingCode_); });

    refreshNowPlaying();
    refreshFavorites();
    refreshRecent();
    if (!search.empty()) {
        searchText_->SetValue(wxU8(search));
    }
    selectTab(tab, browseMode);
    if (!search.empty()) {
        CallAfter([this] { this->search(); });
    }
}

RadioWindow::~RadioWindow() {
    *alive_ = false;
    settings_.save();  // كلمات التنبيه تُحفظ وأنت تكتب
    nowTimer_.Stop();
    selectTimer_.Stop();
    settleTimer_.Stop();
}

void RadioWindow::buildNowPlaying(wxWindow* parent, wxSizer* sizer) {
    // شريط «الآن يُذاع»: نص يقرؤه قارئ الشاشة، والاختصارات مرسومة للمبصر وحده
    nowLine_ = new wxStaticText(parent, wxID_ANY, wxEmptyString);
    nowLine_->SetFont(nowLine_->GetFont().Bold());
    sizer->Add(nowLine_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    shortcuts_ = new ShortcutStrip(parent);
    shortcuts_->setLines({wxU8(i18n_.t("radio_keys_1")), wxU8(i18n_.t("radio_keys_2")), wxU8(i18n_.t("radio_keys_3"))});
    sizer->Add(shortcuts_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 6);
}

void RadioWindow::bindList(StationList& list) {
    StationList* target = &list;
    list.list->Bind(wxEVT_LISTBOX_DCLICK, [this, target](wxCommandEvent&) { play(*target); });
    list.list->Bind(wxEVT_CONTEXT_MENU, [this, target](wxContextMenuEvent&) { showMenu(*target); });
    // التشغيل عند التحديد (إعدادات الراديو): بعد نصف ثانية من الوقوف على المحطة
    list.list->Bind(wxEVT_LISTBOX, [this, target](wxCommandEvent& event) {
        if (settings_.flag("radio_play_on_select", false)) {
            pendingSelect_ = target;
            selectTimer_.StartOnce(kPlayOnSelectMs);
        }
        event.Skip();
    });
}

wxPanel* RadioWindow::buildMine() {
    auto* page = new wxPanel(notebook_);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* groupRow = new wxBoxSizer(wxHORIZONTAL);
    groupRow->Add(new wxStaticText(page, wxID_ANY, t("radio_group_label")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    groupChoice_ = new wxChoice(page, wxID_ANY);
    groupChoice_->SetName(t("radio_group_label"));
    groupRow->Add(groupChoice_, 1, wxALIGN_CENTER_VERTICAL);
    sizer->Add(groupRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 10);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_favorites_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    favorites_.list = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 200), 0, nullptr, wxLB_SINGLE);
    favorites_.list->SetName(t("radio_favorites_label"));
    sizer->Add(favorites_.list, 2, wxEXPAND | wxALL, 10);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_mine_recent")), 0, wxLEFT | wxRIGHT, 10);
    recent_.list = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 130), 0, nullptr, wxLB_SINGLE);
    recent_.list->SetName(t("radio_mine_recent"));
    sizer->Add(recent_.list, 1, wxEXPAND | wxALL, 10);
    auto* hint = new wxStaticText(page, wxID_ANY, t("radio_mine_hint"));
    hint->Wrap(560);
    sizer->Add(hint, 0, wxALL, 10);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    auto* exportButton = new wxButton(page, wxID_ANY, t("radio_export_button"));
    auto* importButton = new wxButton(page, wxID_ANY, t("radio_import_button"));
    row->Add(exportButton, 0, wxRIGHT, 8);
    row->Add(importButton, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    page->SetSizer(sizer);
    bindList(favorites_);
    bindList(recent_);
    fillGroups(settings_.text("radio_favorite_group", ""));
    groupChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("radio_favorite_group", currentGroup());
        settings_.save();
        refreshFavorites(0);
    });
    // أوامر المجموعات من مفتاح القائمة على صندوقها أيضًا
    groupChoice_->Bind(wxEVT_CONTEXT_MENU, [this](wxContextMenuEvent&) {
        wxMenu menu;
        appendGroupCommands(menu, false);
        const int chosen = groupChoice_->GetPopupMenuSelectionFromUser(menu);
        runGroupCommand(chosen, nullptr);
        groupChoice_->SetFocus();
    });
    exportButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { exportStations(); });
    importButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { importStations(); });
    return page;
}

wxPanel* RadioWindow::buildAired() {
    auto* page = new wxPanel(notebook_);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_aired_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    airedList_ = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 240), 0, nullptr, wxLB_SINGLE);
    airedList_->SetName(t("radio_aired_label"));
    sizer->Add(airedList_, 1, wxEXPAND | wxALL, 10);
    clearAired_ = new wxButton(page, wxID_ANY, t("radio_aired_clear"));
    sizer->Add(clearAired_, 0, wxLEFT | wxRIGHT, 10);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_alert_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    alertText_ = new wxTextCtrl(page, wxID_ANY, wxU8(settings_.text("radio_alert_words", "")));
    alertText_->SetName(t("radio_alert_label"));
    sizer->Add(alertText_, 0, wxEXPAND | wxALL, 10);
    alertRecord_ = new wxCheckBox(page, wxID_ANY, t("radio_alert_record_label"));
    alertRecord_->SetValue(settings_.flag("radio_alert_record", false));
    sizer->Add(alertRecord_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    page->SetSizer(sizer);
    airedList_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { goToSelectedAired(); });
    clearAired_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (airedEntries_.empty()) {
            return;
        }
        if (wxMessageBox(wxU8(i18n_.t("radio_aired_clear_confirm")), wxU8(i18n_.t("radio_window_title")),
                         wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) == wxYES) {
            host_.radioClearAired();
            refreshAired(true);
        }
    });
    alertText_->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { settings_.setText("radio_alert_words", toU8(alertText_->GetValue())); });
    alertText_->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& event) {
        settings_.save();
        event.Skip();
    });
    alertRecord_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        settings_.setFlag("radio_alert_record", alertRecord_->GetValue());
        settings_.save();
    });
    return page;
}

wxPanel* RadioWindow::buildBrowse() {
    auto* page = new wxPanel(notebook_);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    // التصفح والبحث في تبويب واحد: قائمة «العرض» تختار بينهما
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    auto* caption = new wxStaticText(page, wxID_ANY, t("radio_browse_mode_label"));
    wxArrayString modes;
    modes.Add(t("radio_browse_directory"));
    modes.Add(t("radio_browse_search"));
    browseChoice_ = new wxChoice(page, wxID_ANY, wxDefaultPosition, wxDefaultSize, modes);
    browseChoice_->SetName(t("radio_browse_mode_label"));
    browseChoice_->SetSelection(0);
    row->Add(caption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    row->Add(browseChoice_, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(row, 0, wxALL, 10);
    browseBook_ = new wxSimplebook(page, wxID_ANY);
    browseBook_->AddPage(buildDirectory(browseBook_), t("radio_browse_directory"));
    browseBook_->AddPage(buildSearch(browseBook_), t("radio_browse_search"));
    sizer->Add(browseBook_, 1, wxEXPAND);
    page->SetSizer(sizer);
    browseChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        browseBook_->ChangeSelection(static_cast<size_t>(std::max(0, browseChoice_->GetSelection())));
        browseChoice_->SetFocus();
    });
    return page;
}

wxPanel* RadioWindow::buildDirectory(wxWindow* parent) {
    auto* page = new wxPanel(parent);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_category_label")), 0, wxLEFT | wxRIGHT, 10);
    wxArrayString categoryLabels;
    categoryLabels.Add(t("radio_category_all"));
    categoryIds_.push_back({});
    for (const auto& category : ump::radio_categories::categories()) {
        categoryIds_.push_back(category.id);
        categoryLabels.Add(wxU8(i18n_.t("radio_category_" + category.id)));
    }
    categoryChoice_ = new wxChoice(page, wxID_ANY, wxDefaultPosition, wxDefaultSize, categoryLabels);
    categoryChoice_->SetName(t("radio_category_label"));
    sizer->Add(categoryChoice_, 0, wxEXPAND | wxALL, 6);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_country_label")), 0, wxLEFT | wxRIGHT, 10);
    countryChoice_ = new wxChoice(page, wxID_ANY);
    countryChoice_->SetName(t("radio_country_label"));
    sizer->Add(countryChoice_, 0, wxEXPAND | wxALL, 6);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_kind_label")), 0, wxLEFT | wxRIGHT, 10);
    wxArrayString kindLabels;
    for (const auto& kind : ump::radio_categories::kinds()) {
        kindLabels.Add(wxU8(i18n_.t("radio_kind_" + kind)));
    }
    kindChoice_ = new wxChoice(page, wxID_ANY, wxDefaultPosition, wxDefaultSize, kindLabels);
    kindChoice_->SetName(t("radio_kind_label"));
    sizer->Add(kindChoice_, 0, wxEXPAND | wxALL, 6);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_filter_label")), 0, wxLEFT | wxRIGHT, 10);
    filterText_ = new wxTextCtrl(page, wxID_ANY);
    filterText_->SetName(t("radio_filter_label"));
    sizer->Add(filterText_, 0, wxEXPAND | wxALL, 6);
    directoryStatus_ = new wxStaticText(page, wxID_ANY, wxEmptyString);
    sizer->Add(directoryStatus_, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_stations_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    directory_.list = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 220), 0, nullptr, wxLB_SINGLE);
    directory_.list->SetName(t("radio_stations_label"));
    sizer->Add(directory_.list, 1, wxEXPAND | wxALL, 6);
    page->SetSizer(sizer);
    bindList(directory_);

    countryChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("radio_country", selectedCountry());
        settings_.save();
        showSelection();
    });
    categoryChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        const std::string category = selectedCategory();
        if (category.empty()) {
            settings_.setNull("radio_category");
        } else {
            settings_.setText("radio_category", category);
        }
        settings_.save();
        syncFilterControls();
        showSelection();
    });
    kindChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("radio_kind", selectedKind());
        settings_.save();
        fillStations(currentCode());
        host_.radioAnnounce(toU8(directory_.list->GetName()));
    });
    // التصفية وأنت تكتب، على الجهاز
    filterText_->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { applyFilter(); });

    const std::string country = settings_.text("radio_country", ump::RadioLibrary::kWorld);
    fillCountries(country.empty() ? ump::RadioLibrary::kWorld : country);
    const std::string category = settings_.text("radio_category", "");
    const auto categoryIt = std::find(categoryIds_.begin(), categoryIds_.end(), category);
    categoryChoice_->SetSelection(categoryIt == categoryIds_.end() ? 0
                                                                   : static_cast<int>(categoryIt - categoryIds_.begin()));
    const auto& kinds = ump::radio_categories::kinds();
    const auto kindIt = std::find(kinds.begin(), kinds.end(), settings_.text("radio_kind", "all"));
    kindChoice_->SetSelection(kindIt == kinds.end() ? 0 : static_cast<int>(kindIt - kinds.begin()));
    syncFilterControls();
    showCountry(currentCode());
    refreshCountryListInBackground();
    return page;
}

wxPanel* RadioWindow::buildSearch(wxWindow* parent) {
    auto* page = new wxPanel(parent);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_search_label")), 0, wxLEFT | wxRIGHT, 10);
    searchText_ = new wxTextCtrl(page, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    searchText_->SetName(t("radio_search_label"));
    sizer->Add(searchText_, 0, wxEXPAND | wxALL, 6);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_search_source_label")), 0, wxLEFT | wxRIGHT, 10);
    wxArrayString sourceLabels;
    sourceLabels.Add(t("radio_search_all_sources"));
    sourceIds_.push_back({});
    const auto chosen = settings_.textList("radio_sources");
    for (const auto& source : ump::radio_sources::sources()) {
        if (!settings_.hasList("radio_sources") || chosen.empty() ||
            std::find(chosen.begin(), chosen.end(), source) != chosen.end()) {
            sourceIds_.push_back(source);
            sourceLabels.Add(wxU8(ump::radio_sources::sourceName(source)));
        }
    }
    if (sourceIds_.size() == 1) {
        for (const auto& source : ump::radio_sources::sources()) {
            sourceIds_.push_back(source);
            sourceLabels.Add(wxU8(ump::radio_sources::sourceName(source)));
        }
    }
    sourceChoice_ = new wxChoice(page, wxID_ANY, wxDefaultPosition, wxDefaultSize, sourceLabels);
    sourceChoice_->SetSelection(0);
    sourceChoice_->SetName(t("radio_search_source_label"));
    sizer->Add(sourceChoice_, 0, wxEXPAND | wxALL, 6);
    searchButton_ = new wxButton(page, wxID_ANY, t("tracker_btn_search"));
    sizer->Add(searchButton_, 0, wxLEFT | wxRIGHT, 10);
    searchStatus_ = new wxStaticText(page, wxID_ANY, wxEmptyString);
    sizer->Add(searchStatus_, 0, wxEXPAND | wxALL, 6);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("tracker_results_label")), 0, wxLEFT | wxRIGHT, 10);
    results_.list = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 220), 0, nullptr, wxLB_SINGLE);
    results_.list->SetName(t("tracker_results_label"));
    sizer->Add(results_.list, 1, wxEXPAND | wxALL, 6);
    page->SetSizer(sizer);
    bindList(results_);
    searchText_->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { search(); });
    searchButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { search(); });
    return page;
}

wxPanel* RadioWindow::buildRecord() {
    auto* page = new wxPanel(notebook_);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    recordButton_ = new wxButton(page, wxID_ANY, t("radio_rec_start"));
    savePastButton_ = new wxButton(page, wxID_ANY, t("radio_rec_save_past"));
    row->Add(recordButton_, 0, wxRIGHT, 8);
    row->Add(savePastButton_, 0);
    sizer->Add(row, 0, wxALL, 10);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_rec_active_label")), 0, wxLEFT | wxRIGHT, 10);
    activeList_ = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 70), 0, nullptr, wxLB_SINGLE);
    activeList_->SetName(t("radio_rec_active_label"));
    sizer->Add(activeList_, 0, wxEXPAND | wxALL, 6);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("schedule_list_label")), 0, wxLEFT | wxRIGHT, 10);
    schedulesList_ = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 90), 0, nullptr, wxLB_SINGLE);
    schedulesList_->SetName(t("schedule_list_label"));
    sizer->Add(schedulesList_, 0, wxEXPAND | wxALL, 6);
    row = new wxBoxSizer(wxHORIZONTAL);
    addScheduleButton_ = new wxButton(page, wxID_ANY, t("schedule_btn_add"));
    removeScheduleButton_ = new wxButton(page, wxID_ANY, t("schedule_btn_remove"));
    row->Add(addScheduleButton_, 0, wxRIGHT, 8);
    row->Add(removeScheduleButton_, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);
    sizer->Add(new wxStaticText(page, wxID_ANY, t("radio_rec_saved_label")), 0, wxLEFT | wxRIGHT | wxTOP, 10);
    savedList_ = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(560, 140), 0, nullptr, wxLB_SINGLE);
    savedList_->SetName(t("radio_rec_saved_label"));
    sizer->Add(savedList_, 1, wxEXPAND | wxALL, 6);
    auto* openFolder = new wxButton(page, wxID_ANY, t("radio_rec_open_folder"));
    sizer->Add(openFolder, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
    page->SetSizer(sizer);

    recordButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        host_.radioToggleRecording();
        refreshRecord();
    });
    savePastButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { host_.radioSavePast(); });
    addScheduleButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (host_.radioAddSchedule(this)) {
            refreshSchedules(0);
            schedulesList_->SetFocus();
        } else {
            addScheduleButton_->SetFocus();
        }
    });
    removeScheduleButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { removeSelectedSchedule(); });
    savedList_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { playSelectedSaved(); });
    activeList_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { stopSelectedRecording(); });
    openFolder->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const fs::path folder = host_.radioRecordingsDir();
        std::error_code error;
        fs::create_directories(folder, error);
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    });
    return page;
}

void RadioWindow::selectTab(int tab, int browseMode) {
    tab = std::clamp(tab, 0, static_cast<int>(notebook_->GetPageCount()) - 1);
    notebook_->SetSelection(static_cast<size_t>(tab));
    if (tab == kBrowse && browseMode >= 0) {
        browseChoice_->SetSelection(browseMode);
        browseBook_->ChangeSelection(static_cast<size_t>(browseMode));
    }
    if (tab == kRecord) {
        refreshRecord();
    }
    focusTab();
}

void RadioWindow::focusTab() {
    // أول ما يفيد في التبويب
    CallAfter([this] {
        switch (notebook_->GetSelection()) {
            case kMine:
                (favorites_.stations.empty() && !recent_.stations.empty() ? recent_.list : favorites_.list)->SetFocus();
                break;
            case kBrowse:
                if (browseBook_->GetSelection() == kSearch) {
                    searchText_->SetFocus();
                } else {
                    (countryChoice_->IsEnabled() ? countryChoice_ : categoryChoice_)->SetFocus();
                }
                break;
            case kRecord:
                recordButton_->SetFocus();
                break;
            case kHealth:
                tracker_->focusFirst();
                break;
            case kAired:
                (airedEntries_.empty() ? static_cast<wxWindow*>(alertText_) : airedList_)->SetFocus();
                break;
            default:
                radioSettings_->focusFirst();
                break;
        }
    });
}

// ===================================================================== الآن يُذاع

void RadioWindow::refreshNowPlaying() {
    const auto now = host_.radioNowPlaying();
    std::string line;
    if (now.url.empty()) {
        line = i18n_.t("radio_now_none");
    } else {
        line = i18n_.format("radio_now_station", {{"station", now.station}});
        const bool meaningful = std::any_of(now.title.begin(), now.title.end(), [](unsigned char c) {
            return c >= 0x80 || std::isalnum(c);
        });
        if (meaningful) {
            line += i18n_.format("radio_now_title", {{"title", now.title}});
        }
        if (now.behind >= 1) {
            line += i18n_.format("radio_now_behind", {{"time", behindClock(now.behind)}});
        }
        if (now.recording) {
            line += i18n_.t("radio_now_recording");
        }
    }
    if (toU8(nowLine_->GetLabel()) != line) {
        nowLine_->SetLabel(wxU8(line));
        nowLine_->Wrap(std::max(300, GetClientSize().x - 30));
        Layout();
    }
    if (recordButton_) {
        const wxString wanted = wxU8(i18n_.t(now.recording ? "radio_rec_stop" : "radio_rec_start"));
        if (recordButton_->GetLabel() != wanted) {
            recordButton_->SetLabel(wanted);
        }
        recordButton_->Enable(!now.url.empty());
        savePastButton_->Enable(!now.url.empty());
    }
}

// ===================================================================== محطاتي

void RadioWindow::refreshFavorites(int select) {
    const int previous = favorites_.list->GetSelection();
    const std::string group = currentGroup();
    favorites_.stations = library_.favoritesIn(group);
    wxArrayString labels;
    for (const auto& station : favorites_.stations) {
        std::string text = label(favorites_, station);
        // في «كل المفضلة» تُذكر مجموعة المحطة
        const std::string own = group.empty() ? library_.favoriteGroup(station.uuid) : std::string();
        if (!own.empty()) {
            text = i18n_.format("radio_in_group", {{"station", text}, {"group", own}});
        }
        labels.Add(wxU8(text));
    }
    favorites_.list->Set(labels);
    const std::string title = group.empty() ? i18n_.t("radio_favorites_label")
                                            : i18n_.format("radio_favorites_group_label", {{"group", group}});
    favorites_.list->SetName(wxU8(title + " " +
                                  i18n_.countPhrase("count_stations", static_cast<long long>(favorites_.stations.size()))));
    if (!favorites_.stations.empty()) {
        const int index = select >= 0 ? select : std::max(0, previous);
        favorites_.list->SetSelection(std::clamp(index, 0, static_cast<int>(favorites_.stations.size()) - 1));
    }
}

std::string RadioWindow::currentGroup() const {
    const int index = groupChoice_ ? groupChoice_->GetSelection() : 0;
    return index > 0 && index < static_cast<int>(groupNames_.size()) ? groupNames_[static_cast<std::size_t>(index)]
                                                                     : std::string();
}

void RadioWindow::fillGroups(const std::string& select) {
    groupNames_ = {std::string()};
    wxArrayString labels;
    labels.Add(wxU8(i18n_.t("radio_group_all")));
    for (const auto& name : library_.favoriteGroups()) {
        groupNames_.push_back(name);
        labels.Add(wxU8(name));
    }
    groupChoice_->Set(labels);
    const auto found = std::find(groupNames_.begin(), groupNames_.end(), select);
    groupChoice_->SetSelection(found == groupNames_.end() ? 0 : static_cast<int>(found - groupNames_.begin()));
}

void RadioWindow::appendGroupCommands(wxMenu& menu, bool forStation) {
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    if (forStation) {
        // «نقل إلى مجموعة»: المجموعات، وبلا مجموعة، ومجموعة جديدة
        const auto* station = selected(favorites_);
        const std::string own = station ? library_.favoriteGroup(station->uuid) : std::string();
        auto* sub = new wxMenu();
        const auto names = library_.favoriteGroups();
        for (std::size_t i = 0; i < names.size() && kMenuGroupFirst + static_cast<int>(i) <= kMenuGroupLast; ++i) {
            sub->AppendRadioItem(kMenuGroupFirst + static_cast<int>(i), wxU8(names[i]))->Check(names[i] == own);
        }
        sub->AppendRadioItem(kMenuGroupNone, t("radio_group_none"))->Check(own.empty());
        sub->AppendSeparator();
        sub->Append(kMenuGroupNew, t("radio_group_new"));
        menu.AppendSubMenu(sub, t("radio_menu_move_to_group"));
    } else {
        menu.Append(kMenuGroupNew, t("radio_group_new"));
    }
    if (!currentGroup().empty()) {
        menu.Append(kMenuGroupRename, t("radio_group_rename"));
        menu.Append(kMenuGroupDelete, t("radio_group_delete"));
    }
}

bool RadioWindow::runGroupCommand(int id, StationList* list) {
    if (id == kMenuGroupNew) {
        newGroup(list);
    } else if (id == kMenuGroupRename) {
        renameGroup();
    } else if (id == kMenuGroupDelete) {
        deleteGroup();
    } else if (list && (id == kMenuGroupNone || (id >= kMenuGroupFirst && id <= kMenuGroupLast))) {
        const auto* station = selected(*list);
        if (!station) {
            return true;
        }
        const auto copy = *station;
        const auto names = library_.favoriteGroups();
        const std::size_t index = static_cast<std::size_t>(id - kMenuGroupFirst);
        const std::string group = id == kMenuGroupNone || index >= names.size() ? std::string() : names[index];
        library_.setFavoriteGroup(copy.uuid, group);
        library_.save();
        refreshFavorites(list->list->GetSelection());
        say(group.empty() ? i18n_.format("radio_group_left", {{"name", copy.name}})
                          : i18n_.format("radio_group_moved", {{"name", copy.name}, {"group", group}}));
    } else {
        return false;
    }
    return true;
}

void RadioWindow::newGroup(StationList* list) {
    wxTextEntryDialog dialog(this, wxU8(i18n_.t("radio_group_new_prompt")), wxU8(i18n_.t("radio_group_new_title")));
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    const std::string name = ump::arabic::join(ump::arabic::split(toU8(dialog.GetValue())));
    if (name.empty()) {
        return;
    }
    library_.addFavoriteGroup(name);
    // من قائمة محطة: تنتقل المحطة إليها
    std::string moved;
    if (list) {
        if (const auto* station = selected(*list)) {
            library_.setFavoriteGroup(station->uuid, name);
            moved = station->name;
        }
    }
    library_.save();
    fillGroups(currentGroup());
    refreshFavorites();
    say(moved.empty() ? i18n_.format("radio_group_created", {{"group", name}})
                      : i18n_.format("radio_group_moved", {{"name", moved}, {"group", name}}));
}

void RadioWindow::renameGroup() {
    const std::string group = currentGroup();
    if (group.empty()) {
        return;
    }
    wxTextEntryDialog dialog(this, wxU8(i18n_.t("radio_group_new_prompt")), wxU8(i18n_.t("radio_group_rename")), wxU8(group));
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    const std::string name = ump::arabic::join(ump::arabic::split(toU8(dialog.GetValue())));
    if (!library_.renameFavoriteGroup(group, name)) {
        return;
    }
    library_.save();
    settings_.setText("radio_favorite_group", name);
    settings_.save();
    fillGroups(name);
    refreshFavorites();
    say(i18n_.format("radio_group_renamed", {{"group", name}}));
}

void RadioWindow::deleteGroup() {
    const std::string group = currentGroup();
    if (group.empty()) {
        return;
    }
    if (wxMessageBox(wxU8(i18n_.format("radio_group_delete_confirm", {{"group", group}})), wxU8(i18n_.t("radio_window_title")),
                     wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) {
        return;
    }
    library_.removeFavoriteGroup(group);
    library_.save();
    settings_.setText("radio_favorite_group", "");
    settings_.save();
    fillGroups("");
    refreshFavorites(0);
    say(i18n_.format("radio_group_deleted", {{"group", group}}));
}

void RadioWindow::exportStations() {
    wxFileDialog dialog(this, wxU8(i18n_.t("radio_export_title")), wxEmptyString, "omnya-radio.json",
                        wxU8(i18n_.t("radio_export_filter")) + "|*.json", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    nlohmann::ordered_json data = nlohmann::ordered_json::object();
    data["omnya_radio"] = 1;
    data["library"] = library_.exportData();
    data["schedules"] = host_.radioExportSchedules();
    data["alert_words"] = settings_.text("radio_alert_words", "");
    std::ofstream out(ump::paths::pathFromUtf8(toU8(dialog.GetPath())), std::ios::binary | std::ios::trunc);
    out << data.dump(1, '\t', false, nlohmann::ordered_json::error_handler_t::replace);
    if (!out) {
        say(i18n_.t("radio_export_failed"));
        return;
    }
    say(i18n_.format("radio_exported", {{"stations", i18n_.countPhrase("count_stations", static_cast<long long>(library_.size()))},
                                        {"favorites", std::to_string(library_.favorites().size())}}));
}

void RadioWindow::importStations() {
    wxFileDialog dialog(this, wxU8(i18n_.t("radio_import_title")), wxEmptyString, wxEmptyString,
                        wxU8(i18n_.t("radio_export_filter")) + "|*.json", wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    nlohmann::ordered_json data;
    try {
        std::ifstream in(ump::paths::pathFromUtf8(toU8(dialog.GetPath())), std::ios::binary);
        data = nlohmann::ordered_json::parse(in);
    } catch (const std::exception&) {
        data = nullptr;
    }
    if (!data.is_object() || !data.contains("library") || !data["library"].is_object()) {
        say(i18n_.t("radio_import_failed"));
        wxMessageBox(wxU8(i18n_.t("radio_import_failed")), wxU8(i18n_.t("radio_window_title")), wxICON_WARNING, this);
        return;
    }
    const auto [stations, favorites] = library_.importData(data["library"]);
    library_.save();
    const std::size_t schedules = data.contains("schedules") ? host_.radioImportSchedules(data["schedules"]) : 0;
    if (settings_.text("radio_alert_words", "").empty() && data.contains("alert_words") && data["alert_words"].is_string()) {
        settings_.setText("radio_alert_words", data["alert_words"].get<std::string>());
        settings_.save();
        alertText_->ChangeValue(wxU8(data["alert_words"].get<std::string>()));
    }
    fillGroups(currentGroup());
    refreshAllLists();
    say(i18n_.format("radio_imported", {{"stations", std::to_string(stations)},
                                        {"favorites", std::to_string(favorites)},
                                        {"schedules", std::to_string(schedules)}}));
}

void RadioWindow::refreshAired(bool force) {
    auto entries = host_.radioAired();
    const bool same = entries.size() == airedEntries_.size() &&
                      (entries.empty() || entries.front().label == airedEntries_.front().label);
    if (same && !force) {
        return;
    }
    // الجديد يُضاف في الأعلى: يبقى التحديد على ما وقف عليه المستخدم
    const int previous = airedList_->GetSelection();
    const std::size_t added = entries.size() >= airedEntries_.size() ? entries.size() - airedEntries_.size() : 0;
    airedEntries_ = std::move(entries);
    wxArrayString labels;
    for (const auto& entry : airedEntries_) {
        labels.Add(wxU8(entry.label));
    }
    airedList_->Set(labels);
    airedList_->SetName(wxU8(i18n_.t("radio_aired_label") + " " +
                             i18n_.countPhrase("count_items", static_cast<long long>(airedEntries_.size()))));
    if (!airedEntries_.empty()) {
        const int index = previous < 0 || force ? 0 : previous + static_cast<int>(added);
        airedList_->SetSelection(std::clamp(index, 0, static_cast<int>(airedEntries_.size()) - 1));
    }
    clearAired_->Enable(!airedEntries_.empty());
}

void RadioWindow::goToSelectedAired() {
    const int index = airedList_->GetSelection();
    if (index >= 0 && index < static_cast<int>(airedEntries_.size())) {
        host_.radioGoToAired(airedEntries_[static_cast<std::size_t>(index)]);
        refreshNowPlaying();
    }
}

void RadioWindow::copySelectedAired() {
    const int index = airedList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(airedEntries_.size())) {
        return;
    }
    const std::string title = airedEntries_[static_cast<std::size_t>(index)].title;
    if (wxTheClipboard->Open()) {
        wxTheClipboard->SetData(new wxTextDataObject(wxU8(title)));
        wxTheClipboard->Close();
        say(i18n_.format("radio_aired_copied", {{"title", title}}));
    }
}

void RadioWindow::refreshRecent() {
    recent_.stations = host_.radioRecent();
    wxArrayString labels;
    for (const auto& station : recent_.stations) {
        labels.Add(wxU8(label(recent_, station)));
    }
    recent_.list->Set(labels);
    if (!recent_.stations.empty()) {
        recent_.list->SetSelection(0);
    }
}

// ===================================================================== الدليل

void RadioWindow::fillCountries(const std::string& select) {
    const auto [countries, when] = library_.countries();
    std::map<std::string, std::pair<std::string, long long>> entries;
    for (const auto& [code, name, count] : countries) {
        entries.emplace(code, std::make_pair(name, count));
    }
    for (const auto& [code, name] : library_.libraryCountries()) {
        entries.emplace(code, std::make_pair(name, 0LL));
    }
    std::vector<std::tuple<std::string, std::string, std::string>> items;
    for (const auto& [code, entry] : entries) {
        std::string text = ump::countryName(code, i18n_.language(), entry.first);
        if (entry.second) {
            text = i18n_.format("radio_country_item", {{"country", text}, {"count", std::to_string(entry.second)}});
        }
        items.emplace_back(ump::arabic::foldCase(text), code, text);
    }
    std::sort(items.begin(), items.end());
    countryCodes_.clear();
    wxArrayString labels;
    countryCodes_.push_back(ump::RadioLibrary::kWorld);
    labels.Add(wxU8(i18n_.t("radio_all_countries")));
    for (const auto& source : ump::radio_sources::collections()) {
        countryCodes_.push_back(ump::radio_sources::collectionKey(source));
        labels.Add(wxU8(i18n_.t("radio_collection_" + source)));
    }
    for (const auto& [key, code, text] : items) {
        countryCodes_.push_back(code);
        labels.Add(wxU8(text));
    }
    countryChoice_->Set(labels);
    const auto found = std::find(countryCodes_.begin(), countryCodes_.end(), select);
    countryChoice_->SetSelection(found == countryCodes_.end() ? 0 : static_cast<int>(found - countryCodes_.begin()));
}

std::string RadioWindow::selectedCountry() const {
    const int index = countryChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(countryCodes_.size()) ? countryCodes_[static_cast<std::size_t>(index)]
                                                                       : ump::RadioLibrary::kWorld;
}

std::string RadioWindow::selectedCategory() const {
    const int index = categoryChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(categoryIds_.size()) ? categoryIds_[static_cast<std::size_t>(index)]
                                                                      : std::string();
}

std::string RadioWindow::selectedKind() const {
    const auto& kinds = ump::radio_categories::kinds();
    const int index = kindChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(kinds.size()) ? kinds[static_cast<std::size_t>(index)] : "all";
}

// المجال والبلد معًا: مع بلد بعينه تُحمَّل محطات البلد ويُصفّى المجال منها على
// الجهاز، ومع «كل البلاد» يُطلب المجال من الدليل كله.
std::string RadioWindow::currentCode() const {
    const std::string category = selectedCategory();
    const std::string country = selectedCountry();
    if (!category.empty() && country == ump::RadioLibrary::kWorld) {
        return ump::radio_categories::categoryKey(category);
    }
    return country;
}

void RadioWindow::syncFilterControls() {
    countryChoice_->Enable(true);
    kindChoice_->Enable(true);
}

void RadioWindow::refreshCountryListInBackground() {
    if (nowSeconds() - library_.countries().second < kCountriesMaxAge) {
        return;
    }
    inBackground<std::vector<ump::RadioCountry>>(
        alive_,
        [] {
            try {
                return ump::radio_sources::countries();
            } catch (const std::exception&) {
                return std::vector<ump::RadioCountry>();
            }
        },
        [this](const std::vector<ump::RadioCountry>& countries) {
            if (countries.empty()) {
                return;
            }
            library_.setCountries(countries, nowSeconds());
            library_.save();
            fillCountries(selectedCountry());
        });
}

void RadioWindow::showSelection() {
    const std::string code = currentCode();
    if (library_.isLoaded(code)) {
        showCountry(code);
        return;
    }
    pendingCode_ = code;
    settleTimer_.StartOnce(kCountrySettleMs);
}

void RadioWindow::showCountry(const std::string& code) {
    if (code != currentCode()) {
        return;
    }
    const int token = ++loadToken_;
    fillStations(code);
    if (library_.isLoaded(code)) {
        return;
    }
    directoryStatus_->SetLabel(wxU8(i18n_.format("radio_loading", {{"country", countryTitle(code)}})));
    using Loaded = std::pair<bool, std::vector<ump::RadioStation>>;
    inBackground<Loaded>(
        alive_,
        [code] {
            try {
                return Loaded{false, code == ump::RadioLibrary::kWorld ? ump::radio_sources::worldTop()
                                                                      : ump::radio_sources::byCountry(code)};
            } catch (const std::exception&) {
                return Loaded{true, {}};
            }
        },
        [this, token, code](const Loaded& loaded) { applyLoaded(token, code, loaded.first, loaded.second); });
}

void RadioWindow::applyLoaded(int token, const std::string& code, bool failed,
                              const std::vector<ump::RadioStation>& stations) {
    if (failed) {
        if (token == loadToken_) {
            directoryStatus_->SetLabel(wxU8(i18n_.t("radio_load_error")));
            host_.radioAnnounce(i18n_.t("radio_load_error"));
        }
        return;
    }
    library_.add(stations);
    library_.markLoaded(code, nowSeconds());
    library_.save();
    if (token != loadToken_) {
        return;
    }
    fillStations(code);
    directoryStatus_->SetLabel(wxEmptyString);
    host_.radioAnnounce(i18n_.format(
        "radio_loaded", {{"country", countryTitle(code)},
                         {"stations", i18n_.countPhrase("count_stations", static_cast<long long>(directory_.stations.size()))}}));
}

std::string RadioWindow::countryTitle(const std::string& code) const {
    if (code == ump::RadioLibrary::kWorld) {
        return i18n_.t("radio_all_countries");
    }
    if (const auto* category = ump::radio_categories::keyCategory(code)) {
        return i18n_.t("radio_category_" + category->id);
    }
    const auto found = std::find(countryCodes_.begin(), countryCodes_.end(), code);
    return found == countryCodes_.end()
               ? code
               : toU8(countryChoice_->GetString(static_cast<unsigned int>(found - countryCodes_.begin())));
}

void RadioWindow::fillStations(const std::string& code, const std::string& selectUuid) {
    const auto* previous = selected(directory_);
    const std::string wanted = !selectUuid.empty() ? selectUuid : (previous ? previous->uuid : std::string());
    auto stations = library_.stations(code);
    const std::string categoryId = selectedCategory();
    if (!categoryId.empty() && !ump::radio_categories::keyCategory(code)) {
        const auto* category = ump::radio_categories::keyCategory(ump::radio_categories::categoryKey(categoryId));
        if (category) {
            stations.erase(std::remove_if(stations.begin(), stations.end(),
                                          [&](const auto& s) { return !ump::radio_categories::inCategory(s, *category); }),
                           stations.end());
        }
    }
    const std::string kind = selectedKind();
    if (kind != "all") {
        stations.erase(std::remove_if(stations.begin(), stations.end(),
                                      [&](const auto& s) { return !ump::radio_categories::ofKind(s, kind); }),
                       stations.end());
    }
    // الإذاعات التقليدية أولًا، ثم بقية المحطات، ثم محطات القرّاء والقنوات
    // الشخصية، وكلٌّ بترتيبه. قبل الدمج، لتأخذ المحطة المدموجة مكان أعلى نسخها.
    std::stable_sort(stations.begin(), stations.end(), [](const auto& a, const auto& b) {
        return ump::radio_categories::listingTier(a) < ump::radio_categories::listingTier(b);
    });
    if (settings_.flag("radio_merge_copies", true)) {
        std::set<std::string> keep;
        for (const auto& favorite : library_.favorites()) {
            keep.insert(favorite.uuid);
        }
        const std::string playing = host_.radioLiveUrl();
        for (const auto& station : stations) {
            if (!playing.empty() && station.url == playing) {
                keep.insert(station.uuid);
            }
        }
        allStations_ = ump::radio_links::collapse(stations, keep, settings_.text("radio_link_preference", "stable"));
    } else {
        allStations_ = std::move(stations);
    }
    applyFilter(wanted);
}

void RadioWindow::applyFilter(const std::string& selectUuid) {
    // كل كلمات خانة التصفية في اسم المحطة أو بلدها
    const auto words = ump::arabic::split(ump::arabic::foldCase(toU8(filterText_->GetValue())));
    const auto* previous = selected(directory_);
    const std::string wanted = !selectUuid.empty() ? selectUuid : (previous ? previous->uuid : std::string());
    directory_.stations.clear();
    for (const auto& station : allStations_) {
        const std::string haystack = ump::arabic::foldCase(station.name + " " + station.country + " " + station.tags);
        const bool match = std::all_of(words.begin(), words.end(),
                                       [&](const std::string& word) { return haystack.find(word) != std::string::npos; });
        if (match) {
            directory_.stations.push_back(station);
        }
    }
    wxArrayString labels;
    for (const auto& station : directory_.stations) {
        labels.Add(wxU8(label(directory_, station)));
    }
    directory_.list->Set(labels);
    directory_.list->SetName(wxU8(i18n_.t("radio_stations_label") + " " +
                                  i18n_.countPhrase("count_stations", static_cast<long long>(directory_.stations.size()))));
    if (!directory_.stations.empty()) {
        int index = 0;
        for (std::size_t i = 0; i < directory_.stations.size(); ++i) {
            if (!wanted.empty() && directory_.stations[i].uuid == wanted) {
                index = static_cast<int>(i);
                break;
            }
        }
        directory_.list->SetSelection(index);
    }
}

// ===================================================================== البحث

std::vector<std::string> RadioWindow::selectedSources() const {
    const int index = std::max(0, sourceChoice_->GetSelection());
    if (index > 0 && index < static_cast<int>(sourceIds_.size())) {
        return {sourceIds_[static_cast<std::size_t>(index)]};
    }
    return {sourceIds_.begin() + 1, sourceIds_.end()};
}

void RadioWindow::search() {
    const std::string text = ump::arabic::join(ump::arabic::split(toU8(searchText_->GetValue())));
    if (text.empty()) {
        searchText_->SetFocus();
        return;
    }
    const int token = ++searchToken_;
    const auto sources = selectedSources();
    const auto mine = library_.stations();
    searchButton_->Disable();
    searchStatus_->SetLabel(wxU8(i18n_.t("radio_searching")));
    host_.radioAnnounce(i18n_.t("radio_searching"));
    struct Outcome {
        bool failed = false;
        ump::radio_sources::SearchResult result;
    };
    inBackground<Outcome>(
        alive_,
        [text, sources, mine] {
            Outcome outcome;
            try {
                outcome.result = ump::radio_sources::searchAll(text, sources, mine);
            } catch (const std::exception&) {
                outcome.failed = true;
            }
            return outcome;
        },
        [this, token](const Outcome& outcome) {
            showResults(token, outcome.failed, outcome.result.stations, outcome.result.failed);
        });
}

void RadioWindow::showResults(int token, bool failed, const std::vector<ump::RadioStation>& stations,
                              const std::vector<std::string>& failedSources) {
    if (token != searchToken_) {
        return;
    }
    searchButton_->Enable();
    if (failed) {
        say(i18n_.t("radio_load_error"));
        searchText_->SetFocus();
        return;
    }
    results_.stations = stations;
    // كالدليل: التقليدية، ثم البقية، ثم محطات القرّاء، مع بقاء ترتيب المطابقة داخل كلٍّ
    std::stable_sort(results_.stations.begin(), results_.stations.end(), [](const auto& a, const auto& b) {
        return ump::radio_categories::listingTier(a) < ump::radio_categories::listingTier(b);
    });
    wxArrayString labels;
    for (const auto& station : results_.stations) {
        labels.Add(wxU8(label(results_, station)));
    }
    results_.list->Set(labels);
    std::string missing;
    if (!failedSources.empty()) {
        std::vector<std::string> names;
        for (const auto& source : failedSources) {
            names.push_back(ump::radio_sources::sourceName(source));
        }
        missing = " " + i18n_.format("radio_search_failed_sources",
                                     {{"sources", ump::arabic::join(names, i18n_.t("list_separator"))}});
    }
    if (results_.stations.empty()) {
        results_.list->SetName(wxU8(i18n_.t("tracker_results_label")));
        say(i18n_.t("radio_no_results") + missing);
        searchText_->SetFocus();
        return;
    }
    const std::string found = i18n_.format(
        "radio_found", {{"stations", i18n_.countPhrase("count_stations", static_cast<long long>(results_.stations.size()))}});
    results_.list->SetName(wxU8(i18n_.t("tracker_results_label") + " " + found));
    results_.list->SetSelection(0);
    say(found + missing);
    results_.list->SetFocus();
}

std::string RadioWindow::label(const StationList& list, const ump::RadioStation& station) const {
    if (list.kind == ListKind::Search) {
        const std::string source = station.source == ump::radio_sources::kManual ? i18n_.t("radio_source_manual")
                                                                                 : ump::radio_sources::sourceName(station.source);
        std::string text = i18n_.format("radio_search_result", {{"station", stationLabel(i18n_, station)}, {"source", source}});
        if (library_.get(station.uuid)) {
            text = i18n_.format("tracker_already_mine", {{"station", text}});
        }
        return text;
    }
    const bool showCountry = list.kind != ListKind::Directory || currentCode() == ump::RadioLibrary::kWorld ||
                             ump::radio_categories::keyCategory(currentCode()) != nullptr;
    std::string text = stationLabel(i18n_, station, showCountry);
    if (list.kind != ListKind::Favorites && !station.uuid.empty() && library_.isFavorite(station.uuid)) {
        text = i18n_.format("radio_in_favorites", {{"station", text}});
    }
    return text;
}

// ===================================================================== التسجيل

void RadioWindow::refreshRecord() {
    refreshNowPlaying();
    refreshActive();
    refreshSchedules(std::max(0, schedulesList_->GetSelection()));
    refreshSaved(std::max(0, savedList_->GetSelection()));
}

void RadioWindow::refreshActive() {
    const auto active = host_.radioActiveRecordings();
    std::vector<std::string> urls;
    wxArrayString labels;
    for (const auto& [url, text] : active) {
        urls.push_back(url);
        labels.Add(wxU8(text));
    }
    if (labels.empty()) {
        labels.Add(wxU8(i18n_.t("radio_rec_none_active")));
    }
    // لا تُعاد القائمة والمستخدم عليها إلا لو تغيّر ما فيها
    bool same = static_cast<int>(activeList_->GetCount()) == static_cast<int>(labels.GetCount());
    for (unsigned i = 0; same && i < labels.GetCount(); ++i) {
        same = activeList_->GetString(i) == labels[i];
    }
    activeUrls_ = urls;
    if (!same) {
        const int selection = activeList_->GetSelection();
        activeList_->Set(labels);
        activeList_->SetSelection(std::clamp(selection, 0, static_cast<int>(labels.GetCount()) - 1));
    }
}

void RadioWindow::refreshSchedules(int select) {
    const auto items = host_.radioScheduleList();
    scheduleIds_.clear();
    wxArrayString labels;
    for (const auto& [id, text] : items) {
        scheduleIds_.push_back(id);
        labels.Add(wxU8(text));
    }
    schedulesList_->Set(labels);
    schedulesList_->SetName(wxU8(i18n_.t("schedule_list_label") + " " +
                                 i18n_.countPhrase("count_schedules", static_cast<long long>(items.size()))));
    if (!items.empty()) {
        schedulesList_->SetSelection(std::clamp(select, 0, static_cast<int>(items.size()) - 1));
    }
    removeScheduleButton_->Enable(!items.empty());
}

void RadioWindow::refreshSaved(int select) {
    // تسجيلات الراديو المحفوظة، الأحدث أولًا (ومجلدات المحطات داخله)
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    std::error_code error;
    const fs::path folder = host_.radioRecordingsDir();
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end;
         !error && it != end; it.increment(error)) {
        if (!it->is_regular_file(error)) {
            continue;
        }
        const std::wstring name = it->path().filename().wstring();
        if (!name.empty() && name[0] == L'.') {
            continue;  // ملف مؤقت لتسجيل لم يكتمل
        }
        files.emplace_back(it->last_write_time(error), it->path());
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (files.size() > kMaxSaved) {
        files.resize(kMaxSaved);
    }
    savedFiles_.clear();
    wxArrayString labels;
    for (const auto& [when, path] : files) {
        savedFiles_.push_back(ump::paths::pathToUtf8(path));
        labels.Add(wxU8(ump::paths::pathToUtf8(path.filename())));
    }
    savedList_->Set(labels);
    savedList_->SetName(wxU8(i18n_.t("radio_rec_saved_label") + " " +
                             i18n_.countPhrase("count_files", static_cast<long long>(savedFiles_.size()))));
    if (!savedFiles_.empty()) {
        savedList_->SetSelection(std::clamp(select, 0, static_cast<int>(savedFiles_.size()) - 1));
    }
}

void RadioWindow::removeSelectedSchedule() {
    const int index = schedulesList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(scheduleIds_.size())) {
        return;
    }
    host_.radioRemoveSchedule(scheduleIds_[static_cast<std::size_t>(index)]);
    refreshSchedules(index);
    if (scheduleIds_.empty()) {
        addScheduleButton_->SetFocus();
    }
}

void RadioWindow::stopSelectedRecording() {
    const int index = activeList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(activeUrls_.size())) {
        return;
    }
    host_.radioStopRecording(activeUrls_[static_cast<std::size_t>(index)]);
    refreshActive();
    refreshSaved(0);
}

void RadioWindow::playSelectedSaved() {
    const int index = savedList_->GetSelection();
    if (index >= 0 && index < static_cast<int>(savedFiles_.size())) {
        host_.radioPlayFile(savedFiles_[static_cast<std::size_t>(index)]);
    }
}

void RadioWindow::deleteSelectedSaved() {
    // إلى سلة المحذوفات بعد التأكيد، فيمكن استرجاعه
    const int index = savedList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(savedFiles_.size())) {
        return;
    }
    const std::string path = savedFiles_[static_cast<std::size_t>(index)];
    const std::string name = ump::paths::pathToUtf8(ump::paths::pathFromUtf8(path).filename());
    if (wxMessageBox(wxU8(i18n_.format("radio_rec_delete_confirm", {{"name", name}})), wxU8(i18n_.t("radio_window_title")),
                     wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) {
        return;
    }
    std::wstring from = ump::paths::pathFromUtf8(path).wstring();
    from.push_back(L'\0');  // SHFileOperation تريد قائمة تنتهي بصفرين
    SHFILEOPSTRUCTW operation{};
    operation.hwnd = GetHWND();
    operation.wFunc = FO_DELETE;
    operation.pFrom = from.c_str();
    operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT;
    if (SHFileOperationW(&operation) == 0 && !operation.fAnyOperationsAborted) {
        say(i18n_.format("radio_rec_deleted", {{"name", name}}));
    }
    refreshSaved(index);
    savedList_->SetFocus();
}

// ===================================================================== أوامر المحطة

RadioWindow::StationList* RadioWindow::focusedList() {
    wxWindow* focused = FindFocus();
    for (StationList* list : {&favorites_, &recent_, &directory_, &results_}) {
        if (list->list == focused) {
            return list;
        }
    }
    return nullptr;
}

const ump::RadioStation* RadioWindow::selected(const StationList& list) const {
    const int index = list.list ? list.list->GetSelection() : -1;
    return index >= 0 && index < static_cast<int>(list.stations.size()) ? &list.stations[static_cast<std::size_t>(index)]
                                                                         : nullptr;
}

void RadioWindow::showMenu(StationList& list) {
    const auto* station = selected(list);
    if (!station) {
        return;
    }
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    const bool playing = host_.radioIsPlaying(station->url);
    const bool mine = !station->uuid.empty() && library_.get(station->uuid).has_value();
    const bool favorite = mine && library_.isFavorite(station->uuid);
    wxMenu menu;
    menu.Append(playing ? kMenuStop : kMenuPlay, t(playing ? "radio_menu_stop" : "radio_menu_play"));
    if (!mine && list.kind == ListKind::Search) {
        menu.Append(kMenuAddMine, t("radio_btn_add_mine"));
    }
    if (!station->uuid.empty()) {
        menu.Append(kMenuFavorite, t(favorite ? "radio_menu_unfavorite" : "radio_menu_favorite"));
    }
    menu.Append(kMenuRecord, t("radio_menu_record"));
    menu.Append(kMenuSchedule, t("radio_menu_schedule"));
    menu.Append(kMenuBackground, t(host_.radioIsBackground(station->url) ? "radio_btn_background_stop" : "radio_btn_background"));
    menu.Append(kMenuCopy, t("radio_menu_copy"));
    if (list.kind == ListKind::Favorites) {
        menu.AppendSeparator();
        menu.Append(kMenuRename, t("radio_menu_rename"));
        menu.Append(kMenuUp, t("radio_menu_up"));
        menu.Append(kMenuDown, t("radio_menu_down"));
        appendGroupCommands(menu, true);
    }
    if (list.kind == ListKind::Favorites || (mine && list.kind == ListKind::Directory)) {
        menu.AppendSeparator();
        menu.Append(kMenuRemove, t(list.kind == ListKind::Favorites ? "radio_menu_unfavorite_delete" : "radio_menu_remove"));
    }
    menu.AppendSeparator();
    menu.Append(kMenuSleep, t("radio_menu_sleep"));
    const int chosen = list.list->GetPopupMenuSelectionFromUser(menu);
    if (runGroupCommand(chosen, &list)) {
        list.list->SetFocus();
        return;
    }
    switch (chosen) {
        case kMenuPlay:
        case kMenuStop:
            play(list);
            break;
        case kMenuAddMine:
            addToMine(list);
            break;
        case kMenuFavorite:
            toggleFavorite(list);
            break;
        case kMenuRecord:
            record(list);
            break;
        case kMenuSchedule:
            if (host_.radioAddSchedule(this)) {
                refreshSchedules(0);
            }
            break;
        case kMenuBackground:
            if (const auto* current = selected(list)) {
                host_.radioToggleBackground(*current);
            }
            break;
        case kMenuCopy:
            if (const auto* current = selected(list)) {
                host_.radioCopyLink(*current);
            }
            break;
        case kMenuRename:
            rename(list);
            break;
        case kMenuUp:
            move(list, -1);
            break;
        case kMenuDown:
            move(list, 1);
            break;
        case kMenuRemove:
            removeStation(list);
            break;
        case kMenuSleep:
            host_.radioShowSleepTimer();
            break;
        default:
            break;
    }
    list.list->SetFocus();
}

void RadioWindow::play(StationList& list) {
    // المحطة المحددة تُسمع، أو تتوقف إن كانت هي المسموعة. والتالية والسابقة
    // (Ctrl+Alt+Page Down وPage Up) في هذه القائمة نفسها
    const auto* station = selected(list);
    if (!station) {
        return;
    }
    const auto copy = *station;
    if (host_.radioIsPlaying(copy.url)) {
        host_.radioStopPlayback();
        say(i18n_.format("radio_stopped", {{"name", copy.name}}));
    } else {
        host_.radioPlay(copy, list.stations);
    }
    refreshNowPlaying();
}

void RadioWindow::toggleFavorite(StationList& list) {
    const auto* station = selected(list);
    if (!station || station->uuid.empty()) {
        return;
    }
    const auto copy = *station;
    if (library_.isFavorite(copy.uuid)) {
        library_.setFavorite(copy.uuid, false);
        library_.save();
        say(i18n_.format("radio_removed_favorite", {{"name", copy.name}}));
    } else {
        if (!library_.get(copy.uuid)) {
            library_.add({copy}, true);
        }
        library_.setFavorite(copy.uuid, true);
        library_.save();
        say(i18n_.format("radio_added_favorite", {{"name", copy.name}}));
    }
    const int index = list.list->GetSelection();
    refreshFavorites(list.kind == ListKind::Favorites ? index : -1);
    if (list.kind != ListKind::Favorites) {
        relabel(list);
    }
}

void RadioWindow::addToMine(StationList& list) {
    const auto* station = selected(list);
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
    relabel(list);
    say(i18n_.format("tracker_added", {{"name", copy.name}}));
}

void RadioWindow::removeStation(StationList& list) {
    // في المفضلة: من المفضلة وحدها. في الدليل: من محطاتي كلها
    const int index = list.list->GetSelection();
    const auto* station = selected(list);
    if (!station) {
        return;
    }
    const auto copy = *station;
    if (list.kind == ListKind::Favorites) {
        library_.setFavorite(copy.uuid, false);
        library_.save();
        refreshFavorites(index);
        say(i18n_.format("radio_removed_favorite", {{"name", copy.name}}));
    } else if (list.kind == ListKind::Directory && library_.get(copy.uuid)) {
        const std::string following =
            static_cast<std::size_t>(index) + 1 < list.stations.size() ? list.stations[static_cast<std::size_t>(index) + 1].uuid
                                                                      : std::string();
        library_.remove(copy.uuid);
        library_.save();
        fillStations(currentCode(), following);
        refreshFavorites();
        say(i18n_.format("radio_removed_station", {{"name", copy.name}}));
    }
}

void RadioWindow::rename(StationList& list) {
    if (list.kind != ListKind::Favorites) {
        return;
    }
    const auto* station = selected(list);
    if (!station) {
        return;
    }
    auto copy = *station;
    wxTextEntryDialog dialog(this, wxU8(i18n_.t("radio_rename_prompt")), wxU8(i18n_.t("radio_rename_title")), wxU8(copy.name));
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    const std::string name = ump::arabic::join(ump::arabic::split(toU8(dialog.GetValue())));
    if (name.empty() || name == copy.name) {
        return;
    }
    copy.name = name;
    library_.update(copy.uuid, copy);
    library_.save();
    refreshFavorites(list.list->GetSelection());
    say(i18n_.format("radio_renamed", {{"name", name}}));
}

void RadioWindow::move(StationList& list, int step) {
    if (list.kind != ListKind::Favorites) {
        return;
    }
    const auto* station = selected(list);
    if (!station) {
        return;
    }
    const auto copy = *station;
    const int target = library_.moveFavorite(copy.uuid, step, currentGroup());
    if (target < 0) {
        return;
    }
    library_.save();
    refreshFavorites(target);
    say(i18n_.format("radio_moved", {{"name", copy.name},
                                    {"number", std::to_string(target + 1)},
                                    {"total", std::to_string(favorites_.stations.size())}}));
}

void RadioWindow::record(StationList& list) {
    // تسجيل محطة لا تُسمع: تُشغَّل أولًا ثم يبدأ تسجيلها
    const auto* station = selected(list);
    if (!station) {
        return;
    }
    const auto copy = *station;
    if (!host_.radioIsPlaying(copy.url)) {
        host_.radioPlay(copy, list.stations);
    }
    host_.radioToggleRecording();
    refreshNowPlaying();
}

void RadioWindow::relabel(StationList& list) {
    const int index = list.list->GetSelection();
    if (index >= 0 && index < static_cast<int>(list.stations.size())) {
        list.list->SetString(static_cast<unsigned int>(index), wxU8(label(list, list.stations[static_cast<std::size_t>(index)])));
    }
}

void RadioWindow::refreshAllLists() {
    refreshFavorites();
    refreshRecent();
    fillStations(currentCode());
}

void RadioWindow::say(const std::string& text) {
    if (notebook_->GetSelection() == kBrowse && browseBook_->GetSelection() == kSearch) {
        searchStatus_->SetLabel(wxU8(text));
    } else if (directoryStatus_) {
        directoryStatus_->SetLabel(wxU8(text));
    }
    host_.radioAnnounce(text);
}

// ===================================================================== المفاتيح

void RadioWindow::onCharHook(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    const bool ctrl = event.ControlDown();
    const bool alt = event.AltDown();
    const bool shift = event.ShiftDown();
    wxWindow* focused = FindFocus();
    StationList* list = focusedList();
    const bool enter = key == WXK_RETURN || key == WXK_NUMPAD_ENTER;
    const bool del = key == WXK_DELETE || key == WXK_NUMPAD_DELETE;

    // على قوائم المحطات
    if (list) {
        if (enter && !ctrl && !alt) {
            play(*list);
            return;
        }
        if (del) {
            removeStation(*list);
            return;
        }
        if (key == WXK_F2 && list->kind == ListKind::Favorites) {
            rename(*list);
            return;
        }
        if (alt && !ctrl && (key == WXK_UP || key == WXK_DOWN) && list->kind == ListKind::Favorites) {
            move(*list, key == WXK_UP ? -1 : 1);
            return;
        }
        if (ctrl && !alt && key == 'C') {
            if (const auto* station = selected(*list)) {
                host_.radioCopyLink(*station);
            }
            return;
        }
    }
    // ما أُذيع
    if (focused == airedList_ && enter) {
        goToSelectedAired();
        return;
    }
    if (focused == airedList_ && ctrl && !alt && key == 'C') {
        copySelectedAired();
        return;
    }
    // التسجيل
    if (focused == savedList_ && enter) {
        playSelectedSaved();
        return;
    }
    if (focused == savedList_ && del) {
        deleteSelectedSaved();
        return;
    }
    if (focused == activeList_ && (enter || del)) {
        stopSelectedRecording();
        return;
    }
    if (focused == schedulesList_ && del) {
        removeSelectedSchedule();
        return;
    }
    event.Skip();
}
