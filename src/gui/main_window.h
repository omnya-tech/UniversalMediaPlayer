#pragma once

#include <wx/wx.h>
#include <wx/slider.h>
#include <wx/stattext.h>
#include <wx/timer.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <filesystem>
#include <optional>
#include <chrono>
#include <deque>
#include <set>
#include <string>
#include <vector>

#include "core/chapters.h"
#include "core/history.h"
#include "core/radio_capture.h"
#include "core/radio_schedule.h"
#include "core/radio_library.h"
#include "core/media_analysis.h"
#include "core/subtitles.h"

#include "accessibility/announcer.h"
#include "app/i18n.h"
#include "app/settings.h"
#include "core/engine.h"
#include "core/playlist.h"
#include "gui/dialogs.h"
#include "gui/radio_dialog.h"
#include <wx/weakref.h>
#include "gui/converter_dialog.h"
#include "gui/recorder_dialog.h"
#include "app/ipc.h"
#include "gui/media_editor_dialog.h"
#include "core/update_check.h"

wxDECLARE_EVENT(EVT_UMP_ENGINE_STATE, wxThreadEvent);
wxDECLARE_EVENT(EVT_UMP_ENGINE_ERROR, wxThreadEvent);
wxDECLARE_EVENT(EVT_UMP_IPC_OPEN, wxThreadEvent);

// النافذة الرئيسية، نسخة من gui/main_window.py في النسخة البايثون: الشريط
// العلوي، ومساحة الفيديو أو الخلفية، وشريط الوقت والأزرار والصوت، وشريط
// الحالة بثلاث خانات، والقوائم كلها بترتيبها واختصاراتها. ما لم يُنقل بعد
// من المزايا يظهر في القوائم ويقول ذلك عند اختياره.
class MainWindow : public wxFrame, public PlaylistHost, public RadioHost {
public:
    MainWindow(ump::Engine& engine, ump::Settings& settings, ump::I18n& i18n,
               ump::Announcer& announcer);
    ~MainWindow() override;

    // فتح مسار من سطر الأوامر أو من نسخة أخرى: ملف، مجلد، قائمة، أو رابط.
    void openPath(const std::string& path);
    void openPaths(const std::vector<std::string>& paths);

    // تُستدعى من خيط خادم الاتصال: تنقل الطلب إلى خيط الواجهة.
    // رسالة من نسخة أخرى (من خيط الخادم)، وتنفيذها (main.py: _ipc_server).
    void postIpcMessage(ump::ipc::Message message);
    // التحقق من التحديثات بعد ثوانٍ من الفتح (UpdatesMixin.schedule_update_check)
    void scheduleUpdateCheck();
    void handleIpcMessage(const ump::ipc::Message& message, bool fromOtherInstance);

    // بعد إنشاء النافذة، تُستدعى من التطبيق لتشغيل آخر ملف إن كان
    // الاستكمال مفعّلًا.
    void resumeLastMediaIfEnabled();

    void raiseToFront();

    // يضبطه التطبيق لوقف خادم الاتصال قبل تدمير النافذة، حتى لا تصل
    // رسالة من نسخة أخرى إلى نافذة مدمّرة.
    std::function<void()> stopServerCallback;

    // PlaylistHost
    ump::Playlist& hostPlaylist() override { return playlist_; }
    ump::I18n& hostI18n() override { return i18n_; }
    void hostAnnounce(const std::string& text) override { announce(text, {}, true); }
    std::string hostDisplayName(const std::string& entry) const override;
    bool hostSavePlaylistAs(wxWindow* parent) override;
    bool hostOpenPlaylistFile(wxWindow* parent) override;

