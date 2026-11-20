#include "app/ipc.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <thread>

#include "app/logging.h"
#include "app/paths.h"

namespace ump::ipc {
namespace {

constexpr const wchar_t* kMutexName = L"UniversalMediaPlayerMutex_48215";
constexpr unsigned short kPort = 48215;
constexpr int kConnectAttempts = 50;      // 10 ثوانٍ: إقلاع بارد على جهاز بطيء
constexpr int kConnectDelayMs = 200;
constexpr int kReadTimeoutSeconds = 5;

std::string g_token;
std::mutex g_tokenMutex;
bool g_winsockStarted = false;
std::mutex g_winsockMutex;

bool startWinsock(std::string* error) {
    std::lock_guard<std::mutex> lock(g_winsockMutex);
    if (g_winsockStarted) {
        return true;
    }
    WSADATA data{};
    const int result = WSAStartup(MAKEWORD(2, 2), &data);
    if (result != 0) {
        if (error) *error = "WSAStartup failed: " + std::to_string(result);
        return false;
    }
    g_winsockStarted = true;
    return true;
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
        SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (client == INVALID_SOCKET) {
            if (error) *error = "socket failed";
            return false;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(kPort);
        inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
        const int connected = connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        if (connected == 0) {
            const bool sent = send(client, text.data(), static_cast<int>(text.size()), 0) ==
                              static_cast<int>(text.size());
            shutdown(client, SD_SEND);
            closesocket(client);
            if (sent) {
                return true;
            }
        } else {
            closesocket(client);
        }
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
        if (!startWinsock(error)) {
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

bool Server::start(Handler handler, std::string* error) {
    if (running_) {
        return true;
    }
    if (!startWinsock(error)) {
        return false;
    }
    handler_ = std::move(handler);

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        if (error) *error = "تعذّر إنشاء مقبس الاتصال";
        return false;
    }
    BOOL reuse = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
               sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        closesocket(listener);
        if (error) *error = "تعذّر حجز منفذ الاتصال المحلي";
        return false;
    }
    if (listen(listener, 16) != 0) {
        closesocket(listener);
        if (error) *error = "تعذّر الاستماع على منفذ الاتصال";
        return false;
    }

    socket_ = reinterpret_cast<void*>(listener);
    running_ = true;
    thread_ = new std::thread([this] { run(); });
    return true;
}

void Server::run() {
    SOCKET listener = reinterpret_cast<SOCKET>(socket_);
    while (running_) {
        SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (!running_) {
                break;
            }
            continue;
        }
        DWORD timeout = kReadTimeoutSeconds * 1000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout),
                   sizeof(timeout));
        std::string data;
        char buffer[65536];
        for (;;) {
            const int received = recv(client, buffer, sizeof(buffer), 0);
            if (received <= 0) {
                break;
            }
            data.append(buffer, static_cast<std::size_t>(received));
            if (data.size() > 32 * 1024 * 1024) {
                break;
            }
        }
        closesocket(client);
        if (data.empty() || !handler_) {
            continue;
        }
        Message message = parsePayload(data, token());
        if (message.command.empty()) {
            logging::warning("IPC: رسالة بلا الرمز الصحيح، تُجاهَل");
            continue;
        }
        try {
            handler_(std::move(message));
        } catch (const std::exception& exception) {
            logging::error(std::string("IPC handler: ") + exception.what());
        }
    }
}

void Server::stop() {
    if (!running_) {
        return;
    }
    running_ = false;
    if (socket_) {
        closesocket(reinterpret_cast<SOCKET>(socket_));
        socket_ = nullptr;
    }
    if (thread_) {
        auto* thread = static_cast<std::thread*>(thread_);
        if (thread->joinable()) {
            thread->join();
        }
        delete thread;
        thread_ = nullptr;
    }
}

Server::~Server() { stop(); }

}  // namespace ump::ipc
