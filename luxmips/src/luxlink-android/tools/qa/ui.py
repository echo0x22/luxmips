#!/usr/bin/env python3
"""Drive LuxLink on a phone over adb for QA: tap by visible text, screenshot, and check that no
crash, ANR or stray overlay window appeared after each step.

    ui.py tap "Remote" | shot NAME | check | text | back | home | wait S | rotate 0|1|auto
"""
import re, subprocess, sys, time, os
PKG = "org.luxmips.link"
OUT = os.environ.get("QA_OUT", "/tmp")

def sh(*a, check=False, timeout=60):
    try:
        return subprocess.run(["adb", "shell", *a], capture_output=True, text=True, check=check, timeout=timeout).stdout
    except subprocess.TimeoutExpired:
        return ""

def dump():
    for _ in range(3):
        # a screen that never goes idle (an endless animation or redraw) makes the dump hang
        if not sh("uiautomator", "dump", "/sdcard/qa-ui.xml", timeout=20):
            print("UI NEVER IDLE (uiautomator dump timed out)", file=sys.stderr); sh("pkill", "-f", "uiautomator")
        x = sh("cat", "/sdcard/qa-ui.xml")
        if "<hierarchy" in x:
            sh("rm", "-f", "/sdcard/qa-ui.xml")
            return x
        time.sleep(0.5)
    return ""

def nodes(xml):
    for m in re.finditer(r'<node [^>]*?text="([^"]*)"[^>]*?content-desc="([^"]*)"[^>]*?bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"', xml):
        t, d, x1, y1, x2, y2 = m.groups()
        yield t, d, (int(x1) + int(x2)) // 2, (int(y1) + int(y2)) // 2

def size():
    """The screen in pixels as it is turned now (width, height)."""
    m = re.search(r"cur=(\d+)x(\d+)", sh("dumpsys", "window", "displays"))
    return (int(m.group(1)), int(m.group(2))) if m else (1080, 2400)

def swipe(up=True):
    w, h = size()
    a, b = (int(h * 0.72), int(h * 0.36)) if up else (int(h * 0.3), int(h * 0.85))
    sh("input", "swipe", str(w // 2), str(a), str(w // 2), str(b), "300")

def find(label, exact=False):
    for t, d, x, y in nodes(dump()):
        for s in (t, d):
            if s and ((s == label) if exact else (label in s)):
                return x, y
    return None

def ours():
    """True while one of LuxLink's own screens is in front (never scroll someone else's screen)."""
    return PKG in "".join(l for l in sh("dumpsys", "activity", "activities").splitlines() if "topResumedActivity" in l)

def tap(label, exact=False):
    """Tap the first view showing [label]; scroll down (then back up) to find it."""
    for i in range(7):
        p = find(label, exact)
        if p:
            sh("input", "tap", str(p[0]), str(p[1])); time.sleep(1.2); return True
        if not ours(): break
        swipe(up=i < 4)
        time.sleep(0.6)
    print("NOT FOUND:", label, file=sys.stderr)
    return False

def texts():
    return [t for t, d, x, y in nodes(dump()) if t]

def check(step):
    crash = subprocess.run(["adb", "logcat", "-b", "crash", "-d"], capture_output=True, text=True).stdout
    fatal = [l for l in crash.splitlines() if "FATAL" in l or "AndroidRuntime" in l]
    anr = sh("dumpsys", "activity", "processes")
    anr_hit = PKG in anr and "notResponding=true" in anr
    win = sh("dumpsys", "window", "windows")
    overlays = [l.strip() for l in win.splitlines() if "LuxLink mini remote" in l or "LuxLink close target" in l]
    dialog = [t for t in texts() if "keeps stopping" in t or "isn't responding" in t or "не отвечает" in t and "Пульт" not in t]
    ok = not fatal and not anr_hit and not dialog
    print("%-34s %s%s%s%s" % (step, "ok" if ok else "PROBLEM", " crash:" + fatal[0][:160] if fatal else "",
                              " ANR" if anr_hit else "", " dialog:" + dialog[0] if dialog else ""), "overlays=%d" % len(set(overlays)))
    if fatal:
        print("\n".join(fatal[:30]))
        subprocess.run(["adb", "logcat", "-b", "crash", "-c"])
    return ok

def shot(name):
    with open(os.path.join(OUT, name + ".png"), "wb") as f:
        f.write(subprocess.run(["adb", "exec-out", "screencap", "-p"], capture_output=True).stdout)

if __name__ == "__main__":
    a = sys.argv[1:]
    while a:
        c = a.pop(0)
        if c == "tap": tap(a.pop(0))
        elif c == "tapx": tap(a.pop(0), exact=True)
        elif c == "shot": shot(a.pop(0))
        elif c == "check": check(a.pop(0) if a and not a[0] in ("tap", "tapx", "shot", "check", "back", "home", "wait", "text", "rotate", "key") else "")
        elif c == "back": sh("input", "keyevent", "KEYCODE_BACK"); time.sleep(1)
        elif c == "home": sh("input", "keyevent", "KEYCODE_HOME"); time.sleep(1)
        elif c == "key": sh("input", "keyevent", a.pop(0)); time.sleep(0.5)
        elif c == "wait": time.sleep(float(a.pop(0)))
        elif c == "text": print(texts())
        elif c == "down":
            if ours(): swipe(True); time.sleep(0.8)
        elif c == "up":
            if ours(): swipe(False); time.sleep(0.8)
        elif c == "rotate":
            r = a.pop(0)
            if r == "auto": sh("settings", "put", "system", "accelerometer_rotation", "1")
            else: sh("settings", "put", "system", "accelerometer_rotation", "0"); sh("settings", "put", "system", "user_rotation", r)
            time.sleep(1.5)
