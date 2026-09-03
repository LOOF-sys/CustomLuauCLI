#include "RawHttpTransport.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define SECURITY_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <schannel.h>
#include <security.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <zlib.h>
#include <zstd.h>

namespace http::raw
{
namespace
{
#if defined(_WIN32)

constexpr std::size_t kMaxBody = 64u * 1024u * 1024u;
constexpr int kMaxRedirects = 5;

std::string lower(std::string_view text)
{
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool iequals(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && lower(a) == lower(b);
}

std::string trim(std::string_view text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
        ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    return std::string(text.substr(begin, end - begin));
}

// ------------------------------------------------------------------- URL ----

struct Url
{
    bool secure = false;
    std::string host;
    std::string port;
    std::string target = "/"; // path plus query, as it goes on the request line
};

bool parseUrl(std::string_view text, Url& url)
{
    const std::size_t schemeEnd = text.find("://");
    if (schemeEnd == std::string_view::npos)
        return false;
    const std::string scheme = lower(text.substr(0, schemeEnd));
    if (scheme == "https")
        url.secure = true;
    else if (scheme != "http")
        return false;

    std::string_view rest = text.substr(schemeEnd + 3);
    const std::size_t targetStart = rest.find_first_of("/?#");
    std::string_view authority = rest;
    if (targetStart != std::string_view::npos)
    {
        authority = rest.substr(0, targetStart);
        std::string_view target = rest.substr(targetStart);
        const std::size_t fragment = target.find('#');
        url.target = std::string(fragment == std::string_view::npos ? target : target.substr(0, fragment));
        if (url.target.empty() || url.target.front() == '?')
            url.target = "/" + url.target;
    }

    // Credentials in the authority are not something the emulator sends.
    const std::size_t at = authority.rfind('@');
    if (at != std::string_view::npos)
        authority = authority.substr(at + 1);

    if (!authority.empty() && authority.front() == '[') // IPv6 literal
    {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos)
            return false;
        url.host = std::string(authority.substr(1, close - 1));
        const std::string_view after = authority.substr(close + 1);
        if (after.size() > 1 && after.front() == ':')
            url.port = std::string(after.substr(1));
    }
    else
    {
        const std::size_t colon = authority.rfind(':');
        if (colon == std::string_view::npos)
        {
            url.host = std::string(authority);
        }
        else
        {
            url.host = std::string(authority.substr(0, colon));
            url.port = std::string(authority.substr(colon + 1));
        }
    }
    if (url.host.empty())
        return false;
    if (url.port.empty())
        url.port = url.secure ? "443" : "80";
    return true;
}

// `Host` carries the port only when it is not the scheme default, which is what
// a client sends and what a server compares against a virtual host name.
std::string hostHeaderValue(const Url& url)
{
    const bool defaultPort = (url.secure && url.port == "443") || (!url.secure && url.port == "80");
    return defaultPort ? url.host : url.host + ":" + url.port;
}

// -------------------------------------------------------------- transport ---

struct Winsock
{
    bool ok = false;
    Winsock()
    {
        WSADATA data{};
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~Winsock()
    {
        if (ok)
            WSACleanup();
    }
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
};

class Stream
{
public:
    virtual ~Stream() = default;
    virtual bool write(const char* data, std::size_t size) = 0;
    // Returns bytes read, 0 at end of stream, -1 on error.
    virtual int read(char* data, std::size_t size) = 0;
};

bool sendAll(SOCKET socket, const char* data, std::size_t size)
{
    std::size_t sent = 0;
    while (sent < size)
    {
        const int chunk = ::send(socket, data + sent, static_cast<int>(std::min<std::size_t>(size - sent, 1 << 20)), 0);
        if (chunk <= 0)
            return false;
        sent += static_cast<std::size_t>(chunk);
    }
    return true;
}

class PlainStream final : public Stream
{
public:
    explicit PlainStream(SOCKET socket) : socket_(socket) {}
    bool write(const char* data, std::size_t size) override { return sendAll(socket_, data, size); }
    int read(char* data, std::size_t size) override
    {
        return ::recv(socket_, data, static_cast<int>(size), 0);
    }

private:
    SOCKET socket_;
};

// Schannel. The handshake loop is the standard one: feed whatever has arrived
// into InitializeSecurityContext, send whatever it produces, and read more when
// it says the message is incomplete.
class TlsStream final : public Stream
{
public:
    ~TlsStream() override
    {
        if (haveContext_)
            DeleteSecurityContext(&context_);
        if (haveCredentials_)
            FreeCredentialsHandle(&credentials_);
    }

