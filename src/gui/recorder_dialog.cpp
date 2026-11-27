#include "gui/recorder_dialog.h"

#include "core/alert_tone.h"

#include <windows.h>
#include <mmsystem.h>
#include <wx/clipbrd.h>
#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/slider.h>
#include <wx/statbox.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "gui/button_icons.h"
#include "app/output_folders.h"
#include "app/paths.h"
#include "app/settings.h"
#include "core/arabic_text.h"
#include "core/media_formats.h"

#ifndef UMP_VERSION
#define UMP_VERSION "0.1.0"
#endif

namespace {

namespace fs = std::filesystem;

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

const std::vector<int> kBitDepths = {16, 24, 32};
const std::vector<std::string> kEnhanceLevels = {"off", "clean", "denoise"};
const std::vector<std::string> kGateLevels = {"off", "high", "medium", "low"};
const std::vector<double> kPauseChoices = {1.0, 0.5, 0.25};
constexpr int kMicCheckSeconds = 10;

std::string formatElapsed(double seconds) {
    const long long total = static_cast<long long>(seconds);
    char text[32] = {};
    if (total >= 3600) {
        std::snprintf(text, sizeof(text), "%02lld:%02lld:%02lld", total / 3600, (total % 3600) / 60, total % 60);
    } else {
        std::snprintf(text, sizeof(text), "%02lld:%02lld", total / 60, total % 60);
    }
    return text;
}

fs::path defaultRecordingPath(const fs::path& folder, const std::string& extension, const std::string& prefix) {
    const std::time_t value = std::time(nullptr);
    std::tm moment{};
    localtime_s(&moment, &value);
    char stamp[32] = {};
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &moment);
    return folder / ump::paths::pathFromUtf8(prefix + stamp + extension);
}

void chime(const ump::Settings& settings, bool error) {
    if (settings.flag("enable_completion_sound", true)) {
        PlaySoundW(error ? L"SystemExclamation" : L"SystemAsterisk", nullptr, SND_ALIAS | SND_ASYNC);
    }
}


// الإيقاف التلقائي بالدقائق (0 بلا إيقاف)، وما يحدث بعد الحفظ
const std::vector<int> kAutoStopMinutes = {0, 5, 10, 15, 30, 45, 60, 90, 120, 180};
const std::vector<std::string> kAfterSave = {"nothing", "play", "edit"};
// طرق التنبيه، وحدود المراقبة: قمة فوق -1 ديسيبل تقترب من التشوّه، وما تحت
// -74 ديسيبل عشر ثوانٍ انقطاع لا سكوت (الغرفة الهادئة نفسها أعلى من ذلك)
const std::vector<std::string> kAlertModes = {"speech", "tone", "braille", "off"};
constexpr double kNearClipPeak = 0.89;
constexpr double kSilentRms = 0.0002;
constexpr double kSilentSeconds = 10.0;
}  // namespace

// ===================================================================== مؤشر المستوى

LevelMeter::LevelMeter(wxWindow* parent) : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE) {
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetMinSize(wxSize(-1, 32));
    Bind(wxEVT_PAINT, &LevelMeter::onPaint, this);
}

void LevelMeter::setLevel(double rms, double peak) {
    rms_ = std::clamp(rms, 0.0, 1.0);
    peak_ = std::clamp(peak, 0.0, 1.0);
    Refresh();
}

void LevelMeter::setWarning(const wxString& text, const wxColour& colour) {
    warning_ = text;
    warningColour_ = colour;
    warningUntil_ = wxGetLocalTimeMillis() + 1500;
    Refresh();
}

void LevelMeter::onPaint(wxPaintEvent&) {
    wxAutoBufferedPaintDC dc(this);
    const wxSize size = GetClientSize();
    dc.SetBackground(wxBrush(wxColour(18, 18, 18)));
    dc.Clear();
    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) {
        return;
    }
    gc->SetPen(*wxTRANSPARENT_PEN);
    gc->SetBrush(wxBrush(wxColour(35, 35, 35)));
    gc->DrawRoundedRectangle(0, 0, size.x, size.y, 6);
    const double width = size.x * rms_;
    if (width > 0) {
        gc->SetBrush(wxBrush(peak_ >= 0.98 ? wxColour(235, 60, 60) : wxColour(0, 180, 120)));
        gc->DrawRoundedRectangle(0, 0, width, size.y, 6);
    }
    if (peak_ > 0) {
        gc->SetBrush(wxBrush(wxColour(255, 255, 255)));
        gc->DrawRectangle(std::min(size.x - 3.0, size.x * peak_), 0, 3, size.y);
    }
    // العلامة: إطار ملوّن ونص في وسط المؤشر لمدة قصيرة
    if (!warning_.empty() && wxGetLocalTimeMillis() < warningUntil_) {
        gc->SetPen(wxPen(warningColour_, 3));
        gc->SetBrush(*wxTRANSPARENT_BRUSH);
        gc->DrawRoundedRectangle(1.5, 1.5, size.x - 3, size.y - 3, 6);
        gc->SetFont(wxFont(11, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD), *wxWHITE);
        double w = 0;
        double h = 0;
        gc->GetTextExtent(warning_, &w, &h);
        gc->SetBrush(wxBrush(warningColour_));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRoundedRectangle((size.x - w) / 2 - 8, (size.y - h) / 2 - 2, w + 16, h + 4, 4);
        gc->DrawText(warning_, (size.x - w) / 2, (size.y - h) / 2);
    }
}

// ===================================================================== الاختصارات المرسومة

ShortcutStrip::ShortcutStrip(wxWindow* parent)
    : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE) {
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetMinSize(wxSize(-1, 22));
    Bind(wxEVT_PAINT, &ShortcutStrip::onPaint, this);
}

void ShortcutStrip::setLines(const std::vector<wxString>& lines) {
    if (lines == lines_) {
        return;
    }
    lines_ = lines;
    SetMinSize(wxSize(-1, 6 + 18 * static_cast<int>(std::max<std::size_t>(1, lines_.size()))));
    GetParent()->Layout();
    Refresh();
}

void ShortcutStrip::onPaint(wxPaintEvent&) {
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
    dc.Clear();
    dc.SetFont(wxFont(9, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL));
    dc.SetTextForeground(wxColour(176, 190, 210));
    const wxSize size = GetClientSize();
    int y = 3;
    for (const auto& line : lines_) {
        const wxSize extent = dc.GetTextExtent(line);
        dc.DrawText(line, (size.x - extent.x) / 2, y);
        y += 18;
    }
}

// ===================================================================== النافذة