    // RadioHost
    ump::I18n& radioI18n() override { return i18n_; }
    ump::Settings& radioSettings() override { return settings_; }
    ump::RadioLibrary& radioStations() override { return radioLibrary(); }
    std::string radioLiveUrl() const override { return liveUrl(); }
    bool radioIsPlaying(const std::string& url) const override;
    void radioPlay(const ump::RadioStation& station, const std::vector<ump::RadioStation>& ring) override {
        playRadioStation(station, ring);
    }
    void radioStopPlayback() override { stopPlayback(); }
    void radioStopCurrent() override { stopRadio(); }
    void radioCopyLink(const ump::RadioStation& station) override { copyLink(station.url, station.name); }
    void radioAnnounce(const std::string& text) override { announce(text, {}, true); }
    void radioNotPorted(const std::string& feature) override;
    bool radioStartCheck(bool automatic) override;
    bool radioCheckRunning() const override { return radioCheckRunning_; }
    void radioSetProgressListener(std::function<void(const std::string&)> listener) override {
        radioProgressListener_ = std::move(listener);
    }
    void radioOpenTracker() override;
    bool radioIsBackground(const std::string& url) const override { return isBackgroundStation(url); }
    void radioToggleBackground(const ump::RadioStation& station) override {
        toggleBackgroundStation(station.url, station.name);
    }
    NowPlaying radioNowPlaying() const override;
    void radioToggleRecording() override { toggleRadioRecording(); }
    void radioSavePast() override { onSavePast(); }
    void radioGoLive() override { timeshiftGoLive(); }
    void radioShowTimeshift() override { showTimeshiftDialog(); }
    void radioCycle(int step) override { cycleFavorite(step); }
    void radioQuickRecord() override { quickRecord(); }
    std::vector<ump::RadioStation> radioRecent() override;
    std::vector<std::pair<std::string, std::string>> radioActiveRecordings() override;
    void radioStopRecording(const std::string& url) override { stopRadioRecording(url); }
    std::vector<std::pair<std::string, std::string>> radioScheduleList() override;
    bool radioAddSchedule(wxWindow* parent) override;
    void radioRemoveSchedule(const std::string& id) override;
    std::filesystem::path radioRecordingsDir() override;
    void radioPlayFile(const std::string& path) override { openPath(path); }
    void radioSettingsSaved(bool enabled) override;
    std::vector<AiredEntry> radioAired() override;
    void radioGoToAired(const AiredEntry& entry) override;
    void radioClearAired() override;
    void radioPlayFavorite(int number) override { playFavoriteNumber(number); }
    void radioShowSleepTimer() override { showSleepTimer(); }
    nlohmann::ordered_json radioExportSchedules() override;
    std::size_t radioImportSchedules(const nlohmann::ordered_json& list) override;

private:
    enum {
        ID_RECENT_FIRST = wxID_HIGHEST + 1,
        ID_RECENT_LAST = ID_RECENT_FIRST + 49,
        ID_DEVICE_FIRST,
        ID_DEVICE_LAST = ID_DEVICE_FIRST + 63,
        ID_MENU_FIRST,  // عناصر القوائم تأخذ أرقامًا متتالية من هنا
    };

    // ------------------------------------------------------------ البناء
    void buildUi();
    void buildMenu();
    void bindUiEvents();
    void applyTheme();
    void retintButtonIcons();
    void enforceFocuslessBehavior();
    void applyMediaLayout(bool hasVideo);
    void restoreGeometry();
    void saveGeometry();
    void updateWindowTitle();
    void updateInfoLabels();
    void updatePlayButton();
    void rebuildRecentMenu();

    // عنصر قائمة: نصه من مفتاح الترجمة، واختصاره من جدول الاختصارات.
    wxMenuItem* addItem(wxMenu* menu, const std::string& label, const char* shortcutId,
                        std::function<void()> action, wxItemKind kind = wxITEM_NORMAL);
    // عنصر لميزة لم تُنقل بعد: يظهر كما في النسخة البايثون ويقول ذلك.
    wxMenuItem* addPending(wxMenu* menu, const std::string& label, const char* shortcutId,
                           wxItemKind kind = wxITEM_NORMAL, bool checked = false);
    void notPorted(const std::string& feature);

    // ------------------------------------------------------------ الأحداث
    void onClose(wxCloseEvent& event);
    void onTimer(wxTimerEvent& event);
    void onCharHook(wxKeyEvent& event);
    void onMenu(wxCommandEvent& event);
    void onRecentFile(wxCommandEvent& event);
    void onEngineState(wxThreadEvent& event);
    void onEngineError(wxThreadEvent& event);
    void onIpcOpen(wxThreadEvent& event);
    void onSeekThumbTrack(wxScrollEvent& event);
    void onSeekThumbRelease(wxScrollEvent& event);
    void onVolumeSlider(wxCommandEvent& event);

