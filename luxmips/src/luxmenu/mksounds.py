#!/usr/bin/env python3
"""Generate subtle, tactile UI feedback sounds for LuxMenu (48 kHz stereo S16_LE).

All sounds are synthesized with smooth zero-crossing envelopes (no DC offset,
no digital clicks) and calibrated at gentle levels so they feel refined on the
VF320 projector speaker across the 1..30 luxvol scale:

  nav.wav   (~18 ms) — soft wooden-optical micro-tick on focus/slider move
  ok.wav    (~42 ms) — warm crystalline two-note confirm on OK / toggle / select
  back.wav  (~36 ms) — gentle descending close/return tone on BACK
  bump.wav  (~46 ms) — soft muted low double-thud at list bounds / unavailable
  vol.wav   (~58 ms) — pleasant macOS/Android-inspired warm pop for live volume
"""
import math
import os
import struct
import wave
import numpy as np

SR = 48000
HERE = os.path.dirname(os.path.abspath(__file__))
OUT_DIR = os.path.join(HERE, "sounds")


def write_wav(path, mono):
    # Remove any tiny DC bias and enforce exact zero endpoints
    mono = mono.astype(np.float64)
    mono -= np.mean(mono)
    fade = min(48, len(mono) // 6)
    if fade > 1:
        ramp = 0.5 * (1.0 - np.cos(np.pi * np.arange(fade) / fade))
        mono[:fade] *= ramp
        mono[-fade:] *= ramp[::-1]
    mono = np.clip(mono, -0.95, 0.95)
    pcm = np.round(mono * 32767.0).astype("<i2")
    stereo = np.column_stack((pcm, pcm)).ravel()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(SR)
        wf.writeframes(stereo.tobytes())
    return os.path.getsize(path)


def synth_nav():
    # Ultra-short silky wooden/optical focus tick (~18 ms, peak 0.085)
    n = int(SR * 0.018)
    t = np.arange(n) / SR
    # Smooth 0.7 ms attack, rapid warm decay
    env = (1.0 - np.exp(-t / 0.0005)) * np.exp(-t / 0.0036)
    # Pitch glides slightly down (1550 -> 1150 Hz) like a damped mechanical detent
    phase = 2.0 * math.pi * (1150.0 * t + 400.0 * 0.003 * (1.0 - np.exp(-t / 0.003)))
    sig = 0.75 * np.sin(phase) + 0.25 * np.sin(2.0 * phase + 0.4) * np.exp(-t / 0.0018)
    sig /= np.max(np.abs(sig)) + 1e-12
    return sig * env * 0.085


def synth_ok():
    # Warm glass/marimba rising micro-chime (~44 ms, peak 0.105)
    n = int(SR * 0.044)
    t = np.arange(n) / SR
    # Note 1: A5 (880 Hz), Note 2 delayed 11 ms: E6 (1318.5 Hz)
    e1 = (1.0 - np.exp(-t / 0.0008)) * np.exp(-t / 0.009)
    s1 = np.sin(2.0 * math.pi * 880.0 * t) + 0.18 * np.sin(2.0 * math.pi * 1760.0 * t) * np.exp(-t / 0.004)
    t2 = np.maximum(0.0, t - 0.011)
    m2 = (t >= 0.011).astype(np.float64)
    e2 = m2 * (1.0 - np.exp(-t2 / 0.0009)) * np.exp(-t2 / 0.011)
    s2 = np.sin(2.0 * math.pi * 1318.5 * t2) + 0.15 * np.sin(2.0 * math.pi * 2637.0 * t2) * np.exp(-t2 / 0.004)
    sig = 0.62 * s1 * e1 + 0.72 * s2 * e2
    sig /= np.max(np.abs(sig)) + 1e-12
    return sig * 0.105


def synth_back():
    # Soft descending warm wood-glass return (~38 ms, peak 0.088)
    n = int(SR * 0.038)
    t = np.arange(n) / SR
    e1 = (1.0 - np.exp(-t / 0.0009)) * np.exp(-t / 0.008)
    s1 = np.sin(2.0 * math.pi * 698.46 * t)  # F5
    t2 = np.maximum(0.0, t - 0.009)
    m2 = (t >= 0.009).astype(np.float64)
    e2 = m2 * (1.0 - np.exp(-t2 / 0.0010)) * np.exp(-t2 / 0.010)
    s2 = np.sin(2.0 * math.pi * 523.25 * t2)  # C5
    sig = 0.65 * s1 * e1 + 0.72 * s2 * e2
    sig /= np.max(np.abs(sig)) + 1e-12
    return sig * 0.088


def synth_bump():
    # Tactile muted low bump for boundary / disabled / unavailable (~48 ms, peak 0.115)
    n = int(SR * 0.048)
    t = np.arange(n) / SR
    e1 = (1.0 - np.exp(-t / 0.0012)) * np.exp(-t / 0.0085)
    p1 = 2.0 * math.pi * (165.0 * t + 65.0 * 0.006 * (1.0 - np.exp(-t / 0.006)))
    s1 = np.sin(p1) + 0.35 * np.sin(2.0 * p1) * np.exp(-t / 0.004)
    t2 = np.maximum(0.0, t - 0.018)
    m2 = (t >= 0.018).astype(np.float64)
    e2 = m2 * (1.0 - np.exp(-t2 / 0.0012)) * np.exp(-t2 / 0.009)
    p2 = 2.0 * math.pi * (128.0 * t2 + 42.0 * 0.005 * (1.0 - np.exp(-t2 / 0.005)))
    s2 = np.sin(p2) + 0.25 * np.sin(2.0 * p2) * np.exp(-t2 / 0.004)
    sig = 0.80 * s1 * e1 + 0.60 * s2 * e2
    sig /= np.max(np.abs(sig)) + 1e-12
    return sig * 0.115


def synth_vol():
    # Pleasant macOS-Pop / Android-17 warm marimba droplet for live volume audition (~62 ms, peak 0.20)
    n = int(SR * 0.062)
    t = np.arange(n) / SR
    env = (1.0 - np.exp(-t / 0.0014)) * np.exp(-t / 0.0165)
    # Gentle upward pitch bloom on attack (460 -> 587.33 Hz D5) + warm fifth/octave shimmer
    f0 = 587.33
    phase = 2.0 * math.pi * (f0 * t - 120.0 * 0.0035 * (1.0 - np.exp(-t / 0.0035)))
    sig = (
        0.74 * np.sin(phase)
        + 0.22 * np.sin(2.0 * phase + 0.2) * np.exp(-t / 0.008)
        + 0.16 * np.sin(0.5 * phase) * np.exp(-t / 0.018)
    )
    sig /= np.max(np.abs(sig)) + 1e-12
    return sig * env * 0.20


def synth_timer():
    # Crisp 3-note crystalline bell chime for timer completion (~720 ms, peak 0.52)
    n = int(SR * 0.72)
    t = np.arange(n) / SR
    sig = np.zeros(n, dtype=np.float64)
    for onset, freq, decay in ((0.00, 1046.50, 0.14), (0.14, 1318.51, 0.16), (0.28, 1567.98, 0.24)):
        dt = np.maximum(0.0, t - onset)
        mask = (t >= onset).astype(np.float64)
        env = mask * (1.0 - np.exp(-dt / 0.0025)) * np.exp(-dt / decay)
        tone = (
            0.72 * np.sin(2.0 * math.pi * freq * dt)
            + 0.22 * np.sin(2.0 * math.pi * (2.0 * freq) * dt) * np.exp(-dt / 0.06)
            + 0.08 * np.sin(2.0 * math.pi * (3.0 * freq) * dt) * np.exp(-dt / 0.03)
        )
        sig += tone * env
    sig /= np.max(np.abs(sig)) + 1e-12
    return sig * 0.52


def main():
    items = [
        ("nav.wav", synth_nav()),
        ("ok.wav", synth_ok()),
        ("back.wav", synth_back()),
        ("bump.wav", synth_bump()),
        ("vol.wav", synth_vol()),
        ("timer.wav", synth_timer()),
    ]
    for name, wav in items:
        p = os.path.join(OUT_DIR, name)
        sz = write_wav(p, wav)
        pk = float(np.max(np.abs(wav)))
        print(f"wrote {p:48s} {sz:5d} B  {len(wav)*1000/SR:4.1f} ms  peak={pk:.3f}")


if __name__ == "__main__":
    main()
