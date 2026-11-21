#include "core/http_stream.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>

#include "core/arabic_text.h"

#ifndef UMP_VERSION
#define UMP_VERSION "1.6.0"
#endif

namespace ump::http {
namespace {

constexpr unsigned long kInvalidServerResponse = 12152;  // ERROR_WINHTTP_INVALID_SERVER_RESPONSE

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

HINTERNET streamSession() {
    static HINTERNET handle = [] {
        const std::wstring agent = arabic::widen(std::string("UniversalMediaPlayer/") + UMP_VERSION);
        HINTERNET opened = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0);
        if (opened) {
            DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 |
                              WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(opened, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
        }
        return opened;
    }();
    return handle;
}

Error failure(const char* step) {
    const DWORD code = GetLastError();
    return Error(std::string(step) + " failed (" + std::to_string(code) + ")", code);
}

}  // namespace

struct Stream::Impl {
    HINTERNET connection = nullptr;
    HINTERNET request = nullptr;
    SOCKET socket = INVALID_SOCKET;
    std::string pending;  // ما وصل مع رؤوس الاتصال المباشر
    std::string contentType;
    std::atomic<bool> aborted{false};
    std::mutex mutex;
    std::string finalUrl;

    void openWinHttp(const std::string& url, int timeoutSeconds);
    void openSocket(const std::string& url, int timeoutSeconds);
};

Stream::Stream() : impl_(std::make_unique<Impl>()) {}

Stream::~Stream() {
    abort();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->connection) {
        WinHttpCloseHandle(impl_->connection);
    }
    if (impl_->socket != INVALID_SOCKET) {
        closesocket(impl_->socket);
    }
}

void Stream::Impl::openWinHttp(const std::string& url, int timeoutSeconds) {
    const std::wstring wide = arabic::widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts)) {
        throw failure("WinHttpCrackUrl");
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) {
        path = L"/";
    }
    HINTERNET root = streamSession();
    if (!root) {
        throw failure("WinHttpOpen");
    }
    connection = WinHttpConnect(root, host.c_str(), parts.nPort, 0);
    if (!connection) {
        throw failure("WinHttpConnect");
    }
    request = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!request) {
        throw failure("WinHttpOpenRequest");
    }
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    const int timeout = timeoutSeconds * 1000;
    WinHttpSetTimeouts(request, timeout, timeout, timeout, timeout);
    const wchar_t* headers = L"Accept: */*\r\n";
    if (!WinHttpSendRequest(request, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        throw failure("WinHttpSendRequest");
    }
    if (!WinHttpReceiveResponse(request, nullptr)) {
        throw failure("WinHttpReceiveResponse");
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        throw Error("HTTP " + std::to_string(status));
    }
    finalUrl = url;
    DWORD urlSize = 0;
    WinHttpQueryOption(request, WINHTTP_OPTION_URL, nullptr, &urlSize);
    if (urlSize > 0) {
        std::wstring buffer(urlSize / sizeof(wchar_t) + 1, L' ');
        if (WinHttpQueryOption(request, WINHTTP_OPTION_URL, buffer.data(), &urlSize)) {
            buffer.resize(urlSize / sizeof(wchar_t));
            finalUrl = arabic::narrow(buffer);
        }
    }
    wchar_t type[256] = {};
    DWORD typeSize = sizeof(type);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX, type, &typeSize,
                            WINHTTP_NO_HEADER_INDEX)) {
        contentType = arabic::narrow(type);
    }
}