    // ------------------------------------------------------------ الأوامر
    void openFile();
    void openFolder();
    void openUrl();
    void showPlaylistDialog();
    void savePlaylist();
    void openFolderPath(const std::string& folder);
    void openStream(const std::string& url);
    bool loadPlaylistFile(const std::string& path, bool play);
    void playCurrent(bool announceFile);
    void togglePlayPause();
    void stopPlayback();
    void playNext();
    void playPrevious();
    // القفز كما في gui/seeking_mixin.py وgui/keyboard_mixin.py.
    // الموضع «الفعلي»: هدف آخر قفزة لحد ما المحرك يلحقه
    // (get_effective_position)، أو هدف مسك السهم.
    double effectivePosition();
    void markSeek(double target);
    void performSeek(double target);
    void seekTo(double seconds, bool announce);
    void seekRelative(int seconds);
    void seekToPercent(int percent);
    void seekToStart();
    void seekToNearEnd();
    void rememberJump();
    void jumpBack();

    // العلامات (gui/bookmarks_mixin.py).
    void addBookmark();
    void jumpBookmark(bool forward);
    void renameBookmark();
    void showBookmarksList();
    void clearBookmarks();
    void announceBookmarkJump(double at, const std::string& name, bool force);

    // الفصول (gui/chapters_mixin.py).
    void loadChapters(const std::string& path);
    void applyChapters(const std::string& path, std::vector<ump::Chapter> found);
    std::string chapterText(int index) const;
    bool hasChapters();
    void goToChapter(int index);
    void jumpChapter(bool forward);
    void announceCurrentChapter();
    void showChaptersList();
    void watchChapterChange();

    // المعادل (gui/equalizer_mixin.py).
    std::optional<ump::Engine::Equalizer> equalizerValuesFor(const std::string& mode) const;
    void restoreEqualizer();
    void applyEqualizerMode(std::string mode, bool announce);
    void cycleEqualizer(int step);
    void showEqualizer();
    // الاختصار كما يُكتب في الرسائل («Shift + Q»).
    std::string shortcutText(const char* id) const;

    // جهاز الصوت (gui/audio_device_mixin.py).
    std::vector<std::pair<std::string, std::string>> audioDeviceChoices() const;
    void rebuildAudioDeviceMenu();
    void selectAudioDevice(const std::string& id, const std::string& name);
    void nextAudioDevice();

    // مؤقت النوم (gui/sleep_timer_mixin.py).
    void showSleepTimer();
    void cancelSleepTimer();
    void onSleepTimerFired();
    void applySleepTimerAction();
    void sleepTick();
    void endSleepFade();
    void shutdownComputer();

    // سجل الاستماع (gui/history_dialog.py).
    void recordHistory(const std::string& path, bool stream);
    void showHistory();
    void openHistoryEntry(const ump::HistoryEntry& entry);

    // تكرار جزء (gui/loop_skip_mixin.py).
    bool canLoop() const;
    void resetLoop();
    void loopStart();
    void loopEnd();
    void loopClear();
    void setLoopCount(int count);
    std::string loopTimesText(int count) const;
    void watchLoop(double position);

    // قراءة الترجمة (gui/subtitles_mixin.py).
    void loadSubtitles(const std::string& path);
    void applySubtitles(const std::string& path, std::vector<ump::Cue> cues);
    void watchSubtitles(double position);
    void toggleReadSubtitles();
    void repeatSubtitle();

