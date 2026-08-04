#include <medal/decompiler.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
using NativeSocket = int;
constexpr NativeSocket kInvalidSocket = -1;
#endif

namespace {

constexpr std::size_t kMaximumHeaderBytes = 64U * 1024U;
constexpr int kExitUsage = 2;
constexpr int kExitNetwork = 3;

struct ServerOptions {
    std::string bind_address{"127.0.0.1"};
    std::uint16_t port{3000};
    std::size_t max_body_bytes{16U * 1024U * 1024U};
    std::size_t workers{std::clamp<std::size_t>(std::thread::hardware_concurrency(), 1, 32)};
    std::size_t max_pending{128};
    std::uint32_t io_timeout_seconds{15};
    bool base64_body{true};
    std::optional<std::string> bearer_token;
    medal::DecompileOptions decompile;
    bool show_help{};
    bool show_version{};

    ServerOptions() {
        // Preserve compatibility with the original local Roblox-facing server.
        decompile.format = medal::BytecodeFormat::Luau;
        decompile.luau_opcode_key = 203;
    }
};

class SocketHandle {
public:
    SocketHandle() = default;
    explicit SocketHandle(NativeSocket socket) noexcept : socket_(socket) {}
    ~SocketHandle() { reset(); }

    SocketHandle(const SocketHandle&) = delete;
    SocketHandle& operator=(const SocketHandle&) = delete;

    SocketHandle(SocketHandle&& other) noexcept : socket_(std::exchange(other.socket_, kInvalidSocket)) {}
    SocketHandle& operator=(SocketHandle&& other) noexcept {
        if (this != &other) {
            reset();
            socket_ = std::exchange(other.socket_, kInvalidSocket);
        }
        return *this;
    }

    [[nodiscard]] NativeSocket get() const noexcept { return socket_; }
    [[nodiscard]] bool valid() const noexcept { return socket_ != kInvalidSocket; }

    [[nodiscard]] NativeSocket release() noexcept {
        return std::exchange(socket_, kInvalidSocket);
    }

