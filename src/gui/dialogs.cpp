#include "gui/dialogs.h"

#include <wx/clipbrd.h>
#include <wx/dirdlg.h>
#include <wx/filedlg.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <vector>

#include "app/paths.h"
#include "core/formats.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toUtf8(const wxString& text) { return std::string(text.ToUTF8().data()); }

std::string trim(std::string text) {
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), notSpace));
    text.erase(std::find_if(text.rbegin(), text.rend(), notSpace).base(), text.end());
    return text;
}

// "إضافة ملفات..." عنوانًا لنافذة: بلا النقاط في آخره (rstrip(".")).
wxString titleOf(const ump::I18n& i18n, const char* key) {
    std::string text = i18n.t(key);
    while (!text.empty() && text.back() == '.') {
        text.pop_back();
    }
    return wxU8(text);
}

std::string clipboardUrl() {
    std::string text;
    if (wxTheClipboard->Open()) {
        wxTextDataObject data;
        if (wxTheClipboard->GetData(data)) {
            text = toUtf8(data.GetText());
        }
        wxTheClipboard->Close();
    }
    // من الحافظة: الروابط فقط، لا أي نص منسوخ.
    const std::string url = normalizeStreamUrl(text);
    return ump::formats::isStreamUrl(url) ? url : std::string();
}

wxString mediaWildcard(const ump::I18n& i18n) {
    return wxU8(i18n.t("wildcard_media")) +
           "|*.mp3;*.wav;*.flac;*.m4a;*.m4b;*.aac;*.ogg;*.oga;*.opus;*.wma;*.aiff;*.ape;"
           "*.mp4;*.mkv;*.avi;*.mov;*.wmv;*.flv;*.webm;*.mpg;*.mpeg;*.m4v;*.3gp;*.ts;*.m2ts;"
           "*.vob;*.ogv;*.rm;*.rmvb;*.asf;*.divx;*.f4v;*.mxf;*.wtv;*.y4m;*.nut;"
           "*.m3u;*.m3u8;*.pls|" +
           wxU8(i18n.t("wildcard_playlists")) + "|*.m3u;*.m3u8;*.pls|" +
           wxU8(i18n.t("wildcard_all")) + "|*.*";
}

}  // namespace

// ------------------------------------------------------------------ الرابط

std::string normalizeStreamUrl(const std::string& input) {
    std::string url = trim(input);
    if (url.size() >= 2 && url.front() == '"' && url.back() == '"') {
        url = trim(url.substr(1, url.size() - 2));
    }
    if (url.empty() || url.find('\n') != std::string::npos) {
        return {};
    }
    // مسار محلي أو مسار شبكة كُتب في خانة الرابط: يُفتح كملف.
    if ((url.size() > 2 && url[1] == ':') || url.rfind("\\\\", 0) == 0) {
        return url;
    }
    if (url.find(' ') != std::string::npos) {
        return {};
    }
    if (url.find("://") == std::string::npos) {
        url = "https://" + url;
    }
    return url;
}

OpenUrlDialog::OpenUrlDialog(wxWindow* parent, const ump::I18n& i18n, const wxString& initial)
    : wxDialog(parent, wxID_ANY, wxU8(i18n.t("url_dialog_title"))), i18n_(i18n) {
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    auto* label = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("url_dialog_label")));
    text_ = new wxTextCtrl(panel, wxID_ANY, initial.empty() ? wxU8(clipboardUrl()) : initial,
                           wxDefaultPosition, wxSize(460, -1));
    wxString name = wxU8(i18n.t("url_dialog_label"));
    name.Trim().RemoveLast(name.EndsWith(":") ? 1 : 0);
    text_->SetName(name);
    auto* hint = new wxStaticText(panel, wxID_ANY, wxU8(i18n.t("url_dialog_hint")));
    hint->Wrap(460);
    sizer->Add(label, 0, wxLEFT | wxRIGHT | wxTOP, 10);
    sizer->Add(text_, 0, wxEXPAND | wxALL, 10);
    sizer->Add(hint, 0, wxLEFT | wxRIGHT, 10);

    auto* buttons = new wxStdDialogButtonSizer();
    auto* ok = new wxButton(panel, wxID_OK, wxU8(i18n.t("btn_open")));
    ok->SetDefault();
    buttons->AddButton(ok);
    buttons->AddButton(new wxButton(panel, wxID_CANCEL, wxU8(i18n.t("btn_cancel"))));
    buttons->Realize();
    sizer->Add(buttons, 0, wxALIGN_CENTER | wxALL, 10);
    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(outer);
    CenterOnParent();

    ok->Bind(wxEVT_BUTTON, &OpenUrlDialog::onOk, this);
    SetEscapeId(wxID_CANCEL);
    text_->SetFocus();
    text_->SelectAll();
}

