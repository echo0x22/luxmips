#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The air mouse (Laser and Pointer) and the game pad's GYRO against simulated hand-held motion: the
real page in headless Chrome (playwright), DevTools virtual sensors (gyroscope, accelerometer,
relative orientation) fed from test/motionsim.py at about 250 Hz, against luxremote-host (its
lines for the menu in the LR_CTL FIFO, its input events on stderr). The page's output is scored
against the simulated hand: the ideal dot follows the aim's yaw and pitch from the press on, with
the page's mapping (W = 576/speed degrees across, 16:9, edges that follow the phone).

    make gyro-test                    (unshare -rn with an address on dummy0; or, in such a namespace:)
    python3 test/gyrotest.py [--full] [--only probe,laser,...] [-v]

Default: the quick set (a few minutes). --full adds every trace in every grip and both modes, as a
report (the limits are checked in the five grips where the phone alone can tell the twist axis).
Needs Python playwright with Google Chrome and numpy; one IPv4 address that is not loopback.
"""
import argparse, json, math, os, shutil, sys, tempfile, threading, time
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wsclient                                    # noqa: E402
from wsclient import check, Server, PORT          # noqa: E402
from lrclient import Client                       # noqa: E402
import motionsim                                  # noqa: E402
from playwright.sync_api import sync_playwright   # noqa: E402

SENSORS = ["accelerometer", "linear-acceleration", "gyroscope", "gravity", "relative-orientation", "absolute-orientation"]
ANDROID_UA = ("Mozilla/5.0 (Linux; Android 16; Pixel 9) AppleWebKit/537.36 (KHTML, like Gecko) "
              "Chrome/158.0.0.0 Mobile Safari/537.36")
SPEED = 16                                        # the page's default speed: the picture spans 36 deg
FIVE = ("flat", "tilt25", "couch45", "upright85", "landscape25")
VERBOSE = False
RESULTS = []

INSTR = """(() => {
  if (window.__sent) return true;
  window.__sent = []; window.__dm = []; window.__down = []; window.__up = [];
  const s0 = send, T = () => performance.timeOrigin + performance.now();
  window.send = c => { if (!/^p /.test(c)) __sent.push([T(), c]); return s0(c); };
  addEventListener('devicemotion', e => __dm.push(performance.timeOrigin + e.timeStamp));
  const cl = document.querySelector('#clutch');
  cl.addEventListener('pointerdown', e => __down.push(performance.timeOrigin + e.timeStamp), true);
  cl.addEventListener('pointerup', e => __up.push(performance.timeOrigin + e.timeStamp), true);
  return true; })()"""


def say(what, rec):
    RESULTS.append(dict(what=what, **rec))
    if VERBOSE:
        print("     ", what, json.dumps(rec), flush=True)


class Fifo:
    """the menu's end of /run/luxmenu.ctl (LR_CTL): (time, line)"""
    def __init__(self, path):
        os.mkfifo(path)
        self.lines = []
        threading.Thread(target=self._read, args=(path,), daemon=True).start()

    def _read(self, path):
        fd = os.open(path, os.O_RDWR)              # held read-write like the menu: no EOF between writers
        buf = b""
        while True:
            buf += os.read(fd, 4096)
            while b"\n" in buf:
                ln, buf = buf.split(b"\n", 1)
                self.lines.append((time.time(), ln.decode()))

    def since(self, t):
        return [ln for tt, ln in list(self.lines) if tt >= t]


def push(cdp, tr, tt, rest=False):
    gyro, acc, q = tr.sample(tt, rest)
    cdp.send("Emulation.setSensorOverrideReadings", {"type": "gyroscope", "reading": {"xyz": {"x": gyro[0], "y": gyro[1], "z": gyro[2]}}})
    cdp.send("Emulation.setSensorOverrideReadings", {"type": "accelerometer", "reading": {"xyz": {"x": acc[0], "y": acc[1], "z": acc[2]}}})
    cdp.send("Emulation.setSensorOverrideReadings", {"type": "relative-orientation", "reading": {"quaternion": {"x": q[1], "y": q[2], "z": q[3], "w": q[0]}}})


def hold_pose(cdp, tr, tt, secs, until=None):
    """the phone held still in the pose of time tt for secs (or until until() is true)"""
    end = time.time() + secs
    while time.time() < end:
        push(cdp, tr, tt, rest=True)
        if until and until():
            return True
        time.sleep(0.004)
    return False


