#!/usr/bin/env python3
"""The phone-browser path on the laptop: a fake ScreenStream 4.5 server (GET /mjpeg, chunked
multipart/x-mixed-replace, exact Host check, POST /pin -> cookie) and the projector page of
luxcastd-sim (POST /code -> code on the "screen" and in /run/luxcast.state -> POST /cast).
Usage: test_screenstream.py build/host/luxcastd-sim"""
import http.server, io, os, shutil, socketserver, subprocess, sys, tempfile, threading, time, urllib.parse, urllib.request
from PIL import Image
from screenstream44 import LegacyScreenStream

HERE = os.path.dirname(os.path.abspath(__file__))
SIM = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "../build/host/luxcastd-sim"))
root = tempfile.mkdtemp(prefix="luxcast-ss-")
os.makedirs(os.path.join(root, "run")); os.makedirs(os.path.join(root, "var/lib"))
open(os.path.join(root, "luxcast.conf"), "w").write("name=sim-projector\npairing=always\n")
SSPORT, SSPIN = 18080, "246810"
frames_sent = [0]
local_gets = []
slow_next_frame = threading.Event()
partial_frame_sent = threading.Event()
resume_sender = threading.Event()

def jpeg(i, w=540, h=1200):                       # a portrait phone screen, width not a multiple of 16
    b = io.BytesIO(); Image.new("RGB", (w, h), ((i * 7) % 256, 80, 160)).save(b, "JPEG", quality=70); return b.getvalue()

