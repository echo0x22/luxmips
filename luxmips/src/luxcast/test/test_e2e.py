#!/usr/bin/env python3
"""End to end on the laptop: scripts/luxcast (test source: x264 + Opus) -> LXC2 -> luxcastd-sim
(the real daemon, sessions, crypto and lxrx timing; decoder, plane and ALSA simulated).

Checks: pairing with the PIN from /run/luxcast.state (as the menu would show it), a wrong PIN is
refused, the paired laptop reconnects without a PIN, frames are shown, latency is reported, the
state file says casting/waiting. Usage: test_e2e.py build/host/luxcastd-sim [seconds]"""
import copy, importlib.machinery, importlib.util, os, shutil, socket, struct, subprocess, sys, tempfile, threading, time
from contextlib import ExitStack
from unittest.mock import Mock

HERE = os.path.dirname(os.path.abspath(__file__))
SIM = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "../build/host/luxcastd-sim"))
SECS = float(sys.argv[2]) if len(sys.argv) > 2 else 8
root = tempfile.mkdtemp(prefix="luxcast-e2e-")
os.makedirs(os.path.join(root, "run")); os.makedirs(os.path.join(root, "var/lib"))
open(os.path.join(root, "luxcast.conf"), "w").write("name=sim-projector\npairing=always\n")
cfg = os.path.join(root, "laptop"); os.makedirs(cfg)

loader = importlib.machinery.SourceFileLoader("luxcast", os.path.join(HERE, "../../../../scripts/luxcast"))
spec = importlib.util.spec_from_loader("luxcast", loader); L = importlib.util.module_from_spec(spec); loader.exec_module(L)
L.CFG, L.RUN = cfg, cfg
state_path = os.path.join(root, "run/luxcast.state")

def state():
    try: return dict(l.strip().split("=", 1) for l in open(state_path) if "=" in l)
    except OSError: return {}

def pin_from_state(_name):
    for _ in range(50):
        if state().get("pin"): return state()["pin"]
        time.sleep(0.1)
    raise RuntimeError("no PIN in the state file")

fails = 0
def check(name, ok, extra=""):
    global fails
    print(("ok   " if ok else "FAIL ") + name + (f"  ({extra})" if extra else ""))
    fails += not ok

d = subprocess.Popen([SIM, "-f", "-c", os.path.join(root, "luxcast.conf")], env=dict(os.environ, LUXCAST_ROOT=root),
                     stderr=open(os.path.join(root, "daemon.log"), "w"))