    bool connect(SOCKET socket, const std::string& host, std::string& error)
    {
        socket_ = socket;

        SCHANNEL_CRED credentials{};
        credentials.dwVersion = SCHANNEL_CRED_VERSION;
        credentials.dwFlags = SCH_USE_STRONG_CRYPTO | SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
        if (AcquireCredentialsHandleA(nullptr, const_cast<char*>(UNISP_NAME_A), SECPKG_CRED_OUTBOUND,
                nullptr, &credentials, nullptr, nullptr, &credentials_, nullptr)
            != SEC_E_OK)
        {
            error = "unable to acquire TLS credentials";
            return false;
        }
        haveCredentials_ = true;

        std::string target = host;
        DWORD request = ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_CONFIDENTIALITY | ISC_REQ_REPLAY_DETECT
            | ISC_REQ_SEQUENCE_DETECT | ISC_REQ_STREAM;
        std::string incoming;

        for (;;)
        {
            SecBuffer inputBuffers[2]{};
            inputBuffers[0].BufferType = SECBUFFER_TOKEN;
            inputBuffers[0].pvBuffer = incoming.data();
            inputBuffers[0].cbBuffer = static_cast<unsigned long>(incoming.size());
            inputBuffers[1].BufferType = SECBUFFER_EMPTY;
            SecBufferDesc inputDesc{SECBUFFER_VERSION, 2, inputBuffers};

            SecBuffer outputBuffers[1]{};
            outputBuffers[0].BufferType = SECBUFFER_TOKEN;
            SecBufferDesc outputDesc{SECBUFFER_VERSION, 1, outputBuffers};

            DWORD produced = 0;
            const SECURITY_STATUS status = InitializeSecurityContextA(&credentials_,
                haveContext_ ? &context_ : nullptr, haveContext_ ? nullptr : target.data(), request, 0, 0,
                haveContext_ ? &inputDesc : nullptr, 0, haveContext_ ? nullptr : &context_, &outputDesc,
                &produced, nullptr);

            if (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED
                || status == SEC_I_INCOMPLETE_CREDENTIALS)
                haveContext_ = true;

            if (outputBuffers[0].pvBuffer && outputBuffers[0].cbBuffer > 0)
            {
                const bool sent = sendAll(socket_, static_cast<const char*>(outputBuffers[0].pvBuffer),
                    outputBuffers[0].cbBuffer);
                FreeContextBuffer(outputBuffers[0].pvBuffer);
                if (!sent)
                {
                    error = "TLS handshake could not be sent";
                    return false;
                }
            }

            if (status == SEC_E_OK)
            {
                // Anything past the final handshake record is already payload.
                if (inputBuffers[1].BufferType == SECBUFFER_EXTRA && inputBuffers[1].cbBuffer > 0)
                    pending_.assign(incoming.end() - inputBuffers[1].cbBuffer, incoming.end());
                break;
            }
            if (status == SEC_E_INCOMPLETE_MESSAGE)
            {
                // Keep what we have and read more; the buffer is not consumed.
            }
            else if (status == SEC_I_CONTINUE_NEEDED)
            {
                if (inputBuffers[1].BufferType == SECBUFFER_EXTRA && inputBuffers[1].cbBuffer > 0)
                    incoming.erase(0, incoming.size() - inputBuffers[1].cbBuffer);
                else
                    incoming.clear();
            }
            else
            {
                error = "TLS handshake failed";
                return false;
            }

            char chunk[16384];
            const int got = ::recv(socket_, chunk, sizeof(chunk), 0);
            if (got <= 0)
            {
                error = "TLS handshake ended early";
                return false;
            }
            incoming.append(chunk, static_cast<std::size_t>(got));
        }

        if (QueryContextAttributes(&context_, SECPKG_ATTR_STREAM_SIZES, &sizes_) != SEC_E_OK)
        {
            error = "TLS stream sizes unavailable";
            return false;
        }
        return true;
    }