RecorderFrame::RecorderFrame(const ump::I18n& i18n, ump::Settings& settings, Announce announce)
    : wxFrame(nullptr, wxID_ANY, wxU8(i18n.t("recorder_dialog_title")), wxDefaultPosition, wxSize(580, 610),
              wxDEFAULT_FRAME_STYLE & ~wxMAXIMIZE_BOX),
      i18n_(i18n),
      settings_(settings),
      announce_(std::move(announce)) {
    const auto alive = alive_;
    recorder_ = std::make_unique<ump::recorder::AudioRecorder>(
        i18n_,
        [this, alive](double rms, double peak) {
            lastRms_ = rms;
            lastPeak_ = peak;
            if (wxTheApp) {
                wxTheApp->CallAfter([this, alive, rms, peak] {
                    if (!*alive) {
                        return;
                    }
                    meter_->setLevel(rms, peak);
                    monitorLevel(rms, peak);
                    if (recorder_->hadClipping() && !clippingShown_ && recorder_->recording()) {
                        clippingShown_ = true;
                        clippingWarning_->SetLabel(wxU8(i18n_.t("recorder_clipping_live_warning")));
                        clippingWarning_->Wrap(std::max(240, GetSize().x - 80));
                        clippingWarning_->Show();
                        Layout();
                    }
                });
            }
        },
        [this, alive](const std::string& message) {
            if (wxTheApp) {
                wxTheApp->CallAfter([this, alive, message] {
                    if (!*alive) {
                        return;
                    }
                    if (recorder_->recording() && !recorder_->secondaryError().empty() &&
                        message.find(recorder_->secondaryError()) != std::string::npos) {
                        say(message);  // الجهاز الثاني وحده: التسجيل مستمر
                        return;
                    }
                    wxMessageBox(wxU8(i18n_.format("recorder_error_runtime", {{"error", message}})),
                                 wxU8(i18n_.t("recorder_dialog_title")), wxICON_ERROR, this);
                    performStop();
                });
            }
        });
    const std::string extension = settings_.text("recorder_default_format", ".wav");
    outputPath_ = defaultRecordingPath(ump::outputFolder(settings_, "recorder_output_folder", "recordings"), extension,
                                       i18n_.t("recorder_file_prefix"));
    buildUi();
    Bind(wxEVT_CLOSE_WINDOW, &RecorderFrame::onClose, this);
    Bind(wxEVT_ACTIVATE, [this](wxActivateEvent& event) {
        if (event.GetActive() && micLevel_) {
            const auto level = micLevel_->get();
            if (!level) {
                refreshMicLevel();
            } else if (*level != micLevelSlider_->GetValue()) {
                micLevelSlider_->SetValue(*level);
                micLevelValue_->SetLabel(wxU8(i18n_.format("recorder_mic_level_value", {{"level", std::to_string(*level)}})));
            }
        }
        event.Skip();
    });
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& event) {
        const int key = event.GetKeyCode();
        if (key == WXK_ESCAPE) {
            Close();
        } else if (event.ControlDown() && !event.AltDown() && key == 'R') {
            toggleRecording();
        } else if (event.ControlDown() && !event.AltDown() && key == 'S') {
            if (isRecording()) {
                performStop();
            }
        } else if (event.ControlDown() && !event.AltDown() && key == 'P') {
            if (isRecording()) {
                pauseResume();
            }
        } else if (event.ControlDown() && !event.AltDown() && key == 'L') {
            announceLevel();
        } else if (event.ControlDown() && !event.AltDown() && key == 'B') {
            addMark();
        } else {
            event.Skip();
        }
    });
    uiTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        elapsed_->SetLabel(formatElapsed(recorder_->elapsedSeconds()));
        checkAutoStop();
        refreshStatus();
    });
    micCheckTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (--micCheckRemaining_ > 0) {
            elapsed_->SetLabel(std::to_string(micCheckRemaining_));
            return;
        }
        finishMicCheck();
    });
}

RecorderFrame::~RecorderFrame() { *alive_ = false; }

void RecorderFrame::say(const std::string& text) {
    if (announce_) {
        announce_(text);
    }
}

