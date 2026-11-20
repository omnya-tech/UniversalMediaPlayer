#pragma once

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// طلبات HTTP بسيطة عبر WinHTTP (مدمج في ويندوز 7 وما بعده)، للأدلة.
namespace ump::http {

// تعذّر الطلب أو جاء رد خطأ.
class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Request {
    std::string url;
    std::string accept = "application/json";
    // جسم POST بصيغة application/x-www-form-urlencoded؛ فارغ: GET.
    std::string formBody;
    int timeoutSeconds = 30;
    std::size_t maxBytes = 64 * 1024 * 1024;
};

// جسم الرد، أو Error. User-Agent فيه اسم البرنامج ورقم إصداره وحده.
std::string fetch(const Request& request);
std::string get(const std::string& url, const std::string& accept = "application/json");

// ترميز نص لخانة الرابط (quote) أو لمعاملات النموذج (urlencode: المسافة +).
std::string quote(const std::string& text, const std::string& safe = "/");
std::string urlencode(const std::vector<std::pair<std::string, std::string>>& params);

}  // namespace ump::http
