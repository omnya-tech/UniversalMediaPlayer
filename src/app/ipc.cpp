#include "app/ipc.h"

#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "app/logging.h"
#include "app/paths.h"

namespace ump::ipc {
namespace {

// القفل في مساحة جلسة الدخول (Local): لكل مستخدم داخل على الجهاز نسخته
constexpr const wchar_t* kMutexName = L"UniversalMediaPlayerMutex_48215";
constexpr int kConnectAttempts = 50;      // 10 ثوانٍ: إقلاع بارد على جهاز بطيء
constexpr int kConnectDelayMs = 200;
constexpr int kReadTimeoutSeconds = 5;
constexpr DWORD kPipeBufferBytes = 64 * 1024;
constexpr std::size_t kMaxReaders = 16;   // أوامر تُقرأ في وقت واحد

std::string g_token;
std::mutex g_tokenMutex;

// معرّف المستخدم الحالي نصًا (S-1-5-21-...)، أو "" لو تعذّر
std::wstring currentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }
    std::wstring result;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buffer(size);
    if (size > 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        LPWSTR text = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) {
            result = text;
            LocalFree(text);
        }
    }
    CloseHandle(token);
    return result;
}

// القنوات المسماة مشتركة بين كل من على الجهاز، بخلاف القفل: الجلسة والمستخدم
// في الاسم يجعلان لكل منهم قناته، فلا يصل أمر إلى نسخة غير نسخته.
const std::wstring& pipeName() {
    static const std::wstring name = [] {
        DWORD session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &session);
        return L"\\\\.\\pipe\\UniversalMediaPlayer-" + std::to_wstring(session) + L"-" + currentUserSid();
    }();
    return name;
}

std::string readTokenFile() {
    std::ifstream stream(paths::tokenFile(), std::ios::binary);
    if (!stream.is_open()) {
        return {};
    }
    std::string value;
    std::getline(stream, value);
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ')) {
        value.pop_back();
    }
    if (value.size() != 32 ||
        !std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        })) {
        return {};
    }
    return value;
}

