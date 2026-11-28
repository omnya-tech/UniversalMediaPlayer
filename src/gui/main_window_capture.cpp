// الرجوع في بث الراديو، والحفظ في الخلفية، والتسجيل النقي، وقص مقاطع من البث
// (gui/timeshift_mixin.py). جزء من MainWindow في ملف مستقل.

#include <wx/choicdlg.h>
#include <wx/textdlg.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <atomic>
#include <filesystem>
#include <set>
#include <thread>

#include "app/logging.h"
#include "app/paths.h"
#include "core/arabic_text.h"
#include "core/converter.h"
#include "core/formats.h"
#include "gui/dialogs.h"
#include "gui/main_window.h"
#include "gui/radio_window.h"
#include "gui/radio_tracker_dialog.h"
#include "gui/timeshift_dialog.h"

namespace {

namespace fs = std::filesystem;
namespace capture = ump::radio_capture;

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

// البث المحفوظ يتأخر ثوانيَ عن المسموع: ما دونه يُعد «مباشر»
constexpr double kLiveMarginSeconds = 8;
// مهلة قبل الحكم بأن التسجيل لم يبدأ
constexpr int kRecordingCheckMs = 20 * 1000;
// المسموع في البث المباشر يتأخر عن لحظة وصوله بقدر ذاكرة المشغّل
constexpr double kClipLiveLagSeconds = 2;
constexpr double kClipMinSeconds = 1;
const std::vector<int> kSavePastMinutes = {5, 10, 15, 30, 60};

double nowSeconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// الحروف التي يرفضها ويندوز في الأسماء تصير مسافة.
std::string safeFileName(const std::string& text) {
    std::string cleaned;
    for (const char c : text) {
        cleaned.push_back(std::string("\\/:*?\"<>|").find(c) != std::string::npos ? ' ' : c);
    }
    cleaned = ump::arabic::join(ump::arabic::split(cleaned));
    return cleaned.empty() ? "radio" : cleaned;
}

std::string stamp(double when, const char* format) {
    const std::time_t value = static_cast<std::time_t>(when);
    std::tm moment{};
    localtime_s(&moment, &value);
    char text[64] = {};
    std::strftime(text, sizeof(text), format, &moment);
    return text;
}

// اسم لا يطابق ملفًا موجودًا بأي امتداد: «اسم (2)» وهكذا.
fs::path unusedBase(const fs::path& base) {
    const auto taken = [](const fs::path& candidate) {
        std::error_code error;
        const auto stem = candidate.filename().wstring();
        for (const auto& entry : fs::directory_iterator(candidate.parent_path(), error)) {
            if (entry.path().stem().wstring() == stem) {
                return true;
            }
        }
        return false;
    };
    fs::path candidate = base;
    for (int number = 2; taken(candidate); ++number) {
        candidate = base.parent_path() / (base.filename().wstring() + L" (" + std::to_wstring(number) + L")");
    }
    return candidate;
}

}  // namespace

// ================================================================= الحفظ في الخلفية

fs::path MainWindow::timeshiftRoot() const { return ump::paths::appDataDir() / L"timeshift"; }

fs::path MainWindow::stationFolderFor(const std::string& url) const {
    return capture::stationFolder(timeshiftRoot(), url);
}

std::string MainWindow::liveName() {
    return timeshift_ ? timeshift_->name : hostDisplayName(liveUrl());
}

fs::path MainWindow::radioRecordingsFolder(const std::string& name) {
    // مجلد تسجيلات الراديو (أو مجلد للمحطة فيه)
    std::string folder = settings_.text("radio_recordings_folder", "");
    fs::path path = ump::paths::pathFromUtf8(folder);
    if (folder.empty() || !path.is_absolute()) {
        path = ump::paths::pathFromUtf8(defaultRecorderFolder(settings_));
    }
    if (settings_.flag("radio_folder_per_station", false)) {
        path /= ump::paths::pathFromUtf8(safeFileName(name));
    }
    std::error_code error;
    fs::create_directories(path, error);
    return path;
}

fs::path MainWindow::radioRecordBase(const std::string& name, double when) {
    // اسمه المحطة والتاريخ بالترتيب المختار في إعدادات الراديو
    const std::string date = stamp(when, "%Y-%m-%d %H-%M");
    const std::string fileName = settings_.text("radio_file_name_order", "station_first") == "date_first"
                                     ? date + " " + name
                                     : name + " " + date;
    return radioRecordingsFolder(name) / ump::paths::pathFromUtf8(safeFileName(fileName));
}

