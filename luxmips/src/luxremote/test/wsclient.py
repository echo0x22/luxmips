#!/usr/bin/env python3
"""Host test of luxremote (the -DLR_HOST build: input events go to stderr, the framebuffer to a
PPM, the volume stays in memory). Covers pairing, MAC/replay rejection, the rate limit, the
uinput devices' key sets, held-key release, typing, the mouse, volume, apps, uploads (tickets,
names, limits), the photo path, the air mouse's laser dot (owner, the menu's FIFO, over our
photo) and Center, token rotation, and that --qr prints a code that scans.

    python3 test/wsclient.py          (from luxmips/src/luxremote, after `make luxremote-host`)
"""
import hashlib, hmac, json, os, re, shutil, socket, subprocess, sys, tempfile, threading, time, urllib.request
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lrclient import Client, Denied

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORT = 18320
# LuxMenu's languages, and an app name in each of them ("names" of world.app)
LANGS = ["en", "ru", "uk", "de", "ja", "ko", "zh-CN", "zh-TW", "ar", "es", "fr", "it", "pt", "pl", "nl", "da", "nb", "sv",
         "fi", "ro", "tr", "el", "id", "ms", "vi", "th"]
WORLD = {"en": "World", "ru": "Мир", "uk": "Світ", "de": "Welt", "ja": "世界", "ko": "세계", "zh-CN": "世界", "zh-TW": "世界",
         "ar": "العالم", "es": "Mundo", "fr": "Monde", "it": "Mondo", "pt": "Mundo", "pl": "Świat", "nl": "Wereld", "da": "Verden",
         "nb": "Verden", "sv": "Världen", "fi": "Maailma", "ro": "Lume", "tr": "Dünya", "el": "Κόσμος", "id": "Dunia",
         "ms": "Dunia", "vi": "Thế giới", "th": "โลก"}
ok_n = 0


def check(cond, what):
    global ok_n
    if not cond:
        print("FAIL:", what)
        sys.exit(1)
    ok_n += 1
    print("ok  ", what)


class Server:
    def __init__(self, tmp):
        self.tmp = tmp
        self.lines = []
        env = dict(os.environ, LR_SHOT=os.path.join(tmp, "shot.ppm"), ASAN_OPTIONS="detect_leaks=0",
                   LR_FRONT=os.path.join(tmp, "front"), LR_CTL=os.path.join(tmp, "ctl"),
                   LR_SURF_CTL=os.path.join(tmp, "surf.ctl"))
        self.p = subprocess.Popen([os.path.join(HERE, "luxremote-host"), "--daemon", "-v", "-p", str(PORT),
                                   "--token", os.path.join(tmp, "token"), "--url-file", os.path.join(tmp, "url"),
                                   "--pid", os.path.join(tmp, "pid"), "--media", os.path.join(tmp, "media"),
                                   "--apps", os.path.join(tmp, "apps")], stderr=subprocess.PIPE, env=env, text=True)
        threading.Thread(target=self._read, daemon=True).start()
        for _ in range(100):
            if os.path.exists(os.path.join(tmp, "token")) and any("listening" in l for l in self.lines):
                break
            time.sleep(0.05)
        self.token = open(os.path.join(tmp, "token")).read().strip()

    def _read(self):
        for l in self.p.stderr:
            self.lines.append(l.rstrip("\n"))

    def events(self, since):
        return [l for l in self.lines[since:] if l.startswith("uinput ")]

    def mark(self):
        return len(self.lines)

    def wait_for(self, pred, since, t=2.0):
        end = time.time() + t
        while time.time() < end:
            ev = self.events(since)
            if pred(ev):
                return ev
            time.sleep(0.02)
        return self.events(since)

    def stop(self):
        self.p.terminate()
        self.p.wait(5)


def http(path, method="GET", data=None, headers=None):
    r = urllib.request.Request("http://127.0.0.1:%d%s" % (PORT, path), data=data, method=method, headers=headers or {})
    try:
        with urllib.request.urlopen(r, timeout=10) as f:
            return f.status, dict(f.headers), f.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def upgrade(host, more="", src=None):
    """the status line of a WebSocket upgrade request for that Host, with more header lines"""
    s = socket.create_connection(("127.0.0.1", PORT), timeout=5, source_address=src)
    s.sendall(("GET /ws HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
               "Sec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\nSec-WebSocket-Version: 13\r\n%s\r\n" % (host, more)).encode())
    line = s.recv(4096).split(b"\r\n")[0].decode()
    s.close()
    return line


def served(src):
    """does a connection from that local address get an answer?"""
    try:
        s = socket.create_connection(("127.0.0.1", PORT), timeout=5, source_address=(src, 0))
        s.sendall(b"GET /nope HTTP/1.1\r\n\r\n")
        r = s.recv(4096)
        s.close()
        return r.startswith(b"HTTP/1.1 404")
    except OSError:
        return False


