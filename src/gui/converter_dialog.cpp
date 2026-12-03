#include "gui/converter_dialog.h"

#include <windows.h>
#include <mmsystem.h>
#include <wx/dirdlg.h>
#include <wx/gauge.h>
#include <wx/radiobox.h>
#include <wx/scrolwin.h>
#include <wx/statline.h>

#include <algorithm>
#include <cstdio>
#include <thread>

#include "gui/button_icons.h"
#include "app/output_folders.h"
#include "core/arabic_text.h"
#include "app/paths.h"
#include "app/settings.h"
#include "core/media_formats.h"
#include "gui/dialogs.h"
#include "gui/value_choice.h"

namespace {

namespace fs = std::filesystem;

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

const std::vector<int> kSampleRates = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 96000};

std::string fileSizeText(const ump::I18n& i18n, unsigned long long bytes) {
    if (!bytes) {
        return {};
    }
    const char* units[] = {"converter_file_info_unit_bytes", "converter_file_info_unit_kb",
                           "converter_file_info_unit_mb", "converter_file_info_unit_gb"};
    double size = static_cast<double>(bytes);
    for (int index = 0; index < 4; ++index) {
        if (size < 1024.0 || index == 3) {
            char text[32] = {};
            std::snprintf(text, sizeof(text), index == 0 ? "%.0f" : "%.1f", size);
            return std::string(text) + " " + i18n.t(units[index]);
        }
        size /= 1024.0;
    }
    return {};
}

std::string bitRateText(const ump::I18n& i18n, long long bits) {
    return bits > 0 ? i18n.format("converter_file_info_kbps_value", {{"value", std::to_string(bits / 1000)}})
                    : std::string();
}

void showRow(wxSizer* row, bool show) {
    if (row) {
        row->ShowItems(show);
    }
}

const std::vector<std::string> kSaveLocations = {"default", "source", "custom", "ask"};

}  // namespace

ConverterFrame::ConverterFrame(const ump::I18n& i18n, ump::Settings& settings, Announce announce,
                               const std::vector<std::string>& files)
    : wxFrame(nullptr, wxID_ANY, wxU8(i18n.t("converter_dialog_title")), wxDefaultPosition, wxSize(600, 760)),
      i18n_(i18n),
      settings_(settings),
      announce_(std::move(announce)),
      inputPaths_(files) {
    outputFolder_ = ump::outputFolder(settings_, "converter_output_folder", "converted");
    buildUi();
    Bind(wxEVT_CLOSE_WINDOW, &ConverterFrame::onClose, this);
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& event) {
        if (event.GetKeyCode() == WXK_ESCAPE) {
            Close();
            return;
        }
        event.Skip();
    });
}

ConverterFrame::~ConverterFrame() { *alive_ = false; }

std::string ConverterFrame::saveLocation() const {
    const int index = saveLocation_ ? saveLocation_->GetSelection() : 0;
    return kSaveLocations[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(kSaveLocations.size()) - 1))];
}

void ConverterFrame::refreshSaveLocation() {
    const std::string location = saveLocation();
    saveBrowse_->Enable(location == "custom");
    std::string shown;
    if (location == "default") {
        shown = ump::paths::pathToUtf8(outputFolder_);
    } else if (location == "custom") {
        shown = settings_.text("converter_save_folder", "");
        if (shown.empty()) {
            shown = i18n_.t("converter_output_folder_none");
        }
    } else if (location == "source") {
        shown = i18n_.t("editor_save_source");
    } else {
        shown = i18n_.t("editor_save_ask");
    }
    outputLabel_->SetLabel(wxU8(shown));
    outputLabel_->SetToolTip(wxU8(shown));
}

void ConverterFrame::say(const std::string& text) {
    if (announce_) {
        announce_(text);
    }
}