std::string MainWindow::recordingUrl(const std::string& url) {
    const std::string which = settings_.text("radio_record_source", "same");
    return which == "same" ? url : capture::recordingCopy(radioLibrary().stations(), url, which);
}

bool MainWindow::guardDiskSpace() {
    // المساحة الفارغة دون الحد: يُحذف الأقدم من البث المحفوظ حتى تعود، وإن لم
    // تعد يتوقف الحفظ ويُقال ذلك مرة.
    const unsigned long long minimum =
        static_cast<unsigned long long>(std::max(1LL, settings_.number("radio_min_free_gb", 2))) * 1024ULL * 1024ULL *
        1024ULL;
    const auto freeBytes = [&]() -> unsigned long long {
        std::error_code error;
        fs::path probe = timeshiftRoot();
        if (!fs::is_directory(probe, error)) {
            probe = probe.parent_path();
        }
        const auto info = fs::space(probe, error);
        return error ? minimum : info.available;
    };
    if (freeBytes() >= minimum) {
        diskLow_ = false;
        return true;
    }
    std::vector<capture::Segment> all;
    std::set<fs::path> writing;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(timeshiftRoot(), error)) {
        auto found = capture::segments(entry.path());
        if (!found.empty()) {
            writing.insert(found.back().path);  // آخر مقطع قد يكون يُكتب الآن
            all.insert(all.end(), found.begin(), found.end());
        }
    }
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
    for (const auto& segment : all) {
        if (freeBytes() >= minimum) {
            break;
        }
        if (!writing.count(segment.path)) {
            fs::remove(segment.path, error);
        }
    }
    if (freeBytes() >= minimum) {
        diskLow_ = false;
        return true;
    }
    for (auto it = captures_.begin(); it != captures_.end();) {
        it->second->stop(false);
        it = captures_.erase(it);
    }
    if (!diskLow_) {
        diskLow_ = true;
        announce(i18n_.t("timeshift_disk_low"));
    }
    return false;
}

void MainWindow::ensureCapture(const std::string& url, const std::string& name) {
    if (diskLow_ && !guardDiskSpace()) {
        return;
    }
    if (const auto found = captures_.find(url); found != captures_.end() && found->second->running()) {
        return;
    }
    const fs::path folder = stationFolderFor(url);
    try {
        capture::writeStationInfo(folder, url, name);
    } catch (const std::exception&) {
        return;
    }
    captures_[url] = capture::StreamCapture::startFolder(url, folder);
}

void MainWindow::stopCapture(const std::string& url, bool wait) {
    const auto found = captures_.find(url);
    if (found == captures_.end()) {
        return;
    }
    auto running = found->second;
    captures_.erase(found);
    running->stop(wait);
}

void MainWindow::startBackgroundCaptures() {
    // الراديو متوقف: لا حفظ في الخلفية
    if (closing_ || !radioEnabled()) {
        return;
    }
    std::map<std::string, std::string> wanted;
    for (const auto& [url, name] : timeshiftStations(settings_)) {
        wanted[url] = name.empty() ? url : name;
    }
    for (const auto& url : backgroundUrls_) {
        if (!wanted.count(url) && url != listeningUrl_) {
            stopCapture(url, false);
        }
    }
    backgroundUrls_.clear();
    for (const auto& [url, name] : wanted) {
        backgroundUrls_.insert(url);
        ensureCapture(url, name);
    }
}

void MainWindow::pruneTimeshift() {
    const double keep = static_cast<double>(settings_.number("timeshift_keep_hours", 12)) * 3600.0;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(timeshiftRoot(), error)) {
        capture::prune(entry.path(), keep);
    }
}

void MainWindow::stopAllCaptures() {
    for (auto& [url, running] : captures_) {
        running->stop(false);
    }
    captures_.clear();
    // التسجيلات تُغلق ملفاتها فعلًا قبل الخروج، فلا يبقى أحدها ناقصًا
    for (auto& [url, recording] : recordings_) {
        recording.capture->stop(true);
    }
    recordings_.clear();
}

bool MainWindow::isBackgroundStation(const std::string& url) const {
    const auto stations = timeshiftStations(settings_);
    return std::any_of(stations.begin(), stations.end(), [&](const auto& s) { return s.first == url; });
}

