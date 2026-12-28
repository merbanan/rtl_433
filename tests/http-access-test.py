#!/usr/bin/env python3
"""Check the access options of the HTTP server: read_only, user_token, and admin_token.

Usage: http-access-test.py <path-to-rtl_433-binary>
"""
import socket
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

KEY = "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n"
FAILED = []


def request(port, path, token=None, extra="", body=None):
    """Return the status code and the first data of the response."""
    head = "GET" if body is None else "POST"
    head += f" {path} HTTP/1.1\r\nHost: localhost\r\n{extra}"
    if token:
        head += f"Authorization: Bearer {token}\r\n"
    if body is not None:
        head += f"Content-Length: {len(body)}\r\n"
    with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
        s.sendall((head + "\r\n" + (body or "")).encode())
        data = b""
        try:
            while True:
                part = s.recv(65536)
                if not part:
                    break
                data += part
                s.settimeout(0.3)  # streams stay open, only wait long for the first data
        except socket.timeout:
            pass
    return int(data.split(b" ")[1]) if data else 0, data


def rejected_frames(port):
    """Return the response to a WebSocket handshake without a token that already has commands behind it."""
    cmd = b'{"cmd":"get_meta"}'
    frame = bytes([0x81, 0x80 | len(cmd), 0, 0, 0, 0]) + cmd  # masked with 0
    head = f"GET /ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n{KEY}\r\n"
    with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
        # more than one read of the server, the next read is after the 401
        s.sendall(head.encode() + frame * 200)
        data = b""
        try:
            while True:
                part = s.recv(65536)
                if not part:
                    break
                data += part
        except ConnectionResetError:
            pass
    return data


def access(port, token=None):
    """Try all ways to read and to change, return the results."""
    status, _ = request(port, "/cmd?cmd=get_gain", token)
    status_ws, _ = request(port, "/ws", token, "Upgrade: websocket\r\nConnection: Upgrade\r\n" + KEY)
    read = [status == 200, status_ws == 101]
    read += [request(port, path, token)[0] == 200 for path in ("/stream", "/events", "/metrics")]

    change = []
    for body, path in ((None, "/cmd?cmd=hop_interval&val=%d"),
                       ("cmd=hop_interval&val=%d", "/cmd"),
                       ('{"jsonrpc":"2.0","id":1,"method":"hop_interval","params":[%d]}', "/jsonrpc")):
        value = 100 + len(change)
        _, data = request(port, path % value if body is None else path, token, "", body and body % value)
        change.append(b"Ok" in data)
    return read, change


def check(name, result, read, change):
    ok = result == ([read] * 5, [change] * 3)
    print(f"{'OK' if ok else 'FAIL'}: {name} {'' if ok else result}")
    if not ok:
        FAILED.append(name)


def free_ports(count):
    """Return different free ports, all are in use until the last one is found."""
    sockets = [socket.create_server(("127.0.0.1", 0)) for _ in range(count)]
    ports = [s.getsockname()[1] for s in sockets]
    for s in sockets:
        s.close()
    return ports


def run(binary, port, options, checks):
    server = subprocess.Popen([binary, "-c", "0", "-D", "manual", "-F", f"http://127.0.0.1:{port}{options}"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(50):
            try:
                request(port, "/")
                break
            except OSError:
                time.sleep(0.1)
        for token, read, change in checks:
            check(f"options '{options}' token '{token}'", access(port, token), read, change)
        if "user_token" in options:
            status = [request(port, f"/cmd?cmd=get_gain&token={t}")[0] for t in ("user", "wrong")]
            check(f"options '{options}' token parameter", ([status == [200, 401]] * 5, [True] * 3), True, True)
            data = rejected_frames(port)
            check(f"options '{options}' rejected WebSocket",
                  ([data.startswith(b"HTTP/1.1 401 ") and data.endswith(b"\r\n\r\n")] * 5, [True] * 3), True, True)
    finally:
        server.terminate()
        server.wait(timeout=10)


def main():
    binary = sys.argv[1]
    tests = [
        ("", [(None, True, True), ("any", True, True)]),
        (",read_only", [(None, True, False)]),
        (",admin_token=admin", [(None, True, False), ("wrong", True, False), ("admin", True, True)]),
        (",user_token=user", [(None, False, False), ("use", False, False), ("user2", False, False), ("user", True, False)]),
        (",user_token=user,admin_token=admin", [(None, False, False), ("user", True, False), ("admin", True, True)]),
    ]
    with ThreadPoolExecutor(len(tests)) as pool:
        for result in [pool.submit(run, binary, port, *test) for port, test in zip(free_ports(len(tests)), tests)]:
            result.result()

    # never start with less protection than expected
    for options in (",readonly", ",user_token", ",admin_token="):
        try:
            code = subprocess.run([binary, "-c", "0", "-D", "manual", "-F", "http://127.0.0.1:0" + options],
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=5).returncode
        except subprocess.TimeoutExpired:
            code = 0
        print(f"{'OK' if code else 'FAIL'}: options '{options}' are refused")
        if not code:
            FAILED.append(options)
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
