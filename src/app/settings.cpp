#include "app/settings.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>

#include "app/logging.h"
#include "app/paths.h"
#include "core/equalizer.h"

namespace ump {
namespace {

// نفس ثوابت core/settings.py وcore/settings_media.py.
constexpr long long kDefaultMaxRecentFiles = 10;
constexpr long long kMinMaxRecentFiles = 3;
constexpr long long kMaxMaxRecentFiles = 50;
constexpr std::size_t kMaxRememberedPositions = 200;

struct SeekStepRule {
    int fallback;
    int low;
    int high;
};

const std::map<std::string, SeekStepRule> kSeekSteps = {
    {"normal", {10, 1, 600}},
    {"ctrl", {60, 1, 3600}},
    {"shift", {300, 60, 7200}},
    {"alt", {600, 60, 7200}},
    {"ctrl_shift", {1800, 60, 14400}},
};

// يحذف الأقدم (أول المُدرج) حتى يبقى الحد الأقصى.
void trimOldest(nlohmann::ordered_json& object, std::size_t limit) {
    while (object.is_object() && object.size() > limit) {
        object.erase(object.begin());
    }
}

}  // namespace

Settings::Settings() : path_(paths::settingsFile()) { ensureDefaults(); }

void Settings::ensureDefaults() {
    if (!data_.is_object()) {
        data_ = nlohmann::ordered_json::object();
    }
    const auto setDefault = [this](const char* key, nlohmann::ordered_json value) {
        if (!data_.contains(key)) data_[key] = std::move(value);
    };
    setDefault("language", "ar");
    setDefault("volume", 100);
    setDefault("recent_files", nlohmann::ordered_json::array());
    setDefault("last_positions", nlohmann::ordered_json::object());
    setDefault("file_speeds", nlohmann::ordered_json::object());
    setDefault("resume_on_start", true);
    setDefault("single_key_shortcuts", true);
    setDefault("last_media", "");
    setDefault("max_recent_files", kDefaultMaxRecentFiles);
    if (!data_["recent_files"].is_array()) data_["recent_files"] = nlohmann::ordered_json::array();
    if (!data_["last_positions"].is_object()) data_["last_positions"] = nlohmann::ordered_json::object();
    if (!data_["file_speeds"].is_object()) data_["file_speeds"] = nlohmann::ordered_json::object();
}

void Settings::load() {
    std::lock_guard<std::mutex> lock(mutex_);
    ensureDefaults();
    std::ifstream stream(path_, std::ios::binary);
    if (!stream.is_open()) {
        return;
    }
    try {
        nlohmann::ordered_json loaded = nlohmann::ordered_json::parse(stream);
        if (!loaded.is_object()) {
            logging::warning("settings.json ليس قاموسًا؛ سيُتجاهل");
            return;
        }
        for (auto& [key, value] : loaded.items()) {
            data_[key] = value;
        }
        // مفتاح قديم من نسخ C++ الأولى: يُنقل إلى اسم النسخة البايثون.
        if (data_.contains("single_letter_shortcuts")) {
            if (!loaded.contains("single_key_shortcuts") && data_["single_letter_shortcuts"].is_boolean()) {
                data_["single_key_shortcuts"] = data_["single_letter_shortcuts"];
            }
            data_.erase("single_letter_shortcuts");
        }
        ensureDefaults();
        dirty_ = false;
        baseline_ = data_;
    } catch (const std::exception& error) {
        logging::warning(std::string("تعذّر قراءة settings.json: ") + error.what());
    }
}

bool Settings::save() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code error;
    std::filesystem::create_directories(path_.parent_path(), error);

    // نسخة احتياطية من الملف السليم قبل الاستبدال.
    if (std::filesystem::exists(path_, error)) {
        auto backup = path_;
        backup += L".bak";
        std::filesystem::copy_file(path_, backup,
                                   std::filesystem::copy_options::overwrite_existing, error);
    }