void ConverterFrame::buildUi() {
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* outerPanel = new wxPanel(this);
    scroller_ = new wxScrolledWindow(outerPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    scroller_->SetScrollRate(0, 20);
    wxWindow* panel = scroller_;
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const auto row = [&](const wxString& label, wxWindow* control, wxBoxSizer*& target) {
        target = new wxBoxSizer(wxHORIZONTAL);
        target->Add(new wxStaticText(panel, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
        target->Add(control, 0, wxALIGN_CENTER_VERTICAL);
        control->SetName(label);
        sizer->Add(target, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    };

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("converter_files_label")), 0, wxLEFT | wxRIGHT | wxTOP, 12);
    filesList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(-1, 110), 0, nullptr, wxLB_EXTENDED);
    filesList_->SetName(t("converter_files_label"));
    sizer->Add(filesList_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    auto* fileButtons = new wxBoxSizer(wxHORIZONTAL);
    auto* addButton = new wxButton(panel, wxID_ANY, t("converter_add_files_button"));
    auto* removeButton = new wxButton(panel, wxID_ANY, t("converter_remove_files_button"));
    auto* clearButton = new wxButton(panel, wxID_ANY, t("converter_clear_files_button"));
    button_icons::decorate({{addButton, "add"}, {removeButton, "remove"}, {clearButton, "clear"}});
    fileButtons->Add(addButton, 0, wxRIGHT, 8);
    fileButtons->Add(removeButton, 0, wxRIGHT, 8);
    fileButtons->Add(clearButton, 0);
    sizer->Add(fileButtons, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    fileInfo_ = new wxStaticText(panel, wxID_ANY, t("converter_file_info_none"));
    fileInfo_->SetName(t("converter_file_info_section_label"));
    sizer->Add(fileInfo_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    sizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxALL, 10);

    wxArrayString types;
    types.Add(t("converter_media_type_audio"));
    types.Add(t("converter_media_type_video"));
    mediaType_ = new wxRadioBox(panel, wxID_ANY, t("converter_media_type_label"), wxDefaultPosition, wxDefaultSize,
                                types);
    mediaType_->SetName(t("converter_media_type_label"));
    mediaType_->SetSelection(settings_.flag("converter_default_is_video", false) ? 1 : 0);
    sizer->Add(mediaType_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    formatChoice_ = new wxChoice(panel, wxID_ANY);
    wxBoxSizer* formatRow = nullptr;
    row(t("converter_target_format_label"), formatChoice_, formatRow);
    sizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxALL, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("converter_advanced_audio_section_label")), 0,
               wxLEFT | wxRIGHT | wxTOP, 12);
    noAudioNote_ = new wxStaticText(panel, wxID_ANY, t("converter_no_audio_track_note"));
    sizer->Add(noAudioNote_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    audioBitrateChoice_ = new wxChoice(panel, wxID_ANY);
    row(t("converter_custom_audio_bitrate_label"), audioBitrateChoice_, audioBitrateRow_);
    losslessNote_ = new wxStaticText(panel, wxID_ANY, t("converter_audio_bitrate_not_applicable"));
    audioBitrateRow_->Add(losslessNote_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 4);
    sampleRateChoice_ = new wxChoice(panel, wxID_ANY);
    row(t("converter_sample_rate_label"), sampleRateChoice_, sampleRateRow_);
    wxArrayString channels;
    channels.Add(t("converter_channels_source"));
    channels.Add(t("converter_channels_mono"));
    channels.Add(t("converter_channels_stereo"));
    channelsChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, channels);
    channelsChoice_->SetSelection(0);
    row(t("converter_channels_label"), channelsChoice_, channelsRow_);
    sizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxALL, 10);

    videoSectionLabel_ = new wxStaticText(panel, wxID_ANY, t("converter_advanced_video_section_label"));
    sizer->Add(videoSectionLabel_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    qualityModeLabel_ = new wxStaticText(panel, wxID_ANY, t("converter_video_quality_mode_label"));
    sizer->Add(qualityModeLabel_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    qualityModeRow_ = new wxBoxSizer(wxHORIZONTAL);
    // «كالأصل» أولًا وهو الافتراضي: يُنسخ الفيديو كما هو إن أمكن
    qualitySource_ = new wxRadioButton(panel, wxID_ANY, t("converter_video_quality_mode_source"), wxDefaultPosition,
                                       wxDefaultSize, wxRB_GROUP);
    qualitySource_->SetValue(true);
    qualityBitrate_ = new wxRadioButton(panel, wxID_ANY, t("converter_video_quality_mode_bitrate"));
    qualityCrf_ = new wxRadioButton(panel, wxID_ANY, t("converter_video_quality_mode_crf"));
    qualityModeRow_->Add(qualitySource_, 0, wxRIGHT, 16);
    qualityModeRow_->Add(qualityBitrate_, 0, wxRIGHT, 16);
    qualityModeRow_->Add(qualityCrf_, 0);
    sizer->Add(qualityModeRow_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    videoBitrate_ = new ValueChoice(panel, {500, 750, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 6000, 8000, 10000, 12000,
                                           15000, 20000},
                                    static_cast<double>(settings_.number("converter_default_video_bitrate", 4000)));
    row(t("converter_custom_video_bitrate_label"), videoBitrate_, videoBitrateRow_);
    std::vector<double> crfValues;
    for (int value = 0; value < 52; ++value) {
        crfValues.push_back(value);
    }
    crf_ = new ValueChoice(panel, crfValues, 23);
    row(t("converter_crf_label"), crf_, crfRow_);
    wxArrayString resolutions;
    resolutions.Add(t("converter_resolution_source"));
    resolutions.Add(t("converter_resolution_custom"));
    resolutionChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, resolutions);
    resolutionChoice_->SetSelection(0);
    row(t("converter_resolution_label"), resolutionChoice_, resolutionRow_);
    resolutionCustomRow_ = new wxBoxSizer(wxHORIZONTAL);
    width_ = new ValueChoice(panel, {320, 426, 480, 640, 720, 854, 960, 1024, 1280, 1366, 1440, 1600, 1920, 2048, 2560,
                                     3840, 4096, 7680},
                             1280);
    height_ = new ValueChoice(panel, {180, 240, 270, 360, 480, 540, 576, 600, 720, 768, 900, 1080, 1200, 1440, 1600,
                                      2160, 4320},
                              720);
    width_->SetName(t("converter_width_label"));
    height_->SetName(t("converter_height_label"));
    resolutionCustomRow_->Add(new wxStaticText(panel, wxID_ANY, t("converter_width_label")), 0,
                              wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    resolutionCustomRow_->Add(width_, 0, wxRIGHT, 16);
    resolutionCustomRow_->Add(new wxStaticText(panel, wxID_ANY, t("converter_height_label")), 0,
                              wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    resolutionCustomRow_->Add(height_, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(resolutionCustomRow_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    wxArrayString rates;
    rates.Add(t("converter_frame_rate_source"));
    rates.Add(t("converter_frame_rate_custom"));
    frameRateChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, rates);
    frameRateChoice_->SetSelection(0);
    row(t("converter_frame_rate_label"), frameRateChoice_, frameRateRow_);
    frameRate_ = new ValueChoice(panel, {10, 12, 15, 20, 23.976, 24, 25, 29.97, 30, 48, 50, 59.94, 60, 90, 100, 120, 144,
                                         240},
                                 30);
    row(t("converter_frame_rate_value_label"), frameRate_, frameRateCustomRow_);
    sizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxALL, 10);

    // مكان الحفظ، وزر اختيار المجلد لـ «مجلد أختاره»
    auto* saveRow = new wxBoxSizer(wxHORIZONTAL);
    auto* saveCaption = new wxStaticText(panel, wxID_ANY, t("editor_save_location_label"));
    wxArrayString locations;
    for (const auto& location : kSaveLocations) {
        locations.Add(wxU8(i18n_.t(location == "default" ? std::string("converter_save_default") : "editor_save_" + location)));
    }
    saveLocation_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, locations);
    saveLocation_->SetName(t("editor_save_location_label"));
    const auto saved = std::find(kSaveLocations.begin(), kSaveLocations.end(),
                                 settings_.text("converter_save_location", "default"));
    saveLocation_->SetSelection(saved == kSaveLocations.end() ? 0 : static_cast<int>(saved - kSaveLocations.begin()));
    saveBrowse_ = new wxButton(panel, wxID_ANY, t("editor_save_browse"));
    saveRow->Add(saveCaption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    saveRow->Add(saveLocation_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    saveRow->Add(saveBrowse_, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(saveRow, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    saveLocation_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("converter_save_location", saveLocation());
        settings_.save();
        refreshSaveLocation();
    });
    saveBrowse_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxDirDialog dialog(this, wxU8(i18n_.t("editor_save_ask_title")), wxU8(settings_.text("converter_save_folder", "")),
                           wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
        const std::string folder = dialog.GetPath().utf8_string();
        settings_.setText("converter_save_folder", folder);
        settings_.save();
        refreshSaveLocation();
        say(i18n_.format("editor_save_folder_set", {{"folder", folder}}));
    });
    // المجلد المختار نصًا: المسار الطويل يُختصر من الوسط، ويظهر كاملًا في التلميح
    outputLabel_ = new wxStaticText(panel, wxID_ANY, wxString(), wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_MIDDLE);
    outputLabel_->SetMinSize(wxSize(60, -1));
    outputLabel_->SetName(t("converter_output_folder_label"));
    sizer->Add(outputLabel_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    refreshSaveLocation();
    sizer->Add(new wxStaticLine(panel), 0, wxEXPAND | wxALL, 10);
    progressLabel_ = new wxStaticText(panel, wxID_ANY, t("converter_progress_idle"));
    progressLabel_->SetName(t("converter_progress_idle"));
    sizer->Add(progressLabel_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    progressGauge_ = new wxGauge(panel, wxID_ANY, 100);
    progressGauge_->SetName(t("converter_progress_idle"));
    sizer->Add(progressGauge_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    sizer->AddSpacer(10);
    panel->SetSizer(sizer);

    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    convertButton_ = new wxButton(outerPanel, wxID_ANY, t("converter_start_button"));
    convertButton_->SetDefault();
    cancelButton_ = new wxButton(outerPanel, wxID_ANY, t("converter_cancel_button"));
    cancelButton_->Disable();
    auto* closeButton = new wxButton(outerPanel, wxID_CLOSE, t("converter_close_button"));
    button_icons::decorate({{convertButton_, "play"}, {cancelButton_, "stop"}, {closeButton, "clear"}});
    buttons->Add(convertButton_, 0, wxRIGHT, 8);
    buttons->Add(cancelButton_, 0, wxRIGHT, 8);
    buttons->Add(closeButton, 0);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(scroller_, 1, wxEXPAND);
    outer->Add(buttons, 0, wxALIGN_RIGHT | wxALL, 12);
    outerPanel->SetSizer(outer);
    auto* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(outerPanel, 1, wxEXPAND);
    SetSizer(frameSizer);

    addButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxFileDialog dialog(this, wxU8(i18n_.t("converter_add_files_button")), wxEmptyString, wxEmptyString,
                            wxU8(i18n_.t("dialog_open_wildcard")), wxFD_OPEN | wxFD_MULTIPLE | wxFD_FILE_MUST_EXIST);
        dialog.SetFilterIndex(1);
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
        wxArrayString chosen;
        dialog.GetPaths(chosen);
        std::vector<std::string> paths;
        for (const auto& path : chosen) {
            paths.push_back(toU8(path));
        }
        addFiles(paths);
    });
    removeButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxArrayInt selected;
        filesList_->GetSelections(selected);
        if (selected.empty()) {
            return;
        }
        std::vector<int> indexes(selected.begin(), selected.end());
        std::sort(indexes.rbegin(), indexes.rend());
        for (const int index : indexes) {
            inputPaths_.erase(inputPaths_.begin() + index);
            filesList_->Delete(static_cast<unsigned>(index));
        }
        refreshFileInfo();
        say(i18n_.t("converter_announce_files_removed"));
    });
    clearButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        inputPaths_.clear();
        filesList_->Clear();
        refreshFileInfo();
        say(i18n_.t("converter_announce_files_removed"));
    });
    filesList_->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { refreshFileInfo(); });
    mediaType_->Bind(wxEVT_RADIOBOX, [this](wxCommandEvent&) {
        refreshFormatChoices(false);
        refreshVideoSection();
        refreshAudioSection();
        refreshQualityModeAvailability();
    });
    formatChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        refreshAudioSection();
        refreshQualityModeAvailability();
    });
    for (wxRadioButton* button : {qualitySource_, qualityBitrate_, qualityCrf_}) {
        button->Bind(wxEVT_RADIOBUTTON, [this](wxCommandEvent&) { refreshQualityModeVisibility(); });
    }
    resolutionChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { refreshCustomRows(); });
    frameRateChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { refreshCustomRows(); });
    convertButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { startConversion(); });
    cancelButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (converter_) {
            converter_->cancel();
        }
        cancelButton_->Disable();
    });
    closeButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Close(); });

    refreshFormatChoices(true);
    refreshVideoSection();
    refreshAudioSection();
    refreshQualityModeAvailability();
    refreshCustomRows();
    for (const auto& path : inputPaths_) {
        filesList_->Append(wxU8(ump::paths::pathToUtf8(ump::paths::pathFromUtf8(path).filename())));
    }
    if (!inputPaths_.empty()) {
        filesList_->SetSelection(0);
    }
    refreshFileInfo();
    filesList_->SetFocus();
}

