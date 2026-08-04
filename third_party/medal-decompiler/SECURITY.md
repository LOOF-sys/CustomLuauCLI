# Security Notes

## Processing untrusted bytecode

The parser is designed for hostile or malformed input and applies bounds checks before reads. Nevertheless, bytecode parsing and decompilation can consume substantial CPU and memory when limits are configured too generously.

For untrusted input:

- keep `Limits` near the smallest values suitable for the workload;
- use `strict = true` when warnings should invalidate a result;
- isolate bulk processing in a lower-privilege process when practical;
- do not execute the reconstructed source merely because parsing succeeded;
- retain the original bytecode and disassembly when investigating a suspicious result.

Default library limits are intentionally finite, but they are broad enough for large real-world modules. A public service should normally use lower limits.

## Local server

`medal-server` is a small HTTP/1.1 service, not an internet-facing application framework.

Safe defaults and controls:

- binds to `127.0.0.1` by default;
- limits headers to 64 KiB;
- limits the request body to 16 MiB by default;
- uses a bounded pending queue and fixed worker count;
- applies socket read/write timeouts;
- validates `Content-Length` and Base64 structure;
- can require `Authorization: Bearer <token>`.

The server does not implement TLS. Do not bind it to an untrusted interface unless a maintained reverse proxy supplies TLS, authentication, request-rate limiting, logging, and its own request-size/time limits.

Pass tokens through process-management secrets where possible. Command-line tokens can be visible to local process-inspection tools on some operating systems.

## Output safety

The generated text is untrusted program source. The decompiler does not sandbox it, prove equivalence, or remove malicious behavior. Never automatically execute, load, or publish reconstructed output without review.

## Reporting defects

When reporting a parser or server defect, include:

- the exact build configuration and compiler;
- the diagnostic code and message;
- whether strict mode was enabled;
- a minimized byte sequence when it is safe to share;
- sanitizer output for memory-safety failures.

Remove secrets, private scripts, and proprietary bytecode before sharing a sample.