class Lab:
    def __init__(self, p, srv, fifo, name, ip):
        self.p, self.srv, self.fifo, self.name, self.ip = p, srv, fifo, name, ip
        args = ["--no-sandbox", "--host-resolver-rules=MAP %s %s" % (name, ip),
                "--unsafely-treat-insecure-origin-as-secure=http://%s:%d,http://%s:%d" % (name, PORT, ip, PORT)]
        self.browser = p.chromium.launch(channel="chrome", headless=True, args=args)
        self.errors = []

    def page(self, tr, landscape=False):
        vp = {"width": 844, "height": 390} if landscape else {"width": 390, "height": 844}
        ctx = self.browser.new_context(locale="en-US", viewport=vp, has_touch=True, is_mobile=True, user_agent=ANDROID_UA)
        page = ctx.new_page()
        page.on("pageerror", lambda e: self.errors.append(str(e)))
        cdp = ctx.new_cdp_session(page)
        for t in SENSORS:
            cdp.send("Emulation.setSensorOverrideEnabled", {"enabled": True, "type": t,
                                                             "metadata": {"available": True, "minimumFrequency": 1, "maximumFrequency": 200}})
        if landscape:
            cdp.send("Emulation.setDeviceMetricsOverride", {"width": 844, "height": 390, "deviceScaleFactor": 3, "mobile": True,
                                                            "screenOrientation": {"type": "landscapePrimary", "angle": 90}})
        push(cdp, tr, 0.0, rest=True)
        cdp.send("Emulation.setSensorOverrideReadings", {"type": "linear-acceleration", "reading": {"xyz": {"x": 0, "y": 0, "z": 0}}})
        page.goto("http://%s:%d/#t=%s" % (self.name, PORT, self.srv.token))
        page.wait_for_function("S.authed === true", timeout=8000)
        return ctx, page, cdp

    def air(self, tr, mode, enable=True):
        """a page on Touch › Air mouse in this mode; motion enabled with a click on Center"""
        ctx, page, cdp = self.page(tr, landscape=tr.angle == 90)
        page.evaluate("show('touch'); tpMode('air')")
        page.click("#airmode button[data-am=%s]" % mode)
        page.evaluate(INSTR)
        if enable:
            page.click("#recenter")
            ok = hold_pose(cdp, tr, 0.0, 4.0, lambda: page.evaluate("motion.state") == "ok")
            assert ok, "motion did not come on: %s" % page.evaluate("motion.state")
        return ctx, page, cdp

    def run(self, tr, mode, t_engage=0.6, settle=1.2, release=None):
        """the trace on the page: pressed at t_engage, released at the end (or at release)"""
        ctx, page, cdp = self.air(tr, mode)
        hold_pose(cdp, tr, 0.0, settle)
        page.evaluate("__sent.length = 0; __dm.length = 0; __down.length = 0; __up.length = 0")
        mark, t0 = self.srv.mark(), time.time()
        engaged = released = None
        while True:
            tt = time.time() - t0
            if tt > tr.T or (release and tt > release):
                break
            push(cdp, tr, tt)
            if engaged is None and tt >= t_engage:
                page.dispatch_event("#clutch", "pointerdown", {"pointerId": 7, "isPrimary": True, "pointerType": "touch"})
                engaged = time.time() - t0
            time.sleep(0.003)
        page.dispatch_event("#clutch", "pointerup", {"pointerId": 7, "isPrimary": True, "pointerType": "touch"})
        released = time.time() - t0
        hold_pose(cdp, tr, tr.T, 0.35)
        rec = {"scen": tr.name, "grip": tr.grip, "mode": mode, "t0": t0,
               "sent": [(t / 1000 - t0, c) for t, c in page.evaluate("__sent")],
               "dm": [t / 1000 - t0 for t in page.evaluate("__dm")],
               "down": [t / 1000 - t0 for t in page.evaluate("__down")], "up": [t / 1000 - t0 for t in page.evaluate("__up")],
               "engaged": engaged, "released": released,
               "fifo": [(t - t0, ln) for t, ln in list(self.fifo.lines) if t >= t0],
               "uinput": [ln for ln in self.srv.events(mark)]}
        ctx.close()
        return rec

    def close(self):
        self.browser.close()


# ---------------------------------------------------------------- scoring
def laser_pos(rec):
    return [(t, int(c.split()[1]), int(c.split()[2])) for t, c in rec["sent"] if c.startswith("laser ") and c != "laser off"]


def ideal_laser(tr, te, speed=SPEED):
    """the dot (X, Y 0..10000) the simulated hand asks for from the press on: the page's mapping, edges
    that follow; X grows to the right (motionsim's yaw grows to the left), Y down (pitch up)"""
    W = math.radians(min(110, max(14, 576 / speed)))
    tw = math.tan(W / 2)
    th = tw * 9 / 16
    hh = math.atan(th)
    i0 = tr.idx(te)
    y0, p0 = tr.yaw[i0], tr.pitch[i0]
    n = len(tr.t)
    X, Y = np.full(n, 5000.0), np.full(n, 5000.0)
    yo = eo = 0.0
    for i in range(i0, n):
        a = -math.radians(tr.yaw[i] - y0) - yo
        e = math.radians(tr.pitch[i] - p0) - eo
        if a > W / 2:
            yo += a - W / 2
            a = W / 2
        elif a < -W / 2:
            yo += a + W / 2
            a = -W / 2
        if e > hh:
            eo += e - hh
            e = hh
        elif e < -hh:
            eo += e + hh
            e = -hh
        X[i] = 10000 * (0.5 + math.tan(a) / (2 * tw))
        Y[i] = 10000 * (0.5 - math.tan(e) / (2 * th))
    return X, Y


def steps(points, grid):
    """the last value sent at each grid time (a step function); NaN before the first"""
    t = np.array([p[0] for p in points])
    v = np.array([p[1] for p in points], dtype=float)
    j = np.searchsorted(t, grid, side="right") - 1
    return np.where(j >= 0, v[np.clip(j, 0, None)], np.nan)