void ConverterFrame::addFiles(const std::vector<std::string>& files) {
    int added = 0;
    const int firstNew = static_cast<int>(inputPaths_.size());
    for (const auto& path : files) {
        if (std::find(inputPaths_.begin(), inputPaths_.end(), path) == inputPaths_.end()) {
            inputPaths_.push_back(path);
            filesList_->Append(wxU8(ump::paths::pathToUtf8(ump::paths::pathFromUtf8(path).filename())));
            ++added;
        }
    }
    wxArrayInt selected;
    if (added && filesList_->GetSelections(selected) == 0) {
        filesList_->SetSelection(firstNew);
    }
    refreshFileInfo();
    if (added) {
        say(i18n_.format("converter_announce_files_added", {{"files", i18n_.countPhrase("count_files", added)}}));
    }
    Raise();
}

void ConverterFrame::refreshFileInfo() {
    wxArrayInt selected;
    filesList_->GetSelections(selected);
    std::string path;
    if (!selected.empty()) {
        path = inputPaths_[static_cast<std::size_t>(selected[0])];
    } else if (!inputPaths_.empty()) {
        path = inputPaths_.front();
    } else {
        ++infoRequest_;
        fileInfo_->SetLabel(wxU8(i18n_.t("converter_file_info_none")));
        scroller_->Layout();
        return;
    }
    // القراءة في خيط: ملف على الشبكة أو قرص بطيء لا يجمّد النافذة
    const unsigned request = ++infoRequest_;
    const auto alive = alive_;
    const ump::I18n& i18n = i18n_;
    std::thread([this, alive, request, path, &i18n] {
        ump::converter::MediaInfo info;
        std::string failure;
        try {
            info = ump::converter::probe(ump::paths::pathFromUtf8(path), i18n);
        } catch (const std::exception& error) {
            failure = error.what();
        }
        if (!wxTheApp) {
            return;
        }
        wxTheApp->CallAfter([this, alive, request, info, failure] {
            if (!*alive || request != infoRequest_) {
                return;
            }
            if (!failure.empty()) {
                fileInfo_->SetLabel(wxU8(i18n_.format("converter_file_info_error", {{"error", failure}})));
                scroller_->Layout();
                return;
            }
            showFileInfo(info);
        });
    }).detach();
}

