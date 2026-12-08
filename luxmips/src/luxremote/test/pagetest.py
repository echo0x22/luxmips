#!/usr/bin/env python3
"""The page itself, in headless Chrome, against luxremote-host: pairing by name and by address, the
"Add a phone" code (equal to qrcodegen.c bit for bit, read back with zbarimg, and the token in no
request), "Unpair this phone", an old token in the address next to a good stored one, the move from
the address to the name, the watchdog for a projector that vanished, and how the air mouse enables
motion (from a click), and the sensor permission and retry UI for Air and game pad GYRO in Chrome.
The air mouse's motion itself: test/gyrotest.py.

    python3 test/pagetest.py          (from luxmips/src/luxremote, after `make luxremote-host`; `make page-test`)

Needs Python playwright with Google Chrome, a C compiler, zbarimg, and one IPv4 address of this machine
that is not loopback (the "address" the page is opened by). The server listens on every interface, like
test/wsclient.py: run it where that is acceptable (a private network namespace).
PAGETEST_SHOTS=DIR saves screenshots of the pairing screen and the code.
"""
import os, re, shutil, signal, subprocess, sys, tempfile, time
from contextlib import contextmanager
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wsclient
from wsclient import check, Server, PORT, WORLD
sys.path.insert(0, os.path.join(wsclient.HERE, "..", "..", "tools"))
import luxi18n
from lrclient import Client
from qrtest import build_ref, reference
from playwright.sync_api import expect, sync_playwright

SHOTS = os.environ.get("PAGETEST_SHOTS")
BAD1, BAD2 = "B" * 22, "C" * 22
SENSORS = ("accelerometer", "linear-acceleration", "gyroscope", "gravity", "relative-orientation", "absolute-orientation")


def wrong(srv):
    return len([l for l in srv.lines if "wrong answer" in l])


def authed(page, t=8000):
    try:
        page.wait_for_function("S.authed === true", timeout=t)
        return True
    except Exception:
        return False


def hold(page, sel, secs):
    page.dispatch_event(sel, "pointerdown")
    time.sleep(secs)
    page.dispatch_event(sel, "pointerup")


def zbar(png):
    return subprocess.run(["zbarimg", "-q", "--raw", png], capture_output=True, text=True).stdout.strip()


def main():
    tmp = tempfile.mkdtemp(prefix="lr-page-")
    os.makedirs(os.path.join(tmp, "apps"))
    open(os.path.join(tmp, "apps", "world.app"), "w").write("".join(
        "Name%s=%s\n" % ("" if c == "en" else "[%s]" % c, n) for c, n in WORLD.items()) + "Exec=sleep 1\nCategory=Games\n")
    # the projector speaks French (LUXMIPS_ROOT/var/lib/luxmips/lang and the luxremote catalogs)
    root = os.path.join(tmp, "root")
    os.makedirs(os.path.join(root, "var/lib/luxmips"))
    shutil.copytree(os.path.join(wsclient.HERE, "lang"), os.path.join(root, "usr/share/luxmips/lang/luxremote"))
    open(os.path.join(root, "var/lib/luxmips/lang"), "w").write("fr\n")
    os.environ.pop("LUXMIPS_LANG", None)
    os.environ["LUXMIPS_ROOT"] = root
    srv = Server(tmp)
    try:
        with sync_playwright() as p:
            run(p, srv, tmp)
    finally:
        try:
            os.kill(srv.p.pid, signal.SIGCONT)
        except OSError:
            pass
        srv.stop()
        if "-k" not in sys.argv:
            shutil.rmtree(tmp)
    asan = [l for l in srv.lines if "ERROR: AddressSanitizer" in l or "runtime error" in l]
    check(not asan, "no sanitizer reports (%s)" % (asan[:1] or "none"))
    print("\nall %d page checks passed" % wsclient.ok_n)


