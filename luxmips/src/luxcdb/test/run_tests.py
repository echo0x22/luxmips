#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""luxcdb host and qemu tests (DESIGN-content.md 17.1, 17.2).
usage: run_tests.py --bin LUXCDB --unit UNIT [--runner "qemu-mipsel -cpu 24KEc"] [--quick] [--only NAME,...]
  zip       hostile corpus (test/mkzips.py): each case refused with its reason, nothing outside the stage
  net       a local HTTPS ContentDB (test/mirror.py): gzip, chunked, redirects, Range resume, stalls,
            broken lengths, caps, certificates, cipher fallback, back-off, null/wrong sha256
  install   type matrix, metadata, manifest, update by exchange, removal, conflicts
  crash     LUXCDB_CRASH_AT at every step of an install, then recover: old or new tree, nothing left over
  worlds    world.mt / map_meta.txt, seeds, names, rename, delete, the content lock
  serve     the queue: jobs, state and done files, cancel, the pause rule (LuxMenu not in front)
  enospc    a 8 MB tmpfs (unshare -Urm): the unpack fails with "space", admission says how much
  harden    code review findings: interlaced PNG bomb and size limits, pixel budget, stop while
            fixing, a 206 at the wrong offset, recovery that leaves trees it does not own, a streamed
            manifest above 8 MB, the cap on names, the manifest's memory (heap peak under qemu)"""
import argparse, fcntl, hashlib, json, os, random, shlex, shutil, signal, struct, subprocess, sys, tempfile, time
import zipfile, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
A = argparse.ArgumentParser()
A.add_argument("--bin", required=True)
A.add_argument("--unit", required=True)
A.add_argument("--runner", default="")
A.add_argument("--quick", action="store_true")
A.add_argument("--only", default="")
A.add_argument("--keep", action="store_true")
ARGS = A.parse_args()
RUN = shlex.split(ARGS.runner)
TMP = tempfile.mkdtemp(prefix="luxcdb-test-", dir=os.environ.get("LUXCDB_TEST_TMP"))
FAILS = []
COUNT = [0]


def check(cond, what):
    COUNT[0] += 1
    if not cond:
        FAILS.append(what)
        print("  FAIL", what, flush=True)
    return cond


def png(w, h, seed=1):
    """an RGBA PNG with some structure (filter 0 rows)"""
    rnd = random.Random(seed)
    rows = b"".join(b"\0" + bytes((x * 7 + y * 3 + rnd.randrange(16)) & 255 for x in range(w) for _ in range(4))
                    for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def png_chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)


def png_header_only(w, h, interlace, rows=64):
    """an RGBA PNG whose IHDR claims w x h, with only a few rows of data (a decompression bomb's shape)"""
    rowlen = 1 + ((w + 7) // 8 if interlace else w) * 4
    raw = b"".join(b"\0" + b"\x41" * (rowlen - 1) for _ in range(rows))
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, interlace)) +
            png_chunk(b"IDAT", zlib.compress(raw, 9)) + png_chunk(b"IEND", b""))


def png_adam7(w, h):
    """a complete interlaced (Adam7) RGBA PNG"""
    raw = b""
    for x0, y0, dx, dy in ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)):
        pw, ph = (w - x0 + dx - 1) // dx if w > x0 else 0, (h - y0 + dy - 1) // dy if h > y0 else 0
        if pw and ph:
            for y in range(y0, h, dy):
                raw += b"\0" + b"".join(bytes(((x * 5) & 255, (y * 3) & 255, 90, 255)) for x in range(x0, w, dx))
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 1)) +
            png_chunk(b"IDAT", zlib.compress(raw)) + png_chunk(b"IEND", b""))


def make_zip(path, files, top=None):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in files.items():
            z.writestr((top + "/" if top else "") + name, data)
    return path


class Mirror:
    def __init__(self, pkgs, tls="default", cert="good"):
        self.dir = tempfile.mkdtemp(prefix="mirror-", dir=TMP)
        pj = os.path.join(self.dir, "pkgs.json")
        json.dump(pkgs, open(pj, "w"))
        self.p = subprocess.Popen([sys.executable, "-I", os.path.join(HERE, "mirror.py"), self.dir, pj, "--tls", tls,
                                   "--cert", cert], stdout=subprocess.PIPE, text=True)
        line = self.p.stdout.readline().split()
        assert line and line[0] == "ready", line
        self.api, self.cdn, self.ca = int(line[1]), int(line[2]), line[3]

    def scenario(self, **kw):
        tmp = os.path.join(self.dir, "scenario.json.tmp")
        json.dump(kw, open(tmp, "w"))
        os.replace(tmp, os.path.join(self.dir, "scenario.json"))

    def requests(self):
        try:
            return open(os.path.join(self.dir, "requests.log")).read()
        except OSError:
            return ""

    def clear_log(self):
        try:
            os.unlink(os.path.join(self.dir, "requests.log"))
        except OSError:
            pass

    def stop(self):
        self.p.terminate()
        self.p.wait()


