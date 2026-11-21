#include "gui/equalizer_dialog.h"

#include <algorithm>
#include <cmath>

#include "gui/button_icons.h"
#include "core/equalizer.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

std::string modeName(const ump::I18n& i18n, const std::string& mode) {
    return i18n.t("eq_mode_" + mode);
}

}  // namespace

EqualizerDialog::EqualizerDialog(wxWindow* parent, const ump::I18n& i18n, const std::string& mode,
                                 ump::Engine::Equalizer custom, PresetValues presetValues,
                                 Preview preview, const std::string& nextKey,
                                 const std::string& previousKey)
    : wxDialog(parent, wxID_ANY, wxU8(i18n.t("eq_dialog_title")), wxDefaultPosition,
               wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      i18n_(i18n),
      custom_(std::move(custom)),
      presetValues_(std::move(presetValues)),
      preview_(std::move(preview)),
      modes_(ump::equalizer::allModes(true)) {
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    auto* presetRow = new wxBoxSizer(wxHORIZONTAL);
    auto* presetLabel = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("eq_preset_label")));
    wxArrayString names;
    for (const auto& m : modes_) {
        names.Add(wxU8(modeName(i18n_, m)));
    }
    modeChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, names);
    wxString choiceName = wxU8(i18n_.t("eq_preset_label"));
    while (choiceName.EndsWith(":")) {
        choiceName.RemoveLast();
    }
    modeChoice_->SetName(choiceName);
    presetRow->Add(presetLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT | wxLEFT, 6);
    presetRow->Add(modeChoice_, 1, wxEXPAND);
    sizer->Add(presetRow, 0, wxEXPAND | wxALL, 10);

    auto* grid = new wxFlexGridSizer(3, 4, 8);
    grid->AddGrowableCol(1);
    addSlider(panel, grid, wxU8(i18n_.t("eq_preamp_label")));
    for (double frequency : ump::equalizer::kBandFrequencies) {
        addSlider(panel, grid,
                  wxU8(i18n_.format("eq_band_label",
                                    {{"freq", ump::equalizer::formatFrequency(frequency)}})));
    }
    sizer->Add(grid, 1, wxEXPAND | wxLEFT | wxRIGHT, 10);

    auto* hint = new wxStaticText(
        panel, wxID_ANY,
        wxU8(i18n_.format("eq_hint", {{"next_key", nextKey}, {"previous_key", previousKey}})));
    hint->Wrap(460);
    sizer->Add(hint, 0, wxALL, 10);

    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    auto* resetButton = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("eq_btn_reset")));
    button_icons::setIcon(resetButton, "refresh");
    auto* okButton = new wxButton(panel, wxID_OK, wxU8(i18n_.t("btn_ok_activate")));
    okButton->SetDefault();
    auto* cancelButton = new wxButton(panel, wxID_CANCEL, wxU8(i18n_.t("btn_cancel")));
    buttons->Add(resetButton, 0, wxRIGHT, 20);
    buttons->Add(okButton, 0, wxRIGHT, 6);
    buttons->Add(cancelButton);
    sizer->Add(buttons, 0, wxALIGN_CENTER | wxALL, 10);

    panel->SetSizer(sizer);
    auto* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(frameSizer);
    SetMinSize(wxSize(520, GetSize().GetHeight()));
    CenterOnParent();

    modeChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { selectMode(this->mode()); });
    resetButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        selectMode("flat");
        modeChoice_->SetFocus();
    });
    SetEscapeId(wxID_CANCEL);

    selectMode(mode);
    modeChoice_->SetFocus();
}

void EqualizerDialog::addSlider(wxWindow* panel, wxFlexGridSizer* grid, const wxString& name) {
    auto* label = new wxStaticText(panel, wxID_ANY, name);
    auto* slider = new wxSlider(panel, wxID_ANY, 0, static_cast<int>(ump::equalizer::kMinGainDb),
                                static_cast<int>(ump::equalizer::kMaxGainDb), wxDefaultPosition,
                                wxSize(260, -1));
    slider->SetName(name);
    slider->SetLineSize(1);
    slider->SetPageSize(3);
    auto* value = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.format("eq_db_value", {{"value", "0"}})));
    grid->Add(label, 0, wxALIGN_CENTER_VERTICAL);
    grid->Add(slider, 1, wxEXPAND);
    grid->Add(value, 0, wxALIGN_CENTER_VERTICAL);
    slider->Bind(wxEVT_SLIDER, &EqualizerDialog::onSlider, this);
    sliders_.push_back(slider);
    valueLabels_.push_back(value);
}

std::string EqualizerDialog::mode() const {
    const int index = modeChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(modes_.size())
               ? modes_[static_cast<std::size_t>(index)]
               : std::string(ump::equalizer::kModeOff);
}

ump::Engine::Equalizer EqualizerDialog::sliderValues() const {
    ump::Engine::Equalizer values;
    values.preamp = sliders_[0]->GetValue();
    for (std::size_t i = 1; i < sliders_.size(); ++i) {
        values.bands.push_back(sliders_[i]->GetValue());
    }
    return values;
}

EqualizerDialog::Values EqualizerDialog::valuesFor(const std::string& mode) const {
    if (mode == ump::equalizer::kModeCustom) {
        return custom_;
    }
    if (mode == ump::equalizer::kModeOff) {
        return std::nullopt;
    }
    return presetValues_(mode);
}

void EqualizerDialog::showValues(const Values& values) {
    updating_ = true;
    for (std::size_t i = 0; i < sliders_.size(); ++i) {
        double value = 0.0;
        if (values) {
            value = i == 0 ? values->preamp
                           : (i - 1 < values->bands.size() ? values->bands[i - 1] : 0.0);
        }
        const int rounded = static_cast<int>(std::lround(value));
        sliders_[i]->SetValue(rounded);
        valueLabels_[i]->SetLabel(
            wxU8(i18n_.format("eq_db_value", {{"value", std::to_string(rounded)}})));
    }
    updating_ = false;
}

void EqualizerDialog::selectMode(const std::string& requested) {
    std::string mode = requested;
    auto found = std::find(modes_.begin(), modes_.end(), mode);
    if (found == modes_.end()) {
        mode = ump::equalizer::kModeOff;
        found = modes_.begin();
    }
    modeChoice_->SetSelection(static_cast<int>(found - modes_.begin()));
    const Values values = valuesFor(mode);
    showValues(values);
    // «مطفي» لا قيم له تُعدَّل: الشرائح تُقفل بدل أن تتحرك بلا أثر.
    for (wxSlider* slider : sliders_) {
        slider->Enable(mode != ump::equalizer::kModeOff);
    }
    preview_(values);
}

void EqualizerDialog::onSlider(wxCommandEvent& event) {
    auto* slider = static_cast<wxSlider*>(event.GetEventObject());
    const auto it = std::find(sliders_.begin(), sliders_.end(), slider);
    if (it == sliders_.end()) {
        return;
    }
    valueLabels_[static_cast<std::size_t>(it - sliders_.begin())]->SetLabel(
        wxU8(i18n_.format("eq_db_value", {{"value", std::to_string(slider->GetValue())}})));
    if (updating_) {
        return;
    }
    // أي تعديل يدوي يحوّل النمط إلى «مخصص» بالقيم الحالية.
    custom_ = sliderValues();
    const auto custom = std::find(modes_.begin(), modes_.end(), ump::equalizer::kModeCustom);
    modeChoice_->SetSelection(static_cast<int>(custom - modes_.begin()));
    preview_(custom_);
}