void ConverterFrame::showFileInfo(const ump::converter::MediaInfo& info) {
    const std::string na = i18n_.t("converter_file_info_not_available");
    const auto orNa = [&](const std::string& value) { return value.empty() ? na : value; };
    std::vector<std::string> lines{i18n_.format(
        "converter_file_info_general_line",
        {{"container", orNa(info.container)},
         {"duration", info.duration > 0 ? formatClock(info.duration) : na},
         {"size", orNa(fileSizeText(i18n_, info.fileSize))}})};
    if (info.hasVideo) {
        char rate[32] = {};
        std::snprintf(rate, sizeof(rate), "%.2f", info.frameRate);
        lines.push_back(i18n_.format(
            "converter_file_info_video_line",
            {{"codec", orNa(info.videoCodec)},
             {"resolution", info.width && info.height ? std::to_string(info.width) + "x" + std::to_string(info.height) : na},
             {"frame_rate", info.frameRate > 0 ? rate : na},
             {"bit_rate", orNa(bitRateText(i18n_, info.videoBitrate))}}));
    }
    if (info.hasAudio) {
        std::string bitrate = bitRateText(i18n_, info.audioBitrate);
        if (bitrate.empty()) {
            bitrate = bitRateText(i18n_, info.overallBitrate);
        }
        lines.push_back(i18n_.format(
            "converter_file_info_audio_line",
            {{"codec", orNa(info.audioCodec)},
             {"sample_rate", info.sampleRate ? i18n_.format("sample_rate_value", {{"rate", std::to_string(info.sampleRate)}}) : na},
             {"channels", info.channels ? std::to_string(info.channels) : na},
             {"bit_rate", orNa(bitrate)}}));
    }
    std::string text;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        text += (i ? "\n" : "") + lines[i];
    }
    fileInfo_->SetLabel(wxU8(text));
    scroller_->Layout();
    scroller_->FitInside();
}