    // تخطي السكوت (gui/loop_skip_mixin.py).
    std::string skipLevelName() const;
    void toggleSkipSilence();
    void chooseSkipSilenceLevel();
    void endFastSilence();
    void stopSilenceAnalysis();
    void analyzeSilences(const std::string& path);
    void applySilences(const std::string& path, std::vector<ump::analysis::Silence> found);
    void watchSilenceSkip(double position);
    void jumpOverSilence();
    // كلفة القفز في الملف الحالي بالثواني (تُقاس بعد كل قفزة)
    double seekCost_ = 0.35;
    long long jumpMillis_ = 0;
    double jumpTarget_ = 0;
    double jumpStall_ = 3.0;
    void onFastSilenceTimer();
    // يؤجّل قفزة تحتاج المدة حتى يجهز الملف؛ true إن أُجّلت.
    bool deferUntilDurationKnown(std::function<void()> action);
    void announceSeek(double position, const char* seekType, double jumpSeconds,
                      bool hasJump);
    void startHoldSeek(int keyCode, double initialDelta);
    void stepHoldSeek(double baseDelta, bool accelerate);
    void stopHoldSeek();
    void onHoldSeekTimer(wxTimerEvent& event);
    void onKeyUp(wxKeyEvent& event);
    void registerGlobalMediaKeys();
    void unregisterGlobalMediaKeys();
    void onGlobalHotKey(wxKeyEvent& event);
    void announceDebounced(const std::string& message, const std::string& settingKey);
    void changeVolume(int delta);
    void toggleMute();
    void changeSpeed(double target);
    void goToTime();
    void announceTimeStatus();
    void announceRemaining();
    void announceDuration();
    void toggleAnnouncements();
    void toggleFullScreen();
    void showAbout();
    void showUserGuide();
    void exportShortcutsDoc();
    void exportSettings();
    void importSettings();
    void exportDiagnostics();

    // الراديو (gui/radio_mixin.py).
    ump::RadioLibrary& radioLibrary();
    bool radioEnabled() const;
    std::function<void()> radioGuard(std::function<void()> action);
    void toggleRadioEnabled();
    std::string liveUrl() const;
    void playRadioStation(const ump::RadioStation& station, const std::vector<ump::RadioStation>& ring);
    std::vector<ump::RadioStation> stationRingFor(const std::string& url);
    bool cycleStation(int step);
    void cycleFavorite(int step);
    void stopRadio();
    void copyRadioLink();
    void copyLink(const std::string& url, const std::string& name);
    void configureRadioSources();
    // نافذة الراديو الواحدة على تبويب (RadioWindow::Tab)
    void showRadioWindow(int tab, int browseMode = -1);
    void showRadioDialog();
    void showRadioSearch();
    bool showRadioSettings();

    // الرجوع في البث والحفظ في الخلفية والتسجيل (gui/main_window_capture.cpp).
    struct TimeshiftState {
        std::string url;
        std::string name;
    };
    struct Recording {
        std::shared_ptr<ump::radio_capture::StreamCapture> capture;
        std::string name;
    };
    struct Clip {
        std::string url;
        std::vector<std::pair<double, double>> ranges;
        std::optional<double> start;
    };
    std::filesystem::path timeshiftRoot() const;
    std::filesystem::path stationFolderFor(const std::string& url) const;
    std::string liveName();
    std::filesystem::path radioRecordingsFolder(const std::string& name);
    std::filesystem::path radioRecordBase(const std::string& name, double when);
    std::string recordingUrl(const std::string& url);
    bool guardDiskSpace();
    void ensureCapture(const std::string& url, const std::string& name);
    void stopCapture(const std::string& url, bool wait);
    void startBackgroundCaptures();
    void pruneTimeshift();
    void stopAllCaptures();
    bool isBackgroundStation(const std::string& url) const;
    void toggleBackgroundStation(const std::string& url, const std::string& name);
    bool isTimeshiftPath(const std::string& path) const;
    void onMediaOpened(const std::string& path, bool stream);
    bool isCapturing(const std::string& url) const;
    std::vector<ump::radio_capture::Segment> timeshiftSegments(const std::string& url) const;
    void timeshiftPlay(const std::string& url, const std::string& name, double when, bool announceIt);
    std::string takeReturningLive();
    double takeTimeshiftOffset();
    void timeshiftGoLive(std::string url = {}, std::string name = {});
    std::optional<double> currentSegmentStart() const;
    bool timeshiftSeek(double delta, bool announceIt);
    void timeshiftContinue();
    void announceTimeshift(double when);
    bool timeshiftTimeStatus();
    void toggleRadioRecording();
    void stopRadioRecording(const std::string& url);
    void convertRecording(const std::filesystem::path& path, const std::string& name);
    void showRadioRecordings();
    void syncRecordingMenu();
    double broadcastNow();
    bool canClip() const;
    bool marksClip() const;
    double clipMoment();
    Clip* clipForStation();
    void clipMarkStart();
    void clipMarkEnd();
    bool clipClear();
    void saveRangesInBackground(
        std::vector<std::pair<std::filesystem::path, std::vector<std::pair<double, double>>>> jobs, double waitUntil,
        std::function<void(std::vector<std::filesystem::path>)> done);
    void saveMarkedClip(const std::string& url);
    void onSavePast();
    void showTimeshiftDialog();