    void reset(NativeSocket replacement = kInvalidSocket) noexcept {
        if (valid()) {
#if defined(_WIN32)
            closesocket(socket_);
#else
            close(socket_);
#endif
        }
        socket_ = replacement;
    }

private:
    NativeSocket socket_{kInvalidSocket};
};

#if defined(_WIN32)
class SocketRuntime {
public:
    SocketRuntime() {
        WSADATA data{};
        ok_ = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~SocketRuntime() {
        if (ok_) {
            WSACleanup();
        }
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }

private:
    bool ok_{};
};
#else
class SocketRuntime {
public:
    [[nodiscard]] bool ok() const noexcept { return true; }
};
#endif

[[nodiscard]] int socket_error_code() noexcept {
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

[[nodiscard]] std::string socket_error(std::string_view action) {
    return std::string(action) + " failed (socket error " + std::to_string(socket_error_code()) + ")";
}

void print_usage(std::ostream& out) {
    out <<
        "Medal local HTTP decompiler server\n\n"
        "Usage:\n"
        "  medal-server [options]\n\n"
        "Network options:\n"
        "      --bind <IPv4>            Bind address (default: 127.0.0.1)\n"
        "      --port <1..65535>        TCP port (default: 3000)\n"
        "      --workers <n>            Fixed worker-thread count\n"
        "      --max-pending <n>        Maximum queued connections (default: 128)\n"
        "      --max-body-mib <n>       Maximum request body size (default: 16)\n"
        "      --timeout-seconds <n>    Per-read/write timeout (default: 15)\n"
        "      --token <value>          Require Authorization: Bearer <value>\n\n"
        "Request/input options:\n"
        "      --base64                 Treat POST bodies as Base64 (default)\n"
        "      --raw                    Treat POST bodies as raw bytecode\n"
        "  -f, --format <auto|lua51|luau>\n"
        "  -k, --key <1..255>          Luau opcode key (default: 203)\n"
        "      --strict                Promote decompiler warnings to errors\n\n"
        "Routes:\n"
        "  POST /decompile             Decompile one request body\n"
        "  GET  /health                Readiness check\n\n"
        "This server is HTTP-only. Keep the default loopback bind unless a trusted\n"
        "reverse proxy supplies authentication and TLS.\n";
}

[[nodiscard]] bool parse_unsigned(std::string_view text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 10);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

[[nodiscard]] bool parse_format(std::string_view value, medal::BytecodeFormat& format) {
    if (value == "auto") {
        format = medal::BytecodeFormat::Auto;
        return true;
    }
    if (value == "lua51" || value == "lua5.1" || value == "lua") {
        format = medal::BytecodeFormat::Lua51;
        return true;
    }
    if (value == "luau") {
        format = medal::BytecodeFormat::Luau;
        return true;
    }
    return false;
}

[[nodiscard]] std::optional<std::string> parse_arguments(int argc, char** argv, ServerOptions& options) {
    auto value_after = [&](int& index, std::string_view option) -> std::optional<std::string_view> {
        if (index + 1 >= argc) {
            return std::nullopt;
        }
        ++index;
        (void)option;
        return std::string_view(argv[index]);
    };

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        if (argument == "-h" || argument == "--help") {
            options.show_help = true;
        } else if (argument == "-V" || argument == "--version") {
            options.show_version = true;
        } else if (argument == "--base64") {
            options.base64_body = true;
        } else if (argument == "--raw") {
            options.base64_body = false;
        } else if (argument == "--strict") {
            options.decompile.strict = true;
        } else if (argument == "--bind") {
            const auto value = value_after(i, argument);
            if (!value) return "option '--bind' requires a value";
            options.bind_address = std::string(*value);
        } else if (argument == "--token") {
            const auto value = value_after(i, argument);
            if (!value || value->empty()) return "option '--token' requires a non-empty value";
            options.bearer_token = std::string(*value);
        } else if (argument == "--port" || argument == "--workers" || argument == "--max-pending" ||
                   argument == "--max-body-mib" || argument == "--timeout-seconds" ||
                   argument == "-k" || argument == "--key") {
            const auto value = value_after(i, argument);
            if (!value) return std::string("option '") + std::string(argument) + "' requires a value";
            std::uint64_t number{};
            if (!parse_unsigned(*value, number)) {
                return std::string("option '") + std::string(argument) + "' requires an unsigned integer";
            }
            if (argument == "--port") {
                if (number == 0 || number > 65535) return "--port must be from 1 through 65535";
                options.port = static_cast<std::uint16_t>(number);
            } else if (argument == "--workers") {
                if (number == 0 || number > 256) return "--workers must be from 1 through 256";
                options.workers = static_cast<std::size_t>(number);
            } else if (argument == "--max-pending") {
                if (number == 0 || number > 1'000'000) return "--max-pending must be from 1 through 1000000";
                options.max_pending = static_cast<std::size_t>(number);
            } else if (argument == "--max-body-mib") {
                constexpr std::uint64_t bytes_per_mib = 1024ULL * 1024ULL;
                if (number == 0 || number > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) / bytes_per_mib) {
                    return "--max-body-mib is outside the supported range";
                }
                options.max_body_bytes = static_cast<std::size_t>(number * bytes_per_mib);
                options.decompile.limits.max_input_bytes = options.max_body_bytes;
            } else if (argument == "--timeout-seconds") {
                if (number == 0 || number > 3600) return "--timeout-seconds must be from 1 through 3600";
                options.io_timeout_seconds = static_cast<std::uint32_t>(number);
            } else {
                if (number == 0 || number > 255) return "--key must be from 1 through 255";
                options.decompile.luau_opcode_key = static_cast<std::uint8_t>(number);
            }
        } else if (argument == "-f" || argument == "--format") {
            const auto value = value_after(i, argument);
            if (!value) return "option '--format' requires a value";
            if (!parse_format(*value, options.decompile.format)) {
                return std::string("unknown format '") + std::string(*value) + "'";
            }
        } else {
            return std::string("unknown option '") + std::string(argument) + "'";
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::string lowercase(std::string_view value) {
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch) {
        if (ch >= 'A' && ch <= 'Z') {
            return static_cast<char>(ch - 'A' + 'a');
        }
        return static_cast<char>(ch);
    });
    return result;
}

[[nodiscard]] std::string_view trim(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r' || value.front() == '\n')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n')) {
        value.remove_suffix(1);
    }
    return value;
}

