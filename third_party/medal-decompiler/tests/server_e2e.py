#!/usr/bin/env python3
"""Black-box smoke test for medal-server using only the Python standard library."""

from __future__ import annotations

import argparse
import base64
import http.client
import socket
import struct
import subprocess
import time
from pathlib import Path
from typing import Dict, Optional, Tuple


def make_lua51_chunk() -> bytes:
    data = bytearray(b"\x1bLua")
    data += bytes([0x51, 0, 1, 4, 4, 4, 8, 0])
    data += struct.pack("<I", 0)  # source string
    data += struct.pack("<I", 0) * 2  # line range
    data += bytes([0, 0, 0, 1])  # upvalues, parameters, vararg, stack
    data += struct.pack("<I", 2)
    data += struct.pack("<I", 1)  # LOADK R0 K0
    data += struct.pack("<I", 30 | (2 << 23))  # RETURN R0, one result
    data += struct.pack("<I", 1)
    data += bytes([3]) + struct.pack("<d", 42.0)
    data += struct.pack("<I", 0) * 4  # children, lines, locals, upvalue names
    return bytes(data)


def request(
    port: int,
    method: str,
    path: str,
    body: Optional[bytes] = None,
    headers: Optional[Dict[str, str]] = None,
) -> Tuple[int, bytes]:
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        connection.request(method, path, body=body, headers=headers or {})
        response = connection.getresponse()
        return response.status, response.read()
    finally:
        connection.close()


def wait_until_ready(port: int) -> None:
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        try:
            status, body = request(port, "GET", "/health")
            if status == 200 and body == b"ok\n":
                return
        except OSError:
            pass
        time.sleep(0.05)
    raise RuntimeError("medal-server did not become ready")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("server", type=Path)
    args = parser.parse_args()

    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = int(probe.getsockname()[1])

    process = subprocess.Popen(
        [
            str(args.server),
            "--port", str(port),
            "--workers", "2",
            "--max-body-mib", "1",
            "--timeout-seconds", "2",
            "--token", "test-token",
            "--format", "lua51",
            "--base64",
        ],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )

    try:
        wait_until_ready(port)

        status, _ = request(port, "POST", "/decompile", base64.b64encode(make_lua51_chunk()))
        assert status == 401, f"expected 401 without token, received {status}"

        status, body = request(
            port,
            "POST",
            "/decompile",
            b"ZE==",  # non-canonical Base64 padding bits
            {"Authorization": "Bearer test-token"},
        )
        assert status == 400, f"expected 400 for malformed Base64, received {status}: {body!r}"
        assert b"invalid Base64" in body

        status, body = request(
            port,
            "POST",
            "/decompile",
            base64.b64encode(make_lua51_chunk()),
            {"Authorization": "Bearer test-token"},
        )
        assert status == 200, f"expected 200 for valid bytecode, received {status}: {body!r}"
        assert b"v0 = 42" in body

        with socket.create_connection(("127.0.0.1", port), timeout=2) as raw:
            raw.sendall(
                b"POST /decompile HTTP/1.1\r\n"
                b"Host: localhost\r\n"
                b"Authorization: Bearer test-token\r\n"
                b"Content-Length: 1048577\r\n"
                b"Connection: close\r\n\r\n"
            )
            response = raw.recv(4096)
            status_line = response.split(b"\r\n", 1)[0]
            assert b" 413 " in status_line, f"expected 413 for oversized body: {status_line!r}"
    finally:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=3)

    print("PASS: medal-server black-box checks")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
