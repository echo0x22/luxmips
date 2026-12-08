#!/usr/bin/python3
"""Exercise the complete MS-MICE/RTSP/RTP receiver on an isolated loopback network."""
import array
import math
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
RUN = Path("/run")
SINK = RUN / "luxmiracast.status"


def player():
    assert sys.argv[1:] == ["-"], sys.argv
    mask = signal.pthread_sigmask(signal.SIG_BLOCK, [])
    mode = (RUN / "mode").read_text()
    if mode == "stall":
        # Publish readiness only after the stall is in force.
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
    (RUN / "player-info.tmp").write_text(f"{os.getpid()} {int(signal.SIGTERM in mask)}")
    (RUN / "player-info.tmp").replace(RUN / "player-info")
    if mode == "stall":
        while True:
            signal.pause()
    with (RUN / "audio.raw").open("wb", buffering=0) as out:
        while data := os.read(0, 8192):
            out.write(data)


def wait_for(condition, timeout, message):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if result := condition():
            return result
        time.sleep(0.02)
    raise AssertionError(message)


def status():
    if SINK.exists():
        return dict(line.split("=", 1) for line in SINK.read_text().splitlines())
    return {}


def measure_pcm():
    raw = (RUN / "audio.raw").read_bytes()
    assert len(raw) % 4 == 0
    stereo = array.array("h", raw)
    if sys.byteorder != "little":
        stereo.byteswap()
    channels = [stereo[0::2], stereo[1::2]]
    assert len(channels[0]) >= 48000, len(channels[0])
    # Exclude encoder priming at both ends. Check polarity and amplitude on both channels.
    tones = []
    for chan in channels:
        s = chan[8000:40000]
        crossings = sum(a < 0 <= b for a, b in zip(s, s[1:]))
        hz = crossings * 48000 / len(s)
        rms = math.sqrt(sum(x * x for x in s) / len(s))
        assert abs(hz - 587) < 3 and 400 < rms < 4000, (hz, rms)
        tones.append(round(hz, 1))
    print(f"decoded {len(raw) // 4} stereo frames, L/R tones {tones} Hz", flush=True)


def run_session(mode, index):
    for f in ["player-info", "audio.raw"]:
        (RUN / f).unlink(missing_ok=True)
    (RUN / "mode").write_text(mode)
    args = [sys.executable, str(HERE / "wfd_source.py"), "--mice", "127.0.0.1",
            "--name", "Audio fixture", "--port", str(7340 + index), "--duration", "2.6",
            "--size", "640x480", "--fps", "30", "--bitrate", "768", "--tone-hz", "587"]
    with (RUN / f"source-{index}.log").open("wb") as log:
        proc = subprocess.Popen(args, stdout=log, stderr=log)
        try:
            wait_for(lambda: status().get("state") == "playing", 5, "no RTSP PLAY")
            if mode != "video-only":
                wait_for(lambda: (RUN / "player-info").exists(), 4, "no PCM process")
                pid, blocked = map(int, (RUN / "player-info").read_text().split())
            active = wait_for(lambda: (s if (s := status()).get("fps", "0.0") != "0.0" else None),
                              4, "no picture with audio session active")
            assert active["via"] == "mice", active
            assert active["audio"] == ("none" if mode == "video-only" else "AAC"), active
            proc.wait(timeout=6)
            assert proc.returncode == 0
            start = time.monotonic()
            wait_for(lambda: status().get("state") == "idle", 2, "TEARDOWN never returned to idle")
            if mode == "video-only":
                assert not (RUN / "player-info").exists()
            else:
                assert not Path(f"/proc/{pid}").exists(), pid
                assert not blocked, "vf-play inherited blocked SIGTERM"
                assert int(active["pcm_frames"]) > 0, active
            if mode == "capture":
                measure_pcm()
            print(f"{mode}: playing, video {active['fps']} fps, idle within "
                  f"{time.monotonic() - start:.2f}s of sender exit", flush=True)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()


def inside(binary, emulator):
    wrapper = [emulator] if emulator else []
    for flags, modes in [([], ["capture", "stall", "capture"]), (["--video-only"], ["video-only"])]:
        with (RUN / "receiver.log").open("ab") as log:
            proc = subprocess.Popen([*wrapper, binary, "--auto-accept", "--no-ui", "--no-p2p", *flags],
                                    stdout=log, stderr=log)
            try:
                wait_for(lambda: status().get("state") == "idle", 3, "no receiver")
                for i, mode in enumerate(modes):
                    run_session(mode, i)
            finally:
                proc.terminate()
                try:
                    proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()


if __name__ == "__main__":
    if Path(sys.argv[0]).name == "vf-play":
        player()
    elif sys.argv[1:2] == ["--inside"]:
        inside(*sys.argv[2:])
    else:
        binary = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else HERE.parent / "build/luxmiracast-host"
        emulator = sys.argv[2] if len(sys.argv) > 2 else ""
        with tempfile.TemporaryDirectory() as tmp:
            cmd = ["bwrap", "--die-with-parent", "--unshare-net", "--unshare-pid", "--ro-bind", "/", "/",
                   "--proc", "/proc", "--dev", "/dev", "--bind", tmp, "/run", "--tmpfs", "/tmp",
                   "--tmpfs", "/usr/local/bin", "--ro-bind", str(Path(__file__).resolve()), "/usr/local/bin/vf-play",
                   "--setenv", "XDG_CACHE_HOME", "/tmp", "--", sys.executable,
                   str(Path(__file__).resolve()), "--inside", str(binary), emulator]
            result = subprocess.run(cmd, timeout=50)
            if result.returncode:
                for log in sorted(Path(tmp).glob("*.log")):
                    print(log.name, log.read_text()[-1800:], file=sys.stderr)
                raise SystemExit(result.returncode)
