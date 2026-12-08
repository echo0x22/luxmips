#!/usr/bin/env python3
"""Send one MP4 with a pinned public Classic AirPlay client. No local playback."""
import argparse
import contextlib
import getpass
import hashlib
import http.server
import importlib.util
import os
import plistlib
import secrets
import shutil
import socket
import sys
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

REF = "e2e024fa135459565210914f8a8d567bfe966ca7"
DIGEST = "a05c00b066c18ebb19b80452b8649272a6d7faef6a7b30cdd5d77604cda56371"
SOURCE = f"https://raw.githubusercontent.com/djaysan/airplay-drop/{REF}/airplay-play.py"
DEFAULT_CACHE = Path(__file__).resolve().parents[1] / "build" / "sender" / "airplay-play.py"


def client(path):
    if not path.is_file():
        path.parent.mkdir(parents=True, exist_ok=True)
        with urllib.request.urlopen(SOURCE, timeout=15) as stream:
            data = stream.read(256 * 1024)
        if hashlib.sha256(data).hexdigest() != DIGEST:
            raise ValueError("unexpected upstream client hash")
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
            tmp.write(data)
        os.replace(tmp.name, path)
    if hashlib.sha256(path.read_bytes()).hexdigest() != DIGEST:
        raise ValueError("unexpected cached client hash")
    spec = importlib.util.spec_from_file_location("airplay_drop", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


@contextlib.contextmanager
def serve_clip(clip, bind, peer):
    route = "/" + secrets.token_hex(16) + ".mp4"
    fetched = threading.Event()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            if self.path != route or self.client_address[0] != peer:
                self.send_error(403)
                return
            fetched.set()
            with clip.open("rb") as f:
                self.send_response(200)
                self.send_header("Content-Length", str(os.fstat(f.fileno()).st_size))
                self.send_header("Content-Type", "video/mp4")
                self.end_headers()
                shutil.copyfileobj(f, self.wfile)

    with http.server.ThreadingHTTPServer((bind, 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            yield f"http://{bind}:{server.server_port}{route}", fetched
        finally:
            server.shutdown()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("receiver", help="projector IPv4 or hostname")
    ap.add_argument("clip", type=Path)
    ap.add_argument("--port", type=int, default=7000)
    ap.add_argument("--client", type=Path, default=DEFAULT_CACHE)
    ap.add_argument("--pin-stdin", action="store_true")
    args = ap.parse_args()
    if not args.clip.is_file():
        ap.error("MP4 file missing")
    mod = client(args.client)
    host = socket.gethostbyname(args.receiver)
    req = mod.airplay_request
    req.password = input().strip() if args.pin_stdin else getpass.getpass("Password on projection: ")
    with serve_clip(args.clip, mod.my_lan_ip(host), host) as (url, fetched):
        mod.play(host, args.port, url)
        print("Waiting for local confirmation. Press OK on the projected request.", flush=True)
        try:
            ready = False
            last = -1
            deadline = time.monotonic() + 220
            while time.monotonic() < deadline:
                status, body, _ = req(host, args.port, "GET", "/playback-info")
                if status != 200:
                    raise RuntimeError(f"playback-info HTTP {status}")
                info = plistlib.loads(body.encode())
                if info.get("readyToPlay"):
                    ready = True
                    p = int(info["position"])
                    deadline = time.monotonic() + 10
                    if p != last:
                        print(f'{info["position"]:.2f} / {info["duration"]:.2f} s', flush=True)
                        last = p
                elif ready:
                    print("Receiver returned to idle.")
                    return
                elif not fetched.is_set() and time.monotonic() > deadline - 180:
                    raise RuntimeError("file was not requested during local confirmation window")
                time.sleep(0.15)
            raise RuntimeError("receiver did not report a decoded presentation")
        finally:
            req(host, args.port, "POST", "/stop")


if __name__ == "__main__":
    main()
