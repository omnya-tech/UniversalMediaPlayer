#include "gui/main_window.h"

#include <wx/access.h>

#include <shlobj.h>
#include <wx/dcbuffer.h>
#include <wx/dirdlg.h>
#include <wx/display.h>
#include <wx/filedlg.h>
#include <wx/image.h>
#include <wx/msgdlg.h>
#include <wx/statline.h>
#include <wx/clipbrd.h>
#include <wx/textdlg.h>
#include <wx/utils.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <wx/choicdlg.h>

#include "app/logging.h"
#include "app/paths.h"
#include "app/diagnostics.h"
#include "app/guide.h"
#include "app/shortcuts.h"
#include "core/equalizer.h"
#include "core/formats.h"
#include "gui/converter_dialog.h"
#include "gui/media_editor_dialog.h"
#include "gui/radio_window.h"
#include "gui/recorder_dialog.h"
#include "gui/editor_hotkeys.h"
#include "core/media_probe.h"
#include "gui/equalizer_dialog.h"
#include "core/radio_sources.h"
#include "core/radio_tracker.h"
#include "gui/radio_tracker_dialog.h"
#include "gui/history_dialog.h"
#include "gui/player_icons.h"
#include "gui/sleep_timer_dialog.h"
#include "gui/theme.h"

#ifndef UMP_VERSION
#define UMP_VERSION "0.1.0"
#endif

wxDEFINE_EVENT(EVT_UMP_ENGINE_STATE, wxThreadEvent);
wxDEFINE_EVENT(EVT_UMP_ENGINE_ERROR, wxThreadEvent);
wxDEFINE_EVENT(EVT_UMP_IPC_OPEN, wxThreadEvent);

namespace {

constexpr int kSeekSliderRange = 1000;
constexpr double kSpeedStep = 0.25;   // _change_speed(0.25)
constexpr int kTimerMilliseconds = 150;  // _ui_timer.Start(150)
constexpr int kSaveEveryTicks = 200;     // AUTOSAVE_TICKS
constexpr int kMaxVolume = 100;          // MAX_VOLUME
constexpr int kIconSize = 18;

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

std::string toUtf8(const wxString& text) { return std::string(text.ToUTF8().data()); }

std::string trimAscii(const std::string& text) {
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    std::string result = text;
    result.erase(result.begin(), std::find_if(result.begin(), result.end(), notSpace));
    result.erase(std::find_if(result.rbegin(), result.rend(), notSpace).base(), result.end());
    return result;
}

// format_time في gui/format_utils.py.
std::string formatTime(double seconds) {
    const long long total = std::max(0LL, static_cast<long long>(seconds));
    const long long h = total / 3600;
    const long long m = (total % 3600) / 60;
    const long long s = total % 60;
    char buffer[32] = {};
    if (h) {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld:%02lld", h, m, s);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld", m, s);
    }
    return buffer;
}

long long nowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string formatSpeed(double value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%g", value);
    return buffer;
}

std::string escapeMenuText(const std::string& text) {
    std::string result;
    result.reserve(text.size());
    for (char c : text) {
        if (c == '&') {
            result += "&&";
        } else {
            result.push_back(c);
        }
    }
    return result;
}

// اسم الميزة في رسالة «لم تُنقل بعد»: نص العنصر بلا اختصار ولا نقاط.
std::string featureName(std::string label) {
    const auto tab = label.find('\t');
    if (tab != std::string::npos) {
        label.erase(tab);
    }
    while (!label.empty() && (label.back() == '.' || label.back() == ' ')) {
        label.pop_back();
    }
    return label;
}

// الأرقام العربية الهندية (٠-٩) والفارسية (۰-۹) والفاصلة العربية تُحوَّل إلى
// مقابلاتها اللاتينية، حتى يكتب المستخدم الوقت بلوحة المفاتيح العربية.
wxString normalizeDigits(const wxString& input) {
    wxString result;
    result.reserve(input.length());
    for (wxUniChar c : input) {
        const wxUint32 code = c.GetValue();
        if (code >= 0x0660 && code <= 0x0669) {
            result += static_cast<wchar_t>(L'0' + (code - 0x0660));
        } else if (code >= 0x06F0 && code <= 0x06F9) {
            result += static_cast<wchar_t>(L'0' + (code - 0x06F0));
        } else if (code == 0x066B || code == 0x060C) {  // ٫ و،
            result += L'.';
        } else if (code == 0x066C) {  // ٬ فاصل الآلاف: يُهمل
            continue;
        } else {
            result += c;
        }
    }
    return result;
}

bool parseTimeText(const wxString& input, double* seconds) {
    const std::string text = trimAscii(toUtf8(normalizeDigits(input)));
    if (text.empty()) {
        return false;
    }
    std::vector<std::string> parts;
    std::string current;
    for (char c : text) {
        if (c == ':') {
            parts.push_back(current);
            current.clear();
        } else if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
            current.push_back(c);
        } else if (c == ',') {
            current.push_back('.');
        } else {
            return false;
        }
    }
    parts.push_back(current);
    if (parts.empty() || parts.size() > 3) {
        return false;
    }
    double total = 0.0;
    for (const auto& part : parts) {
        char* end = nullptr;
        const double value = std::strtod(part.c_str(), &end);
        if (part.empty() || end == part.c_str() || *end != '\0' || value < 0) {
            return false;
        }
        total = total * 60.0 + value;
    }
    if (seconds) {
        *seconds = total;
    }
    return true;
}

// يضع & أمام أول حرف غير مستعمل في كل عنصر، فيصل المستخدم إلى أي عنصر
// بـ Alt وحرف (بالعربية أو الإنجليزية) دون تعارض داخل القائمة الواحدة.
wxString withMnemonic(const wxString& label, std::set<wxUniChar>* used) {
    wxString plain = label;
    wxString accel;
    const int tab = plain.Find(L'\t');
    if (tab != wxNOT_FOUND) {
        accel = plain.Mid(static_cast<size_t>(tab));
        plain = plain.Left(static_cast<size_t>(tab));
    }
    if (plain.Find(L'&') != wxNOT_FOUND) {
        return label;
    }
    for (size_t i = 0; i < plain.length(); ++i) {
        const wxUniChar c = plain[i];
        if (!wxIsalnum(c)) {
            continue;
        }
        const wxUniChar key = wxTolower(c);
        if (used->count(key)) {
            continue;
        }
        used->insert(key);
        return plain.Left(i) + L"&" + plain.Mid(i) + accel;
    }
    return label;
}

void assignMnemonics(wxMenu* menu) {
    std::set<wxUniChar> used;
    for (wxMenuItem* item : menu->GetMenuItems()) {
        if (item->IsSeparator()) {
            continue;
        }
        item->SetItemLabel(withMnemonic(item->GetItemLabel(), &used));
        if (wxMenu* sub = item->GetSubMenu(); sub && sub->GetMenuItemCount() > 1) {
            assignMnemonics(sub);
        }
    }
}

void assignMnemonics(wxMenuBar* menuBar) {
    std::set<wxUniChar> used;
    for (size_t i = 0; i < menuBar->GetMenuCount(); ++i) {
        menuBar->SetMenuLabel(i, withMnemonic(menuBar->GetMenuLabel(i), &used));
        assignMnemonics(menuBar->GetMenu(i));
    }
}

// عناصر تُرسم ولا تأخذ التركيز (FocuslessPanel/Button/Slider): التركيز يبقى
// على النافذة نفسها فتصل كل الاختصارات إلى المشغل، والمسافة والأسهم لا
// يبلعها زر أو منزلق.
class FocuslessPanel : public wxPanel {
public:
    using wxPanel::wxPanel;
    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }
};

class FocuslessButton : public wxButton {
public:
    using wxButton::wxButton;
    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }
};

class FocuslessSlider : public wxSlider {
public:
    using wxSlider::wxSlider;
    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }
};

// مساحة الصوت: خلفية البرنامج (resources/background.jpg) مكبّرة على المساحة،
// كما في AudioSpacerPanel.
class AudioSpacerPanel : public FocuslessPanel {
public:
    explicit AudioSpacerPanel(wxWindow* parent)
        : FocuslessPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                         wxFULL_REPAINT_ON_RESIZE | wxNO_BORDER) {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &AudioSpacerPanel::onPaint, this);
        Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
            Refresh();
            event.Skip();
        });
    }

private:
    void onPaint(wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        dc.Clear();
        if (!loaded_) {
            loaded_ = true;
            load();
        }
        const wxSize size = GetClientSize();
        if (!image_.IsOk() || size.x <= 0 || size.y <= 0) {
            return;
        }
        if (scaled_.GetSize() != size) {
            scaled_ = wxBitmap(image_.Scale(size.x, size.y, wxIMAGE_QUALITY_HIGH));
        }
        dc.DrawBitmap(scaled_, 0, 0, true);
    }

    void load() {
        wxInitAllImageHandlers();
        const auto exe = ump::paths::exeDir();
        const std::filesystem::path candidates[] = {
            exe / L"resources" / L"background.png", exe / L"resources" / L"background.jpg",
            exe / L"background.png", ump::paths::appDataDir() / L"background.png",
        };
        for (const auto& path : candidates) {
            std::error_code error;
            if (std::filesystem::is_regular_file(path, error)) {
                wxLogNull quiet;
                if (image_.LoadFile(path.wstring(), wxBITMAP_TYPE_ANY) && image_.IsOk()) {
                    return;
                }
            }
        }
    }

    bool loaded_ = false;
    wxImage image_;
    wxBitmap scaled_;
};

#if wxUSE_ACCESSIBILITY
// شريط الموضع يعرض لقارئ الشاشة الوقت ("1:23 / 45:00") بدل رقم من 0 إلى 1000.
class SeekSliderAccessible : public wxAccessible {
public:
    using TextProvider = std::function<wxString()>;
    SeekSliderAccessible(wxWindow* window, TextProvider provider)
        : wxAccessible(window), provider_(std::move(provider)) {}

    wxAccStatus GetValue(int childId, wxString* value) override {
        if (childId != wxACC_SELF || !provider_) {
            return wxACC_NOT_IMPLEMENTED;
        }
        *value = provider_();
        return wxACC_OK;
    }

private:
    TextProvider provider_;
};
#endif

const char* stateKey(ump::PlayerState state) {
    switch (state) {
        case ump::PlayerState::Opening:
        case ump::PlayerState::Buffering:
            return "state_loading";
        case ump::PlayerState::Playing:
            return "state_playing";
        case ump::PlayerState::Paused:
            return "state_paused";
        case ump::PlayerState::Ended:
            return "state_ended";
        case ump::PlayerState::Error:
            return "status_error_open";
        case ump::PlayerState::Stopped:
        case ump::PlayerState::Idle:
        default:
            return "state_stopped";
    }
}

}  // namespace

// ====================================================================== البناء

MainWindow::MainWindow(ump::Engine& engine, ump::Settings& settings, ump::I18n& i18n,
                       ump::Announcer& announcer)
    : wxFrame(nullptr, wxID_ANY, "", wxDefaultPosition, wxSize(880, 640)),
      engine_(engine),
      settings_(settings),
      i18n_(i18n),
      announcer_(announcer),
      timer_(this),
      holdSeekTimer_(this),
      messageTimer_(this),
      manualAnnounceTimer_(this),
      sleepTimer_(this),
      fastSilenceTimer_(this),
      history_(ump::paths::appDataDir() / L"history.json") {
    SetMinSize(wxSize(720, 520));
    SetIcon(wxIcon(wxT("IDI_APP_ICON"), wxBITMAP_TYPE_ICO_RESOURCE));
    // الواجهة كلها باتجاه اللغة، قبل إنشاء العناصر: الاتجاه يُورَث عند الإنشاء.
    SetLayoutDirection(i18n_.isRightToLeft() ? wxLayout_RightToLeft : wxLayout_LeftToRight);

    buildUi();
    bindUiEvents();
    updateWindowTitle();
    updatePlayButton();
    updateInfoLabels();

    announcer_.setWindow(reinterpret_cast<void*>(GetHandle()));

#if wxUSE_ACCESSIBILITY
    seekSlider_->SetAccessible(new SeekSliderAccessible(seekSlider_, [this] {
        if (currentPath_.empty()) {
            return wxU8(i18n_.t("label_no_file"));
        }
        std::string text = formatTime(engine_.position());
        if (engine_.length() > 0) {
            text += " / " + formatTime(engine_.length());
        }
        return wxU8(text);
    }));
#endif

    engine_.setStateHandler([this](ump::PlayerState state) {
        auto* event = new wxThreadEvent(EVT_UMP_ENGINE_STATE);
        event->SetInt(static_cast<int>(state));
        wxQueueEvent(this, event);
    });
    engine_.setErrorHandler([this](const std::string& message) {
        auto* event = new wxThreadEvent(EVT_UMP_ENGINE_ERROR);
        event->SetString(wxU8(message));
        wxQueueEvent(this, event);
    });
    engine_.setLengthHandler({});
    engine_.setMediaHandler({});

    const int volume = std::clamp(settings_.volume(), 0, kMaxVolume);
    volumeSlider_->SetValue(volume);
    volumePercentLabel_->SetLabel(wxString::Format("%d%%", volume));
    engine_.setVolume(scaledVolume(volume));
    lastAnnouncedVolume_ = volume;

    Bind(wxEVT_TIMER, &MainWindow::onTimer, this, timer_.GetId());
    Bind(wxEVT_TIMER, &MainWindow::onHoldSeekTimer, this, holdSeekTimer_.GetId());
    // آخر رسالة تبقى ظاهرة 15 ثانية ثم تُمسح (MESSAGE_SHOW_MS).
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { SetStatusText("", 1); }, messageTimer_.GetId());
    // T وR وE: الضغط المتكرر يُعلَن مرة (_announce_debounced).
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (hasPendingManual_) {
            hasPendingManual_ = false;
            announce(pendingManualMessage_, pendingManualKey_);
        }
    }, manualAnnounceTimer_.GetId());
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { onSleepTimerFired(); }, sleepTimer_.GetId());
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { onFastSilenceTimer(); }, fastSilenceTimer_.GetId());
    timer_.Start(kTimerMilliseconds);

    registerGlobalMediaKeys();
    registerEditorHotkeys();
    // متتبع الروابط التلقائي: أول مراجعة بعد 20 ثانية، ثم كل ساعة
    radioCheckTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        static bool first = true;
        radioCheckIfDue(first);
        first = false;
        radioCheckTimer_.StartOnce(60 * 60 * 1000);
    });
    radioCheckTimer_.StartOnce(20 * 1000);
    // الحفظ في الخلفية بعد 25 ثانية، والتنظيف بالمدة كل عشر دقائق، والمساحة كل دقيقة
    captureStartTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { startBackgroundCaptures(); });
    captureStartTimer_.StartOnce(25 * 1000);
    pruneTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (!closing_) {
            pruneTimeshift();
        }
    });
    pruneTimer_.Start(10 * 60 * 1000);
    diskTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (!closing_ && !captures_.empty()) {
            guardDiskSpace();
        }
    });
    diskTimer_.Start(60 * 1000);
    // المواعيد كل ربع دقيقة، ومهام ويندوز بعد الإقلاع لا وقته
    scheduleTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { checkSchedules(); });
    scheduleTimer_.Start(15 * 1000);
    tasksTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { syncWindowsTasks(); });
    tasksTimer_.StartOnce(20 * 1000);
    reconnectTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { reconnectNow(); });
    loudTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { measureStationLoudness(); });
    alarmTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { alarmTick(); });
    loadAired();
    restoreEqualizer();
    if (const std::string device = settings_.text("audio_device", ""); !device.empty()) {
        engine_.setAudioDevice(device);
    }
    enforceFocuslessBehavior();
    restoreGeometry();
    ump::logging::info("النافذة الرئيسية جاهزة");
}

MainWindow::~MainWindow() {
    *alive_ = false;
    closing_ = true;
    timer_.Stop();
    radioCheckTimer_.Stop();
    captureStartTimer_.Stop();
    pruneTimer_.Stop();
    diskTimer_.Stop();
    scheduleTimer_.Stop();
    loudTimer_.Stop();
    alarmTimer_.Stop();
    tasksTimer_.Stop();
    reconnectTimer_.Stop();
    engine_.setStateHandler({});
    engine_.setErrorHandler({});
    engine_.setLengthHandler({});
    engine_.setMediaHandler({});
}