def score_laser(rec, tr):
    """in picture pixels (1280 x 720): the best lag, gains and cross terms after it, errors"""
    pos = laser_pos(rec)
    te, tend = rec["engaged"], min(rec["released"], tr.T)
    X, Y = ideal_laser(tr, te)
    grid = np.arange(te + 0.06, tend - 0.01, 0.001)
    ox = steps([(t, x * 0.128) for t, x, y in pos], grid)
    oy = steps([(t, y * 0.072) for t, x, y in pos], grid)
    ok = ~np.isnan(ox)
    grid, ox, oy = grid[ok], ox[ok], oy[ok]
    best = None
    for lag in range(0, 201):
        ix = np.interp(grid - lag / 1000, tr.t, X) * 0.128
        iy = np.interp(grid - lag / 1000, tr.t, Y) * 0.072
        e = np.mean((ox - ix) ** 2 + (oy - iy) ** 2)
        if best is None or e < best[1]:
            best = (lag, e, ix, iy)
    lag, _, ix, iy = best
    box = np.ones(100) / 100                            # 100 ms: what the dot does slower than the hand's tremor
    sx, sy = np.convolve(ox - ix, box, "same")[100:-100], np.convolve(oy - iy, box, "same")[100:-100]
    out = {"n": len(pos), "lag_ms": lag, "max_err_px": round(float(np.max(np.hypot(ox - ix, oy - iy))), 1),
           "rms_err_px": round(float(np.sqrt(np.mean((ox - ix) ** 2 + (oy - iy) ** 2))), 1),
           "max_slow_err_px": round(float(np.max(np.hypot(sx, sy))), 1) if len(sx) else None}
    A = np.stack([ix, iy, np.ones(len(ix))], axis=1)
    if np.ptp(ix) > 40:
        out["x_gain"], out["x_cross"] = [round(float(v), 3) for v in np.linalg.lstsq(A, ox, rcond=None)[0][:2]]
    if np.ptp(iy) > 40:
        cy = np.linalg.lstsq(A, oy, rcond=None)[0]
        out["y_cross"], out["y_gain"] = round(float(cy[0]), 3), round(float(cy[1]), 3)
    out["_grid"], out["_o"], out["_i"] = grid, (ox, oy), (ix, iy)
    return out


def band_ratio(grid, o, i, lo=4.0, hi=15.0):
    """the lo..hi Hz part of the output over that of the input (RMS ratio)"""
    w = np.hanning(len(grid))
    f = np.fft.rfftfreq(len(grid), 0.001)
    sel = (f >= lo) & (f <= hi)

    def p(v):
        v = v - np.polyval(np.polyfit(grid, v, 1), grid)
        return np.sum(np.abs(np.fft.rfft(v * w))[sel] ** 2)
    return math.sqrt(p(o) / p(i))


def m_sum(rec, t_from=-1.0, t_to=1e9):
    dx = dy = 0
    path = [(0, 0)]
    for t, c in rec["sent"]:
        if c.startswith("m ") and t_from <= t <= t_to:
            _, a, b = c.split()
            dx += int(a)
            dy += int(b)
            path.append((dx, dy))
    return dx, dy, path


def public(s):
    return {k: v for k, v in s.items() if not k.startswith("_")}


# ---------------------------------------------------------------- the checks
def probe(lab):
    """1 rad/s about device x, y and z (flat on the table: x = pitch up, z = turn left, y = a twist
    about the line of sight), in both modes"""
    rate = math.degrees(1.0)
    turn = motionsim.ramp(rate, 1.0, 1.15)            # 8.6 deg in 0.15 s
    hold = lambda t: 0.0
    axes = {"x": dict(pitch=turn, yaw=hold), "z": dict(yaw=turn, pitch=hold), "y": dict(yaw=hold, pitch=hold, roll=turn)}
    res = {}
    for mode in ("laser", "rel"):
        for ax, kw in axes.items():
            tr = motionsim.Trace("probe-" + ax, 2.0, grip="flat", tremor=False, **kw)
            rec = lab.run(tr, mode, t_engage=0.6)
            if mode == "laser":
                pos = laser_pos(rec)
                d = (pos[-1][1] - pos[0][1], pos[-1][2] - pos[0][2]) if pos else (0, 0)
            else:
                d = m_sum(rec)[:2]
            res[(mode, ax)] = d
            say("probe", {"mode": mode, "axis": ax, "dX,dY" if mode == "laser" else "dx,dy": d})
    lx, lz, ly = res[("laser", "x")], res[("laser", "z")], res[("laser", "y")]
    check(lx[1] < -2000 and abs(lx[0]) < 100, "laser, 1 rad/s about device x (pitch up): the dot goes up (dX, dY = %s)" % (lx,))
    check(lz[0] < -1500 and abs(lz[1]) < 100, "laser, 1 rad/s about device z (turn left): the dot goes left (%s)" % (lz,))
    check(abs(ly[0]) < 100 and abs(ly[1]) < 100, "laser, 1 rad/s about device y (a twist): the dot stays (%s)" % (ly,))
    px, pz, py = res[("rel", "x")], res[("rel", "z")], res[("rel", "y")]
    check(px[1] < -100 and abs(px[0]) < 10, "pointer, pitch up: the pointer goes up (dx, dy = %s)" % (px,))
    check(pz[0] < -100 and abs(pz[1]) < 10, "pointer, turn left: the pointer goes left (%s)" % (pz,))
    check(abs(py[0]) <= 3 and abs(py[1]) <= 3, "pointer, a twist: the pointer stays (%s)" % (py,))


