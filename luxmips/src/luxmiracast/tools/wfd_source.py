#!/usr/bin/env python3
"""Minimal Wi-Fi Display *source* for testing luxmiracast from a laptop (no Wi-Fi Direct needed).

It runs the source side of the WFD RTSP exchange (M1-M7, keep-alive, IDR requests, TEARDOWN
trigger) and streams H.264 (+ AAC) in MPEG-TS over RTP with GStreamer, configured like GNOME
Network Displays does it (x264enc zerolatency/ultrafast baseline, mpegtsmux alignment=7,
rtpmp2tpay). Two ways to start a session:

  --mice SINK_IP     send MS-MICE SOURCE_READY to SINK_IP:7250 (the sink asks on its screen,
                     then connects to our RTSP port) - the path GNOME Network Displays uses
  (default)          just listen; start the sink with `luxmiracast --connect THIS_IP`

Video: a test pattern, the X screen (--video screen: ximagesrc, X11 only) or, on Wayland, a monitor chosen in the
desktop's ScreenCast portal dialog (--video portal: xdg-desktop-portal + pipewiresrc). Audio: AAC timing ticks or a
quiet tone, or what the desktop plays (--audio desktop: the default sink's monitor through PipeWire's pulse server).

Timing log (--log FILE): one line per video PES sent: "pts90k send_realtime_us capture_realtime_us"
(capture = when the frame entered the pipeline), to be joined with luxmiracast --log-frames.
"""
import argparse, os, re, socket, struct, sys, threading, time

import gi
gi.require_version("Gst", "1.0")
from gi.repository import Gst, GLib, Gio  # noqa: E402

Gst.init(None)


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, file=sys.stderr, flush=True)


def portal_screencast(token_file=None):
    """Ask the ScreenCast portal for one monitor (the desktop shows its picker); returns (pipewire fd, node id).
    With token_file the choice is remembered there (portal restore token): later runs skip the picker."""
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
    sender = bus.get_unique_name()[1:].replace(".", "_")
    loop = GLib.MainContext.new()
    counter = [0]

    def call(method, args, opts):
        counter[0] += 1
        token = "luxwfd%d_%d" % (os.getpid(), counter[0])
        path = "/org/freedesktop/portal/desktop/request/%s/%s" % (sender, token)
        result = {}

        def on_response(_c, _s, _p, _i, _sig, params, _u):
            code, res = params.unpack()
            result["code"], result["res"] = code, res

        sub = bus.signal_subscribe("org.freedesktop.portal.Desktop", "org.freedesktop.portal.Request", "Response",
                                   path, None, Gio.DBusSignalFlags.NO_MATCH_RULE, on_response, None)
        opts = dict(opts)
        opts["handle_token"] = GLib.Variant("s", token)
        bus.call_sync("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                      "org.freedesktop.portal.ScreenCast", method,
                      GLib.Variant("(%sa{sv})" % args[0], tuple(args[1]) + (opts,)), None,
                      Gio.DBusCallFlags.NONE, -1, None)
        ctx = GLib.MainContext.default()
        deadline = time.time() + 300			# the user picks a monitor in this time
        while "code" not in result and time.time() < deadline:
            ctx.iteration(True)
        bus.signal_unsubscribe(sub)
        if result.get("code") != 0:
            raise RuntimeError("portal %s: %s" % (method, "cancelled or timed out" if result else "no answer"))
        return result["res"]

    res = call("CreateSession", ("", ()), {"session_handle_token": GLib.Variant("s", "luxwfd%d" % os.getpid())})
    session = res["session_handle"]
    sel = {"types": GLib.Variant("u", 1), "multiple": GLib.Variant("b", False), "cursor_mode": GLib.Variant("u", 2)}
    if token_file:
        sel["persist_mode"] = GLib.Variant("u", 2)
        try:
            tok = open(token_file).read().strip()
            if tok:
                sel["restore_token"] = GLib.Variant("s", tok)
        except OSError:
            pass
    call("SelectSources", ("o", (session,)), sel)
    res = call("Start", ("os", (session, "")), {})
    if token_file and res.get("restore_token"):
        with open(token_file, "w") as f:
            f.write(res["restore_token"])
    streams = res.get("streams") or []
    if not streams:
        raise RuntimeError("portal Start: no stream")
    node = streams[0][0]
    ret, fds = bus.call_with_unix_fd_list_sync(
        "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.ScreenCast",
        "OpenPipeWireRemote", GLib.Variant("(oa{sv})", (session, {})), GLib.VariantType("(h)"),
        Gio.DBusCallFlags.NONE, -1, None, None)
    fd = fds.get(ret.unpack()[0])
    # pipewiresrc finds its target by object serial; a bare node id (the old "path") is ignored, and the stream
    # then falls back to the default video source, which is the camera
    serial = None
    try:
        import json, subprocess
        for o in json.loads(subprocess.run(["pw-dump", str(node)], capture_output=True, text=True, timeout=10).stdout or "[]"):
            props = (o.get("info") or {}).get("props") or {}
            if o.get("id") == node and "Video" in str(props.get("media.class", "")) and "object.serial" in props:
                if props.get("device.api") == "v4l2" or "v4l2" in str(props.get("node.name", "")):
                    raise RuntimeError("portal node %d is a camera" % node)
                serial = props["object.serial"]
                log("portal: node %d is '%s' (%s)" % (node, props.get("node.name", "?"), props.get("media.class")))
    except (OSError, ValueError) as e:
        raise RuntimeError("cannot look up the screen cast node %d: %s" % (node, e))
    if serial is None:
        raise RuntimeError("screen cast node %d not found in PipeWire" % node)

    def close_session():				# a session left open confuses the KDE portal's next one
        try:
            bus.call_sync("org.freedesktop.portal.Desktop", session, "org.freedesktop.portal.Session", "Close",
                          None, None, Gio.DBusCallFlags.NONE, 2000, None)
        except GLib.Error:
            pass
    import atexit
    atexit.register(close_session)
    log("portal: screen cast node %d (serial %s), pipewire fd %d" % (node, serial, fd))
    return fd, serial


