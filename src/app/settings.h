#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace ump {

// علامة في ملف: الثانية واسم اختياري (bookmarks في الملف المشترك).
struct Bookmark {
    double at = 0.0;
    std::string name;
};

struct WindowGeometry {
    int width = 0;
    int height = 0;
    int x = 0;
    int y = 0;
};

// إعدادات المستخدم بنفس ملف النسخة البايثون (%APPDATA%\Omnya\settings.json)
// وبأسماء المفاتيح والحدود نفسها (core/settings.py وcore/settings_media.py)،
// فمن يجرّب نسخة C++ يجد صوته ومواضعه وآخر ملفاته.
//
// ordered_json يحفظ ترتيب الإدراج مثل قاموس بايثون: "الأقدم يُحذف أولًا"
// في المواضع والسرعات يعتمد على ذلك.
class Settings {
public:
    Settings();

    // تُستدعى بعد تهيئة السجل حتى تصل تحذيرات القراءة إليه.
    void load();
    bool save();

    std::string language() const;
    void setLanguage(const std::string& language);

    int volume() const;
    void setVolume(int volume);

    bool resumeLast() const;
    void setResumeLast(bool enabled);

    bool autoResume() const;
    bool smartRewind() const;

    // إجراء نهاية الملف: "next_file" أو "repeat_file" أو "none".
    std::string onPlaybackEndedAction() const;

    // المفتاح الرئيسي للإعلانات، ومفتاح كل فئة (announce_file_loaded...).
    bool announceAccessibility() const;
    void setAnnounceAccessibility(bool enabled);
    bool isAnnouncementEnabled(const std::string& key) const;

    // single_key_shortcuts كما في النسخة البايثون.
    bool singleLetterShortcuts() const;
    void setSingleLetterShortcuts(bool enabled);

    // خطوات التقديم: "normal" و"ctrl" و"shift" و"alt" و"ctrl_shift".
    int seekStep(const std::string& kind) const;

    std::string lastMedia() const;
    void setLastMedia(const std::string& path);

    int maxRecentFiles() const;
    std::vector<std::string> recentFiles() const;
    void addRecentFile(const std::string& path);

    // المواضع بالثواني، كما تخزّنها النسخة البايثون (last_positions).
    double positionFor(const std::string& path) const;
    void setPosition(const std::string& path, double seconds);
    void clearPosition(const std::string& path);

    // سرعة كل ملف (file_speeds)، 1.0 إن لم تُحفظ.
    double fileSpeed(const std::string& path) const;
    void setFileSpeed(const std::string& path, double speed);

    // العلامات كما في core/settings_media.py: مرتبة بالوقت، والعلامتان
    // في نصف ثانية واحدة علامة واحدة، وحد 50 علامة للملف. تُقبل الصيغة
    // القديمة (أرقام مجردة بلا أسماء).
    std::vector<Bookmark> bookmarks(const std::string& path) const;
    std::string bookmarkName(const std::string& path, double seconds) const;
    bool addBookmark(const std::string& path, double seconds);
    bool renameBookmark(const std::string& path, double seconds, const std::string& name);
    bool removeBookmark(const std::string& path, double seconds);
    void clearBookmarks(const std::string& path);

    // المعادل (equalizer_mode وequalizer_custom_preamp/bands).
    std::string equalizerMode() const;
    void setEqualizerMode(const std::string& mode);
    // (التضخيم المسبق، عشر قيم) صالحة ومحصورة في الحدود دائمًا.
    std::pair<double, std::vector<double>> equalizerCustom() const;
    void setEqualizerCustom(double preamp, const std::vector<double>& bands);
    bool hasEqualizerCustom() const;

    std::optional<WindowGeometry> windowGeometry() const;
    void setWindowGeometry(const WindowGeometry& geometry);

    bool isDirty() const;

    // تصدير الإعدادات واستيرادها (export_to وimport_from): الاستيراد يدمج
    // مفاتيح الملف فوق الحالية ثم يحفظ.
    bool exportTo(const std::filesystem::path& path) const;
    bool importFrom(const std::filesystem::path& path);
    void markClean();

    // قراءة أي مفتاح بسيط من الملف المشترك، للمزايا التي لم تُنقل بعد
    // (قوائمها تعرض حالتها كما في النسخة البايثون).
    bool flag(const char* key, bool fallback) const;
    std::string text(const char* key, const std::string& fallback) const;
    long long number(const char* key, long long fallback) const;
    // القيمة كما في الملف نصًا (للتقرير التشخيصي)، أو "-".
    std::string rawValue(const char* key) const;
    void setText(const char* key, const std::string& value);
    void setFlag(const char* key, bool value);
    void setNumber(const char* key, long long value);
    // null في الملف (قيمة None عند النسخة البايثون).
    void setNull(const char* key);
    // قائمة نصوص من الملف، وهل المفتاح قائمة أصلًا.
    std::vector<std::string> textList(const char* key) const;
    bool hasList(const char* key) const;
    void setTextList(const char* key, const std::vector<std::string>& values);
    // القيمة كما في الملف (null لو غائبة)، للقيم المركّبة.
    nlohmann::ordered_json jsonValue(const char* key) const;
    void setJsonValue(const char* key, const nlohmann::ordered_json& value);

    // اختصار غيّره المستخدم من خيارات النسخة البايثون (custom_shortcuts)،
    // أو "" إن لم يغيّره.
    std::string customShortcut(const std::string& id) const;

    static constexpr double kMinPlaybackSpeed = 0.5;
    static constexpr double kMaxPlaybackSpeed = 2.0;

private:
    nlohmann::ordered_json data_;
    // الملف كما قُرئ أو كُتب آخر مرة: الفرق بينه وبين data_ هو ما غيّرته هذه النسخة
    nlohmann::ordered_json baseline_;
    std::filesystem::path path_;
    mutable std::mutex mutex_;
    bool dirty_ = false;

    void ensureDefaults();

    // قراءة آمنة: القيمة الغائبة أو من نوع آخر (null مثلًا) ترجع fallback
    // بدل رمي استثناء يُسقط البرنامج.
    bool boolValue(const char* key, bool fallback) const;
    long long intValue(const char* key, long long fallback) const;
    std::string stringValue(const char* key, const std::string& fallback) const;
};

}  // namespace ump