def laser_grips(lab, grips, scen="circle", tremor=True):
    for g in grips:
        # the twist: with a gyroscope that has no bias, so that the check sees what the twist does
        # (the bias's slow drift is the same with or without it: see laser_tremor's drift)
        tr = motionsim.S(scen, grip=g, tremor=tremor, **({"bias_dps": (0, 0, 0)} if scen == "roll90" else {}))
        s = score_laser(lab.run(tr, "laser"), tr)
        say("laser " + scen + ("" if tremor else " (no tremor)"), dict(grip=g, **public(s)))
        if scen == "circle" and g in FIVE:
            check(0.95 <= s.get("x_gain", 0) <= 1.05 and 0.95 <= s.get("y_gain", 0) <= 1.05 and
                  abs(s.get("x_cross", 9)) <= 0.05 and abs(s.get("y_cross", 9)) <= 0.05,
                  "laser, circle, %s grip: gain x %.3f y %.3f, cross %.3f %.3f (after a lag of %d ms)" %
                  (g, s.get("x_gain", 0), s.get("y_gain", 0), s.get("x_cross", 9), s.get("y_cross", 9), s["lag_ms"]))
            check(s["lag_ms"] <= 35, "laser, circle, %s grip: lag %d ms (limit 35)" % (g, s["lag_ms"]))
        elif scen == "roll90" and g in FIVE and not tremor:
            check(s["max_err_px"] <= 12.8, "laser, a 90 deg twist in the hand, %s grip: the dot stays within %.1f px (limit 1 %% of the width)" % (g, s["max_err_px"]))
        elif scen == "roll90" and g in FIVE:
            # The press makes the aim horizontal; the simulated forearm (the twist's axis) is pitched by the
            # hand's wander at that moment (~0.25 deg), so a 90 deg twist sweeps that cone: ~12 px.
            check(s["max_slow_err_px"] <= 19.2, "laser, the same twist with the hand's tremor and wander, %s grip: within %.1f px "
                  "(limit 1.5 %% of the width: the press-time cone of the wander; tremor left out: %.1f px with it)" % (g, s["max_slow_err_px"], s["max_err_px"]))


def laser_flick(lab):
    tr = motionsim.S("flick")
    s = score_laser(lab.run(tr, "laser"), tr)
    say("laser flick", public(s))
    check(s["lag_ms"] <= 25, "laser, a fast flick (20 deg in 0.15 s): lag %d ms (limit 25)" % s["lag_ms"])


def laser_tremor(lab):
    tr = motionsim.S("still")
    s = score_laser(lab.run(tr, "laser"), tr)
    rx_ = band_ratio(s["_grid"], s["_o"][0], s["_i"][0])
    ry_ = band_ratio(s["_grid"], s["_o"][1], s["_i"][1])
    drift = [round(float(np.polyfit(s["_grid"], s["_o"][k] - s["_i"][k], 1)[0]), 1) for k in (0, 1)]
    say("laser tremor", dict(ratio_x=round(rx_, 2), ratio_y=round(ry_, 2), drift_px_per_s=drift, **public(s)))
    check(rx_ <= 0.5 and ry_ <= 0.5, "laser at rest in the hand: the 4-15 Hz tremor is %.0f %% / %.0f %% of the hand's (limit 50 %%)" % (rx_ * 100, ry_ * 100))


def laser_edges(lab):
    """40 deg left and back, past the picture's left edge (no tremor: the edge is exact)"""
    tr = motionsim.S("bigpan", tremor=False)
    rec = lab.run(tr, "laser")
    s = score_laser(rec, tr)
    pos = laser_pos(rec)
    X, _ = ideal_laser(tr, rec["engaged"])
    held = [x for t, x, y in pos if 2.6 <= t <= 3.5]
    # leaving the edge: the first time the dot is 20 units (2.6 px) off it, against the model's
    t_out = next((t for t, x, y in pos if t > 3.0 and x > 20), None)
    t_ideal = tr.t[np.argmax((tr.t > 3.0) & (X > 20))]
    say("laser edges", dict(held=[min(held or [-1]), max(held or [-1])], t_out=t_out, t_ideal=round(float(t_ideal), 3), **public(s)))
    check(held and max(held) <= 2, "laser, 40 deg past the edge: the dot stops on the edge (X %s..%s while held)" % (min(held or [0]), max(held or [0])))
    check(t_out is not None and t_out - t_ideal <= 0.040 and s["max_err_px"] <= 25.6,
          "and leaves it as the phone turns back, %d ms after the edge-follow model (max %.1f px off it, lag %d ms; ends at X %d)" %
          ((t_out - t_ideal) * 1000 if t_out else -1, s["max_err_px"], s["lag_ms"], pos[-1][1]))


def laser_creep(lab):
    tr = motionsim.S("slowcreep")
    rec = lab.run(tr, "laser", release=7.4)
    pos = laser_pos(rec)
    X, _ = ideal_laser(tr, rec["engaged"])
    i = tr.idx(7.2)
    got = [x for t, x, y in pos if t <= 7.2][-1] - pos[0][1]
    want = X[i] - 5000
    say("laser creep", {"got": got, "ideal": round(float(want))})
    check(want < 0 and got / want >= 0.9, "laser, a slow turn of 1.2 deg/s for 6 s: %.0f %% of the ideal travel (limit 90 %%)" % (100 * got / want))