void MainWindow::toggleBackgroundStation(const std::string& url, const std::string& name) {
    auto stations = timeshiftStations(settings_);
    std::string text;
    if (isBackgroundStation(url)) {
        stations.erase(std::remove_if(stations.begin(), stations.end(), [&](const auto& s) { return s.first == url; }),
                       stations.end());
        text = i18n_.format("timeshift_removed_background", {{"name", name}});
    } else {
        stations.emplace_back(url, name);
        text = i18n_.format("timeshift_added_background", {{"name", name}});
    }
    setTimeshiftStations(settings_, stations);
    startBackgroundCaptures();
    announce(text, {}, true);
}

// ================================================================= ما يُفتح في المشغّل

bool MainWindow::isTimeshiftPath(const std::string& path) const {
    if (path.empty() || ump::formats::isStreamUrl(path)) {
        return false;
    }
    const std::string root = ump::arabic::foldCase(ump::paths::pathToUtf8(timeshiftRoot())) + "\\";
    return ump::arabic::foldCase(path).rfind(root, 0) == 0;
}

void MainWindow::onMediaOpened(const std::string& path, bool stream) {
    // بث يُحفظ وهو يُسمع، وغيره ينهي الرجوع
    CallAfter([this] { syncRecordingMenu(); });
    if (clip_ && !(stream && path == clip_->url) && !(timeshift_ && isTimeshiftPath(path))) {
        clip_.reset();
    }
    if (stream) {
        timeshift_.reset();
        const std::string previous = listeningUrl_;
        listeningUrl_ = path;
        if (!previous.empty() && previous != path && !backgroundUrls_.count(previous)) {
            stopCapture(previous, false);
        }
        if (settings_.flag("timeshift_while_listening", true) && radioEnabled()) {
            ensureCapture(path, hostDisplayName(path));
        }
        return;
    }
    if (timeshift_ && isTimeshiftPath(path)) {
        return;
    }
    timeshift_.reset();
    if (!listeningUrl_.empty() && !backgroundUrls_.count(listeningUrl_)) {
        stopCapture(listeningUrl_, false);
    }
    listeningUrl_.clear();
}

// ================================================================= الرجوع والتقديم

bool MainWindow::isCapturing(const std::string& url) const {
    const auto found = captures_.find(url);
    return found != captures_.end() && found->second->running();
}

std::vector<capture::Segment> MainWindow::timeshiftSegments(const std::string& url) const {
    return capture::segments(stationFolderFor(url), isCapturing(url));
}

void MainWindow::timeshiftPlay(const std::string& url, const std::string& name, double when, bool announceIt) {
    // يشغّل المحفوظ من الوقت when؛ بعد آخر ما حُفظ يعني البث المباشر
    const auto found = timeshiftSegments(url);
    const auto location = capture::locate(found, when);
    if (!location || nowSeconds() - when < kLiveMarginSeconds) {
        timeshiftGoLive(url, name);
        return;
    }
    const auto [index, offset] = *location;
    timeshift_ = TimeshiftState{url, name};
    std::vector<std::string> entries;
    for (std::size_t i = index; i < found.size(); ++i) {
        const std::string path = ump::paths::pathToUtf8(found[i].path);
        entries.push_back(path);
        entryTitles_[path] = i18n_.format("timeshift_title", {{"name", name},
                                                               {"time", broadcastClock(i18n_, found[i].start, nowSeconds())}});
    }
    savePosition();
    playlist_.setEntries(entries, entries.front());
    timeshiftOffset_ = offset;
    playCurrent(false);
    if (announceIt) {
        announceTimeshift(found[index].start + offset);
    }
}

std::string MainWindow::takeReturningLive() {
    std::string text;
    std::swap(text, returningLive_);
    return text;
}

double MainWindow::takeTimeshiftOffset() {
    const double offset = timeshiftOffset_;
    timeshiftOffset_ = 0;
    return offset;
}

void MainWindow::timeshiftGoLive(std::string url, std::string name) {
    if (url.empty()) {
        if (!timeshift_) {
            announce(i18n_.t("timeshift_already_live"), {}, true);
            return;
        }
        url = timeshift_->url;
        name = timeshift_->name;
    }
    timeshift_.reset();
    entryTitles_[url] = name;
    // يُقال بعد أن تُفتح المحطة، مكان إعلانات فتحها
    returningLive_ = i18n_.format("timeshift_live", {{"name", name}});
    openStream(url);
}

