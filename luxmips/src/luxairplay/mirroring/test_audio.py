"""Run after 'make all', under test-net.sh or another private loopback network namespace.
The renderer is built with LXRX_SIM. Only the simulated sink's PCM writes are captured.
Usage: python test_audio.py /absolute/mirror-build
"""
import os
from pathlib import Path
import re
import shlex
import socket
import struct
import subprocess as sp
import sys
import tempfile
import time

import numpy as np
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

here = Path(__file__).resolve().parent
top = here.parents[3]
out = Path(sys.argv[1]).resolve()
qemu = ["qemu-mipsel", "-cpu", "74Kf"]
engine = out / "obj-engine"
cast = here.parent.parent / "luxcast"
vfh = top / "clean_dev/linux_modern/vfh264"
soft = os.environ.get("SOFT_TC", str(top/"scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-"))
cache = (engine / "CMakeCache.txt").read_text()
ux = Path(re.search(r"^UXPLAY:[^=]+=(.*)$", cache, re.M)[1])


def build(tmp):
    sp.run(["cc", here/"test_audio_encode.c", "-lfdk-aac", "-lm", "-o", tmp/"encode"], check=True)
    # Link the test RTP endpoint to exactly the engine used in the production binary.
    link = shlex.split((engine/"CMakeFiles/luxmirror.dir/link.txt").read_text())
    obj = link.index("CMakeFiles/luxmirror.dir/receiver.c.o")
    link[obj:obj+3] = ["-I"+str(ux/"lib"), str(here/"test_audio_rtp.c"), "-o", str(tmp/"rtp")]
    sp.run(link, cwd=engine, check=True)
    src = (cast/"lxrx.c").read_text()
    marker = "(void)s;\n\twhile (null_delay"
    assert src.count(marker) == 1
    # Tap only the existing simulated sink, after resampling, pacing and volume.
    src = src.replace(marker, 'static FILE *capture;\n\tif (!capture) capture = fopen(getenv("TEST_PCM"), "wb");'
                      '\n\tif (!capture || fwrite(s, 4, frames, capture) != frames) abort();\n\twhile (null_delay')
    (tmp/"lxrx.c").write_text(src)
    sp.run([soft+"gcc", "-msoft-float", "-O2", "-pthread", "-static", "-march=74kc", "-DLXRX_SIM",
            "-I"+str(cast), "-I"+str(vfh), "-I"+str(top/"clean_dev/linux_modern/vfrt"),
            "-I"+str(out/"include"), "-I"+str(out/"ffmpeg-soft/include"), here/"render.c", tmp/"lxrx.c", cast/"lxscreen.c",
            cast/"lxui.c", cast.parent/"luxterm/qrcodegen.c", vfh/"vfh264.c",
            "-L"+str(out/"ffmpeg-soft/lib"), "-lavcodec", "-lavutil", "-lm", "-o", tmp/"render"], check=True)


def audio_state(tmp):
    return dict(row.split("=") for row in (tmp/"luxairmirror.audio").read_text().splitlines())