def run(p, srv, tmp):
    tok = srv.token
    c = Client("127.0.0.1", PORT, tok, pair=False)
    ok = c.pair()
    c.close()
    name, ip = ok["mdns"], ok["ip"]
    check(ip and not ip.startswith("127."), "this machine has an address to open the page by (%s; the name is %s)" % (ip, name))
    by_name, by_ip = "http://%s:%d" % (name, PORT), "http://%s:%d" % (ip, PORT)
    ref = build_ref(tmp)
    errors, sent = [], []

    def watch(page):
        page.on("pageerror", lambda e: errors.append("pageerror: %s" % e))
        page.on("request", lambda r: sent.append(r.url + " " + (r.post_data or "")))
        page.on("websocket", lambda ws: ws.on("framesent", lambda f: sent.append(str(f))))
        return page

    chrome = p.chromium.launch(channel="chrome", headless=True, args=["--no-sandbox", "--host-resolver-rules=MAP %s %s" % (name, ip)])
    view = {"viewport": {"width": 390, "height": 844}, "has_touch": True}
    # ---- pairing by name; "Add a phone"
    ctx = chrome.new_context(locale="en-US", **view)
    page = watch(ctx.new_page())
    page.goto(by_name + "/#t=" + tok)
    check(authed(page), "the page pairs when opened by name")
    page.evaluate("show('apps')")
    check(page.is_hidden("#addcard"), "the pairing code is not on the screen until asked for")
    page.click("#addbtn")
    time.sleep(0.2)
    for form, url in (("name", by_name + "/#t=" + tok), ("ip", by_ip + "/#t=" + tok)):
        page.click("#addseg button[data-a=%s]" % form)
        time.sleep(0.2)
        check(page.is_visible("#addqr") and page.inner_text("#addurl") == url, "Add a phone, by %s: the code and the link %s…" % (form, url[:-18]))
        want = reference(ref, ["M -1 " + url])[0]
        got = page.evaluate("(u => { const q = qrEncode(u); return q.n + ' ' + Array.from(q.m).join(''); })", url)
        check(got == want, "its modules are those of qrcodegen.c (%s modules a side)" % want.split()[0])
        drawn = page.evaluate("""(() => { const cv = document.querySelector('#addqr'), g = cv.getContext('2d'), n = cv.width / 6 - 8; let s = n + ' ';
            for (let y = 0; y < n; y++) for (let x = 0; x < n; x++) s += g.getImageData((x + 4) * 6 + 3, (y + 4) * 6 + 3, 1, 1).data[0] < 100 ? 1 : 0; return s; })()""")
        check(drawn == want, "and so is what the canvas shows")
        png = os.path.join(SHOTS or tmp, "addqr-%s.png" % form)
        page.locator("#addqr").screenshot(path=png)
        check(zbar(png) == url, "zbarimg reads the link from the screenshot")
    page.click("#addcopy")
    time.sleep(0.3)
    check(page.inner_text("#toast") == "Copied", "Copy link")
    if SHOTS:
        page.locator("#addcard").scroll_into_view_if_needed()
        page.screenshot(path=os.path.join(SHOTS, "addcard-en.png"))
    page.evaluate("show('remote')")
    check(page.is_hidden("#addcard"), "the code goes away with the tab")
    leak = [s for s in sent if tok in s]
    check(not leak, "the token is in no request and no WebSocket frame (%d seen; %s)" % (len(sent), leak[:1] or "none"))
    # ---- two tabs, "Unpair this phone", pairing with the link field, a tab that follows another
    page2 = watch(ctx.new_page())
    page2.goto(by_name + "/")
    check(authed(page2), "a second tab pairs from storage")
    page.evaluate("show('apps')")
    hold(page, "#forget", 1.8)
    time.sleep(0.5)
    st = page.evaluate("[document.querySelector('#pair').hidden, localStorage.getItem('lr.token'), location.hash, S.token, S.ws.readyState]")
    check(st[0] is False and st[1] is None and st[2] == "" and st[3] is None and st[4] >= 2, "Unpair this phone: pairing screen, storage and address empty, socket closed (%s)" % st)
    check(page.inner_text("#pairmsg").startswith("This phone is unpaired"), "and says so")
    check(page2.is_visible("#pair") and not page2.evaluate("S.authed"), "the other tab of this browser lets go too")
    page.reload()
    time.sleep(1.0)
    check(page.is_visible("#pair") and not page.evaluate("S.token"), "still unpaired after a reload")
    if SHOTS:
        page.screenshot(path=os.path.join(SHOTS, "pair-en.png"), full_page=True)
    c2 = Client("127.0.0.1", PORT, tok)
    check(c2.recv("state") is not None, "the token itself is still valid (another phone stays paired)")
    c2.close()
    page.fill("#pairin", by_name + "/#t=" + tok)
    page.press("#pairin", "Enter")
    check(authed(page), "pairing with a pasted link and Enter")
    check(authed(page2), "the waiting tab takes the token the other tab stored")
    page2.close()
    # ---- an old token in the address, a good one in storage
    n0 = wrong(srv)
    page.goto("about:blank")
    page.goto(by_name + "/#t=" + BAD1)
    ok1 = authed(page)
    st = page.evaluate("[localStorage.getItem('lr.token'), location.hash, localStorage.getItem('lr.bad')]")
    check(ok1 and st == [tok, "#t=" + tok, BAD1] and wrong(srv) - n0 == 1, "an old token in the address: paired with the stored one, storage kept, one wrong answer (%d)" % (wrong(srv) - n0))
    page.goto("about:blank")
    page.goto(by_name + "/#t=" + BAD1)
    check(authed(page) and wrong(srv) - n0 == 1, "the same old address again costs no wrong answer")
    page.evaluate("location.hash = '#t=%s'" % BAD2)
    time.sleep(1.5)
    check(authed(page) and page.evaluate("localStorage.getItem('lr.token')") == tok and wrong(srv) - n0 == 2, "a wrong token put into the address of a paired page: back to the good one, one wrong answer")
    ctx.close()
    ctx = chrome.new_context(locale="ru-RU", **view)
    page = watch(ctx.new_page())
    page.goto(by_name + "/")
    page.evaluate("localStorage.setItem('lr.token', '%s')" % BAD2)
    page.goto(by_name + "/#t=" + BAD1)
    page.wait_for_selector("#pair", state="visible", timeout=8000)
    time.sleep(1.0)
    st = page.evaluate("[localStorage.getItem('lr.token'), location.hash, S.token]")
    check(st == [None, "", None] and wrong(srv) - n0 == 4, "both tokens wrong: two wrong answers, then the pairing screen with storage cleared (%s, %d)" % (st, wrong(srv) - n0))
    check(page.inner_text("#pairmsg").startswith("Проектор не принял"), "with the reason, in Russian")
    if SHOTS:
        page.screenshot(path=os.path.join(SHOTS, "pair-ru.png"), full_page=True)
    ctx.close()
    languages(chrome, by_name, tok, view, watch)
    # ---- opened by address: paired pages stay, unpaired ones move to the name once
    srv.stop()                                  # (a new server: the wrong answers above are forgotten)
    srv.__init__(tmp)
    n0 = wrong(srv)
    ctx = chrome.new_context(locale="en-US", **view)
    page = watch(ctx.new_page())
    page.goto(by_ip + "/#t=" + tok)
    check(authed(page) and page.evaluate("location.host") == "%s:%d" % (ip, PORT) and page.is_visible("#mdnsbar"),
          "paired by address: stays there and offers the name")
    href = page.get_attribute("#mdnsgo", "href")
    page.evaluate("localStorage.removeItem('lr.token')")       # (so that only the name's storage has the token)
    page.click("#mdnsgo")
    check(href == by_name + "/#t=" + tok and authed(page) and page.evaluate("location.host") == "%s:%d" % (name, PORT), "the offered link pairs under the name")
    page.goto("about:blank")
    page.goto(by_ip + "/")                      # no token here; the name origin has one in storage
    page.wait_for_function("location.host === '%s:%d'" % (name, PORT), timeout=8000)
    check(authed(page) and wrong(srv) == n0, "opened by address without a token: moves to the name and is paired from its storage")
    page.goto(by_ip + "/")
    time.sleep(4.0)
    check(page.evaluate("location.host") == "%s:%d" % (ip, PORT) and page.is_visible("#pair"), "only once per tab: the address opened again stays (no loop)")
    page.goto("http://127.0.0.1:%d/" % PORT)
    time.sleep(4.0)
    check(page.evaluate("location.host") == "127.0.0.1:%d" % PORT and page.is_visible("#pair"), "never from this machine's own address")
    ctx.close()
    chrome.close()
    lost = p.chromium.launch(channel="chrome", headless=True, args=["--no-sandbox", "--host-resolver-rules=MAP %s ~NOTFOUND" % name])
    ctx = lost.new_context(locale="en-US", **view)
    page = watch(ctx.new_page())
    page.goto(by_ip + "/")
    time.sleep(5.0)
    check(page.evaluate("location.host") == "%s:%d" % (ip, PORT) and page.is_visible("#pair") and page.evaluate("sessionStorage.getItem('lr.hop')") is None,
          "the name does not answer: the page stays at the address")
    # ---- the projector stops answering without closing the socket
    page.goto(by_ip + "/#t=" + tok)
    check(authed(page), "paired by address (the name unknown to this browser)")
    time.sleep(6)
    os.kill(srv.p.pid, signal.SIGSTOP)
    t0, left = time.time(), None
    while time.time() - t0 < 40 and left is None:
        if not page.evaluate("S.authed"):
            left = time.time() - t0
        time.sleep(0.5)
    shown = page.inner_text("#stxt")
    os.kill(srv.p.pid, signal.SIGCONT)
    check(left is not None and left < 25 and not re.search(r"\d ms", shown), "a silent projector: the status leaves \"connected\" (after %s s: %s)" % (left and round(left), shown))
    check(authed(page, 15000), "and the page pairs again when it answers")
    lost.close()
    enable_flow(p, tok, name, ip, watch)
    check(not errors, "no script errors in any page (%s)" % (errors[:2] or "none"))