bool ConverterFrame::videoMode() const { return mediaType_->GetSelection() == 1; }

std::string ConverterFrame::targetExtension() const { return toU8(formatChoice_->GetStringSelection()); }

std::string ConverterFrame::currentVideoCodec() const {
    if (!videoMode()) {
        return {};
    }
    const auto* format = ump::media_formats::videoFormat(targetExtension());
    return format ? format->videoCodec : std::string();
}

void ConverterFrame::refreshFormatChoices(bool preferDefault) {
    formatChoice_->Clear();
    const auto list = ump::media_formats::extensions(videoMode());
    for (const auto& extension : list) {
        formatChoice_->Append(wxU8(extension));
    }
    int selection = 0;
    if (preferDefault) {
        const int found = formatChoice_->FindString(wxU8(settings_.text("converter_default_format", ".mp3")));
        if (found != wxNOT_FOUND) {
            selection = found;
        }
    }
    if (!list.empty()) {
        formatChoice_->SetSelection(selection);
    }
}

void ConverterFrame::refreshAudioSection() {
    const std::string extension = targetExtension();
    const bool video = videoMode();
    const bool hasAudio = !video || (!extension.empty() && ump::media_formats::targetSupportsAudio(extension, true));
    noAudioNote_->Show(video && !hasAudio);
    showRow(audioBitrateRow_, hasAudio);
    showRow(sampleRateRow_, hasAudio);
    showRow(channelsRow_, hasAudio);
    if (hasAudio) {
        refreshAudioBitrates();
        refreshSampleRates();
    }
    scroller_->Layout();
    scroller_->FitInside();
}