void RecorderFrame::buildUi() {
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* panel = new wxPanel(this);
    auto* main = new wxBoxSizer(wxVERTICAL);

    // شاشة العرض والمؤشر
    auto* display = new wxPanel(panel);
    display->SetBackgroundColour(wxColour(28, 35, 49));
    auto* displaySizer = new wxBoxSizer(wxVERTICAL);
    elapsed_ = new wxStaticText(display, wxID_ANY, "00:00");
    elapsed_->SetLayoutDirection(wxLayout_LeftToRight);
    elapsed_->SetForegroundColour(*wxWHITE);
    elapsed_->SetFont(wxFont(28, wxFONTFAMILY_MODERN, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD));
    displaySizer->Add(elapsed_, 0, wxALIGN_CENTER | wxALL, 10);
    meter_ = new LevelMeter(display);
    displaySizer->Add(meter_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);
    clippingWarning_ = new wxStaticText(display, wxID_ANY, wxEmptyString);
    clippingWarning_->SetForegroundColour(wxColour(255, 209, 102));
    clippingWarning_->Hide();
    displaySizer->Add(clippingWarning_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);
    // سطر الحالة أثناء التسجيل: الإعدادات باختصار، والإيقاف التلقائي، والعلامات
    statusLine_ = new wxStaticText(display, wxID_ANY, wxEmptyString);
    statusLine_->SetForegroundColour(wxColour(220, 228, 240));
    statusLine_->Hide();
    displaySizer->Add(statusLine_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);
    shortcuts_ = new ShortcutStrip(display);
    displaySizer->Add(shortcuts_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
    display->SetSizer(displaySizer);
    main->Add(display, 0, wxEXPAND | wxALL, 10);

    auto* box = new wxStaticBoxSizer(wxVERTICAL, panel, t("recorder_settings_box"));
    settingsBox_ = box;
    wxWindow* parent = box->GetStaticBox();
    const auto labeled = [&](wxSizer* row, const wxString& label, wxWindow* control, int proportion = 1) {
        row->Add(new wxStaticText(parent, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
        row->Add(control, proportion, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
        control->SetName(label);
    };

    auto* deviceRow = new wxBoxSizer(wxHORIZONTAL);
    deviceChoice_ = new wxChoice(parent, wxID_ANY);
    labeled(deviceRow, t("recorder_device_label"), deviceChoice_);
    box->Add(deviceRow, 0, wxEXPAND | wxALL, 6);

    auto* levelRow = new wxBoxSizer(wxHORIZONTAL);
    micLevelLabel_ = new wxStaticText(parent, wxID_ANY, t("recorder_mic_level_label"));
    micLevelSlider_ = new wxSlider(parent, wxID_ANY, 100, 0, 100);
    micLevelSlider_->SetName(t("recorder_mic_level_label"));
    micLevelSlider_->SetPageSize(10);
    micLevelValue_ = new wxStaticText(parent, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(48, -1));
    micLevelValue_->SetLayoutDirection(wxLayout_LeftToRight);
    levelRow->Add(micLevelLabel_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    levelRow->Add(micLevelSlider_, 1, wxALIGN_CENTER_VERTICAL);
    levelRow->Add(micLevelValue_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 6);
    box->Add(levelRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
    keepRow_ = levelRow;  // مستوى المايكروفون يبقى أثناء التسجيل
    micLevelNote_ = new wxStaticText(parent, wxID_ANY, wxEmptyString);
    micLevelNote_->Hide();
    box->Add(micLevelNote_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    dualCheck_ = new wxCheckBox(parent, wxID_ANY, t("recorder_dual_input"));
    box->Add(dualCheck_, 0, wxLEFT | wxRIGHT | wxTOP, 6);
    auto* secondaryRow = new wxBoxSizer(wxHORIZONTAL);
    secondaryLabel_ = new wxStaticText(parent, wxID_ANY, t("recorder_secondary_device"));
    secondaryChoice_ = new wxChoice(parent, wxID_ANY);
    secondaryChoice_->SetName(t("recorder_secondary_device"));
    secondaryChoice_->Disable();
    secondaryLabel_->Disable();
    secondaryRow->Add(secondaryLabel_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    secondaryRow->Add(secondaryChoice_, 1, wxALIGN_CENTER_VERTICAL);
    box->Add(secondaryRow, 0, wxEXPAND | wxALL, 6);
    populateDevices();

    auto* formatRow = new wxBoxSizer(wxHORIZONTAL);
    rateChoice_ = new wxChoice(parent, wxID_ANY);
    channelsChoice_ = new wxChoice(parent, wxID_ANY);
    labeled(formatRow, t("recorder_sample_rate_label"), rateChoice_);
    labeled(formatRow, t("recorder_channels_label"), channelsChoice_);
    box->Add(formatRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
    rateNote_ = new wxStaticText(parent, wxID_ANY, wxEmptyString);
    rateNote_->Hide();
    box->Add(rateNote_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    auto* qualityRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString depths;
    for (const int depth : kBitDepths) {
        depths.Add(wxU8(i18n_.t("recorder_bit_depth_" + std::to_string(depth))));
    }
    bitDepthChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, depths);
    const auto depth = std::find(kBitDepths.begin(), kBitDepths.end(), static_cast<int>(settings_.number("recorder_default_bit_depth", 16)));
    bitDepthChoice_->SetSelection(depth == kBitDepths.end() ? 0 : static_cast<int>(depth - kBitDepths.begin()));
    auto formats = ump::media_formats::extensions(false);
    if (std::find(formats.begin(), formats.end(), ".ts") == formats.end()) {
        formats.push_back(".ts");
        std::sort(formats.begin(), formats.end());
    }
    wxArrayString formatLabels;
    for (const auto& extension : formats) {
        formatLabels.Add(wxU8(extension));
    }
    formatChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, formatLabels);
    const int formatIndex = formatChoice_->FindString(wxU8(settings_.text("recorder_default_format", ".wav")));
    formatChoice_->SetSelection(formatIndex == wxNOT_FOUND ? 0 : formatIndex);
    labeled(qualityRow, t("recorder_bit_depth_label"), bitDepthChoice_);
    labeled(qualityRow, t("recorder_format_label"), formatChoice_);
    box->Add(qualityRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    auto* enhanceRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString enhance;
    for (const auto& level : kEnhanceLevels) {
        enhance.Add(wxU8(i18n_.t("recorder_enhance_" + level)));
    }
    enhanceChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, enhance);
    const auto enhanceIt = std::find(kEnhanceLevels.begin(), kEnhanceLevels.end(), settings_.text("recorder_enhance_level", "clean"));
    enhanceChoice_->SetSelection(enhanceIt == kEnhanceLevels.end() ? 1 : static_cast<int>(enhanceIt - kEnhanceLevels.begin()));
    labeled(enhanceRow, t("recorder_enhance_label"), enhanceChoice_);
    box->Add(enhanceRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    auto* gateRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString gates;
    for (const auto& level : kGateLevels) {
        gates.Add(wxU8(i18n_.t("recorder_gate_" + level)));
    }
    gateChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, gates);
    const auto gateIt = std::find(kGateLevels.begin(), kGateLevels.end(), settings_.text("recorder_voice_gate", "off"));
    gateChoice_->SetSelection(gateIt == kGateLevels.end() ? 0 : static_cast<int>(gateIt - kGateLevels.begin()));
    labeled(gateRow, t("recorder_gate_label"), gateChoice_);
    box->Add(gateRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    auto* pauseRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString pauses;
    for (std::size_t i = 0; i < kPauseChoices.size(); ++i) {
        pauses.Add(wxU8(i18n_.t("recorder_gate_pause_" + std::to_string(i))));
    }
    pauseChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, pauses);
    pauseChoice_->SetHelpText(t("recorder_gate_pause_hint"));
    const auto stored = settings_.jsonValue("recorder_gate_pause");
    const double pause = stored.is_number() ? stored.get<double>() : 1.0;
    const auto pauseIt = std::find(kPauseChoices.begin(), kPauseChoices.end(), pause);
    pauseChoice_->SetSelection(pauseIt == kPauseChoices.end() ? 0 : static_cast<int>(pauseIt - kPauseChoices.begin()));
    labeled(pauseRow, t("recorder_gate_pause_label"), pauseChoice_);
    box->Add(pauseRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
    syncGatePause();

    // الإيقاف التلقائي بعد مدة، وما يحدث بعد الحفظ
    auto* autoRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString stops;
    for (const int minutes : kAutoStopMinutes) {
        if (minutes == 0) {
            stops.Add(t("recorder_auto_stop_off"));
        } else if (minutes % 60 == 0) {
            stops.Add(wxU8(i18n_.countPhrase("count_hours", minutes / 60)));
        } else {
            stops.Add(wxU8(i18n_.countPhrase("count_minutes", minutes)));
        }
    }
    auto* autoCaption = new wxStaticText(parent, wxID_ANY, t("recorder_auto_stop_label"));
    autoStopChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, stops);
    autoStopChoice_->SetName(t("recorder_auto_stop_label"));
    autoStopChoice_->SetToolTip(t("recorder_auto_stop_hint"));
    const auto storedStop = std::find(kAutoStopMinutes.begin(), kAutoStopMinutes.end(),
                                      static_cast<int>(settings_.number("recorder_auto_stop_minutes", 0)));
    autoStopChoice_->SetSelection(storedStop == kAutoStopMinutes.end() ? 0
                                                                       : static_cast<int>(storedStop - kAutoStopMinutes.begin()));
    autoRow->Add(autoCaption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    autoRow->Add(autoStopChoice_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    box->Add(autoRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    auto* afterRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString afters;
    for (const auto& action : kAfterSave) {
        afters.Add(wxU8(i18n_.t("recorder_after_save_" + action)));
    }
    auto* afterCaption = new wxStaticText(parent, wxID_ANY, t("recorder_after_save_label"));
    afterSaveChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, afters);
    afterSaveChoice_->SetName(t("recorder_after_save_label"));
    const auto storedAfter = std::find(kAfterSave.begin(), kAfterSave.end(), settings_.text("recorder_after_save", "nothing"));
    afterSaveChoice_->SetSelection(storedAfter == kAfterSave.end() ? 0 : static_cast<int>(storedAfter - kAfterSave.begin()));
    afterRow->Add(afterCaption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    afterRow->Add(afterSaveChoice_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    box->Add(afterRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    // تنبيه مشكلات الصوت أثناء التسجيل، بطريقة لا يلتقطها المايكروفون
    auto* alertRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString alerts;
    for (const auto& mode : kAlertModes) {
        alerts.Add(wxU8(i18n_.t("recorder_alert_" + mode)));
    }
    auto* alertCaption = new wxStaticText(parent, wxID_ANY, t("recorder_alert_label"));
    alertChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, alerts);
    alertChoice_->SetName(t("recorder_alert_label"));
    alertChoice_->SetToolTip(t("recorder_alert_hint"));
    const auto storedAlert = std::find(kAlertModes.begin(), kAlertModes.end(), settings_.text("recorder_alert_mode", "speech"));
    alertChoice_->SetSelection(storedAlert == kAlertModes.end() ? 0 : static_cast<int>(storedAlert - kAlertModes.begin()));
    alertRow->Add(alertCaption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    alertRow->Add(alertChoice_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    box->Add(alertRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
    auto* alertDeviceRow = new wxBoxSizer(wxHORIZONTAL);
    alertDeviceLabel_ = new wxStaticText(parent, wxID_ANY, t("recorder_alert_device_label"));
    alertDevices_ = ump::alert_tone::outputDevices();
    wxArrayString outputs;
    for (const auto& name : alertDevices_) {
        outputs.Add(wxU8(name));
    }
    alertDeviceChoice_ = new wxChoice(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, outputs);
    alertDeviceChoice_->SetName(t("recorder_alert_device_label"));
    alertDeviceChoice_->SetToolTip(t("recorder_alert_hint"));
    const auto storedDevice = std::find(alertDevices_.begin(), alertDevices_.end(), settings_.text("recorder_alert_device", ""));
    if (storedDevice != alertDevices_.end()) {
        alertDeviceChoice_->SetSelection(static_cast<int>(storedDevice - alertDevices_.begin()));
    }
    alertDeviceRow->Add(alertDeviceLabel_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    alertDeviceRow->Add(alertDeviceChoice_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    box->Add(alertDeviceRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);

    exclusiveCheck_ = new wxCheckBox(parent, wxID_ANY, t("recorder_exclusive_label"));
    exclusiveCheck_->SetValue(settings_.flag("recorder_exclusive", true));
    box->Add(exclusiveCheck_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6);

    auto* bitrateRow = new wxBoxSizer(wxHORIZONTAL);
    bitrateChoice_ = new wxChoice(parent, wxID_ANY);
    labeled(bitrateRow, t("converter_custom_audio_bitrate_label"), bitrateChoice_, 0);
    box->Add(bitrateRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
    losslessNote_ = new wxStaticText(parent, wxID_ANY, t("converter_audio_bitrate_not_applicable"));
    losslessNote_->Wrap(500);
    box->Add(losslessNote_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6);
    refreshBitrates(settings_.number("recorder_default_audio_bitrate", 0));

    auto* outputRow = new wxBoxSizer(wxHORIZONTAL);
    outputRow->Add(new wxStaticText(parent, wxID_ANY, t("recorder_save_path")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    const wxString path = wxU8(ump::paths::pathToUtf8(outputPath_));
    outputLabel_ = new wxStaticText(parent, wxID_ANY, path, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_MIDDLE);
    outputLabel_->SetToolTip(path);
    outputLabel_->SetMinSize(wxSize(60, -1));
    outputLabel_->SetName(t("recorder_output_label"));
    outputRow->Add(outputLabel_, 1, wxALIGN_CENTER_VERTICAL);
    box->Add(outputRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
    main->Add(box, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
    main->AddSpacer(10);

    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    const wxFont buttonFont(10, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD);
    micCheckButton_ = new wxButton(panel, wxID_ANY, t("mic_check_button"), wxDefaultPosition, wxSize(150, 42));
    recordButton_ = new wxButton(panel, wxID_ANY, t("recorder_start_button"), wxDefaultPosition, wxSize(130, 42));
    pauseButton_ = new wxButton(panel, wxID_ANY, t("recorder_pause_button"), wxDefaultPosition, wxSize(110, 42));
    stopButton_ = new wxButton(panel, wxID_ANY, t("recorder_stop_button"), wxDefaultPosition, wxSize(130, 42));
    button_icons::setIcon(recordButton_, "record", false);
    button_icons::setIcon(pauseButton_, "pause", false);
    button_icons::setIcon(stopButton_, "stop", false);
    for (wxButton* button : {micCheckButton_, recordButton_, pauseButton_, stopButton_}) {
        button->SetFont(buttonFont);
    }
    pauseButton_->Disable();
    stopButton_->Disable();
    buttons->AddStretchSpacer(1);
    buttons->Add(micCheckButton_, 0, wxRIGHT, 8);
    buttons->Add(recordButton_, 0, wxRIGHT, 8);
    buttons->Add(pauseButton_, 0, wxRIGHT, 8);
    buttons->Add(stopButton_, 0);
    markButton_ = new wxButton(panel, wxID_ANY, t("recorder_mark_button"), wxDefaultPosition, wxSize(120, 42));
    markButton_->SetFont(buttonFont);
    markButton_->Hide();
    buttons->Add(markButton_, 0, wxLEFT, 8);
    buttons->AddStretchSpacer(1);
    main->Add(buttons, 0, wxEXPAND | wxBOTTOM, 12);
    panel->SetSizer(main);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizer(outer);

    // اسم منطوق وتلميح لكل عنصر
    const std::pair<wxWindow*, std::pair<const char*, const char*>> described[] = {
        {deviceChoice_, {"recorder_device_label", "recorder_device_hint"}},
        {rateChoice_, {"recorder_sample_rate_label", "recorder_sample_rate_hint"}},
        {channelsChoice_, {"recorder_channels_label", "recorder_channels_hint"}},
        {bitDepthChoice_, {"recorder_bit_depth_label", "recorder_bit_depth_hint"}},
        {formatChoice_, {"recorder_format_label", "recorder_format_hint"}},
        {bitrateChoice_, {"converter_custom_audio_bitrate_label", "recorder_bitrate_hint"}},
        {dualCheck_, {"recorder_dual_input", "recorder_dual_input_hint"}},
        {secondaryChoice_, {"recorder_secondary_device", "recorder_secondary_device_hint"}},
        {recordButton_, {"recorder_start_button", "recorder_start_button_hint"}},
        {pauseButton_, {"recorder_pause_button", "recorder_pause_button_hint"}},
        {stopButton_, {"recorder_stop_button", "recorder_stop_button_hint"}},
        {micCheckButton_, {"mic_check_button", "mic_check_button_hint"}},
        {micLevelSlider_, {"recorder_mic_level_label", "recorder_mic_level_hint"}},
    };
    for (const auto& [control, keys] : described) {
        control->SetName(t(keys.first));
        control->SetToolTip(t(keys.second));
    }

    deviceChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        refreshCapabilities();
        refreshMicLevel();
    });
    for (wxChoice* control : {rateChoice_, channelsChoice_, bitDepthChoice_}) {
        control->Bind(wxEVT_CHOICE, [this](wxCommandEvent& event) {
            rememberDeviceProfile();
            event.Skip();
        });
    }
    dualCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        const bool enabled = dualCheck_->IsChecked();
        secondaryChoice_->Enable(enabled);
        secondaryLabel_->Enable(enabled);
        if (!enabled) {
            return;
        }
        // الأشهر: صوتك مع صوت النظام، فيُختار مصدر صوت النظام إن وُجد
        const int primary = deviceChoice_->GetSelection();
        int chosen = -1;
        for (std::size_t i = 0; i < devices_.size() && chosen < 0; ++i) {
            if (static_cast<int>(i) != primary && ump::audio_devices::looksLikeSystemAudio(devices_[i].name)) {
                chosen = static_cast<int>(i);
            }
        }
        for (std::size_t i = 0; i < devices_.size() && chosen < 0; ++i) {
            if (static_cast<int>(i) != primary) {
                chosen = static_cast<int>(i);
            }
        }
        if (chosen >= 0) {
            secondaryChoice_->SetSelection(chosen);
        }
        secondaryChoice_->SetFocus();
        say(i18n_.format("recorder_dual_ready", {{"count", std::to_string(secondaryChoice_->GetCount())},
                                                 {"device", toU8(secondaryChoice_->GetStringSelection())}}));
    });
    formatChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { onFormatChange(); });
    enhanceChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("recorder_enhance_level", selectedEnhance());
        settings_.save();
    });
    gateChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("recorder_voice_gate", selectedGate());
        settings_.save();
        syncGatePause();
    });
    pauseChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setJsonValue("recorder_gate_pause", selectedPause());
        settings_.save();
    });
    alertChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("recorder_alert_mode", alertMode());
        settings_.save();
        syncAlertDevice();
    });
    alertDeviceChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        const int index = alertDeviceChoice_->GetSelection();
        if (index >= 0 && index < static_cast<int>(alertDevices_.size())) {
            settings_.setText("recorder_alert_device", alertDevices_[static_cast<std::size_t>(index)]);
            settings_.save();
            // تجربة النغمة على الجهاز المختار نفسه
            ump::alert_tone::play(alertDevices_[static_cast<std::size_t>(index)], ump::alert_tone::Kind::Loud);
        }
    });
    markButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { addMark(); });
    autoStopChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setNumber("recorder_auto_stop_minutes", autoStopMinutes());
        settings_.save();
    });
    afterSaveChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        const int index = std::max(0, afterSaveChoice_->GetSelection());
        settings_.setText("recorder_after_save", kAfterSave[static_cast<std::size_t>(index)]);
        settings_.save();
    });
    exclusiveCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        settings_.setFlag("recorder_exclusive", exclusiveCheck_->GetValue());
        settings_.save();
    });
    micLevelSlider_->Bind(wxEVT_SLIDER, [this](wxCommandEvent&) {
        const int level = micLevelSlider_->GetValue();
        if (!micLevel_ || !micLevel_->set(level)) {
            refreshMicLevel();
            return;
        }
        micLevelValue_->SetLabel(wxU8(i18n_.format("recorder_mic_level_value", {{"level", std::to_string(level)}})));
    });
    recordButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { startRecording(); });
    pauseButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { pauseResume(); });
    stopButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { performStop(); });
    micCheckButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { startMicCheck(); });

    refreshCapabilities();
    refreshMicLevel();
    syncAlertDevice();
    refreshShortcuts();
    Layout();
    Centre();
    deviceChoice_->SetFocus();
}

