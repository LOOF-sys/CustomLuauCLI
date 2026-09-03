#pragma once

#include <string>
#include <utility>
#include <vector>

namespace http
{
// What Roblox itself puts on the wire. Scripts fingerprint these, and services
// that gate on them reject anything else, so they are the defaults for every
// request the emulator sends unless the caller sets its own.
//
// Taken from a real client's request. `Host` is absent on purpose: it is
// derived from the URL and WinHTTP sets it. The names are given in canonical
// casing rather than the all-lowercase form a capture displays -- header names
// are case-insensitive and every server lowercases them to look them up, and
// `Host:` is the tell that a lowercase capture was normalised, since no client
// sends it that way.
// The product token is the only part that differs between the player and
// Studio; everything after it is identical. `xdebug.useragent("studio")` /
// `("player")` switches which one goes out.
inline constexpr const char* kUserAgentPlayer = "Roblox/WinInet";
inline constexpr const char* kUserAgentStudio = "RobloxStudio/WinInet";
inline constexpr const char* kUserAgentDetail
    = " RobloxApp/0.735.0.7351131 (GlobalDist; RobloxDirectDownload)";

// Player unless switched. Read at send time, so a change applies to the next
// request rather than needing the run restarted.
void setUserAgentStudio(bool studio);
[[nodiscard]] bool userAgentIsStudio();
[[nodiscard]] std::string userAgent();
inline constexpr const char* kDefaultAccept = "*/*";
inline constexpr const char* kDefaultAcceptEncoding = "deflate, gzip, zstd";
inline constexpr const char* kDefaultCacheControl = "no-cache";
inline constexpr const char* kDefaultConnection = "keep-alive";
// The place the client reports itself as running. A server that sees requests
// without it can tell an emulator from the real client at a glance.
inline constexpr const char* kDefaultRobloxId = "134700415682898";

// The executor request form. A SHORT block, not a variation on the client's:
//
//     Host: <host[:port]>
//     Accept: */*
//     Roblox-Game-Id: <guid>
//     Roblox-Session-Id: {"GameId":"<the same guid>"}
//     User-Agent: Roblox/WinInet
//
// and nothing else. No Accept-Encoding, no Cache-Control, no Roblox-Id, no
// traceparent, no Connection -- an earlier revision sent all of those and it
// was the wrong shape.
//
// The two Roblox-* headers carry the SAME guid: the session id is a JSON object
// whose only field is the game id, so they are built from ONE source and cannot
// drift apart.
//
// *** THE GUID IS RANDOMISED PER RUN, NOT PER REQUEST. *** It used to be a
// single hard-coded constant, which meant every run of every install sent the
// same game id -- a one-header fingerprint, and a value that could be blocked
// once and stay blocked. A real client's game id is stable for the life of a
// session and changes between sessions, so per-run is the behaviour to match:
// every request in one run agrees, and two runs differ. Per-REQUEST would be
// wrong in the other direction, because a session whose game id changed
// mid-session would look like nothing a client does.
//
// Generated once, lazily, on first use. Same shape as the constant it replaces:
// lowercase 8-4-4-4-12 hex, RFC 4122 version 4 and variant 10xx, so it is
// indistinguishable from the value that was there before.
[[nodiscard]] const std::string& executorGameId();
inline constexpr const char* kExecutorUserAgent = "Roblox/WinInet";

// Roblox-Session-Id, built from the game id so the two always agree.
[[nodiscard]] std::string executorSessionId();

// NOT SENT by the current executor form. Kept because they were captured from a
// real install and are hard to recover, and because a future form may want
// them: both identify an INSTALL and are stable across requests, which is the
// opposite of traceparent.
inline constexpr const char* kExecutorUserIdentifier = "4234236887807984321";
inline constexpr const char* kExecutorFingerprint =
    "b4543a294a82e6bc5bcf4bb6daffbf849c51a6fdee1706b1709321e9d93d64ce";

// Which shape requests take. Player/Studio client by default.
enum class RequestForm
{
    Roblox,
    Executor,
};
void setRequestForm(RequestForm form);
[[nodiscard]] RequestForm requestForm();

// The agent actually sent, which depends on the form: the executor announces
// itself, the client announces Roblox. One accessor so the wire and the
// --online warning can never disagree about it.
[[nodiscard]] std::string outgoingUserAgent();

// A fresh W3C trace context, one per request, in the form the client sends:
// `00-<32 hex trace id>-<16 hex span id>-00`.
[[nodiscard]] std::string newTraceparent();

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