    // المحرر والمحول يعملان أحيانًا برنامجين مستقلين مع المشغّل على الملف نفسه:
    // يُقرأ الملف من جديد ويُكتب فوقه ما غيّرته هذه النسخة وحده، فلا تمحو
    // نسخةٌ ما غيّرته الأخرى (مواضع الاستماع مثلًا)
    nlohmann::ordered_json merged = nlohmann::ordered_json::object();
    {
        std::ifstream current(path_, std::ios::binary);
        if (current.is_open()) {
            try {
                nlohmann::ordered_json disk = nlohmann::ordered_json::parse(current);
                if (disk.is_object()) {
                    merged = std::move(disk);
                }
            } catch (const std::exception&) {
            }
        }
    }
    for (auto& [key, value] : data_.items()) {
        const bool changed = !baseline_.contains(key) || baseline_[key] != value;
        if (changed || !merged.contains(key)) {
            merged[key] = value;
        }
    }
    for (auto& [key, value] : baseline_.items()) {
        if (!data_.contains(key)) {
            merged.erase(key);
        }
    }
    data_ = merged;

    auto temporary = path_;
    temporary += L".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream.is_open()) {
            logging::error("تعذّر فتح ملف الإعدادات المؤقت");
            return false;
        }
        // ensure_ascii=False في بايثون: نكتب UTF-8 كما هو.
        stream << data_.dump(2, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
        stream.flush();
        if (!stream.good()) {
            logging::error("تعذّرت كتابة ملف الإعدادات المؤقت (القرص ممتلئ؟)");
            stream.close();
            std::filesystem::remove(temporary, error);
            return false;
        }
    }

    // نسخة ثانية تقلع تقرأ الملف لحظةً فيرفض ويندوز استبداله: محاولات قصيرة
    bool replaced = false;
    for (int attempt = 0; attempt < 5 && !replaced; ++attempt) {
        if (attempt > 0) {
            Sleep(40);
        }
        replaced = MoveFileExW(temporary.c_str(), path_.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    }
    if (!replaced) {
        logging::error("تعذّر استبدال settings.json، رمز " + std::to_string(GetLastError()));
        std::filesystem::remove(temporary, error);
        return false;
    }
    dirty_ = false;
    baseline_ = data_;
    return true;
}

// ----------------------------------------------------------------- القراءة الآمنة

bool Settings::boolValue(const char* key, bool fallback) const {
    const auto it = data_.find(key);
    if (it == data_.end()) return fallback;
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0.0;
    return fallback;
}

bool Settings::exportTo(const std::filesystem::path& path) const {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        text = data_.dump(2, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

bool Settings::importFrom(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    nlohmann::ordered_json loaded;
    try {
        loaded = nlohmann::ordered_json::parse(in);
    } catch (const std::exception&) {
        return false;
    }
    if (!loaded.is_object()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = loaded.begin(); it != loaded.end(); ++it) {
            data_[it.key()] = it.value();
        }
        dirty_ = true;
    }
    return save();
}

bool Settings::flag(const char* key, bool fallback) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boolValue(key, fallback);
}

std::string Settings::text(const char* key, const std::string& fallback) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stringValue(key, fallback);
}

void Settings::setText(const char* key, const std::string& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_[key] = value;
    dirty_ = true;
}

void Settings::setNull(const char* key) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_[key] = nullptr;
    dirty_ = true;
}

std::vector<std::string> Settings::textList(const char* key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> result;
    const auto it = data_.find(key);
    if (it == data_.end() || !it->is_array()) {
        return result;
    }
    for (const auto& item : *it) {
        if (item.is_string()) {
            result.push_back(item.get<std::string>());
        }
    }
    return result;
}

void Settings::setTextList(const char* key, const std::vector<std::string>& values) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto list = nlohmann::ordered_json::array();
    for (const auto& value : values) {
        list.push_back(value);
    }
    data_[key] = std::move(list);
    dirty_ = true;
}

void Settings::setJsonValue(const char* key, const nlohmann::ordered_json& value) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_[key] = value;
    dirty_ = true;
}

nlohmann::ordered_json Settings::jsonValue(const char* key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find(key);
    return it == data_.end() ? nlohmann::ordered_json() : *it;
}

bool Settings::hasList(const char* key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find(key);
    return it != data_.end() && it->is_array();
}

void Settings::setFlag(const char* key, bool value) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_[key] = value;
    dirty_ = true;
}

void Settings::setNumber(const char* key, long long value) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_[key] = value;
    dirty_ = true;
}

std::string Settings::rawValue(const char* key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find(key);
    if (it == data_.end()) {
        return "-";
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    if (it->is_boolean()) {
        return it->get<bool>() ? "True" : "False";  // كما يكتبها بايثون
    }
    return it->dump();
}

long long Settings::number(const char* key, long long fallback) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return intValue(key, fallback);
}

