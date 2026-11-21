#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

// التحقق من وجود إصدار أحدث على GitHub (core/update_check.py): آخر إصدار منشور
// (لا المسودات ولا التجريبية)، بطلب واحد بلا أي معلومة عن المستخدم. والحزمة
// التي يصفها update.json يُنزّلها البرنامج بنفسه، ولا يبقيها إلا إذا طابق
// حجمها وبصمتها SHA-256 ما أعلنه الإصدار.
namespace ump::update_check {

constexpr const char* kRepository = "omnya-tech/UniversalMediaPlayer";
constexpr const char* kReleasesPage = "https://github.com/omnya-tech/UniversalMediaPlayer/releases";

class CheckError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// فشل التنزيل؛ verify: ما وصل ليس ما أعلنه الإصدار.
class DownloadError : public std::runtime_error {
public:
    explicit DownloadError(bool verify) : std::runtime_error(verify ? "verify" : "download"), verify_(verify) {}
    bool verify() const { return verify_; }

private:
    bool verify_;
};

struct Package {
    std::string url;
    std::string sha256;  // بحروف صغيرة
    long long size = 0;
};

struct Release {
    std::string version;
    std::string pageUrl;
    std::string notes;
    std::string installerUrl;
    std::optional<Package> package;
};

// «v1.5.10» أو «1.5» إلى (1, 5, 10) / (1, 5, 0).
std::optional<std::array<int, 3>> parseVersion(const std::string& text);
bool isNewer(const std::string& remote, const std::string& local);
const std::string& currentVersion();

// آخر إصدار منشور، أو لا شيء لو لا إصدار بعد؛ CheckError لو تعذّر.
std::optional<Release> fetchLatestRelease();

// ينزّل الحزمة إلى target. progress(النسبة) مع كل نسبة جديدة. الملف لا يظهر
// باسمه إلا كاملًا ومطابقًا لما أعلنه الإصدار.
void downloadPackage(const Package& package, const std::wstring& target, const std::function<void(int)>& progress,
                     const std::atomic<bool>& cancel);

}  // namespace ump::update_check