struct HttpRequest {
    std::string method;
    std::string target;
    std::unordered_map<std::string, std::string> headers;
    std::vector<std::uint8_t> body;
};

enum class ReceiveResult {
    Data,
    Closed,
    TimedOut,
    Failed,
};

[[nodiscard]] bool is_timeout_error(int error) noexcept {
#if defined(_WIN32)
    return error == WSAETIMEDOUT || error == WSAEWOULDBLOCK;
#else
    return error == EAGAIN || error == EWOULDBLOCK || error == ETIMEDOUT;
#endif
}

[[nodiscard]] ReceiveResult receive_some(
    NativeSocket socket,
    char* destination,
    std::size_t capacity,
    std::size_t& received
) {
#if defined(_WIN32)
    const auto capped = std::min<std::size_t>(capacity, static_cast<std::size_t>(std::numeric_limits<int>::max()));
    const int result = recv(socket, destination, static_cast<int>(capped), 0);
    if (result == 0) {
        received = 0;
        return ReceiveResult::Closed;
    }
    if (result < 0) {
        received = 0;
        return is_timeout_error(socket_error_code()) ? ReceiveResult::TimedOut : ReceiveResult::Failed;
    }
    received = static_cast<std::size_t>(result);
#else
    const auto result = recv(socket, destination, capacity, 0);
    if (result == 0) {
        received = 0;
        return ReceiveResult::Closed;
    }
    if (result < 0) {
        received = 0;
        return is_timeout_error(socket_error_code()) ? ReceiveResult::TimedOut : ReceiveResult::Failed;
    }
    received = static_cast<std::size_t>(result);
#endif
    return ReceiveResult::Data;
}

[[nodiscard]] bool send_all(NativeSocket socket, std::string_view data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const auto remaining = data.size() - sent;
#if defined(_WIN32)
        const auto capped = std::min<std::size_t>(remaining, static_cast<std::size_t>(std::numeric_limits<int>::max()));
        const int result = send(socket, data.data() + sent, static_cast<int>(capped), 0);
#else
#if defined(MSG_NOSIGNAL)
        const auto result = send(socket, data.data() + sent, remaining, MSG_NOSIGNAL);
#else
        const auto result = send(socket, data.data() + sent, remaining, 0);
#endif
#endif
        if (result <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(result);
    }
    return true;
}

[[nodiscard]] std::string reason_phrase(int status) {
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 422: return "Unprocessable Content";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

void send_response(
    NativeSocket socket,
    int status,
    std::string_view body,
    std::string_view content_type = "text/plain; charset=utf-8",
    std::span<const std::pair<std::string_view, std::string_view>> extra_headers = {}
) {
    std::string response;
    response.reserve(body.size() + 384);
    response += "HTTP/1.1 ";
    response += std::to_string(status);
    response.push_back(' ');
    response += reason_phrase(status);
    response += "\r\nContent-Type: ";
    response += content_type;
    response += "\r\nContent-Length: ";
    response += std::to_string(body.size());
    response += "\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n";
    for (const auto& [name, value] : extra_headers) {
        response += name;
        response += ": ";
        response += value;
        response += "\r\n";
    }
    response += "\r\n";
    response.append(body);
    (void)send_all(socket, response);
}

[[nodiscard]] bool parse_request_headers(
    std::string_view header_text,
    HttpRequest& request,
    std::string& error
) {
    const auto first_end = header_text.find("\r\n");
    if (first_end == std::string_view::npos) {
        error = "malformed HTTP request line";
        return false;
    }

    const auto request_line = header_text.substr(0, first_end);
    const auto first_space = request_line.find(' ');
    const auto second_space = first_space == std::string_view::npos
        ? std::string_view::npos
        : request_line.find(' ', first_space + 1);
    if (first_space == std::string_view::npos || second_space == std::string_view::npos) {
        error = "malformed HTTP request line";
        return false;
    }
    request.method = std::string(request_line.substr(0, first_space));
    request.target = std::string(request_line.substr(first_space + 1, second_space - first_space - 1));
    const auto version = request_line.substr(second_space + 1);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") {
        error = "only HTTP/1.0 and HTTP/1.1 are supported";
        return false;
    }

    std::size_t cursor = first_end + 2;
    while (cursor < header_text.size()) {
        const auto end = header_text.find("\r\n", cursor);
        const auto line_end = end == std::string_view::npos ? header_text.size() : end;
        const auto line = header_text.substr(cursor, line_end - cursor);
        if (line.empty()) {
            break;
        }
        if (line.front() == ' ' || line.front() == '\t') {
            error = "obsolete folded HTTP headers are not supported";
            return false;
        }
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            error = "malformed HTTP header";
            return false;
        }
        const auto name = lowercase(trim(line.substr(0, colon)));
        const auto value = std::string(trim(line.substr(colon + 1)));
        if (name.empty()) {
            error = "empty HTTP header name";
            return false;
        }
        if (!request.headers.emplace(name, value).second) {
            error = "duplicate HTTP header '" + name + "'";
            return false;
        }
        if (end == std::string_view::npos) {
            break;
        }
        cursor = end + 2;
    }
    return true;
}

