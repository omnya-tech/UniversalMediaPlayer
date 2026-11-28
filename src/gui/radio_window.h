#pragma once

#include <wx/wx.h>
#include <wx/timer.h>

#include <memory>
#include <string>
#include <vector>

#include "gui/radio_dialog.h"

class wxNotebook;
class wxSimplebook;
class ShortcutStrip;
class RadioTrackerPanel;
class RadioSettingsPanel;

// نافذة الراديو الواحدة: شريط «الآن يُذاع» فوق خمسة تبويبات (محطاتي، والدليل
// والبحث، والتسجيل، وصحة الروابط، والإعدادات)، وأوامر المحطة من مفتاح القائمة
// بدل الأزرار. الاختصارات كاختصارات البرنامج نفسها، فلكل اختصار معنى واحد.
class RadioWindow : public wxDialog {
public:
    enum Tab { kMine, kBrowse, kRecord, kHealth, kSettings, kAired };
    enum BrowseMode { kDirectory, kSearch };
    RadioWindow(wxWindow* parent, RadioHost& host, int tab, int browseMode = -1, const std::string& search = {});
    ~RadioWindow() override;

private:
    // قائمة محطات وما يُفعل بها
    enum class ListKind { Favorites, Recent, Directory, Search };
    struct StationList {
        wxListBox* list = nullptr;
        std::vector<ump::RadioStation> stations;
        ListKind kind = ListKind::Directory;
    };

    void buildNowPlaying(wxWindow* parent, wxSizer* sizer);
    wxPanel* buildMine();
    wxPanel* buildBrowse();
    wxPanel* buildDirectory(wxWindow* parent);
    wxPanel* buildSearch(wxWindow* parent);
    wxPanel* buildRecord();
    wxPanel* buildAired();
    void bindList(StationList& list);
    void selectTab(int tab, int browseMode = -1);
    void focusTab();

    // محطاتي
    void refreshFavorites(int select = -1);
    void refreshRecent();
    // مجموعات المفضلة
    std::string currentGroup() const;
    void fillGroups(const std::string& select);
    void appendGroupCommands(wxMenu& menu, bool forStation);
    bool runGroupCommand(int id, StationList* list);
    void newGroup(StationList* list);
    void renameGroup();
    void deleteGroup();
    void exportStations();
    void importStations();
    // ما أُذيع
    void refreshAired(bool force = false);
    void goToSelectedAired();
    void copySelectedAired();
    // الدليل
    void fillCountries(const std::string& select);
    std::string selectedCountry() const;
    std::string selectedCategory() const;
    std::string selectedKind() const;
    std::string currentCode() const;
    void syncFilterControls();
    void refreshCountryListInBackground();
    void showSelection();
    void showCountry(const std::string& code);
    void applyLoaded(int token, const std::string& code, bool failed, const std::vector<ump::RadioStation>& stations);
    std::string countryTitle(const std::string& code) const;
    void fillStations(const std::string& code, const std::string& selectUuid = {});
    void applyFilter(const std::string& selectUuid = {});
    // البحث
    std::vector<std::string> selectedSources() const;
    void search();
    void showResults(int token, bool failed, const std::vector<ump::RadioStation>& stations,
                     const std::vector<std::string>& failedSources);
    std::string searchLabel(const ump::RadioStation& station) const;
    // التسجيل
    void refreshRecord();
    void refreshActive();
    void refreshSchedules(int select = 0);
    void refreshSaved(int select = 0);
    void removeSelectedSchedule();
    void stopSelectedRecording();
    void playSelectedSaved();
    void deleteSelectedSaved();

    // أوامر المحطة
    StationList* focusedList();
    const ump::RadioStation* selected(const StationList& list) const;
    void showMenu(StationList& list);
    void play(StationList& list);
    void toggleFavorite(StationList& list);
    void addToMine(StationList& list);
    void removeStation(StationList& list);
    void rename(StationList& list);
    void move(StationList& list, int step);
    void record(StationList& list);
    void relabel(StationList& list);
    std::string label(const StationList& list, const ump::RadioStation& station) const;

    void refreshNowPlaying();
    void refreshAllLists();
    void say(const std::string& text);
    void onCharHook(wxKeyEvent& event);

    RadioHost& host_;
    ump::I18n& i18n_;
    ump::Settings& settings_;
    ump::RadioLibrary& library_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

    wxStaticText* nowLine_ = nullptr;
    ShortcutStrip* shortcuts_ = nullptr;
    wxNotebook* notebook_ = nullptr;
    wxTimer nowTimer_;
    wxTimer selectTimer_;
    StationList* pendingSelect_ = nullptr;

    // محطاتي
    StationList favorites_;
    StationList recent_;
    // الدليل والبحث
    wxChoice* browseChoice_ = nullptr;
    wxSimplebook* browseBook_ = nullptr;
    wxChoice* categoryChoice_ = nullptr;
    wxChoice* countryChoice_ = nullptr;
    wxChoice* kindChoice_ = nullptr;
    wxTextCtrl* filterText_ = nullptr;
    wxStaticText* directoryStatus_ = nullptr;
    StationList directory_;
    std::vector<ump::RadioStation> allStations_;  // قبل التصفية
    std::vector<std::string> countryCodes_;
    std::vector<std::string> categoryIds_;
    int loadToken_ = 0;
    std::string pendingCode_;
    wxTimer settleTimer_;
    wxTextCtrl* searchText_ = nullptr;
    wxChoice* sourceChoice_ = nullptr;
    wxButton* searchButton_ = nullptr;
    wxStaticText* searchStatus_ = nullptr;
    StationList results_;
    std::vector<std::string> sourceIds_;
    int searchToken_ = 0;
    // التسجيل
    wxButton* recordButton_ = nullptr;
    wxButton* savePastButton_ = nullptr;
    wxListBox* activeList_ = nullptr;
    std::vector<std::string> activeUrls_;
    wxListBox* schedulesList_ = nullptr;
    std::vector<std::string> scheduleIds_;
    wxButton* addScheduleButton_ = nullptr;
    wxButton* removeScheduleButton_ = nullptr;
    wxListBox* savedList_ = nullptr;
    std::vector<std::string> savedFiles_;
    // مجموعات المفضلة
    wxChoice* groupChoice_ = nullptr;
    std::vector<std::string> groupNames_;  // الأول "" لكل المفضلة
    // ما أُذيع والتنبيه
    wxListBox* airedList_ = nullptr;
    std::vector<RadioHost::AiredEntry> airedEntries_;
    wxTextCtrl* alertText_ = nullptr;
    wxCheckBox* alertRecord_ = nullptr;
    wxButton* clearAired_ = nullptr;
    // صحة الروابط والإعدادات
    RadioTrackerPanel* tracker_ = nullptr;
    RadioSettingsPanel* radioSettings_ = nullptr;
};
