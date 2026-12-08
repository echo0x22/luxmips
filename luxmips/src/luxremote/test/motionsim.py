#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic hand-held phone motion and what an Android phone's sensors report for it, for
test/gyrotest.py (the page in headless Chrome, DevTools virtual sensors).

Frames: the W3C/Android device frame (x = right of the portrait screen, y = its top, z = out of the
screen) and the world (X right, Y toward the wall, Z up). The attitude is
R(t) = Rz(yaw) . Rx(pitch) . Ry(roll about the aim) . R_grip (device -> world), so the ideal laser
follows (yaw, pitch) exactly in any grip: yaw + = counter-clockwise seen from above = the aim turns
LEFT, pitch + = the aim rises. Angles in degrees; rates to the sensors in rad/s, as Chrome's
DevTools sensor overrides take them. The model follows a host study of the page's gyro handling."""
import math
import numpy as np

FS = 1000.0                     # simulation rate (Hz)
G = 9.81


def rx(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])


def ry(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])


def rz(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])


def mat2quat(R):
    """[w, x, y, z] of a rotation matrix"""
    t = np.trace(R)
    if t > 0:
        s = math.sqrt(t + 1.0) * 2
        return np.array([0.25 * s, (R[2, 1] - R[1, 2]) / s, (R[0, 2] - R[2, 0]) / s, (R[1, 0] - R[0, 1]) / s])
    i = int(np.argmax([R[0, 0], R[1, 1], R[2, 2]]))
    if i == 0:
        s = math.sqrt(1.0 + R[0, 0] - R[1, 1] - R[2, 2]) * 2
        return np.array([(R[2, 1] - R[1, 2]) / s, 0.25 * s, (R[0, 1] + R[1, 0]) / s, (R[0, 2] + R[2, 0]) / s])
    if i == 1:
        s = math.sqrt(1.0 + R[1, 1] - R[0, 0] - R[2, 2]) * 2
        return np.array([(R[0, 2] - R[2, 0]) / s, (R[0, 1] + R[1, 0]) / s, 0.25 * s, (R[1, 2] + R[2, 1]) / s])
    s = math.sqrt(1.0 + R[2, 2] - R[0, 0] - R[1, 1]) * 2
    return np.array([(R[1, 0] - R[0, 1]) / s, (R[0, 2] + R[2, 0]) / s, (R[1, 2] + R[2, 1]) / s, 0.25 * s])


GRIPS = {
    # name: (R_grip, screen.orientation.angle)
    "flat":        (np.eye(3), 0),                                          # lying flat, top toward the wall
    "tilt25":      (rx(math.radians(25)), 0),                               # remote grip, top raised 25 deg
    "couch45":     (rx(math.radians(45)), 0),
    "upright85":   (rx(math.radians(85)), 0),                               # camera grip, back toward the wall
    "landscape25": (rx(math.radians(25)) @ rz(math.radians(90)), 90),       # landscape: content top = device +x
    "rolled35":    (ry(math.radians(35)) @ rx(math.radians(25)), 0),        # remote grip rolled 35 deg in the hand
}


def minjerk(t, t0, t1, a, b):
    if t <= t0:
        return a
    if t >= t1:
        return b
    s = (t - t0) / (t1 - t0)
    return a + (b - a) * (10 * s ** 3 - 15 * s ** 4 + 6 * s ** 5)


def segs(t, pts):
    """piecewise minimum-jerk path through [(time, value), ...]"""
    if t <= pts[0][0]:
        return pts[0][1]
    for (t0, a), (t1, b) in zip(pts, pts[1:]):
        if t <= t1:
            return minjerk(t, t0, t1, a, b)
    return pts[-1][1]


def ramp(rate, t0, t1):
    """rate deg/s from t0 to t1, then held (a turn at a constant speed)"""
    return lambda t: rate * (min(t, t1) - t0) if t > t0 else 0.0


def bandnoise(n, fs, f_lo, f_hi, rms, rng):
    x = rng.standard_normal(n)
    X = np.fft.rfft(x)
    f = np.fft.rfftfreq(n, 1 / fs)
    X[(f < f_lo) | (f > f_hi)] = 0
    y = np.fft.irfft(X, n)
    return y / (np.std(y) + 1e-12) * rms


