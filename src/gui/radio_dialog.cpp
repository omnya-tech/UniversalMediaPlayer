#include "gui/radio_dialog.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <set>
#include <thread>
#include <tuple>

#include "gui/button_icons.h"
#include "app/settings.h"
#include "core/arabic_text.h"
#include "core/radio_categories.h"
#include "core/radio_links.h"
#include "core/radio_query.h"
#include "core/radio_sources.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

// قائمة بلاد الدليل تُحدَّث كل شهر
constexpr double kCountriesMaxAge = 30 * 86400.0;
// انتظار استقرار قائمة البلاد قبل التحميل
constexpr int kCountrySettleMs = 700;
// زر التشغيل يتبع حالة المشغّل
constexpr int kPlayStateCheckMs = 600;

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// عمل في خيط بالخلفية، ونتيجته تصل للواجهة بعده ما دامت النافذة مفتوحة.
template <typename Result>
void inBackground(const std::shared_ptr<bool>& alive, std::function<Result()> work,
                  std::function<void(const Result&)> done) {
    std::thread([alive, work = std::move(work), done = std::move(done)] {
        Result result = work();
        if (wxTheApp) {
            wxTheApp->CallAfter([alive, done, result] {
                if (*alive) {
                    done(result);
                }
            });
        }
    }).detach();
}

void setLabelIfChanged(wxButton* button, const std::string& text, const char* icon = nullptr) {
    if (button->GetLabel() != wxU8(text)) {
        button->SetLabel(wxU8(text));
        if (icon) {
            button_icons::setIcon(button, icon);
        }
        button->GetParent()->Layout();
    }
}

}  // namespace

std::string stationLabel(const ump::I18n& i18n, const ump::RadioStation& station, bool showCountry) {
    std::vector<std::string> details{station.name};
    if (showCountry && !station.countrycode.empty()) {
        details.push_back(ump::countryName(station.countrycode, i18n.language(), station.country));
    }
    std::vector<std::string> quality;
    if (!station.codec.empty()) {
        quality.push_back(station.codec);
    }
    if (station.bitrate) {
        quality.push_back(i18n.format("radio_bitrate", {{"bitrate", std::to_string(station.bitrate)}}));
    }
    if (!quality.empty()) {
        details.push_back(ump::arabic::join(quality));
    }
    if (!station.ok) {
        details.push_back(i18n.t("radio_not_working"));
    }
    return ump::arabic::join(details, i18n.t("list_separator"));
}

// ===================================================================== نافذة الراديو