    bool write(const char* data, std::size_t size) override
    {
        std::vector<char> scratch(sizes_.cbHeader + sizes_.cbMaximumMessage + sizes_.cbTrailer);
        std::size_t offset = 0;
        while (offset < size)
        {
            const std::size_t chunk = std::min<std::size_t>(size - offset, sizes_.cbMaximumMessage);
            std::memcpy(scratch.data() + sizes_.cbHeader, data + offset, chunk);

            SecBuffer buffers[4]{};
            buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
            buffers[0].pvBuffer = scratch.data();
            buffers[0].cbBuffer = sizes_.cbHeader;
            buffers[1].BufferType = SECBUFFER_DATA;
            buffers[1].pvBuffer = scratch.data() + sizes_.cbHeader;
            buffers[1].cbBuffer = static_cast<unsigned long>(chunk);
            buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
            buffers[2].pvBuffer = scratch.data() + sizes_.cbHeader + chunk;
            buffers[2].cbBuffer = sizes_.cbTrailer;
            buffers[3].BufferType = SECBUFFER_EMPTY;
            SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};

            if (EncryptMessage(&context_, 0, &desc, 0) != SEC_E_OK)
                return false;
            const std::size_t total = buffers[0].cbBuffer + buffers[1].cbBuffer + buffers[2].cbBuffer;
            if (!sendAll(socket_, scratch.data(), total))
                return false;
            offset += chunk;
        }
        return true;
    }

    int read(char* data, std::size_t size) override
    {
        for (;;)
        {
            if (!decrypted_.empty())
            {
                const std::size_t take = std::min(size, decrypted_.size());
                std::memcpy(data, decrypted_.data(), take);
                decrypted_.erase(0, take);
                return static_cast<int>(take);
            }
            if (closed_)
                return 0;

            if (!pending_.empty())
            {
                std::vector<char> working(pending_.begin(), pending_.end());
                SecBuffer buffers[4]{};
                buffers[0].BufferType = SECBUFFER_DATA;
                buffers[0].pvBuffer = working.data();
                buffers[0].cbBuffer = static_cast<unsigned long>(working.size());
                buffers[1].BufferType = SECBUFFER_EMPTY;
                buffers[2].BufferType = SECBUFFER_EMPTY;
                buffers[3].BufferType = SECBUFFER_EMPTY;
                SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};

                const SECURITY_STATUS status = DecryptMessage(&context_, &desc, 0, nullptr);
                if (status == SEC_E_OK || status == SEC_I_RENEGOTIATE)
                {
                    std::string extra;
                    for (const SecBuffer& buffer : buffers)
                    {
                        if (buffer.BufferType == SECBUFFER_DATA && buffer.pvBuffer && buffer.cbBuffer)
                            decrypted_.append(static_cast<const char*>(buffer.pvBuffer), buffer.cbBuffer);
                        else if (buffer.BufferType == SECBUFFER_EXTRA && buffer.pvBuffer && buffer.cbBuffer)
                            extra.assign(static_cast<const char*>(buffer.pvBuffer), buffer.cbBuffer);
                    }
                    pending_ = extra;
                    if (status == SEC_I_RENEGOTIATE)
                    {
                        // A server-initiated renegotiation mid-response is not
                        // something the emulator needs to service; report it
                        // rather than silently truncate the body.
                        closed_ = true;
                    }
                    continue;
                }
                if (status == SEC_I_CONTEXT_EXPIRED)
                {
                    closed_ = true;
                    continue;
                }
                if (status != SEC_E_INCOMPLETE_MESSAGE)
                    return -1;
            }

            char chunk[16384];
            const int got = ::recv(socket_, chunk, sizeof(chunk), 0);
            if (got < 0)
                return -1;
            if (got == 0)
            {
                closed_ = true;
                continue;
            }
            pending_.append(chunk, static_cast<std::size_t>(got));
        }
    }

private:
    SOCKET socket_ = INVALID_SOCKET;
    CredHandle credentials_{};
    CtxtHandle context_{};
    SecPkgContext_StreamSizes sizes_{};
    bool haveCredentials_ = false;
    bool haveContext_ = false;
    bool closed_ = false;
    std::string pending_;   // ciphertext not yet decrypted
    std::string decrypted_; // plaintext not yet handed out
};

// ----------------------------------------------------------- decompression --

bool inflateBody(const std::string& input, int windowBits, std::string& output)
{
    if (input.empty())
    {
        output.clear();
        return true;
    }
    z_stream stream{};
    if (inflateInit2(&stream, windowBits) != Z_OK)
        return false;
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());

