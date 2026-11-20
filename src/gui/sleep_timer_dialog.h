#pragma once

#include <wx/wx.h>

#include <string>

#include "app/i18n.h"

// نافذة مؤقت النوم كما في SleepTimerDialog (gui/sleep_timer_mixin.py): الساعات
// والدقائق، والإجراء (إيقاف مؤقت أو إغلاق البرنامج أو إيقاف الكمبيوتر)، أو
// الإيقاف عند نهاية الملف الحالي، وخفض الصوت تدريجيًا في الدقيقة الأخيرة.
class SleepTimerDialog : public wxDialog {
public:
    SleepTimerDialog(wxWindow* parent, const ump::I18n& i18n, int defaultMinutes,
                     int defaultActionIndex, bool fade);

    int minutes() const;
    int actionIndex() const { return actionCombo_->GetSelection(); }
    std::string actionKey() const;
    bool atEndOfFile() const { return atEndCheck_->GetValue(); }
    bool fade() const { return fadeCheck_->GetValue(); }

private:
    wxComboBox* hoursCombo_ = nullptr;
    wxComboBox* minutesCombo_ = nullptr;
    wxComboBox* actionCombo_ = nullptr;
    wxCheckBox* atEndCheck_ = nullptr;
    wxCheckBox* fadeCheck_ = nullptr;
};