RadioDialog::RadioDialog(wxWindow* parent, RadioHost& host)
    : wxDialog(parent, wxID_ANY, wxU8(host.radioI18n().t("radio_dialog_title")), wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      host_(host),
      i18n_(host.radioI18n()),
      settings_(host.radioSettings()),
      library_(host.radioStations()) {
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    // المجال من كل البلاد؛ «حسب البلد» يعرض البلد المختار، ونوعه يقيّده
    sizer->Add(new wxStaticText(panel, wxID_ANY, t("radio_category_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    wxArrayString categoryLabels;
    categoryLabels.Add(t("radio_category_all"));
    categoryIds_.push_back({});
    for (const auto& category : ump::radio_categories::categories()) {
        categoryIds_.push_back(category.id);
        categoryLabels.Add(wxU8(i18n_.t("radio_category_" + category.id)));
    }
    categoryChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, categoryLabels);
    categoryChoice_->SetName(t("radio_category_label"));
    sizer->Add(categoryChoice_, 0, wxEXPAND | wxALL, 10);
    sizer->Add(new wxStaticText(panel, wxID_ANY, t("radio_country_label")), 0, wxLEFT | wxRIGHT, 10);
    countryChoice_ = new wxChoice(panel, wxID_ANY);
    countryChoice_->SetName(t("radio_country_label"));
    sizer->Add(countryChoice_, 0, wxEXPAND | wxALL, 10);
    sizer->Add(new wxStaticText(panel, wxID_ANY, t("radio_kind_label")), 0, wxLEFT | wxRIGHT, 10);
    wxArrayString kindLabels;
    for (const auto& kind : ump::radio_categories::kinds()) {
        kindLabels.Add(wxU8(i18n_.t("radio_kind_" + kind)));
    }
    kindChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, kindLabels);
    kindChoice_->SetName(t("radio_kind_label"));
    sizer->Add(kindChoice_, 0, wxEXPAND | wxALL, 10);
    status_ = new wxStaticText(panel, wxID_ANY, wxEmptyString);
    sizer->Add(status_, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("radio_stations_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    stationsList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(560, 260), 0, nullptr, wxLB_SINGLE);
    stationsList_->SetName(t("radio_stations_label"));
    sizer->Add(stationsList_, 1, wxEXPAND | wxALL, 10);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    playButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_play"));
    addFavoriteButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_add_favorite"));
    removeStationButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_remove_station"));
    backgroundButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_background"));
    copyLinkButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_copy_link"));
    for (wxButton* button :
         {playButton_, addFavoriteButton_, removeStationButton_, backgroundButton_, copyLinkButton_}) {
        row->Add(button, 0, wxRIGHT, 6);
    }
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("radio_favorites_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    favoritesList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(560, 120), 0, nullptr, wxLB_SINGLE);
    favoritesList_->SetName(t("radio_favorites_label"));
    sizer->Add(favoritesList_, 1, wxEXPAND | wxALL, 10);
    row = new wxBoxSizer(wxHORIZONTAL);
    playFavoriteButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_play_favorite"));
    removeFavoriteButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_remove_favorite"));
    row->Add(playFavoriteButton_, 0, wxRIGHT, 6);
    row->Add(removeFavoriteButton_, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);

    auto* hint = new wxStaticText(panel, wxID_ANY, t("radio_hint"));
    hint->Wrap(560);
    sizer->Add(hint, 0, wxALL, 10);
    row = new wxBoxSizer(wxHORIZONTAL);
    searchButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_search_all"));
    // يوقف المسموعة أيًّا كانت، ولو لم تكن المحددة في القائمتين
    stopCurrentButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_stop_current"));
    trackerButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_tracker"));
    for (wxButton* button : {searchButton_, stopCurrentButton_, trackerButton_}) {
        row->Add(button, 0, wxRIGHT, 6);
    }
    auto* closeButton = new wxButton(panel, wxID_CANCEL, t("btn_close"));
    button_icons::decorate({{playButton_, "play"}, {addFavoriteButton_, "favorite"}, {removeStationButton_, "delete"},
                            {backgroundButton_, "clock"}, {copyLinkButton_, "link"}, {playFavoriteButton_, "play"},
                            {removeFavoriteButton_, "remove"}, {searchButton_, "search"}, {stopCurrentButton_, "stop"},
                            {closeButton, "clear"}});
    row->Add(closeButton, 0);
    sizer->Add(row, 0, wxALIGN_RIGHT | wxALL, 10);

    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(outer);
    CenterOnParent();
    SetEscapeId(wxID_CANCEL);

    countryChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("radio_country", selectedCountry());
        settings_.save();
        showSelection();
    });
    categoryChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        const std::string category = selectedCategory();
        if (category.empty()) {
            settings_.setNull("radio_category");
        } else {
            settings_.setText("radio_category", category);
        }
        settings_.save();
        syncFilterControls();
        showSelection();
    });
    kindChoice_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("radio_kind", selectedKind());
        settings_.save();
        fillStations(currentCode());
        host_.radioAnnounce(toU8(stationsList_->GetName()));
    });
    playButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { playOrStop(selectedStation(), stations_); });
    stationsList_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { play(selectedStation(), stations_); });
    playFavoriteButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { playOrStop(selectedFavorite(), favorites_); });
    favoritesList_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { play(selectedFavorite(), favorites_); });
    addFavoriteButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { addFavorite(); });
    removeStationButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { removeStation(); });
    removeFavoriteButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { removeFavorite(); });
    // الرجوع في البث: محطة تُحفظ ولو لم تُسمع
    backgroundButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (const auto* station = selectedStation()) {
            const auto copy = *station;
            host_.radioToggleBackground(copy);
            refreshButtons();
        }
    });
    trackerButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        host_.radioOpenTracker();
        // المتتبع ربما غيّر المحطات أو أضاف
        fillStations(currentCode());
        refreshFavorites(std::max(0, favoritesList_->GetSelection()));
        trackerButton_->SetFocus();
    });
    stationsList_->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { refreshButtons(); });
    favoritesList_->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { refreshButtons(); });
    copyLinkButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (const auto* station = selectedStation()) {
            host_.radioCopyLink(*station);
        }
    });
    searchButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { openSearch(); });
    stopCurrentButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        host_.radioStopCurrent();
        refreshButtons();
    });
    Bind(wxEVT_CHAR_HOOK, &RadioDialog::onCharHook, this);
    settleTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { showCountry(pendingCode_); });
    watchTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { refreshPlayButtons(); });
    watchTimer_.Start(kPlayStateCheckMs);

    std::string country = settings_.text("radio_country", ump::RadioLibrary::kWorld);
    fillCountries(country.empty() ? ump::RadioLibrary::kWorld : country);
    const std::string category = settings_.text("radio_category", "");
    const auto categoryIt = std::find(categoryIds_.begin(), categoryIds_.end(), category);
    categoryChoice_->SetSelection(categoryIt == categoryIds_.end() ? 0
                                                                   : static_cast<int>(categoryIt - categoryIds_.begin()));
    const auto& kinds = ump::radio_categories::kinds();
    const auto kindIt = std::find(kinds.begin(), kinds.end(), settings_.text("radio_kind", "all"));
    kindChoice_->SetSelection(kindIt == kinds.end() ? 0 : static_cast<int>(kindIt - kinds.begin()));
    syncFilterControls();
    refreshFavorites();
    showCountry(currentCode());
    refreshCountryListInBackground();
    if (countryChoice_->IsEnabled()) {
        countryChoice_->SetFocus();
    } else {
        categoryChoice_->SetFocus();
    }
}