void MainWindow::buildUi() {
    buildMenu();

    mainPanel_ = new FocuslessPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxNO_BORDER);
    auto* mainSizer = new wxBoxSizer(wxVERTICAL);

    // ---------------------------------------------------------------- الرأس
    headerPanel_ = new FocuslessPanel(mainPanel_, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                      wxNO_BORDER);
    auto* headerSizer = new wxBoxSizer(wxVERTICAL);
    fileLabel_ = new wxStaticText(headerPanel_, wxID_ANY, wxU8(i18n_.t("label_no_file")),
                                  wxDefaultPosition, wxDefaultSize,
                                  wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
    fileLabel_->SetFont(wxFontInfo(15).Bold());
    auto* infoRow = new wxBoxSizer(wxHORIZONTAL);
    mediaInfoLabel_ = new wxStaticText(headerPanel_, wxID_ANY,
                                       wxU8(i18n_.t("status_waiting_file")), wxDefaultPosition,
                                       wxDefaultSize, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
    mediaInfoLabel_->SetFont(wxFontInfo(10));
    sleepTimerBadge_ = new wxStaticText(headerPanel_, wxID_ANY, "");
    sleepTimerBadge_->SetFont(wxFontInfo(10).Bold());
    sleepTimerBadge_->Hide();
    infoRow->Add(mediaInfoLabel_, 1, wxEXPAND);
    infoRow->Add(sleepTimerBadge_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10);
    headerSizer->Add(fileLabel_, 0, wxALL | wxEXPAND, 14);
    headerSizer->Add(infoRow, 0, wxLEFT | wxRIGHT | wxBOTTOM | wxEXPAND, 14);
    headerPanel_->SetSizer(headerSizer);
    mainSizer->Add(headerPanel_, 0, wxEXPAND);

    // ------------------------------------------------------ الفيديو أو الخلفية
    videoPanel_ = new FocuslessPanel(mainPanel_, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                     wxFULL_REPAINT_ON_RESIZE | wxNO_BORDER);
    // الفيديو لا يُقلب مع الواجهة العربية
    videoPanel_->SetLayoutDirection(wxLayout_LeftToRight);
    videoPanel_->SetBackgroundColour(*wxBLACK);
    videoPanel_->SetName(wxU8(i18n_.t("panel_video")));
    audioSpacerPanel_ = new AudioSpacerPanel(mainPanel_);
    mainSizer->Add(videoPanel_, 1, wxEXPAND);
    mainSizer->Add(audioSpacerPanel_, 1, wxEXPAND);

    // ------------------------------------------------------------- التحكم
    controlsPanel_ = new FocuslessPanel(mainPanel_, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                        wxNO_BORDER);
    // شريط الوقت وأزرار التشغيل والصوت من اليسار لليمين حتى في الواجهة
    // العربية، كما في كل المشغلات: الوقت يتقدم يمينًا، و«التالي» على اليمين
    // بسهمه. (يُضبط قبل إنشاء الأزرار: الاتجاه يُورَث عند الإنشاء)
    controlsPanel_->SetLayoutDirection(wxLayout_LeftToRight);
    auto* controlsSizer = new wxBoxSizer(wxVERTICAL);

    auto* timeRow = new wxBoxSizer(wxHORIZONTAL);
    timeCurrentLabel_ = new wxStaticText(controlsPanel_, wxID_ANY, "00:00");
    timeCurrentLabel_->SetFont(wxFontInfo(10).Bold());
    timeRemainingTotalLabel_ = new wxStaticText(controlsPanel_, wxID_ANY, "-00:00 / 00:00");
    timeRemainingTotalLabel_->SetFont(wxFontInfo(10).Bold());
    timeRow->Add(timeCurrentLabel_, 0, wxALIGN_BOTTOM | wxLEFT, 16);
    timeRow->AddStretchSpacer(1);
    timeRow->Add(timeRemainingTotalLabel_, 0, wxALIGN_BOTTOM | wxRIGHT, 16);
    controlsSizer->Add(timeRow, 0, wxEXPAND | wxTOP, 14);

    seekSlider_ = new FocuslessSlider(controlsPanel_, wxID_ANY, 0, 0, kSeekSliderRange,
                                      wxDefaultPosition, wxDefaultSize,
                                      wxSL_HORIZONTAL | wxSL_AUTOTICKS);
    seekSlider_->SetTickFreq(kSeekSliderRange / 100);
    // بارتفاع منزلق النسخة البايثون (34) لا الأصغر الافتراضي هنا.
    seekSlider_->SetMinSize(wxSize(-1, FromDIP(34)));
    seekSlider_->SetName(wxU8(i18n_.t("label_seek")));
    seekSlider_->SetHelpText(wxU8(seekHelpText()));
    controlsSizer->Add(seekSlider_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 14);

    auto* actionRow = new wxBoxSizer(wxHORIZONTAL);
    const wxFont buttonFont = wxFontInfo(10).Bold();
    const wxSize buttonSize(62, 38);
    iconScale_ = GetContentScaleFactor() > 0 ? GetContentScaleFactor() : 1.0;

    // الأزرار بأيقونات مرسومة بدل رموز اليونيكود، والاسم المنطوق نص صريح
    // بـ SetName والتلميح.
    const auto iconButton = [&](const char* nameKey) {
        auto* button = new FocuslessButton(controlsPanel_, wxID_ANY, "", wxDefaultPosition,
                                           buttonSize);
        const wxString name = wxU8(i18n_.t(nameKey));
        button->SetName(name);
        button->SetToolTip(name);
        button->SetFont(buttonFont);
        return button;
    };
    stopButton_ = iconButton("btn_stop");
    seekBackwardButton_ = iconButton("btn_seek_backward");
    previousButton_ = iconButton("menu_previous_file");
    nextButton_ = iconButton("menu_next_file");
    seekForwardButton_ = iconButton("btn_seek_forward");
    playPauseButton_ = new FocuslessButton(controlsPanel_, wxID_ANY,
                                           wxU8(i18n_.t("btn_play")), wxDefaultPosition,
                                           wxSize(120, 42));
    playPauseButton_->SetFont(wxFontInfo(11).Bold());

    actionRow->Add(stopButton_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    actionRow->Add(previousButton_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    actionRow->Add(seekBackwardButton_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    actionRow->Add(playPauseButton_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    actionRow->Add(seekForwardButton_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    actionRow->Add(nextButton_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12);
    actionRow->AddStretchSpacer(1);

    volumeLabel_ = new wxStaticText(controlsPanel_, wxID_ANY, wxU8(i18n_.t("lbl_volume_icon")));
    volumeLabel_->SetFont(buttonFont);
    volumeSlider_ = new FocuslessSlider(controlsPanel_, wxID_ANY, 100, 0, kMaxVolume,
                                        wxDefaultPosition, wxSize(110, 30),
                                        wxSL_HORIZONTAL | wxSL_AUTOTICKS);
    volumeSlider_->SetName(wxU8(i18n_.t("label_volume")));
    volumePercentLabel_ = new wxStaticText(controlsPanel_, wxID_ANY, "100%");
    volumePercentLabel_->SetFont(buttonFont);
    actionRow->Add(volumeLabel_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    actionRow->Add(volumeSlider_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
    actionRow->Add(volumePercentLabel_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12);
    controlsSizer->Add(actionRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 16);

    controlsPanel_->SetSizer(controlsSizer);
    mainSizer->Add(controlsPanel_, 0, wxEXPAND);

    // ثلاث خانات: حالة التشغيل، ثم آخر ما أعلنه البرنامج، ثم ما يعمل الآن.
    CreateStatusBar(3);
    const int widths[] = {-1, -3, -2};
    SetStatusWidths(3, widths);
    SetStatusText(wxU8(i18n_.t("status_stopped")), 0);

    mainPanel_->SetSizer(mainSizer);
    auto* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(mainPanel_, 1, wxEXPAND);
    SetSizer(frameSizer);

    videoPanel_->Hide();
    audioSpacerPanel_->Show();
    hasVideo_ = false;
    applyTheme();
    mainPanel_->Layout();
    Layout();
}

void MainWindow::applyTheme() {
    using theme::colour;
    mainPanel_->SetBackgroundColour(colour("main_bg"));
    headerPanel_->SetBackgroundColour(colour("header_bg"));
    controlsPanel_->SetBackgroundColour(colour("controls_bg"));
    fileLabel_->SetForegroundColour(colour("header_text"));
    mediaInfoLabel_->SetForegroundColour(colour("header_secondary"));
    sleepTimerBadge_->SetForegroundColour(colour("badge"));
    timeCurrentLabel_->SetForegroundColour(colour("time_text"));
    timeRemainingTotalLabel_->SetForegroundColour(colour("time_remaining"));
    volumeLabel_->SetForegroundColour(colour("volume_text"));
    volumePercentLabel_->SetForegroundColour(colour("volume_text"));
    for (wxButton* button : {previousButton_, seekBackwardButton_, stopButton_,
                             seekForwardButton_, nextButton_}) {
        button->SetBackgroundColour(colour("button_bg"));
        button->SetForegroundColour(colour("button_fg"));
    }
    // زر التشغيل بمظهر ويندوز الأصلي: أزرار ويندوز تتجاهل لون النص، فلو
    // تلوّنت خلفيته ظهر نصه باهتًا. يتميز بخطه العريض.
    playPauseButton_->SetBackgroundColour(wxNullColour);
    playPauseButton_->SetForegroundColour(colour("play_fg"));
    retintButtonIcons();
    mainPanel_->Refresh();
}

void MainWindow::retintButtonIcons() {
    const auto iconColour = [](wxButton* button) {
        const wxColour fg = button->GetForegroundColour();
        return fg.IsOk() ? fg : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT);
    };
    stopButton_->SetBitmap(player_icons::stop(kIconSize, iconScale_, iconColour(stopButton_)));
    seekBackwardButton_->SetBitmap(
        player_icons::rewind(kIconSize, iconScale_, iconColour(seekBackwardButton_)));
    previousButton_->SetBitmap(
        player_icons::previous(kIconSize, iconScale_, iconColour(previousButton_)));
    nextButton_->SetBitmap(player_icons::next(kIconSize, iconScale_, iconColour(nextButton_)));
    seekForwardButton_->SetBitmap(
        player_icons::forward(kIconSize, iconScale_, iconColour(seekForwardButton_)));
    updatePlayButton();
}

void MainWindow::updatePlayButton() {
    if (!playPauseButton_) {
        return;
    }
    const bool playing = state_ == ump::PlayerState::Playing;
    const wxString label = wxU8(i18n_.t(playing ? "btn_pause" : "btn_play"));
    playPauseButton_->SetLabel(label);
    playPauseButton_->SetName(label);
    playPauseButton_->SetToolTip(label);
    wxColour fg = playPauseButton_->GetForegroundColour();
    if (!fg.IsOk()) {
        fg = wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT);
    }
    playPauseButton_->SetBitmap(playing ? player_icons::pause(kIconSize, iconScale_, fg)
                                        : player_icons::play(kIconSize, iconScale_, fg));
}

void MainWindow::enforceFocuslessBehavior() {
    // Tab لا يتنقل بين الأزرار: كل وظيفة لها اختصار، والتركيز على زر كان
    // يبلع المسافة والأسهم بدل أن تصل للمشغل.
    const auto blockNavigation = [](wxNavigationKeyEvent&) {};
    for (wxWindow* window : std::initializer_list<wxWindow*>{this, mainPanel_, controlsPanel_,
                                                             headerPanel_}) {
        window->Bind(wxEVT_NAVIGATION_KEY, blockNavigation);
    }
    const auto returnFocus = [this](wxFocusEvent& event) {
        event.Skip();
        CallAfter([this] { SetFocus(); });
    };
    for (wxWindow* panel : {controlsPanel_, headerPanel_}) {
        for (wxWindow* child : panel->GetChildren()) {
            child->Bind(wxEVT_SET_FOCUS, returnFocus);
        }
    }
}

void MainWindow::applyMediaLayout(bool hasVideo) {
    if (hasVideo_ == hasVideo && videoPanel_->IsShown() == hasVideo) {
        return;
    }
    hasVideo_ = hasVideo;
    videoPanel_->Show(hasVideo);
    audioSpacerPanel_->Show(!hasVideo);
    engine_.setVideoWindow(reinterpret_cast<void*>(videoPanel_->GetHandle()));
    mainPanel_->Layout();
    Layout();
    Refresh();
}

wxMenuItem* MainWindow::addItem(wxMenu* menu, const std::string& label, const char* shortcutId,
                                std::function<void()> action, wxItemKind kind) {
    wxString text = wxU8(label);
    if (shortcutId) {
        const std::string combo = ump::shortcuts::forMenu(shortcutId, settings_);
        if (!combo.empty()) {
            text += "\t" + wxString::FromAscii(combo.c_str());
        }
    }
    const int id = nextMenuId_++;
    menuActions_[id] = std::move(action);
    wxMenuItem* item = menu->Append(id, text, wxEmptyString, kind);
    // جدول مسرّعات النافذة نفسها، كما في KeyboardMixin._bind_shortcuts: اختصار
    // القائمة وحده لا يصل والتركيز على النافذة بلا عنصر مركّز.
    if (wxAcceleratorEntry* accel = item->GetAccel()) {
        accelerators_.emplace_back(accel->GetFlags(), accel->GetKeyCode(), id);
        delete accel;
    }
    return item;
}

wxMenuItem* MainWindow::addPending(wxMenu* menu, const std::string& label,
                                   const char* shortcutId, wxItemKind kind, bool checked) {
    wxMenuItem* item = addItem(menu, label, shortcutId, {}, kind);
    if (kind == wxITEM_CHECK) {
        item->Check(checked);
    }
    const std::string feature = featureName(label);
    menuActions_[item->GetId()] = [this, item, kind, checked, feature] {
        if (kind == wxITEM_CHECK) {
            item->Check(checked);  // الحالة الحقيقية لم تتغير
        }
        notPorted(feature);
    };
    return item;
}

void MainWindow::notPorted(const std::string& feature) {
    announce(i18n_.format("cpp_not_ported", {{"feature", feature}}), {}, true);
}

void MainWindow::buildMenu() {
    radioRecordItem_ = nullptr;
    menuActions_.clear();
    accelerators_.clear();
    nextMenuId_ = ID_MENU_FIRST;
    const auto t = [this](const char* key) { return i18n_.t(key); };
    auto* menuBar = new wxMenuBar();

    // ------------------------------------------------------------------ ملف
    auto* fileMenu = new wxMenu();
    addItem(fileMenu, t("menu_open"), "open", [this] { openFile(); });
    addItem(fileMenu, t("menu_open_folder"), "open_folder", [this] { openFolder(); });
    addItem(fileMenu, t("menu_open_url"), "open_url", [this] { openUrl(); });
    fileMenu->AppendSeparator();
    addItem(fileMenu, t("menu_playlist"), "playlist", [this] { showPlaylistDialog(); });
    addItem(fileMenu, t("menu_save_playlist"), "save_playlist", [this] { savePlaylist(); });
    fileMenu->AppendSeparator();
    recentMenu_ = new wxMenu();
    fileMenu->AppendSubMenu(recentMenu_, wxU8(t("menu_recent_files")));
    addItem(fileMenu, t("menu_history"), "history", [this] { showHistory(); });
    fileMenu->AppendSeparator();
    addItem(fileMenu, t("menu_exit"), "exit", [this] { Close(); });
    menuBar->Append(fileMenu, wxU8(t("menu_file")));

    // --------------------------------------------------------------- الراديو
    // القائمة تظهر ما دام الراديو يعمل (radio_enabled)، كما في النسخة البايثون.
    const bool radioEnabled = settings_.flag("radio_enabled", true);
    if (radioEnabled) {
        auto* radioMenu = new wxMenu();
        addItem(radioMenu, t("menu_radio_enabled"), nullptr, [this] { toggleRadioEnabled(); }, wxITEM_CHECK)
            ->Check(true);
        radioMenu->AppendSeparator();
        // نافذة الراديو الواحدة، وما تحتاجه وأنت تسمع
        addItem(radioMenu, t("menu_radio_open"), "radio", radioGuard([this] { showRadioDialog(); }));
        addItem(radioMenu, t("menu_radio_search"), "radio_search", radioGuard([this] { showRadioSearch(); }));
        radioMenu->AppendSeparator();
        addItem(radioMenu, t("menu_radio_stop"), "radio_stop", radioGuard([this] { stopRadio(); }));
        addItem(radioMenu, t("menu_radio_copy_link"), "radio_copy_link",
                radioGuard([this] { copyRadioLink(); }));
        addItem(radioMenu, t("menu_station_next"), "favorite_next", radioGuard([this] { cycleFavorite(1); }));
        addItem(radioMenu, t("menu_station_previous"), "favorite_previous",
                radioGuard([this] { cycleFavorite(-1); }));
        // المفضلة السريعة: Ctrl+Alt+1 إلى 9 من أي مكان
        auto* quickMenu = new wxMenu();
        for (int number = 1; number <= 9; ++number) {
            const std::string id = "favorite_" + std::to_string(number);
            addItem(quickMenu, i18n_.format("menu_favorite_number", {{"number", std::to_string(number)}}), id.c_str(),
                    radioGuard([this, number] { playFavoriteNumber(number); }));
        }
        radioMenu->AppendSubMenu(quickMenu, wxU8(t("menu_quick_favorites")));
        radioMenu->AppendSeparator();
        radioRecordItem_ = addItem(radioMenu, t("menu_radio_record"), "radio_record",
                                   radioGuard([this] { toggleRadioRecording(); }), wxITEM_CHECK);
        addItem(radioMenu, t("menu_save_past"), "save_past", radioGuard([this] { onSavePast(); }));
        addItem(radioMenu, t("menu_timeshift"), "timeshift", radioGuard([this] { showTimeshiftDialog(); }));
        addItem(radioMenu, t("menu_go_live"), "go_live", radioGuard([this] { timeshiftGoLive(); }));
        addItem(radioMenu, t("menu_radio_recordings"), "radio_recordings",
                radioGuard([this] { showRadioWindow(RadioWindow::kRecord); }));
        radioMenu->AppendSeparator();
        // «ما يُذاع الآن» لأي بث، فلا يتبع تشغيل الراديو.
        addItem(radioMenu, t("menu_stream_title"), "stream_title", [this] { announceStreamTitle(); });
        menuBar->Append(radioMenu, wxU8(t("menu_radio")));
    }

    // --------------------------------------------------------------- التشغيل
    auto* playbackMenu = new wxMenu();
    addItem(playbackMenu, t("btn_play") + "/" + t("btn_pause"), "play_pause",
            [this] { togglePlayPause(); });
    addItem(playbackMenu, t("btn_stop"), "stop", [this] { stopPlayback(); });
    addItem(playbackMenu, t("btn_mute"), "mute", [this] { toggleMute(); });
    // بلا اختصار في القائمة لو أطفأ المستخدم التنقل بين ملفات المجلد
    const bool folderNavigation = settings_.flag("enable_folder_navigation", true);
    addItem(playbackMenu, t("menu_next_file"), folderNavigation ? "next_file" : nullptr, [this] { playNext(); });
    addItem(playbackMenu, t("menu_previous_file"), folderNavigation ? "previous_file" : nullptr,
            [this] { playPrevious(); });
    playbackMenu->AppendSeparator();
    addItem(playbackMenu, t("menu_toggle_accessibility"), "toggle_announcements",
            [this] { toggleAnnouncements(); });
    playbackMenu->AppendSeparator();
    addItem(playbackMenu, t("menu_announce_remaining"), "remaining",
            [this] { announceRemaining(); });
    addItem(playbackMenu, t("menu_announce_duration"), "duration", [this] { announceDuration(); });
    addItem(playbackMenu, t("menu_time_status"), "time_status", [this] { announceTimeStatus(); });
    playbackMenu->AppendSeparator();
    addItem(playbackMenu, t("menu_speed_increase"), "speed_up",
            [this] { changeSpeed(engine_.rate() + kSpeedStep); });
    addItem(playbackMenu, t("menu_speed_decrease"), "speed_down",
            [this] { changeSpeed(engine_.rate() - kSpeedStep); });
    addItem(playbackMenu, t("menu_speed_reset"), "speed_reset", [this] { changeSpeed(1.0); });
    playbackMenu->AppendSeparator();
    addItem(playbackMenu, t("menu_bookmark_add"), "bookmark_add", [this] { addBookmark(); });
    addItem(playbackMenu, t("menu_bookmark_next"), "bookmark_next",
            [this] { jumpBookmark(true); });
    addItem(playbackMenu, t("menu_bookmark_previous"), "bookmark_previous",
            [this] { jumpBookmark(false); });
    addItem(playbackMenu, t("menu_jump_back"), "jump_back", [this] { jumpBack(); });
    addItem(playbackMenu, t("menu_bookmarks_list"), "bookmarks_list",
            [this] { showBookmarksList(); });
    addItem(playbackMenu, t("menu_bookmark_clear"), "bookmark_clear",
            [this] { clearBookmarks(); });
    playbackMenu->AppendSeparator();
    addItem(playbackMenu, t("menu_chapter_next"), "chapter_next", [this] { jumpChapter(true); });
    addItem(playbackMenu, t("menu_chapter_previous"), "chapter_previous",
            [this] { jumpChapter(false); });
    addItem(playbackMenu, t("menu_chapter_current"), "chapter_current",
            [this] { announceCurrentChapter(); });
    addItem(playbackMenu, t("menu_chapters_list"), "chapters_list",
            [this] { showChaptersList(); });
    playbackMenu->AppendSeparator();
    readSubtitlesItem_ = addItem(playbackMenu, t("menu_read_subtitles"), "subtitles_toggle",
                                 [this] { toggleReadSubtitles(); }, wxITEM_CHECK);
    readSubtitlesItem_->Check(settings_.flag("read_subtitles", true));
    addItem(playbackMenu, t("menu_repeat_subtitle"), "subtitle_repeat", [this] { repeatSubtitle(); });
    playbackMenu->AppendSeparator();
    addItem(playbackMenu, t("menu_loop_start"), "loop_start", [this] { loopStart(); });
    addItem(playbackMenu, t("menu_loop_end"), "loop_end", [this] { loopEnd(); });
    addItem(playbackMenu, t("menu_loop_clear"), "loop_clear", [this] { loopClear(); });
    auto* loopCountMenu = new wxMenu();
    loopCountItems_.clear();
    const long long currentCount = settings_.number("loop_repeat_count", 0);
    for (int count : {0, 2, 3, 5, 7, 10}) {  // LOOP_COUNTS
        wxMenuItem* item = addItem(loopCountMenu, loopTimesText(count), nullptr,
                                   [this, count] { setLoopCount(count); }, wxITEM_RADIO);
        item->Check(count == currentCount);
        loopCountItems_.push_back(item);
    }
    playbackMenu->AppendSubMenu(loopCountMenu, wxU8(t("menu_loop_count")));
    skipSilenceItem_ = addItem(playbackMenu, t("menu_skip_silence"), "skip_silence",
                               [this] { toggleSkipSilence(); }, wxITEM_CHECK);
    skipSilenceItem_->Check(settings_.flag("skip_silence", false));
    addItem(playbackMenu, t("menu_skip_silence_level"), "skip_silence_level",
            [this] { chooseSkipSilenceLevel(); });
    menuBar->Append(playbackMenu, wxU8(t("menu_playback")));

    // ----------------------------------------------------------------- الصوت
    auto* audioMenu = new wxMenu();
    addItem(audioMenu, t("menu_equalizer"), "equalizer", [this] { showEqualizer(); });
    addItem(audioMenu, t("menu_equalizer_next"), "equalizer_next", [this] { cycleEqualizer(1); });
    addItem(audioMenu, t("menu_equalizer_previous"), "equalizer_previous",
            [this] { cycleEqualizer(-1); });
    audioMenu->AppendSeparator();
    // الأجهزة تُملأ عند فتح القائمة في النسخة البايثون؛ هنا عنصر واحد يقول
    // إن الميزة لم تُنقل بعد.
    audioDeviceMenu_ = new wxMenu();
    audioDeviceMenu_->Append(ID_DEVICE_FIRST, wxU8(t("audio_device_default")), wxEmptyString,
                             wxITEM_RADIO);
    audioMenu->AppendSubMenu(audioDeviceMenu_, wxU8(t("menu_audio_device")));
    addItem(audioMenu, t("menu_next_audio_device"), "next_audio_device",
            [this] { nextAudioDevice(); });
    menuBar->Append(audioMenu, wxU8(t("menu_audio")));

    // ---------------------------------------------------------------- أدوات
    auto* toolsMenu = new wxMenu();
    addItem(toolsMenu, t("menu_options"), "options", [this] { showOptions(); });
    toolsMenu->AppendSeparator();
    addItem(toolsMenu, t("menu_converter"), nullptr, [this] { showConverter({}); });
    addItem(toolsMenu, t("menu_recorder"), "recorder", [this] {
        showRecorder();
        if (recorder_ && !recorder_->isRecording()) {
            recorder_->setQuickMode(false);
        }
    });
    addItem(toolsMenu, t("menu_media_editor"), "media_editor", [this] { showMediaEditor(); });
    editorHotkeysItem_ = addItem(
        toolsMenu,
        i18n_.format("menu_editor_hotkeys",
                     {{"keys", ump::editor_hotkeys::comboText(ump::editor_hotkeys::current(settings_).at("toggle"))}}),
        nullptr, [this] { setEditorHotkeysEnabled(editorHotkeysItem_->IsChecked()); }, wxITEM_CHECK);
    editorHotkeysItem_->Check(settings_.flag("enable_editor_hotkeys", true));
    addItem(toolsMenu, t("menu_radio_enabled"), "radio_toggle", [this] { toggleRadioEnabled(); }, wxITEM_CHECK)
        ->Check(radioEnabled);
    toolsMenu->AppendSeparator();
    addItem(toolsMenu, t("menu_sleep_timer"), "sleep_timer", [this] { showSleepTimer(); });
    toolsMenu->AppendSeparator();
    addItem(toolsMenu, t("menu_export_settings"), nullptr, [this] { exportSettings(); });
    addItem(toolsMenu, t("menu_import_settings"), nullptr, [this] { importSettings(); });
    menuBar->Append(toolsMenu, wxU8(t("menu_tools")));

    // --------------------------------------------------------------- مساعدة
    auto* helpMenu = new wxMenu();
    addItem(helpMenu, t("menu_user_guide"), "user_guide", [this] { showUserGuide(); });
    addItem(helpMenu, t("menu_export_shortcuts_doc"), "export_shortcuts", [this] { exportShortcutsDoc(); });
    helpMenu->AppendSeparator();
    addItem(helpMenu, t("menu_check_updates"), nullptr, [this] { checkForUpdatesNow(); });
    addItem(helpMenu, t("menu_about"), nullptr, [this] { showAbout(); });
    menuBar->Append(helpMenu, wxU8(t("menu_help")));

    assignMnemonics(menuBar);

    // SetMenuBar لا يحذف الشريط السابق.
    wxMenuBar* previous = GetMenuBar();
    SetMenuBar(menuBar);
    delete previous;
    SetAcceleratorTable(wxAcceleratorTable(static_cast<int>(accelerators_.size()),
                                           accelerators_.data()));
    rebuildRecentMenu();
}

void MainWindow::bindUiEvents() {
    Bind(wxEVT_CLOSE_WINDOW, &MainWindow::onClose, this);
    Bind(wxEVT_CHAR_HOOK, &MainWindow::onCharHook, this);
    Bind(wxEVT_KEY_UP, &MainWindow::onKeyUp, this);
    Bind(wxEVT_HOTKEY, &MainWindow::onGlobalHotKey, this);
    Bind(EVT_UMP_ENGINE_STATE, &MainWindow::onEngineState, this);
    Bind(EVT_UMP_ENGINE_ERROR, &MainWindow::onEngineError, this);
    Bind(EVT_UMP_IPC_OPEN, &MainWindow::onIpcOpen, this);
    Bind(wxEVT_MENU, &MainWindow::onMenu, this, ID_MENU_FIRST, ID_MENU_FIRST + 999);
    Bind(wxEVT_MENU, &MainWindow::onRecentFile, this, ID_RECENT_FIRST, ID_RECENT_LAST);
    Bind(wxEVT_MENU, [this](wxCommandEvent& event) {
        const int index = event.GetId() - ID_DEVICE_FIRST;
        if (index >= 0 && index < static_cast<int>(deviceItems_.size())) {
            const auto [id, name] = deviceItems_[static_cast<std::size_t>(index)];
            selectAudioDevice(id, name);
        }
    }, ID_DEVICE_FIRST, ID_DEVICE_LAST);
    // الأجهزة تتغير والبرنامج يعمل: القائمة تُبنى عند فتحها.
    Bind(wxEVT_MENU_OPEN, [this](wxMenuEvent& event) {
        if (event.GetMenu() == audioDeviceMenu_) {
            rebuildAudioDeviceMenu();
        }
        event.Skip();
    });

    Bind(wxEVT_SHOW, [this](wxShowEvent& event) {
        if (event.IsShown() && videoPanel_) {
            engine_.setVideoWindow(reinterpret_cast<void*>(videoPanel_->GetHandle()));
        }
        event.Skip();
    });

    stopButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { stopPlayback(); });
    seekBackwardButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        seekRelative(-settings_.seekStep("normal"));
    });
    previousButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { playPrevious(); });
    playPauseButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { togglePlayPause(); });
    nextButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { playNext(); });
    seekForwardButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        seekRelative(settings_.seekStep("normal"));
    });

    seekSlider_->Bind(wxEVT_SCROLL_THUMBTRACK, &MainWindow::onSeekThumbTrack, this);
    seekSlider_->Bind(wxEVT_SCROLL_THUMBRELEASE, &MainWindow::onSeekThumbRelease, this);
    seekSlider_->Bind(wxEVT_SCROLL_CHANGED, &MainWindow::onSeekThumbRelease, this);
    // الوقت تحت المؤشر تلميحًا، كما في _on_slider_mouse_move.
    seekSlider_->Bind(wxEVT_MOTION, [this](wxMouseEvent& event) {
        event.Skip();
        const double length = engine_.length();
        if (length <= 0 || seekDragging_) {
            return;
        }
        constexpr int padding = 12;
        const int width = seekSlider_->GetSize().GetWidth() - 2 * padding;
        if (width <= 0) {
            return;
        }
        const double ratio = std::clamp(static_cast<double>(event.GetX() - padding) / width, 0.0, 1.0);
        // الوقت تحت المؤشر يظهر بـ 🎯 في خانة الوقت وتلميحًا (_on_slider_mouse_move)
        hoverTarget_ = length * ratio;
        seekSlider_->SetToolTip(wxU8(formatTime(*hoverTarget_)));
        updateInfoLabels();
    });
    seekSlider_->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& event) {
        event.Skip();
        hoverTarget_.reset();
        seekSlider_->UnsetToolTip();
        updateInfoLabels();
    });
    volumeSlider_->Bind(wxEVT_SLIDER, &MainWindow::onVolumeSlider, this);
}

