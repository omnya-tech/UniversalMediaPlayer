#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace ump::ipc {

struct Message {
    std::string command = "OPEN";
    std::vector<std::string> paths;
};

enum class Role {
    Primary,      // أول نسخة: تملك القفل وخادم الاتصال
    Secondary,    // أرسلت الأمر لنسخة تعمل بالفعل
    Failed,       // نسخة أخرى تعمل لكن لم تستجب
};

// يستحوذ على القفل إن لم تكن هناك نسخة تعمل، ويكتب رمز هذا التشغيل.
// وإن كانت هناك نسخة: يقرأ رمزها ويرسل message. القفل المرتجع من
// Primary يجب أن يبقى مفتوحًا حتى نهاية البرنامج (releasePrimaryInstance).
Role claimInstance(const Message& message, void** mutexHandle, std::string* error);

void releasePrimaryInstance(void* mutexHandle);

// رمز النسخة الحالية (32 حرفًا hex)، أو "" إن تعذّر.
const std::string& token();

class Server {
public:
    using Handler = std::function<void(Message)>;

    bool start(Handler handler, std::string* error);
    void stop();
    ~Server();

private:
    void run();

    Handler handler_;
    void* pipe_ = nullptr;       // أول نسخة من القناة، تُنشأ في start فيُعرف فشلها فورًا
    void* stopEvent_ = nullptr;  // stop تُطلقه فيخرج run من أي انتظار
    void* thread_ = nullptr;
    std::atomic<bool> running_{false};
};

}  // namespace ump::ipc
