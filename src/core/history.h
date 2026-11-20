#pragma once

#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace ump {

// سطر في سجل الاستماع (history.json المشترك مع النسخة البايثون).
struct HistoryEntry {
    std::string path;
    std::string title;
    bool stream = false;
    double when = 0.0;  // ثوانٍ منذ 1970 كما في time.time()
    double position = 0.0;
    double duration = 0.0;
};

// سجل الاستماع كما في core/listening_history.py: ما سُمع ومتى وإلى أين وصل
// المستخدم فيه. فتح الشيء نفسه خلال ساعة يحدّث سطره ولا يضيف سطرًا، والحد
// 300 سطر. الحفظ في ملف مؤقت ثم يحل محل القديم.
class ListeningHistory {
public:
    explicit ListeningHistory(std::filesystem::path path);

    bool save() const;
    void recordOpen(const std::string& path, const std::string& title, bool stream, double now);
    void updatePosition(const std::string& path, double position, double duration);
    std::vector<HistoryEntry> newestFirst() const;
    // يحذف السطر الذي ترتيبه index في newestFirst().
    void removeNewest(std::size_t index);
    void clear();

private:
    std::filesystem::path path_;
    mutable std::mutex mutex_;
    std::vector<HistoryEntry> entries_;  // الأقدم أولًا، كما في الملف
};

}  // namespace ump