void MainWindow::restoreGeometry() {
    const auto geometry = settings_.windowGeometry();
    if (geometry) {
        // الموضع يجب أن يكون على شاشة موجودة، وإلا تُفتح النافذة في المنتصف
        // بدل أن تضيع خارج المعروض.
        const wxPoint probe(geometry->x + geometry->width / 2, geometry->y + 20);
        if (wxDisplay::GetFromPoint(probe) != wxNOT_FOUND) {
            SetSize(geometry->x, geometry->y, geometry->width, geometry->height);
            return;
        }
    }
    Centre();
}

void MainWindow::saveGeometry() {
    // المصغّرة والمكبّرة وملء الشاشة ليست حجم المستخدم الحقيقي.
    if (IsIconized() || IsMaximized() || IsFullScreen()) {
        return;
    }
    const wxRect rect = GetRect();
    settings_.setWindowGeometry({rect.width, rect.height, rect.x, rect.y});
}

void MainWindow::updateWindowTitle() {
    const std::string base = i18n_.t("app_title") + " " + UMP_VERSION;
    if (currentPath_.empty()) {
        SetTitle(wxU8(base));
    } else if (!streamNowTitle_.empty() && streamNowPath_ == currentPath_ &&
               settings_.flag("radio_title_in_window", true)) {
        SetTitle(wxU8(streamNowTitle_ + " — " + hostDisplayName(currentPath_) + " — " + base));
    } else {
        SetTitle(wxU8(hostDisplayName(currentPath_) + " — " + base));
    }
}

void MainWindow::updateInfoLabels() {
    const double length = engine_.length();
    wxString current = "00:00";
    wxString remaining = "-00:00 / 00:00";
    wxColour currentColour = theme::colour("time_idle");
    if (!currentPath_.empty() && length > 0) {
        double position = engine_.position();
        bool seeking = false;
        if (holdingSeek_ && holdTarget_ >= 0) {
            position = holdTarget_;  // مسك السهم: الهدف قبل القفز الفعلي
            seeking = true;
        } else if (seekDragging_) {
            position = length * seekSlider_->GetValue() / kSeekSliderRange;
            seeking = true;
        } else if (seekPending_) {
            position = effectivePosition();  // المحرك لم يلحق القفزة بعد
        }
        double shown = position;
        if (!seeking && hoverTarget_) {
            shown = *hoverTarget_;  // الماوس فوق المنزلق: الوقت الذي سيُقفز إليه
        }
        if (seeking || hoverTarget_) {
            current = wxU8("🎯 " + formatTime(shown));
            currentColour = theme::colour("seek_target");
        } else {
            current = wxU8(formatTime(position));
            currentColour = theme::colour("time_playing");
        }
        remaining = wxU8("-" + formatTime(std::max(0.0, length - position)) + " / " +
                         formatTime(length));
        if (!seekDragging_) {
            seekSlider_->SetValue(static_cast<int>(
                std::lround(std::clamp(position / length, 0.0, 1.0) * kSeekSliderRange)));
        }
    } else if (!seekDragging_) {
        seekSlider_->SetValue(0);
    }
    if (timeCurrentLabel_->GetLabel() != current) {
        timeCurrentLabel_->SetLabel(current);
        timeCurrentLabel_->SetForegroundColour(currentColour);
    }
    if (timeRemainingTotalLabel_->GetLabel() != remaining) {
        timeRemainingTotalLabel_->SetLabel(remaining);
    }

    // «الحالة  |  الصيغة»
    std::string info = i18n_.t(currentPath_.empty() ? "status_waiting_file" : stateKey(state_));
    if (!currentPath_.empty()) {
        info += "  |  " + currentFormat_;
    }
    const wxString infoText = wxU8(info);
    if (mediaInfoLabel_->GetLabel() != infoText) {
        mediaInfoLabel_->SetLabel(infoText);
    }
    controlsPanel_->Layout();
    headerPanel_->Layout();
}

void MainWindow::rebuildRecentMenu() {
    if (!recentMenu_) {
        return;
    }
    while (recentMenu_->GetMenuItemCount() > 0) {
        recentMenu_->Delete(recentMenu_->FindItemByPosition(0));
    }
    const std::vector<std::string> recent = settings_.recentFiles();
    if (recent.empty()) {
        auto* item = recentMenu_->Append(ID_RECENT_FIRST, wxU8(i18n_.t("menu_recent_files_empty")));
        item->Enable(false);
        return;
    }
    const int limit = std::min(settings_.maxRecentFiles(), ID_RECENT_LAST - ID_RECENT_FIRST + 1);
    int count = 0;
    for (const auto& path : recent) {
        if (count >= limit) {
            break;
        }
        // رقم المفتاح (1..9 ثم 0) حرف الوصول للعنصر.
        std::string prefix;
        if (count < 10) {
            prefix = "&" + std::to_string((count + 1) % 10) + "  ";
        }
        recentMenu_->Append(ID_RECENT_FIRST + count,
                            wxU8(prefix + escapeMenuText(hostDisplayName(path))));
        ++count;
    }
}

std::string MainWindow::hostDisplayName(const std::string& entry) const {
    if (const auto title = entryTitles_.find(entry); title != entryTitles_.end() && !title->second.empty()) {
        return title->second;
    }
    std::string name = ump::formats::displayName(entry);
    return name.empty() ? entry : name;
}

// ===================================================================== الأحداث

void MainWindow::onMenu(wxCommandEvent& event) {
    const auto found = menuActions_.find(event.GetId());
    if (found != menuActions_.end() && found->second) {
        found->second();
    }
}

void MainWindow::onRecentFile(wxCommandEvent& event) {
    const int index = event.GetId() - ID_RECENT_FIRST;
    const auto recent = settings_.recentFiles();
    if (index < 0 || index >= static_cast<int>(recent.size())) {
        return;
    }
    openPath(recent[static_cast<std::size_t>(index)]);
}

void MainWindow::onClose(wxCloseEvent& event) {
    if (closing_) {
        event.Skip();
        return;
    }
    if (recorder_ && recorder_->isRecording() && event.CanVeto()) {
        wxMessageDialog dialog(this, wxU8(i18n_.t("msg_confirm_exit_recording_options")), wxU8(i18n_.t("title_warning")),
                               wxYES_NO | wxCANCEL | wxICON_WARNING);
        dialog.SetYesNoCancelLabels(wxU8(i18n_.t("btn_exit_and_save")), wxU8(i18n_.t("btn_exit_discard")),
                                    wxU8(i18n_.t("btn_cancel_action")));
        const int answer = dialog.ShowModal();
        if (answer == wxID_YES) {
            recorder_->stopForExit();
        } else if (answer == wxID_NO) {
            recorder_->discardRecording();
        } else {
            event.Veto();
            return;
        }
    }
    closing_ = true;
    *alive_ = false;  // فحص الراديو في الخلفية يتوقف
    *updateCancel_ = true;  // تنزيل تحديث جارٍ يتوقف ويُحذف ما نزل منه
    unregisterEditorHotkeys(false);
    if (mediaEditor_) {
        mediaEditor_->destroyForExit();
    }
    stopAllCaptures();
    stopScheduledRecordings();
    stopReconnecting();
    if (stopServerCallback) {
        stopServerCallback();
    }
    timer_.Stop();
    sleepTimer_.Stop();
    stopSilenceAnalysis();
    stopHoldSeek();
    holdSeekTimer_.Stop();
    messageTimer_.Stop();
    manualAnnounceTimer_.Stop();
    unregisterGlobalMediaKeys();
    savePosition();
    saveGeometry();
    if (!currentPath_.empty()) {
        settings_.setLastMedia(currentPath_);
    }
    settings_.save();
    history_.save();

    engine_.setStateHandler({});
    engine_.setErrorHandler({});
    engine_.setLengthHandler({});
    engine_.setMediaHandler({});
    engine_.stop();
    announcer_.cancel();
    event.Skip();
}

void MainWindow::onTimer(wxTimerEvent&) {
    if (closing_) {
        return;
    }
    // احتياط: لو ضاع حدث إفلات السهم (النافذة فقدت التركيز مثلًا).
    if (holdingSeek_ && !(wxGetKeyState(WXK_RIGHT) || wxGetKeyState(WXK_LEFT))) {
        stopHoldSeek();
    }
    // قفزة مؤجلة لحد ما الملف يجهز (End والأرقام الجانبية).
    if (pendingSeek_ && engine_.length() > 0 && state_ != ump::PlayerState::Opening) {
        auto action = std::move(pendingSeek_);
        pendingSeek_ = nullptr;
        action();
    }
    // معلومات الملف بعد أن تُعرف مدته (أو بعد ثانيتين بدونها)
    if (fileInfoPending_ && (engine_.length() > 0 || ++fileInfoTicks_ > 13)) {
        fileInfoPending_ = false;
        announceFileInfo();
    }
    // ما يعمل الآن في آخر خانة بشريط الحالة، كل ثانية ونصف
    if (++indicatorTicks_ >= 10) {
        indicatorTicks_ = 0;
        refreshIndicators();
    }
    sleepTick();
    if (++streamPollTicks_ >= 7) {
        streamPollTicks_ = 0;
        pollStreamTitle();
    }
    updateInfoLabels();
    if (!hasVideo_ && state_ == ump::PlayerState::Playing && engine_.hasVideoOutput()) {
        applyMediaLayout(true);
    }
    // فصول VLC تُقرأ بعد بدء التشغيل (لا تُعرف قبله).
    if (vlcChaptersPending_ && state_ == ump::PlayerState::Playing && engine_.length() > 0) {
        vlcChaptersPending_ = false;
        applyChapters(currentPath_, ump::chapters::normalize(engine_.chapters()));
    }
    watchChapterChange();
    // بعد قفزة بثانية، ولا أثناء مسك السهم (is_recovering_from_seek).
    if (state_ == ump::PlayerState::Playing && !holdingSeek_ && nowMillis() - lastSeekMillis_ > 1000) {
        const double position = effectivePosition();
        watchSubtitles(position);
        watchLoop(position);
        watchSilenceSkip(position);
    }
    if (++saveTicks_ >= kSaveEveryTicks) {
        saveTicks_ = 0;
        savePosition();
        if (settings_.isDirty()) {
            settings_.save();
        }
    }
}

void MainWindow::onCharHook(wxKeyEvent& event) {
    if (closing_) {
        event.Skip();
        return;
    }
    const int key = event.GetKeyCode();
    const bool ctrl = event.ControlDown();
    const bool alt = event.AltDown();
    const bool shift = event.ShiftDown();
    const bool plain = !ctrl && !alt && !shift;
    // المفاتيح المساعدة وحدها ليست أمرًا
    if (key != WXK_SHIFT && key != WXK_CONTROL && key != WXK_ALT && key != WXK_WINDOWS_LEFT &&
        key != WXK_WINDOWS_RIGHT) {
        markKeyPress();
    }

    // Tab مقفول: التنقل بين الأزرار ممنوع، كما في النسخة البايثون.
    if (key == WXK_TAB) {
        return;
    }

    // المفاتيح الثابتة (core/shortcuts.py: fixed). الباقي اختصارات القوائم.
    if (key == WXK_F11) {
        toggleFullScreen();
        return;
    }
    if (key == WXK_ESCAPE && IsFullScreen()) {
        toggleFullScreen();
        return;
    }
    if (key == WXK_SPACE && plain) {
        togglePlayPause();
        return;
    }
    if (key == WXK_SPACE && ctrl && !alt && !shift) {
        stopPlayback();
        return;
    }
    if (key == WXK_LEFT || key == WXK_RIGHT) {
        // خطوات التقديم من الإعدادات (seek_step_*).
        const char* kind = "normal";
        if (ctrl && shift) {
            kind = "ctrl_shift";
        } else if (ctrl) {
            kind = "ctrl";
        } else if (shift) {
            kind = "shift";
        } else if (alt) {
            kind = "alt";
        }
        int delta = settings_.seekStep(kind);
        if (key == WXK_LEFT) {
            delta = -delta;
        }
        // البث بلا مدة: كل ضغطة قفزة، بلا تقديم متواصل. السهم وحده:
        // المسك يسرّع التقديم (_start_hold_seek). ومع مفتاح مساعد: قفزة.
        const bool liveStream =
            timeshift_.has_value() || (ump::formats::isStreamUrl(currentPath_) && engine_.length() <= 0);
        if (liveStream || !plain) {
            seekRelative(delta);
        } else if (holdingKey_ != key) {
            holdingKey_ = key;
            startHoldSeek(key, delta);
        }
        return;
    }
    if (key == WXK_UP || key == WXK_DOWN) {
        if (alt && !ctrl) {
            changeSpeed(engine_.rate() + (key == WXK_UP ? kSpeedStep : -kSpeedStep));
            return;
        }
        changeVolume((ctrl ? 20 : 5) * (key == WXK_UP ? 1 : -1));
        return;
    }
    if (key == WXK_HOME && plain) {
        seekToStart();
        return;
    }
    if (key == WXK_END && plain) {
        seekToNearEnd();
        return;
    }
    // التنقل بين ملفات المجلد بـ PageUp وPageDown يطفئه خيار enable_folder_navigation
    const bool folderNavigation = settings_.flag("enable_folder_navigation", true);
    if (key == WXK_PAGEDOWN && plain && folderNavigation) {
        playNext();
        return;
    }
    if (key == WXK_PAGEUP && plain && folderNavigation) {
        playPrevious();
        return;
    }
    if (key == WXK_NUMPAD0) {
        if (alt && !ctrl && !shift) {
            changeSpeed(1.0);
        } else if (plain) {
            seekToStart();
        }
        return;
    }
    if (plain && key >= WXK_NUMPAD1 && key <= WXK_NUMPAD9) {
        seekToPercent((key - WXK_NUMPAD1 + 1) * 10);
        return;
    }

    // اختصارات بلا عنصر قائمة في النسخة البايثون («الانتقال إلى وقت»
    // و«تسمية علامة»): تُطابق هنا بالتركيبة التي اختارها المستخدم. وCtrl+Alt+B
    // يُفحص قبل اختصارات القوائم، فلا يأخذه Ctrl+B.
    wxString combo;
    if (ctrl) combo += "Ctrl+";
    if (alt) combo += "Alt+";
    if (shift) combo += "Shift+";
    if (key >= 'A' && key <= 'Z') {
        combo += static_cast<wchar_t>(key);
    } else if (key >= '0' && key <= '9') {
        combo += static_cast<wchar_t>(key);
    } else if (key >= WXK_F1 && key <= WXK_F24) {
        combo += wxString::Format("F%d", key - WXK_F1 + 1);
    }
    const std::pair<const char*, std::function<void()>> keyboardOnly[] = {
        {"go_to_time", [this] { goToTime(); }},
        {"bookmark_rename", [this] { renameBookmark(); }},
        {"diagnostics", [this] { exportDiagnostics(); }},
        {"quick_record", [this] { quickRecord(); }},
    };
    for (const auto& [id, action] : keyboardOnly) {
        const wxString wanted = wxString::FromAscii(ump::shortcuts::forMenu(id, settings_).c_str());
        if (!combo.empty() && !wanted.empty() && combo.CmpNoCase(wanted) == 0) {
            action();
            return;
        }
    }

    event.Skip();
}