def languages(chrome, by_name, tok, view, watch):
    """The page's language: the phone's (the first of navigator.languages it has; regional tags mapped),
    else the projector's (French here: /whoami on the pairing screen, "hello" once paired), else
    English; an app's name from its "names"; the picker under Apps › Language overrides and comes back."""
    words = {c: s for c, (_, s) in luxi18n.load(os.path.join(wsclient.HERE, "web", "lang")).items()}
    plain = lambda s: re.sub(r"<[^>]+>", "", s)
    for locale, code in (("de-DE", "de"), ("zh-HK", "zh-TW"), ("zh-Hans-CN", "zh-CN"), ("pt-BR", "pt"), ("nb-NO", "nb"),
                         ("ar-EG", "ar"), ("th-TH", "th"), ("el-GR", "el"), ("sw-KE", "fr")):
        ctx = chrome.new_context(locale=locale, **view)
        page = watch(ctx.new_page())
        page.goto(by_name + "/")
        try:
            page.wait_for_function("document.documentElement.lang === %r" % code, timeout=5000)
        except Exception:
            pass
        st = page.evaluate("[document.documentElement.lang, document.querySelector('#pair .lead').innerText, getComputedStyle(document.querySelector('#pair .lead')).direction]")
        check(st[0] == code and st[1] == plain(words[code]["pairlead"]) and (st[2] == "rtl") == (code == "ar"),
              "%s phone: the pairing screen in %s%s" % (locale, code, " (right to left)" if code == "ar" else ""))
        page.goto(by_name + "/#t=" + tok)
        authed(page)
        page.evaluate("show('apps')")
        time.sleep(0.3)
        nm = page.evaluate("[...document.querySelectorAll('#applist .nm')].map(e => e.textContent)")
        cat = page.evaluate("[...document.querySelectorAll('#applist .cat')].map(e => e.textContent)")
        check(WORLD[code] in nm and words[code]["cat-games"] in cat, "%s: an app's name and its category in %s (%s, %s)" % (locale, code, WORLD[code], words[code]["cat-games"]))
        ctx.close()
    ctx = chrome.new_context(locale="de-DE", **view)
    page = watch(ctx.new_page())
    page.goto(by_name + "/#t=" + tok)
    authed(page)
    page.evaluate("show('apps')")
    page.select_option("#langsel", "ja")
    check(page.evaluate("document.documentElement.lang") == "ja" and page.inner_text("#tabs [data-v=apps] span") == words["ja"]["t-apps"], "the picker: Japanese at once")
    page.reload()
    authed(page)
    check(page.evaluate("[document.documentElement.lang, document.querySelector('#langsel').value]") == ["ja", "ja"], "and after a reload")
    page.select_option("#langsel", "")
    check(page.evaluate("[document.documentElement.lang, document.querySelector('#langsel').options[0].textContent]") == ["de", words["de"]["lang-auto"] + " · Deutsch"],
          "Automatic: the phone's language again, named in the picker")
    ctx.close()


