#pragma once

#include <wx/wx.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "app/i18n.h"
#include "core/history.h"

namespace ump {
class Settings;
}

// «9:05 ص»، ومعها «أمس» أو التاريخ لو لم يكن اليوم (clock_text).
std::string clockText(const ump::I18n& i18n, double when, double now);

// نافذة سجل الاستماع كما في HistoryDialog (gui/history_dialog.py): الأحدث
// أولًا باسمه ووقته وإلى أين وصل المستخدم. Enter يفتح، وDelete يحذف سطرًا،
// و«مسح السجل» يمسحه كله بعد التأكيد، و«حفظ سجل الاستماع» يوقف الحفظ.
class HistoryDialog : public wxDialog {
public:
    using Announce = std::function<void(const std::string&)>;
    HistoryDialog(wxWindow* parent, const ump::I18n& i18n, ump::Settings& settings,
                  ump::ListeningHistory& history, Announce announce);
    std::optional<ump::HistoryEntry> chosen() const { return chosen_; }

private:
    void fill(int select);
    int selected() const;
    void open();
    void remove();
    void clear();
    void onCharHook(wxKeyEvent& event);

    const ump::I18n& i18n_;
    ump::Settings& settings_;
    ump::ListeningHistory& history_;
    Announce announce_;
    std::vector<ump::HistoryEntry> entries_;
    std::optional<ump::HistoryEntry> chosen_;
    std::string listLabel_;
    wxListBox* list_ = nullptr;
    wxButton* openButton_ = nullptr;
    wxButton* removeButton_ = nullptr;
    wxButton* clearButton_ = nullptr;
    wxCheckBox* keepCheck_ = nullptr;
};