void MainWindow::onEngineState(wxThreadEvent& event) {
    if (closing_) {
        return;
    }
    const auto state = static_cast<ump::PlayerState>(event.GetInt());
    // VLC يرسل «تخزين مؤقت» طوال التشغيل (خاصة بعد كل قفزة): ليس فتحًا
    // جديدًا، فلا يغيّر الحالة الظاهرة من «قيد التشغيل» أو «متوقف مؤقتًا».
    if (state == ump::PlayerState::Buffering &&
        (state_ == ump::PlayerState::Playing || state_ == ump::PlayerState::Paused)) {
        return;
    }
    state_ = state;
    if (state == ump::PlayerState::Playing) {
        reconnectAttempt_ = 0;
        updateStationGain();
    }
    // إيقاف مؤقت من غير زر التشغيل (مؤقت النوم أو مفاتيح الوسائط)
    if (state == ump::PlayerState::Paused && !pausedAt_) {
        pausedAt_ = std::chrono::steady_clock::now();
    }
    SetStatusText(wxU8(i18n_.t(stateKey(state))), 0);
    updatePlayButton();
    updateInfoLabels();
    if (state == ump::PlayerState::Playing && !hasVideo_ && engine_.hasVideoOutput()) {
        applyMediaLayout(true);
    }
    if (!currentPath_.empty() &&
        (state == ump::PlayerState::Playing || state == ump::PlayerState::Paused ||
         state == ump::PlayerState::Stopped || state == ump::PlayerState::Ended)) {
        if (!(timeshift_ && (state == ump::PlayerState::Ended || state == ump::PlayerState::Stopped))) {
            announce(i18n_.t(stateKey(state)), "announce_playback_state");
        }
    }
    if (state == ump::PlayerState::Ended) {
        handleEnded();
    }
}

void MainWindow::onEngineError(wxThreadEvent& event) {
    if (closing_) {
        return;
    }
    const std::string message = toUtf8(event.GetString());
    if (!message.empty()) {
        ump::logging::warning("محرك التشغيل: " + message);
    }
    // تعطل بث مباشر (انقطاع الشبكة): إعادة اتصال لا رسالة خطأ
    if (tryReconnect()) {
        return;
    }
    state_ = ump::PlayerState::Error;
    SetStatusText(wxU8(i18n_.t("status_error_open")), 0);
    updatePlayButton();
    announce(i18n_.t("status_error_open"), {}, true);
}

void MainWindow::onIpcOpen(wxThreadEvent& event) {
    if (closing_) {
        return;
    }
    handleIpcMessage(event.GetPayload<ump::ipc::Message>(), true);
}

void MainWindow::onSeekThumbTrack(wxScrollEvent&) {
    seekDragging_ = true;
    updateInfoLabels();
}

void MainWindow::onSeekThumbRelease(wxScrollEvent&) {
    if (!seekDragging_) {
        return;
    }
    seekDragging_ = false;
    const double length = engine_.length();
    if (length > 0) {
        seekTo(length * seekSlider_->GetValue() / kSeekSliderRange, true);
    }
}

void MainWindow::onVolumeSlider(wxCommandEvent&) {
    const int value = volumeSlider_->GetValue();
    engine_.setVolume(scaledVolume(value));
    settings_.setVolume(value);
    volumePercentLabel_->SetLabel(wxString::Format("%d%%", value));
    controlsPanel_->Layout();
    lastAnnouncedVolume_ = value;
    announce(i18n_.format("announce_volume", {{"percent", std::to_string(value)}}),
             "announce_volume_changes");
}

// ===================================================================== الفتح

void MainWindow::openPath(const std::string& path) {
    if (path.empty()) {
        return;
    }
    if (ump::formats::isStreamUrl(path)) {
        openStream(path);
        return;
    }
    const auto fsPath = ump::paths::pathFromUtf8(path);
    std::error_code error;
    if (std::filesystem::is_directory(fsPath, error)) {
        openFolderPath(path);
        return;
    }
    if (!std::filesystem::exists(fsPath, error)) {
        announce(i18n_.t("file_not_found"), {}, true);
        return;
    }
    if (ump::formats::isPlaylistExtension(ump::formats::extensionOf(path))) {
        loadPlaylistFile(path, true);
        return;
    }
    playlist_.loadFolderOf(path);
    playCurrent(true);
}

void MainWindow::openPaths(const std::vector<std::string>& paths) {
    if (paths.empty()) {
        return;
    }
    if (paths.size() == 1) {
        openPath(paths[0]);
        return;
    }
    std::vector<std::string> entries;
    for (const auto& path : paths) {
        if (!path.empty() && (ump::formats::isStreamUrl(path) || ump::formats::isMediaFile(path))) {
            entries.push_back(path);
        }
    }
    if (entries.size() <= 1) {
        openPath(entries.empty() ? paths[0] : entries[0]);
        return;
    }
    // عدة ملفات: ألبوم بالترتيب بدءًا من أولها.
    playlist_.setEntries(entries);
    playCurrent(true);
}

void MainWindow::postIpcMessage(ump::ipc::Message message) {
    if (closing_) {
        return;
    }
    auto* event = new wxThreadEvent(EVT_UMP_IPC_OPEN);
    event->SetPayload<ump::ipc::Message>(std::move(message));
    wxQueueEvent(this, event);
}

void MainWindow::handleIpcMessage(const ump::ipc::Message& message, bool fromOtherInstance) {
    const auto& paths = message.paths;
    const std::string& command = message.command;
    if (command == "SCHEDULED") {
        // البرنامج مفتوح أصلًا ويراقب مواعيده: لا يُقدَّم على ما يفعله المستخدم
        checkSchedules();
        return;
    }
    if ((command == "CONVERT" || command == "OPEN_MULTI") && !paths.empty()) {
        // «تحويل» من قائمة السياق: ويندوز يشغّل نسخة لكل ملف، فتُجمع في محوّل واحد
        showConverter(paths);
        return;
    }
    if (command == "CONVERT_FOLDER" && !paths.empty()) {
        const auto files = ump::formats::listMediaInFolder(ump::paths::pathFromUtf8(paths.front()));
        if (files.empty()) {
            wxMessageBox(wxU8(i18n_.t("converter_error_no_files")), wxU8(i18n_.t("converter_dialog_title")), wxICON_WARNING);
            return;
        }
        showConverter(files);
        return;
    }
    if (command == "USER_GUIDE") {
        showUserGuide();
        return;
    }
    if (command == "EXPORT_SHORTCUTS") {
        exportShortcutsDoc();
        return;
    }
    if (!paths.empty()) {
        openPath(paths.front());
        if (fromOtherInstance) {
            raiseToFront();
        }
    }
}

void MainWindow::showConverter(const std::vector<std::string>& files) {
    // نافذة مستقلة واحدة: الملفات الجديدة تُضاف إليها إن كانت مفتوحة
    if (converter_) {
        if (!files.empty()) {
            converter_->addFiles(files);
        }
        converter_->Raise();
        converter_->Show();
        return;
    }
    converter_ = new ConverterFrame(i18n_, settings_, [this](const std::string& text) { announce(text, {}, true); }, files);
    converter_->Show();
    converter_->Raise();
}

void MainWindow::showRecorder() {
    // نافذة مستقلة واحدة؛ فتحها وهي مفتوحة يبدأ التسجيل أو يوقفه (Ctrl+R)
    if (recorder_) {
        recorder_->Show();
        recorder_->Raise();
        return;
    }
    recorder_ = new RecorderFrame(i18n_, settings_, [this](const std::string& text) { announce(text, {}, true); });
    recorder_->setBraille([this](const std::string& text) { return announcer_.braille(text); });
    recorder_->setAfterSave([this](const std::string& path) { openPath(path); },
                            [this](const std::string& path) {
                                MediaEditorFrame* editor = ensureMediaEditor();
                                editor->loadFile(path);
                                editor->Show();
                                editor->Raise();
                            });
    recorder_->Show();
    recorder_->Raise();
}

void MainWindow::startForScheduledRecording() {
    Iconize(true);
    checkSchedules();
}

void MainWindow::resumeLastMediaIfEnabled() {
    // عند فتح البرنامج بلا ملف: آخر ما سُمع من سجل الاستماع، من موضعه
    // (resume_last_media). المحطات تُتخطى لو الراديو متوقف أو أُطفئ
    // «استكمال آخر محطة».
    if (!settings_.resumeLast() || !playlist_.empty()) {
        return;
    }
    const bool radioOn =
        settings_.flag("radio_enabled", true) && settings_.flag("radio_resume_station", true);
    for (const auto& entry : history_.newestFirst()) {
        if (ump::formats::isStreamUrl(entry.path)) {
            if (!radioOn) {
                continue;
            }
        } else {
            std::error_code error;
            if (!std::filesystem::exists(ump::paths::pathFromUtf8(entry.path), error)) {
                return;
            }
        }
        openHistoryEntry(entry);
        return;
    }
}

void MainWindow::raiseToFront() {
    if (IsIconized()) {
        Iconize(false);
    }
    Show(true);
    Raise();
    SetFocus();
}

void MainWindow::openFile() {
    const wxString wildcard =
        wxU8(i18n_.t("wildcard_media")) +
        "|*.mp3;*.wav;*.flac;*.m4a;*.m4b;*.aac;*.ogg;*.oga;*.opus;*.wma;*.aiff;*.ape;"
        "*.mp4;*.mkv;*.avi;*.mov;*.wmv;*.flv;*.webm;*.mpg;*.mpeg;*.m4v;*.3gp;*.ts;*.m2ts;"
        "*.vob;*.ogv;*.rm;*.rmvb;*.asf;*.divx;*.f4v;*.mxf;*.wtv;*.y4m;*.nut;*.m3u;*.m3u8;*.pls|" +
        wxU8(i18n_.t("wildcard_playlists")) + "|*.m3u;*.m3u8;*.pls|" +
        wxU8(i18n_.t("wildcard_all")) + "|*.*";
    const std::string title = i18n_.t("dialog_open_title");
    wxFileDialog dialog(this, wxU8(title), "", "", wildcard,
                        wxFD_OPEN | wxFD_FILE_MUST_EXIST | wxFD_MULTIPLE);
    if (dialog.ShowModal() != wxID_OK) {
        SetFocus();
        return;
    }
    wxArrayString chosen;
    dialog.GetPaths(chosen);
    std::vector<std::string> paths;
    for (const auto& path : chosen) {
        paths.push_back(toUtf8(path));
    }
    openPaths(paths);
    SetFocus();
}

void MainWindow::openFolder() {
    const std::string title = i18n_.t("dialog_open_folder_title");
    wxDirDialog dialog(this, wxU8(title), "", wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    if (dialog.ShowModal() == wxID_OK) {
        openFolderPath(toUtf8(dialog.GetPath()));
    }
    SetFocus();
}

void MainWindow::openUrl() {
    const std::string url = askForUrl(this, i18n_);
    SetFocus();
    if (url.empty()) {
        return;
    }
    if (!ump::formats::isStreamUrl(url)) {
        openPath(url);  // مسار ملف كُتب في خانة الرابط
        return;
    }
    openStream(url);
}

void MainWindow::showPlaylistDialog() {
    int playIndex = -1;
    int result = wxID_CANCEL;
    {
        PlaylistDialog dialog(this, *this);
        result = dialog.ShowModal();
        playIndex = dialog.playRequested();
    }
    if (result == wxID_OK && playIndex >= 0 && playlist_.moveTo(playIndex)) {
        savePosition();
        playCurrent(true);
    }
    SetFocus();
}

void MainWindow::savePlaylist() {
    hostSavePlaylistAs(this);
    SetFocus();
}

bool MainWindow::hostSavePlaylistAs(wxWindow* parent) {
    if (playlist_.empty()) {
        announce(i18n_.t("pl_error_empty"), {}, true);
        return false;
    }
    std::string title = i18n_.t("pl_btn_save");
    while (!title.empty() && title.back() == '.') {
        title.pop_back();
    }
    wxFileDialog dialog(parent, wxU8(title), wxU8(playlistLastFolder()), "",
                        wxU8(i18n_.t("wildcard_m3u8")) + "|*.m3u8",
                        wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dialog.ShowModal() != wxID_OK) {
        return false;
    }
    std::string path = toUtf8(dialog.GetPath());
    std::string lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.size() < 5 || lower.compare(lower.size() - 5, 5, ".m3u8") != 0) {
        path += ".m3u8";
    }
    // M3U8: UTF-8، وأسماء البث في #EXTINF لأنها أوضح من الروابط.
    std::ofstream out(ump::paths::pathFromUtf8(path), std::ios::binary | std::ios::trunc);
    out << "#EXTM3U\n";
    for (const auto& entry : playlist_.entries()) {
        if (ump::formats::isStreamUrl(entry)) {
            out << "#EXTINF:-1," << hostDisplayName(entry) << "\n";
        }
        out << entry << "\n";
    }
    out.close();
    if (!out) {
        showOpenError(i18n_.format("pl_error_save", {{"error", path}}));
        return false;
    }
    settings_.setText("playlist_last_folder", ump::paths::pathToUtf8(ump::paths::pathFromUtf8(path).parent_path()));
    announce(i18n_.format("pl_announce_saved",
                          {{"name", ump::paths::toUtf8(
                                        ump::paths::pathFromUtf8(path).filename().wstring())}}),
             {}, true);
    return true;
}

bool MainWindow::hostOpenPlaylistFile(wxWindow* parent) {
    std::string title = i18n_.t("pl_btn_open");
    while (!title.empty() && title.back() == '.') {
        title.pop_back();
    }
    wxFileDialog dialog(parent, wxU8(title), wxU8(playlistLastFolder()), "",
                        wxU8(i18n_.t("wildcard_playlists")) + "|*.m3u;*.m3u8;*.pls|" +
                            wxU8(i18n_.t("wildcard_all")) + "|*.*",
                        wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK) {
        return false;
    }
    return loadPlaylistFile(toUtf8(dialog.GetPath()), false);
}

bool MainWindow::loadPlaylistFile(const std::string& path, bool play) {
    const auto fsPath = ump::paths::pathFromUtf8(path);
    {
        std::ifstream probe(fsPath, std::ios::binary);
        if (!probe) {
            showOpenError(i18n_.format("pl_error_open", {{"error", ump::paths::pathToUtf8(fsPath.filename())}}));
            return false;
        }
    }
    std::map<std::string, std::string> titles;
    const auto items = ump::formats::parsePlaylistFile(fsPath, &titles);
    if (items.empty() || !playlist_.setEntries(items) || playlist_.empty()) {
        showOpenError(i18n_.t("pl_error_no_playable"));
        return false;
    }
    // أسماء العناصر من الملف (المحطات بأسمائها لا بروابطها)
    for (const auto& [entry, title] : titles) {
        entryTitles_[entry] = title;
    }
    settings_.setText("playlist_last_folder", ump::paths::pathToUtf8(fsPath.parent_path()));
    settings_.addRecentFile(path);
    rebuildRecentMenu();
    const std::string name = ump::paths::toUtf8(fsPath.stem().wstring());
    announce(i18n_.format("pl_announce_loaded",
                          {{"name", name},
                           {"items", i18n_.countPhrase("count_items",
                                                       static_cast<long long>(playlist_.size()))}}),
             "announce_playlist_position");
    const std::size_t missing = items.size() - playlist_.size();
    if (missing > 0) {
        announce(i18n_.format("pl_announce_missing",
                              {{"items", i18n_.countPhrase("count_items",
                                                           static_cast<long long>(missing))}}),
                 "announce_navigation_blocked");
    }
    if (play) {
        savePosition();
        playCurrent(false);
    }
    return true;
}

void MainWindow::openFolderPath(const std::string& folder) {
    const auto files = ump::formats::listMediaInFolder(ump::paths::pathFromUtf8(folder));
    if (files.empty()) {
        announce(i18n_.t("announce_folder_no_media"), "announce_navigation_blocked");
        return;
    }
    playlist_.setEntries(files);
    playCurrent(true);
}

void MainWindow::openStream(const std::string& url) {
    savePosition();
    playlist_.loadSingle(url);
    playCurrent(true);
}

void MainWindow::playCurrent(bool announceFile) {
    const std::string path = playlist_.current();
    if (path.empty()) {
        return;
    }
    if (!currentPath_.empty() && currentPath_ != path) {
        savePosition();
    }
    currentPath_ = path;
    fileInfoPending_ = false;
    pausedAt_.reset();
    const bool stream = ump::formats::isStreamUrl(path);
    // مقطع من بث محفوظ: لا يدخل الملفات الأخيرة ولا يُستأنف ولا يُعلن كملف
    const bool timeshiftSegment = isTimeshiftPath(path);
    const std::string returningLive = stream ? takeReturningLive() : std::string();
    onMediaOpened(path, stream);
    if (stream) {
        currentFormat_ = i18n_.t("stream_format");
    } else {
        // الامتداد المعروف، وإلا اسم الصيغة من المحتوى (media_probe.format_label)
        currentFormat_ = ump::media_probe::formatLabel(path);
    }

    double start = 0.0;
    bool resumed = false;
    if (timeshiftSegment) {
        start = takeTimeshiftOffset();
    } else if (settings_.autoResume() && !stream) {
        const double saved = settings_.positionFor(path);
        if (saved > 1.0) {
            start = settings_.smartRewind() ? std::max(0.0, saved - 5.0) : saved;
            resumed = start > 1.0;
        }
    }

    const std::string name = hostDisplayName(path);
    fileLabel_->SetLabel(wxU8(name));
    fileLabel_->SetName(wxU8(name));
    lastStreamTitle_.clear();
    streamNowPath_.clear();
    streamNowTitle_.clear();
    updateWindowTitle();
    resetLoop();
    stopSilenceAnalysis();
    if (settings_.flag("skip_silence", false) && !timeshiftSegment) {
        analyzeSilences(path);
    }
    loadChapters(path);
    loadSubtitles(path);
    // من المحتوى: صوت باسم .mp4 لا يُظهر مساحة فيديو سوداء
    applyMediaLayout(!stream && ump::media_probe::hasVideo(path));

    applyVolume();
    // السرعة المحفوظة لهذا الملف (file_speeds)، أو العادية.
    engine_.setRate(stream ? 1.0 : settings_.fileSpeed(path));
    if (!engine_.open(path, start)) {
        SetStatusText(wxU8(i18n_.t("status_error_open")), 0);
        // إن كان المحرك يعمل فقد أرسل حدث خطأ يُعلَن في onEngineError.
        if (!engine_.available()) {
            announce(i18n_.t("status_error_open"), {}, true);
        }
        return;
    }
    if (!timeshiftSegment) {
        settings_.setLastMedia(path);
        settings_.addRecentFile(path);
        settings_.save();
        rebuildRecentMenu();
        recordHistory(path, stream);
    }
    updateInfoLabels();

    if (!returningLive.empty()) {
        // عودة للمباشر من الرجوع في البث: جملة واحدة بدل «تم تحميل الملف»
        announce(returningLive, {}, true);
    } else if (announceFile && !timeshiftSegment) {
        announce(i18n_.format("announce_file_loaded", {{"name", name}}), "announce_file_loaded");
        if (stream) {
            announce(i18n_.t("announce_stream_info"), "announce_file_info");
            announcePlaylistPosition();
        } else {
            // الصيغة والجودة والمدة تُقال حين تُعرف المدة (onTimer)، ثم الموضع في القائمة
            fileInfoPending_ = true;
            fileInfoTicks_ = 0;
        }
    }
    if (resumed) {
        announce(i18n_.format("announce_resume_position", {{"time", formatTime(start)}}),
                 "announce_resume_position");
    }
}

// =================================================================== التشغيل

void MainWindow::togglePlayPause() {
    if (currentPath_.empty()) {
        if (!playlist_.empty()) {
            if (playlist_.currentIndex() < 0) {
                playlist_.moveTo(0);
            }
            playCurrent(true);
        }
        return;
    }
    // بعد النهاية أو الإيقاف التام: فتح من جديد، فيُستكمل من الموضع المحفوظ.
    if (state_ == ump::PlayerState::Ended || state_ == ump::PlayerState::Stopped ||
        state_ == ump::PlayerState::Error) {
        playCurrent(false);
        return;
    }
    if (engine_.isPlaying()) {
        pausedAt_ = std::chrono::steady_clock::now();
        engine_.pause();
        return;
    }
    // الرجوع الذكي: بعد توقف طويل يرجع ثوانيَ ليتذكر المستخدم آخر ما سمع
    // (core/smart_rewind.py): 3 بعد دقيقة، و5 بعد عشر دقائق، و10 بعد ساعة
    int rewind = 0;
    if (state_ == ump::PlayerState::Paused && pausedAt_ && !ump::formats::isStreamUrl(currentPath_) &&
        settings_.smartRewind()) {
        const auto paused =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - *pausedAt_).count();
        rewind = paused >= 3600 ? 10 : paused >= 600 ? 5 : paused >= 60 ? 3 : 0;
    }
    pausedAt_.reset();
    engine_.play();
    if (rewind) {
        engine_.seek(std::max(0.0, effectivePosition() - rewind));
        announce(i18n_.format("announce_smart_rewind", {{"amount", i18n_.countPhrase("count_seconds", rewind)}}),
                 "announce_resume_position");
    }
}