RadioDialog::~RadioDialog() {
    *alive_ = false;
    settleTimer_.Stop();
    watchTimer_.Stop();
}

// ------------------------------------------------------------------ البلاد

void RadioDialog::fillCountries(const std::string& select) {
    // «كل البلاد»، ثم مجموعات المصادر، ثم البلاد بأسمائها بلغة البرنامج، مرتبة
    const auto [countries, when] = library_.countries();
    std::map<std::string, std::pair<std::string, long long>> entries;
    for (const auto& [code, name, count] : countries) {
        entries.emplace(code, std::make_pair(name, count));
    }
    for (const auto& [code, name] : library_.libraryCountries()) {
        entries.emplace(code, std::make_pair(name, 0LL));
    }
    std::vector<std::tuple<std::string, std::string, std::string>> items;
    for (const auto& [code, entry] : entries) {
        std::string label = ump::countryName(code, i18n_.language(), entry.first);
        if (entry.second) {
            label = i18n_.format("radio_country_item", {{"country", label}, {"count", std::to_string(entry.second)}});
        }
        items.emplace_back(ump::arabic::foldCase(label), code, label);
    }
    std::sort(items.begin(), items.end());
    countryCodes_.clear();
    wxArrayString labels;
    countryCodes_.push_back(ump::RadioLibrary::kWorld);
    labels.Add(wxU8(i18n_.t("radio_all_countries")));
    for (const auto& source : ump::radio_sources::collections()) {
        countryCodes_.push_back(ump::radio_sources::collectionKey(source));
        labels.Add(wxU8(i18n_.t("radio_collection_" + source)));
    }
    for (const auto& [key, code, label] : items) {
        countryCodes_.push_back(code);
        labels.Add(wxU8(label));
    }
    countryChoice_->Set(labels);
    const auto found = std::find(countryCodes_.begin(), countryCodes_.end(), select);
    countryChoice_->SetSelection(found == countryCodes_.end() ? 0 : static_cast<int>(found - countryCodes_.begin()));
}

std::string RadioDialog::selectedCountry() const {
    const int index = countryChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(countryCodes_.size()) ? countryCodes_[static_cast<std::size_t>(index)]
                                                                       : ump::RadioLibrary::kWorld;
}

std::string RadioDialog::selectedCategory() const {
    const int index = categoryChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(categoryIds_.size()) ? categoryIds_[static_cast<std::size_t>(index)]
                                                                      : std::string();
}

std::string RadioDialog::selectedKind() const {
    const auto& kinds = ump::radio_categories::kinds();
    const int index = kindChoice_->GetSelection();
    return index >= 0 && index < static_cast<int>(kinds.size()) ? kinds[static_cast<std::size_t>(index)] : "all";
}

std::string RadioDialog::currentCode() const {
    // المجال من كل البلاد («#quran») إن اختير، وإلا البلد
    const std::string category = selectedCategory();
    return category.empty() ? selectedCountry() : ump::radio_categories::categoryKey(category);
}

void RadioDialog::syncFilterControls() {
    const bool byCountry = selectedCategory().empty();
    countryChoice_->Enable(byCountry);
    kindChoice_->Enable(byCountry);
}

void RadioDialog::refreshCountryListInBackground() {
    if (nowSeconds() - library_.countries().second < kCountriesMaxAge) {
        return;
    }
    inBackground<std::vector<ump::RadioCountry>>(
        alive_,
        [] {
            try {
                return ump::radio_sources::countries();
            } catch (const std::exception&) {
                return std::vector<ump::RadioCountry>();
            }
        },
        [this](const std::vector<ump::RadioCountry>& countries) {
            if (countries.empty()) {
                return;
            }
            library_.setCountries(countries, nowSeconds());
            library_.save();
            fillCountries(selectedCountry());
        });
}