def stationary_sensors(cdp, available=SENSORS):
    for sensor in SENSORS:
        cdp.send("Emulation.setSensorOverrideEnabled", {"enabled": True, "type": sensor,
                                                        "metadata": {"available": sensor in available}})
    for sensor, z in (("accelerometer", 9.81), ("linear-acceleration", 0), ("gyroscope", 0)):
        if sensor in available:
            cdp.send("Emulation.setSensorOverrideReadings", {"type": sensor, "reading": {"xyz": {"x": 0, "y": 0, "z": z}}})
    if "relative-orientation" in available:
        cdp.send("Emulation.setSensorOverrideReadings", {"type": "relative-orientation",
                                                        "reading": {"quaternion": {"x": 0, "y": 0, "z": 0, "w": 1}}})


def set_sensor_permission(cdp, origin, setting):
    # Chrome groups these sensors under one site setting. Browser.setPermission otherwise
    # targets the default profile, while Playwright's page is in a separate browser context.
    context_id = cdp.send("Target.getTargetInfo")["targetInfo"]["browserContextId"]
    cdp.send("Browser.setPermission", {"browserContextId": context_id, "origin": origin,
                                       "permission": {"name": "gyroscope"}, "setting": setting})


def check_sensor_permission(page, origin, setting):
    actual = page.evaluate("""async () => [location.origin, isSecureContext,
        ...await Promise.all(['gyroscope', 'accelerometer'].map(async name =>
            (await navigator.permissions.query({name})).state))]""")
    check(actual == [origin, True, setting, setting], "Chrome origin, secure context, gyro and accelerometer: %s" % actual)