std::string Settings::customShortcut(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find("custom_shortcuts");
    if (it == data_.end() || !it->is_object()) {
        return {};
    }
    const auto entry = it->find(id);
    if (entry == it->end() || !entry->is_string()) {
        return {};
    }
    return entry->get<std::string>();
}

long long Settings::intValue(const char* key, long long fallback) const {
    const auto it = data_.find(key);
    if (it == data_.end()) return fallback;
    if (it->is_number_integer()) return it->get<long long>();
    if (it->is_number_float()) {
        const double value = it->get<double>();
        return std::isfinite(value) ? static_cast<long long>(value) : fallback;
    }
    if (it->is_string()) {
        try {
            return std::stoll(it->get<std::string>());
        } catch (...) {
            return fallback;
        }
    }
    return fallback;
}

std::string Settings::stringValue(const char* key, const std::string& fallback) const {
    const auto it = data_.find(key);
    if (it == data_.end() || !it->is_string()) return fallback;
    return it->get<std::string>();
}

// ----------------------------------------------------------------- الإعدادات

std::string Settings::language() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stringValue("language", "ar");
}

void Settings::setLanguage(const std::string& language) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stringValue("language", "ar") != language) {
        data_["language"] = language;
        dirty_ = true;
    }
}

int Settings::volume() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(std::clamp<long long>(intValue("volume", 100), 0, 100));
}

void Settings::setVolume(int volume) {
    std::lock_guard<std::mutex> lock(mutex_);
    const int value = std::clamp(volume, 0, 100);
    if (intValue("volume", -1) != value) {
        data_["volume"] = value;
        dirty_ = true;
    }
}

bool Settings::resumeLast() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boolValue("resume_on_start", true);
}

void Settings::setResumeLast(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_["resume_on_start"] = enabled;
    dirty_ = true;
}

bool Settings::singleLetterShortcuts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boolValue("single_key_shortcuts", true);
}

void Settings::setSingleLetterShortcuts(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_["single_key_shortcuts"] = enabled;
    dirty_ = true;
}

int Settings::seekStep(const std::string& kind) const {
    const auto rule = kSeekSteps.find(kind);
    if (rule == kSeekSteps.end()) {
        return 10;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string key = "seek_step_" + kind;
    const long long value = intValue(key.c_str(), rule->second.fallback);
    if (value < rule->second.low || value > rule->second.high) {
        return rule->second.fallback;
    }
    return static_cast<int>(value);
}

bool Settings::autoResume() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boolValue("auto_resume", true);
}

bool Settings::smartRewind() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boolValue("smart_rewind", true);
}

std::string Settings::onPlaybackEndedAction() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string value = stringValue("on_playback_ended_action", "next_file");
    if (value != "next_file" && value != "repeat_file" && value != "none") {
        return "next_file";
    }
    return value;
}

bool Settings::announceAccessibility() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boolValue("announce_accessibility", true);
}

void Settings::setAnnounceAccessibility(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_["announce_accessibility"] = enabled;
    dirty_ = true;
}

bool Settings::isAnnouncementEnabled(const std::string& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!boolValue("announce_accessibility", true)) {
        return false;
    }
    if (key.empty()) {
        return true;
    }
    return boolValue(key.c_str(), true);
}

std::string Settings::lastMedia() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stringValue("last_media", "");
}

void Settings::setLastMedia(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stringValue("last_media", "") != path) {
        data_["last_media"] = path;
        dirty_ = true;
    }
}

int Settings::maxRecentFiles() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(std::clamp(intValue("max_recent_files", kDefaultMaxRecentFiles),
                                       kMinMaxRecentFiles, kMaxMaxRecentFiles));
}

std::vector<std::string> Settings::recentFiles() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> result;
    for (const auto& item : data_["recent_files"]) {
        if (item.is_string()) {
            result.push_back(item.get<std::string>());
        }
    }
    return result;
}

void Settings::addRecentFile(const std::string& path) {
    const std::size_t limit = static_cast<std::size_t>(maxRecentFiles());
    std::lock_guard<std::mutex> lock(mutex_);
    nlohmann::ordered_json list = nlohmann::ordered_json::array();
    list.push_back(path);
    for (const auto& item : data_["recent_files"]) {
        if (list.size() >= limit) {
            break;
        }
        if (item.is_string() && item.get<std::string>() != path) {
            list.push_back(item);
        }
    }
    data_["recent_files"] = std::move(list);
    dirty_ = true;
}