    // مواعيد التسجيل وإعادة الاتصال (gui/main_window_schedule.cpp).
    std::vector<ump::radio_schedule::Schedule> radioSchedules() const;
    void setRadioSchedules(const std::vector<ump::radio_schedule::Schedule>& schedules);
    void syncWindowsTasks();
    std::vector<std::pair<std::string, std::string>> schedulableStations();
    void checkSchedules();
    void startScheduled(const ump::radio_schedule::Schedule& item);
    void finishScheduled(const Recording& recording, bool wait);
    void runAfterAction();
    void stopScheduledRecordings();
    void removeSchedule(const std::string& id);
    void showSchedules();

    // إضافات الراديو (gui/main_window_radio_extras.cpp).
    struct AiredItem {
        double when = 0;
        std::string url;
        std::string station;
        std::string title;
    };
    void loadAired();
    void saveAired();
    void onAiredTitle(const std::string& title);
    void checkAlertWords(const std::string& station, const std::string& title);
    void playFavoriteNumber(int number);
    // الصوت المسموع: صوت المستخدم مضروبًا في علو المحطة وفي صعود المنبّه
    int scaledVolume(int user) const;
    void applyVolume();
    void updateStationGain();
    void measureStationLoudness();
    void startAlarm(const ump::radio_schedule::Schedule& item);
    void alarmTick();
    void finishAlarm(const ump::radio_schedule::Schedule& item);
    void showRecorder();
    void announcePlaylistPosition();
    std::string playlistLastFolder() const;
    void showOpenError(const std::string& message);
    void announceFileInfo();
    std::string indicatorsText() const;
    void refreshIndicators();
    std::string seekHelpText() const;
    // التسجيل السريع (Ctrl+R): يبدأ في المسجّل فورًا، أو يوقف الجاري ويحفظه.
    void quickRecord();
    // محرر الوسائط واختصاراته الشبحية (gui/tools_mixin.py وgui/editor_hotkeys.py).
    void showMediaEditor();
    void checkForUpdatesNow();
    void checkForUpdates(bool manual);
    void applyUpdateResult(bool manual, const std::optional<ump::update_check::Release>& release,
                           const std::string& error);
    void downloadUpdate(const ump::update_check::Release& release);
    void updateDownloadDone(const std::string& version, const std::filesystem::path& path, bool failed, bool verify);
    // نافذة الخيارات (ToolsMixin._on_options)؛ tab: التبويب الذي تُفتح عليه.
    void showOptions(int tab = -1);
    MediaEditorFrame* ensureMediaEditor();
    std::vector<std::string> registerEditorHotkeys();
    void unregisterEditorHotkeys(bool keepToggle);
    void setEditorHotkeysEnabled(bool enabled);
    void refreshEditorHotkeysUi();
    bool onEditorHotkey(int hotkeyId);
    bool isLiveStream() const;
    bool tryReconnect();
    void reconnectNow();
    void stopReconnecting();

public:
    // فتحه ويندوز لموعد تسجيل: مصغّرًا، بلا استكمال آخر ملف.
    void startForScheduledRecording();
    // محوّل الصيغ (نافذة مستقلة واحدة)، بالملفات إن وُجدت.
    void showConverter(const std::vector<std::string>& files);

private:
    void setRadioEnabled(bool enabled, bool announceChange);
    void radioCheckIfDue(bool atStartup);
    void radioCheckDone(const nlohmann::ordered_json& report, bool failed, bool automatic);
    void pollStreamTitle();
    void announceStreamTitle();
    void handleEnded();
    void savePosition();
    void announce(const std::string& text, const std::string& settingKey = {},
                  bool force = false);
    void showMessage(const std::string& text);

