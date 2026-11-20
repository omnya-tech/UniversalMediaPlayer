#include "gui/sleep_timer_dialog.h"

#include <algorithm>

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

constexpr const char* kActionKeys[] = {"pause", "close", "shutdown"};

}  // namespace

SleepTimerDialog::SleepTimerDialog(wxWindow* parent, const ump::I18n& i18n, int defaultMinutes,
                                   int defaultActionIndex, bool fade)
    : wxDialog(parent, wxID_ANY, wxU8(i18n.t("sleep_timer_dialog_title")), wxDefaultPosition,
               wxSize(450, 270)) {
    auto* panel = new wxPanel(this);
    auto* mainSizer = new wxBoxSizer(wxVERTICAL);

    auto* timeSizer = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString hours;
    for (int i = 0; i <= 24; ++i) {
        hours.Add(wxString::Format("%d", i));
    }
    wxArrayString minutes;
    for (int i = 0; i < 60; ++i) {
        minutes.Add(wxString::Format("%d", i));
    }
    auto* hoursLabel = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("lbl_hours")));
    hoursCombo_ = new wxComboBox(panel, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, hours,
                                 wxCB_READONLY);
    auto* minutesLabel = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("lbl_minutes")));
    minutesCombo_ = new wxComboBox(panel, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, minutes,
                                   wxCB_READONLY);
    hoursCombo_->SetSelection(std::min(24, std::max(0, defaultMinutes / 60)));
    minutesCombo_->SetSelection(std::max(0, defaultMinutes % 60));
    timeSizer->Add(hoursLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT | wxLEFT, 10);
    timeSizer->Add(hoursCombo_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
    timeSizer->Add(minutesLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT | wxLEFT, 15);
    timeSizer->Add(minutesCombo_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);

    auto* actionSizer = new wxBoxSizer(wxHORIZONTAL);
    auto* actionLabel = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("lbl_action_required")));
    wxArrayString actions;
    actions.Add(wxU8(i18n.t("action_pause")));
    actions.Add(wxU8(i18n.t("action_close")));
    actions.Add(wxU8(i18n.t("action_shutdown")));
    actionCombo_ = new wxComboBox(panel, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, actions,
                                  wxCB_READONLY);
    actionCombo_->SetSelection(defaultActionIndex >= 0 && defaultActionIndex < 3 ? defaultActionIndex : 0);
    actionSizer->Add(actionLabel, 0, wxALIGN_CENTER_VERTICAL | wxALL, 10);
    actionSizer->Add(actionCombo_, 1, wxALIGN_CENTER_VERTICAL | wxALL, 10);

    // بديل الوقت: الإيقاف عند نهاية الملف الحالي، الأنسب لمحاضرة أو كتاب قبل النوم.
    atEndCheck_ = new wxCheckBox(panel, wxID_ANY, wxU8(i18n.t("sleep_at_end_of_file")));
    atEndCheck_->SetToolTip(wxU8(i18n.t("sleep_at_end_of_file_hint")));
    atEndCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        // «عند نهاية الملف» يلغي معنى الساعات والدقائق.
        const bool atEnd = atEndCheck_->GetValue();
        hoursCombo_->Enable(!atEnd);
        minutesCombo_->Enable(!atEnd);
    });
    mainSizer->Add(timeSizer, 0, wxEXPAND | wxTOP | wxLEFT | wxRIGHT, 15);
    mainSizer->Add(actionSizer, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
    mainSizer->Add(atEndCheck_, 0, wxLEFT | wxRIGHT | wxTOP, 20);
    // الصوت يخفت بدل أن ينقطع فجأة فيوقظ النائم.
    fadeCheck_ = new wxCheckBox(panel, wxID_ANY, wxU8(i18n.t("sleep_fade_label")));
    fadeCheck_->SetValue(fade);
    mainSizer->Add(fadeCheck_, 0, wxLEFT | wxRIGHT | wxTOP, 20);

    auto* buttons = new wxStdDialogButtonSizer();
    auto* ok = new wxButton(panel, wxID_OK, wxU8(i18n.t("btn_ok_activate")));
    ok->SetDefault();
    buttons->AddButton(ok);
    buttons->AddButton(new wxButton(panel, wxID_CANCEL, wxU8(i18n.t("btn_cancel"))));
    buttons->Realize();
    mainSizer->Add(buttons, 0, wxALIGN_CENTER | wxALL, 20);
    panel->SetSizer(mainSizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(outer);
    SetEscapeId(wxID_CANCEL);
    CenterOnParent();
    hoursCombo_->SetFocus();
}

int SleepTimerDialog::minutes() const {
    return hoursCombo_->GetSelection() * 60 + minutesCombo_->GetSelection();
}

std::string SleepTimerDialog::actionKey() const {
    const int index = actionCombo_->GetSelection();
    return kActionKeys[index >= 0 && index < 3 ? index : 0];
}