    std::string result;
    char scratch[65536];
    int status = Z_OK;
    do
    {
        stream.next_out = reinterpret_cast<Bytef*>(scratch);
        stream.avail_out = static_cast<uInt>(sizeof(scratch));
        status = inflate(&stream, Z_NO_FLUSH);
        if (status != Z_OK && status != Z_STREAM_END && status != Z_BUF_ERROR)
        {
            inflateEnd(&stream);
            return false;
        }
        result.append(scratch, sizeof(scratch) - stream.avail_out);
        if (result.size() > kMaxBody)
        {
            inflateEnd(&stream);
            return false;
        }
        if (status == Z_BUF_ERROR && stream.avail_in == 0)
            break;
    } while (status != Z_STREAM_END);
    inflateEnd(&stream);
    output = std::move(result);
    return true;
}

bool zstdBody(const std::string& input, std::string& output)
{
    if (input.empty())
    {
        output.clear();
        return true;
    }
    ZSTD_DStream* stream = ZSTD_createDStream();
    if (!stream)
        return false;
    ZSTD_initDStream(stream);

    std::string result;
    std::vector<char> scratch(ZSTD_DStreamOutSize());
    ZSTD_inBuffer in{input.data(), input.size(), 0};
    while (in.pos < in.size)
    {
        ZSTD_outBuffer out{scratch.data(), scratch.size(), 0};
        const std::size_t status = ZSTD_decompressStream(stream, &out, &in);
        if (ZSTD_isError(status))
        {
            ZSTD_freeDStream(stream);
            return false;
        }
        result.append(scratch.data(), out.pos);
        if (result.size() > kMaxBody)
        {
            ZSTD_freeDStream(stream);
            return false;
        }
        if (status == 0 && out.pos == 0)
            break;
    }
    ZSTD_freeDStream(stream);
    output = std::move(result);
    return true;
}

// `deflate` is ambiguous in the wild: RFC 2616 says zlib-wrapped, plenty of
// servers send raw. Try the wrapper first and fall back, so both decode.
bool decodeBody(std::string_view encoding, const std::string& input, std::string& output)
{
    const std::string kind = lower(trim(encoding));
    if (kind.empty() || kind == "identity")
    {
        output = input;
        return true;
    }
    if (kind == "gzip" || kind == "x-gzip")
        return inflateBody(input, 15 + 16, output);
    if (kind == "deflate")
        return inflateBody(input, 15, output) || inflateBody(input, -15, output);
    if (kind == "zstd")
        return zstdBody(input, output);
    // An encoding nothing here speaks: hand the bytes back untouched rather
    // than pretend they decoded.
    output = input;
    return false;
}

// -------------------------------------------------------- response reading --

struct RawResponse
{
    int statusCode = 0;
    std::string statusMessage;
    Headers headers;
    std::string body;
    std::string error;
};

std::string findHeader(const Headers& headers, std::string_view name)
{
    for (const auto& [key, value] : headers)
    {
        if (iequals(key, name))
            return value;
    }
    return {};
}

bool readMore(Stream& stream, std::string& buffer)
{
    char chunk[65536];
    const int got = stream.read(chunk, sizeof(chunk));
    if (got <= 0)
        return false;
    buffer.append(chunk, static_cast<std::size_t>(got));
    return true;
}

bool readChunked(Stream& stream, std::string& buffer, std::string& body)
{
    for (;;)
    {
        std::size_t lineEnd = buffer.find("\r\n");
        while (lineEnd == std::string::npos)
        {
            if (!readMore(stream, buffer))
                return false;
            lineEnd = buffer.find("\r\n");
        }
        // The size line may carry chunk extensions after a ';'.
        std::string sizeText = buffer.substr(0, lineEnd);
        const std::size_t semicolon = sizeText.find(';');
        if (semicolon != std::string::npos)
            sizeText.resize(semicolon);
        std::size_t chunkSize = 0;
        try
        {
            chunkSize = static_cast<std::size_t>(std::stoull(trim(sizeText), nullptr, 16));
        }
        catch (...)
        {
            return false;
        }
        buffer.erase(0, lineEnd + 2);

        if (chunkSize == 0)
        {
            // Trailers, then the final blank line.
            for (;;)
            {
                const std::size_t end = buffer.find("\r\n");
                if (end == std::string::npos)
                {
                    if (!readMore(stream, buffer))
                        return true;
                    continue;
                }
                const bool blank = end == 0;
                buffer.erase(0, end + 2);
                if (blank)
                    return true;
            }
        }

        while (buffer.size() < chunkSize + 2)
        {
            if (!readMore(stream, buffer))
                return false;
        }
        body.append(buffer, 0, chunkSize);
        buffer.erase(0, chunkSize + 2);
        if (body.size() > kMaxBody)
            return false;
    }
}