void Stream::Impl::openSocket(const std::string& url, int timeoutSeconds) {
    // http://host[:port]/path فقط: SHOUTcast القديم لا يعمل على https
    std::string rest = url.substr(7);
    const auto slash = rest.find('/');
    std::string authority = rest.substr(0, slash);
    const std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
    std::string port = "80";
    if (const auto colon = authority.rfind(':'); colon != std::string::npos) {
        port = authority.substr(colon + 1);
        authority.resize(colon);
    }
    static const bool started = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!started) {
        throw Error("WSAStartup failed");
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(authority.c_str(), port.c_str(), &hints, &found) != 0) {
        throw Error("getaddrinfo failed");
    }
    for (addrinfo* item = found; item && socket == INVALID_SOCKET; item = item->ai_next) {
        SOCKET candidate = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (candidate == INVALID_SOCKET) {
            continue;
        }
        const DWORD timeout = static_cast<DWORD>(timeoutSeconds) * 1000;
        setsockopt(candidate, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(candidate, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        if (connect(candidate, item->ai_addr, static_cast<int>(item->ai_addrlen)) == 0) {
            socket = candidate;
        } else {
            closesocket(candidate);
        }
    }
    freeaddrinfo(found);
    if (socket == INVALID_SOCKET) {
        throw Error("connect failed");
    }
    const std::string request = "GET " + path + " HTTP/1.0\r\nHost: " + authority +
                                "\r\nUser-Agent: UniversalMediaPlayer/" UMP_VERSION "\r\nAccept: */*\r\n\r\n";
    if (send(socket, request.data(), static_cast<int>(request.size()), 0) != static_cast<int>(request.size())) {
        throw Error("send failed");
    }
    std::string head;
    char buffer[4096];
    while (head.find("\r\n\r\n") == std::string::npos && head.find("\n\n") == std::string::npos) {
        if (aborted || head.size() > 65536) {
            throw Error("aborted");
        }
        const int got = recv(socket, buffer, sizeof(buffer), 0);
        if (got <= 0) {
            throw Error("no answer");
        }
        head.append(buffer, static_cast<std::size_t>(got));
    }
    auto end = head.find("\r\n\r\n");
    const std::size_t skip = end == std::string::npos ? 2 : 4;
    if (end == std::string::npos) {
        end = head.find("\n\n");
    }
    pending = head.substr(end + skip);
    const std::string headers = head.substr(0, end);
    const std::string firstLine = headers.substr(0, headers.find('\n'));
    if (firstLine.find(" 200") == std::string::npos) {
        throw Error("bad status: " + firstLine);
    }
    const std::string lowered = lower(headers);
    for (const char* name : {"\ncontent-type:", "\nicy-content-type:"}) {
        if (const auto at = lowered.find(name); at != std::string::npos) {
            const auto start = at + std::strlen(name);
            const auto stop = lowered.find('\n', start);
            contentType = arabic::join(arabic::split(headers.substr(start, stop - start)));
            break;
        }
    }
}

void Stream::open(const std::string& url, int timeoutSeconds) {
    try {
        impl_->openWinHttp(url, timeoutSeconds);
    } catch (const Error& error) {
        if (error.code() != kInvalidServerResponse || lower(url).rfind("http://", 0) != 0) {
            throw;
        }
        // «ICY 200 OK»: اتصال مباشر يفهمه
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->request) {
            WinHttpCloseHandle(impl_->request);
            impl_->request = nullptr;
        }
        if (impl_->connection) {
            WinHttpCloseHandle(impl_->connection);
            impl_->connection = nullptr;
        }
        impl_->openSocket(url, timeoutSeconds);
    }
}

int Stream::read(char* buffer, int size) {
    if (impl_->aborted || size <= 0) {
        return -1;
    }
    if (!impl_->pending.empty()) {
        const int count = std::min(size, static_cast<int>(impl_->pending.size()));
        std::memcpy(buffer, impl_->pending.data(), static_cast<std::size_t>(count));
        impl_->pending.erase(0, static_cast<std::size_t>(count));
        return count;
    }
    if (impl_->socket != INVALID_SOCKET) {
        const int got = recv(impl_->socket, buffer, size, 0);
        return got < 0 || impl_->aborted ? -1 : got;
    }
    HINTERNET request = impl_->request;
    if (!request) {
        return -1;
    }
    DWORD read = 0;
    if (!WinHttpReadData(request, buffer, static_cast<DWORD>(size), &read)) {
        return -1;
    }
    return impl_->aborted ? -1 : static_cast<int>(read);
}

void Stream::abort() {
    if (impl_->aborted.exchange(true)) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    // إغلاق الطلب من خيط آخر يقطع القراءة المنتظرة
    if (impl_->request) {
        WinHttpCloseHandle(impl_->request);
        impl_->request = nullptr;
    }
    if (impl_->socket != INVALID_SOCKET) {
        shutdown(impl_->socket, SD_BOTH);
    }
}

bool Stream::aborted() const { return impl_->aborted; }

const std::string& Stream::contentType() const { return impl_->contentType; }

const std::string& Stream::finalUrl() const { return impl_->finalUrl; }

}  // namespace ump::http