std::string generateToken() {
    unsigned char bytes[16] = {};
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        // بديل نادر: مولّد النظام القياسي. الرمز يحمي فقط من أوامر
        // برامج أخرى على نفس الجهاز، وليس سرًا تشفيريًا طويل الأمد.
        for (auto& byte : bytes) {
            byte = static_cast<unsigned char>(std::rand() & 0xFF);
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string token;
    token.reserve(32);
    for (unsigned char byte : bytes) {
        token.push_back(kHex[byte >> 4]);
        token.push_back(kHex[byte & 0x0F]);
    }
    return token;
}

std::string writeTokenFile() {
    const std::string value = generateToken();
    std::ofstream stream(paths::tokenFile(), std::ios::binary | std::ios::trunc);
    if (!stream.is_open()) {
        logging::error("تعذّر كتابة ipc.token");
        return {};
    }
    stream << value;
    stream.flush();
    return value;
}

std::string buildPayload(const Message& message) {
    std::lock_guard<std::mutex> lock(g_tokenMutex);
    std::string payload = g_token;
    payload += '\n';
    payload += message.command;
    for (const auto& path : message.paths) {
        if (!path.empty()) {
            payload += '\n';
            payload += path;
        }
    }
    return payload;
}

bool sendPayload(const std::string& payload, std::string* error) {
    const std::string text = payload + '\n';
    for (int attempt = 0; attempt < kConnectAttempts; ++attempt) {
        // SECURITY_IDENTIFICATION: من يفتح القناة بدلنا لا يتقمص هويتنا
        HANDLE pipe = CreateFileW(pipeName().c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            const bool sent = WriteFile(pipe, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                              written == text.size();
            CloseHandle(pipe);
            if (sent) {
                return true;
            }
        } else if (GetLastError() == ERROR_PIPE_BUSY) {
            // النسخة الأخرى تقرأ أمرًا آخر الآن
            WaitNamedPipeW(pipeName().c_str(), kConnectDelayMs);
            continue;
        }
        // لم تنشئ القناة بعد (ما زالت تقلع)، أو بين أمرين
        std::this_thread::sleep_for(std::chrono::milliseconds(kConnectDelayMs));
    }
    if (error) *error = "لم تستجب النسخة الأخرى خلال المهلة";
    return false;
}

Message parsePayload(const std::string& data, const std::string& expectedToken) {
    Message message;
    std::vector<std::string> lines;
    std::string current;
    for (char c : data) {
        if (c == '\n') {
            if (!current.empty() && current.back() == '\r') {
                current.pop_back();
            }
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        if (current.back() == '\r') current.pop_back();
        lines.push_back(current);
    }
    if (lines.size() < 2 || lines[0] != expectedToken) {
        return {};
    }
    message.command = lines[1].empty() ? "OPEN" : lines[1];
    for (std::size_t i = 2; i < lines.size(); ++i) {
        if (!lines[i].empty()) {
            message.paths.push_back(lines[i]);
        }
    }
    return message;
}

}  // namespace

Role claimInstance(const Message& message, void** mutexHandle, std::string* error) {
    if (mutexHandle) *mutexHandle = nullptr;

    HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (!mutex) {
        if (error) *error = "تعذّر إنشاء قفل النسخة الواحدة";
        return Role::Failed;
    }
    const bool alreadyRunning = GetLastError() == ERROR_ALREADY_EXISTS;

    if (alreadyRunning) {
        CloseHandle(mutex);
        for (int attempt = 0; attempt < 10; ++attempt) {
            std::string existing;
            {
                std::lock_guard<std::mutex> lock(g_tokenMutex);
                g_token = readTokenFile();
                existing = g_token;
            }
            if (!existing.empty()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        if (g_token.empty()) {
            if (error) *error = "النسخة الأخرى تعمل لكن رمز الاتصال غير متاح";
            return Role::Failed;
        }
        if (sendPayload(buildPayload(message), error)) {
            return Role::Secondary;
        }
        return Role::Failed;
    }

    {
        std::lock_guard<std::mutex> lock(g_tokenMutex);
        g_token = writeTokenFile();
        if (g_token.empty()) {
            g_token = generateToken();
        }
    }
    if (mutexHandle) {
        *mutexHandle = mutex;
    } else {
        CloseHandle(mutex);
    }
    return Role::Primary;
}

void releasePrimaryInstance(void* mutexHandle) {
    if (mutexHandle) {
        CloseHandle(static_cast<HANDLE>(mutexHandle));
    }
}

const std::string& token() { return g_token; }

namespace {

// نسخة جديدة من القناة: للمستخدم نفسه والنظام وحدهما، ولا اتصال من جهاز آخر.
// مستوى سلامتها متوسط (ML;;NW;;;ME): لو فُتح البرنامج بصلاحية المسؤول (المثبّت
// يفتحه بعد التثبيت)، تبقى النسخ العادية قادرة على الكتابة فيها.
// first: الأولى فقط، فتفشل لو سبقنا برنامج آخر إلى الاسم بدل أن نشاركه فيه.
HANDLE createPipe(bool first) {
    const std::wstring sid = currentUserSid();
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (sid.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(
                           (L"D:P(A;;GA;;;" + sid + L")(A;;GA;;;SY)S:(ML;;NW;;;ME)").c_str(), SDDL_REVISION_1, &descriptor,
                           nullptr)) {
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    HANDLE pipe = CreateNamedPipeW(pipeName().c_str(),
                                   PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                   PIPE_UNLIMITED_INSTANCES, 0, kPipeBufferBytes, 0, &security);
    LocalFree(descriptor);
    return pipe;
}

// ينتظر عملية القناة أو طلب الإيقاف. true لو تمت العملية (ونتيجتها في transferred).
// المهلة تلغي العملية؛ timeoutMs = INFINITE للانتظار بلا حد.
bool awaitIo(HANDLE pipe, OVERLAPPED& overlapped, HANDLE stopEvent, DWORD timeoutMs, DWORD& transferred) {
    const HANDLE waits[] = {overlapped.hEvent, stopEvent};
    const DWORD result = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
    if (result != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &overlapped);
        GetOverlappedResult(pipe, &overlapped, &transferred, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &overlapped, &transferred, FALSE) != 0;
}

// يقرأ ما أرسلته نسخة متصلة حتى تغلق طرفها، في حدود المهلة والحجم، ثم يغلق القناة.
std::string readClient(HANDLE pipe, HANDLE stopEvent, const std::atomic<bool>& running) {
    std::string data;
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (overlapped.hEvent) {
        std::vector<char> buffer(65536);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kReadTimeoutSeconds);
        while (running && data.size() <= 32 * 1024 * 1024) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (left <= 0) {
                break;
            }
            ResetEvent(overlapped.hEvent);
            DWORD transferred = 0;
            bool done = ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &overlapped) != 0;
            if (done || GetLastError() == ERROR_IO_PENDING) {
                done = awaitIo(pipe, overlapped, stopEvent, static_cast<DWORD>(left), transferred);
            }
            // انتهى بإغلاق المرسل طرفه (ERROR_BROKEN_PIPE) أو بمهلة أو خطأ
            if (!done || transferred == 0) {
                break;
            }
            data.append(buffer.data(), transferred);
        }
        CloseHandle(overlapped.hEvent);
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return data;
}

}  // namespace

bool Server::start(Handler handler, std::string* error) {
    if (running_) {
        return true;
    }
    HANDLE pipe = createPipe(true);
    if (pipe == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (error) *error = "تعذّر إنشاء قناة الاتصال المحلي، رمز " + std::to_string(code);
        return false;
    }
    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) {
        CloseHandle(pipe);
        if (error) *error = "تعذّر إنشاء حدث الإيقاف";
        return false;
    }
    handler_ = std::move(handler);
    pipe_ = pipe;
    stopEvent_ = stopEvent;
    running_ = true;
    thread_ = new std::thread([this] { run(); });
    return true;
}

void Server::run() {
    struct Reader {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
    };
    std::vector<Reader> readers;
    const HANDLE stopEvent = static_cast<HANDLE>(stopEvent_);
    HANDLE pipe = static_cast<HANDLE>(pipe_);
    pipe_ = nullptr;
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent) {
        logging::error("IPC: تعذّر إنشاء حدث القراءة");
        CloseHandle(pipe);
        return;
    }
    while (running_) {
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = createPipe(false);
            if (pipe == INVALID_HANDLE_VALUE) {
                logging::error("IPC: تعذّر إنشاء قناة جديدة، رمز " + std::to_string(GetLastError()));
                // لا دوران سريع: محاولة كل ثانية حتى الإيقاف
                if (WaitForSingleObject(stopEvent, 1000) == WAIT_OBJECT_0) {
                    break;
                }
                continue;
            }
        }
        // انتظار نسخة ترسل أمرًا
        DWORD transferred = 0;
        ResetEvent(overlapped.hEvent);
        bool connected = ConnectNamedPipe(pipe, &overlapped) != 0;
        if (!connected) {
            const DWORD code = GetLastError();
            // ERROR_NO_DATA: أرسل وأغلق قبل أن ننتظره، وما أرسله ما زال في القناة
            if (code == ERROR_PIPE_CONNECTED || code == ERROR_NO_DATA) {
                connected = true;
            } else if (code == ERROR_IO_PENDING) {
                connected = awaitIo(pipe, overlapped, stopEvent, INFINITE, transferred);
            }
        }
        if (!connected || !running_) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            continue;
        }
        // كل نسخة متصلة تُقرأ في خيطها، وتُنشأ فورًا قناة للأمر التالي: نسخة
        // بطيئة أو معلّقة لا تؤخر غيرها.
        std::erase_if(readers, [](Reader& reader) {
            if (!*reader.finished) {
                return false;
            }
            reader.thread.join();
            return true;
        });
        if (readers.size() >= kMaxReaders) {
            // حد احتياطي: لا يتصل إلا المستخدم نفسه، فهذا لا يحدث عادةً
            logging::warning("IPC: اتصالات كثيرة في وقت واحد، يُرفض هذا");
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            continue;
        }
        auto finished = std::make_shared<std::atomic<bool>>(false);
        std::thread thread([this, client = pipe, stopEvent, finished] {
            const std::string data = readClient(client, stopEvent, running_);
            if (!data.empty() && handler_ && running_) {
                Message message = parsePayload(data, token());
                if (message.command.empty()) {
                    logging::warning("IPC: رسالة بلا الرمز الصحيح، تُجاهَل");
                } else {
                    try {
                        handler_(std::move(message));
                    } catch (const std::exception& exception) {
                        logging::error(std::string("IPC handler: ") + exception.what());
                    }
                }
            }
            *finished = true;
        });
        readers.push_back({std::move(thread), std::move(finished)});
        pipe = INVALID_HANDLE_VALUE;
    }
    if (pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe);
    }
    // stopEvent مُطلق: كل قارئ يخرج من انتظاره فورًا
    for (auto& reader : readers) {
        reader.thread.join();
    }
    CloseHandle(overlapped.hEvent);
}

void Server::stop() {
    if (!running_) {
        return;
    }
    running_ = false;
    if (stopEvent_) {
        SetEvent(static_cast<HANDLE>(stopEvent_));
    }
    if (thread_) {
        auto* thread = static_cast<std::thread*>(thread_);
        if (thread->joinable()) {
            thread->join();
        }
        delete thread;
        thread_ = nullptr;
    }
    if (stopEvent_) {
        CloseHandle(static_cast<HANDLE>(stopEvent_));
        stopEvent_ = nullptr;
    }
}

Server::~Server() { stop(); }

}  // namespace ump::ipc