std::optional<double> MainWindow::currentSegmentStart() const {
    if (!timeshift_) {
        return std::nullopt;
    }
    const std::string current = ump::arabic::foldCase(currentPath_);
    for (const auto& segment : timeshiftSegments(timeshift_->url)) {
        if (ump::arabic::foldCase(ump::paths::pathToUtf8(segment.path)) == current) {
            return segment.start;
        }
    }
    return std::nullopt;
}

bool MainWindow::timeshiftSeek(double delta, bool announceIt) {
    // الأسهم في البث: true لو تولّتها. بث مباشر بلا مدة: الأيسر يرجع في
    // المحفوظ. أثناء الرجوع: الهدف وقت بث.
    const double now = nowSeconds();
    if (!timeshift_) {
        if (!(ump::formats::isStreamUrl(currentPath_) && engine_.length() <= 0)) {
            return false;
        }
        const std::string url = currentPath_;
        if (delta >= 0) {
            announce(i18n_.t("timeshift_already_live"), {}, true);
            return true;
        }
        if (timeshiftSegments(url).empty()) {
            announce(i18n_.t("timeshift_nothing_saved"), {}, true);
            return true;
        }
        timeshiftPlay(url, hostDisplayName(url), now - kLiveMarginSeconds + delta, announceIt);
        return true;
    }
    const auto start = currentSegmentStart();
    if (!start) {
        return false;
    }
    const double when = *start + effectivePosition() + delta;
    if (when >= now - kLiveMarginSeconds) {
        timeshiftGoLive();
        return true;
    }
    const double duration = engine_.length();
    if (*start <= when && when < *start + duration - 1) {
        engine_.seek(when - *start);
        markSeek(when - *start);
        if (announceIt) {
            announceTimeshift(when);
        }
        return true;
    }
    const auto state = *timeshift_;
    timeshiftPlay(state.url, state.name, when, announceIt);
    return true;
}

void MainWindow::timeshiftContinue() {
    // نهاية مقطع أثناء الرجوع: التالي، أو بقية آخر مقطع، أو المباشر
    const auto state = *timeshift_;
    const auto start = currentSegmentStart();
    if (!start) {
        timeshiftGoLive(state.url, state.name);
        return;
    }
    timeshiftPlay(state.url, state.name, *start + std::max(engine_.length(), 1.0), false);
}

void MainWindow::announceTimeshift(double when) {
    const double now = nowSeconds();
    const std::string text = i18n_.format(
        "timeshift_position", {{"time", broadcastClock(i18n_, when, now)}, {"behind", formatClock(std::max(0.0, now - when))}});
    SetStatusText(wxU8(text), 0);
    announce(text, {}, true);
}

bool MainWindow::timeshiftTimeStatus() {
    const auto start = currentSegmentStart();
    if (!start) {
        return false;
    }
    announceTimeshift(*start + effectivePosition());
    return true;
}

// ================================================================= التسجيل النقي

void MainWindow::toggleRadioRecording() {
    // كل محطة تسجيلها وملفها: بدء تسجيل محطة لا يوقف تسجيل غيرها
    const std::string url = liveUrl();
    if (!url.empty() && recordings_.count(url)) {
        stopRadioRecording(url);
        return;
    }
    if (url.empty()) {
        if (!recordings_.empty()) {
            showRadioRecordings();
        } else {
            announce(i18n_.t("radio_record_no_station"), {}, true);
        }
        syncRecordingMenu();
        return;
    }
    const std::string name = liveName();
    auto running = capture::StreamCapture::startRecording(recordingUrl(url), unusedBase(radioRecordBase(name, nowSeconds())));
    recordings_[url] = Recording{running, name};
    syncRecordingMenu();
    std::string text = i18n_.format("radio_record_started", {{"name", name}, {"shortcut", shortcutText("radio_record")}});
    if (recordings_.size() > 1) {
        text += " " + i18n_.format("radio_record_count",
                                   {{"stations", i18n_.countPhrase("count_stations", static_cast<long long>(recordings_.size()))}});
    }
    announce(text, {}, true);
    const auto alive = alive_;
    std::weak_ptr<capture::StreamCapture> weak = running;
    wxTimer* check = new wxTimer();
    check->Bind(wxEVT_TIMER, [this, alive, check, url, weak](wxTimerEvent&) {
        check->Stop();
        CallAfter([check] { delete check; });
        if (!*alive || closing_) {
            return;
        }
        const auto found = recordings_.find(url);
        const auto expected = weak.lock();
        if (found == recordings_.end() || found->second.capture != expected) {
            return;
        }
        if (expected->path().empty()) {
            expected->stop(false);
            const std::string recordingName = found->second.name;
            recordings_.erase(found);
            syncRecordingMenu();
            announce(i18n_.format("radio_record_failed_name", {{"name", recordingName}}));
        }
    });
    check->StartOnce(kRecordingCheckMs);
}

