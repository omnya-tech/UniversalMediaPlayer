#pragma once

#include <string>

// التعرف على ملفات الوسائط من محتواها لا من امتدادها (core/media_probe.py):
// الملف بلا امتداد أو بامتداد مجهول (.dat من كاميرا)، أو صوت باسم .mp4.
// فحص سريع لأول البايتات أولًا، ثم FFmpeg لما له بصمة وسائط فقط.
namespace ump::media_probe {

// بامتداده المعروف، أو بمحتواه لو امتداده مجهول.
bool isMediaFile(const std::string& path);
// فيه صورة متحركة؟ من المحتوى، وإلا من الامتداد.
bool hasVideo(const std::string& path);
// قنوات أول مسار صوت (0: غير معروف)
int audioChannels(const std::string& path);
// اسم الصيغة للعرض: الامتداد المعروف، وإلا اسم الصيغة من المحتوى.
std::string formatLabel(const std::string& path);
// أول بايتات ملف أو بث فيها بصمة حاوية وسائط؟
bool looksLikeMediaBytes(const unsigned char* head, std::size_t size);

}  // namespace ump::media_probe
