// إضافات الراديو: سجل ما أُذيع والتنبيه عند كلمة، والمفضلة السريعة، والمنبّه،
// وتوحيد علو صوت المحطات، وتصدير المحطات واستيرادها. جزء من MainWindow في
// ملف مستقل.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <thread>

#include "app/logging.h"
#include "app/paths.h"
#include "core/arabic_text.h"
#include "core/media_analysis.h"
#include "gui/main_window.h"

namespace {

namespace schedule = ump::radio_schedule;
namespace fs = std::filesystem;

constexpr std::size_t kMaxAired = 300;
constexpr int kLoudnessDelayMs = 40 * 1000;   // بعد أن يُحفظ من بث المحطة ما يكفي
constexpr double kLoudnessSampleSeconds = 30;
constexpr double kLoudnessTargetDb = -16;
constexpr double kLoudnessMaxCutDb = -9;
constexpr double kLoudnessMaxBoostDb = 6;
constexpr double kAlarmFadeSeconds = 60;
constexpr double kAlarmFadeFloor = 0.05;
constexpr int kAlarmTickMs = 500;

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

fs::path airedFile() { return ump::paths::appDataDir() / L"radio_aired.json"; }

std::string clockOf(const ump::I18n& i18n, double when) {
    const std::time_t value = static_cast<std::time_t>(when);
    std::tm moment{};
    localtime_s(&moment, &value);
    const int hour = moment.tm_hour % 12 ? moment.tm_hour % 12 : 12;
    char minute[8] = {};
    std::snprintf(minute, sizeof(minute), "%02d", moment.tm_min);
    return i18n.format("clock_time", {{"hour", std::to_string(hour)},
                                      {"minute", minute},
                                      {"period", i18n.t(moment.tm_hour < 12 ? "clock_am" : "clock_pm")}});
}

// العنوان كلام لا علامة وحدها («-»)
bool meaningful(const std::string& title) {
    return std::any_of(title.begin(), title.end(), [](unsigned char c) { return c >= 0x80 || std::isalnum(c); });
}

// كلمات التنبيه مفصولة بفاصلة عربية أو إنجليزية
std::vector<std::string> alertWords(const std::string& text) {
    std::vector<std::string> words;
    std::string current;
    const auto flush = [&] {
        const std::string word = ump::arabic::join(ump::arabic::split(current));
        if (!word.empty()) {
            words.push_back(ump::arabic::foldCase(word));
        }
        current.clear();
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == ',') {
            flush();
        } else if (text.compare(i, 2, "\xD8\x8C") == 0) {  // «،»
            flush();
            ++i;
        } else {
            current.push_back(text[i]);
        }
    }
    flush();
    return words;
}

double gainFor(double loudness) {
    const double delta = std::clamp(kLoudnessTargetDb - loudness, kLoudnessMaxCutDb, kLoudnessMaxBoostDb);
    return std::pow(10.0, delta / 20.0);
}

}  // namespace

// ===================================================================== سجل ما أُذيع

void MainWindow::loadAired() {
    aired_.clear();
    std::ifstream in(airedFile(), std::ios::binary);
    if (!in) {
        return;
    }
    try {
        const auto data = nlohmann::ordered_json::parse(in);
        if (data.is_array()) {
            for (const auto& item : data) {
                if (item.is_object()) {
                    aired_.push_back(AiredItem{item.value("when", 0.0), item.value("url", std::string()),
                                               item.value("station", std::string()), item.value("title", std::string())});
                }
            }
        }
    } catch (const std::exception&) {
        aired_.clear();
    }
    while (aired_.size() > kMaxAired) {
        aired_.pop_front();
    }
}

void MainWindow::saveAired() {
    auto list = nlohmann::ordered_json::array();
    for (const auto& item : aired_) {
        list.push_back({{"when", item.when}, {"url", item.url}, {"station", item.station}, {"title", item.title}});
    }
    std::ofstream out(airedFile(), std::ios::binary | std::ios::trunc);
    if (out) {
        out << list.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
    }
}

void MainWindow::onAiredTitle(const std::string& title) {
    // من pollStreamTitle كلما تغيّر ما يُذاع فعلًا
    if (!meaningful(title)) {
        return;
    }
    const std::string url = liveUrl();
    const std::string station = timeshift_ ? timeshift_->name : liveName();
    const double when = timeshift_ ? broadcastNow() : nowSeconds();
    if (!aired_.empty() && aired_.back().url == url && aired_.back().title == title) {
        return;
    }
    aired_.push_back(AiredItem{when, url, station, title});
    while (aired_.size() > kMaxAired) {
        aired_.pop_front();
    }
    saveAired();
    checkAlertWords(station, title);
}

