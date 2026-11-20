#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ump {

// فصل في كتاب صوتي أو فيديو، كما في core/chapters.py.
struct Chapter {
    double start = 0.0;
    double end = 0.0;
    std::string title;  // UTF-8، وقد يكون فارغًا
};

namespace chapters {

// الرجوع للفصل السابق: قبل هذه الثواني من بداية الفصل الحالي يُعتبر المستخدم
// في أوله فيرجع للسابق، وبعدها يرجع لأول الفصل الحالي.
constexpr double kRestartThreshold = 3.0;

// فصول ID3 (إطارات CHAP) في ملفات mp3: VLC 3 لا يقرؤها، والنسخة البايثون
// تقرؤها عبر FFmpeg. فارغة لو لا فصول أو تعذّرت القراءة.
std::vector<Chapter> readId3Chapters(const std::filesystem::path& path);

// ترتيب بالبداية، وفصل واحد يغطي الملف كله ليس فصولًا يُتنقل بينها.
std::vector<Chapter> normalize(std::vector<Chapter> chapters);

// رقم الفصل (من الصفر) الذي فيه الموضع، أو لا شيء قبل أول فصل.
std::optional<int> indexAt(const std::vector<Chapter>& chapters, double position);

// الفصل التالي للموضع، أو لا شيء لو هذا آخر فصل.
std::optional<int> nextIndex(const std::vector<Chapter>& chapters, double position);

// أول الفصل الحالي لو تجاوز المستخدم بدايته بأكثر من kRestartThreshold،
// وإلا الفصل الذي قبله.
int previousIndex(const std::vector<Chapter>& chapters, double position);

}  // namespace chapters
}  // namespace ump