[[nodiscard]] bool receive_request(
    NativeSocket socket,
    std::size_t max_body_bytes,
    HttpRequest& request,
    int& status,
    std::string& error
) {
    std::string buffer;
    buffer.reserve(8192);
    std::array<char, 8192> block{};
    std::size_t header_end = std::string::npos;

    while ((header_end = buffer.find("\r\n\r\n")) == std::string::npos) {
        if (buffer.size() >= kMaximumHeaderBytes) {
            status = 431;
            error = "request headers exceed 64 KiB";
            return false;
        }
        std::size_t amount{};
        const auto receive_result = receive_some(socket, block.data(), block.size(), amount);
        if (receive_result != ReceiveResult::Data) {
            status = receive_result == ReceiveResult::TimedOut ? 408 : 400;
            error = receive_result == ReceiveResult::TimedOut
                ? "request timed out while reading HTTP headers"
                : "connection closed or failed before the HTTP headers were complete";
            return false;
        }
        if (amount > kMaximumHeaderBytes - std::min(kMaximumHeaderBytes, buffer.size())) {
            status = 431;
            error = "request headers exceed 64 KiB";
            return false;
        }
        buffer.append(block.data(), amount);
    }

    if (!parse_request_headers(std::string_view(buffer).substr(0, header_end + 2), request, error)) {
        status = 400;
        return false;
    }

    const auto transfer = request.headers.find("transfer-encoding");
    if (transfer != request.headers.end() && lowercase(trim(transfer->second)) != "identity") {
        status = 415;
        error = "chunked or compressed request bodies are not supported";
        return false;
    }

    std::size_t content_length = 0;
    const auto content_length_header = request.headers.find("content-length");
    if (content_length_header != request.headers.end()) {
        std::uint64_t value{};
        if (!parse_unsigned(trim(content_length_header->second), value) ||
            value > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
            status = 400;
            error = "invalid Content-Length header";
            return false;
        }
        content_length = static_cast<std::size_t>(value);
    } else if (request.method == "POST") {
        status = 411;
        error = "POST requests require Content-Length";
        return false;
    }

    if (content_length > max_body_bytes) {
        status = 413;
        error = "request body exceeds the configured limit";
        return false;
    }

    const auto body_start = header_end + 4;
    const auto buffered_body = buffer.size() - body_start;
    if (buffered_body > content_length) {
        status = 400;
        error = "request contains data after the declared body";
        return false;
    }

    request.body.reserve(content_length);
    request.body.insert(
        request.body.end(),
        reinterpret_cast<const std::uint8_t*>(buffer.data() + body_start),
        reinterpret_cast<const std::uint8_t*>(buffer.data() + buffer.size())
    );

    while (request.body.size() < content_length) {
        const auto remaining = content_length - request.body.size();
        const auto capacity = std::min<std::size_t>(remaining, block.size());
        std::size_t amount{};
        const auto receive_result = receive_some(socket, block.data(), capacity, amount);
        if (receive_result != ReceiveResult::Data) {
            status = receive_result == ReceiveResult::TimedOut ? 408 : 400;
            error = receive_result == ReceiveResult::TimedOut
                ? "request timed out while reading the HTTP body"
                : "connection closed or failed before the request body was complete";
            return false;
        }
        request.body.insert(
            request.body.end(),
            reinterpret_cast<const std::uint8_t*>(block.data()),
            reinterpret_cast<const std::uint8_t*>(block.data()) + amount
        );
    }
    return true;
}

