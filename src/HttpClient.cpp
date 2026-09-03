#include "HttpClient.hpp"

#include "RawHttpTransport.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <random>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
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
    response.body = std::string(R"({"user-agent":")") + userAgent() + R"(","offline":true})";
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
    session.handle = WinHttpOpen(widen(userAgent()).c_str(),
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

    // gzip and deflate are advertised below, so they have to be decodable --
    // otherwise the first server that honours the header hands back a body of
    // binary noise. WinHTTP has no zstd decoder, so a zstd response would still
    // arrive compressed; the header says zstd because the real client's does,
    // and dropping it to be safe would be the one difference a server can see.
#if defined(WINHTTP_OPTION_DECOMPRESSION)
    DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(requestHandle.handle, WINHTTP_OPTION_DECOMPRESSION, &decompression,
        sizeof(decompression));
#endif

    // The headers a real client sends, in the order it sends them. Anything the
    // script set explicitly wins; the rest are filled in, because a request
    // missing them is distinguishable from the real client by any server that
    // bothers to look. Host is WinHTTP's -- it comes from the URL.
    std::wstring headerBlock;
    std::vector<std::string> supplied;
    supplied.reserve(request.headers.size());
    for (const auto& [name, value] : request.headers)
    {
        std::string lowered = name;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        supplied.push_back(std::move(lowered));
        headerBlock += widen(name + ": " + value + "\r\n");
    }

    const std::pair<const char*, std::string> defaults[] = {
        {"Accept", kDefaultAccept},
        {"Accept-Encoding", kDefaultAcceptEncoding},
        {"Cache-Control", kDefaultCacheControl},
        {"User-Agent", userAgent()},
        {"Roblox-Id", kDefaultRobloxId},
        {"traceparent", newTraceparent()},
        {"Connection", kDefaultConnection},
    };
    for (const auto& [name, value] : defaults)
    {
        std::string lowered = name;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (std::find(supplied.begin(), supplied.end(), lowered) != supplied.end())
            continue;
        headerBlock += widen(std::string(name) + ": " + value + "\r\n");
    }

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

namespace
{
// Trace ids come from the system CSPRNG, not a PRNG.
//
// This is a fingerprinting question, not a correctness one. A Mersenne
// Twister's state is recoverable from a few hundred consecutive outputs, so a
// server collecting enough of these could predict every later trace id -- which
// no real client's ids would allow. std::random_device also yields only 32 bits
// per call on MSVC, which would have capped the whole stream at 2^32 seeds.
bool systemRandom(void* out, std::size_t size)
{
#if defined(_WIN32)
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(size),
               BCRYPT_USE_SYSTEM_PREFERRED_RNG)
        == 0;
#else
    (void)out;
    (void)size;
    return false;
#endif
}
} // namespace

std::string newTraceparent()
{
    // A real client mints a new trace context per request. Copying a captured
    // one verbatim would stamp every request the emulator ever sends with the
    // same trace id -- a sharper fingerprint than sending no header at all.
    std::uint64_t words[3]{};
    if (!systemRandom(words, sizeof(words)))
    {
        // Only if the CSPRNG is unavailable. Still unpredictable enough to be
        // unique per request, which is what the header has to be.
        static std::mutex mutex;
        static std::mt19937_64 engine(std::random_device{}());
        const std::lock_guard<std::mutex> lock(mutex);
        for (std::uint64_t& word : words)
            word = engine();
    }
    // The spec rejects an all-zero trace-id or parent-id. Astronomically
    // unlikely, but it is a validity rule, so it is enforced rather than
    // assumed: setting one bit keeps the value random and makes it legal.
    if (words[0] == 0 && words[1] == 0)
        words[0] = 1;
    if (words[2] == 0)
        words[2] = 1;

    // Lower-case hex throughout: the spec's HEXDIGLC admits 0-9 and a-f only,
    // so %x is required here and %X would emit an invalid header.
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "00-%016llx%016llx-%016llx-00",
        static_cast<unsigned long long>(words[0]), static_cast<unsigned long long>(words[1]),
        static_cast<unsigned long long>(words[2]));
    return buffer;
}

// Player by default, matching a normal game client.
std::atomic<bool> gStudioUserAgent{false};
std::atomic<RequestForm> gRequestForm{RequestForm::Roblox};

void setRequestForm(RequestForm form)
{
    gRequestForm.store(form);
}

RequestForm requestForm()
{
    return gRequestForm.load();
}

const std::string& executorGameId()
{
    // Function-local static: generated on first use and then fixed for the rest
    // of the process, which is exactly "per run, not per request". Its
    // initialisation is thread-safe, so a request issued from a task coroutine
    // cannot race a different id into existence.
    static const std::string id = [] {
        // random_device for the seed; mt19937_64 to produce the bits. Two runs
        // started in the same second must not collide, so the clock is mixed in
        // rather than relied on alone.
        std::random_device device;
        const std::uint64_t seed = (static_cast<std::uint64_t>(device()) << 32)
            ^ static_cast<std::uint64_t>(device())
            ^ static_cast<std::uint64_t>(
                  std::chrono::steady_clock::now().time_since_epoch().count());
        std::mt19937_64 engine(seed);
        std::uniform_int_distribution<int> nibble(0, 15);

        static constexpr char kHex[] = "0123456789abcdef";
        // 8-4-4-4-12, lowercase, with the version and variant nibbles pinned:
        // position 12 is '4' (version 4) and position 16 is one of 8/9/a/b
        // (variant 10xx). The constant this replaces had both, so producing a
        // guid without them would be a NEW tell rather than the removal of one.
        std::string out;
        out.reserve(36);
        for (int index = 0; index < 32; ++index)
        {
            if (index == 8 || index == 12 || index == 16 || index == 20)
                out.push_back('-');
            if (index == 12)
                out.push_back('4');
            else if (index == 16)
                out.push_back(kHex[8 + (nibble(engine) & 3)]);
            else
                out.push_back(kHex[nibble(engine)]);
        }
        return out;
    }();
    return id;
}

std::string executorSessionId()
{
    return std::string("{\"GameId\":\"") + executorGameId() + "\"}";
}

std::string outgoingUserAgent()
{
    return requestForm() == RequestForm::Executor ? std::string(kExecutorUserAgent) : userAgent();
}

void setUserAgentStudio(bool studio)
{
    gStudioUserAgent.store(studio);
}

bool userAgentIsStudio()
{
    return gStudioUserAgent.load();
}

std::string userAgent()
{
    return std::string(userAgentIsStudio() ? kUserAgentStudio : kUserAgentPlayer) + kUserAgentDetail;
}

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
    // The raw transport first: it is the only one that writes the header block
    // in the order a real client sends it. It declines URLs it does not speak,
    // and WinHTTP stays as the fallback for those.
    http::raw::Outcome direct = http::raw::perform(request);
    if (direct.attempted)
        return direct.response;
    return performWindows(request);
#else
    Response response;
    response.error = "--online requires the Windows HTTP backend";
    return response;
#endif
}
} // namespace http
