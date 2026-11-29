#pragma once

#include <wx/wx.h>
#include <wx/timer.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/i18n.h"
#include "app/settings.h"
#include "core/media_editor.h"
#include "gui/editor_player.h"

class wxNotebook;
class wxSimplebook;
class wxGauge;
class MediaEditorFrame;

// نافذة «محرر الوسائط»: أربعة تبويبات (قص وتقسيم، ودمج، وتحسين الصوت، والملف)،
// وفي كل تبويب قائمة «العملية» تختار صفحة من الإحدى عشرة صفحة.
// العمل في خيط بالخلفية، وصف تشغيل يسمع ملف الصفحة بمحرك المحرر نفسه.
// الإغلاق يخفيها ولا يهدمها، فما حدده المستخدم بالاختصارات الشبحية يبقى.
namespace media_editor_ui {

enum Page {
    kSplit,
    kSplitMany,
    kSegments,
    kMerge,
    kAutoSplit,
    kSilence,
    kTags,
    kEnhance,
    kCutOut,
    kChapters,
    kExtract,
};

// عنوان وخانة وقت وزر «الموضع الحالي»، و«من العلامات» لو للصفحة ملف.
struct TimeField {
    MediaEditorFrame* dialog = nullptr;
    wxTextCtrl* text = nullptr;
    std::string label;
    std::function<std::string()> fileGetter;
    std::optional<double> value();
    void clear() { text->SetValue(wxString()); }
};

// خانة الملف المختار (للقراءة) وزر «اختيار ملف».
struct SingleFile {
    MediaEditorFrame* dialog = nullptr;
    wxTextCtrl* text = nullptr;
    std::string path;
    std::function<void()> onChange;
    void setPath(const std::string& value);
};

// قائمة ملفات بأزرار الإضافة والحذف والترتيب.
struct FileList {
    MediaEditorFrame* dialog = nullptr;
    wxListBox* listbox = nullptr;
    std::vector<std::string> paths;
    int add(const std::vector<std::string>& files);
    // الملف الرئيسي أول القائمة: يحل محل الرئيسي السابق في مكانه، وإلا يُوضع أولًا
    void setMain(const std::string& previous, const std::string& path);
    void remove();
    void clearAll();
    void move(int step);
};

}  // namespace media_editor_ui

class MediaEditorFrame : public wxFrame {
public:
    using Announce = std::function<void(const std::string&)>;
    struct Hooks {
        Announce announce;
        std::function<void(bool)> onHotkeysToggled;
        std::function<void()> openSettings;
        EditorPlayer::ReleaseElsewhere releaseElsewhere;
    };

    MediaEditorFrame(const ump::I18n& i18n, ump::Settings& settings, Hooks hooks);
    ~MediaEditorFrame() override;

    void loadFile(const std::string& path);
    void setHotkeysCheckbox(bool enabled);
    void applySettings();
    bool working() const { return working_; }
    // يُستدعى عند خروج المشغّل: يلغي العمل ويغلق المحرك ويهدم النافذة.
    void destroyForExit();

    EditorPlayer& player() { return *player_; }

    // الاختصارات الشبحية: ترجع نصًّا يعلنه المشغّل.
    std::string ghostSetSplit(const std::string& path, double seconds);
    std::string ghostSegmentStart(const std::string& path, double seconds);
    std::string ghostSegmentEnd(const std::string& path, double seconds);
    std::string ghostUndoSegment();
    std::string ghostAddToList(int page, const std::string& path);
    std::string ghostStatus();
    std::string ghostRun();
    std::string ghostCancel();

    // للحقول المساعدة
    const ump::I18n& i18n() const { return i18n_; }
    void announce(const std::string& text);
    void showError(const std::string& text);
    std::optional<double> playerPosition();
    std::optional<double> chooseBookmark(const std::string& path, const std::string& label);
    std::vector<std::string> askOpenFiles(bool multiple);
    void playAdded(const std::string& path);
    std::string durationText(const std::string& path);
    void registerTimeField(media_editor_ui::TimeField* field) { timeFields_.push_back(field); }

private:
    using Job = std::function<void(const std::atomic<bool>&, const std::function<void(double)>&)>;
    using NamedJob = std::pair<std::string, Job>;