void RecorderFrame::populateDevices() {
    // قائمة بالأجهزة الحقيقية لا بمداخل النظام
    devices_ = ump::audio_devices::groupDevices();
    const std::string saved = settings_.text("recorder_default_device_name", "");
    const int defaultDevice = ump::audio_devices::defaultInputDevice();
    int selection = 0;
    wxArrayString names;
    for (std::size_t i = 0; i < devices_.size(); ++i) {
        names.Add(wxU8(devices_[i].name));
        if (!saved.empty() ? devices_[i].name == saved : devices_[i].index == defaultDevice) {
            selection = static_cast<int>(i);
        }
    }
    deviceChoice_->Set(names);
    secondaryChoice_->Set(names);
    if (!devices_.empty()) {
        deviceChoice_->SetSelection(selection);
        secondaryChoice_->SetSelection(devices_.size() > 1 ? 1 : 0);
    }
}

void RecorderFrame::refreshCapabilities() {
    // تفضيلات المستخدم لهذا الجهاز بالذات أولًا، وإلا المقترح من قدراته
    if (devices_.empty()) {
        channelsChoice_->Clear();
        rateChoice_->Clear();
        return;
    }
    const int selection = std::clamp(deviceChoice_->GetSelection(), 0, static_cast<int>(devices_.size()) - 1);
    const auto& device = devices_[static_cast<std::size_t>(selection)];
    rates_ = ump::audio_devices::supportedRates(device.index, 1, device.nativeRate);
    if (rates_.empty()) {
        rates_ = ump::audio_devices::supportedRates(device.index, 2, device.nativeRate);
    }
    if (rates_.empty()) {
        rates_ = {device.nativeRate ? device.nativeRate : 44100};
    }
    ump::audio_devices::Profile profile = ump::audio_devices::recommendedProfile(device, rates_);
    const auto profiles = settings_.jsonValue("recorder_device_profiles");
    if (profiles.is_object() && profiles.contains(device.name) && profiles[device.name].is_object()) {
        const auto& stored = profiles[device.name];
        if (stored.contains("sample_rate") && stored["sample_rate"].is_number()) {
            profile.sampleRate = stored["sample_rate"].get<int>();
        }
        if (stored.contains("channels") && stored["channels"].is_number()) {
            profile.channels = stored["channels"].get<int>();
        }
        if (stored.contains("bit_depth") && stored["bit_depth"].is_number()) {
            profile.bitDepth = stored["bit_depth"].get<int>();
        }
    }
    const int maxChannels = std::max(1, device.maxChannels);
    wxArrayString channels;
    channels.Add(wxU8(i18n_.t("recorder_channels_mono")));
    channels.Add(wxU8(i18n_.t("recorder_channels_stereo")));
    channelsChoice_->Set(channels);
    channelsChoice_->Enable(maxChannels >= 2);
    channelsChoice_->SetSelection(std::min(profile.channels, maxChannels) == 2 ? 1 : 0);
    wxArrayString rates;
    for (const int rate : rates_) {
        rates.Add(wxU8(i18n_.format("sample_rate_value", {{"rate", std::to_string(rate)}})));
    }
    rateChoice_->Set(rates);
    const auto rateIt = std::find(rates_.begin(), rates_.end(), profile.sampleRate);
    rateChoice_->SetSelection(rateIt == rates_.end() ? 0 : static_cast<int>(rateIt - rates_.begin()));
    const auto depthIt = std::find(kBitDepths.begin(), kBitDepths.end(), profile.bitDepth);
    if (profiles.is_object() && profiles.contains(device.name)) {
        bitDepthChoice_->SetSelection(depthIt == kBitDepths.end() ? 0 : static_cast<int>(depthIt - kBitDepths.begin()));
    }
    // الجهاز يقدر على أعلى من المختار: يُقال ذلك
    const int ceiling = *std::max_element(rates_.begin(), rates_.end());
    if (ceiling > selectedRate()) {
        rateNote_->SetLabel(wxU8(i18n_.format("recorder_rate_headroom_note", {{"rate", std::to_string(ceiling)}})));
        rateNote_->Wrap(520);
        rateNote_->Show();
    } else {
        rateNote_->Hide();
    }
    if (!announcedDevices_.count(device.name)) {
        announcedDevices_.insert(device.name);
        say(i18n_.format("recorder_device_configured", {{"device", device.name},
                                                        {"rate", toU8(rateChoice_->GetStringSelection())},
                                                        {"channels", toU8(channelsChoice_->GetStringSelection())}}));
    }
    Layout();
}