void MainWindow::stopPlayback() {
    // إعلان التوقف يأتي مع حدث حالة المشغل.
    if (currentPath_.empty()) {
        return;
    }
    savePosition();
    endFastSilence();
    stopReconnecting();
    engine_.stop();
}

void MainWindow::playNext() {
    if (cycleStation(1)) {
        return;
    }
    if (!playlist_.hasNext()) {
        announce(i18n_.t("announce_no_next_file"), "announce_navigation_blocked");
        return;
    }
    savePosition();
    playlist_.next();
    playCurrent(true);
}

void MainWindow::playPrevious() {
    if (cycleStation(-1)) {
        return;
    }
    if (!playlist_.hasPrevious()) {
        announce(i18n_.t("announce_no_previous_file"), "announce_navigation_blocked");
        return;
    }
    savePosition();
    playlist_.previous();
    playCurrent(true);
}

void MainWindow::handleEnded() {
    if (currentPath_.empty()) {
        return;
    }
    // الرجوع في البث: نهاية مقطع تكمل في تاليه
    if (timeshift_) {
        timeshiftContinue();
        return;
    }
    // بث مباشر انقطع: يعود إليه وحده
    if (tryReconnect()) {
        return;
    }
    settings_.clearPosition(currentPath_);
    // مؤقت النوم على «نهاية الملف» يسبق إجراء النهاية العادي: المستخدم طلب
    // التوقف هنا بالذات، والانتقال للملف التالي يخالف طلبه.
    if (sleepAtEndOfFile_) {
        sleepAtEndOfFile_ = false;
        announce(i18n_.t("announce_sleep_timer_fired"), "announce_sleep_timer");
        applySleepTimerAction();
        return;
    }
    const std::string action = settings_.onPlaybackEndedAction();
    if (action == "next_file" && playlist_.hasNext()) {
        playlist_.next();
        playCurrent(true);
        return;
    }
    if (action == "repeat_file") {
        engine_.open(currentPath_, 0.0);
        applyVolume();
    }
}

double MainWindow::effectivePosition() {
    if (holdingSeek_ && holdTarget_ >= 0) {
        return holdTarget_;
    }
    if (seekPending_) {
        const double actual = engine_.position();
        // المحرك لحق القفزة (فرق أقل من 0.4 ثانية)، أو مضت 3 ثوانٍ احتياطًا.
        if (std::abs(actual - lastSeekTarget_) < 0.4 || nowMillis() - lastSeekMillis_ > 3000) {
            seekPending_ = false;
            return actual;
        }
        return lastSeekTarget_;
    }
    return engine_.position();
}

void MainWindow::markSeek(double target) {
    lastSeekTarget_ = target;
    lastSeekMillis_ = nowMillis();
    seekPending_ = true;
}

void MainWindow::performSeek(double target) {
    endFastSilence();
    // بعد النهاية أو الإيقاف التام لا يقبل VLC القفز: يُفتح الملف من الهدف.
    if (state_ == ump::PlayerState::Ended || state_ == ump::PlayerState::Stopped) {
        applyVolume();
        engine_.open(currentPath_, target);
    } else {
        engine_.seek(target);
    }
    markSeek(target);
    updateInfoLabels();
}

void MainWindow::seekTo(double seconds, bool speak) {
    if (currentPath_.empty()) {
        return;
    }
    const double length = engine_.length();
    double target = std::max(0.0, seconds);
    if (length > 0) {
        target = std::min(target, length);
    }
    performSeek(target);
    if (speak) {
        announceSeek(target, "numpad", 0.0, false);
    }
}

void MainWindow::seekRelative(int seconds) {
    if (currentPath_.empty()) {
        return;
    }
    // بث مباشر أو رجوع فيه: الهدف وقت بث
    if (timeshiftSeek(seconds, true)) {
        return;
    }
    // المدة تُقرأ مرة واحدة.
    const double length = engine_.length();
    endFastSilence();
    const double target = effectivePosition() + seconds;
    const double clamped = length > 0 ? std::clamp(target, 0.0, length) : std::max(0.0, target);
    engine_.seek(clamped);
    markSeek(clamped);
    updateInfoLabels();
    const char* type = std::abs(seconds) <= settings_.seekStep("normal") ? "seconds" : "minutes";
    announceSeek(clamped, type, seconds, true);
}

void MainWindow::seekToPercent(int percent) {
    if (currentPath_.empty()) {
        return;
    }
    if (deferUntilDurationKnown([this, percent] { seekToPercent(percent); })) {
        return;
    }
    const double target = engine_.length() * percent / 100.0;
    rememberJump();
    performSeek(target);
    announceSeek(target, "numpad", 0.0, false);
}

void MainWindow::seekToStart() {
    if (currentPath_.empty()) {
        return;
    }
    rememberJump();
    performSeek(0.0);
    announceSeek(0.0, "numpad", 0.0, false);
}

void MainWindow::seekToNearEnd() {
    if (currentPath_.empty()) {
        return;
    }
    // أثناء الرجوع في البث: End عودة للمباشر
    if (timeshift_) {
        timeshiftGoLive();
        return;
    }
    if (deferUntilDurationKnown([this] { seekToNearEnd(); })) {
        return;
    }
    const double target = std::max(0.0, engine_.length() - 5.0);
    rememberJump();
    performSeek(target);
    announceSeek(target, "numpad", 0.0, false);
}

void MainWindow::rememberJump() {
    // قبل قفزة بعيدة: الموضع يُحفظ، فيرجع إليه المستخدم إن ضغط بالخطأ.
    if (!currentPath_.empty() && !ump::formats::isStreamUrl(currentPath_)) {
        jumpBackPath_ = currentPath_;
        jumpBackPosition_ = effectivePosition();
    }
}

void MainWindow::jumpBack() {
    // يرجع إلى ما قبل آخر قفزة؛ والضغطة الثانية تعود إلى حيث كان.
    if (jumpBackPath_.empty() || jumpBackPath_ != currentPath_ || jumpBackPosition_ < 0) {
        announce(i18n_.t("jump_back_none"), {}, true);
        return;
    }
    const double target = jumpBackPosition_;
    jumpBackPosition_ = effectivePosition();
    performSeek(target);
    announce(i18n_.format("jump_back_done", {{"time", formatTime(target)}}), {}, true);
}

// ------------------------------------------------------------------ العلامات

void MainWindow::addBookmark() {
    if (currentPath_.empty()) {
        return;
    }
    const double position = effectivePosition();
    if (settings_.addBookmark(currentPath_, position)) {
        settings_.save();
        announce(i18n_.format("announce_bookmark_added", {{"time", formatTime(position)}}),
                 "announce_bookmarks");
    } else {
        announce(i18n_.t("announce_bookmark_duplicate"), "announce_bookmarks");
    }
}

void MainWindow::announceBookmarkJump(double at, const std::string& name, bool force) {
    // العلامة المسمّاة تُعلَن باسمها، فالمستخدم يعرف أين وصل لا عند أي دقيقة فقط.
    const char* key = name.empty() ? "announce_bookmark_jumped" : "announce_bookmark_jumped_named";
    announce(i18n_.format(key, {{"time", formatTime(at)}, {"name", name}}), "announce_bookmarks",
             force);
}

void MainWindow::jumpBookmark(bool forward) {
    if (currentPath_.empty()) {
        return;
    }
    const auto bookmarks = settings_.bookmarks(currentPath_);
    if (bookmarks.empty()) {
        announce(i18n_.t("announce_bookmark_none"), "announce_bookmarks");
        return;
    }
    const double current = effectivePosition();
    constexpr double epsilon = 0.5;
    // بعد آخر علامة يرجع لأولها، وقبل أولها يذهب لآخرها.
    const ump::Bookmark* target = forward ? &bookmarks.front() : &bookmarks.back();
    if (forward) {
        for (const auto& bookmark : bookmarks) {
            if (bookmark.at > current + epsilon) {
                target = &bookmark;
                break;
            }
        }
    } else {
        for (auto it = bookmarks.rbegin(); it != bookmarks.rend(); ++it) {
            if (it->at < current - epsilon) {
                target = &*it;
                break;
            }
        }
    }
    rememberJump();
    performSeek(target->at);
    announceBookmarkJump(target->at, target->name, false);
}

void MainWindow::renameBookmark() {
    // يسمّي أقرب علامة للموضع الحالي: «علامة عند 42 دقيقة» لا تقول لماذا وُضعت.
    if (currentPath_.empty()) {
        return;
    }
    const auto bookmarks = settings_.bookmarks(currentPath_);
    if (bookmarks.empty()) {
        announce(i18n_.t("announce_no_bookmarks"), {}, true);
        return;
    }
    const double position = effectivePosition();
    const ump::Bookmark* nearest = &bookmarks.front();
    for (const auto& bookmark : bookmarks) {
        if (std::abs(bookmark.at - position) < std::abs(nearest->at - position)) {
            nearest = &bookmark;
        }
    }
    const double at = nearest->at;
    wxTextEntryDialog dialog(
        this, wxU8(i18n_.format("bookmark_name_prompt", {{"time", formatTime(at)}})),
        wxU8(i18n_.t("bookmark_name_title")), wxU8(nearest->name));
    const int result = dialog.ShowModal();
    SetFocus();
    if (result != wxID_OK) {
        return;
    }
    const std::string name = trimAscii(toUtf8(dialog.GetValue()));
    if (settings_.renameBookmark(currentPath_, at, name)) {
        settings_.save();
        const char* key = name.empty() ? "announce_bookmark_name_cleared" : "announce_bookmark_named";
        announce(i18n_.format(key, {{"name", name}, {"time", formatTime(at)}}),
                 "announce_bookmarks");
    }
}

void MainWindow::showBookmarksList() {
    if (currentPath_.empty()) {
        return;
    }
    if (settings_.bookmarks(currentPath_).empty()) {
        announce(i18n_.t("announce_bookmark_none"), {}, true);
        return;
    }
    bool chosen = false;
    double at = 0.0;
    std::string name;
    {
        BookmarksDialog dialog(this, settings_, i18n_, currentPath_, effectivePosition(),
                               [this](const std::string& text) { announce(text, {}, true); });
        if (dialog.ShowModal() == wxID_OK) {
            chosen = true;
            at = dialog.chosenAt();
            name = dialog.chosenName();
        }
    }
    SetFocus();
    if (!chosen) {
        return;
    }
    rememberJump();
    performSeek(at);
    announceBookmarkJump(at, name, true);
}

void MainWindow::clearBookmarks() {
    if (currentPath_.empty()) {
        return;
    }
    settings_.clearBookmarks(currentPath_);
    settings_.save();
    announce(i18n_.t("announce_bookmarks_cleared"), "announce_bookmarks");
}

// ------------------------------------------------------------------- الفصول

void MainWindow::loadChapters(const std::string& path) {
    chapters_.clear();
    chaptersPath_ = path;
    lastChapterIndex_.reset();
    vlcChaptersPending_ = false;
    if (ump::formats::isStreamUrl(path)) {
        return;
    }
    if (ump::formats::extensionOf(path) == ".mp3") {
        // فصول ID3 في خيط خلفي، فلا يتأخر بدء التشغيل.
        const auto alive = alive_;
        const auto fsPath = ump::paths::pathFromUtf8(path);
        std::thread([this, alive, path, fsPath] {
            auto found = ump::chapters::readId3Chapters(fsPath);
            if (*alive) {
                CallAfter([this, alive, path, found = std::move(found)]() mutable {
                    if (*alive) {
                        applyChapters(path, std::move(found));
                    }
                });
            }
        }).detach();
        return;
    }
    vlcChaptersPending_ = true;  // m4b وmp4 وmkv: من VLC بعد بدء التشغيل
}

void MainWindow::applyChapters(const std::string& path, std::vector<ump::Chapter> found) {
    // ملف آخر فُتح أثناء القراءة: فصول القديم لا تخص الجديد.
    if (closing_ || path != chaptersPath_ || path != currentPath_) {
        return;
    }
    chapters_ = std::move(found);
    lastChapterIndex_ = ump::chapters::indexAt(chapters_, effectivePosition());
    if (!chapters_.empty()) {
        announce(i18n_.format("announce_chapters_found",
                              {{"chapters", i18n_.countPhrase("count_chapters",
                                                              static_cast<long long>(chapters_.size()))}}),
                 "announce_file_info");
    }
}

std::string MainWindow::chapterText(int index) const {
    const auto& chapter = chapters_[static_cast<std::size_t>(index)];
    const std::string title = chapter.title.empty() ? formatTime(chapter.start) : chapter.title;
    return i18n_.format("announce_chapter", {{"number", std::to_string(index + 1)},
                                             {"total", std::to_string(chapters_.size())},
                                             {"title", title}});
}

bool MainWindow::hasChapters() {
    if (!chapters_.empty()) {
        return true;
    }
    announce(i18n_.t("announce_no_chapters"), "announce_navigation_blocked");
    return false;
}

void MainWindow::goToChapter(int index) {
    const double start = chapters_[static_cast<std::size_t>(index)].start;
    rememberJump();
    performSeek(start);
    // القفزة نفسها تعلن الفصل؛ مراقب التشغيل لا يعيده.
    lastChapterIndex_ = index;
    announce(chapterText(index), {}, true);
}

void MainWindow::jumpChapter(bool forward) {
    if (!hasChapters()) {
        return;
    }
    const double position = effectivePosition();
    if (forward) {
        const auto index = ump::chapters::nextIndex(chapters_, position);
        if (!index) {
            announce(i18n_.t("announce_last_chapter"), "announce_navigation_blocked");
            return;
        }
        goToChapter(*index);
    } else {
        goToChapter(ump::chapters::previousIndex(chapters_, position));
    }
}

void MainWindow::announceCurrentChapter() {
    if (!hasChapters()) {
        return;
    }
    const auto index = ump::chapters::indexAt(chapters_, effectivePosition());
    announce(chapterText(index.value_or(0)), {}, true);
}

void MainWindow::showChaptersList() {
    if (!hasChapters()) {
        return;
    }
    wxArrayString choices;
    for (std::size_t i = 0; i < chapters_.size(); ++i) {
        choices.Add(wxU8(i18n_.format("chapters_list_item",
                                      {{"text", chapterText(static_cast<int>(i))},
                                       {"time", formatTime(chapters_[i].start)}})));
    }
    const int current = ump::chapters::indexAt(chapters_, effectivePosition()).value_or(0);
    int chosen = -1;
    {
        wxSingleChoiceDialog dialog(this, wxU8(i18n_.t("chapters_list_prompt")),
                                    wxU8(i18n_.t("chapters_list_title")), choices);
        dialog.SetSelection(current);
        if (dialog.ShowModal() == wxID_OK) {
            chosen = dialog.GetSelection();
        }
    }
    SetFocus();
    if (chosen >= 0) {
        goToChapter(chosen);
    }
}

void MainWindow::watchChapterChange() {
    // فصل جديد بدأ أثناء الاستماع ينطق اسمه.
    if (chapters_.empty() || holdingSeek_) {
        return;
    }
    const auto index = ump::chapters::indexAt(chapters_, effectivePosition());
    if (!index || index == lastChapterIndex_) {
        return;
    }
    lastChapterIndex_ = index;
    announce(chapterText(*index), "announce_chapter_change");
}

// ------------------------------------------------------------------- المعادل

std::optional<ump::Engine::Equalizer> MainWindow::equalizerValuesFor(const std::string& mode) const {
    if (mode == ump::equalizer::kModeOff) {
        return std::nullopt;
    }
    if (mode == ump::equalizer::kModeCustom) {
        auto [preamp, bands] = settings_.equalizerCustom();
        return ump::Engine::Equalizer{preamp, std::move(bands)};
    }
    return engine_.presetValues(ump::equalizer::presetIndex(mode));
}

void MainWindow::restoreEqualizer() {
    // يرجّع المعادل المحفوظ عند فتح البرنامج.
    const std::string mode = settings_.equalizerMode();
    if (mode != ump::equalizer::kModeOff) {
        engine_.setEqualizer(equalizerValuesFor(mode));
    }
}

void MainWindow::applyEqualizerMode(std::string mode, bool speak) {
    const auto values = equalizerValuesFor(mode);
    engine_.setEqualizer(values);
    if (!values && mode != ump::equalizer::kModeOff) {
        mode = ump::equalizer::kModeOff;  // VLC غير متاح: لا يُحفظ نمط غير مطبَّق
    }
    settings_.setEqualizerMode(mode);
    settings_.save();
    if (speak) {
        announce(i18n_.format("announce_equalizer_mode", {{"name", i18n_.t("eq_mode_" + mode)}}),
                 "announce_equalizer");
    }
}

void MainWindow::cycleEqualizer(int step) {
    applyEqualizerMode(ump::equalizer::cycleMode(settings_.equalizerMode(), step,
                                                 settings_.hasEqualizerCustom()),
                       true);
}

std::string MainWindow::shortcutText(const char* id) const {
    std::string combo = ump::shortcuts::current(id, settings_);
    std::string text;
    for (char c : combo) {
        if (c == '+') {
            text += " + ";
        } else {
            text.push_back(c);
        }
    }
    return text;
}

void MainWindow::showEqualizer() {
    const std::string original = settings_.equalizerMode();
    auto [preamp, bands] = settings_.equalizerCustom();
    std::string chosenMode;
    ump::Engine::Equalizer custom;
    bool accepted = false;
    {
        EqualizerDialog dialog(
            this, i18n_, original, ump::Engine::Equalizer{preamp, std::move(bands)},
            [this](const std::string& mode) {
                return engine_.presetValues(ump::equalizer::presetIndex(mode));
            },
            [this](const EqualizerDialog::Values& values) { engine_.setEqualizer(values); },
            shortcutText("equalizer_next"), shortcutText("equalizer_previous"));
        if (dialog.ShowModal() == wxID_OK) {
            accepted = true;
            chosenMode = dialog.mode();
            custom = dialog.customValues();
        }
    }
    SetFocus();
    if (accepted) {
        if (chosenMode == ump::equalizer::kModeCustom) {
            settings_.setEqualizerCustom(custom.preamp, custom.bands);
        }
        applyEqualizerMode(chosenMode, true);
    } else {
        applyEqualizerMode(original, false);  // الإلغاء يرجّع ما كان
    }
}

// ---------------------------------------------------------------- جهاز الصوت

std::vector<std::pair<std::string, std::string>> MainWindow::audioDeviceChoices() const {
    // الافتراضي أولًا ثم أجهزة ويندوز.
    std::vector<std::pair<std::string, std::string>> choices{{"", i18n_.t("audio_device_default")}};
    for (auto& device : engine_.audioDevices()) {
        choices.push_back(std::move(device));
    }
    return choices;
}

void MainWindow::rebuildAudioDeviceMenu() {
    while (audioDeviceMenu_->GetMenuItemCount() > 0) {
        audioDeviceMenu_->Delete(audioDeviceMenu_->FindItemByPosition(0));
    }
    deviceItems_ = audioDeviceChoices();
    const std::string current = engine_.audioDevice();
    bool known = false;
    for (const auto& [id, name] : deviceItems_) {
        known = known || (!id.empty() && id == current);
    }
    const int limit = std::min(static_cast<int>(deviceItems_.size()), ID_DEVICE_LAST - ID_DEVICE_FIRST + 1);
    for (int i = 0; i < limit; ++i) {
        const auto& [id, name] = deviceItems_[static_cast<std::size_t>(i)];
        wxMenuItem* item = audioDeviceMenu_->Append(ID_DEVICE_FIRST + i, wxU8(escapeMenuText(name)),
                                                    wxEmptyString, wxITEM_RADIO);
        // الجهاز المحفوظ غير موصول: الافتراضي هو العامل.
        item->Check(id == current || (id.empty() && !known));
    }
}

void MainWindow::selectAudioDevice(const std::string& id, const std::string& name) {
    engine_.setAudioDevice(id);
    settings_.setText("audio_device", id);
    settings_.save();
    announce(i18n_.format("announce_audio_device", {{"name", name}}), {}, true);
}

void MainWindow::nextAudioDevice() {
    const auto choices = audioDeviceChoices();
    if (choices.size() < 2) {
        announce(i18n_.t("announce_no_audio_devices"), {}, true);
        return;
    }
    const std::string current = engine_.audioDevice();
    std::size_t index = 0;
    for (std::size_t i = 0; i < choices.size(); ++i) {
        if (choices[i].first == current) {
            index = i;
            break;
        }
    }
    const auto& next = choices[(index + 1) % choices.size()];
    selectAudioDevice(next.first, next.second);
}

// ---------------------------------------------------------------- مؤقت النوم

namespace {
constexpr int kSleepFadeSeconds = 60;    // SLEEP_FADE_SECONDS
constexpr double kSleepFadeFloor = 0.1;  // SLEEP_FADE_FLOOR
}  // namespace

