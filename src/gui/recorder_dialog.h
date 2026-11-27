#pragma once

#include <wx/wx.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "app/i18n.h"
#include "core/audio_devices.h"
#include "core/audio_recorder.h"

namespace ump {
class Settings;
}
class wxSlider;

// مؤشر المستوى المرئي (gui/recorder_widgets._LevelMeter).
class LevelMeter : public wxPanel {
public:
    explicit LevelMeter(wxWindow* parent);
    void setLevel(double rms, double peak);
    // علامة مرسومة للمبصر فوق المؤشر («عالٍ جدًا»، «تشوّه»...)، تختفي وحدها
    void setWarning(const wxString& text, const wxColour& colour);
    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }

private:
    void onPaint(wxPaintEvent& event);
    double rms_ = 0;
    double peak_ = 0;
    wxString warning_;
    wxColour warningColour_;
    wxLongLong warningUntil_ = 0;
};

// الاختصارات مرسومة للمبصر: لا نص فيها يصل إليه قارئ الشاشة، ولا تأخذ التركيز.
class ShortcutStrip : public wxWindow {
public:
    explicit ShortcutStrip(wxWindow* parent);
    void setLines(const std::vector<wxString>& lines);
    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }

private:
    void onPaint(wxPaintEvent& event);
    std::vector<wxString> lines_;
};

// نافذة مسجّل الصوت (gui/audio_recorder_dialog.py): نافذة مستقلة لها زرها في
// شريط المهام.
class RecorderFrame : public wxFrame {
public:
    using Announce = std::function<void(const std::string&)>;
    RecorderFrame(const ump::I18n& i18n, ump::Settings& settings, Announce announce);
    ~RecorderFrame() override;
    void toggleRecording();
    bool isRecording() const;
    // عند الخروج من المشغّل: حفظ التسجيل الجاري، أو إيقافه وحذفه.
    void stopAndSave();
    void discardRecording();
    // التسجيل السريع (Ctrl+R): إغلاق النافذة أثناء التسجيل يخفيها ويكمل.
    void setQuickMode(bool quick) { quickMode_ = quick; }
    // عند الخروج: يحفظ بلا تشغيل ولا فتح في المحرر
    void stopForExit();
    // رسالة برايل بلا كلام (من قارئ الشاشة)، لتنبيه «برايل فقط»
    void setBraille(std::function<bool(const std::string&)> braille) { braille_ = std::move(braille); }
    // «بعد الحفظ»: تشغيل التسجيل في المشغّل، أو فتحه في محرر الوسائط
    using OpenFile = std::function<void(const std::string&)>;
    void setAfterSave(OpenFile play, OpenFile edit) {
        playFile_ = std::move(play);
        editFile_ = std::move(edit);
    }

private:
    void buildUi();
    void populateDevices();
    void refreshCapabilities();
    void refreshMicLevel();
    void rememberDeviceProfile();
    void onFormatChange();
    void refreshBitrates(long long preferred);
    long long currentBitrate() const;
    std::string selectedEnhance() const;
    std::string selectedGate() const;
    double selectedPause() const;
    int selectedBitDepth() const;
    int selectedRate() const;
    void syncGatePause();
    void startRecording();
    void pauseResume();
    void performStop();
    void setRecordingControls(bool recording);
    void addMark();
    void announceLevel();
    void startMicCheck();
    void finishMicCheck();
    void showMicCheckResult(const std::string& message, const std::string& details);
    void onClose(wxCloseEvent& event);
    void say(const std::string& text);

    const ump::I18n& i18n_;
    ump::Settings& settings_;
    Announce announce_;
    bool quickMode_ = false;
    bool exiting_ = false;
    bool autoStopWarned_ = false;
    bool autoStopReached_ = false;
    OpenFile playFile_;
    OpenFile editFile_;
    std::function<bool(const std::string&)> braille_;
    // شاشة التسجيل: الإعدادات تختفي ويبقى مستوى المايكروفون
    void showRecordingScreen(bool recording);
    void refreshStatus();
    void refreshShortcuts();
    // مراقبة الصوت أثناء التسجيل والتنبيه
    void monitorLevel(double rms, double peak);
    void alertProblem(const std::string& kind);
    std::string alertMode() const;
    void syncAlertDevice();
    std::vector<std::pair<wxWindow*, bool>> hiddenRows_;
    wxStaticBoxSizer* settingsBox_ = nullptr;
    wxSizer* keepRow_ = nullptr;
    wxStaticText* statusLine_ = nullptr;
    ShortcutStrip* shortcuts_ = nullptr;
    wxButton* markButton_ = nullptr;
    wxChoice* alertChoice_ = nullptr;
    wxStaticText* alertDeviceLabel_ = nullptr;
    wxChoice* alertDeviceChoice_ = nullptr;
    std::vector<std::string> alertDevices_;
    int lastClipEvents_ = 0;
    double quietSince_ = -1;
    std::map<std::string, double> lastAlert_;
    int autoStopMinutes() const;
    void checkAutoStop();
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::unique_ptr<ump::recorder::AudioRecorder> recorder_;
    std::vector<ump::audio_devices::Device> devices_;
    std::vector<int> rates_;
    std::unique_ptr<ump::audio_devices::MicLevel> micLevel_;
    std::set<std::string> announcedDevices_;
    std::filesystem::path outputPath_;
    std::filesystem::path tempPath_;
    bool outputIsDefault_ = true;
    std::vector<double> marks_;
    std::vector<long long> bitrateValues_;
    std::atomic<double> lastRms_{0};
    std::atomic<double> lastPeak_{0};
    bool clippingShown_ = false;
    bool micChecking_ = false;
    int micCheckRemaining_ = 0;
    std::filesystem::path micCheckPath_;
    int micCheckRate_ = 0;
    int micCheckChannels_ = 1;
    int micCheckDepth_ = 16;
    wxTimer uiTimer_;
    wxTimer micCheckTimer_;

    wxStaticText* elapsed_ = nullptr;
    LevelMeter* meter_ = nullptr;
    wxStaticText* clippingWarning_ = nullptr;
    wxChoice* deviceChoice_ = nullptr;
    wxStaticText* micLevelLabel_ = nullptr;
    wxSlider* micLevelSlider_ = nullptr;
    wxStaticText* micLevelValue_ = nullptr;
    wxStaticText* micLevelNote_ = nullptr;
    wxCheckBox* dualCheck_ = nullptr;
    wxStaticText* secondaryLabel_ = nullptr;
    wxChoice* secondaryChoice_ = nullptr;
    wxChoice* rateChoice_ = nullptr;
    wxChoice* channelsChoice_ = nullptr;
    wxStaticText* rateNote_ = nullptr;
    wxChoice* bitDepthChoice_ = nullptr;
    wxChoice* formatChoice_ = nullptr;
    wxChoice* enhanceChoice_ = nullptr;
    wxChoice* gateChoice_ = nullptr;
    wxChoice* pauseChoice_ = nullptr;
    wxChoice* autoStopChoice_ = nullptr;
    wxChoice* afterSaveChoice_ = nullptr;
    wxCheckBox* exclusiveCheck_ = nullptr;
    wxChoice* bitrateChoice_ = nullptr;
    wxStaticText* losslessNote_ = nullptr;
    wxStaticText* outputLabel_ = nullptr;
    wxButton* recordButton_ = nullptr;
    wxButton* pauseButton_ = nullptr;
    wxButton* stopButton_ = nullptr;
    wxButton* micCheckButton_ = nullptr;
};
