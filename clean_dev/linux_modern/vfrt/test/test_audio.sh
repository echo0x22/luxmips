#!/bin/bash
# The SCPU audio kernels under qemu-mipsel (74Kf model: the harness links glibc, which is MIPS32 R2;
# `make r1-check` covers the instruction set of the real image). Output vs ffmpeg's own decode.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); V=$HERE/..; TC=${TC:-$V/../toolchain-7x/bin/mipsel-linux-}
TP=$V/../../../scratchpad/third_party; W=${W:-$(mktemp -d)}
SC="-mips32 -EL -msoft-float -mno-abicalls -fno-pic -G0 -O2 -fno-stack-protector -isystem $V/include"
"${TC}gcc" $SC -DVFRT_TEST -I"$V" -I"$TP/dl-faad2/faad2/include" -I"$TP/dl-opus/opus-1.5.2/include" -c -o "$W/ka.o" "$V/kernels_audio.c"
"${TC}gcc" -O2 -static -o "$W/audio_test" "$HERE/audio_test.c" "$W/ka.o" "$TP/dl-faad2/build-scpu/libfaad_scpu.a" \
	"$TP/dl-opus/build-scpu/.libs/libopus.a" 2>&1 | grep -v "uses -m.*-float" || true
ffmpeg -loglevel error -y -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=3,aformat=channel_layouts=stereo" \
	-af "volume=0.5" -c:a aac -b:a 128k -f adts "$W/t44.aac"
ffmpeg -loglevel error -y -i "$W/t44.aac" -ar 48000 -ac 2 -f s16le "$W/t44.ref"
python3 - "$W" <<'PY'
import sys, struct, gi
gi.require_version("Gst", "1.0"); from gi.repository import Gst
Gst.init(None); W = sys.argv[1]
p = Gst.parse_launch("audiotestsrc num-buffers=300 wave=sine freq=523 volume=0.5 ! audio/x-raw,rate=48000,channels=2 "
                     "! opusenc bitrate=128000 frame-size=10 audio-type=restricted-lowdelay ! appsink name=s sync=false")
s = p.get_by_name("s"); p.set_state(Gst.State.PLAYING); out = open(W + "/t.pkt", "wb")
while True:
    smp = s.emit("pull-sample")
    if smp is None: break
    b = smp.get_buffer(); d = b.extract_dup(0, b.get_size()); out.write(struct.pack("<I", len(d)) + d)
p.set_state(Gst.State.NULL)
PY
for m in adts asc; do qemu-mipsel -cpu 74Kf "$W/audio_test" $m "$W/t44.aac" "$W/$m.s16"; done
qemu-mipsel -cpu 74Kf "$W/audio_test" opus "$W/t.pkt" "$W/opus.s16"
python3 - "$W" <<'PY'
import sys, numpy as np
W = sys.argv[1]
def snr(a, ref):
    n = min(len(a), len(ref)); best = -99
    for lag in range(-3000, 3001, 1):         # decoders differ in priming delay: align first
        x = a[max(0, lag):n + min(0, lag)].astype(float); y = ref[max(0, -lag):n - max(0, lag)][:len(x)].astype(float)
        if len(x) < 48000: continue
        e = np.sum((x - y) ** 2); best = max(best, 10 * np.log10(np.sum(y ** 2) / max(e, 1)))
    return best
ref = np.frombuffer(open(W + "/t44.ref", "rb").read(), np.int16)[::2]
ok = True
for m in ["adts", "asc"]:
    a = np.frombuffer(open(f"{W}/{m}.s16", "rb").read(), np.int16)[::2]
    s = snr(a[48000:], ref[48000:]); print(f"AAC {m}: {len(a)/48000:.2f} s, SNR vs ffmpeg {s:.1f} dB"); ok &= s > 30
o = np.frombuffer(open(W + "/opus.s16", "rb").read(), np.int16)[::2].astype(float)
f = np.abs(np.fft.rfft(o[4800:4800 + 48000])); pk = np.argmax(f) * 48000 / 48000
print(f"Opus: {len(o)/48000:.2f} s, peak at {pk:.0f} Hz (523 sent), rms {np.sqrt(np.mean(o**2)):.0f}"); ok &= abs(pk - 523) < 3
print("test_audio:", "OK" if ok else "FAILED"); sys.exit(0 if ok else 1)
PY
