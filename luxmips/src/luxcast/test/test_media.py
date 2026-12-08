#!/usr/bin/env python3
"""Send real network video through the phone form of luxcastd-sim.

Requires ffmpeg with libx264. --rtsp also uses PyGObject, GstRtspServer and
the x264enc/rtph264pay GStreamer elements. The sources listen on loopback.
"""
import argparse
from contextlib import ExitStack, contextmanager
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import threading
import time
from urllib.error import HTTPError
from urllib.parse import urlencode, urlsplit
from urllib.request import urlopen


def ffmpeg(*args):
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", *map(str, args)], check=True)


def make_videos(out):
    base = out / "pattern.mp4"
    ffmpeg("-f", "lavfi", "-i", "testsrc2=size=320x192:rate=24", "-t", "5", "-an",
           "-c:v", "libx264", "-threads", "1", "-profile:v", "baseline", "-g", "24",
           "-sc_threshold", "0", "-movflags", "+faststart", base)
    ffmpeg("-i", base, "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000",
           "-c:v", "copy", "-c:a", "libopus", "-shortest", "-movflags", "+faststart", out / "with-audio.mp4")
    ffmpeg("-i", base, "-c:v", "libx264", "-profile:v", "main", "-bf", "2", "-threads", "1",
           "-x264-params", "b-adapt=0", "-movflags", "+faststart", out / "reordered.mp4")
    ffmpeg("-i", base, "-c", "copy", out / "pattern.ts")
    ffmpeg("-i", base, "-c", "copy", "-hls_time", "1", "-hls_list_size", "0",
           "-hls_segment_filename", out / "segment%d.ts", out / "index.m3u8")
    ffmpeg("-i", base, "-t", "1", "-c:v", "mpeg4", "-an", "-movflags", "+faststart", out / "unsupported.mp4")
    ffmpeg("-i", base, "-frames:v", "1", out / "frame.jpg")


class MediaHandler(SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/camera.mjpg":
            return super().do_GET()
        frame = (Path(self.directory) / "frame.jpg").read_bytes()
        part = (f"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: {len(frame)}\r\n\r\n".encode()
                + frame + b"\r\n")
        self.send_response(200)
        self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
        self.end_headers()
        try:
            for _ in range(120):
                self.wfile.write(part)
                time.sleep(1 / 24)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def log_message(self, *args):
        pass


@contextmanager
def http_source(directory):
    with ThreadingHTTPServer(("127.0.0.1", 0), partial(MediaHandler, directory=directory)) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}"
        finally:
            server.shutdown()
            thread.join()


@contextmanager
def rtsp_source():
    import gi
    for namespace in ("Gst", "GstRtsp", "GstRtspServer"):
        gi.require_version(namespace, "1.0")
    from gi.repository import GLib, Gst, GstRtsp, GstRtspServer
    Gst.init(None)
    video = ("videotestsrc is-live=true pattern=ball ! "
                "video/x-raw,format=I420,width=320,height=192,framerate=24/1 ! "
                "x264enc tune=zerolatency key-int-max=24 speed-preset=ultrafast ! "
                "video/x-h264,profile=baseline ! rtph264pay name=pay0 pt=96")
    opus = ("audiotestsrc is-live=true wave=sine ! audio/x-raw,rate=48000,channels=1 ! "
            "opusenc ! rtpopuspay name=pay1 pt=97")
    pipeline = f"( {video} )"
    opus_pipeline = f"( {video} {opus} )"
    Gst.parse_launch(opus_pipeline)  # detects missing elements before attaching the server
    server = GstRtspServer.RTSPServer.new()
    server.set_address("127.0.0.1")
    server.set_service("0")
    mounts = server.get_mount_points()
    for name, transport, launch in (("tcp", GstRtsp.RTSPLowerTrans.TCP, pipeline),
                                    ("udp", GstRtsp.RTSPLowerTrans.UDP, pipeline),
                                    ("av", GstRtsp.RTSPLowerTrans.TCP, opus_pipeline)):
        factory = GstRtspServer.RTSPMediaFactory.new()
        factory.set_protocols(transport)
        factory.set_launch(launch)
        mounts.add_factory("/" + name, factory)
    source_id = server.attach(None)
    assert source_id, "RTSP server could not start"
    loop = GLib.MainLoop()
    thread = threading.Thread(target=loop.run, daemon=True)
    thread.start()
    try:
        yield f"rtsp://127.0.0.1:{server.get_bound_port()}"
    finally:
        loop.quit()
        thread.join()
        GLib.source_remove(source_id)


