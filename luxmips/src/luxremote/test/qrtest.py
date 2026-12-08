#!/usr/bin/env python3
"""The page's QR encoder (web/index.html, "QR code" section) against ../luxterm/qrcodegen.c, bit for bit:
every text length from 1 to 140 bytes at both error correction levels with each of the 8 masks and the
automatic choice, and 3000 pairing links. Needs node and a C compiler.

    python3 test/qrtest.py          (from luxmips/src/luxremote; also `make qr-test`)
"""
import os, random, re, string, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NODE = """const enc = new TextEncoder(), fs = require("fs");
const qrEncode = new Function("enc", fs.readFileSync(process.argv[2], "utf8") + "\\nreturn qrEncode;")(enc);
console.log(fs.readFileSync(0, "utf8").split("\\n").filter(l => l).map(l => { const m = /^(\\S) (-?\\d+) (.*)$/.exec(l);
  const q = qrEncode(m[3], m[1], +m[2] < 0 ? null : +m[2]); return q ? q.n + " " + Array.from(q.m).join("") : "-"; }).join("\\n"));
"""


def page_qr_js():
    """the encoder's source, as it is in the page"""
    page = open(os.path.join(HERE, "web", "index.html"), encoding="utf-8").read()
    return re.search(r"/\* -+ QR code \*/\n(.*?)\n/\* -+ add a phone \*/", page, re.S).group(1)


def build_ref(tmp):
    """the reference: qrcodegen.c behind test/qrref.c ("LEVEL MASK TEXT" lines in, "SIZE BITS" lines out)"""
    ref = os.path.join(tmp, "qrref")
    lux = os.path.join(HERE, "..", "luxterm")
    subprocess.run([os.environ.get("CC", "cc"), "-O1", "-I", lux, "-o", ref, os.path.join(HERE, "test", "qrref.c"),
                    os.path.join(lux, "qrcodegen.c")], check=True)
    return ref


def reference(ref, lines):
    return subprocess.run([ref], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True).stdout.split("\n")[:len(lines)]


def main():
    random.seed(7)
    tok = lambda: "".join(random.choice(string.ascii_letters + string.digits + "-_") for _ in range(22))
    lines = []
    for n in range(1, 141):
        text = ("http://luxmips.local:8320/#t=" + tok() + "".join(random.choice(string.ascii_lowercase + "./:-") for _ in range(140)))[:n]
        if n < 8:
            text = "h" * n              # (lower case: qrcodegen would pack digits or capitals in another mode)
        lines += ["%s %d %s" % (lvl, mask, text) for lvl in "ML" for mask in range(-1, 8)]
    for _ in range(3000):
        host = random.choice(["luxmips.local", "192.168.%d.%d" % (random.randrange(256), random.randrange(256)),
                              "10.0.0.%d" % random.randrange(256), "projector-in-the-living-room.local"])
        lines += ["%s -1 http://%s:%d/#t=%s" % (lvl, host, random.choice([8320, 80, 18320, 65535]), tok()) for lvl in "ML"]
    lines.append("M -1 http://проектор.local:8320/#t=" + tok())
    with tempfile.TemporaryDirectory() as tmp:
        open(os.path.join(tmp, "qr.js"), "w", encoding="utf-8").write(page_qr_js())
        open(os.path.join(tmp, "run.js"), "w").write(NODE)
        want = reference(build_ref(tmp), lines)
        got = subprocess.run(["node", os.path.join(tmp, "run.js"), os.path.join(tmp, "qr.js")], input="\n".join(lines) + "\n",
                             capture_output=True, text=True, check=True).stdout.split("\n")[:len(lines)]
    bad = [i for i in range(len(lines)) if want[i] != got[i]]
    sizes = sorted({int(w.split()[0]) for w in want if w != "-"})
    print("%d texts: %d differ; %d too long for versions 1-6 in both; sizes %s" % (len(lines), len(bad), want.count("-"), sizes))
    for i in bad[:5]:
        print("  differs:", lines[i][:90])
    sys.exit(1 if bad or len(got) != len(lines) else 0)


if __name__ == "__main__":
    main()