time.sleep(0.5)
try:
    check("state waiting", state().get("state") == "waiting", state().get("state"))
    ident = {"cid": os.urandom(16).hex(), "name": "e2e-laptop"}
    # wrong PIN first: refused, counted
    try:
        L.handshake("127.0.0.1", ident, lambda n: "000000" if pin_from_state(n) != "000000" else "111111")
        check("wrong PIN refused", False)
    except L.CastError as e:
        check("wrong PIN refused", "PIN" in str(e), str(e))
    time.sleep(0.3)
    prefs = os.path.join(root, "var/lib/luxmips")
    os.makedirs(prefs)
    with open(os.path.join(prefs, "cast-latency"), "w") as f:
        f.write("60 ms\n")
    s, chan, pname = L.handshake("127.0.0.1", ident, pin_from_state)
    check("paired", pname == "sim-projector")

    class A: pass
    a = A()
    a.host, a.fps, a.size, a.bitrate, a.min_bitrate, a.audio_bitrate = "127.0.0.1", 60, (1280, 720), 6000, 1500, 128
    a.no_audio, a.preset, a.threads, a.vbv, a.max_inflight, a.max_age, a.fg, a.source = False, "superfast", 4, 120, 4, 120, True, "test"
    c = L.Cast(a, chan, pname)
    t = threading.Thread(target=c.run); t.start()
    time.sleep(SECS)
    st = state()
    c.stop.set(); t.join(10)
    s.close()
    lat = sorted(c.lat)
    print(f"\nprojector stats: {c.stats}")
    check("state casting", st.get("state") == "casting", st.get("state"))
    check("buffer changed after daemon startup", int(c.stats.get("latency_ms", -1)) == 60, c.stats.get("latency_ms"))
    check("frames shown", int(c.stats.get("shown", 0)) > SECS * 40, c.stats.get("shown"))
    check("latency measured", len(lat) > 50, f"p50 {lat[len(lat)//2]//1000 if lat else '-'} ms, p95 {lat[int(len(lat)*.95)]//1000 if lat else '-'} ms")
    check("audio flowing", int(c.stats.get("audio_ms", 0)) > 0 or "audio_late" in c.stats, c.stats.get("audio_ms"))
    time.sleep(1.0)
    check("state back to waiting", state().get("state") == "waiting", state().get("state"))
    # The receiver's cryptographic ID persists when a second address reaches it.
    def no_pin(_):
        raise AssertionError("already paired receiver asked for a PIN")
    s2, chan2, peer = L.handshake("localhost", ident, no_pin)
    paired = L.load("servers.json", {})
    check("same pairing through a different address", len(paired) == 1 and next(iter(paired.values()))["host"] == "localhost")

    android = copy.copy(a)
    android.size, android.fps, android.fg = (640, 368), 20, False
    relay = L.Cast(android, chan2, peer)
    ready = threading.Event()
    relay.on_ready = lambda _: ready.set()
    with ExitStack() as cleanup:
        cleanup.callback(s2.close)
        video, vw = socket.socketpair()
        audio, aw = socket.socketpair()
        for sock in (video, vw, audio, aw):
            cleanup.enter_context(sock)

        # Real h264 IDR, followed by complete silence on both scrcpy sockets.
        # Annex-B stream parsing alone used to wait indefinitely for another NAL.
        def still(spec):
            return subprocess.check_output(["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", spec,
                                            "-frames:v", "1", "-c:v", "libx264", "-tune", "zerolatency",
                                            "-f", "h264", "pipe:1"])
        frame = still("color=c=navy:s=320x240")
        rotated = still("color=c=white:s=240x320")
        pcm = subprocess.check_output(["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
                                       "sine=frequency=330:sample_rate=48000", "-t", "1", "-ac", "2", "-f", "s16le", "pipe:1"])
        def packet(writer, pts, payload):
            header = struct.pack(">QI", pts, len(payload))
            writer.sendall(header[:3])
            writer.sendall(header[3:] + payload)
        relay.android = L.AndroidStreams(video, audio, Mock(poll=lambda: None))
        sender = threading.Thread(target=relay.run)
        sender.start()
        try:
            start = L.now_us()
            packet(vw, (1 << 61) | start, frame)
            check("single Android frame shown while playback audio is idle", ready.wait(5), relay.stats.get("shown"))
            # A new SPS after rotation replaces the held picture inside the same landscape canvas.
            portrait = threading.Event()
            def fitted_frame(pad, info):
                buf = info.get_buffer()
                y = android.size[1] // 2 * android.size[0]
                if buf.extract_dup(y, 1)[0] < 30 and buf.extract_dup(y + android.size[0] // 2, 1)[0] > 210:
                    portrait.set()
                return relay.Gst.PadProbeReturn.OK
            relay.pipe.get_by_name("vq").get_static_pad("src").add_probe(relay.Gst.PadProbeType.BUFFER, fitted_frame)
            packet(vw, (1 << 61) | L.now_us(), rotated)
            check("portrait picture replaces held landscape frame with correct letterboxing", portrait.wait(3))
            # The tablet starts playing an independent stereo track later in the same session.
            for i in range(100):
                packet(aw, L.now_us(), pcm[i * 1920:(i + 1) * 1920])
                time.sleep(.01)
            check("Android stereo playback joins the running video", int(relay.stats.get("audio_ms", 0)) > 0, relay.stats)
            expected_peak = max(abs(value) for value, in struct.iter_unpack("<h", pcm))
            check("source counters distinguish held pictures and actual sound",
                  relay.android_stats == {"video_frames": 2, "audio_frames": 48000, "audio_peak_s16": expected_peak},
                  relay.android_stats)
        finally:
            relay.stop.set()
            sender.join(5)
        check("Android relay exits", not sender.is_alive() and relay.media_error is None)
    time.sleep(.5)
    s3, chan3, _ = L.handshake("127.0.0.1", ident, no_pin)
    check("original address still authenticates without a PIN", len(L.load("servers.json", {})) == 1)
    s3.close()

finally:
    d.terminate(); d.wait(5)
    print(open(os.path.join(root, "daemon.log")).read()[-1500:])
    shutil.rmtree(root, ignore_errors=True)
print("test_e2e:", "OK" if not fails else f"{fails} failures")
sys.exit(1 if fails else 0)