void MainWindow::checkAlertWords(const std::string& station, const std::string& title) {
    // التنبيه عند كلمة: يُعلَن ولو كانت إعلانات ما يُذاع مطفأة، ويبدأ التسجيل إن طُلب
    const auto words = alertWords(settings_.text("radio_alert_words", ""));
    if (words.empty() || timeshift_) {
        return;
    }
    const std::string folded = ump::arabic::foldCase(title);
    const auto found = std::find_if(words.begin(), words.end(),
                                    [&](const std::string& word) { return folded.find(word) != std::string::npos; });
    if (found == words.end()) {
        return;
    }
    std::string text = i18n_.format("radio_alert_matched", {{"station", station}, {"title", title}});
    if (settings_.flag("radio_alert_record", false) && !recordings_.count(liveUrl())) {
        toggleRadioRecording();
        text += " " + i18n_.t("radio_alert_recording");
    }
    ump::logging::info("تنبيه عند كلمة: " + title);
    wxBell();
    announce(text, {}, true);
}

std::vector<RadioHost::AiredEntry> MainWindow::radioAired() {
    // الأحدث أولًا
    std::vector<AiredEntry> result;
    for (auto it = aired_.rbegin(); it != aired_.rend(); ++it) {
        result.push_back(AiredEntry{i18n_.format("radio_aired_item", {{"time", clockOf(i18n_, it->when)},
                                                                      {"station", it->station},
                                                                      {"title", it->title}}),
                                    it->when, it->url, it->station, it->title});
    }
    return result;
}

void MainWindow::radioGoToAired(const AiredEntry& entry) {
    // يرجع إلى لحظة إذاعته إن كان البث محفوظًا على الجهاز
    const auto found = timeshiftSegments(entry.url);
    if (found.empty() || !ump::radio_capture::locate(found, entry.when)) {
        announce(i18n_.format("radio_aired_not_kept", {{"title", entry.title}}), {}, true);
        return;
    }
    timeshiftPlay(entry.url, entry.station, entry.when, true);
}

void MainWindow::radioClearAired() {
    aired_.clear();
    saveAired();
    announce(i18n_.t("radio_aired_cleared"), {}, true);
}

// ===================================================================== المفضلة السريعة

void MainWindow::playFavoriteNumber(int number) {
    const auto favorites = radioLibrary().favorites();
    if (number < 1 || number > static_cast<int>(favorites.size())) {
        announce(i18n_.format("favorite_number_missing", {{"number", std::to_string(number)}}), {}, true);
        return;
    }
    const auto& station = favorites[static_cast<std::size_t>(number - 1)];
    announce(i18n_.format("favorite_position", {{"number", std::to_string(number)},
                                                {"total", std::to_string(favorites.size())},
                                                {"name", station.name}}),
             {}, true);
    playRadioStation(station, favorites);
}

// ===================================================================== الصوت

int MainWindow::scaledVolume(int user) const {
    return std::clamp(static_cast<int>(std::lround(user * stationGain_ * alarmShare_)), 0, 200);
}

void MainWindow::applyVolume() { engine_.setVolume(scaledVolume(settings_.volume())); }

void MainWindow::updateStationGain() {
    // عند بدء التشغيل: علو المحطة المعروف من قبل، ثم يُقاس من بثها المحفوظ
    const std::string url = liveUrl();
    const bool normalize = !url.empty() && settings_.flag("radio_normalize", true);
    double gain = 1.0;
    if (normalize) {
        const auto cache = settings_.jsonValue("radio_loudness");
        if (cache.is_object() && cache.contains(url) && cache[url].is_number()) {
            gain = gainFor(cache[url].get<double>());
        }
    }
    if (std::abs(gain - stationGain_) > 1e-6) {
        stationGain_ = gain;
        applyVolume();
    }
    if (normalize && url != loudUrl_) {
        loudUrl_ = url;
        loudTimer_.StartOnce(kLoudnessDelayMs);
    } else if (!normalize) {
        loudUrl_.clear();
        loudTimer_.Stop();
    }
}