void RecorderFrame::refreshMicLevel() {
    micLevel_.reset();
    const int selection = deviceChoice_->GetSelection();
    if (selection >= 0 && selection < static_cast<int>(devices_.size())) {
        micLevel_ = ump::audio_devices::MicLevel::open(devices_[static_cast<std::size_t>(selection)].name);
    }
    const auto level = micLevel_ ? micLevel_->get() : std::nullopt;
    for (wxWindow* control : std::initializer_list<wxWindow*>{micLevelLabel_, micLevelSlider_, micLevelValue_}) {
        control->Enable(level.has_value());
    }
    std::string note;
    if (level) {
        micLevelSlider_->SetValue(*level);
        micLevelValue_->SetLabel(wxU8(i18n_.format("recorder_mic_level_value", {{"level", std::to_string(*level)}})));
        note = micLevel_->hardware() ? std::string() : i18n_.t("recorder_mic_level_software");
    } else {
        micLevelValue_->SetLabel(wxEmptyString);
        note = devices_.empty() ? std::string() : i18n_.t("recorder_mic_level_unavailable");
    }
    micLevelNote_->SetLabel(wxU8(note));
    micLevelNote_->Wrap(500);
    micLevelNote_->Show(!note.empty());
    Layout();
}

void RecorderFrame::rememberDeviceProfile() {
    const int selection = deviceChoice_->GetSelection();
    if (selection < 0 || selection >= static_cast<int>(devices_.size())) {
        return;
    }
    auto profiles = settings_.jsonValue("recorder_device_profiles");
    if (!profiles.is_object()) {
        profiles = nlohmann::ordered_json::object();
    }
    profiles[devices_[static_cast<std::size_t>(selection)].name] = {
        {"sample_rate", selectedRate()},
        {"channels", channelsChoice_->GetSelection() == 0 ? 1 : 2},
        {"bit_depth", selectedBitDepth()}};
    settings_.setJsonValue("recorder_device_profiles", profiles);
    settings_.save();
}

void RecorderFrame::onFormatChange() {
    const std::string extension = toU8(formatChoice_->GetStringSelection());
    if (outputIsDefault_) {
        outputPath_.replace_extension(ump::paths::pathFromUtf8(extension));
        const wxString path = wxU8(ump::paths::pathToUtf8(outputPath_));
        outputLabel_->SetLabel(path);
        outputLabel_->SetToolTip(path);
    }
    refreshBitrates(currentBitrate());
    Layout();
}

void RecorderFrame::refreshBitrates(long long preferred) {
    const std::string codec = ump::media_formats::audioCodecFor(toU8(formatChoice_->GetStringSelection()), false);
    const auto options = ump::media_formats::bitrateOptions(codec);
    bitrateChoice_->Show(!options.empty());
    losslessNote_->Show(options.empty());
    bitrateValues_.clear();
    if (options.empty()) {
        return;
    }
    wxArrayString labels;
    labels.Add(wxU8(i18n_.format("audio_bitrate_highest_choice", {{"value", std::to_string(options.back() / 1000)}})));
    bitrateValues_.push_back(0);
    for (const long long bps : options) {
        labels.Add(wxU8(i18n_.format("converter_bitrate_kbps_choice", {{"value", std::to_string(bps / 1000)}})));
        bitrateValues_.push_back(bps);
    }
    bitrateChoice_->Set(labels);
    int selection = 0;
    if (preferred > 0) {
        const long long closest = ump::media_formats::closestBitrate(options, preferred);
        for (std::size_t i = 0; i < bitrateValues_.size(); ++i) {
            if (bitrateValues_[i] == closest) {
                selection = static_cast<int>(i);
            }
        }
    }
    bitrateChoice_->SetSelection(selection);
}

long long RecorderFrame::currentBitrate() const {
    const int index = bitrateChoice_->GetSelection();
    if (!bitrateChoice_->IsShown() || index < 0 || index >= static_cast<int>(bitrateValues_.size())) {
        return settings_.number("recorder_default_audio_bitrate", 0);
    }
    return bitrateValues_[static_cast<std::size_t>(index)];
}

