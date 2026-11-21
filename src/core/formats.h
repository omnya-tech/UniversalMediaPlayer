#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace ump::formats {

// امتدادات الوسائط المدعومة، مطابقة لمجموعتي AUDIO_EXTENSIONS و
// VIDEO_EXTENSIONS في النسخة البايثون (core/playlist.py).
bool isAudioExtension(const std::string& extension);
bool isVideoExtension(const std::string& extension);
bool isSupportedExtension(const std::string& extension);

bool isPlaylistExtension(const std::string& extension);
bool isSubtitleExtension(const std::string& extension);

// الامتداد بحروف صغيرة مع النقطة، أو "" لو لا يوجد.
std::string extensionOf(const std::string& path);

// http:// وhttps:// وrtsp:// وrtmp:// وmms:// وغيرها: لا وجود على القرص.
bool isStreamUrl(const std::string& text);

// ملف وسائط موجود بامتداد مدعوم.
bool isMediaFile(const std::string& path);

// اسم العرض: اسم الملف بلا امتداد، أو الرابط كما هو.
std::string displayName(const std::string& path);
std::string streamDisplayName(const std::string& url);

// m:ss أو h:mm:ss، كما في gui/format_utils.py.
std::string formatTime(double seconds);

// ملفات المجلد المدعومة مرتبة أبجديًا بلا حساسية لحالة الأحرف.
std::vector<std::string> listMediaInFolder(const std::filesystem::path& folder);

// محتوى m3u/m3u8/pls (المسارات النسبية تُحل من مجلد الملف نفسه).
// titles (اختياري): اسم كل عنصر له اسم في الملف (#EXTINF وTitleN)، بمساره.
std::vector<std::string> parsePlaylistFile(const std::filesystem::path& file,
                                           std::map<std::string, std::string>* titles = nullptr);

}  // namespace ump::formats