long long ConverterFrame::currentAudioBitrate() const {
    if (!audioBitrateChoice_->IsShown()) {
        return 0;
    }
    const int index = audioBitrateChoice_->GetSelection();
    if (index < 0 || index >= static_cast<int>(bitrateValues_.size())) {
        return settings_.number("converter_default_audio_bitrate", 0) * 1000;
    }
    return bitrateValues_[static_cast<std::size_t>(index)];
}

void ConverterFrame::refreshAudioBitrates() {
    // القيم المسموح بها فعلًا لمرمّز الصيغة؛ الأول «أعلى جودة متاحة»
    const long long preferred = currentAudioBitrate();
    const std::string codec = ump::media_formats::audioCodecFor(targetExtension(), videoMode());
    const auto options = ump::media_formats::bitrateOptions(codec);
    audioBitrateChoice_->Show(!options.empty());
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
    audioBitrateChoice_->Set(labels);
    int selection = 0;
    if (preferred > 0) {
        const long long closest = ump::media_formats::closestBitrate(options, preferred);
        for (std::size_t i = 0; i < bitrateValues_.size(); ++i) {
            if (bitrateValues_[i] == closest) {
                selection = static_cast<int>(i);
            }
        }
    }
    audioBitrateChoice_->SetSelection(selection);
}

void ConverterFrame::refreshSampleRates() {
    const std::string codec = ump::media_formats::audioCodecFor(targetExtension(), videoMode());
    auto rates = ump::media_formats::sampleRateOptions(codec);
    if (rates.empty()) {
        rates = kSampleRates;
    }
    const int previousIndex = sampleRateChoice_->GetSelection();
    const int previous = previousIndex > 0 && previousIndex <= static_cast<int>(sampleRateValues_.size())
                             ? sampleRateValues_[static_cast<std::size_t>(previousIndex - 1)]
                             : 0;
    sampleRateValues_ = rates;
    wxArrayString labels;
    labels.Add(wxU8(i18n_.t("converter_sample_rate_source")));
    for (const int rate : rates) {
        labels.Add(wxU8(i18n_.format("sample_rate_value", {{"rate", std::to_string(rate)}})));
    }
    sampleRateChoice_->Set(labels);
    int selection = 0;
    for (std::size_t i = 0; i < rates.size(); ++i) {
        if (previous && rates[i] == previous) {
            selection = static_cast<int>(i) + 1;
        }
    }
    sampleRateChoice_->SetSelection(selection);
}

void ConverterFrame::refreshVideoSection() {
    const bool video = videoMode();
    videoSectionLabel_->Show(video);
    qualityModeLabel_->Show(video);
    showRow(qualityModeRow_, video);
    showRow(resolutionRow_, video);
    showRow(frameRateRow_, video);
    if (!video) {
        showRow(videoBitrateRow_, false);
        showRow(crfRow_, false);
        showRow(resolutionCustomRow_, false);
        showRow(frameRateCustomRow_, false);
    } else {
        refreshQualityModeVisibility();
        refreshCustomRows();
    }
    scroller_->Layout();
    scroller_->FitInside();
}

void ConverterFrame::refreshQualityModeAvailability() {
    const bool crfOk = ump::media_formats::crfSupported(currentVideoCodec());
    qualityCrf_->Enable(crfOk);
    qualityCrf_->SetLabel(wxU8(i18n_.t(crfOk ? "converter_video_quality_mode_crf"
                                             : "converter_video_quality_mode_crf_unavailable")));
    if (!crfOk && qualityCrf_->GetValue()) {
        qualityBitrate_->SetValue(true);
    }
    refreshQualityModeVisibility();
}

void ConverterFrame::refreshQualityModeVisibility() {
    if (!videoMode()) {
        return;
    }
    showRow(videoBitrateRow_, qualityBitrate_->GetValue());
    showRow(crfRow_, qualityCrf_->GetValue());
    scroller_->Layout();
    scroller_->FitInside();
}