double Settings::positionFor(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto& positions = data_["last_positions"];
    const auto it = positions.find(path);
    if (it == positions.end() || !it->is_number()) {
        return 0.0;
    }
    return std::max(0.0, it->get<double>());
}

void Settings::setPosition(const std::string& path, double seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& positions = data_["last_positions"];
    // الحذف ثم الإضافة ينقل الملف إلى آخر القائمة: الأقدم استعمالًا يُحذف أولًا.
    positions.erase(path);
    positions[path] = std::max(0.0, seconds);
    trimOldest(positions, kMaxRememberedPositions);
    dirty_ = true;
}

void Settings::clearPosition(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (data_["last_positions"].erase(path) > 0) {
        dirty_ = true;
    }
}

double Settings::fileSpeed(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto& speeds = data_["file_speeds"];
    const auto it = speeds.find(path);
    if (it == speeds.end() || !it->is_number()) {
        return 1.0;
    }
    const double value = it->get<double>();
    return value >= kMinPlaybackSpeed && value <= kMaxPlaybackSpeed ? value : 1.0;
}

void Settings::setFileSpeed(const std::string& path, double speed) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& speeds = data_["file_speeds"];
    const double value = std::clamp(speed, kMinPlaybackSpeed, kMaxPlaybackSpeed);
    speeds.erase(path);
    if (std::abs(value - 1.0) >= 0.01) {
        speeds[path] = std::round(value * 100.0) / 100.0;
    }
    trimOldest(speeds, kMaxRememberedPositions);
    dirty_ = true;
}

// ------------------------------------------------------------------ العلامات

namespace {

constexpr std::size_t kMaxBookmarksPerFile = 50;  // _MAX_BOOKMARKS_PER_FILE

// موضع العنصر: {"at": ..., "name": ...} أو رقم مجرد (الصيغة القديمة).
bool bookmarkAt(const nlohmann::ordered_json& item, double* at) {
    if (item.is_object()) {
        const auto found = item.find("at");
        if (found == item.end() || !found->is_number()) {
            return false;
        }
        *at = found->get<double>();
        return true;
    }
    if (item.is_number()) {
        *at = item.get<double>();
        return true;
    }
    return false;
}

std::string trimmed(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

}  // namespace

std::vector<Bookmark> Settings::bookmarks(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Bookmark> result;
    const auto all = data_.find("bookmarks");
    if (all == data_.end() || !all->is_object()) {
        return result;
    }
    const auto points = all->find(path);
    if (points == all->end() || !points->is_array()) {
        return result;
    }
    for (const auto& item : *points) {
        Bookmark bookmark;
        if (!bookmarkAt(item, &bookmark.at)) {
            continue;
        }
        if (item.is_object()) {
            const auto name = item.find("name");
            if (name != item.end() && name->is_string()) {
                bookmark.name = name->get<std::string>();
            }
        }
        result.push_back(std::move(bookmark));
    }
    std::stable_sort(result.begin(), result.end(),
                     [](const Bookmark& a, const Bookmark& b) { return a.at < b.at; });
    return result;
}

std::string Settings::bookmarkName(const std::string& path, double seconds) const {
    for (const auto& bookmark : bookmarks(path)) {
        if (std::abs(bookmark.at - seconds) < 0.5) {
            return bookmark.name;
        }
    }
    return {};
}

bool Settings::addBookmark(const std::string& path, double seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& all = data_["bookmarks"];
    if (!all.is_object()) {
        all = nlohmann::ordered_json::object();
    }
    auto& points = all[path];
    if (!points.is_array()) {
        points = nlohmann::ordered_json::array();
    }
    for (const auto& item : points) {
        double at = 0.0;
        if (bookmarkAt(item, &at) && std::abs(at - seconds) < 0.5) {
            return false;
        }
    }
    points.push_back({{"at", seconds}, {"name", ""}});
    std::vector<nlohmann::ordered_json> items(points.begin(), points.end());
    std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
        double x = 0.0;
        double y = 0.0;
        bookmarkAt(a, &x);
        bookmarkAt(b, &y);
        return x < y;
    });
    if (items.size() > kMaxBookmarksPerFile) {
        items.erase(items.begin());
    }
    points = nlohmann::ordered_json::array();
    for (auto& item : items) {
        points.push_back(std::move(item));
    }
    dirty_ = true;
    return true;
}