def laser_messages(lab):
    tr = motionsim.S("still_table")
    rec = lab.run(tr, "laser")
    pos = laser_pos(rec)
    sent = rec["sent"]
    te, tu = rec["down"][0], rec["up"][0]
    first = pos[0]
    between = [t for t in rec["dm"] if te < t < first[0]]
    check(len(between) <= 1 and abs(first[1] - 5000) <= 10 and abs(first[2] - 5000) <= 10,
          "the first laser line comes with the first motion event after the press (%d events between), at (%d, %d)" % (len(between), first[1], first[2]))
    offs = [t for t, c in sent if c == "laser off"]
    check(len(offs) == 1 and offs[0] - tu < 0.017 and sent[-1][1] == "laser off",
          "laser off on the release, at once (%.1f ms), and nothing after it" % ((offs[0] - tu) * 1000 if offs else -1))
    ts = [t for t, x, y in pos]
    gap = max(b - a for a, b in zip(ts, ts[1:]))
    check(gap <= 0.170, "lying still: a line at least every 150 ms while held (longest gap %d ms)" % (gap * 1000))
    fifo = [ln for t, ln in rec["fifo"]]
    check(fifo and fifo[-1] == "laser off" and all(ln.startswith("laser ") for ln in fifo),
          "and the menu's FIFO got them (%d lines, the last: %s)" % (len(fifo), fifo[-1] if fifo else None))
    check(not rec["uinput"], "the laser makes no input event (%s)" % rec["uinput"][:2])