void RadioDialog::showSelection() {
    const std::string code = currentCode();
    if (library_.isLoaded(code)) {
        showCountry(code);
        return;
    }
    // الأسهم تمر على البلاد: التحميل بعد أن يستقر الاختيار
    pendingCode_ = code;
    settleTimer_.StartOnce(kCountrySettleMs);
}

// ------------------------------------------------------------------ المحطات

void RadioDialog::showCountry(const std::string& code) {
    if (code != currentCode()) {
        return;
    }
    const int token = ++loadToken_;
    fillStations(code);
    if (library_.isLoaded(code)) {
        return;
    }
    status_->SetLabel(wxU8(i18n_.format("radio_loading", {{"country", countryTitle(code)}})));
    using Loaded = std::pair<bool, std::vector<ump::RadioStation>>;
    inBackground<Loaded>(
        alive_,
        [code] {
            try {
                return Loaded{false, code == ump::RadioLibrary::kWorld ? ump::radio_sources::worldTop()
                                                                      : ump::radio_sources::byCountry(code)};
            } catch (const std::exception&) {
                return Loaded{true, {}};
            }
        },
        [this, token, code](const Loaded& loaded) { applyLoaded(token, code, loaded.first, loaded.second); });
}

void RadioDialog::applyLoaded(int token, const std::string& code, bool failed,
                              const std::vector<ump::RadioStation>& stations) {
    if (failed) {
        if (token == loadToken_) {
            status_->SetLabel(wxU8(i18n_.t("radio_load_error")));
            host_.radioAnnounce(i18n_.t("radio_load_error"));
        }
        return;
    }
    library_.add(stations);
    library_.markLoaded(code, nowSeconds());
    library_.save();
    if (token != loadToken_) {
        return;
    }
    fillStations(code);
    status_->SetLabel(wxEmptyString);
    host_.radioAnnounce(i18n_.format(
        "radio_loaded", {{"country", countryTitle(code)},
                         {"stations", i18n_.countPhrase("count_stations", static_cast<long long>(stations_.size()))}}));
}

std::string RadioDialog::countryTitle(const std::string& code) const {
    if (code == ump::RadioLibrary::kWorld) {
        return i18n_.t("radio_all_countries");
    }
    if (const auto* category = ump::radio_categories::keyCategory(code)) {
        return i18n_.t("radio_category_" + category->id);
    }
    const auto found = std::find(countryCodes_.begin(), countryCodes_.end(), code);
    return found == countryCodes_.end()
               ? code
               : toU8(countryChoice_->GetString(static_cast<unsigned int>(found - countryCodes_.begin())));
}

void RadioDialog::fillStations(const std::string& code, const std::string& selectUuid) {
    const auto* previous = selectedStation();
    const std::string wanted = !selectUuid.empty() ? selectUuid : (previous ? previous->uuid : std::string());
    auto stations = library_.stations(code);
    const auto* category = ump::radio_categories::keyCategory(code);
    const std::string kind = selectedKind();
    if (!category && kind != "all") {
        stations.erase(std::remove_if(stations.begin(), stations.end(),
                                      [&](const auto& s) { return !ump::radio_categories::ofKind(s, kind); }),
                       stations.end());
    }
    // نسخ الإذاعة الواحدة: الأثبت رابطًا وحده، والمفضلة والمسموعة الآن تبقى هي
    if (settings_.flag("radio_merge_copies", true)) {
        std::set<std::string> keep;
        for (const auto& favorite : library_.favorites()) {
            keep.insert(favorite.uuid);
        }
        const std::string playing = host_.radioLiveUrl();
        for (const auto& station : stations) {
            if (!playing.empty() && station.url == playing) {
                keep.insert(station.uuid);
            }
        }
        stations_ = ump::radio_links::collapse(stations, keep, settings_.text("radio_link_preference", "stable"));
    } else {
        stations_ = std::move(stations);
    }
    const bool showCountry = code == ump::RadioLibrary::kWorld || category != nullptr;
    wxArrayString labels;
    for (const auto& station : stations_) {
        labels.Add(wxU8(stationLabel(i18n_, station, showCountry)));
    }
    stationsList_->Set(labels);
    // العدد في اسم القائمة: يُقرأ مع أول محطة
    stationsList_->SetName(wxU8(i18n_.t("radio_stations_label") + " " +
                                i18n_.countPhrase("count_stations", static_cast<long long>(stations_.size()))));
    if (!stations_.empty()) {
        int index = 0;
        for (std::size_t i = 0; i < stations_.size(); ++i) {
            if (!wanted.empty() && stations_[i].uuid == wanted) {
                index = static_cast<int>(i);
                break;
            }
        }
        stationsList_->SetSelection(index);
    }
    refreshButtons();
}

