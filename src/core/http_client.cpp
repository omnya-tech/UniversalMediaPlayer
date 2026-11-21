#include "core/http_client.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <memory>

#include "core/arabic_text.h"

#ifndef UMP_VERSION
#define UMP_VERSION "1.6.0"
#endif

namespace ump::http {
namespace {

struct HandleCloser {
    void operator()(HINTERNET handle) const {
        if (handle) {
            WinHttpCloseHandle(handle);
        }
    }
};
using Handle = std::unique_ptr<void, HandleCloser>;

Error lastError(const char* step) {
    const DWORD code = GetLastError();
    char text[64] = {};
    std::snprintf(text, sizeof(text), "%s failed (%lu)", step, code);
    return Error(text, code);
}

// جلسة واحدة لكل الطلبات (WinHTTP يسمح باستعمالها من أكثر من خيط).
HINTERNET session() {
    static Handle handle = [] {
        const std::wstring agent = arabic::widen(std::string("UniversalMediaPlayer/") + UMP_VERSION);
        HINTERNET opened = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                       WINHTTP_NO_PROXY_BYPASS, 0);
        if (opened) {
            // ويندوز 7 لا يفعّل TLS 1.1 و1.2 في WinHTTP من نفسه
            DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1 |
                              WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(opened, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
        }
        return Handle(opened);
    }();
    return handle.get();
}

}  // namespace

std::string fetch(const Request& request) {
    HINTERNET root = session();
    if (!root) {
        throw (lastError("WinHttpOpen"));
    }
    const std::wstring url = arabic::widen(request.url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts)) {
        throw (lastError("WinHttpCrackUrl"));
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) {
        path = L"/";
    }
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;

    Handle connection(WinHttpConnect(root, host.c_str(), parts.nPort, 0));
    if (!connection) {
        throw (lastError("WinHttpConnect"));
    }
    const bool post = !request.formBody.empty();
    Handle handle(WinHttpOpenRequest(connection.get(), post ? L"POST" : L"GET", path.c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     secure ? WINHTTP_FLAG_SECURE : 0));
    if (!handle) {
        throw (lastError("WinHttpOpenRequest"));
    }
    // روابط البث تحيل كثيرًا من https إلى http
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(handle.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
    const int timeout = request.timeoutSeconds * 1000;
    WinHttpSetTimeouts(handle.get(), timeout, timeout, timeout, timeout);
    std::wstring headers = L"Accept: " + arabic::widen(request.accept) + L"\r\n";
    if (post) {
        headers += L"Content-Type: application/x-www-form-urlencoded\r\n";
    }
    if (!WinHttpSendRequest(handle.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
                            post ? const_cast<char*>(request.formBody.data()) : WINHTTP_NO_REQUEST_DATA,
                            static_cast<DWORD>(request.formBody.size()), static_cast<DWORD>(request.formBody.size()),
                            0)) {
        throw (lastError("WinHttpSendRequest"));
    }
    if (!WinHttpReceiveResponse(handle.get(), nullptr)) {
        throw (lastError("WinHttpReceiveResponse"));
    }
    if (request.contentType) {
        wchar_t type[256] = {};
        DWORD typeSize = sizeof(type);
        if (WinHttpQueryHeaders(handle.get(), WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX, type,
                                &typeSize, WINHTTP_NO_HEADER_INDEX)) {
            *request.contentType = arabic::narrow(type);
        }
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    WinHttpQueryHeaders(handle.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        throw Error("HTTP " + std::to_string(status));
    }
    std::string body;
    while (body.size() < request.maxBytes) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(handle.get(), &available)) {
            throw (lastError("WinHttpQueryDataAvailable"));
        }
        if (available == 0) {
            break;
        }
        const std::size_t room = request.maxBytes - body.size();
        const DWORD wanted = static_cast<DWORD>(std::min<std::size_t>(available, room));
        const std::size_t offset = body.size();
        body.resize(offset + wanted);
        DWORD read = 0;
        if (!WinHttpReadData(handle.get(), body.data() + offset, wanted, &read)) {
            throw (lastError("WinHttpReadData"));
        }
        body.resize(offset + read);
        if (read == 0) {
            break;
        }
    }
    return body;
}

std::string get(const std::string& url, const std::string& accept) {
    Request request;
    request.url = url;
    request.accept = accept;
    return fetch(request);
}

std::string quote(const std::string& text, const std::string& safe) {
    static const char* hex = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char c : text) {
        if (std::isalnum(c) || c == '_' || c == '.' || c == '-' || c == '~' || safe.find(static_cast<char>(c)) != std::string::npos) {
            result.push_back(static_cast<char>(c));
        } else {
            result.push_back('%');
            result.push_back(hex[c >> 4]);
            result.push_back(hex[c & 15]);
        }
    }
    return result;
}

std::string urlencode(const std::vector<std::pair<std::string, std::string>>& params) {
    std::string result;
    for (const auto& [key, value] : params) {
        if (!result.empty()) {
            result += '&';
        }
        std::string encoded = quote(value, " ");
        for (char& c : encoded) {
            if (c == ' ') {
                c = '+';
            }
        }
        result += quote(key, "") + "=" + encoded;
    }
    return result;
}

}  // namespace ump::http
