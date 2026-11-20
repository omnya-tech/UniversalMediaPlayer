#pragma once

#include <wx/wx.h>

#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "app/i18n.h"
#include "core/playlist.h"

// ما تحتاجه نوافذ القائمة من النافذة الرئيسية.
class PlaylistHost {
public:
    virtual ~PlaylistHost() = default;
    virtual ump::Playlist& hostPlaylist() = 0;
    virtual ump::I18n& hostI18n() = 0;
    // إعلان رد على أمر صريح من المستخدم: يُقال دائمًا.
    virtual void hostAnnounce(const std::string& text) = 0;
    virtual std::string hostDisplayName(const std::string& entry) const = 0;
    virtual bool hostSavePlaylistAs(wxWindow* parent) = 0;
    // يسأل عن ملف قائمة ويحمّله دون تشغيل؛ true إن حُمّل.
    virtual bool hostOpenPlaylistFile(wxWindow* parent) = 0;
};

// «فتح رابط» كما في OpenUrlDialog (gui/playlist_mixin.py): الخانة تبدأ
// برابط الحافظة إن كان فيها رابط.
class OpenUrlDialog : public wxDialog {
public:
    OpenUrlDialog(wxWindow* parent, const ump::I18n& i18n, const wxString& initial = {});
    // الرابط بعد التطبيع، أو مسار ملف محلي كُتب في الخانة.
    std::string url() const { return url_; }

private:
    void onOk(wxCommandEvent& event);

    const ump::I18n& i18n_;
    wxTextCtrl* text_ = nullptr;
    std::string url_;
};

// يسأل عن رابط؛ "" إن ألغى المستخدم.
std::string askForUrl(wxWindow* parent, const ump::I18n& i18n);

// يطبّع ما كتبه المستخدم: يشيل المسافات وعلامات التنصيص، ويضيف https://
// لرابط بلا بروتوكول. مسار الملف المحلي يرجع كما هو. "" إن لم يصلح.
std::string normalizeStreamUrl(const std::string& text);

namespace ump {
class Settings;
}

// قائمة علامات الملف المفتوح (gui/bookmarks_dialog.py): Enter ينتقل إلى
// المحددة ويغلق النافذة، وF2 يسمّيها، وDelete يحذفها وحدها.
class BookmarksDialog : public wxDialog {
public:
    using Announce = std::function<void(const std::string&)>;
    BookmarksDialog(wxWindow* parent, ump::Settings& settings, const ump::I18n& i18n,
                    std::string path, double selectNear, Announce announce);
    // العلامة المختارة بعد الإغلاق بـ wxID_OK.
    double chosenAt() const { return chosenAt_; }
    std::string chosenName() const { return chosenName_; }

private:
    void refresh(int select);
    int selected() const;
    void go();
    void rename();
    void remove();
    void onCharHook(wxKeyEvent& event);

    ump::Settings& settings_;
    const ump::I18n& i18n_;
    std::string path_;
    Announce announce_;
    wxListBox* list_ = nullptr;
    wxButton* goButton_ = nullptr;
    wxButton* renameButton_ = nullptr;
    wxButton* deleteButton_ = nullptr;
    std::vector<std::pair<double, std::string>> entries_;
    double chosenAt_ = 0.0;
    std::string chosenName_;
};

// نص العلامة في القوائم والإعلانات: «الاسم عند الوقت» أو «علامة عند الوقت».
std::string bookmarkLabel(const ump::I18n& i18n, double at, const std::string& name);

// format_time في gui/format_utils.py.
std::string formatClock(double seconds);

// تحرير قائمة التشغيل الحالية مباشرة، كما في PlaylistDialog: كل عملية تُطبَّق
// فورًا، والأوامر كلها بلوحة المفاتيح من القائمة نفسها، والأزرار لنفس الأوامر.
class PlaylistDialog : public wxDialog {
public:
    PlaylistDialog(wxWindow* parent, PlaylistHost& host);
    // رقم العنصر المطلوب تشغيله بعد الإغلاق بـ wxID_OK، أو -1.
    int playRequested() const { return playRequested_; }

private:
    void refresh(int select);
    void refreshButtons();
    int selected() const;
    void announce(const std::string& text);
    void afterAdd(std::size_t added);

    void onCharHook(wxKeyEvent& event);
    void onListKey(wxKeyEvent& event);
    void onPlay();
    void onRemove();
    void move(int step);
    void onAddFiles();
    void onAddFolder();
    void onAddUrl();
    void onClear();
    void onSave();
    void onOpenPlaylist();

    PlaylistHost& host_;
    const ump::I18n& i18n_;
    wxListBox* list_ = nullptr;
    std::map<std::string, wxButton*> buttons_;
    int playRequested_ = -1;
};