RawResponse readResponse(Stream& stream, bool wantBody)
{
    RawResponse response;
    std::string buffer;

    std::size_t headerEnd = std::string::npos;
    while ((headerEnd = buffer.find("\r\n\r\n")) == std::string::npos)
    {
        if (!readMore(stream, buffer))
        {
            response.error = "the response ended before its headers were complete";
            return response;
        }
        if (buffer.size() > 1u << 20)
        {
            response.error = "response headers were implausibly large";
            return response;
        }
    }

    const std::string head = buffer.substr(0, headerEnd);
    buffer.erase(0, headerEnd + 4);

    std::size_t lineStart = 0;
    bool first = true;
    while (lineStart <= head.size())
    {
        std::size_t lineEnd = head.find("\r\n", lineStart);
        if (lineEnd == std::string::npos)
            lineEnd = head.size();
        const std::string line = head.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 2;

        if (first)
        {
            first = false;
            const std::size_t firstSpace = line.find(' ');
            if (firstSpace == std::string::npos)
            {
                response.error = "malformed status line";
                return response;
            }
            const std::size_t secondSpace = line.find(' ', firstSpace + 1);
            try
            {
                response.statusCode = std::stoi(line.substr(firstSpace + 1,
                    secondSpace == std::string::npos ? std::string::npos : secondSpace - firstSpace - 1));
            }
            catch (...)
            {
                response.error = "malformed status code";
                return response;
            }
            if (secondSpace != std::string::npos)
                response.statusMessage = trim(line.substr(secondSpace + 1));
            continue;
        }
        if (line.empty())
            continue;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        response.headers.emplace_back(trim(line.substr(0, colon)), trim(line.substr(colon + 1)));
        if (lineEnd == head.size())
            break;
    }

    const bool bodyless = !wantBody || response.statusCode == 204 || response.statusCode == 304
        || (response.statusCode >= 100 && response.statusCode < 200);
    if (bodyless)
        return response;

    const std::string transferEncoding = lower(findHeader(response.headers, "Transfer-Encoding"));
    const std::string contentLength = findHeader(response.headers, "Content-Length");

    if (transferEncoding.find("chunked") != std::string::npos)
    {
        if (!readChunked(stream, buffer, response.body))
        {
            response.error = "the chunked response ended early";
            return response;
        }
    }
    else if (!contentLength.empty())
    {
        std::size_t expected = 0;
        try
        {
            expected = static_cast<std::size_t>(std::stoull(contentLength));
        }
        catch (...)
        {
            response.error = "malformed Content-Length";
            return response;
        }
        if (expected > kMaxBody)
        {
            response.error = "the response body was too large";
            return response;
        }
        while (buffer.size() < expected)
        {
            if (!readMore(stream, buffer))
            {
                response.error = "the response body ended early";
                return response;
            }
        }
        response.body.assign(buffer, 0, expected);
    }
    else
    {
        // No length and no chunking: the body runs to end of stream.
        while (readMore(stream, buffer))
        {
            if (buffer.size() > kMaxBody)
            {
                response.error = "the response body was too large";
                return response;
            }
        }
        response.body = std::move(buffer);
    }
    return response;
}

// --------------------------------------------------------- request writing --

