#pragma once

#include <wx/wx.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "app/i18n.h"
#include "core/engine.h"

// نافذة المعادل كما في EqualizerDialog (gui/equalizer_mixin.py): النمط، وشريحة
// التضخيم المسبق، وعشر شرائح للنطاقات. التغيير يُسمع فورًا (preview)،
// والإلغاء يرجّع ما كان. الشرائح بأرقام صحيحة بالديسيبل: قارئ الشاشة ينطق
// القيمة رقمًا، و"4.8" لا تعني للأذن أكثر من "5".
class EqualizerDialog : public wxDialog {
public:
    using Values = std::optional<ump::Engine::Equalizer>;
    using Preview = std::function<void(const Values&)>;
    using PresetValues = std::function<Values(const std::string& mode)>;

    EqualizerDialog(wxWindow* parent, const ump::I18n& i18n, const std::string& mode,
                    ump::Engine::Equalizer custom, PresetValues presetValues, Preview preview,
                    const std::string& nextKey, const std::string& previousKey);

    std::string mode() const;
    ump::Engine::Equalizer customValues() const { return custom_; }

private:
    void addSlider(wxWindow* panel, wxFlexGridSizer* grid, const wxString& name);
    ump::Engine::Equalizer sliderValues() const;
    Values valuesFor(const std::string& mode) const;
    void showValues(const Values& values);
    void selectMode(const std::string& mode);
    void onSlider(wxCommandEvent& event);

    const ump::I18n& i18n_;
    ump::Engine::Equalizer custom_;
    PresetValues presetValues_;
    Preview preview_;
    std::vector<std::string> modes_;
    wxChoice* modeChoice_ = nullptr;
    std::vector<wxSlider*> sliders_;          // الأول التضخيم المسبق، ثم النطاقات
    std::vector<wxStaticText*> valueLabels_;
    bool updating_ = false;
};