def main():
    tmp = tempfile.mkdtemp(prefix="lr-test-")
    os.makedirs(os.path.join(tmp, "apps"))
    open(os.path.join(tmp, "apps", "sleep.app"), "w").write("Name=Sleeper\nName[ru]=Соня\nComment=test\nExec=sleep 30\nCategory=Games\nRemote=yes\n")
    open(os.path.join(tmp, "apps", "gone.app"), "w").write("Name=Gone\nExec=/nonexistent/bin\nCategory=Games\n")
    open(os.path.join(tmp, "apps", "amb.app"), "w").write("Name=Ambient\nExec=@ambient\n")
    open(os.path.join(tmp, "apps", "long.app"), "w").write("Name=Long\nComment[ru]=" + "я" * 100 + "\nExec=sleep 1\n")
    # every language: "names"/"comments" (Arabic as written, logical order), and enough of them that the
    # app list passes 64 KB (a WebSocket frame with a 64-bit length)
    open(os.path.join(tmp, "apps", "world.app"), "w").write("".join(
        "Name%s=%s\nComment%s=%s\n" % ("" if c == "en" else "[%s]" % c, n, "" if c == "en" else "[%s]" % c, n + " · " + c)
        for c, n in WORLD.items()) + "Name[x y]=bad\nName[]=bad\nExec=sleep 1\nCategory=Apps\n")
    for i in range(18):
        open(os.path.join(tmp, "apps", "big%02d.app" % i), "w").write("Exec=sleep 1\n" + "".join(
            "Name%s=Big %d %s\nComment%s=%s\n" % ("" if c == "en" else "[%s]" % c, i, c, "" if c == "en" else "[%s]" % c, "ж" * 70)
            for c in LANGS))
    # the projector's language: luxi18n.h reads LUXMIPS_ROOT/var/lib/luxmips/lang and the luxremote catalogs
    root = os.path.join(tmp, "root")
    os.makedirs(os.path.join(root, "var/lib/luxmips"))
    shutil.copytree(os.path.join(HERE, "lang"), os.path.join(root, "usr/share/luxmips/lang/luxremote"))
    open(os.path.join(root, "var/lib/luxmips/lang"), "w").write("de\n")
    os.environ.pop("LUXMIPS_LANG", None)
    os.environ["LUXMIPS_ROOT"] = root
    srv = Server(tmp)
    try:
        run(srv, tmp)
    finally:
        srv.stop()
        if "-k" not in sys.argv:
            shutil.rmtree(tmp)
    asan = [l for l in srv.lines if "ERROR: AddressSanitizer" in l or "runtime error" in l]
    check(not asan, "no sanitizer reports (%s)" % (asan[:1] or "none"))
    print("\nall %d checks passed" % ok_n)