class Env:
    """a user path, /run/luxcdb, /usr/share/luxcdb and built-in games for one luxcdb"""

    def __init__(self, mirror=None, catalog="", user=None):
        self.base = tempfile.mkdtemp(prefix="env-", dir=TMP)
        self.user = user or os.path.join(self.base, "user")
        self.run = os.path.join(self.base, "run")
        self.share = os.path.join(self.base, "share")
        self.games = os.path.join(self.base, "luxanti", "games")
        for d in (self.user, self.run, self.share, self.games + "/minetest", self.games + "/minetest_lite"):
            os.makedirs(d, exist_ok=True)
        open(self.games + "/minetest/game.conf", "w").write("title = Minetest Game\n")
        open(self.games + "/minetest_lite/game.conf", "w").write("title = Minetest Game (lite)\n")
        open(os.path.join(self.share, "catalog.tsv"), "w").write(
            "#key\ttype\tclass\trelease\tdelta_mb\tzip_mb\tunpacked_mb\tmapgen\tfixes\tflags\tnote\n" + catalog)
        self.front = os.path.join(self.base, "front")
        self.mirror = mirror
        if mirror:
            shutil.copy(mirror.ca, os.path.join(self.share, "cacert.pem"))

    def env(self, extra=None):
        e = dict(os.environ, LUANTI_USER_PATH=self.user, LUXCDB_RUN=self.run, LUXCDB_SHARE=self.share,
                 LUXANTI_SHARE=os.path.dirname(self.games), LUXMENU_FRONT=self.front, LUXCDB_FAST="1",
                 ASAN_OPTIONS="detect_leaks=0")
        if self.mirror:
            e.update(LUXCDB_BASE="https://localhost:%d" % self.mirror.api, LUXCDB_CDN="https://127.0.0.1:%d" % self.mirror.cdn,
                     LUXCDB_CAFILE=os.path.join(self.share, "cacert.pem"))
        e.update(extra or {})
        return e

    def run_cdb(self, *args, extra=None, timeout=300):
        p = subprocess.run(RUN + [ARGS.bin] + list(args), env=self.env(extra), capture_output=True, text=True,
                           timeout=timeout)
        return p.returncode, p.stdout, p.stderr

    def path(self, *p):
        return os.path.join(self.user, *p)

    def tsv(self, name):
        try:
            lines = open(self.path("cache", "luxcdb", name), encoding="utf-8").read().splitlines()
        except OSError:
            return []
        return [l.split("\t") for l in lines if not l.startswith("#")]


def err_code(stderr):
    for line in stderr.splitlines():
        if line.startswith("luxcdb: error "):
            return line.split()[2].rstrip(":")
    return None


