#pragma once

#include <wx/wx.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "gui/radio_dialog.h"

// نافذة متتبع روابط الراديو (gui/radio_tracker_dialog.py): موعد الفحص
// التلقائي، واستبدال التالف، و«افحص الآن»، وتقرير آخر فحص في خانة نص،
// والاقتراحات، والبحث في الأدلة لإضافة محطة. الفحص نفسه في النافذة الرئيسية،
// فإغلاق هذه النافذة لا يوقفه.
// تبويب «صحة الروابط» في نافذة الراديو.
class RadioTrackerPanel : public wxPanel {
public:
    RadioTrackerPanel(wxWindow* parent, RadioHost& host);
    ~RadioTrackerPanel() override;
    // أول ما يصل إليه التركيز عند فتح التبويب
    void focusFirst();

    // مراحل الفحص من النافذة الرئيسية: links وreplacements وcountries وdone وfailed.
    void onProgress(const std::string& stage);

private:
    void startCheck();
    void showReport();
    std::string suggestionLabel(const nlohmann::ordered_json& suggestion) const;
    std::optional<ump::RadioStation> selectedSuggestion() const;
    const ump::RadioStation* selectedResult() const;
    void applySuggestion();
    void tryStation(const std::optional<ump::RadioStation>& station);
    void search();
    void showResults(int token, bool failed, const std::vector<ump::RadioStation>& stations);
    std::string resultLabel(const ump::RadioStation& station) const;
    void addResult();
    void refreshButtons();
    void say(const std::string& text);
    void onCharHook(wxKeyEvent& event);

    RadioHost& host_;
    ump::I18n& i18n_;
    ump::Settings& settings_;
    ump::RadioLibrary& library_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<nlohmann::ordered_json> suggestions_;
    std::vector<ump::RadioStation> results_;
    std::string resultsLabel_;
    int searchToken_ = 0;

    wxChoice* frequencyChoice_ = nullptr;
    wxCheckBox* autoReplaceCheck_ = nullptr;
    wxButton* checkButton_ = nullptr;
    wxStaticText* status_ = nullptr;
    wxTextCtrl* reportText_ = nullptr;
    wxListBox* suggestionsList_ = nullptr;
    wxButton* applyButton_ = nullptr;
    wxButton* trySuggestionButton_ = nullptr;
    wxTextCtrl* searchText_ = nullptr;
    wxButton* searchButton_ = nullptr;
    wxListBox* resultsList_ = nullptr;
    wxButton* addButton_ = nullptr;
    wxButton* tryResultButton_ = nullptr;
};

class wxNotebook;

// مجلد «التسجيلات» كما تحسبه النسخة البايثون (get_recorder_output_folder).
std::string defaultRecorderFolder(const ump::Settings& settings);

// نافذة «إعدادات الراديو» (gui/radio_settings_dialog.py) بتبويباتها الخمسة.
// لا يُحفظ شيء إلا بـ «حفظ».
// تبويب «الإعدادات» في نافذة الراديو: لا يُحفظ شيء إلا بـ «حفظ»، ثم onSaved
// بهل يعمل الراديو.
class RadioSettingsPanel : public wxPanel {
public:
    RadioSettingsPanel(wxWindow* parent, ump::Settings& settings, const ump::I18n& i18n,
                       std::function<void(bool)> onSaved);
    void focusFirst();
    // يحفظ كل ما في النافذة، ويرجع هل يعمل الراديو.
    bool applyToSettings();

private:
    wxPanel* page(const std::string& title, wxBoxSizer*& sizer);
    wxCheckBox* check(wxPanel* panel, wxBoxSizer* sizer, const char* key, bool value);
    wxChoice* choice(wxPanel* panel, wxBoxSizer* sizer, const char* key, const wxArrayString& labels, int selected);
    void buildGeneral();
    void buildSources();
    void buildTracker();
    void buildTimeshift();
    void buildRecording();
    void refreshBitrates(long long preferred);
    long long chosenBitrate() const;
    void sync();
    std::string recorderFolder() const;
    void onCharHook(wxKeyEvent& event);

    ump::Settings& settings_;
    const ump::I18n& i18n_;
    std::function<void(bool)> onSaved_;
    wxNotebook* notebook_ = nullptr;
    wxCheckBox* playOnSelectCheck_ = nullptr;
    std::string customFolder_;
    std::vector<std::string> formats_;
    std::vector<long long> bitrateValues_;

    wxCheckBox* enabledCheck_ = nullptr;
    wxCheckBox* resumeCheck_ = nullptr;
    wxCheckBox* pageKeysCheck_ = nullptr;
    wxCheckBox* announceTitleCheck_ = nullptr;
    wxCheckBox* windowTitleCheck_ = nullptr;
    wxCheckBox* normalizeCheck_ = nullptr;
    wxCheckBox* alarmFadeCheck_ = nullptr;
    wxCheckBox* reconnectCheck_ = nullptr;
    wxChoice* reconnectChoice_ = nullptr;
    std::vector<std::pair<std::string, wxCheckBox*>> sourceChecks_;
    wxCheckBox* mergeCheck_ = nullptr;
    wxChoice* linkChoice_ = nullptr;
    wxChoice* frequencyChoice_ = nullptr;
    wxCheckBox* autoReplaceCheck_ = nullptr;
    wxCheckBox* whileListeningCheck_ = nullptr;
    wxChoice* keepChoice_ = nullptr;
    wxChoice* freeChoice_ = nullptr;
    wxTextCtrl* folderText_ = nullptr;
    wxCheckBox* perStationCheck_ = nullptr;
    wxChoice* qualityChoice_ = nullptr;
    wxChoice* formatChoice_ = nullptr;
    wxChoice* bitrateChoice_ = nullptr;
    wxStaticText* losslessNote_ = nullptr;
    wxChoice* sourceChoice_ = nullptr;
    wxChoice* nameChoice_ = nullptr;
    wxChoice* savePastChoice_ = nullptr;
    wxChoice* scheduleMinutesChoice_ = nullptr;
    wxChoice* scheduleAfterChoice_ = nullptr;
};