[[nodiscard]] int base64_value(unsigned char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

[[nodiscard]] bool decode_base64(
    std::span<const std::uint8_t> encoded,
    std::size_t output_limit,
    std::vector<std::uint8_t>& decoded,
    std::string& error
) {
    std::vector<std::uint8_t> compact;
    compact.reserve(encoded.size());
    for (const auto ch : encoded) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        compact.push_back(ch);
    }

    if (compact.empty()) {
        decoded.clear();
        return true;
    }
    if ((compact.size() % 4) != 0) {
        error = "Base64 length must be a multiple of four";
        return false;
    }

    const auto padding = (compact.back() == '=' ? 1U : 0U) +
        (compact.size() >= 2 && compact[compact.size() - 2] == '=' ? 1U : 0U);
    const auto estimated = (compact.size() / 4) * 3 - padding;
    if (estimated > output_limit) {
        error = "decoded Base64 body exceeds the configured input limit";
        return false;
    }
    decoded.reserve(estimated);

    for (std::size_t i = 0; i < compact.size(); i += 4) {
        const bool final_group = i + 4 == compact.size();
        const auto a = base64_value(compact[i]);
        const auto b = base64_value(compact[i + 1]);
        const bool pad_c = compact[i + 2] == '=';
        const bool pad_d = compact[i + 3] == '=';
        const auto c = pad_c ? 0 : base64_value(compact[i + 2]);
        const auto d = pad_d ? 0 : base64_value(compact[i + 3]);

        const bool noncanonical_padding = (pad_c && (b & 0x0f) != 0) ||
            (!pad_c && pad_d && (c & 0x03) != 0);
        if (a < 0 || b < 0 || c < 0 || d < 0 || (pad_c && !pad_d) ||
            (!final_group && (pad_c || pad_d)) || noncanonical_padding) {
            error = "request body contains invalid Base64";
            return false;
        }

        const auto bits = (static_cast<std::uint32_t>(a) << 18U) |
            (static_cast<std::uint32_t>(b) << 12U) |
            (static_cast<std::uint32_t>(c) << 6U) |
            static_cast<std::uint32_t>(d);
        decoded.push_back(static_cast<std::uint8_t>((bits >> 16U) & 0xffU));
        if (!pad_c) decoded.push_back(static_cast<std::uint8_t>((bits >> 8U) & 0xffU));
        if (!pad_d) decoded.push_back(static_cast<std::uint8_t>(bits & 0xffU));
    }
    return true;
}

[[nodiscard]] bool authorized(const HttpRequest& request, const ServerOptions& options) {
    if (!options.bearer_token) {
        return true;
    }
    const auto found = request.headers.find("authorization");
    if (found == request.headers.end()) {
        return false;
    }
    const auto expected = "Bearer " + *options.bearer_token;
    const auto actual = std::string_view(found->second);
    const auto maximum = std::max(actual.size(), expected.size());
    std::uint32_t difference = static_cast<std::uint32_t>(actual.size() ^ expected.size());
    for (std::size_t i = 0; i < maximum; ++i) {
        const auto left = i < actual.size() ? static_cast<unsigned char>(actual[i]) : 0U;
        const auto right = i < expected.size() ? static_cast<unsigned char>(expected[i]) : 0U;
        difference |= static_cast<std::uint32_t>(left ^ right);
    }
    return difference == 0;
}