void MainWindow::showSleepTimer() {
    const int lastMinutes = static_cast<int>(settings_.number("sleep_timer_last_minutes", 30));
    int minutes = 0;
    bool atEnd = false;
    {
        SleepTimerDialog dialog(this, i18n_, lastMinutes, sleepActionIndex_,
                                settings_.flag("sleep_fade", true));
        const int result = dialog.ShowModal();
        SetFocus();
        if (result != wxID_OK) {
            return;
        }
        settings_.setFlag("sleep_fade", dialog.fade());
        minutes = dialog.minutes();
        atEnd = dialog.atEndOfFile();
        sleepActionIndex_ = dialog.actionIndex();
        sleepActionKey_ = dialog.actionKey();
    }
    if (atEnd) {
        // المؤقت الزمني والإيقاف عند النهاية لا يجتمعان: الأحدث يلغي الأقدم.
        cancelSleepTimer();
        sleepAtEndOfFile_ = true;
        announce(i18n_.t("announce_sleep_at_end_set"), "announce_sleep_timer");
        return;
    }
    if (minutes <= 0) {
        cancelSleepTimer();
        return;
    }
    settings_.setNumber("sleep_timer_last_minutes", std::max(1, minutes));
    settings_.save();
    sleepEndMillis_ = nowMillis() + static_cast<long long>(minutes) * 60 * 1000;
    sleepActive_ = true;
    sleepTimerBadge_->Show();
    headerPanel_->Layout();
    sleepTimer_.StartOnce(minutes * 60 * 1000);
    announce(i18n_.format("announce_sleep_timer_set",
                          {{"duration", i18n_.countPhrase("count_minutes", minutes)}}),
             "announce_sleep_timer");
}

void MainWindow::sleepTick() {
    if (!sleepActive_) {
        return;
    }
    const long long remainingMs = sleepEndMillis_ - nowMillis();
    const long long remaining = remainingMs / 1000;
    if (remaining <= 0) {
        return;  // الحدث نفسه يصل من sleepTimer_
    }
    // في الدقيقة الأخيرة يخفت الصوت شيئًا فشيئًا.
    if (remaining <= kSleepFadeSeconds && settings_.flag("sleep_fade", true)) {
        if (sleepFadeFrom_ < 0) {
            sleepFadeFrom_ = volumeSlider_->GetValue();  // شريط الصوت هو المرجع
        }
        const double share = std::max(kSleepFadeFloor, remainingMs / 1000.0 / kSleepFadeSeconds);
        engine_.setVolume(static_cast<int>(std::lround(scaledVolume(sleepFadeFrom_) * share)));
    }
    const long long h = remaining / 3600;
    const long long m = (remaining % 3600) / 60;
    const long long sec = remaining % 60;
    char buffer[32] = {};
    if (h > 0) {
        std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld:%02lld", h, m, sec);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld", m, sec);
    }
    const wxString badge = wxU8(i18n_.format("sleep_timer_badge", {{"time", buffer}}));
    if (sleepTimerBadge_->GetLabel() != badge) {
        sleepTimerBadge_->SetLabel(badge);
        headerPanel_->Layout();
    }
}

void MainWindow::endSleepFade() {
    // الصوت كما كان: التشغيل التالي لا يبدأ خافتًا.
    if (sleepFadeFrom_ >= 0) {
        engine_.setVolume(scaledVolume(sleepFadeFrom_));
        sleepFadeFrom_ = -1;
    }
}

void MainWindow::cancelSleepTimer() {
    endSleepFade();
    sleepAtEndOfFile_ = false;
    if (sleepTimer_.IsRunning() || sleepActive_) {
        sleepTimer_.Stop();
        sleepActive_ = false;
        sleepTimerBadge_->Hide();
        headerPanel_->Layout();
        announce(i18n_.t("announce_sleep_timer_cancelled"), "announce_sleep_timer");
    }
}

void MainWindow::onSleepTimerFired() {
    sleepActive_ = false;
    sleepTimerBadge_->Hide();
    headerPanel_->Layout();
    announce(i18n_.t("announce_sleep_timer_triggered"), "announce_sleep_timer");
    applySleepTimerAction();
    endSleepFade();
}

void MainWindow::applySleepTimerAction() {
    if (sleepActionKey_ == "pause") {
        engine_.pause();
    } else if (sleepActionKey_ == "close") {
        Close();
    } else if (sleepActionKey_ == "shutdown") {
        shutdownComputer();
    }
}