// The header block a real client sends, in the order it sends it. This order is
// the whole reason this transport exists, so it is written literally rather
// than assembled from a map -- a map would not keep it.
//
// The names are lower-case to match the capture this was built from. Header
// names are case-insensitive and every server lower-cases them to look them up,
// so this is what a server sees either way; if a raw-byte comparison ever
// matters, this table is the one place to change.
Headers orderedHeaders(const Request& request, const Url& url, bool haveBody, std::size_t bodySize)
{
    Headers out;
    const auto supplied = [&request](std::string_view name) -> const std::string* {
        for (const auto& [key, value] : request.headers)
        {
            if (iequals(key, name))
                return &value;
        }
        return nullptr;
    };
    // A default the caller overrode keeps its position and takes their value.
    const auto add = [&out, &supplied](const char* name, const std::string& fallback) {
        const std::string* override = supplied(name);
        out.emplace_back(name, override ? *override : fallback);
    };

    if (requestForm() == RequestForm::Executor)
    {
        // FIVE headers, in this order, and nothing else:
        //
        //     Host: <host[:port]>          the URL without its scheme
        //     Accept: */*
        //     Roblox-Game-Id: <guid>
        //     Roblox-Session-Id: {"GameId":"<the same guid>"}
        //     User-Agent: Roblox/WinInet
        //
        // An earlier revision sent the client's whole block with User-Identifier
        // and Fingerprint inserted, plus Roblox-Id, traceparent, Accept-Encoding,
        // Cache-Control and Connection. That was the wrong shape; none of them
        // belong here.
        //
        // Canonical casing, matching the capture. Anything the caller supplied
        // still overrides by name and keeps this position.
        add("Host", hostHeaderValue(url));
        add("Accept", kDefaultAccept);
        // Both come from executorGameId(), which is randomised ONCE per run.
        // They must not be derived separately: the session id embeds the game
        // id, so two independent generations would disagree inside a single
        // request and be a louder tell than the fixed constant ever was.
        add("Roblox-Game-Id", executorGameId());
        add("Roblox-Session-Id", executorSessionId());
        add("User-Agent", kExecutorUserAgent);
        for (const auto& [key, value] : request.headers)
        {
            const std::string name = lower(key);
            // Only the five above are emitted by default, so only those are
            // skipped -- a caller that wants Cache-Control or Connection can
            // still add one and it will be sent.
            if (name == "host" || name == "accept" || name == "roblox-game-id"
                || name == "roblox-session-id" || name == "user-agent"
                || name == "content-length")
                continue;
            out.emplace_back(name, value);
        }
        // Content-Length is not part of the captured block, but a body without
        // it is a malformed request, so it is emitted when there is one.
        if (haveBody)
            out.emplace_back("Content-Length", std::to_string(bodySize));
        return out;
    }

    add("host", hostHeaderValue(url));
    add("accept", kDefaultAccept);
    add("accept-encoding", kDefaultAcceptEncoding);
    add("cache-control", kDefaultCacheControl);
    add("user-agent", userAgent());
    add("roblox-id", kDefaultRobloxId);
    add("traceparent", newTraceparent());

    // Anything the script set that is not one of the above, in the order it set
    // them, followed by the body framing. `connection` stays last, as sent.
    for (const auto& [key, value] : request.headers)
    {
        const std::string name = lower(key);
        if (name == "host" || name == "accept" || name == "accept-encoding" || name == "cache-control"
            || name == "user-agent" || name == "roblox-id" || name == "traceparent" || name == "connection"
            || name == "content-length")
            continue;
        out.emplace_back(name, value);
    }
    if (haveBody)
        out.emplace_back("content-length", std::to_string(bodySize));
    add("connection", kDefaultConnection);
    return out;
}

std::string serialiseRequest(const Request& request, const Url& url)
{
    const bool haveBody = !request.body.empty();
    std::string text = request.method + " " + url.target + " HTTP/1.1\r\n";
    for (const auto& [name, value] : orderedHeaders(request, url, haveBody, request.body.size()))
        text += name + ": " + value + "\r\n";
    text += "\r\n";
    text += request.body;
    return text;
}

// ------------------------------------------------------------------ socket --

SOCKET connectTo(const Url& url, std::string& error)
{
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* results = nullptr;
    if (getaddrinfo(url.host.c_str(), url.port.c_str(), &hints, &results) != 0 || !results)
    {
        error = "could not resolve " + url.host;
        return INVALID_SOCKET;
    }

    SOCKET handle = INVALID_SOCKET;
    for (addrinfo* entry = results; entry; entry = entry->ai_next)
    {
        handle = ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (handle == INVALID_SOCKET)
            continue;
        if (::connect(handle, entry->ai_addr, static_cast<int>(entry->ai_addrlen)) == 0)
            break;
        closesocket(handle);
        handle = INVALID_SOCKET;
    }
    freeaddrinfo(results);

    if (handle == INVALID_SOCKET)
    {
        error = "could not connect to " + url.host + ":" + url.port;
        return INVALID_SOCKET;
    }

    // Without a timeout a server that accepts and then says nothing wedges the
    // whole run, which is exactly what --online must not do.
    DWORD timeout = 30000;
    setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    return handle;
}

