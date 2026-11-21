#include "gui/history_dialog.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>

#include "gui/button_icons.h"
#include "app/paths.h"
#include "app/settings.h"
#include "core/formats.h"
#include "gui/dialogs.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::tm localTime(double seconds) {
    const std::time_t value = static_cast<std::time_t>(seconds);
    std::tm result{};
    localtime_s(&result, &value);
    return result;
}

std::string historyLabel(const ump::I18n& i18n, const ump::HistoryEntry& entry, double now) {
    std::vector<std::string> parts{entry.title.empty() ? entry.path : entry.title,
                                   clockText(i18n, entry.when, now)};
    if (entry.duration > 0 && entry.position > 1) {
        parts.push_back(i18n.format("history_reached", {{"position", formatClock(entry.position)},
                                                        {"duration", formatClock(entry.duration)}}));
    } else if (entry.stream && entry.duration <= 0) {
        parts.push_back(i18n.t("history_live"));
    }
    std::string text;
    const std::string separator = i18n.t("list_separator");
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) {
            text += separator;
        }
        text += parts[i];
    }
    return text;
}

}  // namespace

std::string clockText(const ump::I18n& i18n, double when, double now) {
    const std::tm moment = localTime(when);
    const int hour = moment.tm_hour % 12 ? moment.tm_hour % 12 : 12;
    char minute[8] = {};
    std::snprintf(minute, sizeof(minute), "%02d", moment.tm_min);
    const std::string text = i18n.format(
        "clock_time", {{"hour", std::to_string(hour)},
                       {"minute", minute},
                       {"period", i18n.t(moment.tm_hour < 12 ? "clock_am" : "clock_pm")}});
    const std::tm today = localTime(now);
    if (moment.tm_yday == today.tm_yday && moment.tm_year == today.tm_year) {
        return text;
    }
    const std::tm yesterday = localTime(now - 86400);
    if (moment.tm_yday == yesterday.tm_yday && moment.tm_year == yesterday.tm_year) {
        return i18n.format("clock_yesterday", {{"time", text}});
    }
    char date[16] = {};
    std::strftime(date, sizeof(date), "%Y-%m-%d", &moment);
    return i18n.format("clock_date", {{"time", text}, {"date", date}});
}

HistoryDialog::HistoryDialog(wxWindow* parent, const ump::I18n& i18n, ump::Settings& settings,
                             ump::ListeningHistory& history, Announce announce)
    : wxDialog(parent, wxID_ANY, wxU8(i18n.t("history_dialog_title")), wxDefaultPosition,
               wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      i18n_(i18n),
      settings_(settings),
      history_(history),
      announce_(std::move(announce)),
      listLabel_(i18n.t("history_list_label")) {
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(new wxStaticText(panel, wxID_ANY, wxU8(listLabel_)), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    list_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(560, 280), 0, nullptr,
                          wxLB_SINGLE);
    list_->SetName(wxU8(listLabel_));
    sizer->Add(list_, 1, wxEXPAND | wxALL, 10);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    openButton_ = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("history_btn_open")));
    removeButton_ = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("history_btn_remove")));
    clearButton_ = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("history_btn_clear")));
    button_icons::decorate({{openButton_, "play"}, {removeButton_, "remove"}, {clearButton_, "delete"}});
    for (wxButton* button : {openButton_, removeButton_, clearButton_}) {
        row->Add(button, 0, wxRIGHT, 6);
    }
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);
    keepCheck_ = new wxCheckBox(panel, wxID_ANY, wxU8(i18n_.t("history_keep")));
    keepCheck_->SetValue(settings_.flag("keep_history", true));
    sizer->Add(keepCheck_, 0, wxALL, 10);
    sizer->Add(new wxButton(panel, wxID_CANCEL, wxU8(i18n_.t("btn_close"))), 0,
               wxALIGN_RIGHT | wxALL, 10);
    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(outer);
    CenterOnParent();

    openButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { open(); });
    list_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { open(); });
    removeButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { remove(); });
    clearButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { clear(); });
    keepCheck_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        settings_.setFlag("keep_history", keepCheck_->GetValue());
        settings_.save();
    });
    Bind(wxEVT_CHAR_HOOK, &HistoryDialog::onCharHook, this);
    SetEscapeId(wxID_CANCEL);
    fill(0);
    if (!entries_.empty()) {
        list_->SetFocus();
    } else {
        keepCheck_->SetFocus();
    }
}

void HistoryDialog::fill(int select) {
    const double now = nowSeconds();
    entries_ = history_.newestFirst();
    wxArrayString labels;
    for (const auto& entry : entries_) {
        labels.Add(wxU8(historyLabel(i18n_, entry, now)));
    }
    list_->Set(labels);
    list_->SetName(wxU8(listLabel_ + " " +
                        i18n_.countPhrase("count_items", static_cast<long long>(entries_.size()))));
    if (!entries_.empty()) {
        list_->SetSelection(std::clamp(select, 0, static_cast<int>(entries_.size()) - 1));
    }
    for (wxButton* button : {openButton_, removeButton_, clearButton_}) {
        button->Enable(!entries_.empty());
    }
}

int HistoryDialog::selected() const {
    const int index = list_->GetSelection();
    return index >= 0 && index < static_cast<int>(entries_.size()) ? index : -1;
}

void HistoryDialog::open() {
    const int index = selected();
    if (index < 0) {
        return;
    }
    const auto& entry = entries_[static_cast<std::size_t>(index)];
    std::error_code error;
    if (!ump::formats::isStreamUrl(entry.path) &&
        !std::filesystem::exists(ump::paths::pathFromUtf8(entry.path), error)) {
        announce_(i18n_.t("history_missing"));
        return;
    }
    chosen_ = entry;
    EndModal(wxID_OK);
}

void HistoryDialog::remove() {
    const int index = selected();
    if (index < 0) {
        return;
    }
    const std::string title = entries_[static_cast<std::size_t>(index)].title;
    history_.removeNewest(static_cast<std::size_t>(index));
    history_.save();
    fill(index);
    announce_(i18n_.format("history_removed", {{"title", title}}));
    if (entries_.empty()) {
        keepCheck_->SetFocus();
    }
}

void HistoryDialog::clear() {
    const int answer = wxMessageBox(wxU8(i18n_.t("history_clear_confirm")),
                                    wxU8(i18n_.t("history_dialog_title")),
                                    wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this);
    if (answer != wxYES) {
        return;
    }
    history_.clear();
    history_.save();
    fill(0);
    announce_(i18n_.t("history_cleared"));
    keepCheck_->SetFocus();
}

void HistoryDialog::onCharHook(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    if (FindFocus() == list_ && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER)) {
        open();
    } else if (FindFocus() == list_ && (key == WXK_DELETE || key == WXK_NUMPAD_DELETE)) {
        remove();
    } else {
        event.Skip();
    }
}