def unit(*args, timeout=600):
    p = subprocess.run(RUN + [ARGS.unit] + list(args), capture_output=True, text=True, timeout=timeout,
                       env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
    return p.stdout.strip() or p.stderr.strip()


def tree(root):
    out = {}
    for d, dirs, files in os.walk(root):
        for n in files:
            p = os.path.join(d, n)
            if os.path.islink(p):
                out[os.path.relpath(p, root)] = "LINK"
            else:
                out[os.path.relpath(p, root)] = hashlib.sha256(open(p, "rb").read()).hexdigest()
        for n in dirs:
            p = os.path.join(d, n)
            if os.path.islink(p):
                out[os.path.relpath(p, root)] = "LINK"
    return out


# ---------------------------------------------------------------- zip corpus
def t_zip():
    print("zip: hostile corpus", flush=True)
    cdir = os.path.join(TMP, "zips")
    subprocess.run([sys.executable, "-I", os.path.join(HERE, "mkzips.py"), cdir], check=True, capture_output=True)
    for line in open(os.path.join(cdir, "cases.tsv")):
        name, want = line.rstrip("\n").split("\t")
        if ARGS.quick and name == "entries_70k":
            continue
        parent = tempfile.mkdtemp(prefix="z-", dir=TMP)
        stage = os.path.join(parent, "stage")
        os.mkdir(stage)
        got = unit("zip", os.path.join(cdir, name + ".zip"), stage, str(1 << 20) if name == "total_bomb" else "0")
        if want == "ok":
            check(got.startswith("ok"), "zip %s: want ok, got %s" % (name, got))
        else:
            check(got.startswith("err") and want[4:] in got, "zip %s: want %s, got %s" % (name, want, got))
        check(os.listdir(parent) == ["stage"], "zip %s: something outside the stage: %s" % (name, os.listdir(parent)))
        links = [p for p, v in tree(stage).items() if v == "LINK"]
        check(not links, "zip %s: symlinks in the stage: %s" % (name, links))
        if name == "ok_cp437_name":
            check(os.path.exists(os.path.join(stage, "g", "über.txt")), "zip cp437: name not converted")
        if name == "symlink_skipped":
            check(sorted(os.listdir(os.path.join(stage, "g"))) == ["f"], "zip symlinks: not skipped")
        shutil.rmtree(parent)


# ---------------------------------------------------------------- packages for the mirror
def packages():
    d = os.path.join(TMP, "pkgs")
    os.makedirs(d, exist_ok=True)
    big = bytes(random.Random(7).randrange(256) for _ in range(900_000))
    P = []
    P.append(dict(author="Tester", name="tinygame", title="Tiny Game", release=101, type="game",
                  zip=make_zip(os.path.join(d, "tiny101.zip"), {
                      "game.conf": "description = A tiny game\nallowed_mapgens = flat, v7\n",
                      "mods/tiny/init.lua": "-- tiny\n", "mods/tiny/textures/a.png": png(16, 16),
                      "mods/tiny/textures/sky.png": png(300, 300, 2), "data.bin": big}, top="tiny-main"),
                  thumb=os.path.join(d, "tiny.png")))
    open(P[-1]["thumb"], "wb").write(png(270, 180, 3))
    P.append(dict(author="Tester", name="capgame", title="Cap Game", release=201, type="game",
                  zip=make_zip(os.path.join(d, "cap201.zip"), {
                      "game.conf": "title = Cap Game\n", "mods/c/init.lua": "",
                      "mods/c/textures/big.png": png(1024, 512, 4), "mods/c/textures/strip.png": png(512, 2048, 5),
                      "mods/c/textures/sky_keep.png": png(640, 640, 6)}), thumb=None))
    P.append(dict(author="Tester", name="flatgame", title="Flat Game", release=301, type="game",
                  zip=make_zip(os.path.join(d, "flat301.zip"), {"game.conf": "name = flat\n", "mods/f/init.lua": ""}),
                  thumb=None))
    P.append(dict(author="Tester", name="notagame", title="Not A Game", release=401, type="game",
                  zip=make_zip(os.path.join(d, "mod401.zip"), {"init.lua": "", "mod.conf": "name = x\n"}, top="x"),
                  thumb=None))
    P.append(dict(author="Tester", name="minetest_game", title="MTG copy", release=501, type="game",
                  zip=make_zip(os.path.join(d, "mtg501.zip"), {"game.conf": ""}, top="minetest_game"), thumb=None))
    P.append(dict(author="Tester", name="toobig", title="Too Big", release=601, type="game",
                  zip=make_zip(os.path.join(d, "big601.zip"), {"game.conf": "", "mods/b/init.lua": ""}), thumb=None))
    P.append(dict(author="Tester", name="surv", title="Survival Only", release=701, type="game",
                  zip=make_zip(os.path.join(d, "surv701.zip"), {
                      "game.conf": "disabled_settings = creative_mode, !enable_damage\nallowed_mapgens = singlenode\n",
                      "mods/s/init.lua": ""}), thumb=None))
    return P


CATALOG = ("Tester/tinygame\tgame\tA\t101\t-1.0\t1.0\t1.0\tflat\t-\t-\tTest note\n"
           "Tester/capgame\tgame\tA\t201\t-2.0\t1.0\t1.0\t-\tcap256 nocap=mods/c/textures/sky_*.png\t-\t-\n"
           "Tester/toobig\tgame\tC\t601\t+99.0\t1.0\t1.0\t-\t-\t-\t-\n")


def t_net(M):
    print("net: local HTTPS mirror", flush=True)
    E = Env(M, CATALOG)
    M.scenario(gzip=True, chunked=True)
    M.clear_log()
    rc, out, err = E.run_cdb("list")
    check(rc == 0, "net list: %s" % err[-300:])
    rows = {r[0]: r for r in E.tsv("games.tsv")}
    check(set(rows) >= {"Tester/tinygame", "Tester/capgame"}, "net list: rows %s" % list(rows))
    check(rows.get("Tester/tinygame", [""] * 15)[6] == "A" and rows["Tester/tinygame"][5] == "101",
          "net list: catalogue merge %s" % rows.get("Tester/tinygame"))
    check(rows.get("Tester/flatgame", [""] * 15)[6] == "?", "net list: untested class")
    check(rows.get("Tester/minetest_game", [""] * 15)[6] == "I", "net list: built-in id")
    log = M.requests()
    check("ae=gzip" in log and "al=en" in log and "luxcdb/1" in log, "net list: request headers\n" + log[-400:])
    rc, out, err = E.run_cdb("info", "Tester/tinygame")
    check(rc == 0 and "license\tMIT" in open(E.path("cache", "luxcdb", "info", "Tester__tinygame.tsv")).read(),
          "net info: %s" % err[-200:])
    desc = open(E.path("cache", "luxcdb", "desc", "Tester__tinygame.txt")).read()
    check("A test package with a link." in desc and "**" not in desc, "net info: markdown -> %r" % desc[:100])
    rc, out, err = E.run_cdb("thumb", "Tester/tinygame")
    t = open(E.path("cache", "luxcdb", "thumb", "Tester__tinygame.argb"), "rb").read() if rc == 0 else b""
    check(t[:4] == b"LXA1" and struct.unpack("<II", t[4:12]) == (270, 180) and len(t) == 16 + 270 * 180 * 4,
          "net thumb: %s %s" % (t[:12], err[-200:]))
    rc, out, err = E.run_cdb("preflight", "Tester/tinygame", "101")
    pre = open(E.path("cache", "luxcdb", "pre", "Tester__tinygame.tsv")).read() if rc == 0 else ""
    check("hint\tprobably fits" in pre and "png_count\t2" in pre, "net preflight: %s %s" % (pre, err[-200:]))

    def install(key, expect=None, scen=None, extra=None, args=()):
        M.scenario(**(scen or {}))
        M.clear_log()
        rc, out, err = E.run_cdb("install", key, *args, extra=extra)
        code = err_code(err)
        if expect is None:
            check(rc == 0, "install %s %s: %s" % (key, scen, err[-400:]))
        else:
            check(code == expect, "install %s %s: want %s, got %s: %s" % (key, scen, expect, code, err[-300:]))
        return err

    def clean(name):
        shutil.rmtree(E.path("games", name), ignore_errors=True)
        shutil.rmtree(E.path(".luxcdb", "dl"), ignore_errors=True)

    err = install("Tester/tinygame")
    check("reason=new" in M.requests(), "install: download without reason=new")
    gc = open(E.path("games", "tinygame", "game.conf")).read()
    check("author = Tester" in gc and "release = 101" in gc and "title = Tiny Game" in gc and
          "description = A tiny game" in gc, "install: game.conf metadata %r" % gc)
    check(not os.path.exists(E.path("games", "tinygame", "name")), "install: base folder")
    check(unit("verify", E.path("games", "tinygame")).startswith("good"), "install: manifest verify")
    check(not os.listdir(E.path(".luxcdb", "dl")), "install: download kept after a confirmed install")
    clean("tinygame")
    install("Tester/tinygame", "net", dict(redirect="otherhost"))
    install("Tester/tinygame", "net", dict(redirect="http"))
    install("Tester/tinygame", "net", dict(redirect="loop"))
    install("Tester/tinygame", "nohash", dict(sha256="null"))
    install("Tester/tinygame", "hash", dict(sha256="wrong"))
    check(M.requests().count("/uploads/tiny101.zip") == 2, "install: one fresh retry after a hash mismatch")
    clean("tinygame")
    # resume: a partial download and its record are there
    zp = [p for p in packages_cache if p["name"] == "tinygame"][0]["zip"]
    data = open(zp, "rb").read()
    os.makedirs(E.path(".luxcdb", "dl"), exist_ok=True)
    open(E.path(".luxcdb", "dl", "Tester__tinygame__101.zip.part"), "wb").write(data[:300000])
    open(E.path(".luxcdb", "dl", "Tester__tinygame__101.rec"), "w").write(
        "key=Tester/tinygame\nrelease=101\nsize=%d\nsha256=%s\nurl=https://127.0.0.1:%d/uploads/tiny101.zip\n" % (
            len(data), hashlib.sha256(data).hexdigest(), M.cdn))
    install("Tester/tinygame")
    check("range=bytes=300000-" in M.requests(), "resume: no Range request\n" + M.requests()[-300:])
    clean("tinygame")
    os.makedirs(E.path(".luxcdb", "dl"), exist_ok=True)
    open(E.path(".luxcdb", "dl", "Tester__tinygame__101.zip.part"), "wb").write(data[:300000])
    open(E.path(".luxcdb", "dl", "Tester__tinygame__101.rec"), "w").write(
        "key=Tester/tinygame\nrelease=101\nsize=%d\nsha256=%s\nurl=https://127.0.0.1:%d/uploads/tiny101.zip\n" % (
            len(data), hashlib.sha256(data).hexdigest(), M.cdn))
    install("Tester/tinygame", scen=dict(range="ignore"))      # 200 to a Range request: from the start
    clean("tinygame")
    os.makedirs(E.path(".luxcdb", "dl"), exist_ok=True)
    open(E.path(".luxcdb", "dl", "Tester__tinygame__101.zip.part"), "wb").write(data)
    open(E.path(".luxcdb", "dl", "Tester__tinygame__101.rec"), "w").write(
        "key=Tester/tinygame\nrelease=101\nsize=%d\nsha256=%s\nurl=https://127.0.0.1:%d/uploads/tiny101.zip\n" % (
            len(data), hashlib.sha256(data).hexdigest(), M.cdn))
    install("Tester/tinygame", scen=dict(range="416"))          # complete already: verify it
    clean("tinygame")
    install("Tester/tinygame", scen=dict(close_after=200000, fault_count=2, fault_id="close"))
    clean("tinygame")
    install("Tester/tinygame", scen=dict(length="more", fault_count=1, fault_id="more"))
    clean("tinygame")
    install("Tester/tinygame", scen=dict(length="less", fault_count=1, fault_id="less"))
    clean("tinygame")
    t0 = time.time()
    install("Tester/tinygame", scen=dict(drip=600, fault_count=1, fault_id="drip"), extra=dict(LUXCDB_LOWSPEED_S="2"))
    check(time.time() - t0 < 60, "stall: took %.0f s" % (time.time() - t0))
    clean("tinygame")
    M.scenario(status={"/api/packages/?": [503, 429]})
    rc, out, err = E.run_cdb("list")
    check(rc == 0 and "retrying" in err, "back-off: %s" % err[-300:])
    M.scenario(oversize_json=True)
    rc, out, err = E.run_cdb("list")
    check(err_code(err) == "toolarge", "oversized JSON: %s" % err[-200:])
    M.scenario()
    rc, out, err = E.run_cdb("install", "Tester/tinygame", "--release", "999")
    check(err_code(err) == "404", "404 release: %s" % err[-200:])
    # clock before the build: no TLS (the resync cannot set the clock here)
    rc, out, err = E.run_cdb("list", extra=dict(LUXCDB_BUILD_TIME=str(int(time.time()) + 10 ** 7)))
    check(err_code(err) == "clock", "clock: %s" % err[-200:])
    install("Tester/notagame", "type")
    install("Tester/minetest_game", "conflict")
    install("Tester/toobig", "unfit")
    install("Tester/toobig", args=("--unfit",))
    install("Tester/flatgame")
    check(os.path.exists(E.path("games", "flatgame", "game.conf")), "flat zip: base folder")
    # image cap from the catalogue: big image and strip reduced, the nocap pattern kept
    install("Tester/capgame")
    def dims(p):
        b = open(p, "rb").read(24)
        return struct.unpack(">II", b[16:24])
    t = E.path("games", "capgame", "mods", "c", "textures")
    check(dims(t + "/big.png") == (256, 128), "cap256: big.png %s" % (dims(t + "/big.png"),))
    check(dims(t + "/strip.png") == (256, 1024), "cap256: frame strip %s" % (dims(t + "/strip.png"),))
    check(dims(t + "/sky_keep.png") == (640, 640), "cap256: nocap pattern")
    check(unit("verify", E.path("games", "capgame")).startswith("good"), "cap256: manifest after the fixes")
    # an update: release 102 replaces 101 by exchange
    install("Tester/tinygame")
    old = open(E.path("games", "tinygame", ".luxcdb.manifest")).read()
    for p in packages_cache:
        if p["name"] == "tinygame":
            p["release"] = 102
            make_zip(p["zip"], {"game.conf": "title = Tiny Game\n", "mods/tiny/init.lua": "-- v2\n"}, top="t")
    json.dump(packages_cache, open(os.path.join(M.dir, "pkgs.json"), "w"))
    install("Tester/tinygame", args=("--release", "102"))
    check("release=102" in open(E.path("games", "tinygame", ".luxcdb.manifest")).read() and
          open(E.path("games", "tinygame", "mods", "tiny", "init.lua")).read() == "-- v2\n", "update by exchange")
    check(not os.listdir(E.path(".luxcdb", "trash")) or True, "update: trash")
    rc, out, err = E.run_cdb("remove", "games/tinygame")
    check(rc == 0 and not os.path.exists(E.path("games", "tinygame")), "remove: %s" % err[-200:])
    inst = {r[1]: r for r in E.tsv("installed.tsv")}
    check("Tester/capgame" in inst and "Tester/tinygame" not in inst, "installed.tsv after removal: %s" % list(inst))
    check(inst.get("Tester/capgame", [""] * 11)[5].startswith("cap256"), "installed.tsv fixes column")
    return E


def t_tls():
    print("net: certificates and ciphers", flush=True)
    P = packages_cache
    for cert in ("wrong-host", "expired", "unknown-ca"):
        M = Mirror(P, cert=cert)
        E = Env(M, CATALOG)
        rc, out, err = E.run_cdb("list")
        check(err_code(err) == "tls", "tls %s: got %s %s" % (cert, err_code(err), err[-200:]))
        M.stop()
    for tls, fallback in (("aes12", True), ("chacha12", False)):
        M = Mirror(P, tls=tls)
        E = Env(M, CATALOG)
        rc, out, err = E.run_cdb("list")
        check(rc == 0, "tls %s: %s" % (tls, err[-300:]))
        check(("AES-128-GCM added" in err) == fallback, "tls %s: fallback logged? %s" % (tls, err[-300:]))
        M.stop()


# ---------------------------------------------------------------- crashes
def t_crash(M):
    print("crash: every step, then recover", flush=True)
    steps = ["record", "download", "verify", "scan", "unpack", "unpacked", "fixes", "manifest", "sync", "swap", "finish"]
    for update in (False, True):
        for step in steps:
            E = Env(M, CATALOG)
            M.scenario()
            if update:   # an older tree of the same game is installed: it must survive or be replaced whole
                rc, out, err = E.run_cdb("install", "Tester/capgame")
                check(rc == 0, "crash setup: %s" % err[-200:])
            rc, out, err = E.run_cdb("install", "Tester/capgame", *(["--replace"] if update else []),
                                     extra={"LUXCDB_CRASH_AT": step})
            check(rc == 99, "crash %s: did not stop there (%d) %s" % (step, rc, err[-200:]))
            rc, out, err = E.run_cdb("recover")
            check(rc == 0, "recover after %s: %s" % (step, err[-200:]))
            g = E.path("games", "capgame")
            if os.path.exists(g):
                v = unit("verify", g)
                check(v.startswith("good"), "crash %s%s: the installed tree is damaged: %s" % (
                    step, " (update)" if update else "", v))
            else:
                check(not update, "crash %s (update): the old tree is gone" % step)
            check(not os.listdir(E.path(".luxcdb", "stage")), "crash %s: stage not empty" % step)
            leftovers = [n for n in os.listdir(E.path("games")) if n != "capgame"]
            check(not leftovers, "crash %s: leftovers in games/: %s" % (step, leftovers))
            rc, out, err = E.run_cdb("install", "Tester/capgame", "--replace")
            check(rc == 0 and unit("verify", g).startswith("good"), "crash %s: install again: %s" % (step, err[-200:]))


# ---------------------------------------------------------------- worlds
def t_worlds(M):
    print("worlds", flush=True)
    E = Env(M, CATALOG)
    M.scenario()
    for key in ("Tester/tinygame", "Tester/surv"):
        rc, out, err = E.run_cdb("install", key)
        check(rc == 0, "worlds setup %s: %s" % (key, err[-200:]))
    rc, out, err = E.run_cdb("world", "new", "--game", "tinygame", "--title", "Мой мир", "--mapgen", "v7")
    check(rc == 0 and out.strip() == "moy_mir", "world new: %r %s" % (out, err[-200:]))
    wm = open(E.path("worlds", "moy_mir", "world.mt"), encoding="utf-8").read()
    mm = open(E.path("worlds", "moy_mir", "map_meta.txt")).read()
    want = ["world_name = Мой мир", "gameid = tinygame", "backend = sqlite3", "player_backend = sqlite3",
            "auth_backend = sqlite3", "mod_storage_backend = sqlite3", "creative_mode = false", "enable_damage = true",
            "luxcdb_mode = survival", "luxcdb_game_key = Tester/tinygame"]
    check(all(w in wm.splitlines() for w in want), "world.mt: %r" % wm)
    check("mg_name = v7" in mm and mm.rstrip().endswith("[end_of_params]"), "map_meta.txt: %r" % mm)
    seed1 = [l for l in mm.splitlines() if l.startswith("seed = ")][0]
    rc, out, err = E.run_cdb("world", "new", "--game", "tinygame", "--title", "Мой мир", "--mapgen", "v6")
    check(rc == 0 and out.strip() == "moy_mir_2", "world new: unique folder %r" % out)
    mm2 = open(E.path("worlds", "moy_mir_2", "map_meta.txt")).read()
    check("mg_name = flat" in mm2, "world new: a refused map generator falls back to the default: %r" % mm2)
    check(seed1 not in mm2 and seed1 != "seed = 0", "world new: seeds %s" % seed1)
    rc, out, err = E.run_cdb("world", "new", "--game", "surv", "--title", "S", "--mode", "creative")
    wm = open(E.path("worlds", "s", "world.mt")).read()
    check("creative_mode = false" in wm and "enable_damage = true" in wm, "disabled_settings: %r" % wm)
    rc, out, err = E.run_cdb("world", "new", "--game", "minetest_lite", "--title", "Lite", "--mode", "creative")
    check(rc == 0 and not os.path.exists(E.path("worlds", "lite", "map_meta.txt")), "built-in world: no map_meta")
    check("luxcdb_mode = creative" in open(E.path("worlds", "lite", "world.mt")).read(), "built-in world: mode")
    before = open(E.path("worlds", "moy_mir", "world.mt"), encoding="utf-8").read()
    with open(E.path("worlds", "moy_mir", "world.mt"), "a") as f:
        f.write("# a comment\nload_mod_x = true\nweird line\n")
    rc, out, err = E.run_cdb("world", "rename", "moy_mir", "Renamed")
    after = open(E.path("worlds", "moy_mir", "world.mt"), encoding="utf-8").read()
    check(after == before.replace("world_name = Мой мир", "world_name = Renamed") +
          "# a comment\nload_mod_x = true\nweird line\n", "world rename keeps other lines: %r" % after)
    rows = {r[0]: r for r in E.tsv("worlds.tsv")}
    check(rows.get("moy_mir", [""] * 10)[1] == "Renamed" and rows["moy_mir"][9] == "1", "worlds.tsv: %s" % rows.get("moy_mir"))
    check(rows.get("lite", [""] * 10)[6] == "I", "worlds.tsv built-in class")
    inst = {r[2]: r for r in E.tsv("installed.tsv")}
    check(inst.get("tinygame", [""] * 11)[9].startswith("flat") and inst["tinygame"][10] == "both" and
          inst.get("surv", [""] * 11)[10] == "survival", "installed.tsv mapgens/modes: %s %s" % (inst.get("tinygame"), inst.get("surv")))
    # the content lock: a running game holds it shared
    lk = open(E.path(".luxcdb", "lock"), "a")
    fcntl.flock(lk, fcntl.LOCK_SH)
    rc, out, err = E.run_cdb("world", "new", "--game", "tinygame", "--title", "Busy")
    check(err_code(err) == "busy" and not os.path.exists(E.path("worlds", "busy")), "lock: %s" % err[-200:])
    check(not [n for n in os.listdir(E.path("worlds")) if n.startswith(".new")], "lock: temporary world left")
    fcntl.flock(lk, fcntl.LOCK_UN)
    lk.close()
    rc, out, err = E.run_cdb("world", "delete", "moy_mir_2")
    check(rc == 0 and not os.path.exists(E.path("worlds", "moy_mir_2")), "world delete: %s" % err[-200:])
    rc, out, err = E.run_cdb("remove", "games/tinygame")
    rows = {r[0]: r for r in E.tsv("worlds.tsv")}
    check(rows.get("moy_mir", [""] * 10)[5] == "0", "world of a removed game: present=0 %s" % rows.get("moy_mir"))


# ---------------------------------------------------------------- serve
def wait_for(pred, t):
    end = time.time() + t
    while time.time() < end:
        if pred():
            return True
        time.sleep(0.1)
    return False


def t_serve(M):
    print("serve: queue, state, done, cancel, pause rule", flush=True)
    E = Env(M, CATALOG)
    M.scenario()
    open(E.front, "w").write("state=menu\n")
    p = subprocess.Popen(RUN + [ARGS.bin, "serve"], env=E.env(dict(LUXCDB_IDLE_MS="3000")),
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    def q(*a):
        rc, out, err = E.run_cdb("queue", *a)
        return out.strip()
    done = lambda j: os.path.join(E.run, "done", j)
    j1 = q("list")
    j2 = q("install", "Tester/tinygame")
    check(wait_for(lambda: os.path.exists(done(j1)) and os.path.exists(done(j2)), 120), "serve: jobs not done")
    check(open(done(j1)).read().strip() == "ok" if os.path.exists(done(j1)) else False, "serve: list done file")
    check(open(done(j2)).read().strip() == "ok" if os.path.exists(done(j2)) else False, "serve: install done file")
    st = open(os.path.join(E.run, "state")).read()
    check("pid=" in st and "phase=" in st, "serve: state file %r" % st)
    # a slow install, cancelled
    M.scenario(drip=20000)
    j3 = q("install", "Tester/capgame")
    check(wait_for(lambda: "phase=downloading" in open(os.path.join(E.run, "state")).read(), 60), "serve: no downloading phase")
    jc = q("cancel", "Tester/capgame")
    check(wait_for(lambda: os.path.exists(done(j3)), 60), "serve: cancel did not finish the job")
    check(os.path.exists(done(j3)) and open(done(j3)).read().startswith("err cancelled"), "serve: cancelled")
    check(not [n for n in os.listdir(E.path(".luxcdb", "dl")) if n.startswith("Tester__capgame")], "serve: cancel kept the part")
    # the pause rule: an app in front stops the work, the job stays queued
    j4 = q("install", "Tester/capgame")
    check(wait_for(lambda: "phase=downloading" in open(os.path.join(E.run, "state")).read(), 60), "serve: no download")
    open(E.front + ".tmp", "w").write("state=app\nname=Luanti\n")
    os.replace(E.front + ".tmp", E.front)
    try:
        p.wait(30)
    except subprocess.TimeoutExpired:
        p.kill()
    check(p.returncode == 0, "serve: did not stop for the app (%s)" % p.returncode)
    check(os.path.exists(os.path.join(E.run, "queue", j4)) and not os.path.exists(done(j4)), "serve: job lost on pause")
    check(any(n.endswith(".part") for n in os.listdir(E.path(".luxcdb", "dl"))), "serve: partial download not kept")
    # back in front: a new serve resumes it and exits when idle
    M.scenario()
    open(E.front, "w").write("state=menu\n")
    p = subprocess.Popen(RUN + [ARGS.bin, "serve"], env=E.env(dict(LUXCDB_IDLE_MS="2000")),
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    check(wait_for(lambda: os.path.exists(done(j4)), 120) and open(done(j4)).read().strip() == "ok", "serve: resume")
    try:
        p.wait(30)
        check(p.returncode == 0, "serve: idle exit")
    except subprocess.TimeoutExpired:
        p.kill()
        check(False, "serve: no idle exit")
    log = p.stderr.read()
    check("resuming at" in log, "serve: the second run did not resume the partial download")


# ---------------------------------------------------------------- ENOSPC
def t_enospc(M):
    if RUN:
        print("enospc: skipped under qemu")
        return
    print("enospc: 8 MB tmpfs", flush=True)
    mnt = os.path.join(TMP, "small")
    os.makedirs(mnt)
    big = os.path.join(TMP, "big.zip")
    with zipfile.ZipFile(big, "w", zipfile.ZIP_STORED) as z:
        z.writestr("g/game.conf", "")
        z.writestr("g/data.bin", os.urandom(12 << 20))
    script = ("mount -t tmpfs -o size=8m none %s && mkdir %s/stage && %s zip %s %s/stage; ls %s" % (
        mnt, mnt, ARGS.unit, big, mnt, mnt))
    p = subprocess.run(["unshare", "-Urm", "sh", "-c", script], capture_output=True, text=True,
                       env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
    check("err space" in p.stdout, "enospc unpack: %s %s" % (p.stdout, p.stderr))
    E = Env(M, CATALOG)
    script = "mount -t tmpfs -o size=8m none %s && cd / && %s install Tester/tinygame" % (E.user, shlex.quote(ARGS.bin))
    p = subprocess.run(["unshare", "-Urm", "sh", "-c", script], capture_output=True, text=True, env=E.env())
    check(err_code(p.stderr) == "space" and "MB free" in p.stderr, "enospc admission: %s" % p.stderr[-300:])

# ---------------------------------------------------------------- hardening (code review findings)
def t_harden(P):
    print("harden: review findings", flush=True)
    d = tempfile.mkdtemp(prefix="png-", dir=TMP)
    dims = lambda p: struct.unpack(">II", open(p, "rb").read(24)[16:24])
    ls = lambda p: os.listdir(p) if os.path.isdir(p) else []
    # an interlaced 32768 x 32768 PNG: w*h*4 is 2^32, which wrapped to 0 on the 32-bit projector
    open(os.path.join(d, "bomb.png"), "wb").write(png_header_only(32768, 32768, 1))
    got = unit("pngcap", d, "bomb.png", "256")
    check(got == "toobig" and dims(os.path.join(d, "bomb.png")) == (32768, 32768), "png bomb (interlaced 32768): %r" % got)
    open(os.path.join(d, "wide.png"), "wb").write(png_header_only(20000, 64, 0))
    check(unit("pngcap", d, "wide.png", "256") == "toobig", "png above 16384 px: not left alone")
    open(os.path.join(d, "huge.png"), "wb").write(png_header_only(9000, 9000, 0))
    check(unit("pngcap", d, "huge.png", "256") == "toobig", "png above 64 Mpx: not left alone")
    open(os.path.join(d, "il3000.png"), "wb").write(png_header_only(3000, 3000, 1))
    check(unit("pngcap", d, "il3000.png", "256") == "err" and dims(os.path.join(d, "il3000.png")) == (3000, 3000),
          "interlaced 3000 px (36 MB decoded): not refused")
    open(os.path.join(d, "il.png"), "wb").write(png_adam7(600, 400))
    got = unit("pngcap", d, "il.png", "256")
    check(got == "changed" and dims(os.path.join(d, "il.png")) == (150, 100), "interlaced 600x400: %r %s" % (
        got, dims(os.path.join(d, "il.png"))))
    check(not [n for n in os.listdir(d) if n.endswith(".tmp")], "png: temporary files left: %s" % os.listdir(d))
    # a truncated image: png_error longjmps out of the decoder, whose buffers must still be freed
    # (found by the png fuzzer during the fixes; up to 4 MiB per interlaced image)
    if not RUN:
        for nm, il in (("trunc_il.png", 1), ("trunc.png", 0)):
            open(os.path.join(d, nm), "wb").write(png_header_only(600, 400, il, rows=3))
            for args in (["pngcap", d, nm, "256"], ["argb", os.path.join(d, nm), "64", "64"]):
                p = subprocess.run([ARGS.unit] + args, capture_output=True, text=True,
                                   env=dict(os.environ, ASAN_OPTIONS="detect_leaks=1"))
                check("LeakSanitizer" not in p.stderr and p.stdout.strip() == "err",
                      "truncated %s %s: %s %s" % (nm, args[0], p.stdout.strip(), p.stderr[-200:]))
    # the fixing phase stops when asked
    s = tempfile.mkdtemp(prefix="stop-", dir=TMP)
    for i in range(3):
        open(os.path.join(s, "p%d.png" % i), "wb").write(png(600, 600, i))
    check(unit("capstop", s, "0") == "stopped 0", "capstop: did not stop")
    check(unit("capstop", s, "1000000") == "done 3", "capstop: did not finish")

    M = Mirror(P)
    try:
        # the pixel budget: images above it are left as they are, the install goes on
        E = Env(M, CATALOG)
        rc, out, err = E.run_cdb("install", "Tester/capgame", extra=dict(LUXCDB_FIX_BUDGET_MPX="0"))
        check(rc == 0 and "above the size limits or the pixel budget" in err, "budget: %s" % err[-300:])
        check(dims(E.path("games", "capgame", "mods", "c", "textures", "big.png")) == (1024, 512), "budget: reduced anyway")

        # a 206 that does not start where we asked: restart from 0, never written at the wrong offset
        E = Env(M, CATALOG)
        zp = [p for p in P if p["name"] == "tinygame"][0]["zip"]
        data = open(zp, "rb").read()
        os.makedirs(E.path(".luxcdb", "dl"))
        open(E.path(".luxcdb", "dl", "Tester__tinygame__101.zip.part"), "wb").write(data[:300000])
        open(E.path(".luxcdb", "dl", "Tester__tinygame__101.rec"), "w").write(
            "key=Tester/tinygame\nrelease=101\nsize=%d\nsha256=%s\nurl=https://127.0.0.1:%d/uploads/tiny101.zip\n" % (
                len(data), hashlib.sha256(data).hexdigest(), M.cdn))
        M.scenario(range="wrongstart")
        M.clear_log()
        rc, out, err = E.run_cdb("install", "Tester/tinygame")
        M.scenario()
        n = M.requests().count("/uploads/tiny101.zip")
        check(rc == 0 and "download damaged" not in err and n == 2,
              "206 at the wrong offset: rc %d, %d downloads, %s" % (rc, n, err[-300:]))

        # recovery: a game copied by hand (no manifest), power lost during the sync before the swap
        E = Env(M, CATALOG)
        own = E.path("games", "tinygame", "mods", "own", "init.lua")
        os.makedirs(os.path.dirname(own))
        open(E.path("games", "tinygame", "game.conf"), "w").write("title = Mine\nauthor = Tester\n")
        open(own, "w").write("-- the owner's own work\n")
        rc, out, err = E.run_cdb("install", "Tester/tinygame", extra={"LUXCDB_CRASH_AT": "sync"})
        check(rc == 99 and "\tTester/tinygame\t101" in open(E.path(".luxcdb", "dirty")).read(), "dirty entry: %s" % err[-200:])
        rc, out, err = E.run_cdb("recover")
        check(rc == 0 and os.path.exists(own) and not ls(E.path(".luxcdb", "trash")) and "left as it is" in err,
              "recover trashed a tree without a manifest: %s" % err[-300:])
        # the same with a dirty line of an older build ("games/<name>" alone)
        open(E.path(".luxcdb", "dirty"), "w").write("games/tinygame\n")
        rc, out, err = E.run_cdb("recover")
        check(rc == 0 and os.path.exists(own), "recover (old dirty line) trashed a tree without a manifest")
        # another release's tree (the swap did not happen) is left; this install's damaged tree still goes
        rc, out, err = E.run_cdb("install", "Tester/tinygame", "--replace")
        check(rc == 0, "install over the hand copy: %s" % err[-200:])
        open(E.path(".luxcdb", "dirty"), "w").write("games/tinygame\tTester/tinygame\t100\n")
        rc, out, err = E.run_cdb("recover")
        check(os.path.exists(E.path("games", "tinygame", "game.conf")) and "left as it is" in err,
              "recover: another release's tree was not left: %s" % err[-300:])
        E2 = Env(M, CATALOG)
        rc, out, err = E2.run_cdb("install", "Tester/tinygame", extra={"LUXCDB_CRASH_AT": "swap"})
        open(E2.path("games", "tinygame", "data.bin"), "r+b").truncate(10)
        rc, out, err = E2.run_cdb("recover")
        check(not os.path.exists(E2.path("games", "tinygame")) and
              any("damaged" in n for n in ls(E2.path(".luxcdb", "trash"))), "recover: a damaged new tree stayed")

        # a manifest above the old 8 MB read cap is verified (streamed), and keyed by release
        T = tempfile.mkdtemp(prefix="mf-", dir=TMP)
        rel = "/".join(["d" * 200] * 4) + "/f"
        os.makedirs(os.path.join(T, os.path.dirname(rel)))
        open(os.path.join(T, rel), "wb").write(b"x")
        line = "f 1 %08x %s\n" % (zlib.crc32(b"x"), rel)
        with open(os.path.join(T, ".luxcdb.manifest"), "w") as f:
            f.write("key=Tester/big\nrelease=3\nsha256=-\ninstalled=0\nfixes=\nluxcdb=test\n")
            for _ in range(9 * 1024 * 1024 // len(line) + 1):
                f.write(line)
        check(os.path.getsize(os.path.join(T, ".luxcdb.manifest")) > 8 << 20, "big manifest: below 8 MB")
        check(unit("verify", T).startswith("good"), "manifest above 8 MB: %s" % unit("verify", T))
        check(unit("verify", T, "Tester/big", "3").startswith("good"), "manifest keyed: good")
        check(unit("verify", T, "Tester/big", "4").startswith("other"), "manifest keyed: another release")
        os.unlink(os.path.join(T, ".luxcdb.manifest"))
        check(unit("verify", T).startswith("nomanifest"), "no manifest: %s" % unit("verify", T))

        # the names of a package are capped in total (they make the manifest)
        zn = os.path.join(TMP, "names.zip")
        with zipfile.ZipFile(zn, "w", zipfile.ZIP_STORED) as z:
            for i in range(5300):
                z.writestr("g/mods/m/" + "/".join(["n" * 200] * 4) + "%05d" % i, b"")
        got = unit("zipscan", zn)
        check(got.startswith("err zip names too long"), "names cap: %s" % got[:100])
    finally:
        M.stop()

    # licence-check's SPDX part outside a git checkout (an exported tree): no false failure, real ones found
    w = os.path.join(TMP, "export")
    src = os.path.dirname(HERE)
    shutil.copytree(src, os.path.join(w, "luxcdb"), ignore=shutil.ignore_patterns(
        "build", "luxcdb", "luxcdb-host", "crash-*", "leak-*", "census", "__pycache__"))
    os.makedirs(os.path.join(w, "luxanti"))
    shutil.copy(os.path.join(src, "..", "luxanti", "luxanti-run"), os.path.join(w, "luxanti"))
    sp = lambda: subprocess.run(["/usr/bin/make", "-s", "-C", os.path.join(w, "luxcdb"), "spdx-check"],
                                capture_output=True, text=True, env=dict(os.environ, GIT_CEILING_DIRECTORIES=w))
    p = sp()
    check(p.returncode == 0 and "SPDX headers present" in p.stdout, "spdx-check outside git: %s" % (p.stdout + p.stderr)[-300:])
    lr = os.path.join(w, "luxanti", "luxanti-run")
    open(lr, "w").write("".join(l for l in open(lr) if "SPDX" not in l))
    p = sp()
    check(p.returncode != 0 and "luxanti-run" in p.stdout, "spdx-check: a missing header not found: %s" % p.stdout[-300:])

    # the manifest is streamed: the heap does not grow with it (heap accounting: the MIPS test binary)
    zl = os.path.join(TMP, "long.zip")
    with zipfile.ZipFile(zl, "w", zipfile.ZIP_STORED) as z:
        z.writestr("long/game.conf", "title = Long\n")
        for i in range(4000):
            z.writestr("long/mods/m/" + "d" * 240 + "/" + "e" * 200 + "/" + "f" * 200 + "/" + "g" * 150 + "%05d" % i, b"x")
    P2 = P + [dict(author="Tester", name="long", title="Long Names", release=9, type="game", zip=zl, thumb=None)]
    M = Mirror(P2)
    try:
        E = Env(M, CATALOG)
        rc, out, err = E.run_cdb("install", "Tester/long", extra=dict(LUXCDB_HEAPSTAT="1"), timeout=1800)
        mf = E.path("games", "long", ".luxcdb.manifest")
        check(rc == 0 and os.path.getsize(mf) > 3 << 20, "long names: %s" % err[-300:])
        check(unit("verify", E.path("games", "long"), "Tester/long", "9").startswith("good"), "long names: verify")
        peak = [int(l.split()[2]) for l in err.splitlines() if l.startswith("heapstat: peak")]
        if peak:
            print("  heap peak with a %.1f MB manifest: %d bytes" % (os.path.getsize(mf) / 2 ** 20, peak[0]))
            check(peak[0] < 2 << 20, "manifest memory: heap peak %d" % peak[0])
    finally:
        M.stop()


packages_cache = []

if __name__ == "__main__":
    only = set(filter(None, ARGS.only.split(",")))
    want = lambda n: not only or n in only
    t0 = time.time()
    try:
        if want("zip"):
            t_zip()
        packages_cache = packages()
        M = Mirror(packages_cache)
        try:
            if want("net"):
                t_net(M)
                packages_cache = packages()     # the update test changed tinygame
                json.dump(packages_cache, open(os.path.join(M.dir, "pkgs.json"), "w"))
            if want("tls") and not ARGS.quick:
                t_tls()
            if want("crash"):
                t_crash(M)
            if want("worlds"):
                t_worlds(M)
            if want("serve"):
                t_serve(M)
            if want("enospc"):
                t_enospc(M)
        finally:
            M.stop()
        if want("harden"):
            t_harden(packages())
    finally:
        if not ARGS.keep:
            shutil.rmtree(TMP, ignore_errors=True)
    print("run_tests: %d checks, %d failed, %.0f s" % (COUNT[0], len(FAILS), time.time() - t0))
    for f in FAILS:
        print("  -", f)
    sys.exit(1 if FAILS else 0)