def first_tap(lab):
    """a 150 ms tap while motion is off: it enables motion and starts nothing; then Pointer: a tap clicks once"""
    tr = motionsim.S("slowpan", tremor=False)
    ctx, page, cdp = lab.air(tr, "laser", enable=False)
    label0 = page.inner_text("#clutchtx")
    box = page.locator("#clutch").bounding_box()
    cx, cy = box["x"] + box["width"] / 2, box["y"] + box["height"] / 2
    page.evaluate("__sent.length = 0")
    cdp.send("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": cx, "y": cy}]})
    hold_pose(cdp, tr, 0, 0.15)
    cdp.send("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []})
    hold_pose(cdp, tr, 0, 1.5)
    st = page.evaluate("[motion.state, document.querySelector('#clutch').classList.contains('on'), document.querySelector('#clutchtx').innerText]")
    t0 = time.time()
    while time.time() - t0 < 3.0:                     # the phone turns; nobody touches the screen
        push(cdp, tr, 1.0 + time.time() - t0)
        time.sleep(0.004)
    moved = [c for t, c in page.evaluate("__sent") if c.startswith(("laser", "m ", "tap "))]
    check(label0.startswith("Tap to enable motion") and st[0] == "ok" and not st[1] and moved == [],
          "a quick first tap enables motion and starts nothing (%r → %s; sent while turning: %s)" % (label0, st[:2], moved[:3]))
    page.click("#airmode button[data-am=rel]")
    page.evaluate("__sent.length = 0")
    cdp.send("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": cx, "y": cy}]})
    hold_pose(cdp, tr, 0, 0.15)
    cdp.send("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []})
    hold_pose(cdp, tr, 0, 0.6)
    taps = [c for t, c in page.evaluate("__sent") if c.startswith("tap ")]
    check(taps == ["tap m 272"], "Pointer with motion on: a 150 ms tap is exactly one click (%s)" % taps)
    ctx.close()


def pointer(lab):
    def const(rate, secs=2.0, **kw):
        tr = motionsim.Trace("yaw%g" % rate, 1.2 + secs + 0.6, yaw=motionsim.ramp(rate, 1.0, 1.0 + secs), pitch=lambda t: 0.0,
                             tremor=False, bias_dps=(0, 0, 0), gyro_noise_dps=0.0, **kw)
        rec = lab.run(tr, "rel")
        return m_sum(rec)
    per_deg = {}
    for rate in (5.0, 60.0):
        dx, dy, _ = const(rate, 2.0 if rate < 30 else 0.5)
        per_deg[rate] = -dx / (rate * (2.0 if rate < 30 else 0.5))
    want = {r: SPEED * (0.6 + 0.9 * min(1, max(0, (r - 3) / 37)) ** 2 * (3 - 2 * min(1, max(0, (r - 3) / 37)))) * (r - 0.4) / r for r in per_deg}
    say("pointer gain", {"units/deg": {k: round(v, 2) for k, v in per_deg.items()}, "formula": {k: round(v, 2) for k, v in want.items()}})
    check(per_deg[60.0] > 2 * per_deg[5.0] and all(abs(per_deg[r] / want[r] - 1) < 0.15 for r in per_deg),
          "pointer: the gain rises with speed (%.1f units a degree at 5 deg/s, %.1f at 60; the formula: %.1f, %.1f)" % (per_deg[5.0], per_deg[60.0], want[5.0], want[60.0]))
    dzr = {r: -const(r, 4.0)[0] for r in (0.3, 0.6, 1.0)}
    say("pointer dead zone", {"units in 4 s": dzr})
    check(abs(dzr[0.3]) <= 1 and 4 <= dzr[0.6] <= 12 and 17 <= dzr[1.0] <= 30,
          "pointer: no step at the dead zone (0.3 / 0.6 / 1.0 deg/s for 4 s: %s / %s / %s units; a step would give ~23 at 0.6)" % (dzr[0.3], dzr[0.6], dzr[1.0]))
    tr = motionsim.S("roll90", tremor=False)
    _, _, path = m_sum(lab.run(tr, "rel"))
    leak = max(max(abs(x), abs(y)) for x, y in path)
    say("pointer twist", {"max": leak})
    check(leak <= 20, "pointer: a 90 deg twist in the hand (remote grip) moves the pointer %d units (limit 20)" % leak)


def gyro_pad(lab):
    """the game pad's GYRO: Minecraft looks left on a left turn, DOOM holds KEY_LEFT"""
    tr = motionsim.Trace("padleft", 3.0, yaw=motionsim.ramp(30.0, 1.0, 2.0), pitch=lambda t: 0.0, grip="landscape25", tremor=False)
    ctx, page, cdp = lab.page(tr, landscape=True)
    page.evaluate(INSTR)
    page.evaluate("openPad('mc')")
    page.click(".pb.gyro")
    on = hold_pose(cdp, tr, 0, 4.0, lambda: page.evaluate("document.querySelector('.pb.gyro').classList.contains('latch')"))
    hold_pose(cdp, tr, 0, 0.5)
    page.evaluate("__sent.length = 0")
    t0 = time.time()
    while time.time() - t0 < tr.T:
        push(cdp, tr, time.time() - t0)
        time.sleep(0.003)
    dx, dy, _ = m_sum({"sent": [(0.0, c) for t, c in page.evaluate("__sent")]})
    check(on and dx < -100 and abs(dy) < 0.3 * abs(dx), "game pad GYRO, Minecraft: its click turned it on, a left turn looks left (dx %d, dy %d)" % (dx, dy))
    page.evaluate("openPad('doom')")
    page.click(".pb.gyro")
    mark = lab.srv.mark()
    page.evaluate("__sent.length = 0")
    tr2 = motionsim.Trace("padleft2", 3.0, yaw=motionsim.ramp(40.0, 0.5, 1.5), pitch=lambda t: 0.0, grip="landscape25", tremor=False)
    t0 = time.time()
    while time.time() - t0 < tr2.T:
        push(cdp, tr2, time.time() - t0)
        time.sleep(0.003)
    keys = [c for t, c in page.evaluate("__sent") if c.startswith("k k ")]
    ev = [e for e in lab.srv.events(mark) if e.startswith("uinput kbd")]
    check(keys[:2] == ["k k 105 1", "k k 105 0"] and ev[:2] == ["uinput kbd 1 105 1", "uinput kbd 1 105 0"],
          "game pad GYRO, DOOM: a left turn holds KEY_LEFT, then lets it go (%s; %s)" % (keys[:2], ev[:2]))
    ctx.close()


def clutch_events(lab):
    ctx, page, cdp = lab.air(motionsim.S("still_table"), "rel")

    def finger(kind, pid):
        page.dispatch_event("#clutch", kind, {"pointerId": pid, "pointerType": "touch"})

    try:
        mark = lab.srv.mark()
        finger("pointerdown", 2)
        finger("pointercancel", 2)
        page.wait_for_timeout(100)
        taps = [c for _, c in page.evaluate("__sent") if c.startswith("tap ")]
        check(not taps and not lab.srv.events(mark), "cancelled Pointer tap produces no click (%s)" % taps)
        page.click("#airmode button[data-am=laser]")
        finger("pointerdown", 2)
        finger("pointerdown", 3)
        finger("pointerup", 3)
        check(page.get_attribute("#clutch", "aria-pressed") == "true", "a second finger cannot end the owner's hold")
        finger("pointerup", 2)
        page.click("#o-latch")
        page.click("#clutch")
        page.click("#tabs button[data-v=apps]")
        page.wait_for_timeout(200)
        check(page.get_attribute("#clutch", "aria-pressed") == "false" and lab.fifo.lines[-1][1] == "laser off",
              "leaving Touch releases a latched laser at the menu FIFO")
    finally:
        ctx.close()


def event_page(lab):
    # Inject only the browser input under test. Pairing, DOM controls, WS, FIFO and uinput are real.
    ctx, page, cdp = lab.page(motionsim.S("still_table"))
    page.evaluate("""() => {
      for (const name of ['devicemotion', 'deviceorientation'])
        addEventListener(name, e => { if (e.isTrusted) e.stopImmediatePropagation(); }, true);
      window.pose = (alpha=0, beta=0, gamma=0) =>
        dispatchEvent(new DeviceOrientationEvent('deviceorientation', {alpha,beta,gamma}));
    }""")
    page.evaluate(INSTR)
    page.click("#tabs button[data-v=touch]")
    page.click("#tpmode button[data-m=air]")
    return ctx, page, cdp


def permissions(lab):
    ctx, page, cdp = event_page(lab)
    try:
        page.evaluate("""() => {
          DeviceMotionEvent.requestPermission = DeviceOrientationEvent.requestPermission = async () => 'denied';
        }""")
        page.click("#recenter")
        page.wait_for_selector("#airfix")
        text = page.inner_text("#airfix")
        check("permission" in text.lower(), "permission denial is distinguished from missing hardware (%s)" % text)
        page.evaluate("DeviceOrientationEvent.requestPermission = async () => 'granted'")
        page.click("#recenter")
        page.wait_for_timeout(80)
        page.evaluate("pose()")
        page.wait_for_timeout(1000)
        check(page.evaluate("motion.state") == "ok", "retry can use permitted orientation when rotation-rate access is denied")
    finally:
        ctx.close()


def pending_hold(lab):
    ctx, page, cdp = event_page(lab)
    try:
        page.click("#recenter")
        page.wait_for_timeout(80)
        page.evaluate("pose()")
        page.dispatch_event("#clutch", "pointerdown", {"pointerId": 7})
        page.click("#tabs button[data-v=apps]")
        page.wait_for_function("motion.state === 'ok'")
        page.evaluate("pose(8)")
        check(page.get_attribute("#clutch", "aria-pressed") == "false" and
              not any(c.startswith("laser ") for _, c in page.evaluate("__sent")),
              "a sensor check completed after leaving Touch cannot start a pending hold")
    finally:
        ctx.close()


def plain_http(lab):
    browser = lab.p.chromium.launch(channel="chrome", headless=True, args=["--no-sandbox"])
    try:
        page = browser.new_page(is_mobile=True, has_touch=True, viewport={"width": 390, "height": 844},
                                user_agent=ANDROID_UA, locale="en-US")
        page.goto("http://%s:%d/#t=%s" % (lab.ip, PORT, lab.srv.token))
        page.wait_for_function("S.authed")
        page.click("#tabs button[data-v=touch]")
        page.click("#tpmode button[data-m=air]")
        page.click("#clutch")
        page.wait_for_selector("#airfix")
        check(not page.evaluate("isSecureContext") and "secure origins" in page.inner_text("#airfix"),
              "ordinary mobile Chrome HTTP origin explains the secure-origin requirement")
        page.click("#tpmode button[data-m=pad]")
        check(page.is_visible("#tp") and not page.is_visible("#clutch"), "touchpad stays usable without sensor access")
    finally:
        browser.close()


def rate_without_gravity(lab):
    ctx, page, cdp = event_page(lab)
    try:
        page.click("#recenter")
        page.wait_for_timeout(100)
        page.evaluate("""dispatchEvent(new DeviceMotionEvent('devicemotion',
          {rotationRate:{alpha:0,beta:0,gamma:0}}))""")
        page.wait_for_timeout(1000)
        check(page.evaluate("motion.state") != "ok", "a rate alone cannot enable a gravity-referenced pointer")
        check("no gyroscope" not in page.inner_text("#airfix").lower(),
              "a phone sending real rotation rates is not reported as lacking a gyroscope")
    finally:
        ctx.close()


def orientation_stream(lab):
    ctx, page, cdp = event_page(lab)
    try:
        page.click("#recenter")
        page.wait_for_timeout(100)
        page.evaluate("pose()")
        page.wait_for_function("motion.state === 'ok'")
        page.click("#o-latch")
        page.click("#clutch")
        t0 = time.time()
        page.evaluate("pose()")
        page.wait_for_timeout(800)
        lines = lab.fifo.since(t0)
        check(lines.count("laser 5000 5000") >= 3 and "laser off" not in lines,
              "held stationary orientation-only laser survives receiver timeout (%s)" % lines)
        page.click("#tabs button[data-v=apps]")
        cdp.send("Emulation.setDeviceMetricsOverride", {"width": 844, "height": 390, "deviceScaleFactor": 2,
                 "mobile": True, "screenOrientation": {"type": "landscapePrimary", "angle": 90}})
        page.evaluate("openPad('doom')")
        page.click(".pb.gyro")
        mark = lab.srv.mark()
        page.evaluate("""async () => {
          for (let a=0; a<=24; a+=2) { pose(a); await new Promise(r => setTimeout(r, 20)); }
        }""")
        ev = lab.srv.wait_for(lambda ev: "uinput kbd 1 105 0" in ev, mark, t=0.8)
        check([e for e in ev if " 105 " in e] == ["uinput kbd 1 105 1", "uinput kbd 1 105 0"],
              "orientation-only DOOM turns left and releases the key when samples stop (%s)" % ev)
    finally:
        ctx.close()


def rotating_screen(lab):
    ctx, page, cdp = event_page(lab)
    try:
        page.click("#recenter")
        page.wait_for_timeout(100)
        page.evaluate("pose()")
        page.wait_for_function("motion.state === 'ok'")
        page.click("#o-latch")
        page.click("#clutch")

        def pose(alpha, beta, gamma):
            page.evaluate("""async angles => {
              for (let i=0; i<16; i++) { pose(...angles); await new Promise(r => setTimeout(r, 16)); }
            }""", [alpha, beta, gamma])

        def pos():
            return tuple(map(int, page.evaluate("__sent.filter(e => /^laser [0-9]/.test(e[1])).at(-1)[1]").split()[1:]))

        pose(5, 0, 0)
        for angle, kind, b, g in ((90, "landscapePrimary", 0, -6), (180, "portraitSecondary", -6, 0),
                                 (270, "landscapeSecondary", 0, 6), (0, "portraitPrimary", 6, 0)):
            before = pos()
            w, h = (844, 390) if angle % 180 else (390, 844)
            cdp.send("Emulation.setDeviceMetricsOverride", {"width": w, "height": h, "deviceScaleFactor": 2,
                     "mobile": True, "screenOrientation": {"type": kind, "angle": angle}})
            pose(5, 0, 0)
            after = pos()
            pose(5, b, g)
            up = pos()
            check(before[0] < 4000 and max(abs(old - new) for old, new in zip(before, after)) < 100 and
                  abs(up[0] - after[0]) < 120 and up[1] < after[1] - 2000,
                  "latched laser keeps its position across %d degrees and screen-up tilts up (%s -> %s -> %s)"
                  % (angle, before, after, up))
            pose(5, 0, 0)
        page.click("#airmode button[data-am=rel]")
        page.click("#clutch")
        cdp.send("Emulation.setDeviceMetricsOverride", {"width": 844, "height": 390, "deviceScaleFactor": 2,
                 "mobile": True, "screenOrientation": {"type": "landscapeSecondary", "angle": 270}})
        pose(5, 0, 0)
        page.evaluate("__sent.length = 0")
        page.evaluate("""async () => {
          for (let g=0; g<=6; g+=0.4) { pose(5,0,g); await new Promise(r => setTimeout(r, 16)); }
        }""")
        dx, dy, _ = m_sum({"sent": [(0, c) for _, c in page.evaluate("__sent")]})
        check(abs(dx) <= 2 and dy < -45, "Pointer follows a screen-up tilt after rotating to 270 degrees (%d, %d)" % (dx, dy))
    finally:
        ctx.close()


def full(lab):
    """every trace in every grip and both modes (a report; limits where they apply)"""
    for mode in ("laser", "rel"):
        for g in motionsim.GRIPS:
            for scen in ("circle", "roll90", "twist", "flick", "slowpan", "pitch", "bigpan"):
                if scen == "twist":                 # roll90 without the hand's tremor and wander
                    tr = motionsim.S("roll90", grip=g, tremor=False, bias_dps=(0, 0, 0))
                else:
                    tr = motionsim.S(scen, grip=g, **({"bias_dps": (0, 0, 0)} if scen == "roll90" else {}))
                rec = lab.run(tr, mode)
                if mode == "laser":
                    s = public(score_laser(rec, tr))
                else:
                    dx, dy, path = m_sum(rec)
                    s = {"sum": [dx, dy], "max": [max(abs(p[0]) for p in path), max(abs(p[1]) for p in path)]}
                say("full", dict(mode=mode, grip=g, scen=scen, **s))
                if mode == "laser" and scen == "circle" and g in FIVE:
                    check(0.95 <= s.get("x_gain", 0) <= 1.05 and 0.95 <= s.get("y_gain", 0) <= 1.05 and abs(s.get("x_cross", 9)) <= 0.05
                          and abs(s.get("y_cross", 9)) <= 0.05 and s["lag_ms"] <= 35, "full: laser circle %s (%s)" % (g, s))
                if mode == "laser" and scen == "twist" and g in FIVE:
                    check(s["max_err_px"] <= 12.8, "full: laser twist %s (%.1f px)" % (g, s["max_err_px"]))
                if mode == "laser" and scen == "roll90" and g in FIVE:
                    check(s["max_slow_err_px"] <= 19.2, "full: laser twist with tremor %s (%.1f px)" % (g, s["max_slow_err_px"]))
                if mode == "rel" and scen == "twist" and g in FIVE:
                    check(max(s["max"]) <= 20, "full: pointer twist %s (%s units)" % (g, s["max"]))


QUICK = ["probe", "laser", "twist", "flick", "tremor", "edges", "creep", "messages", "firsttap", "pointer", "gyro", "clutch", "permissions", "orientation", "rotation", "pending", "rateonly", "http"]


def main():
    global VERBOSE
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--full", action="store_true")
    ap.add_argument("--only", default=None, help="comma-separated: " + ",".join(QUICK))
    ap.add_argument("-v", action="store_true")
    ap.add_argument("--json", default=None, help="write every score here")
    a = ap.parse_args()
    VERBOSE = a.v
    tmp = tempfile.mkdtemp(prefix="lr-gyro-")
    os.makedirs(os.path.join(tmp, "apps"))
    open(os.path.join(tmp, "front"), "w").write("state=menu\n")      # the menu in front: the dot goes to its FIFO
    fifo = Fifo(os.path.join(tmp, "ctl"))
    srv = Server(tmp)
    only = (a.only.split(",") if a.only else QUICK)
    try:
        c = Client("127.0.0.1", PORT, srv.token, pair=False)
        ok = c.pair()
        c.close()
        name, ip = ok["mdns"], ok["ip"]
        check(ip and not ip.startswith("127."), "this machine has an address to open the page by (%s; the name is %s)" % (ip, name))
        with sync_playwright() as p:
            lab = Lab(p, srv, fifo, name, ip)
            try:
                steps_ = {"probe": lambda: probe(lab),
                          "laser": lambda: laser_grips(lab, ("tilt25", "landscape25")),
                          "twist": lambda: (laser_grips(lab, ("tilt25", "upright85"), "roll90", tremor=False),
                                    laser_grips(lab, ("tilt25",), "roll90")),
                          "flick": lambda: laser_flick(lab), "tremor": lambda: laser_tremor(lab),
                          "edges": lambda: laser_edges(lab), "creep": lambda: laser_creep(lab),
                          "messages": lambda: laser_messages(lab), "firsttap": lambda: first_tap(lab),
                          "pointer": lambda: pointer(lab), "gyro": lambda: gyro_pad(lab),
                          "clutch": lambda: clutch_events(lab), "permissions": lambda: permissions(lab),
                          "orientation": lambda: orientation_stream(lab), "rotation": lambda: rotating_screen(lab),
                          "pending": lambda: pending_hold(lab), "rateonly": lambda: rate_without_gravity(lab),
                          "http": lambda: plain_http(lab)}
                for k in only:
                    steps_[k]()
                if a.full:
                    full(lab)
                check(not lab.errors, "no script errors in any page (%s)" % (lab.errors[:2] or "none"))
            finally:
                lab.close()
    finally:
        srv.stop()
        if a.json:
            json.dump(RESULTS, open(a.json, "w"), indent=1, default=str)
        shutil.rmtree(tmp, ignore_errors=True)
    asan = [ln for ln in srv.lines if "ERROR: AddressSanitizer" in ln or "runtime error" in ln]
    check(not asan, "no sanitizer reports (%s)" % (asan[:1] or "none"))
    print("\nall %d gyro checks passed" % wsclient.ok_n)


if __name__ == "__main__":
    main()
