#pragma once

#include "HttpClient.hpp"

namespace http::raw
{
// Sends a request over a socket this transport owns.
//
// It exists for one reason: the header block goes on the wire byte for byte in
// the order given, and WinHTTP will not do that. WinHTTP keeps its own table of
// known headers and serialises those in its own slots -- `Cache-Control` and
// `Connection` are hoisted to the front and `Host` is appended last no matter
// what order they are added in, and no documented option changes it. Matching a
// real client's request means writing the bytes directly.
//
// `attempted` is false when the URL is not one this transport speaks, which
// leaves the caller free to fall back to WinHTTP rather than fail the request.
struct Outcome
{
    bool attempted = false;
    Response response;
};

[[nodiscard]] Outcome perform(const Request& request);
} // namespace http::raw
