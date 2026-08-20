#pragma once

#include <string>
#include <utility>
#include <vector>

namespace http
{
// What Roblox itself puts on the wire. Scripts fingerprint this, and services
// that gate on it reject anything else, so it is the default for every request
// the emulator sends unless the caller sets its own User-Agent.
inline constexpr const char* kDefaultUserAgent = "Roblox/WinInet";

using Headers = std::vector<std::pair<std::string, std::string>>;

struct Request
{
    std::string method = "GET";
    std::string url;
    Headers headers;
    std::string body;
};

struct Response
{
    bool success = false;
    int statusCode = 0;
    std::string statusMessage;
    std::string body;
    Headers headers;
    // Set when the request could not be attempted or the transport failed.
    // Distinct from an HTTP error status, which is a completed request.
    std::string error;
};

// Real network access is opt-in via --online. While disabled, perform() answers
// from the offline emulator instead of touching the network at all.
void setOnlineEnabled(bool enabled);
[[nodiscard]] bool onlineEnabled();

[[nodiscard]] Response perform(const Request& request);
} // namespace http