bool Settings::renameBookmark(const std::string& path, double seconds, const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto all = data_.find("bookmarks");
    if (all == data_.end() || !all->is_object()) {
        return false;
    }
    auto points = all->find(path);
    if (points == all->end() || !points->is_array()) {
        return false;
    }
    for (auto& item : *points) {
        double at = 0.0;
        if (bookmarkAt(item, &at) && std::abs(at - seconds) < 0.5) {
            item = {{"at", at}, {"name", trimmed(name)}};
            dirty_ = true;
            return true;
        }
    }
    return false;
}

bool Settings::removeBookmark(const std::string& path, double seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto all = data_.find("bookmarks");
    if (all == data_.end() || !all->is_object()) {
        return false;
    }
    auto points = all->find(path);
    if (points == all->end() || !points->is_array()) {
        return false;
    }
    for (std::size_t i = 0; i < points->size(); ++i) {
        double at = 0.0;
        if (bookmarkAt((*points)[i], &at) && std::abs(at - seconds) < 0.5) {
            points->erase(i);
            if (points->empty()) {
                all->erase(path);
            }
            dirty_ = true;
            return true;
        }
    }
    return false;
}

void Settings::clearBookmarks(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto all = data_.find("bookmarks");
    if (all != data_.end() && all->is_object()) {
        all->erase(path);
        dirty_ = true;
    }
}

// ------------------------------------------------------------------- المعادل

std::string Settings::equalizerMode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string mode = stringValue("equalizer_mode", equalizer::kModeOff);
    return equalizer::isValidMode(mode) ? mode : equalizer::kModeOff;
}

void Settings::setEqualizerMode(const std::string& mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_["equalizer_mode"] = equalizer::isValidMode(mode) ? mode : equalizer::kModeOff;
    dirty_ = true;
}

std::pair<double, std::vector<double>> Settings::equalizerCustom() const {
    std::lock_guard<std::mutex> lock(mutex_);
    double preamp = 0.0;
    const auto p = data_.find("equalizer_custom_preamp");
    if (p != data_.end() && p->is_number()) {
        preamp = equalizer::clampGain(p->get<double>());
    }
    std::vector<double> bands;
    const auto b = data_.find("equalizer_custom_bands");
    if (b != data_.end() && b->is_array()) {
        for (const auto& value : *b) {
            if (static_cast<int>(bands.size()) >= equalizer::kBandCount) {
                break;
            }
            bands.push_back(value.is_number() ? equalizer::clampGain(value.get<double>()) : 0.0);
        }
    }
    bands.resize(equalizer::kBandCount, 0.0);
    return {preamp, bands};
}

void Settings::setEqualizerCustom(double preamp, const std::vector<double>& bands) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_["equalizer_custom_preamp"] = equalizer::clampGain(preamp);
    auto values = nlohmann::ordered_json::array();
    for (int i = 0; i < equalizer::kBandCount; ++i) {
        values.push_back(i < static_cast<int>(bands.size()) ? equalizer::clampGain(bands[i]) : 0.0);
    }
    data_["equalizer_custom_bands"] = values;
    dirty_ = true;
}

bool Settings::hasEqualizerCustom() const {
    const auto [preamp, bands] = equalizerCustom();
    return preamp != 0.0 || std::any_of(bands.begin(), bands.end(), [](double v) { return v != 0.0; });
}

std::optional<WindowGeometry> Settings::windowGeometry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = data_.find("window_geometry");
    if (it == data_.end() || !it->is_array() || it->size() != 4) {
        return std::nullopt;
    }
    int values[4] = {};
    for (std::size_t i = 0; i < 4; ++i) {
        if (!(*it)[i].is_number()) {
            return std::nullopt;
        }
        values[i] = static_cast<int>((*it)[i].get<double>());
    }
    // بنفس ترتيب بايثون: [عرض، ارتفاع، س، ص].
    if (values[0] < 200 || values[1] < 150) {
        return std::nullopt;
    }
    return WindowGeometry{values[0], values[1], values[2], values[3]};
}

void Settings::setWindowGeometry(const WindowGeometry& geometry) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_["window_geometry"] = {geometry.width, geometry.height, geometry.x, geometry.y};
    dirty_ = true;
}

bool Settings::isDirty() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dirty_;
}

void Settings::markClean() {
    std::lock_guard<std::mutex> lock(mutex_);
    dirty_ = false;
}

}  // namespace ump