void RadioDialog::refreshFavorites(int select) {
    favorites_ = library_.favorites();
    wxArrayString labels;
    for (const auto& station : favorites_) {
        labels.Add(wxU8(stationLabel(i18n_, station)));
    }
    favoritesList_->Set(labels);
    if (!favorites_.empty()) {
        favoritesList_->SetSelection(std::clamp(select, 0, static_cast<int>(favorites_.size()) - 1));
    }
    refreshButtons();
}

const ump::RadioStation* RadioDialog::selectedStation() const {
    const int index = stationsList_->GetSelection();
    return index >= 0 && index < static_cast<int>(stations_.size()) ? &stations_[static_cast<std::size_t>(index)]
                                                                   : nullptr;
}

const ump::RadioStation* RadioDialog::selectedFavorite() const {
    const int index = favoritesList_->GetSelection();
    return index >= 0 && index < static_cast<int>(favorites_.size()) ? &favorites_[static_cast<std::size_t>(index)]
                                                                    : nullptr;
}

void RadioDialog::refreshButtons() {
    const bool hasStation = selectedStation() != nullptr;
    const bool hasFavorite = selectedFavorite() != nullptr;
    for (wxButton* button :
         {playButton_, addFavoriteButton_, removeStationButton_, backgroundButton_, copyLinkButton_}) {
        button->Enable(hasStation);
    }
    playFavoriteButton_->Enable(hasFavorite);
    removeFavoriteButton_->Enable(hasFavorite);
    const auto* station = selectedStation();
    setLabelIfChanged(backgroundButton_, i18n_.t(station && host_.radioIsBackground(station->url)
                                                     ? "radio_btn_background_stop"
                                                     : "radio_btn_background"));
    refreshPlayButtons();
}

void RadioDialog::refreshPlayButtons() {
    // «تشغيل» يصير «إيقاف» حين تكون المحطة المحددة هي المسموعة
    stopCurrentButton_->Enable(!host_.radioLiveUrl().empty());
    const auto* station = selectedStation();
    const bool playing = station && host_.radioIsPlaying(station->url);
    setLabelIfChanged(playButton_, i18n_.t(playing ? "radio_btn_stop" : "radio_btn_play"), playing ? "stop" : "play");
    const auto* favorite = selectedFavorite();
    const bool favoritePlaying = favorite && host_.radioIsPlaying(favorite->url);
    setLabelIfChanged(playFavoriteButton_, i18n_.t(favoritePlaying ? "radio_btn_stop" : "radio_btn_play_favorite"),
                      favoritePlaying ? "stop" : "play");
}

void RadioDialog::play(const ump::RadioStation* station, const std::vector<ump::RadioStation>& ring) {
    if (station) {
        const ump::RadioStation copy = *station;
        host_.radioPlay(copy, ring);
    }
}

void RadioDialog::playOrStop(const ump::RadioStation* station, const std::vector<ump::RadioStation>& ring) {
    if (!station) {
        return;
    }
    if (host_.radioIsPlaying(station->url)) {
        const std::string name = station->name;
        host_.radioStopPlayback();
        say(i18n_.format("radio_stopped", {{"name", name}}));
    } else {
        play(station, ring);
    }
    refreshPlayButtons();
}

void RadioDialog::say(const std::string& text) {
    status_->SetLabel(wxU8(text));
    host_.radioAnnounce(text);
}

void RadioDialog::addFavorite() {
    const auto* station = selectedStation();
    if (!station) {
        return;
    }
    const std::string name = station->name;
    if (library_.isFavorite(station->uuid)) {
        say(i18n_.format("radio_already_favorite", {{"name", name}}));
        return;
    }
    library_.setFavorite(station->uuid, true);
    library_.save();
    refreshFavorites(static_cast<int>(library_.favorites().size()) - 1);
    say(i18n_.format("radio_added_favorite", {{"name", name}}));
}

void RadioDialog::removeFavorite() {
    const int index = favoritesList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(favorites_.size())) {
        return;
    }
    const auto station = favorites_[static_cast<std::size_t>(index)];
    library_.setFavorite(station.uuid, false);
    library_.save();
    refreshFavorites(index);
    say(i18n_.format("radio_removed_favorite", {{"name", station.name}}));
}