[[nodiscard]] std::string diagnostics_text(const medal::DecompileResult& result) {
    std::string text;
    for (const auto& diagnostic : result.diagnostics) {
        text += std::string(medal::severity_name(diagnostic.severity));
        text += " [";
        text += diagnostic.code;
        text += "]: ";
        text += diagnostic.message;
        if (diagnostic.function_index != static_cast<std::size_t>(-1)) {
            text += " (function ";
            text += std::to_string(diagnostic.function_index);
            if (diagnostic.program_counter >= 0) {
                text += ", pc ";
                text += std::to_string(diagnostic.program_counter);
            }
            text += ')';
        } else if (diagnostic.offset != 0) {
            text += " (offset ";
            text += std::to_string(diagnostic.offset);
            text += ')';
        }
        text.push_back('\n');
    }
    return text;
}

void handle_connection(SocketHandle client, const ServerOptions& options) {
    HttpRequest request;
    int status = 400;
    std::string error;
    if (!receive_request(client.get(), options.max_body_bytes, request, status, error)) {
        send_response(client.get(), status, error + "\n");
        return;
    }

    const auto query = request.target.find('?');
    const auto path = request.target.substr(0, query);

    if (request.method == "OPTIONS") {
        static constexpr std::pair<std::string_view, std::string_view> headers[]{
            {"Allow", "GET, POST, OPTIONS"},
        };
        send_response(client.get(), 204, {}, "text/plain", headers);
        return;
    }
    if (path == "/health") {
        if (request.method != "GET") {
            static constexpr std::pair<std::string_view, std::string_view> headers[]{{"Allow", "GET"}};
            send_response(client.get(), 405, "method not allowed\n", "text/plain", headers);
            return;
        }
        send_response(client.get(), 200, "ok\n");
        return;
    }
    if (path != "/decompile") {
        send_response(client.get(), 404, "not found\n");
        return;
    }
    if (request.method != "POST") {
        static constexpr std::pair<std::string_view, std::string_view> headers[]{{"Allow", "POST"}};
        send_response(client.get(), 405, "method not allowed\n", "text/plain", headers);
        return;
    }
    if (!authorized(request, options)) {
        static constexpr std::pair<std::string_view, std::string_view> headers[]{{"WWW-Authenticate", "Bearer"}};
        send_response(client.get(), 401, "unauthorized\n", "text/plain", headers);
        return;
    }

    std::vector<std::uint8_t> bytecode;
    if (options.base64_body) {
        if (!decode_base64(request.body, options.decompile.limits.max_input_bytes, bytecode, error)) {
            send_response(client.get(), 400, error + "\n");
            return;
        }
    } else {
        bytecode = std::move(request.body);
    }

    const auto result = medal::decompile(std::span<const std::uint8_t>(bytecode), options.decompile);
    if (!result.success) {
        auto body = diagnostics_text(result);
        if (body.empty()) {
            body = "decompilation failed\n";
        }
        send_response(client.get(), 422, body);
        return;
    }
    send_response(client.get(), 200, result.source);
}

class SocketQueue {
public:
    explicit SocketQueue(std::size_t maximum) : maximum_(maximum) {}

    [[nodiscard]] bool push(SocketHandle& socket) {
        std::lock_guard lock(mutex_);
        if (stopping_ || queue_.size() >= maximum_) {
            return false;
        }
        queue_.push_back(std::move(socket));
        condition_.notify_one();
        return true;
    }

    [[nodiscard]] std::optional<SocketHandle> pop() {
        std::unique_lock lock(mutex_);
        condition_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) {
            return std::nullopt;
        }
        auto socket = std::move(queue_.front());
        queue_.pop_front();
        return socket;
    }

    void stop() {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        condition_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<SocketHandle> queue_;
    std::size_t maximum_{};
    bool stopping_{};
};

[[nodiscard]] bool configure_client_timeouts(
    NativeSocket socket,
    std::uint32_t timeout_seconds,
    std::string& error
) {
#if defined(_WIN32)
    const auto timeout_milliseconds = static_cast<DWORD>(timeout_seconds * 1000U);
    const auto* value = reinterpret_cast<const char*>(&timeout_milliseconds);
    const auto value_size = static_cast<int>(sizeof(timeout_milliseconds));
    if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, value, value_size) != 0 ||
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, value, value_size) != 0) {
        error = socket_error("setsockopt timeout");
        return false;
    }
