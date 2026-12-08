#!/usr/bin/env python3
"""Settings > Network > details: the QR carries luxremote's pairing token, the token is never
drawn as text or logged, the plain address is the fallback, and only a held OK runs
`luxremote --rotate` (a stub in the simulated root), exactly once."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess

from PIL import Image, ImageChops

src = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("directory", type=Path)
parser.add_argument("--sim", type=Path, default=src / "luxmenu-sim")
parser.add_argument("--matrix", type=Path, default=src / "build/qr-matrix")
args = parser.parse_args()
work = args.directory.resolve()
work.mkdir(exist_ok=True, parents=True)
env = dict(os.environ, LUXMENU_TIME="2026-11-16 21:47")

PLAIN = "http://luxmips.local/"
TOKEN_A = "AbCdEfGhIjKlMnOpQrSt_-"       # 22 of [A-Za-z0-9_-]
TOKEN_B = "0123456789-_zyxwvutsrq"
# phone_qr(url, 1104, 404, 224) in wifi_info_draw(); the notice box of corner_box()
QR_CX, QR_CY, QR_SIZE = 1104, 404, 224
HINT_BOX = (740, 594, 1220, 636)
NOTICE_BOX = (600, 640, 1220, 688)
# Home -> Settings (opens on Display) -> Network -> its rows -> "Network details & Phone QR"
# (no wpa_supplicant in this root: the list is Rescan, Details)
OPEN = ["wait 1300", "key menu", "wait 500", "key up", "wait 300", "key ok", "wait 300", "key down", "key ok", "wait 1200"]
STUB = """#!/bin/sh
# luxremote for the simulated root: counts its calls; "--rotate" installs the next token as
# luxremote does (temporary file, then rename)
root=$(cd "$(dirname "$0")/../../.." && pwd)
echo "$*" >> "$root/run/luxremote.calls"
[ -f "$root/run/next-token" ] || exit 1
printf 'http://luxmips.local:8320/#t=%s\\n' "$(cat "$root/run/next-token")" > "$root/run/luxremote.url.tmp"
mv "$root/run/luxremote.url.tmp" "$root/run/luxremote.url"
"""


def matrix(text):
    rows = subprocess.run([args.matrix, text], check=True, capture_output=True, text=True).stdout.split()
    assert rows and all(len(r) == len(rows) for r in rows), text
    return rows


def geometry(n):
    scale = QR_SIZE // (n + 8)
    return scale, QR_CX - n * scale // 2, QR_CY - n * scale // 2


def qr_box(n):
    scale, x0, y0 = geometry(n)
    return (x0 - 4 * scale, y0 - 4 * scale, x0 + (n + 4) * scale, y0 + (n + 4) * scale)


def shows(image, text):
    """The screenshot's modules are exactly the encoder's for this text, on a light quiet zone."""
    want = matrix(text)
    n = len(want)
    scale, x0, y0 = geometry(n)
    px = image.load()
    box = qr_box(n)
    if any(px[x, y][0] < 128 for x, y in ((box[0] + 2, box[1] + 2), (box[2] - 3, box[3] - 3), (box[0] + 2, box[3] - 3))):
        return False
    return all((px[x0 + x * scale + scale // 2, y0 + y * scale + scale // 2][0] < 128) == (want[y][x] == "1")
               for y in range(n) for x in range(n))


def decoded(path):
    if not shutil.which("zbarimg"):
        return None
    out = subprocess.run(["zbarimg", "-q", "--raw", path], capture_output=True, text=True).stdout.split()
    return out[0] if out else ""


def outside(image, box):
    copy = image.copy()
    copy.paste((0, 0, 0), box)
    return copy


def changed(one, two):
    """Where two shots taken at different times differ by more than the background's slow drift."""
    return ImageChops.difference(one, two).point(lambda v: 255 if v > 40 else 0).getbbox()


