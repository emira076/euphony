#!/usr/bin/env python3
"""
Maple-style Google / YouTube Music Sign-In Window helper for Euphony.
Launches a clean Microsoft Edge / Chrome app-mode sign-in window on a dedicated
profile directory and captures live-verified YouTube Music session cookies via
local CDP once the user actually lands on music.youtube.com and is signed in.
Uses Python standard library only.
"""

import base64
import hashlib
import json
import os
import socket
import struct
import subprocess
import sys
import time
import urllib.parse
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
            ws_send_text(sock, "")
            continue
        if opcode == 0x1:
            return data.decode("utf-8", errors="replace")


def cdp_command(port, ws_path, method, params=None):
    sock = ws_connect("127.0.0.1", port, ws_path)
    try:
        payload = {"id": 1, "method": method}
        if params:
            payload["params"] = params
        ws_send_text(sock, json.dumps(payload))
        for _ in range(12):
            raw = ws_recv_text(sock)
            msg = json.loads(raw)
            if msg.get("id") == 1:
                return msg.get("result", {})
    finally:
        sock.close()
    return {}


def cdp_get_cookies(port):
    url = f"http://127.0.0.1:{port}/json"
    with urllib.request.urlopen(url, timeout=2.0) as resp:
        targets = json.loads(resp.read().decode("utf-8"))
    page = None
    on_ytm = False
    for t in targets:
        if t.get("type") == "page":
            u = t.get("url", "")
            host = urllib.parse.urlparse(u).netloc.lower()
            # Strict host match so accounts.google.com/?continue=https://music.youtube.com/ NEVER false-triggers!
            if host == "music.youtube.com":
                on_ytm = True
                page = t
                break
            if page is None:
                page = t
    if not page or "webSocketDebuggerUrl" not in page:
        return on_ytm, None, []

    ws_url = page["webSocketDebuggerUrl"]
    path = ws_url.split(f":{port}", 1)[1]
    res = cdp_command(port, path, "Network.getAllCookies")
    return on_ytm, path, res.get("cookies", [])


def extract_yt_cookie_header(cookies):
    now = time.time()
    yt = {}
    # First pass: .youtube.com cookies; second pass: music.youtube.com overrides
    for exact in (False, True):
        for c in cookies:
            dom = c.get("domain", "").lower()
            if exact:
                if dom != "music.youtube.com":
                    continue
            else:
                if dom not in (".youtube.com", "youtube.com"):
                    continue
            exp = c.get("expires", -1)
            if exp and exp > 0 and exp < now:
                continue
            val = c.get("value", "")
            if val:
                yt[c["name"]] = val
    return yt, "; ".join(f"{k}={v}" for k, v in yt.items())


def verify_cookies_live(yt_dict, cookie_header):
    sap = yt_dict.get("SAPISID") or yt_dict.get("__Secure-3PAPISID") or ""
    if not sap:
        return False
    ts = int(time.time())
    h = hashlib.sha1(f"{ts} {sap} https://music.youtube.com".encode("utf-8")).hexdigest()
    body = json.dumps({
        "context": {
            "client": {
                "clientName": "WEB_REMIX",
                "clientVersion": "1.20250115.01.00",
                "hl": "en",
                "gl": "US",
            }
        }
    }).encode("utf-8")
    req = urllib.request.Request(
        "https://music.youtube.com/youtubei/v1/account/account_menu?prettyPrint=false",
        data=body,
        headers={
            "Content-Type": "application/json",
            "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
            "Origin": "https://music.youtube.com",
            "Referer": "https://music.youtube.com/",
            "X-Origin": "https://music.youtube.com",
            "X-Goog-AuthUser": "0",
            "Cookie": cookie_header,
            "Authorization": f"SAPISIDHASH {ts}_{h}",
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=6.0) as r:
            raw = r.read().decode("utf-8", errors="replace")
            return "activeAccountHeaderRenderer" in raw
    except Exception:
        return False


def main():
    silent = False
    out_path = None
    pos_args = []
    i = 1
    while i < len(sys.argv):
        a = sys.argv[i]
        if a == "--silent":
            silent = True
        elif a == "--out" and i + 1 < len(sys.argv):
            out_path = sys.argv[i + 1]
            i += 1
        else:
            pos_args.append(a)
        i += 1

    profile_dir = pos_args[0] if pos_args else os.path.expandvars(r"%LOCALAPPDATA%\InnerTuneBlood\auth_profile")
    os.makedirs(profile_dir, exist_ok=True)
    browser = find_browser()
    if not browser:
        print("ERROR: Microsoft Edge or Chrome not found", file=sys.stderr)
        sys.exit(2)

    port = find_free_port()
    if silent:
        # Invisible background refresh using the persisted Edge/Chrome profile (renews Google DBSC PSIDTS/PSIDRTS!)
        args = [
            browser,
            "--headless=new",
            f"--user-data-dir={profile_dir}",
            f"--remote-debugging-port={port}",
            "--remote-allow-origins=*",
            "--no-first-run",
            "--no-default-browser-check",
            "--disable-gpu",
            "https://music.youtube.com/",
        ]
    else:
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

    popen_kw = {"stdout": subprocess.DEVNULL, "stderr": subprocess.DEVNULL}
    if silent and os.name == "nt":
        popen_kw["creationflags"] = 0x08000000  # CREATE_NO_WINDOW
    proc = subprocess.Popen(args, **popen_kw)

    deadline = time.time() + (16.0 if silent else 240.0)
    cookie_header = ""
    last_ws_path = None
    try:
        while time.time() < deadline:
            if proc.poll() is not None:
                break
            try:
                on_ytm, ws_path, cookies = cdp_get_cookies(port)
                if ws_path:
                    last_ws_path = ws_path
                if on_ytm and cookies:
                    yt_dict, candidate = extract_yt_cookie_header(cookies)
                    has_sap = ("SAPISID" in yt_dict) or ("__Secure-3PAPISID" in yt_dict)
                    has_sid = ("SID" in yt_dict) or ("__Secure-3PSID" in yt_dict) or ("__Secure-1PSID" in yt_dict)
                    if has_sap and has_sid:
                        if not silent:
                            # Give YouTube Music 1.5s to finish setting rotated PSIDTS / SIDCC cookies, then verify live!
                            time.sleep(1.5)
                            _, ws_path2, cookies2 = cdp_get_cookies(port)
                            if ws_path2:
                                last_ws_path = ws_path2
                            if cookies2:
                                yt_dict, candidate = extract_yt_cookie_header(cookies2)
                        if verify_cookies_live(yt_dict, candidate):
                            cookie_header = candidate
                            break
            except Exception:
                pass
            time.sleep(0.45 if silent else 0.8)
    finally:
        # Close Edge gracefully via CDP so refreshed profile & DBSC cookies flush cleanly to disk!
        if last_ws_path:
            try:
                cdp_command(port, last_ws_path, "Browser.close")
                proc.wait(timeout=3)
            except Exception:
                pass
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=3)
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass

    if cookie_header:
        if out_path:
            with open(out_path, "w", encoding="utf-8") as f:
                f.write(cookie_header)
        else:
            sys.stdout.write(cookie_header)
            sys.stdout.flush()
        sys.exit(0)
    sys.exit(1)


if __name__ == "__main__":
    main()