def test_queue_meter(renderer, video, tones, env, tmp):
    # FDK AAC-ELD access unit from the fixture encoder fed two zero channels.
    silence = bytes.fromhex("14a002a800a10a") + b"\x5a" * 166 + b"\x50"
    unity = 16384

    def count(packets):
        stream = bytearray(struct.pack("!IQ", len(video), 0) + video)
        for i, (au, gain) in enumerate(packets):
            tag = 0x80000000 | (gain << 16) | len(au)
            stream.extend(struct.pack("!IQ", tag, i * 480_000_000 // 44100) + au)
        sp.run(renderer, input=stream, stdout=sp.PIPE, env=env, timeout=10, check=True)
        state = audio_state(tmp)
        assert int(state["queued_frames"]) == 480 * len(packets), state
        assert state["alsa_non_silent_writes"] == "0", state  # Simulated sink
        return int(state["queued_non_silent_packets"])

    signal = [(au, unity) for au in tones[:8]]
    muted = [(au, 0) for au in tones[:8]]
    positive = count(signal)
    assert positive == len(signal)
    assert count(signal + muted) == positive
    assert count(muted) == 0
    assert count([(silence, unity)] * 8) == 0


def test(tmp):
    build(tmp)
    encoded = sp.check_output([tmp/"encode"])
    aus = []
    while encoded:
        n, = struct.unpack_from("!I", encoded)
        assert 16 < n <= len(encoded)-4
        aus.append(encoded[4:4+n])
        encoded = encoded[4+n:]
    video = sp.check_output(["ffmpeg","-loglevel","error","-f","lavfi","-i","color=size=128x96",
                             "-frames:v","1","-c:v","libx264","-tune","zerolatency","-f","h264","pipe:1"])
    env = dict(os.environ, LUXMIRROR_RUN=str(tmp), TEST_PCM=str(tmp/"sink.pcm"))
    render_cmd = ["qemu-mipsel","-cpu","24KEc",tmp/"render"]
    test_queue_meter(render_cmd, video, aus, env, tmp)
    with sp.Popen(render_cmd, stdin=sp.PIPE, stdout=sp.PIPE, env=env) as renderer:
        renderer.stdin.write(struct.pack("!IQ",len(video),time.time_ns()//1000)+video)
        renderer.stdin.flush()
        with sp.Popen(qemu+[tmp/"rtp"], stdin=sp.PIPE, stdout=renderer.stdin, stderr=sp.PIPE) as adapter:
            ctrl, data = map(int, adapter.stderr.readline().split())
            def command(c):
                adapter.stdin.write(c)
                adapter.stdin.flush()
                assert adapter.stderr.read(1) == c
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
                start = 47000
                udp.sendto(struct.pack("!BBHIQI",0x90,0xd4,4,start,42<<32,start+7497),("127.0.0.1",ctrl))
                time.sleep(.04)
                sent = 0
                cipher = Cipher(algorithms.AES(bytes(range(16))), modes.CBC(bytes(range(16,32))))
                for segment, cmd in enumerate((b"",b"v",b"m",b"x",b"r")):
                    if cmd: command(cmd)
                    if cmd == b"r": command(b"f")
                    deadline = time.monotonic()
                    for au in aus[:60]:
                        crypt = cipher.encryptor()
                        blocks = len(au) & ~15
                        payload = crypt.update(au[:blocks]) + crypt.finalize() + au[blocks:]
                        assert payload != au
                        h = struct.pack("!BBHII",0x80,96,1500+sent,start+480*sent,17)
                        udp.sendto(h+payload,("127.0.0.1",data))
                        sent += 1
                        deadline += 480/44100
                        time.sleep(max(0,deadline-time.monotonic()))
                time.sleep(.3)
            adapter.stdin.close()
            assert adapter.wait(timeout=5) == 0
        renderer.stdin.close()
        assert renderer.wait(timeout=8) == 0
        assert renderer.stdout.read() == b"PI"
    state = audio_state(tmp)
    non_silent = int(state.pop("queued_non_silent_packets"))
    assert non_silent == 120, non_silent  # Two unmuted 60-AU segments
    assert state == {"active":"0","eld_packets":"240","decoded_frames":"115200",
                     "queued_frames":"115200","alsa_frames_written":"0","alsa_non_silent_writes":"0"}, state
    pcm = np.fromfile(tmp/"sink.pcm", dtype="<i2").reshape(-1,2).astype(float)
    # Inspect short windows to tolerate startup silence and scheduler drift.
    def peaks(ch,hz):
        count=2048
        windows=pcm[:len(pcm)//count*count,ch].reshape(-1,count)
        # lxrx intentionally adjusts the output rate to follow the sender clock.
        # Measure the tone within +/-1% and reject energy in the other channel's band.
        freq = hz * np.linspace(.99, 1.01, 17)
        hann = np.hanning(count)
        bins = np.exp(2j*np.pi*np.outer(np.arange(count), freq)/48000)
        return np.max(np.abs((windows * hann) @ bins), axis=1) * (2/hann.sum())
    for ch,hz,other,amp in [(0,997,1511,6000),(1,1511,997,4000)]:
        levels=peaks(ch,hz)
        assert np.sum(abs(levels-amp)<amp*.12) >= 5, levels
        assert np.sum(abs(levels-amp*.501)<amp*.07) >= 5, levels
        assert max(peaks(ch,other)) < amp*.18
    last = pcm[-12000:]
    assert np.max(abs(last)) == 0
    print(f"MIPS encrypted RTP: 240 AAC-ELD AUs, {non_silent} non-silent blocks queued, 115200 stereo frames, both sink tones, -6 dB and mute; legacy P/I and format rejection passed.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test(Path(directory))