std::string RecorderFrame::selectedEnhance() const {
    const int index = enhanceChoice_->GetSelection();
    return index >= 0 ? kEnhanceLevels[static_cast<std::size_t>(index)] : "clean";
}

std::string RecorderFrame::selectedGate() const {
    const int index = gateChoice_->GetSelection();
    return index >= 0 ? kGateLevels[static_cast<std::size_t>(index)] : "off";
}

double RecorderFrame::selectedPause() const {
    const int index = pauseChoice_->GetSelection();
    return index >= 0 ? kPauseChoices[static_cast<std::size_t>(index)] : 1.0;
}

int RecorderFrame::selectedBitDepth() const {
    const int index = bitDepthChoice_->GetSelection();
    return index >= 0 ? kBitDepths[static_cast<std::size_t>(index)] : 16;
}

int RecorderFrame::selectedRate() const {
    const int index = rateChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(rates_.size()) ? rates_[static_cast<std::size_t>(index)] : 44100;
}

void RecorderFrame::syncGatePause() { pauseChoice_->Enable(selectedGate() != "off"); }

void RecorderFrame::setRecordingControls(bool recording) {
    recordButton_->Enable(!recording);
    pauseButton_->Enable(recording);
    stopButton_->Enable(recording);
    dualCheck_->Enable(!recording);
    deviceChoice_->Enable(!recording);
    secondaryChoice_->Enable(!recording && dualCheck_->IsChecked());
    for (wxWindow* control : std::initializer_list<wxWindow*>{rateChoice_, channelsChoice_, bitDepthChoice_, formatChoice_,
                                                              bitrateChoice_, enhanceChoice_, gateChoice_, pauseChoice_,
                                                              exclusiveCheck_, autoStopChoice_}) {
        control->Enable(!recording);
    }
    micCheckButton_->Enable(!recording);
    showRecordingScreen(recording);
    // التركيز على «إيقاف وحفظ» أثناء التسجيل، وعلى «بدء التسجيل» بعده
    wxButton* target = recording ? stopButton_ : recordButton_;
    target->SetFocus();
    SetDefaultItem(target);
    CallAfter([target] {
        if (target->IsEnabled()) {
            target->SetFocus();
        }
    });
    if (!recording) {
        syncAlertDevice();
        syncGatePause();
        const int selection = deviceChoice_->GetSelection();
        if (selection >= 0 && selection < static_cast<int>(devices_.size())) {
            channelsChoice_->Enable(devices_[static_cast<std::size_t>(selection)].maxChannels >= 2);
        }
    }
}

bool RecorderFrame::isRecording() const { return recorder_ && recorder_->recording() && !micChecking_; }

void RecorderFrame::stopAndSave() {
    if (isRecording()) {
        performStop();
    }
}

void RecorderFrame::stopForExit() {
    exiting_ = true;
    stopAndSave();
}

int RecorderFrame::autoStopMinutes() const {
    const int index = autoStopChoice_ ? autoStopChoice_->GetSelection() : 0;
    return kAutoStopMinutes[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(kAutoStopMinutes.size()) - 1))];
}

void RecorderFrame::checkAutoStop() {
    // مدة التسجيل الفعلية (بلا الإيقاف المؤقت)، وتنبيه قبل النهاية بدقيقة
    const int minutes = autoStopMinutes();
    if (minutes <= 0 || micChecking_ || !recorder_ || !recorder_->recording()) {
        return;
    }
    const double elapsed = recorder_->elapsedSeconds();
    const double limit = minutes * 60.0;
    if (!autoStopWarned_ && minutes > 1 && elapsed >= limit - 60) {
        autoStopWarned_ = true;
        say(i18n_.t("recorder_auto_stop_warning"));
    }
    if (elapsed >= limit) {
        autoStopReached_ = true;
        performStop();
    }
}

void RecorderFrame::discardRecording() {
    if (!recorder_ || !recorder_->recording()) {
        return;
    }
    uiTimer_.Stop();
    micCheckTimer_.Stop();
    recorder_->stop();
    std::error_code error;
    fs::remove(micChecking_ ? micCheckPath_ : tempPath_, error);
}

void RecorderFrame::toggleRecording() {
    if (micChecking_) {
        return;
    }
    if (recorder_->recording()) {
        performStop();
    } else {
        startRecording();
    }
}

void RecorderFrame::startRecording() {
    const wxString title = wxU8(i18n_.t("recorder_dialog_title"));
    if (devices_.empty()) {
        wxMessageBox(wxU8(i18n_.t("recorder_error_no_device")), title, wxICON_WARNING, this);
        return;
    }
    if (rates_.empty()) {
        wxMessageBox(wxU8(i18n_.t("recorder_error_no_valid_rate")), title, wxICON_WARNING, this);
        return;
    }
    clippingShown_ = false;
    clippingWarning_->Hide();
    const std::string extension = toU8(formatChoice_->GetStringSelection());
    std::error_code error;
    fs::create_directories(outputPath_.parent_path(), error);
    // ملف مؤقت بجانب الناتج: لا يظهر باسمه النهائي حتى يكتمل
    tempPath_ = outputPath_.parent_path() /
                (L".ump_rec_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount()) +
                 ump::paths::pathFromUtf8(extension).wstring());
    ump::recorder::Options options;
    options.device = devices_[static_cast<std::size_t>(deviceChoice_->GetSelection())].index;
    if (dualCheck_->IsChecked() && secondaryChoice_->GetSelection() >= 0) {
        options.secondaryDevice = devices_[static_cast<std::size_t>(secondaryChoice_->GetSelection())].index;
    }
    options.sampleRate = selectedRate();
    options.channels = channelsChoice_->GetSelection() == 0 ? 1 : 2;
    options.path = tempPath_;
    options.bitDepth = selectedBitDepth();
    options.extension = extension;
    options.audioBitrate = bitrateChoice_->IsShown() ? currentBitrate() : 0;
    options.enhance = selectedEnhance();
    options.exclusive = exclusiveCheck_->GetValue();
    options.voiceGate = selectedGate();
    options.gatePause = selectedPause();
    try {
        recorder_->keepSamples(false);
        recorder_->start(options);
    } catch (const std::exception& failure) {
        fs::remove(tempPath_, error);
        wxMessageBox(wxU8(failure.what()), title, wxICON_ERROR, this);
        return;
    }
    marks_.clear();
    autoStopWarned_ = false;
    autoStopReached_ = false;
    pauseButton_->SetLabel(wxU8(i18n_.t("recorder_pause_button")));
    button_icons::setIcon(pauseButton_, "pause", false);
    setRecordingControls(true);
    uiTimer_.Start(200);
    std::string started = i18n_.t("recorder_announce_started");
    if (recorder_->exclusiveRequested() && !recorder_->usedExclusive()) {
        started += ". " + i18n_.t("recorder_exclusive_fallback");
    }
    say(started);
}

void RecorderFrame::pauseResume() {
    if (recorder_->paused()) {
        recorder_->resume();
        pauseButton_->SetLabel(wxU8(i18n_.t("recorder_pause_button")));
        button_icons::setIcon(pauseButton_, "pause", false);
        say(i18n_.t("recorder_announce_resumed"));
    } else {
        recorder_->pause();
        pauseButton_->SetLabel(wxU8(i18n_.t("recorder_resume_button")));
        button_icons::setIcon(pauseButton_, "record", false);
        say(i18n_.t("recorder_announce_paused"));
    }
}

