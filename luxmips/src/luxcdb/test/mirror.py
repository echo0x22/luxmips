#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""luxcdb tests: a local ContentDB over HTTPS, with a test CA made for each run.
  API  https://localhost:<port>        /api/packages/..., /packages/A/N/releases/R/download/, /thumbnails/2/...
  CDN  https://127.0.0.1:<port>        /uploads/<file> (Range requests)
usage: mirror.py WORKDIR PKGS_JSON [--tls default|aes12|chacha12] [--cert good|wrong-host|expired|unknown-ca]
PKGS_JSON: [{"author", "name", "title", "release", "zip": path, "thumb": path-or-null, "type"}]
Faults come from WORKDIR/scenario.json, read on every request (missing = none):
  gzip, chunked: bool          redirect: ok | otherhost | http | loop
  range: ok | ignore | 416 | wrongstart (a 206 from byte 0)
  drip: bytes per second (CDN bodies)    close_after: bytes, then drop
  length: more | less          oversize_json: bool                    sha256: null | wrong
  status: {"<path prefix>": [code, ...]} answered in turn, then normal (Retry-After: 1 with 429)
  fault_count: N, fault_id: s  drip/close_after/length only on the first N CDN bodies (counted per fault_id)
Every request is appended to WORKDIR/requests.log. Prints "ready API_PORT CDN_PORT CA_PEM" when serving."""
import datetime, gzip, hashlib, json, os, socket, ssl, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit, parse_qs

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID

WORK = sys.argv[1]
PKGS_PATH = sys.argv[2]


def load_pkgs():
    return json.load(open(PKGS_PATH))


PKGS = load_pkgs()
TLS = sys.argv[sys.argv.index("--tls") + 1] if "--tls" in sys.argv else "default"
CERT = sys.argv[sys.argv.index("--cert") + 1] if "--cert" in sys.argv else "good"
lock = threading.Lock()
status_left = {}


def make_ca(name):
    key = ec.generate_private_key(ec.SECP256R1())
    sub = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, name)])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(sub).issuer_name(sub).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(now - datetime.timedelta(days=1))
            .not_valid_after(now + datetime.timedelta(days=30))
            .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
            .add_extension(x509.KeyUsage(digital_signature=True, content_commitment=False, key_encipherment=False,
                                         data_encipherment=False, key_agreement=False, key_cert_sign=True,
                                         crl_sign=True, encipher_only=False, decipher_only=False), critical=True)
            .sign(key, hashes.SHA256()))
    return key, cert


def make_leaf(ca_key, ca_cert, names, expired=False):
    key = ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    if expired:
        nb, na = now - datetime.timedelta(days=60), now - datetime.timedelta(days=1)
    else:
        nb, na = now - datetime.timedelta(days=1), now + datetime.timedelta(days=20)
    import ipaddress
    alt = [x509.IPAddress(ipaddress.ip_address(n)) if n[0].isdigit() else x509.DNSName(n) for n in names]
    cert = (x509.CertificateBuilder().subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, names[0])]))
            .issuer_name(ca_cert.subject).public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(nb).not_valid_after(na)
            .add_extension(x509.SubjectAlternativeName(alt), critical=False)
            .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
            .sign(ca_key, hashes.SHA256()))
    return key, cert


def write_pair(prefix, key, cert, chain=()):
    with open(prefix + ".key", "wb") as f:
        f.write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                  serialization.NoEncryption()))
    with open(prefix + ".pem", "wb") as f:
        f.write(cert.public_bytes(serialization.Encoding.PEM))
        for c in chain:
            f.write(c.public_bytes(serialization.Encoding.PEM))


ca_key, ca_cert = make_ca("luxcdb test CA")
with open(os.path.join(WORK, "ca.pem"), "wb") as f:
    f.write(ca_cert.public_bytes(serialization.Encoding.PEM))
sign_key, sign_cert = (make_ca("someone else") if CERT == "unknown-ca" else (ca_key, ca_cert))
api_names = ["otherhost.invalid"] if CERT == "wrong-host" else ["localhost"]
for which, names in (("api", api_names), ("cdn", ["127.0.0.1"])):
    k, c = make_leaf(sign_key, sign_cert, names, expired=(CERT == "expired"))
    write_pair(os.path.join(WORK, which), k, c)

state = {"api": None, "cdn": None}


def scenario():
    try:
        return json.load(open(os.path.join(WORK, "scenario.json")))
    except (OSError, ValueError):
        return {}


def pkg(author, name):
    for p in load_pkgs():
        if p["author"] == author and p["name"] == name:
            return p
    return None


def sha(path):
    return hashlib.sha256(open(path, "rb").read()).hexdigest()


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "mirror"

    def log_message(self, fmt, *args):
        pass

    def log(self):
        with lock, open(os.path.join(WORK, "requests.log"), "a") as f:
            f.write("%s %s %s range=%s ae=%s al=%s ua=%s\n" % (self.server.which, self.command, self.path,
                    self.headers.get("Range"), self.headers.get("Accept-Encoding"),
                    self.headers.get("Accept-Language"), self.headers.get("User-Agent")))

    def send_body(self, code, body, ctype="application/json", extra=None):
        sc = scenario()
        if ctype == "application/json" and sc.get("gzip") and "gzip" in (self.headers.get("Accept-Encoding") or ""):
            body = gzip.compress(body)
            extra = dict(extra or {}, **{"Content-Encoding": "gzip"})
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        if sc.get("chunked") and ctype == "application/json":
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for i in range(0, len(body), 1000):
                part = body[i:i + 1000]
                self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
            self.wfile.write(b"0\r\n\r\n")
            return
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def redirect(self, url):
        self.send_response(302)
        self.send_header("Location", url)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def forced_status(self):
        sc = scenario().get("status", {})
        for prefix, codes in sc.items():
            if self.path.startswith(prefix):
                with lock:
                    n = status_left.setdefault(prefix, 0)
                    status_left[prefix] = n + 1
                if n < len(codes):
                    code = codes[n]
                    self.send_body(code, b'{"error":"x"}', extra={"Retry-After": "1"} if code == 429 else None)
                    return True
        return False

    def do_GET(self):
        self.log()
        if self.forced_status():
            return
        u = urlsplit(self.path)
        parts = [p for p in u.path.split("/") if p]
        sc = scenario()
        api, cdn = "https://localhost:%d" % state["api"], "https://127.0.0.1:%d" % state["cdn"]
        if self.server.which == "api":
            if parts[:2] == ["api", "packages"] and len(parts) == 2:
                if sc.get("oversize_json"):
                    return self.send_body(200, b"[" + b'{"a":1},' * 200000 + b'{"a":1}]')
                q = parse_qs(u.query)
                out = [{"author": p["author"], "name": p["name"], "title": p["title"], "release": p["release"],
                        "short_description": "Test package " + p["name"], "type": p.get("type", "game"),
                        "thumbnail": "%s/thumbnails/1/%s.png.png" % (api, p["name"])}
                       for p in load_pkgs() if p.get("type", "game") in q.get("type", ["game"])]
                return self.send_body(200, json.dumps(out).encode())
            if parts[:2] == ["api", "packages"] and len(parts) == 4:
                p = pkg(parts[2], parts[3])
                if not p:
                    return self.send_body(404, b'{"error":"not found"}')
                return self.send_body(200, json.dumps({
                    "author": p["author"], "name": p["name"], "title": p["title"], "type": p.get("type", "game"),
                    "license": "MIT", "media_license": "CC-BY-SA-4.0", "dev_state": "AS_IS",
                    "short_description": "Test package " + p["name"], "content_warnings": ["gore"],
                    "tags": ["singleplayer", "puzzle"], "release": p["release"],
                    "long_description": "# %s\n\nA **test** package with a [link](https://example.com).\n\n* one\n* two\n" % p["title"],
                }).encode())
            if parts[:2] == ["api", "packages"] and len(parts) == 6 and parts[4] == "releases":
                p = pkg(parts[2], parts[3])
                if not p or str(p["release"]) != parts[5]:
                    return self.send_body(404, b'{"error":"not found"}')
                digest = sha(p["zip"])
                if sc.get("sha256") == "null":
                    digest = None
                elif sc.get("sha256") == "wrong":
                    digest = "0" * 64
                return self.send_body(200, json.dumps({
                    "id": p["release"], "title": "1.0", "release_date": "2026-11-01T00:00:00",
                    "size": os.path.getsize(p["zip"]), "sha256": digest,
                    "url": "%s/uploads/%s" % (cdn, os.path.basename(p["zip"]))}).encode())
            if parts[:1] == ["packages"] and len(parts) == 6 and parts[5] == "download":
                p = pkg(parts[1], parts[2])
                if not p:
                    return self.send_body(404, b"{}")
                r = sc.get("redirect", "ok")
                target = "%s/uploads/%s" % (cdn, os.path.basename(p["zip"]))
                if r == "otherhost":
                    target = "https://example.com/uploads/x.zip"
                elif r == "http":
                    target = target.replace("https://", "http://")
                elif r == "loop":
                    target = "%s%s" % (api, self.path)
                return self.redirect(target)
            if parts[:2] == ["thumbnails", "2"]:
                name = parts[2].split(".")[0]
                p = pkg_by_name(name)
                if not p or not p.get("thumb"):
                    return self.send_body(404, b"{}")
                return self.redirect("%s/uploads/%s" % (cdn, os.path.basename(p["thumb"])))
            return self.send_body(404, b'{"error":"no such endpoint"}')
        # CDN
        if parts[:1] != ["uploads"] or len(parts) != 2:
            return self.send_body(404, b"no")
        path = None
        for p in load_pkgs():
            for k in ("zip", "thumb"):
                if p.get(k) and os.path.basename(p[k]) == parts[1]:
                    path = p[k]
        if not path:
            return self.send_body(404, b"no")
        data = open(path, "rb").read()
        start, end, code = 0, len(data) - 1, 200
        rng = self.headers.get("Range")
        if rng and sc.get("range", "ok") != "ignore":
            spec = rng.split("=", 1)[1]
            a, b = spec.split("-", 1)
            if a == "":
                start = max(0, len(data) - int(b))
            else:
                start = int(a)
                if b:
                    end = min(int(b), len(data) - 1)
            if start >= len(data) or sc.get("range") == "416":
                self.send_response(416)
                self.send_header("Content-Range", "bytes */%d" % len(data))
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            code = 206
            if sc.get("range") == "wrongstart":
                start = 0
        body = data[start:end + 1]
        with lock:   # fault_count: the CDN faults apply to that many body requests (per fault_id) only
            key = "bodies-" + str(sc.get("fault_id", ""))
            state[key] = state.get(key, 0) + 1
            faulty = "fault_count" not in sc or state[key] <= sc["fault_count"]
        if not faulty:
            sc = {k: v for k, v in sc.items() if k not in ("drip", "close_after", "length")}
        self.send_response(code)
        self.send_header("Content-Type", "application/zip")
        if code == 206:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, len(data)))
        n = len(body)
        if sc.get("length") == "more":
            n += 1000
        elif sc.get("length") == "less":
            n -= 10
        self.send_header("Content-Length", str(n))
        self.end_headers()
        drip, cut = sc.get("drip"), sc.get("close_after")
        sent = 0
        step = 512 if drip else 65536
        while sent < len(body):
            chunk = body[sent:sent + step]
            if cut is not None and sent + len(chunk) > cut:
                chunk = chunk[:max(0, cut - sent)]
                self.wfile.write(chunk)
                self.wfile.flush()
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                return
            try:
                self.wfile.write(chunk)
            except OSError:
                return
            sent += len(chunk)
            if drip:
                self.wfile.flush()
                time.sleep(len(chunk) / drip)
        if sc.get("length") == "less":
            self.close_connection = True


def pkg_by_name(name):
    for p in load_pkgs():
        if p["name"] == name:
            return p
    return None


def serve(which, host):
    srv = ThreadingHTTPServer((host, 0), H)
    srv.which = which
    srv.daemon_threads = True
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(os.path.join(WORK, which + ".pem"), os.path.join(WORK, which + ".key"))
    if TLS == "aes12":
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers("ECDHE-ECDSA-AES128-GCM-SHA256")
    elif TLS == "chacha12":
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers("ECDHE-ECDSA-CHACHA20-POLY1305")
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    state[which] = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()


serve("api", "localhost" if CERT != "wrong-host" else "127.0.0.1")
serve("cdn", "127.0.0.1")
print("ready %d %d %s" % (state["api"], state["cdn"], os.path.join(WORK, "ca.pem")), flush=True)
try:
    while True:
        time.sleep(3600)
except KeyboardInterrupt:
    pass
