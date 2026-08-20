#include "HttpClient.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#endif

namespace http
{
namespace
{
std::atomic<bool> gOnline{false};

// The answer every request gets while offline. It is deliberately a complete,
// successful-looking response: scripts branch on StatusCode and would take an
// error path that has nothing to do with what the emulator is testing.
Response offlineResponse(const Request& request)
{
    Response response;
    response.success = true;
    response.statusCode = 200;
    response.statusMessage = "OK";
    response.body = R"({"user-agent":"Roblox/WinInet","offline":true})";
    response.headers.emplace_back("Content-Type", "application/json");
    (void)request;
    return response;
}

#if defined(_WIN32)
std::wstring widen(std::string_view text)
{
    if (text.empty())
        return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}

std::string narrow(const wchar_t* text, std::size_t length)
{
    if (!text || length == 0)
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    std::string narrowed(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), narrowed.data(), size, nullptr, nullptr);
    return narrowed;
}

// Split "Name: value\r\n..." into pairs, dropping the HTTP status line.
Headers parseRawHeaders(const std::wstring& raw)
{
    Headers headers;
    std::size_t start = 0;
    bool first = true;
    while (start < raw.size())
    {
        std::size_t end = raw.find(L"\r\n", start);
        if (end == std::wstring::npos)
            end = raw.size();
        const std::wstring line = raw.substr(start, end - start);
        start = end + 2;
        if (line.empty())
            continue;
        if (first)
        {
            // "HTTP/1.1 200 OK"
            first = false;
            continue;
        }
        const std::size_t colon = line.find(L':');
        if (colon == std::wstring::npos)
            continue;
        std::wstring name = line.substr(0, colon);
        std::wstring value = line.substr(colon + 1);
        while (!value.empty() && (value.front() == L' ' || value.front() == L'\t'))
            value.erase(value.begin());
        headers.emplace_back(narrow(name.c_str(), name.size()), narrow(value.c_str(), value.size()));
    }
    return headers;
}

struct HandleGuard
{
    HINTERNET handle = nullptr;
    ~HandleGuard() { if (handle) WinHttpCloseHandle(handle); }
};

Response performWindows(const Request& request)
{
    Response response;

    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256] = {};
    wchar_t path[4096] = {};
    components.lpszHostName = host;
    components.dwHostNameLength = static_cast<DWORD>(std::size(host));
    components.lpszUrlPath = path;
    components.dwUrlPathLength = static_cast<DWORD>(std::size(path));

    const std::wstring url = widen(request.url);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &components))
    {
        response.error = "malformed URL: " + request.url;
        return response;
    }
    const bool secure = components.nScheme == INTERNET_SCHEME_HTTPS;

    HandleGuard session;
    session.handle = WinHttpOpen(widen(kDefaultUserAgent).c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.handle)
    {
        response.error = "unable to open an HTTP session";
        return response;
    }

    HandleGuard connection;
    connection.handle = WinHttpConnect(session.handle, host, components.nPort, 0);
    if (!connection.handle)
    {
        response.error = "unable to connect to " + narrow(host, wcslen(host));
        return response;
    }

    HandleGuard requestHandle;
    requestHandle.handle = WinHttpOpenRequest(connection.handle, widen(request.method).c_str(), path,
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        secure ? WINHTTP_FLAG_SECURE : 0);
    if (!requestHandle.handle)
    {
        response.error = "unable to build the request";
        return response;
    }

    // Roblox sends its own User-Agent; WinHttpOpen already set it, so only add
    // one here when the script asked for something specific.
    std::wstring headerBlock;
    bool sawUserAgent = false;
    for (const auto& [name, value] : request.headers)
    {
        std::string lowered = name;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lowered == "user-agent")
            sawUserAgent = true;
        headerBlock += widen(name + ": " + value + "\r\n");
    }
    if (!sawUserAgent)
        headerBlock += widen(std::string("User-Agent: ") + kDefaultUserAgent + "\r\n");

    if (!headerBlock.empty())
    {
        WinHttpAddRequestHeaders(requestHandle.handle, headerBlock.c_str(),
            static_cast<DWORD>(headerBlock.size()), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const BOOL sent = WinHttpSendRequest(requestHandle.handle,
        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        request.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(request.body.data()),
        static_cast<DWORD>(request.body.size()),
        static_cast<DWORD>(request.body.size()), 0);
    if (!sent || !WinHttpReceiveResponse(requestHandle.handle, nullptr))
    {
        response.error = "request to " + request.url + " failed";
        return response;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(requestHandle.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    response.statusCode = static_cast<int>(statusCode);
    response.success = statusCode >= 200 && statusCode < 300;

    DWORD textSize = 0;
    WinHttpQueryHeaders(requestHandle.handle, WINHTTP_QUERY_STATUS_TEXT, WINHTTP_HEADER_NAME_BY_INDEX,
        nullptr, &textSize, WINHTTP_NO_HEADER_INDEX);
    if (textSize > 0)
    {
        std::wstring text(textSize / sizeof(wchar_t), L'\0');
        if (WinHttpQueryHeaders(requestHandle.handle, WINHTTP_QUERY_STATUS_TEXT, WINHTTP_HEADER_NAME_BY_INDEX,
                text.data(), &textSize, WINHTTP_NO_HEADER_INDEX))
            response.statusMessage = narrow(text.c_str(), wcslen(text.c_str()));
    }

    DWORD headerSize = 0;
    WinHttpQueryHeaders(requestHandle.handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
        nullptr, &headerSize, WINHTTP_NO_HEADER_INDEX);
    if (headerSize > 0)
    {
        std::wstring raw(headerSize / sizeof(wchar_t), L'\0');
        if (WinHttpQueryHeaders(requestHandle.handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                raw.data(), &headerSize, WINHTTP_NO_HEADER_INDEX))
            response.headers = parseRawHeaders(raw);
    }

    for (;;)
    {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(requestHandle.handle, &available) || available == 0)
            break;
        const std::size_t offset = response.body.size();
        response.body.resize(offset + available);
        DWORD read = 0;
        if (!WinHttpReadData(requestHandle.handle, response.body.data() + offset, available, &read))
        {
            response.body.resize(offset);
            break;
        }
        response.body.resize(offset + read);
        if (read == 0)
            break;
    }

    return response;
}
#endif
} // namespace

void setOnlineEnabled(bool enabled)
{
    gOnline.store(enabled);
}

bool onlineEnabled()
{
    return gOnline.load();
}

Response perform(const Request& request)
{
    if (!onlineEnabled())
        return offlineResponse(request);

#if defined(_WIN32)
    return performWindows(request);
#else
    Response response;
    response.error = "--online requires the Windows HTTP backend";
    return response;
#endif
}
} // namespace http