    ump::Engine& engine_;
    ump::Settings& settings_;
    ump::I18n& i18n_;
    ump::Announcer& announcer_;
    ump::Playlist playlist_;

    wxPanel* mainPanel_ = nullptr;
    wxPanel* headerPanel_ = nullptr;
    wxStaticText* fileLabel_ = nullptr;
    wxStaticText* mediaInfoLabel_ = nullptr;
    wxStaticText* sleepTimerBadge_ = nullptr;
    wxPanel* videoPanel_ = nullptr;
    wxPanel* audioSpacerPanel_ = nullptr;
    wxPanel* controlsPanel_ = nullptr;
    wxStaticText* timeCurrentLabel_ = nullptr;
    wxStaticText* timeRemainingTotalLabel_ = nullptr;
    wxSlider* seekSlider_ = nullptr;
    wxButton* stopButton_ = nullptr;
    wxButton* previousButton_ = nullptr;
    wxButton* seekBackwardButton_ = nullptr;
    wxButton* playPauseButton_ = nullptr;
    wxButton* seekForwardButton_ = nullptr;
    wxButton* nextButton_ = nullptr;
    wxStaticText* volumeLabel_ = nullptr;
    wxSlider* volumeSlider_ = nullptr;
    wxStaticText* volumePercentLabel_ = nullptr;

    wxMenu* recentMenu_ = nullptr;
    wxMenu* audioDeviceMenu_ = nullptr;
    std::vector<std::pair<std::string, std::string>> deviceItems_;
    wxMenuItem* announceItem_ = nullptr;
    std::map<int, std::function<void()>> menuActions_;
    std::vector<wxAcceleratorEntry> accelerators_;
    int nextMenuId_ = ID_MENU_FIRST;

    wxTimer timer_;
    wxTimer holdSeekTimer_;
    wxTimer messageTimer_;
    wxTimer manualAnnounceTimer_;
    std::string pendingManualMessage_;
    std::string pendingManualKey_;
    bool hasPendingManual_ = false;

    // مسك السهم: الهدف يتقدم مع المسك، والقفز الفعلي عند الإفلات.
    int holdingKey_ = 0;
    bool holdingSeek_ = false;
    double holdTarget_ = -1.0;
    double holdStart_ = -1.0;
    double seekSpeedMultiplier_ = 1.0;
    bool mutedForHold_ = false;

    // آخر قفزة: الوقت يُعرض هدفًا ثانية حتى يلحق المحرك (_last_seek_time).
    double lastSeekTarget_ = 0.0;
    long long lastSeekMillis_ = 0;
    // آخر مفتاح ضغطه المستخدم: أول إعلان بعده بقليل يقطع كلام القارئ القديم
    long long keyPressMillis_ = 0;
    void markKeyPress();
    bool seekPending_ = false;
    std::function<void()> pendingSeek_;
    std::string jumpBackPath_;
    double jumpBackPosition_ = -1.0;
    std::vector<int> mediaHotKeys_;

    wxTimer sleepTimer_;
    bool sleepActive_ = false;
    long long sleepEndMillis_ = 0;
    bool sleepAtEndOfFile_ = false;
    std::string sleepActionKey_ = "pause";
    int sleepActionIndex_ = 0;
    int sleepFadeFrom_ = -1;  // الصوت قبل الخفض، أو -1

    ump::ListeningHistory history_;

