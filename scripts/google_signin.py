#!/usr/bin/env python3
"""
Maple-style Google / YouTube Music Sign-In Window helper for InnerTune-Blood.
Launches a clean Microsoft Edge / Chrome app-mode sign-in window on a dedicated
profile directory and captures YouTube Music session cookies via local CDP once
the user completes sign-in. Uses Python standard library only.
"""

import base64
import hashlib
import json
import os
import random
import socket
import struct
import subprocess
import sys
import time
import urllib.request


def find_browser():
    candidates = [
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
    ]
    for path in candidates:
        if os.path.exists(path):
            return path
    return None


def find_free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def ws_connect(host, port, path):
    sock = socket.create_connection((host, port), timeout=5.0)
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    req = (
        f"GET {path} HTTP/1.1\r\n"
        f"Host: {host}:{port}\r\n"
        f"Upgrade: websocket\r\n"
        f"Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        f"Sec-WebSocket-Version: 13\r\n\r\n"
    )
    sock.sendall(req.encode("ascii"))
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            raise RuntimeError("WebSocket handshake closed")
        buf += chunk
    if b"101" not in buf.split(b"\r\n", 1)[0]:
        raise RuntimeError("WebSocket handshake rejected")
    return sock


def ws_send_text(sock, text):
    payload = text.encode("utf-8")
    mask = os.urandom(4)
    header = bytearray([0x81])
    n = len(payload)
    if n < 126:
        header.append(0x80 | n)
    elif n < 65536:
        header.append(0x80 | 126)
        header.extend(struct.pack("!H", n))
    else:
        header.append(0x80 | 127)
        header.extend(struct.pack("!Q", n))
    header.extend(mask)
    masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    sock.sendall(bytes(header) + masked)


def _recv_exact(sock, n):
    out = bytearray()
    while len(out) < n:
        chunk = sock.recv(n - len(out))
        if not chunk:
            raise RuntimeError("WebSocket EOF")
        out.extend(chunk)
    return bytes(out)


def ws_recv_text(sock):
    while True:
        b1, b2 = _recv_exact(sock, 2)
        opcode = b1 & 0x0F
        masked = (b2 & 0x80) != 0
        length = b2 & 0x7F
        if length == 126:
            length = struct.unpack("!H", _recv_exact(sock, 2))[0]
        elif length == 127:
            length = struct.unpack("!Q", _recv_exact(sock, 8))[0]
        mask_key = _recv_exact(sock, 4) if masked else None
        data = _recv_exact(sock, length)
        if masked:
            data = bytes(b ^ mask_key[i % 4] for i, b in enumerate(data))
        if opcode == 0x8:
            raise RuntimeError("WebSocket closed")
        if opcode == 0x9:
            # Pong
            ws_send_text(sock, "")
            continue
        if opcode == 0x1:
            return data.decode("utf-8", errors="replace")


def cdp_get_cookies(port):
    url = f"http://127.0.0.1:{port}/json"
    with urllib.request.urlopen(url, timeout=2.0) as resp:
        targets = json.loads(resp.read().decode("utf-8"))
    page = None
    on_ytm = False
    for t in targets:
        if t.get("type") == "page":
            u = t.get("url", "")
            if "music.youtube.com" in u:
                on_ytm = True
                page = t
                break
            if page is None:
                page = t
    if not page or "webSocketDebuggerUrl" not in page:
        return on_ytm, []

    ws_url = page["webSocketDebuggerUrl"]
    path = ws_url.split(f":{port}", 1)[1]
    sock = ws_connect("127.0.0.1", port, path)
    try:
        ws_send_text(sock, json.dumps({"id": 1, "method": "Network.getAllCookies"}))
        for _ in range(10):
            raw = ws_recv_text(sock)
            msg = json.loads(raw)
            if msg.get("id") == 1:
                return on_ytm, msg.get("result", {}).get("cookies", [])
    finally:
        sock.close()
    return on_ytm, []


def main():
    profile_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.expandvars(r"%LOCALAPPDATA%\InnerTuneBlood\auth_profile")
    os.makedirs(profile_dir, exist_ok=True)
    browser = find_browser()
    if not browser:
        print("ERROR: Microsoft Edge or Chrome not found", file=sys.stderr)
        sys.exit(2)

    port = find_free_port()
    signin_url = "https://accounts.google.com/ServiceLogin?service=youtube&uilel=3&passive=true&continue=https%3A%2F%2Fmusic.youtube.com%2F"
    args = [
        browser,
        f"--app={signin_url}",
        f"--user-data-dir={profile_dir}",
        f"--remote-debugging-port={port}",
        "--remote-allow-origins=*",
        "--window-size=520,720",
        "--no-first-run",
        "--no-default-browser-check",
    ]
    proc = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    deadline = time.time() + 240.0  # 4 minutes for user + 2FA
    cookie_header = ""
    try:
        while time.time() < deadline:
            if proc.poll() is not None:
                break
            try:
                on_ytm, cookies = cdp_get_cookies(port)
                yt_cookies = {}
                for c in cookies:
                    dom = c.get("domain", "")
                    if "youtube.com" in dom:
                        yt_cookies[c["name"]] = c["value"]
                has_sapisid = ("SAPISID" in yt_cookies) or ("__Secure-3PAPISID" in yt_cookies)
                has_sid = ("SID" in yt_cookies) or ("__Secure-3PSID" in yt_cookies) or ("__Secure-1PSID" in yt_cookies)
                if on_ytm and has_sapisid and has_sid:
                    # Wait briefly for any final YouTube Music session cookies to settle
                    time.sleep(1.2)
                    _, cookies2 = cdp_get_cookies(port)
                    for c in cookies2:
                        dom = c.get("domain", "")
                        if "youtube.com" in dom:
                            yt_cookies[c["name"]] = c["value"]
                    cookie_header = "; ".join(f"{k}={v}" for k, v in yt_cookies.items())
                    break
            except Exception:
                pass
            time.sleep(0.8)
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=3)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass

    if cookie_header:
        sys.stdout.write(cookie_header)
        sys.stdout.flush()
        sys.exit(0)
    sys.exit(1)


if __name__ == "__main__":
    main()