void OpenUrlDialog::onOk(wxCommandEvent&) {
    const std::string url = normalizeStreamUrl(toUtf8(text_->GetValue()));
    if (url.empty()) {
        wxMessageBox(wxU8(i18n_.t("url_dialog_invalid")), wxU8(i18n_.t("url_dialog_title")),
                     wxICON_WARNING, this);
        text_->SetFocus();
        return;
    }
    url_ = url;
    EndModal(wxID_OK);
}

std::string askForUrl(wxWindow* parent, const ump::I18n& i18n) {
    OpenUrlDialog dialog(parent, i18n);
    if (dialog.ShowModal() == wxID_OK) {
        return dialog.url();
    }
    return {};
}

// ------------------------------------------------------------------ القائمة

PlaylistDialog::PlaylistDialog(wxWindow* parent, PlaylistHost& host)
    : wxDialog(parent, wxID_ANY, wxU8(host.hostI18n().t("pl_dialog_title")), wxDefaultPosition,
               wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      host_(host),
      i18n_(host.hostI18n()) {
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("pl_list_label"))), 0,
               wxLEFT | wxTOP, 10);
    list_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(520, 300), 0, nullptr,
                          wxLB_SINGLE);
    list_->SetName(wxU8(i18n_.t("pl_dialog_title")));
    sizer->Add(list_, 1, wxEXPAND | wxALL, 10);

    auto* hint = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("pl_hint")));
    hint->Wrap(520);
    sizer->Add(hint, 0, wxLEFT | wxRIGHT, 10);

    auto* grid = new wxGridSizer(4, 6, 6);
    const std::vector<std::pair<const char*, std::function<void()>>> actions = {
        {"pl_btn_play", [this] { onPlay(); }},
        {"pl_btn_remove", [this] { onRemove(); }},
        {"pl_btn_up", [this] { move(-1); }},
        {"pl_btn_down", [this] { move(1); }},
        {"pl_btn_add_files", [this] { onAddFiles(); }},
        {"pl_btn_add_folder", [this] { onAddFolder(); }},
        {"pl_btn_add_url", [this] { onAddUrl(); }},
        {"pl_btn_clear", [this] { onClear(); }},
        {"pl_btn_open", [this] { onOpenPlaylist(); }},
        {"pl_btn_save", [this] { onSave(); }},
    };
    for (const auto& [key, handler] : actions) {
        auto* button = new wxButton(panel, wxID_ANY, wxU8(i18n_.t(key)));
        button->Bind(wxEVT_BUTTON, [handler](wxCommandEvent&) { handler(); });
        grid->Add(button, 0, wxEXPAND);
        buttons_[key] = button;
    }
    grid->Add(new wxButton(panel, wxID_CANCEL, wxU8(i18n_.t("btn_close"))), 0, wxEXPAND);
    sizer->Add(grid, 0, wxEXPAND | wxALL, 10);

    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(outer);
    CenterOnParent();

    list_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { onPlay(); });
    list_->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { refreshButtons(); });
    list_->Bind(wxEVT_KEY_DOWN, &PlaylistDialog::onListKey, this);
    Bind(wxEVT_CHAR_HOOK, &PlaylistDialog::onCharHook, this);

    refresh(std::max(0, host_.hostPlaylist().currentIndex()));
    list_->SetFocus();
}

void PlaylistDialog::refresh(int select) {
    const auto& playlist = host_.hostPlaylist();
    const int current = playlist.currentIndex();
    wxArrayString labels;
    int index = 0;
    for (const auto& entry : playlist.entries()) {
        const std::string name = host_.hostDisplayName(entry);
        labels.Add(wxU8(index == current ? i18n_.format("pl_item_current", {{"name", name}})
                                         : name));
        ++index;
    }
    list_->Set(labels);
    if (!labels.empty()) {
        list_->SetSelection(std::clamp(select, 0, static_cast<int>(labels.size()) - 1));
    }
    refreshButtons();
}

void PlaylistDialog::refreshButtons() {
    const int count = static_cast<int>(list_->GetCount());
    const int index = list_->GetSelection();
    const bool hasSelection = index != wxNOT_FOUND;
    buttons_["pl_btn_play"]->Enable(hasSelection);
    buttons_["pl_btn_remove"]->Enable(hasSelection);
    buttons_["pl_btn_up"]->Enable(hasSelection && index > 0);
    buttons_["pl_btn_down"]->Enable(hasSelection && index < count - 1);
    buttons_["pl_btn_clear"]->Enable(count > 0);
    buttons_["pl_btn_save"]->Enable(count > 0);
}