void MainWindow::measureStationLoudness() {
    const std::string url = loudUrl_;
    if (url.empty() || liveUrl() != url || closing_) {
        return;
    }
    // أحدث مقطع فيه نصف دقيقة على الأقل من بث المحطة
    fs::path path;
    for (const auto& segment : timeshiftSegments(url)) {
        if (segment.end - segment.start >= kLoudnessSampleSeconds) {
            path = segment.path;
        }
    }
    if (path.empty()) {
        return;
    }
    const auto alive = alive_;
    std::thread([this, alive, url, path] {
        std::optional<double> loudness;
        try {
            loudness = ump::analysis::loudnessDb(path, kLoudnessSampleSeconds);
        } catch (const std::exception&) {
        }
        if (!loudness || !wxTheApp) {
            return;
        }
        wxTheApp->CallAfter([this, alive, url, value = *loudness] {
            if (!*alive || closing_) {
                return;
            }
            auto cache = settings_.jsonValue("radio_loudness");
            if (!cache.is_object()) {
                cache = nlohmann::ordered_json::object();
            }
            // المتوسط مع ما قيس من قبل، فلا يتأرجح الصوت بين مرة وأخرى
            const double merged = cache.contains(url) && cache[url].is_number() ? (cache[url].get<double>() + value) / 2 : value;
            cache[url] = std::round(merged * 10) / 10;
            settings_.setJsonValue("radio_loudness", cache);
            settings_.save();
            ump::logging::info("علو المحطة: " + std::to_string(merged) + " ديسيبل");
            if (liveUrl() == url && settings_.flag("radio_normalize", true)) {
                stationGain_ = gainFor(merged);
                applyVolume();
            }
        });
    }).detach();
}

// ===================================================================== المنبّه

void MainWindow::startAlarm(const schedule::Schedule& item) {
    ump::RadioStation station;
    if (!radioLibrary().findByUrl(item.url, &station)) {
        station.url = item.url;
        station.name = item.name;
    }
    alarmsRunning_[item.id] = item.url;
    if (settings_.flag("radio_alarm_fade", true)) {
        alarmShare_ = kAlarmFadeFloor;
        alarmStarted_ = std::chrono::steady_clock::now();
        alarmTimer_.Start(kAlarmTickMs);
    } else {
        alarmShare_ = 1.0;
    }
    applyVolume();
    playRadioStation(station, {});
    ump::logging::info("المنبّه: " + item.name);
    announce(i18n_.format("alarm_started", {{"name", item.name}}), {}, true);
}

void MainWindow::alarmTick() {
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - alarmStarted_).count();
    alarmShare_ = std::min(1.0, kAlarmFadeFloor + (1.0 - kAlarmFadeFloor) * elapsed / kAlarmFadeSeconds);
    applyVolume();
    if (alarmShare_ >= 1.0) {
        alarmTimer_.Stop();
    }
}

void MainWindow::finishAlarm(const schedule::Schedule& item) {
    // بعد مدته تتوقف المحطة إن كانت ما زالت هي المسموعة؛ وبلا مدة تبقى
    alarmsRunning_.erase(item.id);
    alarmTimer_.Stop();
    alarmShare_ = 1.0;
    applyVolume();
    if (item.minutes > 0 && liveUrl() == item.url) {
        stopPlayback();
        announce(i18n_.format("alarm_finished", {{"name", item.name}}), {}, true);
    }
}

// ===================================================================== التصدير والاستيراد

nlohmann::ordered_json MainWindow::radioExportSchedules() {
    auto list = nlohmann::ordered_json::array();
    for (const auto& item : radioSchedules()) {
        list.push_back(schedule::toJson(item));
    }
    return list;
}

std::size_t MainWindow::radioImportSchedules(const nlohmann::ordered_json& list) {
    // ما لم ينتهِ ولا يوجد عندك
    if (!list.is_array()) {
        return 0;
    }
    auto schedules = radioSchedules();
    std::size_t added = 0;
    const double now = nowSeconds();
    for (const auto& value : list) {
        if (!value.is_object()) {
            continue;
        }
        auto item = schedule::fromJson(value);
        if (item.id.empty() || item.url.empty() ||
            std::any_of(schedules.begin(), schedules.end(), [&](const auto& s) { return s.id == item.id; })) {
            continue;
        }
        if (schedule::state(item, now) == schedule::State::Over && !schedule::advance(item, now)) {
            continue;
        }
        schedules.push_back(item);
        ++added;
    }
    if (added) {
        setRadioSchedules(schedules);
        syncWindowsTasks();
    }
    return added;
}
