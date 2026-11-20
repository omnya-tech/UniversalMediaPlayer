#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace ump {

// قائمة التشغيل كما في core/playlist.py: العنصر الحالي ومؤشر عليه،
// والتالي والسابق بلا لفّ (الآخر لا يعود للأول).
class Playlist {
public:
    void clear();
    bool empty() const { return entries_.empty(); }
    std::size_t size() const { return entries_.size(); }

    const std::vector<std::string>& entries() const { return entries_; }
    int currentIndex() const { return currentIndex_; }
    std::string current() const;

    void loadSingle(const std::string& entry);

    // يحمّل وسائط المجلد، والملف المطلوب هو الحالي. وإن لم يكن ضمن
    // المدعوم (أو تعذّرت قراءة المجلد) تصبح القائمة ملفًا واحدًا.
    bool loadFolderOf(const std::string& filePath);

    // قائمة جاهزة بترتيب معيّن (ألبوم أو قائمة محفوظة). تُقبل الروابط،
    // والملفات التي تمرّ على isMediaFile.
    bool setEntries(const std::vector<std::string>& entries, const std::string& initialPath = {});

    // يضيف الصالح فقط، ويرجّع عدد ما أُضيف.
    std::size_t add(const std::vector<std::string>& entries);

    bool moveTo(int index);
    bool next();
    bool previous();

    bool hasNext() const;
    bool hasPrevious() const;

    int indexOf(const std::string& entry) const;
    std::string at(int index) const;

    // يحذف العنصر الحالي ويجعل المؤشر على ما يليه (أو ما قبله في آخر القائمة).
    bool removeCurrent();

    // يحذف عنصرًا بعينه، ويحافظ على المؤشر على العنصر الحالي إن أمكن.
    bool removeAt(int index);

    // يحرّك عنصرًا خطوة لأعلى (-1) أو لأسفل (1)، ويرجّع مكانه الجديد أو -1.
    int move(int index, int step);

private:
    std::vector<std::string> entries_;
    int currentIndex_ = -1;
};

}  // namespace ump
