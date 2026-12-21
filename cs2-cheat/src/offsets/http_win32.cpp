#include "offsets/http.h"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <cstdlib>
#include <string>

namespace offsets::http {

namespace {

struct InternetHandle {
    HINTERNET handle = nullptr;
    ~InternetHandle() {
        if (handle) WinHttpCloseHandle(handle);
    }
    InternetHandle() = default;
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
};

std::string winhttp_error_text(DWORD code) {
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT: return "timeout";
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "host not found";
        case ERROR_WINHTTP_CANNOT_CONNECT: return "cannot connect";
        case ERROR_WINHTTP_CONNECTION_ERROR: return "connection error";
        case ERROR_WINHTTP_SECURE_FAILURE: return "TLS error";
        case ERROR_WINHTTP_INVALID_SERVER_RESPONSE: return "bad server response";
        default: return "winhttp error " + std::to_string(static_cast<unsigned long>(code));
    }
}

std::wstring widen_utf8(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

} // namespace

bool get(const std::string& url, std::string& body, std::string& error, int timeout_ms) {
    body.clear();
    error.clear();

    bool secure = true;
    std::size_t start = 0;
    if (url.rfind("https://", 0) == 0) {
        secure = true;
        start = 8;
    } else if (url.rfind("http://", 0) == 0) {
        secure = false;
        start = 7;
    } else {
        error = "unsupported url";
        return false;
    }

    const std::size_t slash = url.find('/', start);
    const std::string host_port = url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    const std::string path = (slash == std::string::npos) ? "/" : url.substr(slash);

    std::string host = host_port;
    INTERNET_PORT port = secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    const std::size_t colon = host_port.rfind(':');
    if (colon != std::string::npos && colon + 1 < host_port.size()) {
        host = host_port.substr(0, colon);
        const int parsed = std::atoi(host_port.c_str() + colon + 1);
        if (parsed > 0 && parsed < 65536) port = static_cast<INTERNET_PORT>(parsed);
    }
    if (host.empty()) {
        error = "invalid url";
        return false;
    }

    InternetHandle session;
    session.handle = WinHttpOpen(L"x3d-offsets-updater/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.handle) {
        session.handle = WinHttpOpen(L"x3d-offsets-updater/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session.handle) {
        error = winhttp_error_text(GetLastError());
        return false;
    }

    const int connect_timeout = timeout_ms < 8000 ? timeout_ms : 8000;
    WinHttpSetTimeouts(session.handle, connect_timeout, 8000, timeout_ms, timeout_ms);

    const std::wstring whost = widen_utf8(host);
    const std::wstring wpath = widen_utf8(path);

    InternetHandle connection;
    connection.handle = WinHttpConnect(session.handle, whost.c_str(), port, 0);
    if (!connection.handle) {
        error = winhttp_error_text(GetLastError());
        return false;
    }

    InternetHandle request;
    request.handle = WinHttpOpenRequest(connection.handle, L"GET", wpath.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        secure ? WINHTTP_FLAG_SECURE : 0);
    if (!request.handle) {
        error = winhttp_error_text(GetLastError());
        return false;
    }

    // GitHub release downloads redirect to objects.githubusercontent.com.
    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY,
                     &redirect_policy, sizeof(redirect_policy));

    if (!WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = winhttp_error_text(GetLastError());
        return false;
    }
    if (!WinHttpReceiveResponse(request.handle, nullptr)) {
        error = winhttp_error_text(GetLastError());
        return false;
    }

    DWORD status = 0;
    DWORD status_size = static_cast<DWORD>(sizeof(status));
    if (!WinHttpQueryHeaders(request.handle,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        error = winhttp_error_text(GetLastError());
        return false;
    }
    if (status != 200) {
        error = "http " + std::to_string(static_cast<unsigned long>(status));
        return false;
    }

    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available)) {
            error = winhttp_error_text(GetLastError());
            body.clear();
            return false;
        }
        if (available == 0) break;
        if (body.size() + available > 32u * 1024u * 1024u) {
            error = "response too large";
            body.clear();
            return false;
        }
        const std::size_t old_size = body.size();
        body.resize(old_size + available);
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, &body[old_size], available, &read)) {
            error = winhttp_error_text(GetLastError());
            body.clear();
            return false;
        }
        body.resize(old_size + read);
        if (read == 0) break;
    }

    if (body.empty()) {
        error = "empty response";
        return false;
    }
    return true;
}

} // namespace offsets::http

#endif // _WIN32