class Trace:
    def __init__(self, name, T, yaw, pitch, roll=lambda t: 0.0, grip="tilt25", tremor=True, lever=0.30,
                 bias_dps=(0.08, -0.05, 0.12), gyro_noise_dps=0.05, acc_noise=0.02, seed=1):
        self.name, self.T, self.grip = name, T, grip
        Rg, self.angle = GRIPS[grip]
        n = int(T * FS) + 1
        rng = np.random.default_rng(seed)
        t = np.arange(n) / FS
        ty = np.zeros(n)
        tp = np.zeros(n)
        if tremor:                                  # physiological tremor 8-12 Hz + slow wander
            ty = bandnoise(n, FS, 8, 12, 0.06, rng) + bandnoise(n, FS, 0.05, 1.0, 0.15, rng)
            tp = bandnoise(n, FS, 8, 12, 0.06, rng) + bandnoise(n, FS, 0.05, 1.0, 0.15, rng)
        self.t = t
        self.yaw = np.array([yaw(x) for x in t]) + ty         # degrees (the ideal laser output)
        self.pitch = np.array([pitch(x) for x in t]) + tp
        self.roll = np.array([roll(x) for x in t])
        self.R = np.empty((n, 3, 3))
        for i in range(n):
            self.R[i] = rz(math.radians(self.yaw[i])) @ rx(math.radians(self.pitch[i])) @ ry(math.radians(self.roll[i])) @ Rg
        # body angular velocity from R(t)^T R(t+dt) (rad/s, device frame)
        self.w = np.zeros((n, 3))
        for i in range(n - 1):
            dR = self.R[i].T @ self.R[i + 1]
            ang = math.acos(max(-1.0, min(1.0, (np.trace(dR) - 1) / 2)))
            if ang < 1e-12:
                continue
            axis = np.array([dR[2, 1] - dR[1, 2], dR[0, 2] - dR[2, 0], dR[1, 0] - dR[0, 1]]) / (2 * math.sin(ang))
            self.w[i] = axis * ang * FS
        self.w[-1] = self.w[-2]
        # the phone sits `lever` metres in front of the elbow along the aim ray: linear acceleration
        aim = np.array([self.R[i] @ np.linalg.inv(Rg) @ np.array([0, 1.0, 0]) for i in range(n)])
        pos = lever * aim
        acc = np.gradient(np.gradient(pos, 1 / FS, axis=0), 1 / FS, axis=0)
        k = 15                                    # smooth the numerical second derivative (15 ms)
        ker = np.ones(k) / k
        self.alin = np.stack([np.convolve(acc[:, j], ker, mode="same") for j in range(3)], axis=1)
        self.bias = np.radians(np.array(bias_dps))
        self.gn, self.an = math.radians(gyro_noise_dps), acc_noise
        self.rng = np.random.default_rng(seed + 100)

    def idx(self, tt):
        return int(min(len(self.t) - 1, max(0, round(tt * FS))))

    def sample(self, tt, rest=False):
        """(gyro rad/s, accelerometer m/s^2 incl. gravity, quaternion [w,x,y,z]) at time tt; rest: the
        phone held still in that pose (no rotation, no linear acceleration: a pose repeated with its
        own rate would turn the phone for as long as it is repeated)"""
        i = self.idx(tt)
        R = self.R[i]
        gyro = (0 if rest else self.w[i]) + self.bias + self.rng.standard_normal(3) * self.gn
        f_world = (0 if rest else self.alin[i]) + np.array([0, 0, G])
        acc = R.T @ f_world + self.rng.standard_normal(3) * self.an
        return gyro, acc, mat2quat(R)

    def truth(self, tt):
        i = self.idx(tt)
        return self.yaw[i], self.pitch[i]


def S(name, **kw):
    """the scenario set"""
    hold = lambda t: 0.0
    if name == "still":
        return Trace(name, 8.0, hold, hold, **kw)
    if name == "still_table":                       # on the table: no tremor
        kw.setdefault("grip", "flat")
        return Trace(name, 8.0, hold, hold, tremor=False, **kw)
    if name == "slowpan":
        return Trace(name, 9.0, lambda t: segs(t, [(1, 0), (4, 15), (5, 15), (8, 0)]), hold, **kw)
    if name == "flick":
        return Trace(name, 4.5, lambda t: segs(t, [(1, 0), (1.15, 20), (2.2, 20), (2.35, 0)]), hold, **kw)
    if name == "pitch":
        return Trace(name, 7.0, hold, lambda t: segs(t, [(1, 0), (2, 8), (3, 8), (4, -8), (5, -8), (6, 0)]), **kw)
    if name == "circle":
        return Trace(name, 7.0, lambda t: 10 * math.sin(2 * math.pi * 0.5 * max(0, t - 1)) * min(1, max(0, t - 1)),
                     lambda t: 6 * (math.cos(2 * math.pi * 0.5 * max(0, t - 1)) - 1) * min(1, max(0, t - 1)), **kw)
    if name == "roll90":                            # turn the phone 90 deg in the hand about the aim, and back
        return Trace(name, 6.0, hold, hold, roll=lambda t: segs(t, [(1, 0), (2.5, 90), (3.5, 90), (5, 0)]), **kw)
    if name == "slowcreep":                         # 1.2 deg/s for 6 s, then hold
        kw.setdefault("tremor", False)
        return Trace(name, 11.0, lambda t: 1.2 * min(6.0, max(0.0, t - 1)), hold, **kw)
    if name == "bigpan":                            # 40 deg left and back (past the picture's edge at the default speed)
        return Trace(name, 7.0, lambda t: segs(t, [(1, 0), (2.5, 40), (3.5, 40), (5, 0)]), hold, **kw)
    raise KeyError(name)