void RadioDialog::removeStation() {
    const int index = stationsList_->GetSelection();
    if (index < 0 || index >= static_cast<int>(stations_.size())) {
        return;
    }
    const auto station = stations_[static_cast<std::size_t>(index)];
    const std::string following = static_cast<std::size_t>(index) + 1 < stations_.size()
                                      ? stations_[static_cast<std::size_t>(index) + 1].uuid
                                      : std::string();
    library_.remove(station.uuid);
    library_.save();
    fillStations(currentCode(), following);
    refreshFavorites(std::max(0, favoritesList_->GetSelection()));
    say(i18n_.format("radio_removed_station", {{"name", station.name}}));
}

void RadioDialog::openSearch() {
    {
        RadioSearchDialog dialog(this, host_);
        dialog.ShowModal();
    }
    // البحث ربما أضاف محطات أو مفضلة
    fillStations(currentCode());
    refreshFavorites(std::max(0, favoritesList_->GetSelection()));
    searchButton_->SetFocus();
}

void RadioDialog::onCharHook(wxKeyEvent& event) {
    // الإنتر وDelete على القائمتين يصلان هنا قبل أن يأخذهما ويندوز لنفسه
    const int key = event.GetKeyCode();
    wxWindow* focused = FindFocus();
    const bool enter = key == WXK_RETURN || key == WXK_NUMPAD_ENTER;
    const bool del = key == WXK_DELETE || key == WXK_NUMPAD_DELETE;
    if (enter && focused == stationsList_) {
        play(selectedStation(), stations_);
    } else if (enter && focused == favoritesList_) {
        play(selectedFavorite(), favorites_);
    } else if (del && focused == stationsList_) {
        removeStation();
    } else if (del && focused == favoritesList_) {
        removeFavorite();
    } else if (key == 'C' && event.ControlDown() && !event.AltDown() &&
               (focused == stationsList_ || focused == favoritesList_)) {
        // Ctrl+C على محطة ينسخ رابط بثها
        const auto* station = focused == stationsList_ ? selectedStation() : selectedFavorite();
        if (station) {
            host_.radioCopyLink(*station);
        }
    } else {
        event.Skip();
    }
}

// ===================================================================== البحث

RadioSearchDialog::RadioSearchDialog(wxWindow* parent, RadioHost& host, const std::string& initialText)
    : wxDialog(parent, wxID_ANY, wxU8(host.radioI18n().t("radio_search_title")), wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      host_(host),
      i18n_(host.radioI18n()),
      settings_(host.radioSettings()),
      library_(host.radioStations()),
      resultsLabel_(host.radioI18n().t("tracker_results_label")) {
    const auto t = [this](const char* key) { return wxU8(i18n_.t(key)); };
    auto* panel = new wxPanel(this);
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("radio_search_label")), 0, wxLEFT | wxTOP | wxRIGHT, 10);
    searchText_ = new wxTextCtrl(panel, wxID_ANY, wxU8(initialText), wxDefaultPosition, wxDefaultSize,
                                 wxTE_PROCESS_ENTER);
    searchText_->SetName(t("radio_search_label"));
    sizer->Add(searchText_, 0, wxEXPAND | wxALL, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, t("radio_search_source_label")), 0, wxLEFT | wxRIGHT, 10);
    // الأدلة المستعملة وحدها (إعدادات الراديو)
    wxArrayString sourceLabels;
    sourceLabels.Add(t("radio_search_all_sources"));
    sourceIds_.push_back({});
    const auto chosen = settings_.textList("radio_sources");
    for (const auto& source : ump::radio_sources::sources()) {
        if (!settings_.hasList("radio_sources") || chosen.empty() ||
            std::find(chosen.begin(), chosen.end(), source) != chosen.end()) {
            sourceIds_.push_back(source);
            sourceLabels.Add(wxU8(ump::radio_sources::sourceName(source)));
        }
    }
    if (sourceIds_.size() == 1) {  // اختيار لا يعرفه هذا الإصدار: كلها
        for (const auto& source : ump::radio_sources::sources()) {
            sourceIds_.push_back(source);
            sourceLabels.Add(wxU8(ump::radio_sources::sourceName(source)));
        }
    }
    sourceChoice_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, sourceLabels);
    sourceChoice_->SetSelection(0);
    sourceChoice_->SetName(t("radio_search_source_label"));
    sizer->Add(sourceChoice_, 0, wxEXPAND | wxALL, 10);

    searchButton_ = new wxButton(panel, wxID_ANY, t("tracker_btn_search"));
    sizer->Add(searchButton_, 0, wxLEFT | wxRIGHT, 10);
    status_ = new wxStaticText(panel, wxID_ANY, wxEmptyString);
    sizer->Add(status_, 0, wxEXPAND | wxALL, 10);

    sizer->Add(new wxStaticText(panel, wxID_ANY, wxU8(resultsLabel_)), 0, wxLEFT | wxRIGHT, 10);
    resultsList_ = new wxListBox(panel, wxID_ANY, wxDefaultPosition, wxSize(620, 280), 0, nullptr, wxLB_SINGLE);
    resultsList_->SetName(wxU8(resultsLabel_));
    sizer->Add(resultsList_, 1, wxEXPAND | wxALL, 10);

    auto* row = new wxBoxSizer(wxHORIZONTAL);
    playButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_play"));
    addButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_add_mine"));
    favoriteButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_add_favorite"));
    copyButton_ = new wxButton(panel, wxID_ANY, t("radio_btn_copy_link"));
    for (wxButton* button : {playButton_, addButton_, favoriteButton_, copyButton_}) {
        row->Add(button, 0, wxRIGHT, 6);
    }
    sizer->Add(row, 0, wxLEFT | wxRIGHT, 10);

    auto* hint = new wxStaticText(panel, wxID_ANY, t("radio_search_hint"));
    hint->Wrap(620);
    sizer->Add(hint, 0, wxALL, 10);
    auto* closeButton = new wxButton(panel, wxID_CANCEL, t("btn_close"));
    button_icons::decorate({{searchButton_, "search"}, {playButton_, "play"}, {addButton_, "add"},
                            {favoriteButton_, "favorite"}, {copyButton_, "link"}, {closeButton, "clear"}});
    sizer->Add(closeButton, 0, wxALIGN_RIGHT | wxALL, 10);

    panel->SetSizer(sizer);
    auto* outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND);
    SetSizerAndFit(outer);
    CenterOnParent();
    SetEscapeId(wxID_CANCEL);

    searchText_->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { search(); });
    searchButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { search(); });
    playButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { playOrStop(selected()); });
    addButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { addToMine(); });
    favoriteButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { addFavorite(); });
    copyButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (const auto* station = selected()) {
            host_.radioCopyLink(*station);
        }
    });
    resultsList_->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { refreshButtons(); });
    resultsList_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { play(selected()); });
    Bind(wxEVT_CHAR_HOOK, &RadioSearchDialog::onCharHook, this);
    watchTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { refreshPlayButton(); });
    watchTimer_.Start(kPlayStateCheckMs);

    refreshButtons();
    searchText_->SetFocus();
    if (!ump::arabic::split(initialText).empty()) {
        CallAfter([this] { search(); });
    }
}