#else
    timeval timeout{};
    timeout.tv_sec = static_cast<time_t>(timeout_seconds);
    if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) {
        error = socket_error("setsockopt timeout");
        return false;
    }
#endif
    return true;
}

[[nodiscard]] SocketHandle create_listener(const ServerOptions& options, std::string& error) {
    SocketHandle listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!listener.valid()) {
        error = socket_error("socket");
        return {};
    }

#if defined(_WIN32)
    int exclusive = 1;
    (void)setsockopt(
        listener.get(),
        SOL_SOCKET,
        SO_EXCLUSIVEADDRUSE,
        reinterpret_cast<const char*>(&exclusive),
        static_cast<int>(sizeof(exclusive))
    );
#else
    int reuse = 1;
    (void)setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(options.port);
    if (inet_pton(AF_INET, options.bind_address.c_str(), &address.sin_addr) != 1) {
        error = "--bind must be a numeric IPv4 address";
        return {};
    }

#if defined(_WIN32)
    const auto address_size = static_cast<int>(sizeof(address));
#else
    const auto address_size = static_cast<socklen_t>(sizeof(address));
#endif
    if (bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), address_size) != 0) {
        error = socket_error("bind");
        return {};
    }
    if (listen(listener.get(), SOMAXCONN) != 0) {
        error = socket_error("listen");
        return {};
    }
    return listener;
}

} // namespace

int main(int argc, char** argv) {
    ServerOptions options;
    if (const auto error = parse_arguments(argc, argv, options)) {
        std::cerr << "medal-server: error: " << *error << "\n\n";
        print_usage(std::cerr);
        return kExitUsage;
    }
    if (options.show_help) {
        print_usage(std::cout);
        return 0;
    }
    if (options.show_version) {
        std::cout << "medal-server " << medal::version() << '\n';
        return 0;
    }

    SocketRuntime runtime;
    if (!runtime.ok()) {
        std::cerr << "medal-server: error: failed to initialize the socket runtime\n";
        return kExitNetwork;
    }

#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif

    std::string error;
    auto listener = create_listener(options, error);
    if (!listener.valid()) {
        std::cerr << "medal-server: error: " << error << '\n';
        return kExitNetwork;
    }

    SocketQueue queue(options.max_pending);
    std::vector<std::thread> workers;
    workers.reserve(options.workers);
    for (std::size_t i = 0; i < options.workers; ++i) {
        workers.emplace_back([&queue, &options] {
            while (auto client = queue.pop()) {
                try {
                    handle_connection(std::move(*client), options);
                } catch (const std::exception& exception) {
                    std::cerr << "medal-server: request failed: " << exception.what() << '\n';
                } catch (...) {
                    std::cerr << "medal-server: request failed with an unknown exception\n";
                }
            }
        });
    }

    std::cout << "medal-server " << medal::version() << " listening on http://"
              << options.bind_address << ':' << options.port
              << " with " << options.workers << " worker(s), "
              << (options.base64_body ? "Base64" : "raw") << " request bodies, format "
              << medal::format_name(options.decompile.format) << ", Luau key "
              << static_cast<unsigned>(options.decompile.luau_opcode_key) << '\n';

    for (;;) {
        sockaddr_in peer{};
#if defined(_WIN32)
        int peer_length = static_cast<int>(sizeof(peer));
#else
        socklen_t peer_length = sizeof(peer);
#endif
        SocketHandle client(accept(listener.get(), reinterpret_cast<sockaddr*>(&peer), &peer_length));
        if (!client.valid()) {
            std::cerr << "medal-server: " << socket_error("accept") << '\n';
            continue;
        }
        if (!configure_client_timeouts(client.get(), options.io_timeout_seconds, error)) {
            std::cerr << "medal-server: " << error << '\n';
            continue;
        }
        if (!queue.push(client)) {
            send_response(client.get(), 503, "server queue is full\n");
        }
    }

}