    void buildUi();
    wxPanel* pageWithDescription(const std::string& description, wxBoxSizer*& sizer);
    // التبويبات والعمليات
    int currentPage() const;
    void selectPage(int page);
    void onOperationChosen(int tab);
    void updateRunLabel();
    std::string pageTitle(int page) const;
    // [ و] عند موضع المشغّل
    void markStart();
    void markEnd();
    std::optional<double> markPosition();
    void setMark(media_editor_ui::TimeField& field, double seconds);
    // العينة قبل التحسين
    ump::editor::EnhanceOptions enhanceOptions() const;
    void applyLivePitch();
    // مكان الحفظ والاختصارات الشبحية
    std::string saveLocation() const;
    void refreshSaveLocation();
    void showGhostShortcuts();
    void timeField(wxWindow* page, wxBoxSizer* sizer, const std::string& label, media_editor_ui::TimeField& field,
                   std::function<std::string()> fileGetter = {});
    void singleFile(wxWindow* page, wxBoxSizer* sizer, media_editor_ui::SingleFile& field,
                    std::function<void()> onChange = {});
    void fileList(wxWindow* page, wxBoxSizer* sizer, const std::string& label, bool ordered,
                  media_editor_ui::FileList& list);
    wxChoice* choiceRow(wxWindow* page, wxBoxSizer* sizer, const std::string& labelKey,
                        const std::vector<std::string>& labels, int selection);
    void silenceChoices(wxWindow* page, wxBoxSizer* sizer, const std::string& minSilenceKey, wxChoice*& threshold,
                        wxChoice*& minSilence);
    std::string secondsLabel(double seconds) const;
    wxPanel* buildSplitPage();
    wxPanel* buildSplitManyPage();
    wxPanel* buildSegmentsPage();
    wxPanel* buildMergePage();
    wxPanel* buildAutoSplitPage();
    wxPanel* buildSilencePage();
    wxPanel* buildTagsPage();
    wxPanel* buildEnhancePage();
    wxPanel* buildCutOutPage();
    wxPanel* buildChaptersPage();
    wxPanel* buildExtractPage();
    void refreshAutoSplit();
    void refreshChaptersInfo();
    void loadTags();
    void refreshCoverStatus();
    std::string bookmarkKey() const;

    // الاستماع
    std::string pageFile();
    bool playerReady(std::optional<double> seekTo = std::nullopt);
    void setPlaying(bool playing);
    wxBitmap playerIcon(wxButton* button, bool play, int kind);
    void playerToggle();
    void playerSeek(int direction, const std::string& kind = "normal");
    void playerGotoField();
    std::optional<std::pair<double, double>> listenRange();
    void playerListen();
    void onPlayerKey(wxKeyEvent& event);

    // المقاطع
    std::string segmentText(int number, double start, double end) const;
    void refreshSegments(std::optional<int> select = std::nullopt);
    void clearSegments();
    void addSegment(bool refocus = true);
    void removeSegment();
    void moveSegment(int step);
    void segmentsFromBookmarks();
    std::optional<std::vector<ump::Bookmark>> bookmarksFor(const std::string& path);

    // التنفيذ
    std::optional<std::filesystem::path> outputFolderFor(const std::string& path, bool audioResult = false);
    std::pair<std::string, std::string> outputBase(const std::string& path);
    std::optional<std::string> askSavePath(const std::string& suggested);
    bool precise() const;
    std::optional<std::vector<NamedJob>> collectJobs();
    std::optional<std::vector<NamedJob>> autoSplitJobs();
    std::optional<std::vector<NamedJob>> silenceJobs();
    std::optional<std::vector<NamedJob>> tagsJobs();
    std::optional<std::vector<NamedJob>> enhanceJobs();
    std::optional<std::vector<NamedJob>> cutOutJobs();
    std::optional<std::vector<NamedJob>> chaptersJobs();
    std::optional<std::vector<NamedJob>> extractJobs();
    void start();
    void cancel();
    void setWorking(bool working);
    void applyProgress(int index, int total, double fraction);
    void allDone(int succeeded, int failed, bool cancelled, std::vector<std::string> errors);
    void addNote(const std::string& note);
    void onClose(wxCloseEvent& event);
    bool sameFile(const std::string& a, const std::string& b) const;
    std::string hotkeyText(const std::string& action) const;
    std::string ghostSegmentsFile(const std::string& path);