RadioSearchDialog::~RadioSearchDialog() {
    *alive_ = false;
    watchTimer_.Stop();
}

std::vector<std::string> RadioSearchDialog::selectedSources() const {
    const int index = std::max(0, sourceChoice_->GetSelection());
    if (index > 0 && index < static_cast<int>(sourceIds_.size())) {
        return {sourceIds_[static_cast<std::size_t>(index)]};
    }
    return {sourceIds_.begin() + 1, sourceIds_.end()};
}

void RadioSearchDialog::search() {
    const std::string text = ump::arabic::join(ump::arabic::split(toU8(searchText_->GetValue())));
    if (text.empty()) {
        searchText_->SetFocus();
        return;
    }
    const int token = ++token_;
    const auto sources = selectedSources();
    // محطاتي يُبحث فيها على الجهاز مع الأدلة
    const auto mine = library_.stations();
    searchButton_->Disable();
    say(i18n_.t("radio_searching"));
    struct Outcome {
        bool failed = false;
        ump::radio_sources::SearchResult result;
    };
    inBackground<Outcome>(
        alive_,
        [text, sources, mine] {
            Outcome outcome;
            try {
                outcome.result = ump::radio_sources::searchAll(text, sources, mine);
            } catch (const std::exception&) {
                outcome.failed = true;
            }
            return outcome;
        },
        [this, token](const Outcome& outcome) {
            showResults(token, outcome.failed, outcome.result.stations, outcome.result.failed);
        });
}

void RadioSearchDialog::showResults(int token, bool failed, const std::vector<ump::RadioStation>& stations,
                                    const std::vector<std::string>& failedSources) {
    if (token != token_) {
        return;
    }
    searchButton_->Enable();
    if (failed) {
        say(i18n_.t("radio_load_error"));
        searchText_->SetFocus();
        return;
    }
    results_ = stations;
    wxArrayString labels;
    for (const auto& station : results_) {
        labels.Add(wxU8(label(station)));
    }
    resultsList_->Set(labels);
    std::string missing;
    if (!failedSources.empty()) {
        std::vector<std::string> names;
        for (const auto& source : failedSources) {
            names.push_back(ump::radio_sources::sourceName(source));
        }
        missing = " " + i18n_.format("radio_search_failed_sources",
                                     {{"sources", ump::arabic::join(names, i18n_.t("list_separator"))}});
    }
    if (results_.empty()) {
        resultsList_->SetName(wxU8(resultsLabel_));
        refreshButtons();
        say(i18n_.t("radio_no_results") + missing);
        searchText_->SetFocus();
        return;
    }
    const std::string found = i18n_.format(
        "radio_found", {{"stations", i18n_.countPhrase("count_stations", static_cast<long long>(results_.size()))}});
    resultsList_->SetName(wxU8(resultsLabel_ + " " + found));
    resultsList_->SetSelection(0);
    refreshButtons();
    say(found + missing);
    resultsList_->SetFocus();
}