class Source:
    def __init__(self, a):
        self.a = a
        self.cseq = 1
        self.pending = {}
        self.sock = None
        self.pipe = None
        self.sink_ip = None
        self.rtp_port = 1028
        self.session = "%08d" % (int(time.time()) % 100000000)
        self.lock = threading.Lock()
        self.done = threading.Event()
        self.logf = open(a.log, "w") if a.log else None
        self.vpid = 0x1011
        self.frames_sent = 0

    # ---------------------------------------------------------------- RTSP
    def send(self, text):
        with self.lock:
            self.sock.sendall(text.encode())
        if self.a.verbose:
            log("->", text.replace("\r\n", " | "))

    def request(self, method, url, body=None, kind=None):
        c = self.cseq
        self.cseq += 1
        m = "%s %s RTSP/1.0\r\nCSeq: %d\r\n" % (method, url, c)
        if method not in ("OPTIONS",) and kind in ("keepalive", "teardown"):
            m += "Session: %s\r\n" % self.session
        if method == "OPTIONS":
            m += "Require: org.wfa.wfd1.0\r\n"
        if body:
            m += "Content-Type: text/parameters\r\nContent-Length: %d\r\n\r\n%s" % (len(body), body)
        else:
            m += "\r\n"
        self.pending[c] = kind or method
        self.send(m)

    def reply(self, cseq, extra="", body=None):
        m = "RTSP/1.0 200 OK\r\nCSeq: %s\r\n%s" % (cseq, extra)
        if body:
            m += "Content-Type: text/parameters\r\nContent-Length: %d\r\n\r\n%s" % (len(body), body)
        else:
            m += "\r\n"
        self.send(m)

    def messages(self):
        buf = b""
        while True:
            while b"\r\n\r\n" not in buf:
                d = self.sock.recv(65536)
                if not d:
                    return
                buf += d
            head, rest = buf.split(b"\r\n\r\n", 1)
            m = re.search(rb"(?im)^content-length:\s*(\d+)", head)
            n = int(m.group(1)) if m else 0
            while len(rest) < n:
                d = self.sock.recv(65536)
                if not d:
                    return
                rest += d
            body, buf = rest[:n], rest[n:]
            yield head.decode(errors="replace"), body.decode(errors="replace")

    def run_rtsp(self):
        my_ip = self.sock.getsockname()[0]
        self.url = "rtsp://%s/wfd1.0/streamid=0" % my_ip
        self.request("OPTIONS", "*", kind="M1")
        threading.Thread(target=self.keepalive, daemon=True).start()
        for head, body in self.messages():
            if self.a.verbose:
                log("<-", head.replace("\r\n", " | "), body.replace("\r\n", " | "))
            first = head.split("\r\n", 1)[0]
            cseq = re.search(r"(?im)^cseq:\s*(\d+)", head)
            cseq = cseq.group(1) if cseq else "0"
            if first.startswith("RTSP/"):
                kind = self.pending.pop(int(cseq), None)
                code = int(first.split()[1])
                if code != 200:
                    log("sink answered", code, "to", kind)
                if kind == "M3":
                    self.on_m3(body)
                elif kind == "M4":
                    self.request("SET_PARAMETER", "rtsp://localhost/wfd1.0", "wfd_trigger_method: SETUP\r\n", "M5")
                continue
            method = first.split()[0]
            if method == "OPTIONS":
                self.reply(cseq, "Public: org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, PAUSE, GET_PARAMETER, SET_PARAMETER\r\n")
                q = "wfd_video_formats\r\nwfd_audio_codecs\r\nwfd_client_rtp_ports\r\nwfd_display_edid\r\n" \
                    "wfd_idr_request_capability\r\nmicrosoft_cursor\r\nwfd2_video_codecs\r\n"
                self.request("GET_PARAMETER", "rtsp://localhost/wfd1.0", q, "M3")
            elif method == "SETUP":
                m = re.search(r"client_port=(\d+)", head)
                if m:
                    self.rtp_port = int(m.group(1))
                self.reply(cseq, "Session: %s;timeout=30\r\nTransport: RTP/AVP/UDP;unicast;client_port=%d;server_port=5000-5001\r\n"
                           % (self.session, self.rtp_port))
                log("SETUP: RTP to %s:%d" % (self.sink_ip, self.rtp_port))
            elif method == "PLAY":
                self.reply(cseq, "Session: %s\r\n" % self.session)
                GLib.idle_add(self.start_pipeline)
                if self.a.duration:
                    threading.Timer(self.a.duration, self.trigger_teardown).start()
            elif method == "SET_PARAMETER":
                self.reply(cseq)
                if "wfd_idr_request" in body:
                    log("IDR request from the sink")
                    GLib.idle_add(self.force_idr)
            elif method == "GET_PARAMETER":
                self.reply(cseq)
            elif method == "TEARDOWN":
                self.reply(cseq, "Session: %s\r\n" % self.session)
                log("TEARDOWN from the sink")
                break
            else:
                self.reply(cseq)
        self.done.set()

    def on_m3(self, body):
        log("sink capabilities:\n  " + body.strip().replace("\r\n", "\n  "))
        m = re.search(r"wfd_client_rtp_ports:\s*RTP/AVP/UDP;unicast (\d+)", body)
        if m:
            self.rtp_port = int(m.group(1))
        w, h = map(int, self.a.size.split("x"))
        cea = {(640, 480, 60): 0, (1280, 720, 30): 5, (1280, 720, 60): 6, (1920, 1080, 30): 7}.get((w, h, self.a.fps), 5)
        prof = "02" if self.a.profile == "high" else "01"
        video = "00 00 %s 08 %08x 00000000 00000000 00 0000 0000 00 none none" % (prof, 1 << cea)
        audio = "AAC 00000001 00" if self.a.audio in ("aac", "desktop") else "none"
        b = ("wfd_video_formats: %s\r\nwfd_audio_codecs: %s\r\nwfd_presentation_URL: %s none\r\n"
             "wfd_client_rtp_ports: RTP/AVP/UDP;unicast %d 0 mode=play\r\n" % (video, audio, self.url, self.rtp_port))
        self.request("SET_PARAMETER", "rtsp://localhost/wfd1.0", b, "M4")

    def keepalive(self):
        while not self.done.wait(25):
            try:
                self.request("GET_PARAMETER", "rtsp://localhost/wfd1.0", kind="keepalive")
            except OSError:
                return

    def trigger_teardown(self):
        log("duration reached: trigger TEARDOWN")
        try:
            self.request("SET_PARAMETER", "rtsp://localhost/wfd1.0", "wfd_trigger_method: TEARDOWN\r\n", "M5-teardown")
        except OSError:
            pass

    # ---------------------------------------------------------------- media
    def start_pipeline(self):
        if self.pipe:
            return False
        w, h = self.a.size.split("x")
        high = self.a.profile == "high"
        x264 = ("x264enc name=enc tune=zerolatency speed-preset=%s bitrate=%d key-int-max=%d bframes=0 "
                "cabac=%s dct8x8=%s ref=1 threads=%d sliced-threads=%s rc-lookahead=0 sync-lookahead=0 "
                "vbv-buf-capacity=%d insert-vui=true" % (self.a.preset, self.a.bitrate, self.a.gop,
                                                         "true" if high else "false", "true" if high else "false",
                                                         self.a.threads, "true" if self.a.threads > 1 else "false",
                                                         self.a.vbv_ms))
        prof = "high" if self.a.profile == "high" else "constrained-baseline"
        if self.a.video == "screen":
            vsrc = "ximagesrc use-damage=false ! videoconvert ! videoscale"
        elif self.a.video == "portal":
            # keepalive repeats the last frame of a still screen; videorate makes the fixed frame rate
            # target-object + node.dont-fallback: only the portal's screen, never another video source (a
            # target the stream cannot find would otherwise fall back to the default one: the camera). KWin sends
            # the monitor at its own size and a variable rate; videorate/videoscale make the WFD mode
            # scale first, while still BGRA (the monitor can be 4K): far less to convert to I420
            vsrc = ("pipewiresrc fd=%d target-object=%s do-timestamp=true keepalive-time=100 "
                    "stream-properties=\"props,node.dont-fallback=true\" ! videorate ! "
                    "videoscale n-threads=4 ! videoconvert n-threads=4" % self.a.portal)
        else:
            vsrc = "videotestsrc is-live=true pattern=%s ! timeoverlay font-desc=\"Sans 48\"" % self.a.pattern
        desc = ("%s ! video/x-raw,width=%s,height=%s,framerate=%d/1 ! identity name=cap ! videoconvert ! queue max-size-buffers=1 leaky=downstream ! "
                "%s ! video/x-h264,profile=%s ! h264parse config-interval=-1 ! queue ! mux.sink_4113 "
                "mpegtsmux name=mux alignment=%d ! rtpmp2tpay ssrc=1 perfect-rtptime=false ! "
                "udpsink name=out host=%s port=%d sync=false async=false" %
                (vsrc, w, h, self.a.fps, x264, prof, self.a.align, self.sink_ip, self.rtp_port))
        if self.a.audio == "desktop":
            desc += (" pulsesrc device=@DEFAULT_MONITOR@ do-timestamp=true ! audio/x-raw,rate=48000,channels=2 ! "
                     "audioconvert ! avenc_aac bitrate=128000 ! aacparse ! audio/mpeg,mpegversion=4,stream-format=adts ! queue ! mux.sink_4352")
        elif self.a.audio == "aac":
            wave = "wave=sine freq=%d volume=0.06" % self.a.tone_hz if self.a.tone_hz else "wave=ticks volume=0.2"
            desc += (" audiotestsrc is-live=true " + wave + " ! audio/x-raw,rate=48000,channels=2 ! "
                     "audioconvert ! avenc_aac bitrate=128000 ! aacparse ! audio/mpeg,mpegversion=4,stream-format=adts ! queue ! mux.sink_4352")
        log("pipeline:", desc)
        self.pipe = Gst.parse_launch(desc)
        self.capt = {}
        cap = self.pipe.get_by_name("cap").get_static_pad("src")
        cap.add_probe(Gst.PadProbeType.BUFFER, self.on_capture)
        out = self.pipe.get_by_name("out").get_static_pad("sink")
        out.add_probe(Gst.PadProbeType.BUFFER, self.on_packet)
        bus = self.pipe.get_bus()
        bus.add_signal_watch()
        bus.connect("message::error", lambda _b, m: log("pipeline error:", m.parse_error()[0].message))
        self.pipe.set_state(Gst.State.PLAYING)
        return False

    def force_idr(self):
        if self.pipe:
            ev = Gst.Event.new_custom(Gst.EventType.CUSTOM_UPSTREAM, Gst.Structure.new_from_string(
                "GstForceKeyUnit, all-headers=(boolean)true"))
            self.pipe.get_by_name("enc").get_static_pad("src").send_event(ev)
        return False

    def on_capture(self, pad, info):
        b = info.get_buffer()
        if b.pts != Gst.CLOCK_TIME_NONE:
            # running time -> realtime of capture
            self.capt[b.pts // 1000000] = time.time_ns() // 1000
        return Gst.PadProbeReturn.OK

    def on_packet(self, pad, info):
        if not self.logf:
            return Gst.PadProbeReturn.OK
        b = info.get_buffer()
        ok, mi = b.map(Gst.MapFlags.READ)
        if not ok:
            return Gst.PadProbeReturn.OK
        d = bytes(mi.data)
        b.unmap(mi)
        now = time.time_ns() // 1000
        off = 12 + 4 * (d[0] & 15)
        for i in range(off, len(d) - 187, 188):
            p = d[i:i + 188]
            pid = ((p[1] & 0x1f) << 8) | p[2]
            if pid != self.vpid or not (p[1] & 0x40):
                continue
            o = 4
            if p[3] & 0x20:
                o = 5 + p[4]
            q = p[o:]
            if len(q) >= 14 and q[:3] == b"\0\0\1" and q[7] & 0x80:
                pts = ((q[9] & 0x0e) << 29) | (q[10] << 22) | ((q[11] & 0xfe) << 14) | (q[12] << 7) | (q[13] >> 1)
                self.frames_sent += 1
                self.logf.write("%d %d\n" % (pts, now))
        return Gst.PadProbeReturn.OK


def mice_source_ready(sink_ip, name, rtsp_port):
    s = socket.create_connection((sink_ip, 7250), timeout=10)
    fn = name.encode("utf-16-le")
    sid = b"luxmiracast-test"[:16].ljust(16, b"\0")
    body = bytes([1, 1]) + bytes([0]) + struct.pack(">H", len(fn)) + fn + bytes([2]) + struct.pack(">HH", 2, rtsp_port) \
        + bytes([3]) + struct.pack(">H", 16) + sid
    s.sendall(struct.pack(">H", len(body) + 2) + body)
    return s


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--mice", metavar="SINK_IP")
    ap.add_argument("--port", type=int, default=7236)
    ap.add_argument("--name", default=socket.gethostname())
    ap.add_argument("--size", default="1280x720")
    ap.add_argument("--fps", type=int, default=30)
    ap.add_argument("--bitrate", type=int, default=4000, help="kbit/s")
    ap.add_argument("--gop", type=int, default=30, help="frames between IDRs (a desktop looks better with a long one: the sink asks for an IDR after a loss)")
    ap.add_argument("--preset", default="ultrafast", help="x264 speed preset (veryfast: better picture, more CPU)")
    ap.add_argument("--threads", type=int, default=1, help="x264 threads (>1: sliced threads, still one frame of latency)")
    ap.add_argument("--vbv-ms", type=int, default=50, help="x264 VBV buffer in ms (bigger: better key frames, more latency)")
    ap.add_argument("--profile", choices=["baseline", "high"], default="baseline")
    ap.add_argument("--audio", choices=["aac", "desktop", "none"], default="aac")
    ap.add_argument("--tone-hz", type=int, help="continuous quiet test tone instead of AAC timing ticks")
    ap.add_argument("--video", choices=["test", "screen", "portal"], default="test")
    ap.add_argument("--pattern", default="ball")
    ap.add_argument("--portal-token", metavar="FILE", help="remember the --video portal choice in FILE (no picker next time)")
    ap.add_argument("--duration", type=float, default=0, help="seconds, then trigger TEARDOWN")
    ap.add_argument("--align", type=int, default=7, help="mpegtsmux alignment (7 = like GNOME; 0 = no wait)")
    ap.add_argument("--log")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    if a.tone_hz is not None and not 40 <= a.tone_hz <= 16000:
        ap.error("--tone-hz must be in 40..16000")

    if a.video == "portal":
        a.portal = portal_screencast(a.portal_token)	# before the main loop thread: the portal answers arrive here
    loop = GLib.MainLoop()
    threading.Thread(target=loop.run, daemon=True).start()
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("0.0.0.0", a.port))
    ls.listen(1)
    mice = None
    if a.mice:
        mice = mice_source_ready(a.mice, a.name, a.port)
        log("SOURCE_READY sent to %s:7250; waiting for the sink (accept it on the projector)" % a.mice)
    else:
        log("waiting for a sink on port %d" % a.port)
    ls.settimeout(120)
    src = Source(a)
    src.sock, addr = ls.accept()
    src.sink_ip = addr[0]
    src.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    log("sink connected from", addr)
    t0 = time.time()
    try:
        src.run_rtsp()
    except (OSError, KeyboardInterrupt) as e:
        log("RTSP ended:", e)
    if src.pipe:
        src.pipe.set_state(Gst.State.NULL)
    if mice:
        try:
            mice.sendall(struct.pack(">HBB", 4, 1, 2))   # STOP_PROJECTION
        except OSError:
            pass
        mice.close()
    if src.logf:
        src.logf.close()
    log("done after %.1f s, %d video frames sent" % (time.time() - t0, src.frames_sent))


if __name__ == "__main__":
    main()