void MainWindow::stopRadioRecording(const std::string& url) {
    const auto found = recordings_.find(url);
    if (found == recordings_.end()) {
        return;
    }
    const Recording recording = found->second;
    recordings_.erase(found);
    recording.capture->stop(true);
    syncRecordingMenu();
    const fs::path path = recording.capture->path();
    std::error_code error;
    if (!path.empty() && fs::exists(path, error)) {
        const double started = recording.capture->startedAt();
        const std::string length = formatClock(nowSeconds() - (started > 0 ? started : nowSeconds()));
        announce(i18n_.format("radio_record_saved", {{"name", recording.name},
                                                     {"duration", length},
                                                     {"folder", ump::paths::pathToUtf8(path.parent_path())}}),
                 {}, true);
        convertRecording(path, recording.name);
    } else {
        announce(i18n_.format("radio_record_failed_name", {{"name", recording.name}}), {}, true);
    }
}

void MainWindow::convertRecording(const fs::path& path, const std::string& name) {
    // التسجيل يُكتب كما ترسله الإذاعة، ثم يُحوَّل في الخلفية للصيغة والجودة
    // المختارتين إن اختيرتا (core/radio_recording.convert_recording). تعذّر
    // التحويل: يبقى الأصل.
    if (path.empty() || settings_.text("radio_record_quality", "original") != "convert") {
        return;
    }
    const std::string extension = ump::arabic::foldCase(settings_.text("radio_record_format", ".mp3"));
    const long long bitrate = std::max(0LL, settings_.number("radio_record_bitrate", 128000));
    std::string upper = extension.substr(extension.rfind('.') + 1);
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    announce(i18n_.format("radio_record_converting", {{"name", name}, {"format", upper}}));
    const auto alive = alive_;
    const ump::I18n& i18n = i18n_;
    std::thread([this, alive, path, name, extension, bitrate, &i18n] {
        const fs::path base = path.parent_path() / path.stem();
        const bool sameName = ump::arabic::foldCase(ump::paths::pathToUtf8(path.extension())) == extension;
        fs::path target = sameName ? fs::path(base.wstring() + L".converting" + ump::arabic::widen(extension))
                                   : ump::converter::uniquePath(fs::path(base.wstring() + ump::arabic::widen(extension)));
        fs::path result = path;
        std::error_code error;
        try {
            ump::converter::Job job;
            job.input = path;
            job.output = target;
            job.extension = extension;
            job.audioBitrate = bitrate;
            std::atomic<bool> never{false};
            ump::converter::convertFile(job, {}, never, i18n);
            if (fs::exists(target, error) && fs::file_size(target, error) > 0) {
                if (sameName) {
                    fs::rename(target, path, error);
                    result = path;
                } else {
                    fs::remove(path, error);
                    result = target;
                }
            }
        } catch (const std::exception& failure) {
            ump::logging::warning(std::string("تحويل التسجيل: ") + failure.what());
            fs::remove(target, error);
        }
        if (*alive && wxTheApp) {
            wxTheApp->CallAfter([this, alive, path, name, extension, result] {
                if (!*alive || closing_) {
                    return;
                }
                if (result == path && ump::arabic::foldCase(ump::paths::pathToUtf8(path.extension())) != extension) {
                    announce(i18n_.format("radio_record_convert_failed", {{"name", name}}), {}, true);
                    return;
                }
                std::string format = ump::paths::pathToUtf8(result.extension()).substr(1);
                std::transform(format.begin(), format.end(), format.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
                announce(i18n_.format("radio_record_converted", {{"name", name},
                                                                 {"format", format},
                                                                 {"folder", ump::paths::pathToUtf8(result.parent_path())}}),
                         {}, true);
            });
        }
    }).detach();
}

void MainWindow::showRadioRecordings() { showRadioWindow(RadioWindow::kRecord); }

std::vector<std::pair<std::string, std::string>> MainWindow::radioActiveRecordings() {
    std::vector<std::pair<std::string, std::string>> result;
    const double now = nowSeconds();
    for (const auto& [url, recording] : recordings_) {
        const double started = recording.capture->startedAt();
        result.emplace_back(url, i18n_.format("radio_recordings_item",
                                              {{"name", recording.name}, {"duration", formatClock(now - (started > 0 ? started : now))}}));
    }
    return result;
}

fs::path MainWindow::radioRecordingsDir() {
    // المجلد نفسه بلا مجلد المحطة: كل التسجيلات تحته
    std::string folder = settings_.text("radio_recordings_folder", "");
    fs::path path = ump::paths::pathFromUtf8(folder);
    if (folder.empty() || !path.is_absolute()) {
        path = ump::paths::pathFromUtf8(defaultRecorderFolder(settings_));
    }
    return path;
}

RadioHost::NowPlaying MainWindow::radioNowPlaying() const {
    NowPlaying now;
    now.url = liveUrl();
    // أُوقفت: الرابط يبقى في المشغّل لكن لا شيء يُسمع
    const bool active = state_ == ump::PlayerState::Playing || state_ == ump::PlayerState::Opening ||
                        state_ == ump::PlayerState::Buffering || state_ == ump::PlayerState::Paused;
    if (now.url.empty() || !active) {
        now.url.clear();
        return now;
    }
    now.station = timeshift_ ? timeshift_->name : hostDisplayName(now.url);
    now.title = lastStreamTitle_;
    now.recording = recordings_.count(now.url) > 0;
    if (timeshift_) {
        auto* self = const_cast<MainWindow*>(this);
        if (const auto start = currentSegmentStart()) {
            now.behind = std::max(0.0, nowSeconds() - (*start + self->effectivePosition()));
        }
    }
    return now;
}

void MainWindow::syncRecordingMenu() {
    // «تسجيل البث» معلَّم حين تُسجَّل المحطة المسموعة
    if (radioRecordItem_) {
        radioRecordItem_->Check(recordings_.count(liveUrl()) > 0);
    }
}

// ================================================================= قص مقاطع من البث

double MainWindow::broadcastNow() {
    if (const auto start = currentSegmentStart()) {
        return *start + effectivePosition();
    }
    return nowSeconds();
}

bool MainWindow::canClip() const {
    const std::string url = liveUrl();
    return !url.empty() && (isCapturing(url) || !timeshiftSegments(url).empty());
}

bool MainWindow::marksClip() const { return (timeshift_.has_value() || !canLoop()) && canClip(); }

double MainWindow::clipMoment() {
    return timeshift_ ? broadcastNow() : nowSeconds() - kClipLiveLagSeconds;
}

MainWindow::Clip* MainWindow::clipForStation() {
    return clip_ && clip_->url == liveUrl() ? &*clip_ : nullptr;
}

void MainWindow::clipMarkStart() {
    const double when = clipMoment();
    Clip* clip = clipForStation();
    if (!clip) {
        clip_ = Clip{liveUrl(), {}, std::nullopt};
        clip = &*clip_;
    }
    clip->start = when;
    announce(i18n_.format("clip_start_set", {{"number", std::to_string(clip->ranges.size() + 1)},
                                             {"time", broadcastClock(i18n_, when, nowSeconds(), true)},
                                             {"shortcut", shortcutText("loop_end")}}),
             {}, true);
}

void MainWindow::clipMarkEnd() {
    Clip* clip = clipForStation();
    if (!clip || !clip->start) {
        announce(i18n_.format("clip_need_start", {{"shortcut", shortcutText("loop_start")}}), {}, true);
        return;
    }
    const double when = clipMoment();
    if (when < *clip->start + kClipMinSeconds) {
        announce(i18n_.t("clip_end_before_start"), {}, true);
        return;
    }
    clip->ranges.emplace_back(*clip->start, when);
    clip->start.reset();
    announce(i18n_.format("clip_end_set", {{"number", std::to_string(clip->ranges.size())},
                                           {"time", broadcastClock(i18n_, when, nowSeconds(), true)},
                                           {"duration", formatClock(when - clip->ranges.back().first)},
                                           {"next", shortcutText("loop_start")},
                                           {"shortcut", shortcutText("save_past")}}),
             {}, true);
}

bool MainWindow::clipClear() {
    // Shift+A: يلغي بداية لم تكتمل، وإلا آخر مقطع
    Clip* clip = clipForStation();
    if (!clip) {
        return false;
    }
    if (clip->start) {
        clip->start.reset();
    } else if (!clip->ranges.empty()) {
        clip->ranges.pop_back();
    }
    if (clip->ranges.empty() && !clip->start) {
        clip_.reset();
        announce(i18n_.t("clip_cleared"), {}, true);
    } else {
        announce(i18n_.format("clip_removed_last",
                              {{"clips", i18n_.countPhrase("count_clips", static_cast<long long>(clip->ranges.size()))}}),
                 {}, true);
    }
    return true;
}

void MainWindow::saveRangesInBackground(std::vector<std::pair<fs::path, std::vector<std::pair<double, double>>>> jobs,
                                        double waitUntil, std::function<void(std::vector<fs::path>)> done) {
    const std::string url = liveUrl();
    const fs::path folder = stationFolderFor(url);
    const auto alive = alive_;
    std::thread([alive, jobs = std::move(jobs), waitUntil, folder, done = std::move(done)] {
        // النهاية قريبة من الحاضر: يُنتظر حتى تُكتب في المحفوظ
        const double wait = waitUntil - nowSeconds();
        if (wait > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<long long>(wait * 1000)));
        }
        std::vector<fs::path> paths;
        for (const auto& [base, ranges] : jobs) {
            try {
                const auto path = capture::saveRanges(capture::segments(folder, true), ranges, base);
                if (!path.empty()) {
                    paths.push_back(path);
                }
            } catch (const std::exception& error) {
                ump::logging::warning(std::string("حفظ ما فات من البث: ") + error.what());
            }
        }
        if (*alive && wxTheApp) {
            wxTheApp->CallAfter([alive, done, paths] {
                if (*alive) {
                    done(paths);
                }
            });
        }
    }).detach();
}