struct SocketGuard
{
    SOCKET handle = INVALID_SOCKET;
    ~SocketGuard()
    {
        if (handle != INVALID_SOCKET)
            closesocket(handle);
    }
};

Response exchange(const Request& request, const Url& url, bool& redirected, std::string& location)
{
    Response response;
    redirected = false;

    std::string error;
    SocketGuard socket;
    socket.handle = connectTo(url, error);
    if (socket.handle == INVALID_SOCKET)
    {
        response.error = error;
        return response;
    }

    std::unique_ptr<Stream> stream;
    if (url.secure)
    {
        auto tls = std::make_unique<TlsStream>();
        if (!tls->connect(socket.handle, url.host, error))
        {
            response.error = error + " (" + url.host + ")";
            return response;
        }
        stream = std::move(tls);
    }
    else
    {
        stream = std::make_unique<PlainStream>(socket.handle);
    }

    const std::string text = serialiseRequest(request, url);
    if (!stream->write(text.data(), text.size()))
    {
        response.error = "request to " + request.url + " could not be sent";
        return response;
    }

    const bool wantBody = !iequals(request.method, "HEAD");
    RawResponse raw = readResponse(*stream, wantBody);
    if (!raw.error.empty())
    {
        response.error = raw.error;
        return response;
    }

    if (raw.statusCode == 301 || raw.statusCode == 302 || raw.statusCode == 303 || raw.statusCode == 307
        || raw.statusCode == 308)
    {
        location = findHeader(raw.headers, "Location");
        if (!location.empty())
        {
            redirected = true;
            return response;
        }
    }

    response.statusCode = raw.statusCode;
    response.statusMessage = raw.statusMessage;
    response.success = raw.statusCode >= 200 && raw.statusCode < 300;
    response.headers = raw.headers;

    const std::string encoding = findHeader(raw.headers, "Content-Encoding");
    if (!decodeBody(encoding, raw.body, response.body))
    {
        response.error = "the response used an unsupported Content-Encoding: " + encoding;
        response.success = false;
    }
    return response;
}

#endif // _WIN32
} // namespace

Outcome perform(const Request& request)
{
    Outcome outcome;
#if defined(_WIN32)
    Url url;
    if (!parseUrl(request.url, url))
        return outcome; // not ours; the caller falls back

    static Winsock winsock;
    if (!winsock.ok)
        return outcome;

    outcome.attempted = true;

    Request current = request;
    Url currentUrl = url;
    for (int hop = 0; hop <= kMaxRedirects; ++hop)
    {
        bool redirected = false;
        std::string location;
        outcome.response = exchange(current, currentUrl, redirected, location);
        if (!redirected)
            return outcome;

        // A relative Location is resolved against the URL that produced it.
        std::string next = location;
        if (next.find("://") == std::string::npos)
        {
            const std::string base = (currentUrl.secure ? "https://" : "http://") + hostHeaderValue(currentUrl);
            if (!next.empty() && next.front() == '/')
                next = base + next;
            else
                next = base + "/" + next;
        }
        Url parsed;
        if (!parseUrl(next, parsed))
        {
            outcome.response.error = "redirect to a URL that could not be parsed: " + location;
            return outcome;
        }
        // 303 always becomes a GET; 301 and 302 do in practice for POST, which
        // is what every browser and WinHTTP already did here.
        if (outcome.response.statusCode == 303 || outcome.response.statusCode == 301
            || outcome.response.statusCode == 302)
        {
            if (!iequals(current.method, "HEAD"))
                current.method = "GET";
            current.body.clear();
        }
        current.url = next;
        currentUrl = parsed;
    }
    outcome.response.error = "too many redirects for " + request.url;
    outcome.response.success = false;
#else
    (void)request;
#endif
    return outcome;
}
} // namespace http::raw