void MainWindow::shutdownComputer() {
    // مثل النسخة البايثون: إيقاف بعد 30 ثانية (يُلغى بـ shutdown /a).
    const std::wstring tool = ump::paths::systemTool(L"shutdown.exe").wstring();
    std::wstring command = L"\"" + tool + L"\" /s /t 30";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (tool.empty() || !CreateProcessW(tool.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &startup, &process)) {
        announce(i18n_.format("announce_shutdown_failed",
                              {{"error", std::to_string(GetLastError())}}));
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    announce(i18n_.t("announce_shutdown_scheduled"));
}

// ---------------------------------------------------------------- سجل الاستماع

void MainWindow::recordHistory(const std::string& path, bool stream) {
    if (!settings_.flag("keep_history", true)) {
        return;
    }
    const double now =
        std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    history_.recordOpen(path, hostDisplayName(path), stream, now);
    history_.save();
}

void MainWindow::showHistory() {
    std::optional<ump::HistoryEntry> entry;
    {
        HistoryDialog dialog(this, i18n_, settings_, history_,
                             [this](const std::string& text) { announce(text, {}, true); });
        dialog.ShowModal();
        entry = dialog.chosen();
    }
    SetFocus();
    if (entry) {
        openHistoryEntry(*entry);
    }
}

void MainWindow::openHistoryEntry(const ump::HistoryEntry& entry) {
    if (ump::formats::isStreamUrl(entry.path)) {
        // اسم المحطة كما حُفظ في السجل، لا جزء من رابطها (_open_history_entry)
        entryTitles_[entry.path] = entry.title.empty() ? entry.path : entry.title;
        openStream(entry.path);
    } else {
        openPath(entry.path);
    }
}

// ---------------------------------------------------------------- تكرار جزء

bool MainWindow::canLoop() const {
    return !currentPath_.empty() && !ump::formats::isStreamUrl(currentPath_) && engine_.length() > 0;
}

void MainWindow::resetLoop() {
    loopStart_.reset();
    loop_.reset();
    loopDone_ = 0;
}

std::string MainWindow::loopTimesText(int count) const {
    return count == 0 ? i18n_.t("loop_forever")
                      : i18n_.format("loop_times", {{"count", std::to_string(count)}});
}

void MainWindow::loopStart() {
    if (marksClip()) {
        clipMarkStart();
        return;
    }
    if (!canLoop()) {
        announce(i18n_.t("loop_not_available"), {}, true);
        return;
    }
    loop_.reset();
    loopStart_ = effectivePosition();
    announce(i18n_.format("loop_start_set", {{"time", formatTime(*loopStart_)},
                                             {"shortcut", shortcutText("loop_end")}}),
             {}, true);
}

void MainWindow::loopEnd() {
    if (marksClip()) {
        clipMarkEnd();
        return;
    }
    if (!canLoop()) {
        announce(i18n_.t("loop_not_available"), {}, true);
        return;
    }
    if (!loopStart_) {
        announce(i18n_.format("loop_need_start", {{"shortcut", shortcutText("loop_start")}}), {}, true);
        return;
    }
    const double end = effectivePosition();
    if (end <= *loopStart_ + 0.5) {
        announce(i18n_.t("loop_end_before_start"), {}, true);
        return;
    }
    loop_ = std::make_pair(*loopStart_, end);
    loopDone_ = 0;
    const int count = static_cast<int>(settings_.number("loop_repeat_count", 0));
    announce(i18n_.format("loop_set", {{"start", formatTime(loop_->first)},
                                       {"end", formatTime(end)},
                                       {"times", loopTimesText(count)}}),
             {}, true);
    performSeek(loop_->first);
}

void MainWindow::loopClear() {
    if (clipClear()) {
        return;
    }
    if (!loop_ && !loopStart_) {
        announce(i18n_.t("loop_none"), {}, true);
        return;
    }
    resetLoop();
    announce(i18n_.t("loop_cleared"), {}, true);
}

void MainWindow::setLoopCount(int count) {
    settings_.setNumber("loop_repeat_count", count);
    settings_.save();
    announce(i18n_.format("loop_count_set", {{"times", loopTimesText(count)}}), {}, true);
}

void MainWindow::watchLoop(double position) {
    // نهاية الجزء ترجع لبدايته.
    if (!loop_) {
        return;
    }
    const auto [start, end] = *loop_;
    if (position < start - 1.0 || position > end + 1.5) {
        // قفز بنفسه بعيدًا عن الجزء
        resetLoop();
        announce(i18n_.t("loop_cleared"));
        return;
    }
    if (position < end) {
        return;
    }
    ++loopDone_;
    const int total = static_cast<int>(settings_.number("loop_repeat_count", 0));
    if (total && loopDone_ >= total) {
        resetLoop();
        announce(i18n_.t("loop_finished"), "announce_playback_state");
        return;
    }
    performSeek(start);
    if (total) {
        announce(i18n_.format("loop_round", {{"number", std::to_string(loopDone_ + 1)},
                                             {"total", std::to_string(total)}}));
    }
}

// ------------------------------------------------------------------ الترجمة

void MainWindow::loadSubtitles(const std::string& path) {
    cues_.clear();
    subtitlesPath_ = path;
    lastCueIndex_.reset();
    lastCueText_.clear();
    if (ump::formats::isStreamUrl(path)) {
        return;
    }
    // في خيط خلفي مثل الفصول، فلا يتأخر بدء التشغيل.
    const auto alive = alive_;
    const auto media = ump::paths::pathFromUtf8(path);
    std::thread([this, alive, path, media] {
        auto cues = ump::subtitles::loadExternal(media);
        if (cues.empty()) {
            cues = ump::analysis::embeddedCues(media);  // داخل الفيلم
        }
        if (*alive) {
            CallAfter([this, alive, path, cues = std::move(cues)]() mutable {
                if (*alive) {
                    applySubtitles(path, std::move(cues));
                }
            });
        }
    }).detach();
}

void MainWindow::applySubtitles(const std::string& path, std::vector<ump::Cue> cues) {
    // ملف آخر فُتح أثناء القراءة: سطور القديم لا تخص الجديد.
    if (closing_ || path != subtitlesPath_ || path != currentPath_) {
        return;
    }
    cues_ = std::move(cues);
    lastCueIndex_ = ump::subtitles::cueIndexAt(cues_, effectivePosition());
    if (!cues_.empty()) {
        const char* key = settings_.flag("read_subtitles", true) ? "subtitles_found_reading"
                                                                  : "subtitles_found_silent";
        announce(i18n_.format(key, {{"shortcut", shortcutText("subtitles_toggle")}}),
                 "announce_file_info");
    }
}

void MainWindow::watchSubtitles(double position) {
    // سطر جديد بدأ يُقرأ.
    if (cues_.empty()) {
        return;
    }
    const auto index = ump::subtitles::cueIndexAt(cues_, position);
    if (!index || index == lastCueIndex_) {
        if (!index) {
            lastCueIndex_.reset();
        }
        return;
    }
    lastCueIndex_ = index;
    lastCueText_ = cues_[static_cast<std::size_t>(*index)].text;
    // بلا force: Ctrl+Alt+A يُسكت الترجمة مع كل الإعلانات كما يَعِد.
    if (settings_.flag("read_subtitles", true)) {
        announce(lastCueText_);
    }
}

void MainWindow::toggleReadSubtitles() {
    const bool enabled = !settings_.flag("read_subtitles", true);
    settings_.setFlag("read_subtitles", enabled);
    settings_.save();
    if (readSubtitlesItem_) {
        readSubtitlesItem_->Check(enabled);
    }
    announce(i18n_.t(enabled ? "subtitles_on" : "subtitles_off"), {}, true);
}

void MainWindow::repeatSubtitle() {
    if (cues_.empty()) {
        announce(i18n_.t("subtitles_none"), {}, true);
        return;
    }
    const auto index = ump::subtitles::cueIndexAt(cues_, effectivePosition());
    const std::string text = index ? cues_[static_cast<std::size_t>(*index)].text : lastCueText_;
    announce(text.empty() ? i18n_.t("subtitles_no_line") : text, {}, true);
}

// --------------------------------------------------------------- تخطي السكوت

namespace {
constexpr double kSkipMinJump = 0.15;         // SKIP_MIN_JUMP
constexpr double kSilenceLookahead = 0.3;     // SILENCE_LOOKAHEAD
constexpr double kSilenceLead = 0.15;         // SILENCE_LEAD

std::string seconds(double value) {
    char text[32] = {};
    std::snprintf(text, sizeof(text), "%.2f", value);
    return text;
}

// التخطي بالقفز وحده: المرور السريع المكتوم كان يتأخر VLC في إنهائه فيأكل ما
// بعد السكتة من الكلام (قيس: مرور نصف ثانية صار ست ثوانٍ). القفز يصل إلى قبيل
// الكلام بالضبط، وكلفته وقفة قصيرة تُقاس في كل ملف، فلا يُقفز إلا فوق سكتة
// يوفّر تخطيها أكثر مما تكلّفه القفزة.
struct SkipTiming {
    double lead;      // ما يُسمع من أول السكتة قبل القفز
    double minJump;   // أقل ما يستحق القفز
    double jumpFrom;  // أقصر سكتة يُقفز فوقها (وتزيد إن كانت القفزة مكلفة)
};
SkipTiming skipTiming(const std::string& level) {
    if (level == "max") {
        return {0.08, 0.1, 0.3};
    }
    if (level == "strong") {
        return {0.1, 0.12, 0.4};
    }
    if (level == "light") {
        return {kSilenceLead, kSkipMinJump, 1.0};
    }
    return {kSilenceLead, kSkipMinJump, 0.6};
}
}  // namespace

std::string MainWindow::skipLevelName() const {
    const std::string level = settings_.text("skip_silence_level", ump::analysis::kDefaultSkipLevel);
    for (const char* name : ump::analysis::kSkipLevelNames) {
        if (level == name) {
            return level;
        }
    }
    return ump::analysis::kDefaultSkipLevel;
}

void MainWindow::toggleSkipSilence() {
    const bool enabled = !settings_.flag("skip_silence", false);
    settings_.setFlag("skip_silence", enabled);
    settings_.save();
    if (skipSilenceItem_) {
        skipSilenceItem_->Check(enabled);
    }
    announce(i18n_.t(enabled ? "skip_silence_on" : "skip_silence_off"), {}, true);
    if (enabled) {
        analyzeSilences(currentPath_);
    } else {
        stopSilenceAnalysis();
    }
}

void MainWindow::chooseSkipSilenceLevel() {
    // إيقاف التخطي، أو أحد المستويات الأربعة. اختيار مستوى يشغّل التخطي إن
    // كان متوقفًا، فلا يحتاج المستخدم خطوتين.
    wxArrayString choices;
    choices.Add(wxU8(i18n_.t("skip_level_off")));
    for (const char* name : ump::analysis::kSkipLevelNames) {
        choices.Add(wxU8(i18n_.t(std::string("options_skip_silence_") + name)));
    }
    const bool enabled = settings_.flag("skip_silence", false);
    int current = 0;
    if (enabled) {
        const std::string level = skipLevelName();
        for (int i = 0; i < 4; ++i) {
            if (level == ump::analysis::kSkipLevelNames[i]) {
                current = i + 1;
            }
        }
    }
    int index = -1;
    {
        wxSingleChoiceDialog dialog(this, wxU8(i18n_.t("skip_level_prompt")),
                                    wxU8(i18n_.t("skip_level_title")), choices);
        dialog.SetSelection(current);
        if (dialog.ShowModal() == wxID_OK) {
            index = dialog.GetSelection();
        }
    }
    SetFocus();
    if (index < 0) {
        return;
    }
    if (index == 0) {
        if (enabled) {
            toggleSkipSilence();
        }
        return;
    }
    const std::string name = ump::analysis::kSkipLevelNames[index - 1];
    settings_.setText("skip_silence_level", name);
    if (enabled) {
        // الملف المفتوح يُحلَّل بالمستوى الجديد من جديد.
        const std::string path = currentPath_;
        stopSilenceAnalysis();
        analyzeSilences(path);
    } else {
        settings_.setFlag("skip_silence", true);
        if (skipSilenceItem_) {
            skipSilenceItem_->Check(true);
        }
        analyzeSilences(currentPath_);
    }
    settings_.save();
    announce(i18n_.format("skip_level_set", {{"level", i18n_.t("skip_level_name_" + name)}}), {}, true);
}

void MainWindow::endFastSilence() {
    // السرعة كما كانت والصوت مسموع: نهاية المرور، أو أي تغيير من المستخدم.
    fastSilenceTimer_.Stop();
    fastSilenceAction_ = FastSilenceAction::None;
    engine_.endFastSilence();
}

void MainWindow::stopSilenceAnalysis() {
    endFastSilence();
    if (silenceCancel_) {
        *silenceCancel_ = true;
    }
    silenceCancel_.reset();
    silences_.clear();
    silencesPath_.clear();
    skippedTo_.reset();
    seekCost_ = 0.35;
    jumpMillis_ = 0;
}

void MainWindow::analyzeSilences(const std::string& path) {
    if (path.empty() || ump::formats::isStreamUrl(path) || path == silencesPath_) {
        return;
    }
    stopSilenceAnalysis();
    const auto level = ump::analysis::skipLevel(skipLevelName());
    skipKeep_ = level.keep;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    silenceCancel_ = cancel;
    silencesPath_ = path;
    const auto alive = alive_;
    const auto media = ump::paths::pathFromUtf8(path);
    const std::string levelName = skipLevelName();
    std::thread([this, alive, cancel, path, media, level, levelName] {
        const auto started = std::chrono::steady_clock::now();
        const auto deliver = [this, alive, cancel, path](std::vector<ump::analysis::Silence> found) {
            if (*alive && !*cancel) {
                CallAfter([this, alive, path, found = std::move(found)]() mutable {
                    if (*alive) {
                        applySilences(path, std::move(found));
                    }
                });
            }
        };
        auto found = ump::analysis::findSilences(media, level.minSilence, level.marginDb, *cancel,
                                                 deliver);
        if (*cancel) {
            return;
        }
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        char buffer[128] = {};
        std::snprintf(buffer, sizeof(buffer), "تحليل السكوت: %zu سكتة (المستوى %s) في %.1f ث",
                      found.size(), levelName.c_str(), seconds);
        ump::logging::info(buffer);
        deliver(std::move(found));
    }).detach();
}

void MainWindow::applySilences(const std::string& path, std::vector<ump::analysis::Silence> found) {
    if (closing_ || path != silencesPath_) {
        return;
    }
    silences_ = std::move(found);
}

void MainWindow::watchSilenceSkip(double position) {
    // قبيل كل سكتة يُجدول قفز إلى ما قبل الكلام بهامش keep.
    if (silences_.empty() || loop_ || engine_.inFastSilence()) {
        return;
    }
    const double speed = std::max(0.5, engine_.rate());
    // كلفة القفزة الأخيرة: ما مضى من وقت ولم يتقدم فيه التشغيل. موضع VLC يتأخر
    // قليلًا عن الحقيقة فيبالغ في الكلفة، فيؤخذ أقلها بين الثانية والثلاث
    if (jumpMillis_) {
        const long long since = nowMillis() - jumpMillis_;
        if (since >= 1000) {
            const double elapsed = since / 1000.0 * speed;
            jumpStall_ = std::min(jumpStall_, std::clamp(elapsed - (position - jumpTarget_), 0.0, 3.0));
        }
        if (since >= 3000) {
            seekCost_ = 0.6 * seekCost_ + 0.4 * jumpStall_;
            ump::logging::info("كلفة القفز في هذا الملف: " + seconds(seekCost_));
            jumpMillis_ = 0;
        }
    }
    const SkipTiming timing = skipTiming(skipLevelName());
    const double jumpFrom = std::max(timing.jumpFrom, seekCost_ + 0.25);
    for (const auto& [start, end] : silences_) {
        const double target = end - skipKeep_;
        if (start - kSilenceLookahead <= position && position < target - timing.minJump) {
            if (skippedTo_ && std::abs(*skippedTo_ - target) < 0.05) {
                return;
            }
            skippedTo_ = target;
            const double begin = std::max(position, start + timing.lead);
            if (target - begin < std::max(timing.minJump, jumpFrom)) {
                return;  // قصيرة: القفز فوقها يكلّف أكثر مما يوفّر
            }
            fastSilenceTimer_.Stop();
            const double delay = std::max(0.0, (begin - position) / speed);
            ump::logging::info("قفز فوق سكوت: " + seconds(begin) + " إلى " + seconds(target));
            fastSilenceTarget_ = target;
            if (delay <= 0.01) {
                jumpOverSilence();
            } else {
                fastSilenceAction_ = FastSilenceAction::Jump;
                fastSilenceTimer_.StartOnce(static_cast<int>(delay * 1000));
            }
            return;
        }
        if (start > position + kSilenceLookahead) {
            return;
        }
    }
}

void MainWindow::jumpOverSilence() {
    engine_.seek(fastSilenceTarget_);
    jumpMillis_ = nowMillis();
    jumpTarget_ = fastSilenceTarget_;
    jumpStall_ = 3.0;
}

void MainWindow::onFastSilenceTimer() {
    switch (fastSilenceAction_) {
        case FastSilenceAction::Begin:
            engine_.beginFastSilence();
            fastSilenceAction_ = FastSilenceAction::End;
            fastSilenceTimer_.StartOnce(std::max(1, static_cast<int>(fastSilenceDuration_ * 1000)));
            break;
        case FastSilenceAction::End:
            fastSilenceAction_ = FastSilenceAction::None;
            engine_.endFastSilence();
            break;
        case FastSilenceAction::Jump:
            fastSilenceAction_ = FastSilenceAction::None;
            jumpOverSilence();
            break;
        case FastSilenceAction::None:
            break;
    }
}

// ------------------------------------------------------------------- الراديو

ump::RadioLibrary& MainWindow::radioLibrary() {
    if (!radioLibrary_) {
        radioLibrary_ = std::make_shared<ump::RadioLibrary>(ump::paths::appDataDir() / L"radio_stations.json");
    }
    return *radioLibrary_;
}

bool MainWindow::radioEnabled() const { return settings_.flag("radio_enabled", true); }

std::function<void()> MainWindow::radioGuard(std::function<void()> action) {
    // أمر من أوامر الراديو لا يعمل والراديو متوقف، ويقول كيف يُشغَّل.
    return [this, action = std::move(action)] {
        if (!radioEnabled()) {
            announce(i18n_.format("radio_disabled_hint", {{"shortcut", shortcutText("radio_toggle")}}), {}, true);
            return;
        }
        action();
    };
}

void MainWindow::toggleRadioEnabled() { setRadioEnabled(!radioEnabled(), true); }

void MainWindow::setRadioEnabled(bool enabled, bool announceChange) {
    // الإيقاف: المحطة المسموعة تتوقف، وقائمة «الراديو» تختفي. المحطات
    // والمفضلة تبقى كما هي وتعود كلها عند التشغيل.
    if (enabled == radioEnabled()) {
        return;
    }
    settings_.setFlag("radio_enabled", enabled);
    settings_.save();
    if (enabled) {
        startBackgroundCaptures();
        checkSchedules();
    } else {
        if (!liveUrl().empty()) {
            stopPlayback();
        }
        stopAllCaptures();
        stopScheduledRecordings();
        backgroundUrls_.clear();
    }
    syncWindowsTasks();
    CallAfter([this] {
        if (!closing_) {
            buildMenu();
        }
    });
    if (announceChange) {
        announce(i18n_.t(enabled ? "radio_enabled_on" : "radio_enabled_off"), {}, true);
    }
}

std::string MainWindow::liveUrl() const {
    if (timeshift_) {
        return timeshift_->url;
    }
    return ump::formats::isStreamUrl(currentPath_) ? currentPath_ : std::string();
}

void MainWindow::playRadioStation(const ump::RadioStation& station,
                                  const std::vector<ump::RadioStation>& ring) {
    // ring: القائمة التي شُغّلت منها المحطة، فيتنقل فيها Page Down وPage Up.
    if (!ring.empty()) {
        stationRing_ = ring;
    }
    entryTitles_[station.url] = station.name;
    radioRequestedUrl_ = station.url;
    ump::logging::info("تشغيل محطة: " + station.name + " (" + std::to_string(stationRing_.size()) + " في قائمتها)");
    openStream(station.url);
    // radio-browser يطلب أن يُبلَّغ بالتشغيل؛ في الخلفية، وفشله لا يهم
    std::thread([uuid = station.uuid] { ump::radio_sources::reportClick(uuid); }).detach();
}

int MainWindow::ringIndexOf(const std::vector<ump::RadioStation>& ring) const {
    // المسموعة في القائمة: برابطها الآن، أو برابطها كما اختيرت
    const std::string playing = liveUrl();
    for (std::size_t i = 0; i < ring.size(); ++i) {
        if (ring[i].url == playing || (!radioRequestedUrl_.empty() && ring[i].url == radioRequestedUrl_)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::vector<ump::RadioStation> MainWindow::stationRingFor(const std::string& url) {
    // القائمة التي شُغّلت منها المحطة، وإلا المفضلة إن كانت منها، وإلا محطات
    // بلدها أو مجموعتها في «محطاتي». فارغة لو ليست من محطاتي.
    const auto has = [&](const std::vector<ump::RadioStation>& list) {
        return std::any_of(list.begin(), list.end(), [&](const auto& s) {
            return s.url == url || (!radioRequestedUrl_.empty() && s.url == radioRequestedUrl_);
        });
    };
    if (has(stationRing_)) {
        return stationRing_;
    }
    auto& library = radioLibrary();
    auto favorites = library.favorites();
    if (has(favorites)) {
        return favorites;
    }
    ump::RadioStation station;
    if (!library.findByUrl(url, &station)) {
        return {};
    }
    if (station.source != "radiobrowser") {
        return library.stations(ump::RadioLibrary::kCollectionPrefix + station.source);
    }
    return library.stations(station.countrycode.empty() ? ump::RadioLibrary::kWorld : station.countrycode);
}

bool MainWindow::cycleStation(int step) {
    // المحطة التالية أو السابقة بـ Page Down وPage Up، كأزرار جهاز الراديو.
    // false لو لا تُسمع محطة من محطاتي، فيعمل المفتاحان كالمعتاد.
    if (!radioEnabled() || !settings_.flag("radio_page_keys", true)) {
        return false;
    }
    const std::string url = liveUrl();
    if (url.empty() || (!timeshift_ && playlist_.size() > 1)) {
        return false;
    }
    const auto ring = stationRingFor(url);
    if (ring.empty()) {
        return false;
    }
    if (ring.size() < 2) {
        announce(i18n_.t("station_no_other"), {}, true);
        return true;
    }
    const int count = static_cast<int>(ring.size());
    int index = ringIndexOf(ring);
    index = index >= 0 ? ((index + step) % count + count) % count : (step > 0 ? 0 : count - 1);
    const auto station = ring[static_cast<std::size_t>(index)];
    announce(i18n_.format("station_position", {{"number", std::to_string(index + 1)},
                                               {"total", std::to_string(count)},
                                               {"name", station.name}}),
             {}, true);
    playRadioStation(station, ring);
    return true;
}

void MainWindow::cycleFavorite(int step) {
    // التالية أو السابقة في القائمة التي شُغّلت منها المحطة (نتائج بحث، محطات
    // بلد...)، وإلا في المفضلة
    const std::string playing = liveUrl();
    if (!playing.empty()) {
        const auto ring = stationRingFor(playing);
        if (ring.size() > 1) {
            int index = ringIndexOf(ring);
            const int count = static_cast<int>(ring.size());
            ump::logging::info("المحطة التالية أو السابقة: مكان المسموعة " + std::to_string(index) + " من " +
                               std::to_string(count));
            if (index >= 0) {
                index = ((index + step) % count + count) % count;
                const auto station = ring[static_cast<std::size_t>(index)];
                announce(i18n_.format("station_position", {{"number", std::to_string(index + 1)},
                                                           {"total", std::to_string(count)},
                                                           {"name", station.name}}),
                         {}, true);
                playRadioStation(station, ring);
                return;
            }
        }
    }
    const auto favorites = radioLibrary().favorites();
    if (favorites.empty()) {
        announce(i18n_.t("favorite_none"), {}, true);
        return;
    }
    const int count = static_cast<int>(favorites.size());
    int index = ringIndexOf(favorites);
    index = index >= 0 ? ((index + step) % count + count) % count : (step > 0 ? 0 : count - 1);
    const auto station = favorites[static_cast<std::size_t>(index)];
    announce(i18n_.format("favorite_position", {{"number", std::to_string(index + 1)},
                                                {"total", std::to_string(count)},
                                                {"name", station.name}}),
             {}, true);
    playRadioStation(station, favorites);
}

void MainWindow::stopRadio() {
    const std::string url = liveUrl();
    if (url.empty()) {
        announce(i18n_.t("radio_nothing_playing"), {}, true);
        return;
    }
    const std::string name = hostDisplayName(url);
    stopPlayback();
    announce(i18n_.format("radio_stopped", {{"name", name}}), {}, true);
}

void MainWindow::copyRadioLink() {
    const std::string url = liveUrl();
    if (url.empty()) {
        announce(i18n_.t("radio_nothing_playing"), {}, true);
        return;
    }
    copyLink(url, hostDisplayName(url));
}

void MainWindow::copyLink(const std::string& url, const std::string& name) {
    if (!wxTheClipboard->Open()) {
        announce(i18n_.t("radio_copy_failed"), {}, true);
        return;
    }
    wxTheClipboard->SetData(new wxTextDataObject(wxU8(url)));
    wxTheClipboard->Flush();
    wxTheClipboard->Close();
    announce(i18n_.format("radio_link_copied", {{"name", name}}), {}, true);
}

bool MainWindow::showRadioSettings() {
    showRadioWindow(RadioWindow::kSettings);
    return true;
}

void MainWindow::radioOpenTracker() { showRadioWindow(RadioWindow::kHealth); }

void MainWindow::radioCheckIfDue(bool atStartup) {
    if (closing_ || radioCheckRunning_ || !radioEnabled()) {
        return;  // الراديو متوقف: لا فحص تلقائي حتى يُشغَّل
    }
    auto& library = radioLibrary();
    if (!library.size()) {
        return;
    }
    const double now =
        std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    if (ump::radio_tracker::isDue(settings_.text("radio_check_frequency", ump::radio_tracker::kDefaultFrequency),
                                  library.lastCheck(), now, atStartup)) {
        radioStartCheck(true);
    }
}

bool MainWindow::radioStartCheck(bool automatic) {
    if (radioCheckRunning_) {
        return false;
    }
    configureRadioSources();
    radioLibrary();
    radioCheckRunning_ = true;
    const auto library = radioLibrary_;  // يبقى ولو أُغلقت النافذة والفحص يعمل
    const auto alive = alive_;
    const bool autoReplace = settings_.flag("radio_auto_replace", true);
    std::thread([this, library, alive, autoReplace, automatic] {
        const auto post = [alive](std::function<void()> action) {
            if (*alive && wxTheApp) {
                wxTheApp->CallAfter([alive, action] {
                    if (*alive) {
                        action();
                    }
                });
            }
        };
        ump::radio_tracker::Options options;
        options.autoReplace = autoReplace;
        options.cancel = [alive] { return !*alive; };
        options.progress = [this, post](const std::string& stage) {
            post([this, stage] {
                if (radioProgressListener_) {
                    radioProgressListener_(stage);
                }
            });
        };
        nlohmann::ordered_json report;
        bool failed = false;
        try {
            report = ump::radio_tracker::check(*library, options);
        } catch (const ump::radio_tracker::Cancelled&) {
            return;
        } catch (const std::exception& error) {
            ump::logging::warning(std::string("تعذّر فحص روابط الراديو: ") + error.what());
            failed = true;
        }
        post([this, report, failed, automatic] { radioCheckDone(report, failed, automatic); });
    }).detach();
    return true;
}

void MainWindow::radioCheckDone(const nlohmann::ordered_json& report, bool failed, bool automatic) {
    radioCheckRunning_ = false;
    if (closing_) {
        return;
    }
    if (radioProgressListener_) {
        radioProgressListener_(failed ? "failed" : "done");
    }
    // الفحص التلقائي يتكلم فقط لو تغيّر شيء، أو فشل
    if (automatic && failed) {
        announce(i18n_.t("tracker_auto_failed"));
    } else if (automatic) {
        const std::string text = ump::radio_tracker::summary(report, i18n_);
        if (!text.empty()) {
            announce(text);
        }
    }
}

void MainWindow::radioNotPorted(const std::string& feature) { notPorted(featureName(feature)); }

bool MainWindow::radioIsPlaying(const std::string& url) const {
    // المحطة تُسمع الآن أو تُفتح
    return !url.empty() && liveUrl() == url &&
           (state_ == ump::PlayerState::Playing || state_ == ump::PlayerState::Opening ||
            state_ == ump::PlayerState::Buffering);
}

void MainWindow::configureRadioSources() {
    // إعدادات الراديو: الأدلة المستعملة، ودمج نسخ الإذاعة الواحدة
    ump::radio_sources::configure(settings_.textList("radio_sources"), settings_.flag("radio_merge_copies", true),
                                  settings_.text("radio_link_preference", "stable"));
}

void MainWindow::showRadioWindow(int tab, int browseMode) {
    configureRadioSources();
    {
        RadioWindow window(this, *this, tab, browseMode);
        window.ShowModal();
    }
    SetFocus();
}

void MainWindow::showRadioDialog() { showRadioWindow(RadioWindow::kMine); }

void MainWindow::showRadioSearch() { showRadioWindow(RadioWindow::kBrowse, RadioWindow::kSearch); }

void MainWindow::radioSettingsSaved(bool enabled) {
    // ما يتغير فورًا بعد حفظ إعدادات الراديو من تبويبها
    configureRadioSources();
    updateWindowTitle();
    setRadioEnabled(enabled, false);
    if (radioEnabled()) {
        startBackgroundCaptures();
    }
    loudUrl_.clear();
    updateStationGain();
    announce(i18n_.t("radio_settings_saved"), {}, true);
}

std::vector<ump::RadioStation> MainWindow::radioRecent() {
    // آخر المحطات في سجل الاستماع، الأحدث أولًا، بلا تكرار
    std::vector<ump::RadioStation> result;
    std::set<std::string> seen;
    auto& library = radioLibrary();
    for (const auto& entry : history_.newestFirst()) {
        if (!entry.stream || !seen.insert(entry.path).second) {
            continue;
        }
        ump::RadioStation station;
        if (!library.findByUrl(entry.path, &station)) {
            station.url = entry.path;
            station.name = entry.title.empty() ? hostDisplayName(entry.path) : entry.title;
        }
        result.push_back(station);
        if (result.size() >= 15) {
            break;
        }
    }
    return result;
}

void MainWindow::pollStreamTitle() {
    // «ما يُذاع الآن» يتغير أثناء البث: يُعلن التغيير الفعلي وحده.
    if (liveUrl().empty() || state_ != ump::PlayerState::Playing) {
        return;
    }
    const std::string title = engine_.streamTitle();
    if (title.empty() || title == lastStreamTitle_) {
        return;
    }
    lastStreamTitle_ = title;
    const std::string text = i18n_.format("announce_stream_title", {{"title", title}});
    SetStatusText(wxU8(text), 0);
    // وفي عنوان النافذة، فيراه المبصر في شريط المهام.
    streamNowPath_ = currentPath_;
    streamNowTitle_ = title;
    updateWindowTitle();
    announce(text, "announce_stream_title");
    onAiredTitle(title);
}

void MainWindow::announceStreamTitle() {
    if (liveUrl().empty()) {
        announce(i18n_.t("announce_not_a_stream"), {}, true);
        return;
    }
    const std::string title = engine_.streamTitle();
    announce(title.empty() ? i18n_.t("announce_no_stream_title")
                           : i18n_.format("announce_stream_title", {{"title", title}}),
             {}, true);
}

bool MainWindow::deferUntilDurationKnown(std::function<void()> action) {
    // القفزة اللي محتاجة المدة (End والأرقام الجانبية) لو اتضغطت والملف
    // لسه بيتحمّل: تتحفظ وتتنفّذ أول ما المدة تبقى معروفة، بدل ما تترمي في
    // صمت. والطلب الأحدث يلغي اللي قبله.
    if (engine_.length() > 0 && state_ != ump::PlayerState::Opening) {
        return false;
    }
    pendingSeek_ = std::move(action);
    return true;
}

std::string MainWindow::playlistLastFolder() const {
    const std::string folder = settings_.text("playlist_last_folder", "");
    std::error_code error;
    return !folder.empty() && std::filesystem::is_directory(ump::paths::pathFromUtf8(folder), error) ? folder : std::string();
}

void MainWindow::showOpenError(const std::string& message) {
    // MainWindow._show_error: سطر الحالة وإعلان ورسالة
    SetStatusText(wxU8(i18n_.t("status_error_open")), 0);
    announce(i18n_.t("status_error_open"), {}, true);
    wxMessageBox(wxU8(message), wxU8(i18n_.t("status_error_open")), wxICON_ERROR, this);
}

void MainWindow::announcePlaylistPosition() {
    if (playlist_.size() > 1 && playlist_.currentIndex() >= 0) {
        announce(i18n_.format("announce_playlist_position",
                              {{"index", std::to_string(playlist_.currentIndex() + 1)},
                               {"total", std::to_string(playlist_.size())}}),
                 "announce_playlist_position");
    }
}

void MainWindow::announceFileInfo() {
    // «الصيغة MP3، الجودة 128 كيلوبت في الثانية، المدة 3:20»: الجودة من حجم
    // الملف ومدته كما في PlayerEngine._probe_real_bit_rate
    const double length = engine_.length();
    long long kbps = 0;
    std::error_code error;
    const auto size = std::filesystem::file_size(ump::paths::pathFromUtf8(currentPath_), error);
    if (!error && size > 0 && length > 0) {
        kbps = static_cast<long long>(static_cast<double>(size) * 8 / length / 1000);
    }
    const std::string duration = formatTime(length);
    if (kbps > 0) {
        announce(i18n_.format("announce_file_info", {{"format", currentFormat_},
                                                     {"bitrate", std::to_string(kbps)},
                                                     {"duration", duration}}),
                 "announce_file_info");
    } else {
        announce(i18n_.format("announce_file_info_no_bitrate", {{"format", currentFormat_}, {"duration", duration}}),
                 "announce_file_info");
    }
    announcePlaylistPosition();
}

std::string MainWindow::indicatorsText() const {
    // ما يعمل الآن ولا يظهر في غير هذا (AnnounceMixin._indicators_text)
    std::vector<std::string> parts;
    const std::size_t recording = recordings_.size() + scheduledRunning_.size();
    if (recording) {
        parts.push_back(i18n_.format("indicator_recording",
                                     {{"stations", i18n_.countPhrase("count_stations", static_cast<long long>(recording))}}));
    }
    if (clip_) {
        const std::size_t marked = clip_->ranges.size();
        if (clip_->start) {
            parts.push_back(i18n_.format("indicator_clip_open", {{"number", std::to_string(marked + 1)}}));
        } else if (marked) {
            parts.push_back(i18n_.format("indicator_clips",
                                         {{"clips", i18n_.countPhrase("count_clips", static_cast<long long>(marked))}}));
        }
    }
    if (loop_) {
        parts.push_back(i18n_.t("indicator_loop"));
    } else if (loopStart_) {
        parts.push_back(i18n_.t("indicator_loop_start"));
    }
    if (settings_.flag("skip_silence", false)) {
        parts.push_back(i18n_.t("indicator_skip_silence"));
    }
    std::string text;
    for (const auto& part : parts) {
        text += (text.empty() ? "" : i18n_.t("list_separator")) + part;
    }
    return text;
}

void MainWindow::refreshIndicators() {
    const wxString text = wxU8(indicatorsText());
    if (GetStatusBar() && GetStatusBar()->GetStatusText(2) != text) {
        SetStatusText(text, 2);
    }
}

std::string MainWindow::seekHelpText() const {
    // وصف منزلق التقديم لقارئ الشاشة: مقدار كل مفتاح كما ضبطه المستخدم
    std::unordered_map<std::string, std::string> amounts;
    for (const char* kind : {"normal", "ctrl", "shift", "alt", "ctrl_shift"}) {
        const int seconds = settings_.seekStep(kind);
        amounts[kind] = seconds >= 60 && seconds % 60 == 0 ? i18n_.countPhrase("count_minutes", seconds / 60)
                                                           : i18n_.countPhrase("count_seconds", seconds);
    }
    return i18n_.format("help_seek", amounts);
}

void MainWindow::announceSeek(double position, const char* seekType, double jumpSeconds,
                              bool hasJump) {
    // announce_seek_mode: enabled/all، disabled، seconds_only، minutes_only.
    const std::string mode = settings_.text("announce_seek_mode", "enabled");
    if (mode == "disabled") {
        return;
    }
    // أصغر قفزة تُعلَن: الضغط المتكرر على سهم العشر ثواني لا يصير ثرثرة.
    // قفزات الأرقام الجانبية والذهاب لوقت تُعلَن دائمًا.
    if (hasJump) {
        const long long minimum = settings_.number("announce_seek_min_seconds", 0);
        if (minimum > 0 && std::abs(jumpSeconds) < static_cast<double>(minimum)) {
            return;
        }
    }
    const std::string type = seekType;
    bool speak = false;
    if (mode == "enabled" || mode == "all") {
        speak = true;
    } else if (mode == "seconds_only") {
        speak = type == "seconds" || type == "numpad";
    } else if (mode == "minutes_only") {
        speak = type == "minutes" || type == "numpad";
    }
    if (speak) {
        announce(i18n_.format("announce_seek_position", {{"time", formatTime(position)}}));
    }
}

void MainWindow::startHoldSeek(int keyCode, double initialDelta) {
    if (holdingSeek_) {
        return;
    }
    holdingSeek_ = true;
    holdingKey_ = keyCode;
    seekSpeedMultiplier_ = 1.0;
    holdTarget_ = effectivePosition();
    holdStart_ = holdTarget_;
    // الصوت مكتوم أثناء المسك، ويرجع كما كان عند الإفلات.
    mutedForHold_ = !engine_.muted();
    if (mutedForHold_) {
        engine_.setMuted(true);
    }
    // الضغطة الأولى بالمقدار المضبوط بالضبط؛ التسارع للمسك المطوّل.
    stepHoldSeek(initialDelta, false);
    holdSeekTimer_.Start(80);
}

void MainWindow::stepHoldSeek(double baseDelta, bool accelerate) {
    const double length = engine_.length();
    if (length <= 0) {
        return;
    }
    if (holdTarget_ < 0) {
        holdTarget_ = effectivePosition();
    }
    if (accelerate) {
        seekSpeedMultiplier_ = std::min(60.0, seekSpeedMultiplier_ * 1.25);
    }
    holdTarget_ = std::clamp(holdTarget_ + baseDelta * seekSpeedMultiplier_, 0.0, length);
    updateInfoLabels();
}

void MainWindow::onHoldSeekTimer(wxTimerEvent&) {
    if (!(wxGetKeyState(WXK_RIGHT) || wxGetKeyState(WXK_LEFT))) {
        stopHoldSeek();
        return;
    }
    if (holdingKey_ == WXK_RIGHT || holdingKey_ == WXK_LEFT) {
        stepHoldSeek(holdingKey_ == WXK_RIGHT ? 1.5 : -1.5, true);
    } else {
        stopHoldSeek();
    }
}

void MainWindow::stopHoldSeek() {
    if (!holdingSeek_) {
        holdingKey_ = 0;
        return;
    }
    holdingSeek_ = false;
    holdingKey_ = 0;
    holdSeekTimer_.Stop();
    if (holdTarget_ >= 0) {
        const double target = holdTarget_;
        const double jump = holdStart_ >= 0 ? target - holdStart_ : 0.0;
        const bool hasJump = holdStart_ >= 0;
        holdTarget_ = -1.0;
        holdStart_ = -1.0;
        engine_.seek(target);
        markSeek(target);
        announceSeek(target, "seconds", jump, hasJump);
    }
    if (mutedForHold_) {
        engine_.setMuted(false);
        mutedForHold_ = false;
    }
    updateInfoLabels();
}

void MainWindow::onKeyUp(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    if ((key == WXK_RIGHT || key == WXK_LEFT) && holdingKey_ == key) {
        markKeyPress();  // الموضع الجديد يُعلن عند الإفلات
        stopHoldSeek();
    }
    event.Skip();
}

void MainWindow::registerGlobalMediaKeys() {
    // أزرار الوسائط في لوحة المفاتيح تعمل والبرنامج في الخلفية
    // (enable_global_media_keys).
    if (!settings_.flag("enable_global_media_keys", true)) {
        return;
    }
    constexpr int kFirstHotKey = 0xB000;
    const int keys[] = {WXK_MEDIA_PLAY_PAUSE, WXK_MEDIA_STOP, WXK_MEDIA_NEXT_TRACK,
                        WXK_MEDIA_PREV_TRACK};
    for (int i = 0; i < 4; ++i) {
        if (RegisterHotKey(kFirstHotKey + i, wxMOD_NONE, keys[i])) {
            mediaHotKeys_.push_back(kFirstHotKey + i);
        }
    }
}

void MainWindow::unregisterGlobalMediaKeys() {
    for (int id : mediaHotKeys_) {
        UnregisterHotKey(id);
    }
    mediaHotKeys_.clear();
}

void MainWindow::onGlobalHotKey(wxKeyEvent& event) {
    markKeyPress();
    switch (event.GetId() - 0xB000) {
        case 0:
            togglePlayPause();
            break;
        case 1:
            stopPlayback();
            break;
        case 2:
            playNext();
            break;
        case 3:
            playPrevious();
            break;
        default:
            if (!onEditorHotkey(event.GetId())) {
                event.Skip();
            }
            break;
    }
}

void MainWindow::announceDebounced(const std::string& message, const std::string& settingKey) {
    pendingManualMessage_ = message;
    pendingManualKey_ = settingKey;
    hasPendingManual_ = true;
    manualAnnounceTimer_.Start(120, wxTIMER_ONE_SHOT);
}

void MainWindow::changeVolume(int delta) {
    const int value = std::clamp(settings_.volume() + delta, 0, kMaxVolume);
    engine_.setVolume(scaledVolume(value));
    settings_.setVolume(value);
    volumeSlider_->SetValue(value);
    volumePercentLabel_->SetLabel(wxString::Format("%d%%", value));
    lastAnnouncedVolume_ = value;
    announce(i18n_.format("announce_volume", {{"percent", std::to_string(value)}}),
             "announce_volume_changes");
}

void MainWindow::toggleMute() {
    const bool wasMuted = engine_.muted();
    engine_.setMuted(!wasMuted);
    announce(i18n_.t(wasMuted ? "announce_unmuted" : "announce_muted"), "announce_mute_toggle");
}

void MainWindow::changeSpeed(double target) {
    const double rate = std::clamp(std::round(target * 100.0) / 100.0,
                                   ump::Settings::kMinPlaybackSpeed,
                                   ump::Settings::kMaxPlaybackSpeed);
    endFastSilence();
    engine_.setRate(rate);
    // _remember_speed: السرعة تفضيل للملف نفسه (كتاب صوتي بسرعة 1.5).
    if (!currentPath_.empty() && !ump::formats::isStreamUrl(currentPath_)) {
        settings_.setFileSpeed(currentPath_, rate);
    }
    announce(i18n_.format("announce_playback_speed", {{"speed", formatSpeed(rate)}}),
             "announce_playback_speed");
}

void MainWindow::goToTime() {
    if (currentPath_.empty()) {
        announce(i18n_.t("goto_no_file"), {}, true);
        return;
    }
    const double length = engine_.length();
    wxTextEntryDialog dialog(
        this, wxU8(i18n_.format("goto_prompt", {{"total", formatTime(length)}})),
        wxU8(i18n_.t("goto_title")));
    if (dialog.ShowModal() != wxID_OK) {
        SetFocus();
        return;
    }
    SetFocus();
    double target = 0.0;
    if (!parseTimeText(dialog.GetValue(), &target)) {
        announce(i18n_.t("goto_invalid"), {}, true);
        return;
    }
    if (length > 0 && target > length) {
        announce(i18n_.format("goto_past_end", {{"total", formatTime(length)}}), {}, true);
        return;
    }
    rememberJump();
    seekTo(target, false);
    announce(i18n_.format("goto_done", {{"time", formatTime(target)}}), {}, true);
}

void MainWindow::announceTimeStatus() {
    // أثناء الرجوع في البث: وقت البث والتأخر عن المباشر
    if (timeshift_ && timeshiftTimeStatus()) {
        return;
    }
    if (currentPath_.empty()) {
        return;
    }
    const std::string message =
        i18n_.format("announce_time_status", {{"current", formatTime(engine_.position())}});
    SetStatusText(wxU8(message), 0);
    announceDebounced(message, "announce_time_status");
}

void MainWindow::announceRemaining() {
    if (currentPath_.empty()) {
        return;
    }
    const double length = engine_.length();
    const double remaining = length > 0 ? std::max(0.0, length - engine_.position()) : 0.0;
    const std::string message =
        i18n_.format("announce_remaining_only", {{"remaining", formatTime(remaining)}});
    SetStatusText(wxU8(message), 0);
    announceDebounced(message, "announce_remaining_time");
}

void MainWindow::announceDuration() {
    if (currentPath_.empty()) {
        return;
    }
    const std::string message =
        i18n_.format("announce_duration", {{"total", formatTime(engine_.length())}});
    SetStatusText(wxU8(message), 0);
    announceDebounced(message, "announce_duration_announce");
}

void MainWindow::toggleAnnouncements() {
    const bool enabled = !settings_.announceAccessibility();
    settings_.setAnnounceAccessibility(enabled);
    settings_.save();
    const std::string text =
        i18n_.t(enabled ? "announce_accessibility_enabled" : "announce_accessibility_disabled");
    showMessage(text);
    announcer_.announce(text);
}

void MainWindow::toggleFullScreen() {
    const bool going = !IsFullScreen();
    ShowFullScreen(going);
    headerPanel_->Show(!going);
    controlsPanel_->Show(!going);
    mainPanel_->Layout();
    const std::string message =
        i18n_.t(going ? "announce_fullscreen_on" : "announce_fullscreen_off");
    SetStatusText(wxU8(message), 0);
    announce(message, "announce_fullscreen");
}

// ------------------------------------------------------------------ الأدوات

namespace {

// نافذة «حول» كما في AboutDialog (gui/dialogs.py).
class AboutDialog : public wxDialog {
public:
    AboutDialog(wxWindow* parent, const ump::I18n& i18n, std::function<void()> openGuide)
        : wxDialog(parent, wxID_ANY, wxU8(i18n.t("menu_about"))) {
        auto* panel = new wxPanel(this);
        if (theme::customColoursAllowed() && !theme::isDark()) {
            panel->SetBackgroundColour(wxColour(248, 250, 252));
        }
        const auto light = [](wxWindow* window, const wxColour& colour) {
            if (theme::customColoursAllowed() && !theme::isDark()) {
                window->SetForegroundColour(colour);
            }
        };
        auto* mainSizer = new wxBoxSizer(wxVERTICAL);
        auto* header = new wxBoxSizer(wxHORIZONTAL);
        wxIcon icon(wxT("IDI_APP_ICON"), wxBITMAP_TYPE_ICO_RESOURCE, 75, 75);
        if (icon.IsOk()) {
            wxBitmap bitmap;
            bitmap.CopyFromIcon(icon);
            header->Add(new wxStaticBitmap(panel, wxID_ANY, bitmap), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 15);
        }
        auto* titles = new wxBoxSizer(wxVERTICAL);
        auto* title = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("app_title")));
        title->SetFont(wxFontInfo(18).Bold());
        light(title, wxColour(0, 70, 140));
        // الإصدار بأرقام لاتينية: علامة الاتجاه اليساري قبله (U+200E).
        auto* version = new wxStaticText(
            panel, wxID_ANY, wxU8(i18n.format("about_version", {{"version", "\xE2\x80\x8E" UMP_VERSION}})));
        version->SetFont(wxFontInfo(11).Bold());
        light(version, wxColour(80, 100, 120));
        titles->Add(title, 0, wxBOTTOM, 4);
        titles->Add(version, 0);
        header->Add(titles, 1, wxALIGN_CENTER_VERTICAL);
        mainSizer->Add(header, 0, wxEXPAND | wxALL, 20);
        mainSizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxLEFT | wxRIGHT, 20);

        auto* intro = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("about_vision_text")));
        intro->Wrap(450);
        intro->SetFont(wxFontInfo(10));
        light(intro, wxColour(30, 30, 30));
        mainSizer->Add(intro, 0, wxALL | wxALIGN_CENTER_HORIZONTAL, 20);

        auto* box = new wxStaticBox(panel, wxID_ANY, wxU8(i18n.t("about_features_title")));
        box->SetFont(wxFontInfo(10).Bold());
        light(box, wxColour(0, 70, 140));
        auto* features = new wxStaticBoxSizer(box, wxVERTICAL);
        auto* featuresText = new wxStaticText(box, wxID_ANY, wxU8(i18n.t("about_features_text")));
        featuresText->SetFont(wxFontInfo(10));
        light(featuresText, wxColour(50, 50, 50));
        features->Add(featuresText, 0, wxALL, 10);
        mainSizer->Add(features, 0, wxEXPAND | wxLEFT | wxRIGHT, 20);
        mainSizer->AddSpacer(10);

        auto* publisherSizer = new wxBoxSizer(wxVERTICAL);
        auto* publisher = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("about_publisher")));
        publisher->SetFont(wxFontInfo(11).Bold());
        light(publisher, wxColour(20, 20, 20));
        auto* copyright = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("about_copyright")));
        copyright->SetFont(wxFontInfo(9));
        light(copyright, wxColour(120, 120, 120));
        copyright->Wrap(400);
        publisherSizer->Add(publisher, 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, 5);
        publisherSizer->Add(copyright, 0, wxALIGN_CENTER_HORIZONTAL);
        mainSizer->Add(publisherSizer, 0, wxEXPAND | wxTOP | wxBOTTOM, 15);
        mainSizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxLEFT | wxRIGHT, 20);

        auto* buttons = new wxBoxSizer(wxHORIZONTAL);
        if (openGuide) {
            auto* guide = new wxButton(panel, wxID_ANY, wxU8(i18n.t("menu_user_guide")),
                                       wxDefaultPosition, wxSize(130, 38));
            guide->SetFont(wxFontInfo(10).Bold());
            guide->Bind(wxEVT_BUTTON, [openGuide](wxCommandEvent&) { openGuide(); });
            buttons->Add(guide, 0, wxRIGHT, 15);
        }
        auto* close = new wxButton(panel, wxID_OK, wxU8(i18n.t("converter_close_button")),
                                   wxDefaultPosition, wxSize(100, 38));
        close->SetFont(wxFontInfo(10).Bold());
        buttons->Add(close, 0);
        mainSizer->Add(buttons, 0, wxALIGN_CENTER_HORIZONTAL | wxALL, 15);

        panel->SetSizer(mainSizer);
        auto* outer = new wxBoxSizer(wxVERTICAL);
        outer->Add(panel, 1, wxEXPAND);
        SetSizerAndFit(outer);
        CenterOnParent();
        close->SetFocus();
        close->SetDefault();
        SetEscapeId(wxID_OK);
    }
};