void RecorderFrame::performStop() {
    if (!stopButton_->IsEnabled() || !recorder_->recording()) {
        return;
    }
    stopButton_->Disable();
    pauseButton_->Disable();
    const double duration = recorder_->stop();
    uiTimer_.Stop();
    meter_->setLevel(0, 0);
    const std::string extension = toU8(formatChoice_->GetStringSelection());
    const wxString title = wxU8(i18n_.t("recorder_dialog_title"));
    std::error_code error;
    fs::path finalPath;
    if (recorder_->lastHadNoAudio()) {
        fs::remove(tempPath_, error);
        wxMessageBox(wxU8(i18n_.t("recorder_error_no_audio_captured")), title, wxICON_WARNING, this);
    } else {
        fs::path target = outputPath_;
        target.replace_extension(ump::paths::pathFromUtf8(extension));
        // المحاولة أكثر من مرة: برنامج الحماية قد يمسك الملف لحظة بعد إغلاقه
        for (int attempt = 0; attempt < 10; ++attempt) {
            if (MoveFileExW(tempPath_.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                finalPath = target;
                break;
            }
            Sleep(static_cast<DWORD>(std::min(2000, 300 * (attempt + 1))));
        }
        if (finalPath.empty()) {
            wxMessageBox(wxU8(i18n_.format("recorder_error_save_failed", {{"error", std::to_string(GetLastError())}})),
                         title, wxICON_ERROR, this);
            chime(settings_, true);
        }
    }
    setRecordingControls(false);
    elapsed_->SetLabel("00:00");
    if (finalPath.empty()) {
        return;
    }
    std::string message = i18n_.format("recorder_announce_saved", {{"duration", formatElapsed(duration)},
                                                                   {"path", ump::paths::pathToUtf8(finalPath)}});
    if (autoStopReached_) {
        message = i18n_.t("recorder_auto_stop_done") + " " + message;
        autoStopReached_ = false;
    }
    if (recorder_->hadClipping()) {
        message += " " + i18n_.format("recorder_announce_clipping",
                                      {{"spots", i18n_.countPhrase("count_spots", recorder_->clipEvents())}});
    }
    const double skipped = recorder_->skippedSilenceSeconds();
    if (skipped >= 1) {
        message += " " + i18n_.format("recorder_announce_gate_skipped", {{"duration", formatElapsed(skipped)}});
    }
    if (!marks_.empty()) {
        // علامات أثناء التسجيل تصير علامات الملف
        for (const double seconds : marks_) {
            settings_.addBookmark(ump::paths::pathToUtf8(finalPath), seconds);
        }
        settings_.save();
        message += " " + i18n_.format("recorder_announce_marks",
                                      {{"marks", i18n_.countPhrase("count_bookmarks", static_cast<long long>(marks_.size()))}});
    }
    marks_.clear();
    say(message);
    chime(settings_, false);
    // بعد الحفظ: تشغيله أو فتحه في المحرر، إلا عند الخروج من البرنامج
    const std::string saved = ump::paths::pathToUtf8(finalPath);
    const int after = afterSaveChoice_ ? afterSaveChoice_->GetSelection() : 0;
    if (!exiting_ && after > 0) {
        const OpenFile& action = kAfterSave[static_cast<std::size_t>(after)] == "play" ? playFile_ : editFile_;
        if (action) {
            CallAfter([action, saved] { action(saved); });
        }
    }
    // الملف التالي باسم جديد
    outputPath_ = defaultRecordingPath(outputPath_.parent_path(), extension, i18n_.t("recorder_file_prefix"));
    const wxString path = wxU8(ump::paths::pathToUtf8(outputPath_));
    outputLabel_->SetLabel(path);
    outputLabel_->SetToolTip(path);
}

void RecorderFrame::showRecordingScreen(bool recording) {
    // الإعدادات المعطّلة تختفي أثناء التسجيل، وتعود كما كانت بعده
    if (recording && hiddenRows_.empty()) {
        // كل نافذة بحالتها: بعضها مخفي أصلًا (معدل البت مع wav مثلًا)
        std::function<void(wxSizer*)> collect = [&](wxSizer* sizer) {
            for (wxSizerItem* item : sizer->GetChildren()) {
                if (item->GetSizer() == keepRow_) {
                    continue;
                }
                if (wxWindow* window = item->GetWindow()) {
                    hiddenRows_.emplace_back(window, window->IsShown());
                    window->Hide();
                } else if (wxSizer* inner = item->GetSizer()) {
                    collect(inner);
                }
            }
        };
        collect(settingsBox_);
        micCheckButton_->Hide();
        markButton_->Show();
        statusLine_->Show();
        lastClipEvents_ = 0;
        quietSince_ = -1;
        lastAlert_.clear();
    } else if (!recording && !hiddenRows_.empty()) {
        for (auto& [window, shown] : hiddenRows_) {
            window->Show(shown);
        }
        hiddenRows_.clear();
        micCheckButton_->Show();
        markButton_->Hide();
        statusLine_->Hide();
    }
    refreshStatus();
    refreshShortcuts();
    Layout();
}

void RecorderFrame::refreshStatus() {
    if (!statusLine_ || !statusLine_->IsShown()) {
        return;
    }
    std::vector<std::string> parts;
    const int device = deviceChoice_->GetSelection();
    if (device >= 0 && device < static_cast<int>(devices_.size())) {
        parts.push_back(devices_[static_cast<std::size_t>(device)].name);
    }
    parts.push_back(toU8(formatChoice_->GetStringSelection()));
    parts.push_back(toU8(channelsChoice_->GetStringSelection()));
    const int minutes = autoStopMinutes();
    if (minutes > 0 && recorder_) {
        const double left = std::max(0.0, minutes * 60.0 - recorder_->elapsedSeconds());
        parts.push_back(i18n_.format("recorder_status_auto_left", {{"time", formatElapsed(left)}}));
    }
    if (!marks_.empty()) {
        parts.push_back(i18n_.countPhrase("count_bookmarks", static_cast<long long>(marks_.size())));
    }
    std::string line;
    for (const auto& part : parts) {
        line += (line.empty() ? "" : "، ") + part;
    }
    if (toU8(statusLine_->GetLabel()) != line) {
        statusLine_->SetLabel(wxU8(line));
    }
}

void RecorderFrame::refreshShortcuts() {
    if (!shortcuts_) {
        return;
    }
    if (isRecording()) {
        shortcuts_->setLines({wxU8(i18n_.t("recorder_keys_recording_1")), wxU8(i18n_.t("recorder_keys_recording_2"))});
    } else {
        shortcuts_->setLines({wxU8(i18n_.t("recorder_keys_idle"))});
    }
}

std::string RecorderFrame::alertMode() const {
    const int index = alertChoice_ ? alertChoice_->GetSelection() : 0;
    return kAlertModes[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(kAlertModes.size()) - 1))];
}

void RecorderFrame::syncAlertDevice() {
    const bool tone = alertMode() == "tone" && !alertDevices_.empty();
    alertDeviceChoice_->Enable(tone && !isRecording());
    alertDeviceLabel_->Enable(tone);
}

void RecorderFrame::monitorLevel(double rms, double peak) {
    // يتابع الصوت الداخل: يقترب من التشوّه، أو تشوّه فعلًا، أو انقطع تمامًا
    if (!recorder_->recording() || micChecking_ || recorder_->paused()) {
        quietSince_ = -1;
        return;
    }
    const double now = wxGetLocalTimeMillis().ToDouble() / 1000.0;
    std::string kind;
    const int clips = recorder_->clipEvents();
    if (clips > lastClipEvents_) {
        lastClipEvents_ = clips;
        kind = "clipped";
    } else if (peak >= kNearClipPeak) {
        kind = "loud";
    }
    if (rms < kSilentRms) {
        if (quietSince_ < 0) {
            quietSince_ = now;
        } else if (now - quietSince_ >= kSilentSeconds && kind.empty()) {
            kind = "silent";
        }
    } else {
        quietSince_ = -1;
    }
    if (kind.empty()) {
        return;
    }
    // العلامة المرسومة دائمًا، والتنبيه للكفيف بفاصل حتى لا يتكرر
    if (kind == "clipped") {
        meter_->setWarning(wxU8(i18n_.t("recorder_visual_clipped")), wxColour(220, 40, 40));
    } else if (kind == "loud") {
        meter_->setWarning(wxU8(i18n_.t("recorder_visual_loud")), wxColour(230, 140, 20));
    } else {
        meter_->setWarning(wxU8(i18n_.t("recorder_visual_silent")), wxColour(90, 110, 200));
    }
    const double gap = kind == "silent" ? 20.0 : 6.0;
    const auto last = lastAlert_.find(kind);
    if (last != lastAlert_.end() && now - last->second < gap) {
        return;
    }
    lastAlert_[kind] = now;
    alertProblem(kind);
}