def run(name, url_line=None, next_token=None, stub=True, keys=()):
    root, out = work / name / "root", work / name
    out.mkdir(exist_ok=True, parents=True)
    subprocess.run(["sh", src / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
    if url_line is not None:
        (root / "run/luxremote.url").write_text(url_line)
        (root / "run/luxremote.url").chmod(0o600)
    if next_token:
        (root / "run/next-token").write_text(next_token)
    if stub:
        exe = root / "usr/local/bin/luxremote"
        exe.write_text(STUB)
        exe.chmod(0o755)
    script = out / "script.txt"
    script.write_text("\n".join([*OPEN, "shot details", *keys]) + "\n")
    proc = subprocess.run([args.sim.resolve(), "--root", root, "--script", script, "--out", out, "--verify"],
                          cwd=src, env=env, capture_output=True, text=True, timeout=120)
    assert proc.returncode == 0, (name, proc.stdout + proc.stderr)
    log = proc.stdout + proc.stderr
    calls = root / "run/luxremote.calls"
    # the token stays in luxremote's own files: not in the log, not in anything the menu wrote
    for token in (TOKEN_A, TOKEN_B):
        assert token not in log, name
        for path in root.rglob("*"):
            if path.is_file() and not path.is_symlink() and path.name not in ("luxremote.url", "next-token") \
                    and root / "usr/share" not in path.parents:
                assert token.encode() not in path.read_bytes(), (name, path)
    shots = {p.stem: Image.open(p).convert("RGB") for p in out.glob("*.png")}
    return shots, calls.read_text().splitlines() if calls.exists() else [], out


def url(token):
    return f"http://luxmips.local:8320/#t={token}\n"


with_a = PLAIN + "#t=" + TOKEN_A
with_b = PLAIN + "#t=" + TOKEN_B
box = qr_box(len(matrix(with_a)))
assert box == qr_box(len(matrix(with_b)))

# 1. the code carries the token; nothing else on the screen depends on it
a, calls, out_a = run("token-a", url(TOKEN_A))
assert shows(a["details"], with_a) and not shows(a["details"], PLAIN) and not calls
found = decoded(out_a / "details.png")
assert found in (None, with_a), found
b, calls, _ = run("token-b", url(TOKEN_B))
assert shows(b["details"], with_b) and not calls
assert ImageChops.difference(outside(a["details"], box), outside(b["details"], box)).getbbox() is None, \
    "something outside the QR depends on the token"
print("token: QR matches the encoder" + (" and zbarimg" if found else "") + "; no other pixel depends on the token", flush=True)

# 2. no file (the remote is off): the plain address, no hint, OK is the old short press at once
off, calls, out_off = run("off", None, keys=["key ok 2600", "wait 600", "shot after-ok"])
assert shows(off["details"], PLAIN) and not calls
assert decoded(out_off / "details.png") in (None, PLAIN)
plain_box = qr_box(len(matrix(PLAIN)))
union = (min(box[0], plain_box[0]), min(box[1], plain_box[1]), max(box[2], plain_box[2]), max(box[3], plain_box[3]))
hint = ImageChops.difference(outside(a["details"], union), outside(off["details"], union)).getbbox()
assert hint and hint[0] >= HINT_BOX[0] and hint[1] >= HINT_BOX[1] and hint[2] <= HINT_BOX[2] and hint[3] <= HINT_BOX[3], hint
assert not shows(off["after-ok"], PLAIN), "OK left the details screen as before"
# a file without a valid token: still the plain address
for name, line in (("short", url(TOKEN_A[:-1])), ("long", url(TOKEN_A + "x")), ("bad-char", url(TOKEN_A[:-1] + "!")),
                   ("no-token", "http://luxmips.local:8320/\n"), ("empty", "")):
    bad, calls, _ = run("invalid-" + name, line)
    assert shows(bad["details"], PLAIN) and not calls, name
print("fallback: plain address without the file and for 5 invalid tokens; no hint when the remote is off", flush=True)

# 3. a short OK and BACK leave the screen as before and rotate nothing
tap, calls, _ = run("tap", url(TOKEN_A), TOKEN_B, keys=["key ok", "wait 2600", "set pairwait 500", "wait 1200", "shot after"])
assert not calls and not shows(tap["after"], with_a) and not shows(tap["after"], with_b)
back, calls, _ = run("back", url(TOKEN_A), TOKEN_B, keys=["key back", "wait 2600", "set pairwait 500", "wait 1200", "shot after"])
assert not calls and not shows(back["after"], with_a) and not shows(back["after"], with_b)
# almost long enough is still a short press
near, calls, _ = run("near", url(TOKEN_A), TOKEN_B, keys=["key ok 1900", "set pairwait 500", "wait 1200", "shot after"])
assert not calls and not shows(near["after"], with_a)

# 4. OK held: one rotate, the notice, and the code follows the new file
held, calls, out_held = run("hold", url(TOKEN_A), TOKEN_B,
                            keys=["key ok 3200", "set pairwait 3000", "wait 700", "shot after", "wait 5000", "shot settled"])
assert calls == ["--rotate"], calls
assert shows(held["details"], with_a) and shows(held["after"], with_b) and shows(held["settled"], with_b)
assert decoded(out_held / "after.png") in (None, with_b)
assert changed(held["details"].crop(NOTICE_BOX), held["after"].crop(NOTICE_BOX)), "no notice"
assert changed(outside(held["details"], box), outside(held["settled"], box)) is None, "the screen did not settle back"
# the helper fails: one call, the old code stays, a notice says so
fail, calls, _ = run("hold-fail", url(TOKEN_A), None, keys=["key ok 2600", "set pairwait 3000", "wait 700", "shot after"])
assert calls == ["--rotate"] and shows(fail["after"], with_a)
assert changed(fail["details"].crop(NOTICE_BOX), fail["after"].crop(NOTICE_BOX)), "no notice"
assert changed(fail["after"].crop(NOTICE_BOX), held["after"].crop(NOTICE_BOX)), "the same notice for success and failure"
# the remote is off: holding OK runs nothing
none, calls, _ = run("hold-off", None, TOKEN_B, keys=["key ok 3200", "set pairwait 500", "wait 700", "shot after"])
assert not calls
print("hold: one rotate per hold, notice shown, QR follows the new token; short OK, BACK and a 1.9 s press rotate nothing")
