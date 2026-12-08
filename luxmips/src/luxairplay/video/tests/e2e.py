#!/usr/bin/env python3
"""Loopback-only interoperability and consent checks. Uses simulated decoder/plane."""
import argparse
import contextlib
import http.client
import os
import plistlib
import queue
import re
import socket
import hashlib
import subprocess
import tempfile
import threading
import time
from pathlib import Path

from sender import client, DEFAULT_CACHE, serve_clip

HOST = "127.0.0.2"
SENDER = "127.0.0.1"


def wait_for(fn, timeout=6):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        val = fn()
        if val:
            return val
        time.sleep(0.04)
    raise AssertionError("timed out waiting for " + repr(fn))


def test(binary, clip, mod, work):
    with socket.socket() as sock:
        sock.bind((HOST, 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, QEMU_CPU="74Kf", LXRX_NULL_AUDIO="1", LUXPLAY_NULL_AUDIO="1", GOMAXPROCS="2",
               AIRVIDEO_TEST_ANNEXB=str(work / "queue.h264"))
    with tempfile.TemporaryDirectory(dir=work) as spool, open(work / "receiver.log", "w+") as log:
        proc = subprocess.Popen([binary, "-listen", f"{HOST}:{port}", "-deviceid", "02:00:00:11:22:33",
                                 "-spool", spool], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=log, env=env, text=True, bufsize=1)
        lines = queue.Queue()

        def pump():
            for line in proc.stdout:
                lines.put(line.strip())
            lines.put("<EOF>")

        threading.Thread(target=pump, daemon=True).start()
        def send(line):
            proc.stdin.write(line + "\n")
            proc.stdin.flush()

        def expect(kind):
            line = lines.get(timeout=10)
            if line.split()[0] != kind:
                log.flush()
                print((work / "receiver.log").read_text())
                raise AssertionError((kind, line))
            return line.split()

        def req(method, route, body=None):
            return mod.airplay_request(HOST, port, method, route, body)

        def info():
            code, body, _ = req("GET", "/playback-info")
            assert code == 200, code
            return plistlib.loads(body.encode())

        # Golden binary-plist sender frame (same schema as the published iPhone
        # capture) using the independent client's Digest challenge response.
        def binary_play(url, start):
            sid = mod.airplay_request.session
            data = plistlib.dumps({"Content-Location": url, "Start-Position": start},
                                  fmt=plistlib.FMT_BINARY)
            headers = {"Content-Type": "application/x-apple-binary-plist", "X-Apple-Session-ID": sid}
            with contextlib.closing(http.client.HTTPConnection(HOST, port, timeout=3)) as c:
                c.request("POST", "/play", data, headers)
                res = c.getresponse()
                assert res.status == 401
                ch = res.getheader("WWW-Authenticate")
                res.read()
                headers["Authorization"] = mod._digest_header("POST", "/play", ch, "852641")
                c.request("POST", "/play", data, headers)
                res = c.getresponse()
                res.read()
                assert res.status == 200, res.status

        @contextlib.contextmanager
        def reverse_events():
            con = http.client.HTTPConnection(HOST, port, timeout=6)
            headers = {"Connection": "Upgrade", "Upgrade": "PTTH/1.0",
                       "X-Apple-Session-ID": mod.airplay_request.session}
            con.request("POST", "/reverse", headers=headers)
            challenge = con.getresponse()
            assert challenge.status == 401
            nonce = challenge.getheader("WWW-Authenticate")
            challenge.read()
            headers["Authorization"] = mod._digest_header("POST", "/reverse", nonce, "852641")
            con.request("POST", "/reverse", headers=headers)
            sock = con.sock
            with sock.makefile("rb") as reader:
                def headers_until_blank():
                    result = {}
                    while (line := reader.readline(8192)) != b"\r\n":
                        assert line
                        key, value = line.decode().split(":", 1)
                        result[key.lower()] = value.strip()
                    return result
                assert b" 101 " in reader.readline()
                headers_until_blank()

                def next_event(expected):
                    assert reader.readline() == b"POST /event HTTP/1.1\r\n"
                    h = headers_until_blank()
                    assert h["x-apple-session-id"] == mod.airplay_request.session
                    event = plistlib.loads(reader.read(int(h["content-length"])))
                    assert event["state"] == expected, (event, expected)
                    sock.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n")
                try:
                    yield next_event
                finally:
                    con.close()

        try:
            send("PIN 852641")
            expect("READY")
            assert plistlib.loads(req("GET", "/server-info")[1].encode())["features"] == 1
            assert req("POST", "/fp-setup")[0] == 404
            assert req("POST", "/reverse")[0] == 401
            with serve_clip(clip, SENDER, HOST) as (url, fetched):
                mod.airplay_request.password = "000000"
                assert req("POST", "/play", "Content-Location: " + url)[0] == 401
                mod.airplay_request.password = "852641"
                for bad in ["file:///etc/hosts", "http://127.0.0.3:7000/x", "http://127.0.0.1:80/x",
                            "http://localhost:9009/x", "http://user@127.0.0.1:9009/x"]:
                    code, _, headers = req("POST", "/play", "Content-Location: " + bad)
                    assert code == 403, (bad, code, list(headers))
                assert not fetched.is_set()
                mod.play(HOST, port, url)
                _, ticket, peer = expect("REQUEST")
                assert peer == SENDER
                send("DENY " + ticket)
                expect("IDLE")
                assert not fetched.is_set()
                # Real AirPlay Drop public play() and Digest implementation.
                mod.play(HOST, port, url)
                _, ticket, peer = expect("REQUEST")
                send("ALLOW invalid")
                assert not fetched.wait(.15)
                send("ALLOW " + ticket)
                assert fetched.wait(4)
                wait_for(lambda: info().get("readyToPlay"))
                assert info()["duration"] == 4.0
                expect("IDLE")
                assert not info()["readyToPlay"]

                def pixels(path):
                    out = subprocess.check_output(["ffmpeg", "-nostdin", "-v", "error", "-i", path,
                                                   "-map", "0:v:0", "-an", "-f", "framemd5", "-"])
                    return [line.rsplit(b",", 1)[1].strip() for line in out.splitlines() if not line.startswith(b"#")]
                golden = (work / "queue.h264").replace(work / "golden.h264")
                reference = pixels(clip)
                assert len(reference) == 100 and pixels(golden) == reference
                print("PASS 100/100 FFmpeg-decoded frame hashes match, ordered digest",
                      hashlib.sha256(b"".join(reference)).hexdigest())
                print("PASS upstream AirPlay Drop, auth, peer restriction, consent, complete 4 s silent clip")
                with reverse_events() as event:
                    binary_play(url, .25)
                    event("loading")
                    _, ticket, _ = expect("REQUEST")
                    send("ALLOW " + ticket)
                    wait_for(lambda: info().get("readyToPlay"))
                    event("playing")
                    assert .8 <= info()["position"] < 2.0
                    assert req("POST", "/rate?value=0")[0] == 200
                    wait_for(lambda: info().get("rate") == 0)
                    event("paused")
                    assert req("POST", "/scrub?position=2.25")[0] == 200
                    wait_for(lambda: info().get("position") == 2.25)
                    assert req("POST", "/rate?value=1")[0] == 200
                    wait_for(lambda: info().get("rate") == 1 and info().get("position", 0) > 2.25)
                    event("playing")
                    assert req("POST", "/stop")[0] == 200
                    event("stopped")
                    expect("IDLE")
                    print("PASS binary plist, start position, pause, absolute seek, resume, stop and PTTH reverse events")
                mod.play(HOST, port, url)
                _, ticket, _ = expect("REQUEST")
                send("ALLOW " + ticket)
                wait_for(lambda: info().get("readyToPlay"))
            proc.stdin.close()
            assert proc.wait(timeout=4) == 0
            assert not list(Path(spool).iterdir())
            log.flush()
            text = (work / "receiver.log").read_text()
            # lxrx drops a late picture if host scheduling misses a display
            # deadline. The independent decode above checks every frame; here
            # check conservation, progression to the end and zero decode errors.
            stats = re.search(r'(\d+) frames shown, (\d+) dropped; 100 submitted, 0 decode errors; '
                              r'audio 0 packets, .*?final PTS (\d+) ms', text)
            assert stats, text
            shown, late, last_pts = map(int, stats.groups())
            assert shown > 0 and shown + late == 100 and 3900 <= last_pts <= 4100, text
            print(f"PASS simulation presented {shown}/100, {late} late, final PTS {last_pts} ms; EOF cleanup")
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=4)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("binary", type=Path)
    ap.add_argument("clip", type=Path)
    ap.add_argument("work", type=Path)
    ap.add_argument("--client", type=Path, default=DEFAULT_CACHE)
    a = ap.parse_args()
    a.work.mkdir(parents=True, exist_ok=True)
    test(a.binary.resolve(), a.clip.resolve(), client(a.client), a.work.resolve())