    std::shared_ptr<ump::RadioLibrary> radioLibrary_;
    bool radioCheckRunning_ = false;
    std::function<void(const std::string&)> radioProgressListener_;
    wxTimer radioCheckTimer_;
    std::map<std::string, std::shared_ptr<ump::radio_capture::StreamCapture>> captures_;
    std::set<std::string> backgroundUrls_;
    std::string listeningUrl_;
    std::optional<TimeshiftState> timeshift_;
    // رابط المحطة كما اختيرت: المشغّل قد يحوّله إلى رابط البث الفعلي، فيُبحث
    // عن المحطة في قائمتها بهذا (التالية والسابقة)
    std::string radioRequestedUrl_;
    int ringIndexOf(const std::vector<ump::RadioStation>& ring) const;
    double timeshiftOffset_ = 0;
    std::string returningLive_;
    bool diskLow_ = false;
    std::map<std::string, Recording> recordings_;
    std::optional<Clip> clip_;
    wxMenuItem* radioRecordItem_ = nullptr;
    wxTimer captureStartTimer_;
    wxTimer pruneTimer_;
    wxTimer diskTimer_;
    std::map<std::string, Recording> scheduledRunning_;
    std::map<std::string, std::string> alarmsRunning_;  // المعرّف: الرابط
    std::deque<AiredItem> aired_;
    double stationGain_ = 1.0;
    double alarmShare_ = 1.0;
    std::string loudUrl_;
    wxTimer loudTimer_;
    wxTimer alarmTimer_;
    std::chrono::steady_clock::time_point alarmStarted_;
    std::string afterActionPending_;
    wxTimer scheduleTimer_;
    wxTimer tasksTimer_;
    int reconnectAttempt_ = 0;
    std::string reconnectUrl_;
    wxTimer reconnectTimer_;
    wxWeakRef<ConverterFrame> converter_;
    wxWeakRef<RecorderFrame> recorder_;
    wxWeakRef<MediaEditorFrame> mediaEditor_;
    bool fileInfoPending_ = false;
    bool updateDownloading_ = false;
    std::shared_ptr<std::atomic<bool>> updateCancel_ = std::make_shared<std::atomic<bool>>(false);
    int fileInfoTicks_ = 0;
    int indicatorTicks_ = 0;
    std::optional<double> hoverTarget_;
    std::optional<std::chrono::steady_clock::time_point> pausedAt_;
    std::set<int> editorHotkeyIds_;
    wxMenuItem* editorHotkeysItem_ = nullptr;
    std::map<std::string, std::string> entryTitles_;  // أسماء المحطات بدل الروابط
    std::vector<ump::RadioStation> stationRing_;
    std::string lastStreamTitle_;
    std::string streamNowPath_;
    std::string streamNowTitle_;
    int streamPollTicks_ = 0;

    std::optional<double> loopStart_;
    std::optional<std::pair<double, double>> loop_;
    int loopDone_ = 0;
    std::vector<wxMenuItem*> loopCountItems_;
    wxMenuItem* readSubtitlesItem_ = nullptr;

    wxMenuItem* skipSilenceItem_ = nullptr;
    std::vector<ump::analysis::Silence> silences_;
    std::string silencesPath_;
    std::shared_ptr<std::atomic<bool>> silenceCancel_;
    std::optional<double> skippedTo_;
    double skipKeep_ = 0.3;
    enum class FastSilenceAction { None, Begin, End, Jump };
    wxTimer fastSilenceTimer_;
    FastSilenceAction fastSilenceAction_ = FastSilenceAction::None;
    double fastSilenceDuration_ = 0.0;
    double fastSilenceTarget_ = 0.0;

    std::vector<ump::Cue> cues_;
    std::string subtitlesPath_;
    std::optional<int> lastCueIndex_;
    std::string lastCueText_;

    std::vector<ump::Chapter> chapters_;
    std::string chaptersPath_;
    std::optional<int> lastChapterIndex_;
    bool vlcChaptersPending_ = false;
    // خيوط القراءة تتحقق منه قبل الرجوع إلى نافذة قد تكون أُغلقت.
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

    double iconScale_ = 1.0;
    std::string currentPath_;
    std::string currentFormat_;
    bool hasVideo_ = false;
    bool seekDragging_ = false;
    std::atomic<bool> closing_{false};
    int lastAnnouncedVolume_ = -100;
    int saveTicks_ = 0;
    ump::PlayerState state_ = ump::PlayerState::Idle;
};