def select_air(page):
    page.click("#tabs [data-v=touch]")
    page.click("#tpmode [data-m=air]")


def observe_permission_requests(ctx):
    # Record user activation without replacing the native permission decision.
    ctx.add_init_script("""{
        window.permissionTaps = [];
        for (const type of [window.DeviceMotionEvent, window.DeviceOrientationEvent]) {
            if (typeof type?.requestPermission !== 'function') continue;
            const request = type.requestPermission;
            type.requestPermission = function (...args) {
                permissionTaps.push(navigator.userActivation.isActive);
                return request.apply(this, args);
            };
        }
    }""")


def sensor_permissions(p, chrome, watch, origin, tok):
    @contextmanager
    def phone(locale, device, setting, available):
        with chrome.new_context(locale=locale, **p.devices[device]) as ctx:
            observe_permission_requests(ctx)
            page = watch(ctx.new_page())
            cdp = ctx.new_cdp_session(page)
            stationary_sensors(cdp, available)
            set_sensor_permission(cdp, origin, setting)  # already set on first load
            page.goto(origin + "/#t=" + tok)
            check(authed(page), "%s sensor test paired" % locale)
            check_sensor_permission(page, origin, setting)
            check(page.evaluate("typeof DeviceMotionEvent.requestPermission") == "function", "Chrome exposes requestPermission")
            yield page, cdp

    def allow(page, cdp):
        set_sensor_permission(cdp, origin, "granted")
        check_sensor_permission(page, origin, "granted")

    with phone("en-US", "Pixel 7", "granted", ()) as (page, _):
        select_air(page)
        page.click("#clutch")
        fix = page.locator("#airfix")
        expect(fix).to_be_visible()
        expect(fix).to_contain_text("No usable motion or orientation readings")
        check(page.evaluate("[motion.state, motion.seen, motion.seenOri]") == ["none", False, False]
              and "Motion sensors" not in fix.inner_text(), "granted without readings: %s" % fix.inner_text())

    for locale, label, ready in (("en-US", "Motion sensors", "Hold and aim"),
                                 ("ru-RU", "Датчики движения", "Удерживайте и наводите")):
        with phone(locale, "Pixel 7", "denied", ("relative-orientation",)) as (page, cdp):
            select_air(page)  # no click on the circle or Center
            fix = page.locator("#airfix")
            expect(fix).to_be_visible(timeout=2000)
            expect(fix).to_contain_text(label, timeout=2000)
            check(page.evaluate("[motion.state, permissionTaps.length]") == ["blocked", 0],
                  "%s Air blocked on selection, no permission request: %s" % (locale, fix.inner_text()))
            allow(page, cdp)
            expect(fix).to_be_hidden()
            page.click("#clutch")
            expect(page.locator("#clutchtx")).to_contain_text(ready)
            check(page.evaluate("[motion.state, motion.seen, motion.seenOri]") == ["ok", False, True],
                  "%s Air recovered on the same page using orientation alone" % locale)

        with phone(locale, "Pixel 7 landscape", "denied", SENSORS) as (page, cdp):
            page.click("#tabs [data-v=apps]")
            page.click("#openpad")
            page.click("#padseg [data-p=doom]")
            gyro = page.locator("#pad .pb.gyro")
            gyro.click()
            guidance = page.locator("#pad #padfix")
            expect(guidance).to_be_visible()
            expect(guidance).to_contain_text(label)
            page.wait_for_timeout(3000)  # past the 2.6-second toast lifetime
            expect(guidance).to_be_visible()
            expect(gyro).not_to_have_class(re.compile(r"\blatch\b"))
            check(page.evaluate("motion.state") == "blocked", "%s GYRO blocked: %s" % (locale, guidance.inner_text()))
            allow(page, cdp)
            expect(guidance).to_be_hidden()
            gyro.click()
            expect(gyro).to_have_class(re.compile(r"\blatch\b"))
            check(page.evaluate("motion.state") == "ok", "%s GYRO recovered on the same page" % locale)


