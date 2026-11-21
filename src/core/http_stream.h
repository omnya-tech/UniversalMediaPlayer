#pragma once

#include <memory>
#include <string>

#include "core/http_client.h"

namespace ump::http {

// قراءة بث متواصل من رابط (إذاعة) قطعةً قطعة، لحفظه بـ FFmpeg. عبر WinHTTP،
// وخوادم SHOUTcast القديمة التي ترد «ICY 200 OK» بدل HTTP عبر اتصال مباشر.
// abort() من خيط آخر يقطع القراءة المنتظرة.
class Stream {
public:
    Stream();
    ~Stream();
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;

    // يفتح الرابط ويقرأ رؤوس الرد؛ Error لو تعذّر.
    void open(const std::string& url, int timeoutSeconds = 30);
    // بايتات مقروءة (>0)، أو 0 عند النهاية، أو -1 عند خطأ أو قطع.
    int read(char* buffer, int size);
    void abort();
    bool aborted() const;
    const std::string& contentType() const;
    // الرابط بعد أي إحالة (WinHTTP يتبعها)، أو الأصلي.
    const std::string& finalUrl() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ump::http
