#pragma once

#include <wx/wx.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/i18n.h"
#include "core/converter.h"

namespace ump {
class Settings;
}
class ValueChoice;
class wxGauge;
class wxRadioBox;
class wxScrolledWindow;

// نافذة محوّل الصيغ (gui/converter_dialog.py): نافذة مستقلة لها زرها في شريط
// المهام، والتحويل في خيط بالخلفية فلا يتجمد المشغّل.
class ConverterFrame : public wxFrame {
public:
    using Announce = std::function<void(const std::string&)>;
    ConverterFrame(const ump::I18n& i18n, ump::Settings& settings, Announce announce,
                   const std::vector<std::string>& files = {});
    ~ConverterFrame() override;
    void addFiles(const std::vector<std::string>& files);

private:
    void buildUi();
    void refreshFileInfo();
    void showFileInfo(const ump::converter::MediaInfo& info);
    bool videoMode() const;
    std::string targetExtension() const;
    std::string currentVideoCodec() const;
    void refreshFormatChoices(bool preferDefault);
    void refreshAudioSection();
    void refreshAudioBitrates();
    void refreshSampleRates();
    long long currentAudioBitrate() const;
    void refreshVideoSection();
    void refreshQualityModeAvailability();
    void refreshQualityModeVisibility();
    void refreshCustomRows();
    void startConversion();
    void setControlsEnabled(bool enabled);
    void onClose(wxCloseEvent& event);
    void say(const std::string& text);

    const ump::I18n& i18n_;
    ump::Settings& settings_;
    Announce announce_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<std::string> inputPaths_;
    std::filesystem::path outputFolder_;
    std::unique_ptr<ump::converter::BatchConverter> converter_;
    bool converting_ = false;
    int lastAnnouncedPercent_ = -1;
    // رقم آخر طلب لمعلومات الملف: نتيجة طلب أقدم وصلت متأخرة تُهمل
    unsigned infoRequest_ = 0;
    std::vector<long long> bitrateValues_;
    std::vector<int> sampleRateValues_;

    wxScrolledWindow* scroller_ = nullptr;
    wxListBox* filesList_ = nullptr;
    wxStaticText* fileInfo_ = nullptr;
    wxRadioBox* mediaType_ = nullptr;
    wxChoice* formatChoice_ = nullptr;
    wxStaticText* noAudioNote_ = nullptr;
    wxBoxSizer* audioBitrateRow_ = nullptr;
    wxChoice* audioBitrateChoice_ = nullptr;
    wxStaticText* losslessNote_ = nullptr;
    wxBoxSizer* sampleRateRow_ = nullptr;
    wxChoice* sampleRateChoice_ = nullptr;
    wxBoxSizer* channelsRow_ = nullptr;
    wxChoice* channelsChoice_ = nullptr;
    wxStaticText* videoSectionLabel_ = nullptr;
    wxStaticText* qualityModeLabel_ = nullptr;
    wxBoxSizer* qualityModeRow_ = nullptr;
    wxRadioButton* qualitySource_ = nullptr;
    wxRadioButton* qualityBitrate_ = nullptr;
    wxRadioButton* qualityCrf_ = nullptr;
    wxBoxSizer* videoBitrateRow_ = nullptr;
    ValueChoice* videoBitrate_ = nullptr;
    wxBoxSizer* crfRow_ = nullptr;
    ValueChoice* crf_ = nullptr;
    wxBoxSizer* resolutionRow_ = nullptr;
    wxChoice* resolutionChoice_ = nullptr;
    wxBoxSizer* resolutionCustomRow_ = nullptr;
    ValueChoice* width_ = nullptr;
    ValueChoice* height_ = nullptr;
    wxBoxSizer* frameRateRow_ = nullptr;
    wxChoice* frameRateChoice_ = nullptr;
    wxBoxSizer* frameRateCustomRow_ = nullptr;
    ValueChoice* frameRate_ = nullptr;
    wxStaticText* outputLabel_ = nullptr;
    // مكان الحفظ: مجلد الملفات المحولة، أو بجانب الأصل، أو مجلد أختاره، أو السؤال
    wxChoice* saveLocation_ = nullptr;
    wxButton* saveBrowse_ = nullptr;
    std::string saveLocation() const;
    void refreshSaveLocation();
    std::string savedFolder_;
    wxStaticText* progressLabel_ = nullptr;
    wxGauge* progressGauge_ = nullptr;
    wxButton* convertButton_ = nullptr;
    wxButton* cancelButton_ = nullptr;
};