int PlaylistDialog::selected() const {
    const int index = list_->GetSelection();
    return index == wxNOT_FOUND ? -1 : index;
}

void PlaylistDialog::announce(const std::string& text) { host_.hostAnnounce(text); }

void PlaylistDialog::onCharHook(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    if (key == WXK_ESCAPE) {
        EndModal(wxID_CANCEL);
        return;
    }
    if (event.ControlDown() && key == 'S') {
        onSave();
        return;
    }
    if (event.ControlDown() && key == 'O') {
        onOpenPlaylist();
        return;
    }
    event.Skip();
}

void PlaylistDialog::onListKey(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) {
        onPlay();
    } else if (key == WXK_DELETE || key == WXK_NUMPAD_DELETE) {
        onRemove();
    } else if (event.AltDown() && key == WXK_UP) {
        move(-1);
    } else if (event.AltDown() && key == WXK_DOWN) {
        move(1);
    } else {
        event.Skip();
    }
}

void PlaylistDialog::onPlay() {
    const int index = selected();
    if (index < 0) {
        return;
    }
    playRequested_ = index;
    EndModal(wxID_OK);
}

void PlaylistDialog::onRemove() {
    const int index = selected();
    if (index < 0) {
        return;
    }
    auto& playlist = host_.hostPlaylist();
    const std::string name = host_.hostDisplayName(playlist.at(index));
    playlist.removeAt(index);
    refresh(index);
    announce(i18n_.format("pl_announce_removed", {{"name", name}}));
    list_->SetFocus();
}

void PlaylistDialog::move(int step) {
    const int index = selected();
    if (index < 0) {
        return;
    }
    auto& playlist = host_.hostPlaylist();
    const int target = playlist.move(index, step);
    if (target < 0) {
        return;
    }
    refresh(target);
    announce(i18n_.format("pl_announce_moved",
                          {{"name", host_.hostDisplayName(playlist.at(target))},
                           {"index", std::to_string(target + 1)},
                           {"total", std::to_string(playlist.size())}}));
    list_->SetFocus();
}

void PlaylistDialog::afterAdd(std::size_t added) {
    if (added > 0) {
        refresh(static_cast<int>(host_.hostPlaylist().size() - added));
        announce(i18n_.format("pl_announce_added",
                              {{"items", i18n_.countPhrase("count_items",
                                                           static_cast<long long>(added))}}));
    } else {
        announce(i18n_.t("pl_announce_nothing_added"));
    }
    list_->SetFocus();
}

void PlaylistDialog::onAddFiles() {
    wxFileDialog dialog(this, titleOf(i18n_, "pl_btn_add_files"), "", "", mediaWildcard(i18n_),
                        wxFD_OPEN | wxFD_FILE_MUST_EXIST | wxFD_MULTIPLE);
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    wxArrayString paths;
    dialog.GetPaths(paths);
    std::vector<std::string> entries;
    for (const auto& path : paths) {
        entries.push_back(toUtf8(path));
    }
    afterAdd(host_.hostPlaylist().add(entries));
}

void PlaylistDialog::onAddFolder() {
    wxDirDialog dialog(this, titleOf(i18n_, "pl_btn_add_folder"), "",
                       wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    const auto files =
        ump::formats::listMediaInFolder(ump::paths::pathFromUtf8(toUtf8(dialog.GetPath())));
    afterAdd(host_.hostPlaylist().add(files));
}

void PlaylistDialog::onAddUrl() {
    const std::string url = askForUrl(this, i18n_);
    if (!url.empty()) {
        afterAdd(host_.hostPlaylist().add({url}));
    }
}

void PlaylistDialog::onClear() {
    if (host_.hostPlaylist().empty()) {
        return;
    }
    const int answer = wxMessageBox(wxU8(i18n_.t("pl_clear_confirm")),
                                    wxU8(i18n_.t("pl_dialog_title")),
                                    wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this);
    if (answer != wxYES) {
        return;
    }
    host_.hostPlaylist().clear();
    refresh(0);
    announce(i18n_.t("pl_announce_cleared"));
    list_->SetFocus();
}

void PlaylistDialog::onSave() {
    host_.hostSavePlaylistAs(this);
    list_->SetFocus();
}

void PlaylistDialog::onOpenPlaylist() {
    if (host_.hostOpenPlaylistFile(this)) {
        refresh(0);
    }
    list_->SetFocus();
}