bool writeUtf8File(const std::filesystem::path& path, const std::string& text, bool bom) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (bom) {
        out << "\xEF\xBB\xBF";
    }
    out << text;
    return static_cast<bool>(out);
}

}  // namespace

void MainWindow::showUserGuide() {
    const auto path = ump::paths::appDataDir() / (L"user_guide_" + ump::paths::toWide(i18n_.language()) + L".html");
    if (!writeUtf8File(path, ump::guide::userGuideHtml(i18n_, settings_, UMP_VERSION), false)) {
        wxMessageBox(wxU8(i18n_.t("title_error")), wxU8(i18n_.t("menu_user_guide")), wxICON_ERROR, this);
        return;
    }
    wxLaunchDefaultBrowser("file:///" + wxString(path.generic_wstring()));
}

void MainWindow::exportShortcutsDoc() {
    wxFileDialog dialog(this, wxU8(i18n_.t("export_shortcuts_dialog_title")), "",
                        wxU8(i18n_.t("shortcuts_file_name")), "Text files|*.txt|All files|*.*",
                        wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    const int result = dialog.ShowModal();
    SetFocus();
    if (result != wxID_OK) {
        return;
    }
    std::string path = toUtf8(dialog.GetPath());
    std::string lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".txt") != 0) {
        path += ".txt";
    }
    // BOM وأسطر ويندوز: المفكرة وبرامج ويندوز القديمة تقرأ العربية سليمة.
    if (!writeUtf8File(ump::paths::pathFromUtf8(path),
                       ump::guide::shortcutsText(i18n_, settings_, UMP_VERSION), true)) {
        wxMessageBox(wxU8(path), wxU8(i18n_.t("title_error")), wxICON_ERROR, this);
        return;
    }
    announce(i18n_.t("announce_shortcuts_export_success"));
    wxMessageBox(wxU8(i18n_.t("announce_shortcuts_export_success") + ":\n" + path),
                 wxU8(i18n_.t("export_shortcuts_dialog_title")), wxICON_INFORMATION, this);
}

void MainWindow::exportSettings() {
    wxFileDialog dialog(this, wxU8(i18n_.t("export_settings_dialog_title")), "", "",
                        wxU8(i18n_.t("settings_file_wildcard")), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    const int result = dialog.ShowModal();
    SetFocus();
    if (result != wxID_OK) {
        return;
    }
    std::string path = toUtf8(dialog.GetPath());
    std::string lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.size() < 5 || lower.compare(lower.size() - 5, 5, ".json") != 0) {
        path += ".json";
    }
    const bool ok = settings_.exportTo(ump::paths::pathFromUtf8(path));
    announce(i18n_.t(ok ? "announce_export_settings_success" : "announce_export_settings_failed"),
             "announce_settings_import_export");
}

void MainWindow::importSettings() {
    wxFileDialog dialog(this, wxU8(i18n_.t("import_settings_dialog_title")), "", "",
                        wxU8(i18n_.t("settings_file_wildcard")), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    const int result = dialog.ShowModal();
    SetFocus();
    if (result != wxID_OK) {
        return;
    }
    const bool ok = settings_.importFrom(ump::paths::pathFromUtf8(toUtf8(dialog.GetPath())));
    announce(i18n_.t(ok ? "announce_import_settings_success" : "announce_import_settings_failed"),
             "announce_settings_import_export");
}

void MainWindow::exportDiagnostics() {
    // على سطح المكتب مباشرة بلا نافذة حفظ: المستخدم يفعل هذا وهو يواجه مشكلة
    // أصلًا، ومربع الحفظ احتكاك زائد لمستخدم قارئ الشاشة.
    const std::string report =
        ump::diagnostics::buildReport(UMP_VERSION, settings_, engine_.version(), ump::paths::logFile());
    // شبكة الأمان الأخيرة: لو تسرّب معرّف شخصي لا يُحفظ شيء.
    if (ump::diagnostics::containsPersonalInformation(report)) {
        ump::logging::warning("التقرير التشخيصي فيه معلومات شخصية - أُلغي الحفظ");
        announce(i18n_.t("diagnostics_blocked"), {}, true);
        return;
    }
    std::filesystem::path folder;
    PWSTR desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop) {
        folder = desktop;
    }
    CoTaskMemFree(desktop);
    std::error_code error;
    if (folder.empty() || !std::filesystem::is_directory(folder, error)) {
        PWSTR documents = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents)) && documents) {
            folder = documents;
        }
        CoTaskMemFree(documents);
    }
    const auto target = folder / L"Omnya_Diagnostics.txt";
    if (!writeUtf8File(target, report, false)) {
        announce(i18n_.format("diagnostics_failed", {{"error", ump::paths::toUtf8(target.wstring())}}), {}, true);
        return;
    }
    announce(i18n_.format("diagnostics_saved", {{"name", "Omnya_Diagnostics.txt"}}), {}, true);
    wxMessageBox(wxU8(i18n_.format("diagnostics_saved_details", {{"path", ump::paths::toUtf8(target.wstring())}})),
                 wxU8(i18n_.t("diagnostics_title")), wxICON_INFORMATION, this);
    SetFocus();
}

void MainWindow::showAbout() {
    {
        AboutDialog dialog(this, i18n_, [this] { showUserGuide(); });
        dialog.ShowModal();
    }
    SetFocus();
}

void MainWindow::savePosition() {
    if (currentPath_.empty() || ump::formats::isStreamUrl(currentPath_) || isTimeshiftPath(currentPath_)) {
        return;
    }
    const double length = engine_.length();
    const double position = engine_.position();
    if (length > 0 && position >= length - 2.0) {
        settings_.clearPosition(currentPath_);
        return;
    }
    if (position > 1.0) {
        settings_.setPosition(currentPath_, position);
    }
    if (length > 0 && settings_.flag("keep_history", true)) {
        history_.updatePosition(currentPath_, position, length);
    }
}

void MainWindow::announce(const std::string& text, const std::string& settingKey, bool force) {
    if (text.empty()) {
        return;
    }
    showMessage(text);
    if (!force && !settings_.isAnnouncementEnabled(settingKey)) {
        return;
    }
    // نتيجة مفتاح ضغطه المستخدم للتو تقطع ما يقوله القارئ، فلا تنتظر خلف
    // نتائج ضغطات سابقة. مرة واحدة: ما يليها في نفس الأمر (الملف ثم موضعه)
    // يُقال بعدها بالترتيب.
    const bool interrupt = keyPressMillis_ > 0 && nowMillis() - keyPressMillis_ < 1000;
    keyPressMillis_ = 0;
    announcer_.announce(text, interrupt);
}

void MainWindow::markKeyPress() { keyPressMillis_ = nowMillis(); }

void MainWindow::showMessage(const std::string& text) {
    // الخانة الثانية: آخر ما أعلنه البرنامج، فيراه المبصر، ثم تُمسح بعد
    // 15 ثانية.
    SetStatusText(wxU8(text), 1);
    messageTimer_.StartOnce(15000);
}