def run(srv, tmp):
    tok = srv.token
    check(re.fullmatch(r"[A-Za-z0-9_-]{22}", tok) is not None, "token: 22 base64url characters")
    check(oct(os.stat(os.path.join(tmp, "token")).st_mode & 0o777) == "0o600", "token file mode 0600")
    # ---- the projector's language: in "hello" and /whoami, read again when LuxMenu changes it
    check(Client("127.0.0.1", PORT, tok, pair=False).hello.get("lang") == "de", "hello: the projector's language (de)")
    st, h, body = http("/whoami")
    check(json.loads(body).get("lang") == "de", "/whoami: the projector's language too")
    st, h, body = http("/whoami", headers={"Origin": "http://127.0.0.1"})
    check(h.get("Access-Control-Allow-Origin") == "http://127.0.0.1", "/whoami: readable by a page of the same host (the connect page on port 80)")
    st, h, body = http("/whoami", headers={"Origin": "http://evil.example"})
    check("Access-Control-Allow-Origin" not in h, "/whoami: not by another site")
    open(os.path.join(tmp, "root/var/lib/luxmips/lang"), "w").write("xx\n")
    time.sleep(2.2)
    check(Client("127.0.0.1", PORT, tok, pair=False).hello.get("lang") == "en", "a language without a catalog reads as English")
    open(os.path.join(tmp, "root/var/lib/luxmips/lang"), "w").write("zh-CN\n")
    time.sleep(2.2)
    check(Client("127.0.0.1", PORT, tok, pair=False).hello.get("lang") == "zh-CN", "a change in the menu is seen (zh-CN)")
    # ---- static files
    st, h, body = http("/", headers={"Accept-Encoding": "gzip"})
    check(st == 200 and h.get("Content-Encoding") == "gzip" and body[:2] == b"\x1f\x8b", "GET / gzip")
    import gzip
    page = gzip.decompress(body)
    check(b"<title>LuxRemote</title>" in page and not re.search(rb"(src|href)=[\"']?(https?:)?//|url\((https?:)?//|@import", page),
          "page loads nothing from the Internet")
    check(h.get("X-Frame-Options") == "DENY", "page not frameable")
    st, h, body = http("/")
    check(st == 200 and body.startswith(b"<!doctype html>"), "GET / plain without gzip")
    for p in ("/manifest.webmanifest", "/icon-192.png", "/icon-512.png", "/apple-touch-icon.png", "/icon.svg", "/inter.woff2"):
        st, h, body = http(p)
        check(st == 200 and len(body) > 100, "GET %s (%d bytes, %s)" % (p, len(body), h.get("Content-Type")))
    check(http("/nope")[0] == 404 and http("/", method="DELETE")[0] == 405, "404 / 405")
    # the name the page moves to when it was opened by address: no token needed, nothing else told
    st, h, body = http("/whoami")
    check(st == 200 and json.loads(body) == {"mdns": socket.gethostname().split(".")[0] + ".local", "port": PORT, "lang": "zh-CN"},
          "GET /whoami: the mDNS name, the port and the language (%s)" % body)
    # ---- pairing
    c = Client("127.0.0.1", PORT, tok)
    st = c.recv("state")
    check(st["volmax"] == 30 and "np" in st, "paired: state arrives")
    try:
        Client("127.0.0.1", PORT, "A" * 22)
        check(False, "wrong token denied")
    except (Denied, ConnectionError):
        check(True, "wrong token denied")
    # commands with a bad MAC or an old sequence number do nothing
    m = srv.mark()
    c.cmd("k r 103 1", key=b"x" * 32)
    c.seq = 0
    c.cmd("k r 103 1", seq=5)
    c.cmd("k r 103 0", seq=6)
    c.cmd("k r 108 1", seq=6)			# replay of seq 6
    c.cmd("k r 108 0", seq=4)			# older
    ev = srv.wait_for(lambda e: len(e) >= 2, m, 1.0)
    time.sleep(0.3)
    ev = srv.events(m)
    check(ev == ["uinput remote 1 103 1", "uinput remote 1 103 0"], "bad MAC, replayed and old sequence numbers ignored (%s)" % ev)
    # The three input devices accept only their assigned keys.
    m = srv.mark()
    c.cmd("tap r 30")				# KEY_A on the remote: refused
    c.cmd("tap k 352")				# KEY_OK on the keyboard: refused
    c.cmd("tap m 30")				# a letter on the mouse: refused
    c.cmd("tap r 352")
    c.cmd("tap m 273")
    ev = srv.wait_for(lambda e: len(e) >= 4, m)
    check(ev == ["uinput remote 1 352 1", "uinput remote 1 352 0", "uinput mouse 1 273 1", "uinput mouse 1 273 0"], "per-device key sets (%s)" % ev)
    m = srv.mark()
    for code in (227, 141):
        c.cmd("tap r %d" % code)
    ev = srv.wait_for(lambda e: len(e) >= 4, m)
    check(ev == ["uinput remote 1 227 1", "uinput remote 1 227 0",
                 "uinput remote 1 141 1", "uinput remote 1 141 0"], "phone Source and Settings reach evdev")
    # a held key is released when the phone goes quiet, and kept with heartbeats
    m = srv.mark()
    c.cmd("k r 105 1")
    for _ in range(5):
        time.sleep(0.4)
        c.cmd("h")
    held = srv.events(m)
    ev = srv.wait_for(lambda e: len(e) >= 2, m, 3.0)
    check(held == ["uinput remote 1 105 1"] and ev == ["uinput remote 1 105 1", "uinput remote 1 105 0"],
          "held key kept by heartbeats (2 s), released 1.5 s after they stop")
    # disconnect releases what is held
    c2 = Client("127.0.0.1", PORT, tok)
    m = srv.mark()
    c2.cmd("k k 42 1")
    srv.wait_for(lambda e: len(e) >= 1, m)
    c2.s.close()
    ev = srv.wait_for(lambda e: len(e) >= 2, m)
    check(ev == ["uinput kbd 1 42 1", "uinput kbd 1 42 0"], "a dropped connection releases its keys")
    # the game pad: a stick diagonal, a mouse button and OK held when the connection drops
    c2 = Client("127.0.0.1", PORT, tok)
    m = srv.mark()
    for k in ("k k 103 1", "k k 105 1", "k m 272 1", "k r 352 1"):
        c2.cmd(k)
    srv.wait_for(lambda e: len(e) >= 4, m)
    c2.s.close()
    ev = srv.wait_for(lambda e: len(e) >= 8, m)
    check(sorted(ev[4:]) == ["uinput kbd 1 103 0", "uinput kbd 1 105 0", "uinput mouse 1 272 0", "uinput remote 1 352 0"],
          "a dropped connection releases held keys on all three devices (%s)" % ev[4:])
    # the WebSocket is for our own page: a browser's Origin must be the Host it asked; programs send none
    me = "127.0.0.1:%d" % PORT
    check(" 101 " in upgrade(me, "Origin: http://%s\r\n" % me) and
          " 101 " in upgrade("luxmips.local:%d" % PORT, "Origin: http://LuxMIPS.local:%d\r\n" % PORT) and
          " 101 " in upgrade("luxmips.local", "Origin: http://luxmips.local\r\n"), "WebSocket from our own page (by address, by name, port 80)")
    r = [upgrade(me, "Origin: %s\r\n" % o) for o in ("http://evil.example", "http://127.0.0.1:1", "http://%s.evil.example" % me, "null")]
    check(all(" 403 " in x for x in r), "WebSocket from another site's page refused (%s)" % r)
    # one address gets 8 of the 16 connections (this client holds one already); others still get in
    time.sleep(0.2)
    idle = [socket.create_connection(("127.0.0.1", PORT), timeout=5) for _ in range(7)]
    time.sleep(0.3)
    check(not served("127.0.0.1") and served("127.0.0.2"), "the ninth connection from one address is refused, another address is served")
    for s in idle:
        s.close()
    time.sleep(0.3)
    check(served("127.0.0.1"), "and served again when it lets some go")
    # typing
    m = srv.mark()
    c.cmd("t Hi!\nжx")
    ev = srv.wait_for(lambda e: len(e) >= 16, m)
    want = ["uinput kbd 1 42 1", "uinput kbd 1 35 1", "uinput kbd 1 35 0", "uinput kbd 1 42 0",
            "uinput kbd 1 23 1", "uinput kbd 1 23 0",
            "uinput kbd 1 42 1", "uinput kbd 1 2 1", "uinput kbd 1 2 0", "uinput kbd 1 42 0",
            "uinput kbd 1 28 1", "uinput kbd 1 28 0", "uinput kbd 1 45 1", "uinput kbd 1 45 0"]
    check(ev == want, "typing 'Hi!\\nx' as key presses (%d events)" % len(ev))
    check(c.recv("untyped")["text"] == "ж", "a Cyrillic letter is reported, not typed")
    # the page edits in the middle of a line as LEFT, text, RIGHT: the taps keep their place around the queued text
    m = srv.mark()
    c.cmd("tap k 105")
    c.cmd("t \bX")
    c.cmd("tap k 106")
    ev = [e.split()[3] for e in srv.wait_for(lambda e: len(e) >= 12, m) if e.endswith(" 1")]
    check(ev == ["105", "14", "42", "45", "106"], "keyboard taps stay in order with queued text (%s)" % ev)
    # mouse
    m = srv.mark()
    c.cmd("m 12 -7")
    c.cmd("w -1 0")
    ev = srv.wait_for(lambda e: len(e) >= 3, m)
    check(ev == ["uinput mouse 2 0 12", "uinput mouse 2 1 -7", "uinput mouse 2 8 -1"], "mouse motion and wheel")
    # volume (the host build keeps it in memory; starts muted)
    c.cmd("vol 20")
    s = c.recv("state")
    check(s["vol"] == 20 and s["muted"] == 0, "volume set")
    c.cmd("vol +2")
    check(c.recv("state")["vol"] == 22, "volume +2")
    c.cmd("vol mute 1")
    check(c.recv("state")["muted"] == 1, "muted again")
    # apps
    c.cmd("apps")
    apps = c.recv("apps")["apps"]
    names = [a["name"] for a in apps]
    check("Ambient" not in names and "Console" in names and "Sleeper" in names, "apps: @ambient left out, console added (%s)" % names)
    check([a for a in apps if a["name"] == "Gone"][0]["ok"] == 0, "apps: a missing program is marked")
    check([a for a in apps if a["name"] == "Sleeper"][0]["name_ru"] == "Соня", "apps: Name[ru]")
    # (json.loads of the frame's bytes already refused anything that is not UTF-8)
    check([a for a in apps if a["name"] == "Long"][0]["comment_ru"] == "я" * 79, "apps: a long comment is cut between characters")
    w = [a for a in apps if a["name"] == "World"][0]
    check(w["names"] == WORLD and w["name_ru"] == WORLD["ru"], "apps: \"names\" has every language of the file, as written (%d)" % len(w["names"]))
    check(w["comments"] == {c: n + " · " + c for c, n in WORLD.items()}, "apps: \"comments\" too")
    check([a for a in apps if a["name"] == "Long"][0]["names"] == {"en": "Long"} and
          [a for a in apps if a["name"] == "Long"][0]["comments"] == {"ru": "я" * 79}, "apps: only the languages a file has, cut like the old fields")
    con = [a for a in apps if a["name"] == "Console"][0]
    check(con.get("builtin") == 1 and con["names"] == {"en": "Console", "ru": "Консоль"}, "apps: the built-in console is marked and has its pair")
    big = [a for a in apps if a["name"].startswith("Big ")]
    check(len(big) == 18 and all(len(a["names"]) == len(LANGS) and a["comments"]["th"] == "ж" * 70 for a in big),
          "apps: a list of %d apps in %d languages arrives whole (one frame of %d KB)" % (len(apps), len(LANGS), len(json.dumps(apps, ensure_ascii=False).encode()) >> 10))
    # uploads
    data = os.urandom(300000)
    c.cmd("up file %d 0 ../../etc/evil 'name'.mp4" % len(data))
    tk = c.recv(("ticket", "error"))
    check(tk["t"] == "ticket" and tk["name"] == "evil _name_.mp4", "upload name cleaned (%s)" % tk.get("name"))
    st, h, body = http("/upload?k=" + "0" * 32, "POST", data, {"Content-Type": "application/octet-stream"})
    check(st == 403, "upload with a wrong ticket refused")
    st, h, body = http("/upload?k=" + tk["k"], "POST", data[:1000])
    check(st == 400, "upload with another size refused")
    st, h, body = http("/upload?k=" + tk["k"], "POST", data)
    check(st == 200 and b'"ok":1' in body, "upload accepted")
    got = open(os.path.join(tmp, "media", "evil _name_.mp4"), "rb").read()
    check(got == data, "upload stored byte for byte")
    check(c.recv("uploaded")["kind"] == "video", "the phone is told")
    st, h, body = http("/upload?k=" + tk["k"], "POST", data)
    check(st == 403, "a ticket works once")
    c.cmd("up file 10 0 " + "ж" * 70 + ".MOV")
    tk4 = c.recv(("ticket", "error"))
    check(tk4["t"] == "ticket" and tk4["name"] == "ж" * 48 + ".MOV", "a long name is cut before its extension, on a character (%s)" % tk4.get("name"))
    http("/upload?k=" + tk4["k"], "POST", b"0123456789")
    check(os.path.exists(os.path.join(tmp, "media", "ж" * 48 + ".MOV")), "and stored under that name")
    c.cmd("up file 10 0 x.exe")
    check(c.recv(("ticket", "error"))["t"] == "error", "only media files")
    c.cmd("up file %d 0 big.mp4" % (5 << 30))
    check(c.recv(("ticket", "error"))["t"] == "error", "too large refused")
    c.cmd("up file 4 0 again.jpg")
    tk2 = c.recv("ticket")
    c.cmd("up file 4 0 again.jpg")
    tk3 = c.recv("ticket")
    http("/upload?k=" + tk2["k"], "POST", b"abcd")
    http("/upload?k=" + tk3["k"], "POST", b"efgh")
    check(os.path.exists(os.path.join(tmp, "media", "again.jpg")) and os.path.exists(os.path.join(tmp, "media", "again-2.jpg")),
          "a second file of the same name gets -2")
    # photo frame: rows into the framebuffer, bottom-up; the PPM is written when it is closed
    W, H = 1280, 720
    rgb = bytearray(W * H * 3)
    for y in range(H):
        col = (255, 0, 0) if y < 10 else (0, 0, 255) if y >= H - 10 else (12, 200, 90)
        rgb[y * W * 3:(y + 1) * W * 3] = bytes(col) * W
    c.cmd("up frame %d 0 frame" % len(rgb))
    tk = c.recv("ticket")
    st, h, body = http("/upload?k=" + tk["k"], "POST", bytes(rgb))
    check(st == 200, "photo frame accepted")
    check(c.recv("shown") is not None, "photo shown")
    c.cmd("stop")
    time.sleep(0.3)
    ppm = open(os.path.join(tmp, "shot.ppm"), "rb").read()
    px = ppm[ppm.index(b"255\n") + 4:]
    top, mid, bot = px[0:3], px[(360 * W) * 3:(360 * W) * 3 + 3], px[(719 * W) * 3:(719 * W) * 3 + 3]
    check(top == b"\xff\x00\x00" and mid == bytes((12, 200, 90)) and bot == b"\x00\x00\xff", "photo rows land the right way up")
    # the menu: apps launch through its FIFO; what is in front is shown; close and home go to it
    fifo = os.path.join(tmp, "ctl")
    os.mkfifo(fifo)
    got = []
    def reader():                       # held open read-write, like a daemon: no EOF between commands
        fd = os.open(fifo, os.O_RDWR)
        buf = b""
        while True:
            buf += os.read(fd, 256)
            while b"\n" in buf:
                l, buf = buf.split(b"\n", 1)
                got.append(l.decode().strip())
    threading.Thread(target=reader, daemon=True).start()
    time.sleep(0.2)
    c.cmd("launch sleep.app")
    time.sleep(0.3)
    open(os.path.join(tmp, "front"), "w").write("state=app\nname=Sleeper\nid=sleep.app\npid=4242\nsince=1\n")
    c.cmd("close")
    c.cmd("home")
    time.sleep(0.4)
    check(got[:3] == ["launch sleep", "close", "home"], "menu FIFO: launch, close, home (%s)" % got)
    c.pending.clear()
    try:
        while True:
            c._frame(0.3)
    except Exception:
        pass
    c.cmd("state")
    st = c.recv("state")
    check(st["front"] == {"state": "app", "name": "Sleeper", "pid": 4242}, "front shown to the phone (%s)" % st["front"])
    # names longer than their field are cut between characters: the menu's front name (63 bytes) ...
    open(os.path.join(tmp, "front"), "w").write("state=app\nname=%s\nid=x\npid=4242\n" % ("ы" * 40))
    c.cmd("state")
    check(c.recv("state")["front"]["name"] == "ы" * 31, "a long front name is cut between characters")
    # ... and the file of a video that plays (199 bytes of its path; a stand-in process called luxplay)
    fake = os.path.join(tmp, "luxplay")
    shutil.copy(shutil.which("cat"), fake)
    film = os.path.join(tmp, "ж" * 100)
    os.mkfifo(film)
    lp = subprocess.Popen([fake, film])                 # blocks opening the FIFO: argv[1] is the "film"
    try:
        c.pending.clear()
        end, np = time.time() + 5, None
        while time.time() < end and not np:
            np = c.recv("state", 5)["np"]
        check(np and np["file"] == "ж" * ((199 - len(tmp.encode()) - 1) // 2), "a long now-playing name is cut between characters (%s)" % (np and len(np["file"])))
    finally:
        lp.kill(); lp.wait()
    end = time.time() + 5
    while time.time() < end and c.recv("state", 5)["np"]:
        pass
    # a request that trickles in: its head has 10 s from the connection, however slowly the bytes come
    s = socket.create_connection(("127.0.0.1", PORT), timeout=5)
    s.settimeout(1.0)
    t0, closed = time.time(), None
    try:
        s.sendall(b"GET / HTTP/1.1\r\n")
        while time.time() - t0 < 14 and closed is None:
            s.sendall(b"x")
            try:
                if s.recv(100) == b"":
                    closed = time.time() - t0
            except socket.timeout:
                pass
    except OSError:
        closed = time.time() - t0
    s.close()
    check(closed is not None and 9 <= closed <= 12.5, "a slow request loses its slot 10 s after it connected (%s)" % (closed and round(closed, 1)))
    laser(srv, c, tok, tmp, got)
    open_url_tests(c, tmp, got)
    os.unlink(fifo); os.unlink(os.path.join(tmp, "front"))
    c.cmd("close")
    check(c.recv(("error", "info"))["text"].startswith("Nothing"), "no FIFO and nothing open: the phone is told")
    # rate limit: five wrong answers block the address
    for i in range(5):
        try:
            Client("127.0.0.1", PORT, "B" * 22)
        except (Denied, ConnectionError):
            pass
    try:
        Client("127.0.0.1", PORT, tok)
        check(False, "blocked after 5 wrong answers")
    except ConnectionError as e:
        check("429" in str(e), "blocked after 5 wrong answers (%s)" % e)
    # (the block is per address; the paired connection keeps working)
    # rotation from the phone: the new token comes encrypted, the old one stops working
    c.cmd("rotate")
    r = c.recv("rotated")
    pad = hmac.new(c.key, b"rotate", hashlib.sha256).digest()
    new = bytes(a ^ b for a, b in zip(bytes.fromhex(r["enc"]), pad)).decode()
    check(new == open(os.path.join(tmp, "token")).read().strip() and new != tok, "rotated: the phone gets the new token")
    check(open(os.path.join(tmp, "url")).read().strip().endswith("#t=" + new), "the URL file follows")
    # the CLI: --qr prints a code that scans
    out = subprocess.run([os.path.join(HERE, "luxremote-host"), "--qr", "--plain", "-p", str(PORT), "--token", os.path.join(tmp, "token")],
                         capture_output=True, text=True, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0")).stdout
    rows = [l for l in out.split("\n") if l and set(l) <= set("█▀▄ ")]
    from PIL import Image
    im = Image.new("L", (len(rows[0]) + 8, 2 * len(rows) + 8), 255)
    for y, l in enumerate(rows):
        for x, ch in enumerate(l):
            top = ch in "█▀"
            bot = ch in "█▄"
            im.putpixel((x + 4, 2 * y + 4), 255 if top else 0)
            im.putpixel((x + 4, 2 * y + 5), 255 if bot else 0)
    im = im.resize((im.width * 8, im.height * 8), Image.NEAREST)
    im.save(os.path.join(tmp, "qr.png"))
    z = subprocess.run(["zbarimg", "-q", "--raw", os.path.join(tmp, "qr.png")], capture_output=True, text=True).stdout.strip()
    check(z.endswith(":%d/#t=%s" % (PORT, new)), "--qr scans as the pairing URL (%d text rows)" % len(rows))
    print("    " + "\n    ".join(out.rstrip().split("\n")))
    # a text that ends in half a character, in the last byte of a full frame: nothing is read past it (the
    # sanitizer check in main() sees it); last, because 4096 letters stay in the typing queue
    c.seq += 1
    body = b"t " + b"a" * (8192 - len("%d " % c.seq) - 17 - 3) + b"\xf0"
    c.send_raw(b"%d " % c.seq + hmac.new(c.key, b"%d " % c.seq + body, hashlib.sha256).hexdigest()[:16].encode() + b" " + body)
    c.cmd("state")
    check(c.recv("state") is not None, "a text cut in the middle of a character is survived")


def laser(srv, c, tok, tmp, got):
    """The air mouse's laser dot: luxremote owns it and draws it over the menu through its FIFO (got: the
    lines the menu read) or over our own photo; it is never an input event. And Center."""
    front = os.path.join(tmp, "front")
    app = "state=app\nname=Sleeper\nid=sleep\npid=4242\n"
    open(front, "w").write("state=menu\n")

    def lines(n0, t=0.4):
        time.sleep(t)
        return got[n0:]

    def where(cl, t=2.0):
        return cl.recv("laser", t)["where"]

    def drain(cl):                      # what the server said before this step
        cl.pending.clear()
        try:
            while True:
                cl._frame(0.15)
        except (OSError, ConnectionError):
            pass

    drain(c)
    m, n0 = srv.mark(), len(got)
    c.cmd("laser 5000 5000")
    check(where(c) == "menu", "laser: the owner is told the dot is over the menu")
    ln = lines(n0)
    check(ln == ["laser 5000 5000"] and not srv.events(m), "laser 5000 5000: that line in the menu's FIFO, no input event (%s)" % ln)
    n0 = len(got)
    c.cmd("laser -7 99999")
    time.sleep(0.05)
    for junk in ("laser 12", "laser a b", "laser 1 2 3", "laser 1.5 2", "laser  1 2", "laser 1  2", "laser +1 2", "laser 1 2 ", "laser 0x10 5", "laser"):
        c.cmd(junk)
    ln = lines(n0)
    check(ln == ["laser 0 10000"], "out-of-range values clamp, junk is ignored (%s)" % ln)
    n0, t0 = len(got), time.time()
    for i in range(100):                # 100 lines in 100 ms: newest wins, one line a frame at most
        c.cmd("laser %d %d" % (100 + i, 200 + i))
        time.sleep(max(0.0, t0 + (i + 1) * 0.001 - time.time()))
    ln = lines(n0)
    check(1 <= len(ln) <= 8 and ln[-1] == "laser 199 299", "100 lines in %d ms: %d FIFO lines, the newest last (%s)" % ((time.time() - t0 - 0.4) * 1000, len(ln), ln[-1:]))
    # another phone: its "laser off" does not count, its position takes the dot over
    c2 = Client("127.0.0.1", PORT, tok)
    n0 = len(got)
    c2.cmd("laser off")
    c.cmd("laser 3000 3000")
    ln = lines(n0)
    check(ln == ["laser 3000 3000"], "laser off from a phone that does not own the dot is ignored (%s)" % ln)
    n0 = len(got)
    c2.cmd("laser 7000 2000")
    w2 = where(c2)
    c.cmd("laser off")
    ln = lines(n0)
    check(w2 == "menu" and ln == ["laser 7000 2000"], "another phone's position takes the dot over; the first one's laser off then counts no more (%s)" % ln)
    n0 = len(got)
    c2.cmd("laser off")
    ln = lines(n0)
    check(ln == ["laser off"], "the owner's laser off: off (%s)" % ln)
    n0 = len(got)
    c2.cmd("laser 4000 4000")
    time.sleep(0.1)
    c2.s.close()
    ln = lines(n0)
    check(ln == ["laser 4000 4000", "laser off"], "the owner's connection closes: off (%s)" % ln)
    n0, t0 = len(got), time.time()
    c.cmd("laser 6000 6000")
    while time.time() - t0 < 2 and "laser off" not in got[n0:]:
        time.sleep(0.005)
    dt = time.time() - t0
    check(got[n0:] == ["laser 6000 6000", "laser off"] and 0.45 <= dt <= 0.7, "the owner falls silent: off after %.2f s" % dt)
    # an app in front: nothing for the menu, the owner is told "none"; the menu back: the dot follows
    open(front, "w").write(app)
    drain(c)
    n0 = len(got)
    c.cmd("laser 5000 5000")
    wn = where(c)
    for i in range(5):
        time.sleep(0.1)
        c.cmd("laser 5100 5100")
    ln = lines(n0, 0.1)
    check(wn == "none" and ln == [], "an app in front: nothing goes to the menu, the owner is told none (%s, %s)" % (wn, ln))
    open(front, "w").write("state=menu\n")
    n0, t0, first = len(got), time.time(), None
    for i in range(8):
        time.sleep(0.1)
        c.cmd("laser 5200 5200")
        if first is None and got[n0:]:
            first = time.time() - t0
    wm = where(c)
    ln = got[n0:]
    check(wm == "menu" and first is not None and first < 0.65 and ln[-1] == "laser 5200 5200" and set(ln) <= {"laser 5100 5100", "laser 5200 5200"},
          "the menu back in front: the dot follows within 0.5 s (%s s, %s)" % (first and round(first, 2), ln[:2]))
    open(front, "w").write(app)
    n0 = len(got)
    for i in range(8):
        time.sleep(0.1)
        c.cmd("laser 5300 5300")
    wn = where(c)
    ln = lines(n0, 0.2)
    check(wn == "none" and ln and ln[-1] == "laser off" and set(ln[:-1]) <= {"laser 5200 5200", "laser 5300 5300"},
          "an app comes to the front: the menu's dot is told off (%s)" % ln[-2:])
    c.cmd("laser off")
    # Center: the menu's pointer to the middle, only while the menu is in front
    n0 = len(got)
    c.cmd("center")
    time.sleep(0.2)                     # (the server has read the front file before it changes)
    open(front, "w").write("state=menu\n")
    c.cmd("center")
    ln = lines(n0)
    check(ln == ["pointer center"], "center: pointer center for the menu, nothing while an app is in front (%s)" % ln)
    # our photo on the wall: the dot is drawn into it, and taken out bit for bit
    W, H = 1280, 720
    rgb = bytes(v for y in range(H) for x in range(W) for v in (40, (x * 7 + y * 3) & 255, (x + y * 5) & 255))
    c.cmd("up frame %d 0 frame" % len(rgb))
    tk = c.recv("ticket")
    st = http("/upload?k=" + tk["k"], "POST", rgb)[0]
    c.recv("shown")
    shot = os.path.join(tmp, "shot.ppm")

    def pixels():
        d = open(shot, "rb").read()
        return d[d.index(b"255\n") + 4:]

    drain(c)
    n0 = len(got)
    c.cmd("laser 2500 5000")
    wp = where(c)
    time.sleep(0.2)
    px = pixels()
    diff = [i // 3 for i in range(0, len(px), 3) if px[i:i + 3] != rgb[i:i + 3]]
    near = all(abs(i % W - 320) <= 12 and abs(i // W - 360) <= 12 for i in diff)
    centre = px[(360 * W + 320) * 3:(360 * W + 320) * 3 + 3]
    check(st == 200 and wp == "photo" and centre == bytes((0xff, 0x2e, 0x24)) and 300 < len(diff) <= 576 and near and got[n0:] == [],
          "our photo on the wall: the owner is told photo, the red dot is in it at (320, 360), %d pixels, nothing for the menu" % len(diff))
    c.cmd("laser 7500 2500")
    time.sleep(0.2)
    px = pixels()
    diff = [i // 3 for i in range(0, len(px), 3) if px[i:i + 3] != rgb[i:i + 3]]
    check(diff and all(abs(i % W - 960) <= 12 and abs(i // W - 180) <= 12 for i in diff), "the dot moves: where it was, the photo is back")
    c.cmd("laser off")
    time.sleep(0.2)
    check(pixels() == rgb, "laser off: the photo is back bit for bit")
    c.cmd("stop")
    time.sleep(0.3)


def open_url_tests(c, tmp, got):
    """Authenticated 'open URL': strict validation, launch luxsurf on demand, deliver to /run/luxsurf.ctl."""
    surf_fifo = os.path.join(tmp, "surf.ctl")
    for bad in ("javascript:alert(1)", "file:///etc/passwd", "ftp://example.com/a", "http://",
                "https:///nohost", "https://example.com/a b", "https://example.com/a\nquit",
                "https://user:pass@example.com/", "https://example.com/" + "a" * 2040):
        c.cmd("open " + bad)
        r = c.recv(("error", "opened"))
        check(r["t"] == "error", "open rejects bad URL (%r)" % bad[:40])
    # LuxSurf not open yet: sends 'launch luxsurf' to menu FIFO and waits non-blockingly for surf FIFO
    n0 = len(got)
    c.cmd("open https://en.wikipedia.org/wiki/Projector")
    time.sleep(0.25)
    check(got[n0:] == ["launch luxsurf"], "open launches luxsurf via menu FIFO when not running (%s)" % got[n0:])
    # daemon stays responsive while waiting for surf FIFO
    c.cmd("state")
    check(c.recv("state") is not None, "daemon stays responsive while waiting for luxsurf FIFO")
    surf_got = []
    os.mkfifo(surf_fifo)
    def surf_reader():
        fd = os.open(surf_fifo, os.O_RDWR)
        buf = b""
        while True:
            buf += os.read(fd, 4096)
            while b"\n" in buf:
                l, buf = buf.split(b"\n", 1)
                surf_got.append(l.decode())
    threading.Thread(target=surf_reader, daemon=True).start()
    r = c.recv(("opened", "error"), 3.0)
    time.sleep(0.1)
    check(r["t"] == "opened" and r["target"] == "browser" and surf_got == ["open https://en.wikipedia.org/wiki/Projector"],
          "open delivers URL once luxsurf FIFO appears (%s, %s)" % (r, surf_got))
    # LuxSurf already running: delivers directly without another menu launch
    n0 = len(got)
    c.cmd("open https://example.com/path?a=1&b=2#frag")
    r2 = c.recv(("opened", "error"), 2.0)
    time.sleep(0.1)
    check(r2["t"] == "opened" and got[n0:] == [] and surf_got[-1] == "open https://example.com/path?a=1&b=2#frag",
          "open delivers directly when luxsurf is already running (%s)" % surf_got[-1:])
    os.unlink(surf_fifo)


if __name__ == "__main__":
    main()
