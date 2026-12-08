#!/usr/bin/env python3
"""Encode the LuxMIPS intro as LXA1 (delta runs, framebuffer byte/row order) + chime WAV."""
import os, struct, sys, math, wave
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_splash as g                                          # the layers and timeline, beside this script

FPS, DUR, GAP = 20, 2.7, 12          # frames/s, seconds, merge runs closer than GAP pixels
L = g.build_layers()

def fb_bytes(img):
    a = np.asarray(img.convert("RGB"))
    bgra = np.dstack([a[:, :, 2], a[:, :, 1], a[:, :, 0], np.full(a.shape[:2], 255, np.uint8)])
    return np.ascontiguousarray(bgra[::-1]).reshape(-1, 4)      # stored bottom-up, like splash.bgra

n = int(DUR * FPS) + 1
frames = [fb_bytes(g.frame_at(L, i / FPS)) for i in range(n)]
final = fb_bytes(g.compose(L))
frames.append(final)                                            # settle exactly on the still splash

out = bytearray(); maxb = 0; sizes = []
prev = None
for f in frames:
    if prev is None:
        runs = [(0, len(f))]
    else:
        ch = np.flatnonzero(np.any(f != prev, axis=1))
        runs = []
        if len(ch):
            brk = np.flatnonzero(np.diff(ch) > GAP)
            starts = np.concatenate(([ch[0]], ch[brk + 1])); ends = np.concatenate((ch[brk], [ch[-1]]))
            runs = [(int(s), int(e - s + 1)) for s, e in zip(starts, ends)]
    table = b"".join(struct.pack("<II", s, c) for s, c in runs)
    data = b"".join(f[s:s + c].tobytes() for s, c in runs)
    blob = table + data
    out += struct.pack("<II", len(runs), len(blob)) + blob
    maxb = max(maxb, len(blob)); sizes.append(len(blob)); prev = f
head = b"LXA1" + struct.pack("<IIIII", g.W, g.H, FPS, len(frames), maxb)
open("intro.lxa", "wb").write(head + out)
print("frames", len(frames), "file MiB %.1f" % ((len(head) + len(out)) / 2**20), "max frame KiB", maxb // 1024,
      "median delta KiB", sorted(sizes[1:])[len(sizes) // 2] // 1024)
open("splash-final.bgra", "wb").write(final.tobytes())

# chime: three soft bell notes rising with the light (48 kHz stereo, peak 0.275 FS, set below)
SR = 48000; T = 2.6; t = np.arange(int(SR * T)) / SR
def bell(f0, at, dur, amp):
    x = t - at; m = x >= 0
    env = np.where(m, (1 - np.exp(-np.clip(x, 0, None) / 0.006)) * np.exp(-np.clip(x, 0, None) / dur), 0.0)
    s = np.sin(2 * math.pi * f0 * x) + 0.35 * np.sin(2 * math.pi * 2.0 * f0 * x) * np.exp(-np.clip(x, 0, None) / (dur * .5)) \
        + 0.12 * np.sin(2 * math.pi * 3.01 * f0 * x) * np.exp(-np.clip(x, 0, None) / (dur * .3))
    return amp * env * s
mono = bell(293.66, 0.05, 0.9, 0.55) + bell(440.0, 0.50, 0.8, 0.50) + bell(587.33, 0.95, 1.1, 0.55) + bell(880.0, 0.95, 0.7, 0.18)
mono *= np.clip((T - t) / 0.25, 0, 1)                           # no click at the end
mono = 0.275 * mono / np.max(np.abs(mono))   # 45 % below the first chime's 0.5 FS, which was too loud
st = np.stack([mono, np.roll(mono, 48)], axis=1)                # 1 ms inter-channel offset for width
w = wave.open("intro.wav", "wb"); w.setnchannels(2); w.setsampwidth(2); w.setframerate(SR)
w.writeframes((st * 32767).astype("<i2").tobytes()); w.close(); print("wrote intro.wav %.1f s" % T)