std::string RadioSearchDialog::label(const ump::RadioStation& station) const {
    const std::string source = station.source == ump::radio_sources::kManual
                                   ? i18n_.t("radio_source_manual")
                                   : ump::radio_sources::sourceName(station.source);
    std::string text = i18n_.format("radio_search_result",
                                    {{"station", stationLabel(i18n_, station)}, {"source", source}});
    if (library_.get(station.uuid)) {
        text = i18n_.format("tracker_already_mine", {{"station", text}});
    }
    return text;
}

const ump::RadioStation* RadioSearchDialog::selected() const {
    const int index = resultsList_->GetSelection();
    return index >= 0 && index < static_cast<int>(results_.size()) ? &results_[static_cast<std::size_t>(index)]
                                                                   : nullptr;
}

void RadioSearchDialog::relabelSelected() {
    const int index = resultsList_->GetSelection();
    if (index >= 0 && index < static_cast<int>(results_.size())) {
        resultsList_->SetString(static_cast<unsigned int>(index), wxU8(label(results_[static_cast<std::size_t>(index)])));
    }
}

void RadioSearchDialog::play(const ump::RadioStation* station) {
    if (station) {
        // Page Down وPage Up يتنقلان بعدها بين نتائج البحث
        const ump::RadioStation copy = *station;
        host_.radioPlay(copy, results_);
    }
}

void RadioSearchDialog::playOrStop(const ump::RadioStation* station) {
    if (!station) {
        return;
    }
    if (host_.radioIsPlaying(station->url)) {
        const std::string name = station->name;
        host_.radioStopPlayback();
        say(i18n_.format("radio_stopped", {{"name", name}}));
    } else {
        play(station);
    }
    refreshPlayButton();
}

void RadioSearchDialog::refreshPlayButton() {
    const auto* station = selected();
    const bool playing = station && host_.radioIsPlaying(station->url);
    setLabelIfChanged(playButton_, i18n_.t(playing ? "radio_btn_stop" : "radio_btn_play"), playing ? "stop" : "play");
}

bool RadioSearchDialog::addToLibrary(const ump::RadioStation& station) {
    if (library_.get(station.uuid)) {
        return false;
    }
    library_.add({station}, true);
    return true;
}

void RadioSearchDialog::addToMine() {
    const auto* station = selected();
    if (!station) {
        return;
    }
    const auto copy = *station;
    if (!addToLibrary(copy)) {
        say(i18n_.format("tracker_add_exists", {{"name", copy.name}}));
        return;
    }
    library_.save();
    relabelSelected();
    say(i18n_.format("tracker_added", {{"name", copy.name}}));
}

void RadioSearchDialog::addFavorite() {
    const auto* station = selected();
    if (!station) {
        return;
    }
    const auto copy = *station;
    if (library_.isFavorite(copy.uuid)) {
        say(i18n_.format("radio_already_favorite", {{"name", copy.name}}));
        return;
    }
    addToLibrary(copy);
    library_.setFavorite(copy.uuid, true);
    library_.save();
    relabelSelected();
    say(i18n_.format("radio_added_favorite", {{"name", copy.name}}));
}

void RadioSearchDialog::refreshButtons() {
    const bool hasResult = selected() != nullptr;
    for (wxButton* button : {playButton_, addButton_, favoriteButton_, copyButton_}) {
        button->Enable(hasResult);
    }
    refreshPlayButton();
}

void RadioSearchDialog::say(const std::string& text) {
    status_->SetLabel(wxU8(text));
    host_.radioAnnounce(text);
}

void RadioSearchDialog::onCharHook(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    wxWindow* focused = FindFocus();
    if (focused == resultsList_ && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER)) {
        play(selected());
    } else if (focused == resultsList_ && key == 'C' && event.ControlDown() && !event.AltDown()) {
        if (const auto* station = selected()) {
            host_.radioCopyLink(*station);
        }
    } else {
        event.Skip();
    }
}