void MainWindow::saveMarkedClip(const std::string& url) {
    Clip clip = *clip_;
    if (clip.start || clip.ranges.empty()) {
        announce(i18n_.format("clip_need_end", {{"shortcut", shortcutText("loop_end")}}), {}, true);
        return;
    }
    auto ranges = clip.ranges;
    std::sort(ranges.begin(), ranges.end());
    const std::string name = liveName();
    (void)url;
    wxString fileName;
    {
        wxTextEntryDialog dialog(this, wxU8(i18n_.t("clip_name_prompt")), wxU8(i18n_.t("clip_name_title")),
                                 wxU8(name + " " + stamp(ranges.front().first, "%Y-%m-%d %H-%M-%S")));
        if (dialog.ShowModal() != wxID_OK) {
            SetFocus();
            return;
        }
        fileName = dialog.GetValue();
    }
    const std::string safeName = safeFileName(std::string(fileName.utf8_str()));
    bool together = false;
    if (ranges.size() > 1) {
        wxArrayString choices;
        choices.Add(wxU8(i18n_.t("clip_mode_separate")));
        choices.Add(wxU8(i18n_.t("clip_mode_together")));
        wxSingleChoiceDialog dialog(this, wxU8(i18n_.format("clip_mode_prompt", {{"count", std::to_string(ranges.size())}})),
                                    wxU8(i18n_.t("clip_name_title")), choices);
        if (dialog.ShowModal() != wxID_OK) {
            SetFocus();
            return;
        }
        together = dialog.GetSelection() == 1;
    }
    SetFocus();
    const fs::path folder = radioRecordingsFolder(name);
    std::vector<std::pair<fs::path, std::vector<std::pair<double, double>>>> jobs;
    if (together || ranges.size() == 1) {
        jobs.emplace_back(unusedBase(folder / ump::paths::pathFromUtf8(safeName)), ranges);
    } else {
        for (std::size_t i = 0; i < ranges.size(); ++i) {
            jobs.emplace_back(unusedBase(folder / ump::paths::pathFromUtf8(safeName + " " + std::to_string(i + 1))),
                              std::vector<std::pair<double, double>>{ranges[i]});
        }
    }
    announce(i18n_.t("save_past_working"), {}, true);
    saveRangesInBackground(std::move(jobs), ranges.back().second + kLiveMarginSeconds,
                           [this](const std::vector<fs::path>& paths) {
                               if (closing_) {
                                   return;
                               }
                               if (paths.empty()) {
                                   announce(i18n_.t("save_past_failed"), {}, true);
                                   return;
                               }
                               clip_.reset();
                               const std::string folderText = ump::paths::pathToUtf8(paths.front().parent_path());
                               if (paths.size() == 1) {
                                   announce(i18n_.format("clip_saved", {{"name", ump::paths::pathToUtf8(paths.front().stem())},
                                                                        {"folder", folderText}}),
                                            {}, true);
                               } else {
                                   announce(i18n_.format("clips_saved",
                                                         {{"files", i18n_.countPhrase("count_files", static_cast<long long>(paths.size()))},
                                                          {"folder", folderText}}),
                                            {}, true);
                               }
                               for (const auto& path : paths) {
                                   convertRecording(path, ump::paths::pathToUtf8(path.stem()));
                               }
                           });
}