def click_to_enable(ctx, watch, origin, tok):
    observe_permission_requests(ctx)
    page = watch(ctx.new_page())
    cdp = ctx.new_cdp_session(page)
    stationary_sensors(cdp)
    page.goto(origin + "/#t=" + tok)
    check(authed(page), "a secure origin with motion sensors: paired")
    select_air(page)
    time.sleep(1.2)
    st = page.evaluate("[motion.state, typeof DeviceMotionEvent.requestPermission, document.querySelector('#clutchtx').innerText]")
    check(st[0] == "unknown" and st[1] == "function" and st[2] == "Tap to enable motion",
          "Air mouse with requestPermission: nothing asked yet, the circle says \"Tap to enable motion\" (%s)" % st)
    page.dispatch_event("#clutch", "pointerdown", {"pointerId": 4})
    time.sleep(1.2)
    st = page.evaluate("[motion.state, motion.seen, document.querySelector('#clutch').classList.contains('on')]")
    page.dispatch_event("#clutch", "pointerup", {"pointerId": 4})
    check(st == ["unknown", False, False], "a press alone starts nothing and enables nothing (%s)" % st)
    check(page.evaluate("permissionTaps.length === 0"), "no permission request during selection or pointerdown")
    page.click("#clutch")
    page.wait_for_function("motion.state === 'ok'", timeout=4000)
    st = page.evaluate("[document.querySelector('#clutch').classList.contains('on'), document.querySelector('#clutchtx').innerText.split('\\n')[0]]")
    check(st == [False, "Hold and aim"], "its click enables motion, and that press points at nothing (%s)" % st)
    check(page.evaluate("permissionTaps.length > 0 && permissionTaps.every(Boolean)"), "native permission requested during a user gesture")


def enable_flow(p, tok, name, ip, watch):
    origin = "http://%s:%d" % (name, PORT)
    args = ["--no-sandbox", "--host-resolver-rules=MAP %s %s" % (name, ip),
            "--unsafely-treat-insecure-origin-as-secure=" + origin]
    with p.chromium.launch(channel="chrome", headless=True, args=args) as chrome:
        for device in ("Pixel 7", "iPhone 13"):
            with chrome.new_context(locale="en-US", **p.devices[device]) as ctx:
                print("Click to enable in Chrome (%s)" % device)
                click_to_enable(ctx, watch, origin, tok)
        sensor_permissions(p, chrome, watch, origin, tok)


if __name__ == "__main__":
    main()
