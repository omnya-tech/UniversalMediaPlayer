#pragma once

#include <wx/wx.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/i18n.h"
#include "core/radio_library.h"

namespace ump {
class Settings;
}

// ما تحتاجه نوافذ الراديو من النافذة الرئيسية (RadioMixin في النسخة البايثون).
class RadioHost {
public:
    virtual ~RadioHost() = default;
    virtual ump::I18n& radioI18n() = 0;
    virtual ump::Settings& radioSettings() = 0;
    virtual ump::RadioLibrary& radioStations() = 0;
    // رابط البث المسموع الآن، أو "".
    virtual std::string radioLiveUrl() const = 0;
    // المحطة تُسمع الآن أو تُفتح.
    virtual bool radioIsPlaying(const std::string& url) const = 0;
    // ring: القائمة التي شُغّلت منها، فيتنقل فيها Page Down وPage Up.
    virtual void radioPlay(const ump::RadioStation& station, const std::vector<ump::RadioStation>& ring) = 0;
    virtual void radioStopPlayback() = 0;
    // يوقف المسموعة أيًّا كانت ويعلن ذلك.
    virtual void radioStopCurrent() = 0;
    virtual void radioCopyLink(const ump::RadioStation& station) = 0;
    virtual void radioAnnounce(const std::string& text) = 0;
    virtual void radioNotPorted(const std::string& feature) = 0;
    // متتبع الروابط: يبدأ الفحص في الخلفية (false لو فحص آخر يعمل)، ومراحله
    // تصل لمستمع واحد (نافذة المتتبع وهي مفتوحة).
    virtual bool radioStartCheck(bool automatic) = 0;
    virtual bool radioCheckRunning() const = 0;
    virtual void radioSetProgressListener(std::function<void(const std::string&)> listener) = 0;
    virtual void radioOpenTracker() = 0;
    // محطات الحفظ في الخلفية (الرجوع في البث ولو لم تُسمع).
    virtual bool radioIsBackground(const std::string& url) const = 0;
    virtual void radioToggleBackground(const ump::RadioStation& station) = 0;
};

// سطر المحطة: الاسم ثم البلد والصيغة والجودة، و«لا تعمل» إن كانت.
std::string stationLabel(const ump::I18n& i18n, const ump::RadioStation& station, bool showCountry = true);

// نافذة الراديو (gui/radio_dialog.py): محطات كل البلاد أو بلد أو مجال، بلا بحث.
// اختيار بلد لأول مرة يضيف محطاته من الدليل، وبعدها تُفتح فورًا وبلا إنترنت.
class RadioDialog : public wxDialog {
public:
    RadioDialog(wxWindow* parent, RadioHost& host);
    ~RadioDialog() override;

private:
    void fillCountries(const std::string& select);
    std::string selectedCountry() const;
    std::string selectedCategory() const;
    std::string selectedKind() const;
    std::string currentCode() const;
    void syncFilterControls();
    void refreshCountryListInBackground();
    void showSelection();
    void showCountry(const std::string& code);
    void applyLoaded(int token, const std::string& code, bool failed, const std::vector<ump::RadioStation>& stations);
    std::string countryTitle(const std::string& code) const;
    void fillStations(const std::string& code, const std::string& selectUuid = {});
    void refreshFavorites(int select = 0);
    void refreshButtons();
    void refreshPlayButtons();
    const ump::RadioStation* selectedStation() const;
    const ump::RadioStation* selectedFavorite() const;
    void play(const ump::RadioStation* station, const std::vector<ump::RadioStation>& ring);
    void playOrStop(const ump::RadioStation* station, const std::vector<ump::RadioStation>& ring);
    void addFavorite();
    void removeFavorite();
    void removeStation();
    void openSearch();
    void say(const std::string& text);
    void onCharHook(wxKeyEvent& event);

    RadioHost& host_;
    ump::I18n& i18n_;
    ump::Settings& settings_;
    ump::RadioLibrary& library_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<ump::RadioStation> stations_;
    std::vector<ump::RadioStation> favorites_;
    std::vector<std::string> countryCodes_;
    std::vector<std::string> categoryIds_;
    int loadToken_ = 0;
    std::string pendingCode_;
    wxTimer settleTimer_;
    wxTimer watchTimer_;

    wxChoice* categoryChoice_ = nullptr;
    wxChoice* countryChoice_ = nullptr;
    wxChoice* kindChoice_ = nullptr;
    wxStaticText* status_ = nullptr;
    wxListBox* stationsList_ = nullptr;
    wxListBox* favoritesList_ = nullptr;
    wxButton* playButton_ = nullptr;
    wxButton* addFavoriteButton_ = nullptr;
    wxButton* removeStationButton_ = nullptr;
    wxButton* backgroundButton_ = nullptr;
    wxButton* copyLinkButton_ = nullptr;
    wxButton* playFavoriteButton_ = nullptr;
    wxButton* removeFavoriteButton_ = nullptr;
    wxButton* searchButton_ = nullptr;
    wxButton* stopCurrentButton_ = nullptr;
    wxButton* trackerButton_ = nullptr;
};

// البحث عن محطة في كل الأدلة معًا (gui/radio_search_dialog.py).
class RadioSearchDialog : public wxDialog {
public:
    RadioSearchDialog(wxWindow* parent, RadioHost& host, const std::string& initialText = {});
    ~RadioSearchDialog() override;

private:
    std::vector<std::string> selectedSources() const;
    void search();
    void showResults(int token, bool failed, const std::vector<ump::RadioStation>& stations,
                     const std::vector<std::string>& failedSources);
    std::string label(const ump::RadioStation& station) const;
    const ump::RadioStation* selected() const;
    void relabelSelected();
    void play(const ump::RadioStation* station);
    void playOrStop(const ump::RadioStation* station);
    void refreshPlayButton();
    bool addToLibrary(const ump::RadioStation& station);
    void addToMine();
    void addFavorite();
    void refreshButtons();
    void say(const std::string& text);
    void onCharHook(wxKeyEvent& event);

    RadioHost& host_;
    ump::I18n& i18n_;
    ump::Settings& settings_;
    ump::RadioLibrary& library_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    std::vector<ump::RadioStation> results_;
    std::vector<std::string> sourceIds_;
    std::string resultsLabel_;
    int token_ = 0;
    wxTimer watchTimer_;

    wxTextCtrl* searchText_ = nullptr;
    wxChoice* sourceChoice_ = nullptr;
    wxButton* searchButton_ = nullptr;
    wxStaticText* status_ = nullptr;
    wxListBox* resultsList_ = nullptr;
    wxButton* playButton_ = nullptr;
    wxButton* addButton_ = nullptr;
    wxButton* favoriteButton_ = nullptr;
    wxButton* copyButton_ = nullptr;
};