class Receiver:
    def __init__(self, root, daemon):
        self.state_file = root / "run/luxcast.state"
        self.daemon = daemon
        state = self.until(lambda s: s.get("web"), "waiting for receiver web address")
        self.base_url = state["web"].rstrip("/")

    def page(self, path, fields=None):
        body = None if fields is None else urlencode(fields).encode()
        try:
            response = urlopen(self.base_url + path, data=body, timeout=12)
        except HTTPError as error:
            response = error
        with response:
            return response.status, response.read().decode()

    def until(self, check, description, timeout=10):
        deadline = time.monotonic() + timeout
        state = {}
        while time.monotonic() < deadline:
            if self.daemon.poll() is not None:
                raise AssertionError("receiver exited")
            if self.state_file.exists():
                state = dict(line.split("=", 1) for line in self.state_file.read_text().splitlines() if "=" in line)
                if check(state):
                    return state
            time.sleep(.05)
        raise AssertionError(f"{description}; state={state.get('state')} shown={state.get('shown')} "
                             f"error={state.get('error')}")

    def token(self):
        st = self.until(lambda s: s.get("state") == "waiting" and s.get("qr"), "waiting for QR")
        path = urlsplit(st["qr"]).path
        status, form = self.page(path)
        assert status == 200 and 'action=/cast' in form
        return path.rsplit("/", 1)[1]

    def play(self, url, stop=True, token=None, audio=False):
        status, form = self.page("/cast", {"t": token or self.token(), "addr": url, "audio": int(audio)})
        assert status == 200 and "Casting" in form, f"play returned HTTP {status}"
        st = self.until(lambda s: s.get("state") == "casting" and int(s.get("shown", 0)) >= 18,
                        "waiting for displayed video")
        assert st["video"] == "320x192" and st["errors"] == "0" and st["kind"] == "media"
        assert (int(st["audio_packets"]) > 0) == audio
        if stop:
            status, form = self.page("/stop", {})
            assert status == 200 and "Stopped" in form
        self.until(lambda s: s.get("state") == "waiting", "waiting for receiver to release the session")
        return f"{st['video']}, {st['shown']} shown, {st['errors']} errors"


def run(args, root):
    media = root / "media"
    media.mkdir()
    make_videos(media)
    (root / "run").mkdir()
    (root / "var/lib").mkdir(parents=True)
    conf = root / "luxcast.conf"
    conf.write_text("name=media-test\npairing=always\n")
    with ExitStack() as stack:
        http = stack.enter_context(http_source(media))
        rtsp = stack.enter_context(rtsp_source()) if args.rtsp else None
        log = stack.enter_context((root / "daemon.log").open("w"))
        daemon = subprocess.Popen([args.sim, "-f", "-c", conf], start_new_session=True,
                                  env=dict(os.environ, LUXCAST_ROOT=str(root)),
                                  stdout=log, stderr=log)
        try:
            rx = Receiver(root, daemon)
            tok = rx.token()
            status, _ = rx.page("/cast", {"addr": f"{http}/pattern.mp4"})
            assert status == 403
            for bad in ("rtsp://", "rtsp://127.0.0.1:70000/video", "file:///tmp/video"):
                status, _ = rx.page("/cast", {"addr": bad, "t": tok})
                assert status == 400, f"invalid address returned {status}"
            print("ok   invalid addresses and unpaired playback refused", flush=True)
            for name in ("pattern.mp4", "pattern.ts", "index.m3u8", "camera.mjpg"):
                result = rx.play(f"{http}/{name}", stop=name != "pattern.ts", token=tok if name == "pattern.mp4" else None)
                print(f"ok   HTTP {name}  {result}", flush=True)
            result = rx.play(f"{http}/reordered.mp4", stop=False)
            print(f"ok   reordered H.264 pictures, EOF  {result}", flush=True)
            for sound in (False, True):
                result = rx.play(f"{http}/with-audio.mp4", audio=sound)
                print(f"ok   Opus audio={sound}  {result}", flush=True)
            if rtsp:
                for transport in ("tcp", "udp", "tcp"):
                    result = rx.play(f"{rtsp}/{transport}")
                    print(f"ok   RTSP {transport.upper()}  {result}", flush=True)
                result = rx.play(f"{rtsp}/av", audio=True)
                print(f"ok   RTSP H.264 and Opus  {result}", flush=True)
            status, form = rx.page("/cast", {"t": rx.token(), "addr": f"{http}/unsupported.mp4"})
            assert status == 422 and "H.264" in form, f"unsupported codec returned HTTP {status}"
            print("ok   browser received HTTP 422 with codec guidance", flush=True)
            result = rx.play(f"{http}/pattern.mp4")
            print(f"ok   recovery after unsupported codec  {result}", flush=True)
        finally:
            if daemon.poll() is None:
                os.killpg(daemon.pid, signal.SIGTERM)
            daemon.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sim", nargs="?", type=Path, default=Path(__file__).resolve().parents[1] / "build/host/luxcastd-sim")
    parser.add_argument("--rtsp", action="store_true", help="require real RTSP-over-TCP and RTSP-over-UDP servers")
    parser.add_argument("--output", type=Path, help="keep logs and generated media in a new directory")
    args = parser.parse_args()
    args.sim = args.sim.resolve()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
        run(args, args.output.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="luxcast-media-") as tmp:
            run(args, Path(tmp))