void RecorderFrame::alertProblem(const std::string& kind) {
    const std::string mode = alertMode();
    const std::string message = i18n_.t("recorder_warn_" + kind);
    if (mode == "speech") {
        say(message);
    } else if (mode == "braille") {
        if (braille_) {
            braille_(message);
        }
    } else if (mode == "tone") {
        const int index = alertDeviceChoice_->GetSelection();
        if (index >= 0 && index < static_cast<int>(alertDevices_.size())) {
            using ump::alert_tone::Kind;
            ump::alert_tone::play(alertDevices_[static_cast<std::size_t>(index)],
                                  kind == "clipped" ? Kind::Clipped : (kind == "loud" ? Kind::Loud : Kind::Silent));
        }
    }
}

void RecorderFrame::addMark() {
    if (!recorder_->recording()) {
        say(i18n_.t("recorder_mark_not_recording"));
        return;
    }
    const double seconds = recorder_->elapsedSeconds();
    marks_.push_back(seconds);
    say(i18n_.format("recorder_mark_added", {{"time", formatElapsed(seconds)}}));
}

void RecorderFrame::announceLevel() {
    // عند الطلب لا تلقائيًا: نطق قارئ الشاشة قد يُسجَّل في الملف
    if (!recorder_->recording()) {
        say(i18n_.t("recorder_level_not_recording"));
        return;
    }
    const double rms = lastRms_;
    const double peak = lastPeak_;
    say(i18n_.format(peak >= 0.98 ? "recorder_level_clipping" : "recorder_level_report",
                     {{"level", std::to_string(static_cast<int>(std::lround(rms * 100)))},
                      {"peak", std::to_string(static_cast<int>(std::lround(peak * 100)))}}));
}

void RecorderFrame::startMicCheck() {
    if (recorder_->recording() || devices_.empty()) {
        if (devices_.empty()) {
            wxMessageBox(wxU8(i18n_.t("recorder_error_no_device")), wxU8(i18n_.t("recorder_dialog_title")),
                         wxICON_WARNING, this);
        }
        return;
    }
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    micCheckPath_ = fs::path(temp) / L"omnya_mic_check.wav";
    micCheckRate_ = selectedRate();
    micCheckChannels_ = channelsChoice_->GetSelection() == 0 ? 1 : 2;
    micCheckDepth_ = selectedBitDepth();
    ump::recorder::Options options;
    options.device = devices_[static_cast<std::size_t>(deviceChoice_->GetSelection())].index;
    options.sampleRate = micCheckRate_;
    options.channels = micCheckChannels_;
    options.path = micCheckPath_;
    options.bitDepth = micCheckDepth_;
    try {
        recorder_->keepSamples(true);
        recorder_->start(options);
    } catch (const std::exception& failure) {
        wxMessageBox(wxU8(failure.what()), wxU8(i18n_.t("recorder_dialog_title")), wxICON_ERROR, this);
        return;
    }
    micChecking_ = true;
    micCheckRemaining_ = kMicCheckSeconds;
    micCheckButton_->Disable();
    recordButton_->Disable();
    elapsed_->SetLabel(std::to_string(micCheckRemaining_));
    say(i18n_.format("mic_check_running", {{"seconds", std::to_string(micCheckRemaining_)}}));
    micCheckTimer_.Start(1000);
}

void RecorderFrame::finishMicCheck() {
    micCheckTimer_.Stop();
    recorder_->stop();
    micChecking_ = false;
    elapsed_->SetLabel("00:00");
    meter_->setLevel(0, 0);
    micCheckButton_->Enable();
    recordButton_->Enable();
    const auto verdict = ump::dsp::analyseMic(recorder_->keptSamples(), recorder_->clipEvents());
    recorder_->keepSamples(false);
    std::error_code error;
    fs::remove(micCheckPath_, error);
    const char* key = verdict.code == "ok"         ? "mic_check_result_ok"
                      : verdict.code == "clipping" ? "mic_check_result_clipping"
                      : verdict.code == "too_low"  ? "mic_check_result_low"
                                                   : "mic_check_result_silent";
    const int peak = static_cast<int>(std::lround(verdict.peak * 100));
    const int rms = static_cast<int>(std::lround(verdict.rms * 100));
    const std::string message = i18n_.format(key, {{"peak", std::to_string(peak)},
                                                    {"level", std::to_string(rms)},
                                                    {"spots", i18n_.countPhrase("count_spots", verdict.clipEvents)}});
    char details[512] = {};
    std::snprintf(details, sizeof(details),
                  "Omnya %s | mic=%s | %dHz/%dch/%dbit | peak=%d%% rms=%d%% | clip_events=%d clip=%.3f%% | verdict=%s",
                  UMP_VERSION, toU8(deviceChoice_->GetStringSelection()).c_str(), micCheckRate_, micCheckChannels_,
                  micCheckDepth_, peak, rms, verdict.clipEvents, verdict.clipPercent, verdict.code.c_str());
    say(message);
    showMicCheckResult(message, details);
}

void RecorderFrame::showMicCheckResult(const std::string& message, const std::string& details) {
    // في خانة نص يقرؤها المستخدم بمهل وينسخ السطر التقني
    wxDialog dialog(this, wxID_ANY, wxU8(i18n_.t("mic_check_title")), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto* panel = new wxPanel(&dialog);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    auto* verdictField = new wxTextCtrl(panel, wxID_ANY, wxU8(message), wxDefaultPosition, wxSize(520, 110),
                                        wxTE_MULTILINE | wxTE_READONLY | wxTE_WORDWRAP);
    verdictField->SetName(wxU8(i18n_.t("mic_check_title")));
    sizer->Add(verdictField, 0, wxEXPAND | wxALL, 12);
    sizer->Add(new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("mic_check_details_label"))), 0, wxLEFT | wxRIGHT, 12);
    auto* detailsField = new wxTextCtrl(panel, wxID_ANY, wxU8(details), wxDefaultPosition, wxSize(520, -1), wxTE_READONLY);
    detailsField->SetName(wxU8(i18n_.t("mic_check_details_label")));
    sizer->Add(detailsField, 0, wxEXPAND | wxALL, 12);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    auto* copy = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("mic_check_copy_button")));
    copy->Bind(wxEVT_BUTTON, [this, details](wxCommandEvent&) {
        if (wxTheClipboard->Open()) {
            wxTheClipboard->SetData(new wxTextDataObject(wxU8(details)));
            wxTheClipboard->Close();
            say(i18n_.t("mic_check_copied"));
        }
    });
    row->Add(copy, 0, wxRIGHT, 8);
    row->Add(new wxButton(panel, wxID_CANCEL, wxU8(i18n_.t("options_cancel_button"))), 0);
    sizer->Add(row, 0, wxALIGN_RIGHT | wxALL, 12);
    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    dialog.SetSizerAndFit(outer);
    dialog.SetEscapeId(wxID_CANCEL);
    verdictField->SetFocus();
    dialog.ShowModal();
}

void RecorderFrame::onClose(wxCloseEvent& event) {
    if (quickMode_ && isRecording() && event.CanVeto()) {
        // التسجيل السريع يستمر في الخلفية (_on_quick_record_dialog_closed)
        event.Veto();
        Hide();
        say(i18n_.t("recorder_announce_hidden"));
        return;
    }
    micCheckTimer_.Stop();
    uiTimer_.Stop();
    if (recorder_->recording()) {
        recorder_->stop();
        if (!micChecking_ && !recorder_->lastHadNoAudio()) {
            // الإغلاق أثناء التسجيل يحفظه كما هو
            fs::path target = outputPath_;
            target.replace_extension(ump::paths::pathFromUtf8(toU8(formatChoice_->GetStringSelection())));
            MoveFileExW(tempPath_.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
        } else {
            std::error_code error;
            fs::remove(micChecking_ ? micCheckPath_ : tempPath_, error);
        }
    }
    micLevel_.reset();
    *alive_ = false;
    Destroy();
}