class SS(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
        if self.path == "/pin" and self.headers.get("Origin") and urllib.parse.parse_qs(body).get("pin") == [SSPIN]:
            self.send_response(204); self.send_header("Set-Cookie", "screenstream_access=abc123; Path=/; HttpOnly")
            self.send_header("Content-Length", "0"); self.end_headers()
        else:
            self.send_response(403); self.send_header("Content-Length", "0"); self.end_headers()
    def do_GET(self):
        if self.path in ("/mjpeg", "/stream.mjpeg"):
            local_gets.append(self.path)
        if self.headers.get("Host") != f"127.0.0.1:{SSPORT}":
            self.send_response(403); self.send_header("Content-Length", "0"); self.end_headers(); return
        if self.path != "/mjpeg":
            self.send_response(404); self.send_header("Content-Length", "0"); self.end_headers(); return
        if "screenstream_access=abc123" not in (self.headers.get("Cookie") or ""):
            self.send_response(403); self.send_header("Content-Length", "0"); self.end_headers(); return
        self.send_response(200)
        self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=screenstream-jpeg")
        self.send_header("Transfer-Encoding", "chunked"); self.end_headers()
        def chunk(b):                              # odd chunk boundaries on purpose
            for k in range(0, len(b), 1000):
                part = b[k:k + 1000]; self.wfile.write(b"%x\r\n" % len(part) + part + b"\r\n")
        try:
            for i in range(10 ** 6):
                j = jpeg(i)
                if slow_next_frame.is_set():
                    chunk(b"--screenstream-jpeg\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n" % len(j))
                    chunk(j[:len(j) // 3])
                    partial_frame_sent.set()
                    if not resume_sender.wait(6):
                        chunk(j[len(j) // 3:2 * len(j) // 3])
                        resume_sender.wait(8)
                    return
                chunk(b"--screenstream-jpeg\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n" % len(j) + j + b"\r\n")
                frames_sent[0] += 1
                time.sleep(1 / 30)
        except OSError:
            pass

class TS(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads = True
srv = TS(("127.0.0.1", SSPORT), SS); threading.Thread(target=srv.serve_forever, daemon=True).start()

old = TS(("127.0.0.1", 0), LegacyScreenStream)
old.pin, old.picture = SSPIN, jpeg(1)
old.authorized, old.attempts, old.media_requests, old.posts = set(), [], [], []
old.stall, old.stalled, old.released = False, threading.Event(), threading.Event()
old.close_control = threading.Event()
threading.Thread(target=old.serve_forever, daemon=True).start()

def state():
    try: return dict(l.strip().split("=", 1) for l in open(os.path.join(root, "run/luxcast.state")) if "=" in l)
    except OSError: return {}

def post(path, data=None):
    r = urllib.request.urlopen(urllib.request.Request(base_url + path, data=urllib.parse.urlencode(data or {}).encode()), timeout=5)
    return r.status, r.read().decode()

def open_qr():
    url = state()["qr"]
    with urllib.request.urlopen(url, timeout=5) as response:
        return urllib.parse.urlsplit(url).path.rsplit("/", 1)[-1], response.read().decode()

fails = 0
def check(name, ok, extra=""):
    global fails
    print(("ok   " if ok else "FAIL ") + name + (f"  ({extra})" if extra else "")); fails += not ok

d = subprocess.Popen([SIM, "-f", "-c", os.path.join(root, "luxcast.conf")], env=dict(os.environ, LUXCAST_ROOT=root),
                     stderr=open(os.path.join(root, "daemon.log"), "w"))
try:
    deadline = time.monotonic() + 5
    while not (base_url := state().get("web")):
        if d.poll() is not None or time.monotonic() >= deadline:
            raise AssertionError("receiver did not advertise a LAN address; run the test with test/netns.sh")
        time.sleep(.05)
    base_url = base_url.rstrip("/")
    page = urllib.request.urlopen(base_url + "/", timeout=5).read().decode()
    check("page", "Show a code on the projector" in page)
    try:
        post("/cast", {"code": "123456", "addr": f"127.0.0.1:{SSPORT}"})
        check("cast without a code refused", False)
    except urllib.error.HTTPError as e:
        check("cast without a code refused", e.code == 403)
    st, body = post("/code")
    time.sleep(0.3)
    code = state().get("code", "")
    check("code in state file", st == 200 and len(code) == 6, code)
    st, body = post("/cast", {"code": code, "addr": f"http://127.0.0.1:{SSPORT}/", "sspin": SSPIN})
    check("cast accepted", st == 200 and "Casting" in body)
    time.sleep(4)
    s = state()
    check("casting from screenstream", s.get("state") == "casting" and s.get("kind") == "screenstream", f"{s.get('state')} {s.get('kind')}")
    check("frames shown", int(s.get("shown", 0)) > 40, f"shown={s.get('shown')} fps={s.get('fps')} video={s.get('video')} sent={frames_sent[0]}")
    check("portrait size", s.get("video") == "540x1200", s.get("video"))
    try:
        post("/cast", {"code": code, "addr": f"127.0.0.1:{SSPORT}"})
        check("code is single-use", False)
    except urllib.error.HTTPError as e:
        check("code is single-use", e.code == 403)
    st, body = post("/stop")
    time.sleep(1)
    check("stop from the page", "Stopped" in body and state().get("state") == "waiting", state().get("state"))
    before = list(local_gets)
    token, _ = open_qr()
    try:
        post("/cast", {"t": token, "addr": f"127.0.0.1:{SSPORT}", "sspin": "000000"})
        check("4.5 wrong PIN rejected", False)
    except urllib.error.HTTPError as exc:
        check("4.5 wrong PIN rejected without a media request", exc.code == 422 and local_gets == before)
    tok, form = open_qr()
    check("QR link opens the form", 'name=addr' in form and 'action=/cast' in form)
    st, body = post("/cast", {"t": tok, "addr": f"127.0.0.1:{SSPORT}", "sspin": SSPIN})
    time.sleep(2)
    check("cast via QR link", state().get("state") == "casting", state().get("state"))
    slow_next_frame.set()
    assert partial_frame_sent.wait(2), "sender did not begin the partial picture"
    deadline = time.monotonic() + 12
    while state().get("state") != "waiting" and time.monotonic() < deadline:
        time.sleep(.05)
    check("a stalled picture releases the session", state().get("state") == "waiting")
    slow_next_frame.clear()
    resume_sender.set()
    if state().get("state") == "waiting":
        tok, _ = open_qr()
        st, body = post("/cast", {"t": tok, "addr": f"127.0.0.1:{SSPORT}", "sspin": SSPIN})
        check("a fresh QR cast displays a picture after the stall", st == 200 and "Casting" in body)
    post("/stop")
    def cast44(pin, timeout=6):
        tok, _ = open_qr()
        body = urllib.parse.urlencode(dict(t=tok, addr=f"127.0.0.1:{old.server_port}", sspin=pin)).encode()
        try:
            with urllib.request.urlopen(urllib.request.Request(base_url + "/cast", body), timeout=timeout) as reply:
                return reply.status
        except urllib.error.HTTPError as exc:
            return exc.code

    time.sleep(.5)
    check("4.4 wrong PIN returns an error", cast44("000000") >= 400)
    check("4.4 rejected PIN does not request media", len(old.attempts) == 1 and not old.media_requests)
    check("4.4 uses only its PIN challenge", not old.posts)
    check("4.4 authorized stream plays after a previous rejection", cast44(SSPIN) == 200)
    check("4.4 uses a fresh client identity and its authorized URL",
          len(set(old.attempts)) == 2 and old.media_requests == ["/abcdef0123456789.mjpeg"])
    old.close_control.set()
    deadline = time.monotonic() + 3
    while state().get("state") != "waiting" and time.monotonic() < deadline:
        time.sleep(.05)
    check("4.4 closing the control connection releases the screen", state().get("state") == "waiting")
    old.close_control.clear()
    old.stall = True
    result = []
    stalled = threading.Thread(target=lambda: result.append(cast44(SSPIN, 19)), daemon=True)
    stalled.start()
    check("4.4 stalled peer reached authorization", old.stalled.wait(3))
    post("/stop")
    stalled.join(4)
    check("4.4 stop interrupts stalled authorization and closes the socket",
          not stalled.is_alive() and old.released.wait(1.5) and result and result[0] >= 400)
    old.stall = False
    time.sleep(.5)
    check("4.4 fresh pairing after stopped authorization", cast44(SSPIN) == 200)
    post("/stop")
finally:
    resume_sender.set()
    d.terminate(); d.wait(5); srv.shutdown(); old.shutdown()
    print(open(os.path.join(root, "daemon.log")).read()[-1200:])
    shutil.rmtree(root, ignore_errors=True)
print("test_screenstream:", "OK" if not fails else f"{fails} failures")
sys.exit(1 if fails else 0)