void ConverterFrame::refreshCustomRows() {
    showRow(resolutionCustomRow_, resolutionChoice_->GetSelection() == 1 && videoMode());
    showRow(frameRateCustomRow_, frameRateChoice_->GetSelection() == 1 && videoMode());
    scroller_->Layout();
    scroller_->FitInside();
}

void ConverterFrame::setControlsEnabled(bool enabled) {
    convertButton_->Enable(enabled);
    cancelButton_->Enable(!enabled);
    for (wxWindow* control : std::initializer_list<wxWindow*>{
             filesList_, mediaType_, formatChoice_, audioBitrateChoice_, sampleRateChoice_, channelsChoice_,
             qualityBitrate_, qualityCrf_, videoBitrate_, crf_, resolutionChoice_, width_, height_, frameRateChoice_,
             frameRate_, saveLocation_}) {
        control->Enable(enabled);
    }
    saveBrowse_->Enable(enabled && saveLocation() == "custom");
    if (enabled) {
        refreshQualityModeAvailability();
    }
}

void ConverterFrame::startConversion() {
    if (inputPaths_.empty()) {
        wxMessageBox(wxU8(i18n_.t("converter_error_no_files")), wxU8(i18n_.t("converter_dialog_title")), wxICON_WARNING,
                     this);
        return;
    }
    // مجلد الحفظ لكل ملف حسب «مكان الحفظ»
    const std::string location = saveLocation();
    std::filesystem::path folder = outputFolder_;
    if (location == "custom") {
        const auto chosen = ump::paths::pathFromUtf8(settings_.text("converter_save_folder", ""));
        std::error_code missing;
        if (chosen.empty() || !std::filesystem::is_directory(chosen, missing)) {
            wxMessageBox(wxU8(i18n_.t("converter_error_no_output_folder")), wxU8(i18n_.t("converter_dialog_title")),
                         wxICON_WARNING, this);
            saveBrowse_->SetFocus();
            return;
        }
        folder = chosen;
    } else if (location == "ask") {
        const auto first = ump::paths::pathFromUtf8(inputPaths_.front()).parent_path();
        wxDirDialog dialog(this, wxU8(i18n_.t("editor_save_ask_title")), wxU8(ump::paths::pathToUtf8(first)),
                           wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
        folder = ump::paths::pathFromUtf8(dialog.GetPath().utf8_string());
    }
    std::error_code error;
    if (location != "source") {
        std::filesystem::create_directories(folder, error);
    }
    const bool video = videoMode();
    std::string extension = ump::arabic::foldCase(targetExtension());
    if (!extension.empty() && extension.front() != '.') {
        extension = "." + extension;
    }
    ump::converter::Job base;
    base.extension = extension;
    base.video = video;
    base.audioBitrate = audioBitrateChoice_->IsShown() ? currentAudioBitrate() : 0;
    const int rateIndex = sampleRateChoice_->GetSelection();
    base.sampleRate = rateIndex > 0 && rateIndex <= static_cast<int>(sampleRateValues_.size())
                          ? sampleRateValues_[static_cast<std::size_t>(rateIndex - 1)]
                          : 0;
    const int channelsIndex = channelsChoice_->GetSelection();
    base.channels = channelsIndex == 1 ? 1 : (channelsIndex == 2 ? 2 : 0);
    if (video) {
        const bool useCrf = qualityCrf_->GetValue() && ump::media_formats::crfSupported(currentVideoCodec());
        if (qualitySource_->GetValue()) {
            // كالأصل: لا معدل ولا CRF
        } else if (useCrf) {
            base.crf = static_cast<int>(crf_->GetValue());
        } else {
            base.videoBitrate = static_cast<long long>(videoBitrate_->GetValue()) * 1000;
        }
        if (resolutionChoice_->GetSelection() == 1) {
            base.width = static_cast<int>(width_->GetValue());
            base.height = static_cast<int>(height_->GetValue());
        }
        if (frameRateChoice_->GetSelection() == 1) {
            base.frameRate = frameRate_->GetValue();
        }
    }
    if (extension == ".ogg" && base.sampleRate == 0) {
        base.sampleRate = 44100;
    }
    std::vector<ump::converter::Job> jobs;
    for (const auto& input : inputPaths_) {
        auto job = base;
        job.input = ump::paths::pathFromUtf8(input);
        const auto target = location == "source" ? job.input.parent_path() : folder;
        job.output = ump::converter::uniquePath(target / (job.input.stem().wstring() + ump::paths::pathFromUtf8(extension).wstring()));
        jobs.push_back(job);
    }
    // رسالة النهاية تذكر المجلد لو كان واحدًا
    savedFolder_ = ump::paths::pathToUtf8(jobs.front().output.parent_path());
    for (const auto& job : jobs) {
        if (job.output.parent_path() != jobs.front().output.parent_path()) {
            savedFolder_.clear();
        }
    }
    converting_ = true;
    lastAnnouncedPercent_ = -1;
    setControlsEnabled(false);
    progressGauge_->SetValue(0);
    const std::string files = i18n_.countPhrase("count_files", static_cast<long long>(jobs.size()));
    progressLabel_->SetLabel(wxU8(i18n_.format("converter_progress_starting", {{"files", files}})));
    say(i18n_.format("converter_announce_start", {{"files", files}}));

    converter_ = std::make_unique<ump::converter::BatchConverter>(i18n_);
    const auto alive = alive_;
    const auto post = [alive](std::function<void()> action) {
        if (wxTheApp) {
            wxTheApp->CallAfter([alive, action] {
                if (*alive) {
                    action();
                }
            });
        }
    };
    ump::converter::BatchConverter::Callbacks callbacks;
    callbacks.progress = [this, post](int index, int total, const std::string& name, double fraction) {
        post([this, index, total, name, fraction] {
            const int percent = static_cast<int>(fraction * 100);
            progressGauge_->SetValue(percent);
            progressLabel_->SetLabel(wxU8(i18n_.format("converter_progress_running",
                                                       {{"index", std::to_string(index)},
                                                        {"total", std::to_string(total)},
                                                        {"filename", name},
                                                        {"percent", std::to_string(percent)}})));
            // إعلان عند عبور كل 15%
            if (percent > 0 && percent < 100 && percent / 15 > std::max(lastAnnouncedPercent_, 0) / 15) {
                say(std::to_string(percent) + "%");
            }
            lastAnnouncedPercent_ = std::max(lastAnnouncedPercent_, percent);
        });
    };
    callbacks.fileDone = [this, post](int index, int total, const std::string& name, bool ok, const std::string& message) {
        post([this, index, total, name, ok, message] {
            lastAnnouncedPercent_ = -1;
            if (ok) {
                say(i18n_.format("converter_announce_file_done", {{"index", std::to_string(index)},
                                                                   {"total", std::to_string(total)},
                                                                   {"filename", name}}));
            } else {
                say(i18n_.format("converter_announce_file_failed", {{"filename", name}, {"error", message}}));
            }
        });
    };
    callbacks.batchDone = [this, post](int succeeded, int failed, bool cancelled) {
        post([this, succeeded, failed, cancelled] {
            converting_ = false;
            setControlsEnabled(true);
            cancelButton_->Disable();
            std::string summary;
            if (cancelled) {
                summary = i18n_.format("converter_announce_batch_cancelled",
                                       {{"succeeded_files", i18n_.countPhrase("count_files", succeeded)}});
            } else {
                // بلا فشل: «انتهى التحويل بنجاح ملفين.» لا «وفشل أي ملف»
                summary = failed == 0
                              ? i18n_.format("converter_announce_batch_done_all",
                                             {{"succeeded_files", i18n_.countPhrase("count_files", succeeded)}})
                              : i18n_.format("converter_announce_batch_done",
                                             {{"succeeded_files", i18n_.countPhrase("count_files", succeeded)},
                                              {"failed_files", i18n_.countPhrase("count_files", failed)}}) + ".";
                if (settings_.flag("enable_completion_sound", true)) {
                    PlaySoundW(failed && !succeeded ? L"SystemExclamation" : L"SystemAsterisk", nullptr,
                               SND_ALIAS | SND_ASYNC);
                }
            }
            if (!cancelled && succeeded > 0 && !savedFolder_.empty()) {
                summary += " " + i18n_.format("editor_saved_in", {{"folder", savedFolder_}});
            }
            progressLabel_->SetLabel(wxU8(summary));
            say(summary);
        });
    };
    converter_->start(std::move(jobs), std::move(callbacks));
}

void ConverterFrame::onClose(wxCloseEvent& event) {
    if (converting_) {
        const int answer = wxMessageBox(wxU8(i18n_.t("msg_confirm_cancel_conversion")), wxU8(i18n_.t("title_warning")),
                                        wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this);
        if (answer != wxYES) {
            event.Veto();
            return;
        }
    }
    *alive_ = false;
    if (converter_) {
        converter_->cancel();
        // انتظار انتهاء الخيط خارج النافذة: تُغلق فورًا ولا تتجمد
        std::thread([converter = std::move(converter_)]() mutable { converter.reset(); }).detach();
    }
    Destroy();
}