void MainWindow::onSavePast() {
    // المقطع المحدد بـ A وB إن وُجد، وإلا آخر دقائق مما سُمع
    const std::string url = liveUrl();
    if (url.empty()) {
        announce(i18n_.t("radio_record_no_station"), {}, true);
        return;
    }
    if (clip_ && clip_->url == url) {
        saveMarkedClip(url);
        return;
    }
    const auto found = timeshiftSegments(url);
    if (found.empty()) {
        announce(i18n_.t("timeshift_nothing_saved"), {}, true);
        return;
    }
    wxArrayString choices;
    for (const int minutes : kSavePastMinutes) {
        choices.Add(wxU8(i18n_.format("save_past_item", {{"minutes", i18n_.countPhrase("count_minutes", minutes)}})));
    }
    int minutes = 0;
    {
        wxSingleChoiceDialog dialog(this, wxU8(i18n_.t("save_past_prompt")), wxU8(i18n_.t("save_past_title")), choices);
        const auto preferred = std::find(kSavePastMinutes.begin(), kSavePastMinutes.end(),
                                         static_cast<int>(settings_.number("radio_save_past_minutes", 5)));
        dialog.SetSelection(preferred == kSavePastMinutes.end() ? 0 : static_cast<int>(preferred - kSavePastMinutes.begin()));
        if (dialog.ShowModal() != wxID_OK) {
            SetFocus();
            return;
        }
        minutes = kSavePastMinutes[static_cast<std::size_t>(dialog.GetSelection())];
    }
    SetFocus();
    const std::string name = liveName();
    const double end = broadcastNow();
    const double start = end - minutes * 60.0;
    // اسم لا يطابق تسجيلًا في الدقيقة نفسها
    const fs::path base = unusedBase(radioRecordBase(name, std::max(start, found.front().start)));
    announce(i18n_.t("save_past_working"), {}, true);
    saveRangesInBackground({{base, {{start, end}}}}, 0, [this, name](const std::vector<fs::path>& paths) {
        if (closing_) {
            return;
        }
        if (paths.empty()) {
            announce(i18n_.t("save_past_failed"), {}, true);
            return;
        }
        announce(i18n_.format("save_past_saved",
                              {{"name", name}, {"folder", ump::paths::pathToUtf8(paths.front().parent_path())}}),
                 {}, true);
        convertRecording(paths.front(), name);
    });
}

// ================================================================= نافذة الرجوع

void MainWindow::showTimeshiftDialog() {
    TimeshiftHooks hooks;
    hooks.root = timeshiftRoot();
    hooks.liveUrl = [this] { return liveUrl(); };
    hooks.liveName = [this] { return liveName(); };
    hooks.isCapturing = [this](const std::string& url) { return isCapturing(url); };
    hooks.restartBackground = [this] { startBackgroundCaptures(); };
    hooks.announce = [this](const std::string& text) { announce(text, {}, true); };
    hooks.timeStatusShortcut = shortcutText("time_status");
    std::optional<std::tuple<std::string, std::string, double>> choice;
    {
        TimeshiftDialog dialog(this, i18n_, settings_, std::move(hooks));
        dialog.ShowModal();
        choice = dialog.chosen();
    }
    SetFocus();
    if (choice) {
        const auto& [url, name, when] = *choice;
        timeshiftPlay(url, name, when, true);
    }
}