    const ump::I18n& i18n_;
    ump::Settings& settings_;
    Hooks hooks_;
    std::unique_ptr<EditorPlayer> player_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::map<std::pair<std::string, long long>, double> durations_;
    std::vector<media_editor_ui::TimeField*> timeFields_;
    std::vector<std::pair<double, double>> segments_;
    std::optional<double> pendingStart_;
    std::map<int, media_editor_ui::SingleFile*> singleFiles_;

    std::thread worker_;
    std::atomic<bool> cancel_{false};
    bool working_ = false;
    int lastPercent_ = -1;
    std::mutex notesMutex_;
    std::vector<std::string> notes_;
    bool exiting_ = false;

    wxChoice* videoMode_ = nullptr;
    wxNotebook* notebook_ = nullptr;  // التبويبات الأربعة
    std::vector<std::vector<int>> tabPages_;
    std::vector<wxSimplebook*> books_;
    std::vector<wxChoice*> operationChoices_;
    wxWindow* pageParent_ = nullptr;
    wxChoice* enhancePitch_ = nullptr;
    wxCheckBox* enhanceFormants_ = nullptr;
    wxTimer livePitchTimer_;
    wxChoice* saveLocation_ = nullptr;
    wxButton* saveBrowse_ = nullptr;
    // ملف واحد لكل العمليات على ملف (الدمج وتقسيم عدة ملفات لهما قوائمهما)
    wxStaticText* sharedLabel_ = nullptr;
    wxTextCtrl* sharedText_ = nullptr;
    std::string sharedPath_;
    wxButton* sharedButton_ = nullptr;
    void setSharedFile(const std::string& path);
    void syncSharedFile();
    std::optional<std::filesystem::path> askedFolder_;
    std::string savedFolder_;
    bool hotkeysEnabled_ = true;
    wxButton* playerPlayButton_ = nullptr;
    double iconScale_ = 1.0;
    wxStaticText* progressLabel_ = nullptr;
    wxGauge* progressGauge_ = nullptr;
    wxButton* startButton_ = nullptr;
    wxButton* cancelButton_ = nullptr;
    wxCheckBox* hotkeysCheckbox_ = nullptr;

    media_editor_ui::SingleFile splitFile_, segmentsFile_, autoFile_, silenceFile_, tagsFile_, enhanceFile_,
        cutOutFile_, chaptersFile_, extractFile_;
    media_editor_ui::TimeField splitTime_, splitManyTime_, segmentStart_, segmentEnd_, cutOutStart_, cutOutEnd_;
    media_editor_ui::FileList splitManyList_, mergeList_;
    wxListBox* segmentsList_ = nullptr;
    wxChoice* autoMode_ = nullptr;
    wxChoice* autoPartLength_ = nullptr;
    wxChoice* autoThreshold_ = nullptr;
    wxChoice* autoMinSilence_ = nullptr;
    wxChoice* silenceThreshold_ = nullptr;
    wxChoice* silenceMin_ = nullptr;
    wxChoice* silencePadding_ = nullptr;
    wxChoice* enhanceClean_ = nullptr;
    wxCheckBox* enhanceLevel_ = nullptr;
    wxCheckBox* enhanceNormalize_ = nullptr;
    wxChoice* enhanceGain_ = nullptr;
    wxChoice* enhanceFadeIn_ = nullptr;
    wxChoice* enhanceFadeOut_ = nullptr;
    wxChoice* chaptersMode_ = nullptr;
    wxTextCtrl* chaptersInfo_ = nullptr;
    std::map<std::string, wxTextCtrl*> tagFields_;
    wxTextCtrl* coverStatus_ = nullptr;
    std::vector<wxButton*> coverButtons_;
    std::string coverAction_;  // "" بلا تغيير، و"remove"، أو مسار صورة
    bool fileHasCover_ = false;
};
