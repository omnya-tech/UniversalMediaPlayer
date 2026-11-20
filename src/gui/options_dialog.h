#pragma once

#include <wx/wx.h>

#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/i18n.h"

namespace ump {
class Settings;
}
class ValueChoice;
class wxNotebook;
class wxScrolledWindow;
class wxRadioBox;
class wxListCtrl;

// نافذة الخيارات (gui/options_dialog.py وoptions_tabs_mixin.py): سبعة
// تبويبات، والمحوّل والمسجّل والمحرر والاختصارات تُبنى أول ما تُفتح، ولا
// يُحفظ من تبويب إلا ما بُني (ما لم يُفتح لم يتغير).
class OptionsDialog : public wxDialog {
public:
    static constexpr int kEditorTab = 5;
    // زر «إعدادات الراديو»: يرجع true لو حُفظت هناك.
    using RadioSettings = std::function<bool()>;

    OptionsDialog(wxWindow* parent, const ump::I18n& i18n, ump::Settings& settings, RadioSettings radioSettings);

    void selectTab(int index);
    // يرجع true لو تغيّرت اللغة.
    bool applyToSettings();
    bool themeChanged() const { return themeChanged_; }
    bool shortcutsChanged() const { return shortcutsChanged_; }
    bool radioEnabled() const;

private:
    wxScrolledWindow* scrollableTab();
    wxBoxSizer* section(wxWindow* panel, wxBoxSizer* sizer, const std::string& title);
    void hint(wxWindow* panel, wxBoxSizer* sizer, const std::string& text);
    void describe(wxWindow* control, const std::string& name, const std::string& description);
    void buildGeneralTab(wxScrolledWindow* panel);
    void buildPlaybackTab(wxScrolledWindow* panel);
    void buildAccessibilityTab(wxScrolledWindow* panel);
    void buildConverterTab();
    void buildRecorderTab();
    void buildEditorTab();
    void buildShortcutsTab();
    void ensureTabBuilt(int index);
    void goToTab(int index);
    void bindTabNavigation();
    void updateAccessibilityState();
    void updateSeekMinState();
    void onSave(wxCommandEvent& event);

    void refreshConverterFormats();
    void refreshAudioBitrates(wxChoice* choice, wxStaticText* note, std::vector<long long>& values,
                              const std::string& extension, bool video, long long preferred);
    long long selectedBitrate(wxChoice* choice, const std::vector<long long>& values, long long fallback) const;

    void refreshShortcutRow(int row);
    void showSelectedShortcut();
    void onShortcutChoice();
    bool checkShortcutDuplicates();
    void setEditorHotkeyChoices(const std::map<std::string, std::pair<std::string, std::string>>& mapping);
    std::map<std::string, std::pair<std::string, std::string>> editorHotkeyMapping() const;

    const ump::I18n& i18n_;
    ump::Settings& settings_;
    RadioSettings radioSettings_;
    wxNotebook* notebook_ = nullptr;
    std::map<int, wxScrolledWindow*> lazyPanels_;
    std::set<int> builtTabs_;
    bool themeChanged_ = false;
    bool shortcutsChanged_ = false;
    std::string initialTheme_;

    // عام
    wxChoice* language_ = nullptr;
    wxChoice* theme_ = nullptr;
    ValueChoice* maxRecent_ = nullptr;
    wxCheckBox* completionSound_ = nullptr;
    wxCheckBox* mediaKeys_ = nullptr;
    wxCheckBox* checkUpdates_ = nullptr;
    wxCheckBox* radioEnabled_ = nullptr;
    wxButton* radioSettingsButton_ = nullptr;
    // التشغيل والتنقل
    wxCheckBox* autoResume_ = nullptr;
    wxCheckBox* resumeOnStart_ = nullptr;
    wxCheckBox* smartRewind_ = nullptr;
    wxCheckBox* folderNavigation_ = nullptr;
    wxChoice* onEnded_ = nullptr;
    wxChoice* skipSilence_ = nullptr;
    std::map<std::string, std::pair<wxChoice*, std::vector<int>>> seekSteps_;
    // إمكانية الوصول
    wxCheckBox* masterAnnounce_ = nullptr;
    std::vector<std::pair<std::string, wxCheckBox*>> announceBoxes_;
    wxCheckBox* announceSeek_ = nullptr;
    wxStaticText* seekMinLabel_ = nullptr;
    wxChoice* seekMin_ = nullptr;
    // المحوّل
    wxRadioBox* converterType_ = nullptr;
    wxChoice* converterFormat_ = nullptr;
    wxChoice* converterAudioBitrate_ = nullptr;
    wxStaticText* converterAudioNote_ = nullptr;
    std::vector<long long> converterBitrates_;
    ValueChoice* converterVideoBitrate_ = nullptr;
    // المسجّل
    wxChoice* recorderDevice_ = nullptr;
    wxChoice* recorderRate_ = nullptr;
    wxChoice* recorderChannels_ = nullptr;
    wxChoice* recorderBitDepth_ = nullptr;
    wxChoice* recorderEnhance_ = nullptr;
    wxCheckBox* recorderExclusive_ = nullptr;
    wxChoice* recorderFormat_ = nullptr;
    wxChoice* recorderBitrate_ = nullptr;
    wxStaticText* recorderBitrateNote_ = nullptr;
    std::vector<long long> recorderBitrates_;
    // المحرر
    wxChoice* editorVideoMode_ = nullptr;
    wxChoice* editorProgress_ = nullptr;
    wxCheckBox* editorHotkeys_ = nullptr;
    std::map<std::string, std::pair<wxChoice*, wxChoice*>> editorHotkeyChoices_;
    // الاختصارات
    wxListCtrl* shortcutsList_ = nullptr;
    wxChoice* shortcutModifiers_ = nullptr;
    wxChoice* shortcutKey_ = nullptr;
    wxStaticText* shortcutFixedNote_ = nullptr;
    wxButton* shortcutResetButton_ = nullptr;
    wxCheckBox* singleKey_ = nullptr;
    std::map<std::string, std::string> shortcutMap_;
    std::map<std::string, std::string> shortcutInitial_;
};
