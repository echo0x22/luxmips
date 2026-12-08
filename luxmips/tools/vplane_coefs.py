#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Scaler coefficient tables of the video plane (DE "main picture", register 0x1e4).

The display engine reads a 1792-byte table from DRAM (docs/linux/reverse/DE_VIDEO_PLANE.md 3.3):

  0x000  256 B  luma   vertical   32 phases x 4 taps, s16 little-endian, sum 256
  0x100  256 B  chroma vertical   32 x 4
  0x200  512 B  luma   horizontal 32 x 8
  0x400  256 B  chroma horizontal 32 x 4
  0x500  512 B  colour matrices, deinterlacer and enhance words (identity for HD, see TAIL)

Phase p (0..31) of a table is the top 5 fraction bits of the source position of the output
pixel (H: 16.16 accumulator, phase = bits 15:11; V: 20.12, bits 11:7). Tap j of an n-tap
table multiplies source pixel floor(pos) + j - (n/2 - 1); phase 0 of an interpolating table
is therefore [0, 256, 0, 0] / [0, 0, 0, 256, 0, 0, 0, 0].

Commands
  verify   reproduce the vendor tables byte for byte (16.16 fixed-point model of the vendor
           designer, hc_filtgen) and compare them with the emulator captures and the headers
  vendor   SW SH DW DH -o FILE: the table the vendor driver builds for that scale case
  banks    print the candidate banks (taps per phase) and their step/frequency figures
  header   -o FILE: write the candidate header (vplane_coef_sharp.h)
  sim      host simulator: metrics for vendor vs candidate tables and side-by-side PNGs
           (needs numpy and Pillow; everything else uses the standard library only)

The table generation itself is integer/float host code; nothing here runs on the projector.
"""
import argparse
import math
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
WS = os.path.normpath(os.path.join(HERE, '..', '..'))            # workspace/
# the emulator's captures of the vendor tables (mpcoef_*.bin); not part of the public tree
VENDOR_BINS = os.environ.get('VPLANE_VENDOR_BINS', os.path.join(WS, 'scratchpad', 're-20261116', 'de'))
NPHASE = 32
ONE = 256

# 0x500..0x6ff of the vendor table for HD sources (BT.709 in, identity matrices): front-end
# matrix zero (gamma path off), back-end 3x3 identity at 0x518 (256 = 1.0, 4 u16 per row),
# black levels zero at 0x530, deinterlacer parameters at 0x540, colour-enhance words at 0x578.
TAIL_PARTS = (
    (0x518, '0001000000000000' '0000000100000000' '0000000000010000'),            # 3x3 identity
    (0x540, '281408000a11181e262d0a0021280b160f030642202d202d06090b210b12cc040fb4'),  # deinterlacer
    (0x578, '0900100a0900100c'),                                                   # colour enhance
)
TABLE_SIZE = 1792


def tail():
    t = bytearray(TABLE_SIZE - 0x500)
    for off, hexs in TAIL_PARTS:
        b = bytes.fromhex(hexs)
        t[off - 0x500:off - 0x500 + len(b)] = b
    return bytes(t)


# ----------------------------------------------------------------------------------------
# Vendor designer, bit-exact. Vendor-derived: a model of filtgen_design/filtgen_make_coef of
# libviddrv (src/driver/dis/h1600/hc_filtgen.c), written from the disassembly and the Ghidra
# output in clean_dev/re-ghidra/libviddrv/; like those files it must not be handed to the
# clean-room effort. 16.16 fixed point ("frac"), products keep bits 16..47 of the
# 64-bit product, as the MIPS code does. Algorithm: least-squares two-band low-pass of length
# nphase*ntap+1 in the oversampled domain (for the vendor's band layout this is the windowed
# ideal sinc), a window meant to be Blackman that degenerates to Hann (the second cosine's
# argument is built ~0), per-phase normalisation, round-half-even quantisation, and a fix-up
# of the two centre taps so that each phase sums to 256 and no tap exceeds 256.

M32 = 0xffffffff


def _w32(v):
    v &= M32
    return v - 0x100000000 if v & 0x80000000 else v


def _s16(v):
    return ((v + 0x8000) & 0xffff) - 0x8000


def _mulf(a, b):
    return _w32((a * b) >> 16)


def _ctrunc_div(a, b):                      # C integer division (towards zero)
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


# cos(pi * (i + 1) / 512) in 0.16, 256 entries: the vendor's table, identical to this formula
_COS = [round(65536 * math.cos(math.pi * (i + 1) / 512)) for i in range(256)]


def _cos_pi(x):                             # cos(pi * x), x in 16.16 (0x10000 = pi)
    x = _w32(x)
    u = (0x80000000 if x == -0x80000000 else abs(x)) & 0x1ffff
    if u > 0xffff:
        u = 0x20000 - u
    neg = u > 0x8000
    if neg:
        u = 0x10000 - u
    i = u >> 7
    a = 0x10000 if i == 0 else _COS[i - 1]
    b = -402 if i == 0x100 else _COS[i]
    f = u & 0x7f
    r = _w32((0x80 - f) * a + b * f + 0x40) >> 7
    return -r if neg else r


def _recip(x):                              # 1/x: normalise, two Newton steps
    x = _w32(x)
    ux = abs(x) & M32
    mask, i = 0x40000000, 1
    while (ux & mask) == 0:
        mask >>= 1
        i += 1
        if i == 32:
            return -0x80000000 if x < 0 else 0x7fffffff
    sh = 16 - i
    y = _w32(ux << -sh) if sh < 1 else (_w32(ux) >> sh)
    g = _w32(-2 * y + 0x2ed9e)
    for _ in range(2):
        g = _mulf(_w32(0x20000 - _mulf(y, g)), g)
    r = _w32(g << -sh) if sh < 1 else (g >> sh)
    return _w32(-r) if x < 0 else r


def _window(n, k):                          # "ff_blackman" as shipped
    r = _recip(_w32(n << 16))
    c1 = _cos_pi(_mulf(_w32(k << 17), r))
    c2 = _cos_pi(_mulf(_w32(k << 2), r))    # vendor bug: meant k << 18; c2 ~ 1
    return _w32((0x6b85 - (c1 >> 1)) + _mulf(c2, 0x147a))


def _sinc(x):
    c = _cos_pi(_w32(0x8000 - x))
    t = (_recip(x) * 0x517c) >> 16          # 0x517c = 1/pi
    return _w32((t * c) >> 16)


def vendor_design(src, dst, nphase, ntap, cutoff=0x10000, nfrac=8):
    """Quantised prototype q[0..nphase*ntap] (index t*nphase + p), as filtgen_design."""
    L = nphase * ntap
    N = L + 1
    fc = _recip(_w32(nphase << 16))
    if dst < src:
        fc = _mulf(_w32(dst * _recip(_w32(src << 16))), fc)
    odd, half = N % 2, N // 2
    amp = [0x10000, 0x10000, 0, 0]
    edge = _mulf(fc, cutoff) >> 1
    bands = [0, edge, edge, 0x8000]
    h = [0] * N
    start, koff, centre = half + odd, (0x10000 if odd else 0x8000), 0
    for j in (0, 2):
        a0, b0, b1 = amp[j], bands[j], bands[j + 1]
        db = _w32(b1 - b0)
        m = _mulf(_w32(amp[j + 1] - a0), _recip(db))
        c = _w32(a0 - _mulf(m, b0))
        if odd:
            centre = _w32(centre + _mulf(_w32(_mulf(b1, b1) - _mulf(b0, b0)), m >> 1) + _mulf(c, db))
        top, bot, slope = _mulf(_w32(c + _mulf(m, b1)), b1), _mulf(b0, a0), (m * 0x67c) >> 16
        for i in range(half):
            k = _w32(i * 0x10000 + koff)
            dcos = _w32(_cos_pi(_w32(_mulf(k, b1) << 1)) - _cos_pi(_w32(_mulf(b0, k) << 1)))
            k2 = _w32(k << 1)
            x1, x0 = _mulf(k2, b1), _mulf(b0, k2)
            s1 = 0x10000 if x1 == 0 else _sinc(x1)
            s0 = 0x10000 if x0 == 0 else _sinc(x0)
            ramp = _mulf(_recip(_mulf(k, k)), _w32((dcos * slope) >> 16))
            h[start + i] = _w32(h[start + i] + ramp + _w32(_mulf(top, s1) - _mulf(bot, s0)))
    if odd:
        h[half] = centre
        for i in range(half):
            h[half - 1 - i] = h[half + 1 + i]
    else:
        for i in range(half):
            h[L // 2 - i] = h[i + half]
    h = [_w32(v << 1) for v in h]
    h = [_mulf(_window(N, n), h[n]) for n in range(N)]
    for p in range(nphase):
        s = 0
        for t in range(ntap):
            s = _w32(s + h[t * nphase + p])
        r = _recip(s)
        for t in range(ntap):
            h[t * nphase + p] = _mulf(r, h[t * nphase + p])
    one, q = 1 << nfrac, []
    for v in h:
        v = _w32(v << nfrac)
        a = abs(v) & M32
        i, f = (a >> 16) & 0xffff, a & 0xffff
        if f > 0x8000 or (f == 0x8000 and i & 1):
            i += 1
        i = _s16(i)
        q.append(-i if v < 0 else i)
    for p in range(nphase):
        a, b = (ntap >> 1) * nphase + p, ((ntap >> 1) - 1) * nphase + p
        s = sum(q[t * nphase + p] for t in range(ntap))
        if s != one:
            d = one - s
            if q[b] < q[a]:
                q[a] = _s16(q[a] + d)
            elif q[b] > q[a]:
                q[b] = _s16(q[b] + d)
            else:
                q[a] = _s16(_ctrunc_div(d + 1, 2) + q[a])
                q[b] = _s16(_ctrunc_div(d, 2) + q[b])
        if q[a] > one:
            e = q[a] - one
            q[a] -= e
            q[b] = _s16(q[b] + e)
        elif q[b] > one:
            e = q[b] - one
            q[b] -= e
            q[a] = _s16(q[a] + e)
    return q


def vendor_taps(src, dst, ntap, cutoff=0x10000):
    """32 phases x ntap, as filtgen_make_coef stores them (taps in reverse prototype order)."""
    q = vendor_design(src, dst, NPHASE, ntap, cutoff)
    return [[q[(ntap - 1 - j) * NPHASE + p] for j in range(ntap)] for p in range(NPHASE)]


def vendor_table(sw, sh, dw, dh, cutoff=0x10000):
    """The 1792-byte table of the vendor driver for a progressive sw x sh -> dw x dh case
    (default cutoff, no detail enhance, no hccast; the chroma tables use the luma sizes)."""
    yv = vendor_taps(sh, dh, 4, cutoff)
    return pack(yv, yv, vendor_taps(sw, dw, 8, cutoff), vendor_taps(sw, dw, 4, cutoff)) + tail()


def pack(yv, cv, yh, ch):
    out = bytearray()
    for bank, n in ((yv, 4), (cv, 4), (yh, 8), (ch, 4)):
        assert len(bank) == NPHASE and all(len(r) == n for r in bank)
        for r in bank:
            out += struct.pack('<%dh' % n, *r)
    assert len(out) == 0x500
    return bytes(out)


def unpack(table):
    def get(off, n):
        return [list(struct.unpack_from('<%dh' % n, table, off + p * 2 * n)) for p in range(NPHASE)]
    return get(0, 4), get(0x100, 4), get(0x200, 8), get(0x400, 4)


def header_bytes(path):
    s = open(path).read()
    return bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', s.split('{', 1)[1]))


# ----------------------------------------------------------------------------------------
# Candidate designs: a continuous kernel K(x) (x in source pixels) sampled at the tap offsets
# of every phase, stretched by the downscale ratio, rounded to 1/256 so that each phase sums
# to exactly 256 (largest-remainder rounding: every tap within 1 LSB of its exact value), and
# made mirror-symmetric (phase 32-p = phase p reversed), so a flat field stays flat and the
# picture does not shift.

def _sinc_f(x):
    if x == 0:
        return 1.0
    x *= math.pi
    return math.sin(x) / x


def _bessel_i0(x):
    s, t, k = 1.0, 1.0, 1
    while t > 1e-12 * s:
        t *= (x / (2 * k)) ** 2
        s += t
        k += 1
    return s


def _keys(x, a):                            # cubic convolution (Keys); a = -0.5: Catmull-Rom
    x = abs(x)
    if x < 1:
        return (a + 2) * x ** 3 - (a + 3) * x ** 2 + 1
    if x < 2:
        return a * x ** 3 - 5 * a * x ** 2 + 8 * a * x - 4 * a
    return 0.0


def _mitchell(x, B, C):
    x = abs(x)
    if x < 1:
        return ((12 - 9 * B - 6 * C) * x ** 3 + (-18 + 12 * B + 6 * C) * x ** 2 + (6 - 2 * B)) / 6
    if x < 2:
        return ((-B - 6 * C) * x ** 3 + (6 * B + 30 * C) * x ** 2 + (-12 * B - 48 * C) * x
                + (8 * B + 24 * C)) / 6
    return 0.0


def kernel(name, **kw):
    """K(x) for x in units of the (possibly stretched) kernel; returns (function, radius)."""
    if name == 'catrom':
        return (lambda x: _keys(x, -0.5)), 2.0
    if name == 'keys':
        a = kw.get('a', -0.5)
        return (lambda x: _keys(x, a)), 2.0
    if name == 'mitchell':
        B, C = kw.get('B', 1 / 3), kw.get('C', 1 / 3)
        return (lambda x: _mitchell(x, B, C)), 2.0
    if name == 'lanczos':
        a = kw.get('a', 3)
        return (lambda x: _sinc_f(x) * _sinc_f(x / a) if abs(x) < a else 0.0), float(a)
    if name == 'hann':                      # Hann-windowed sinc (the vendor's shape, in float)
        R = kw['R']
        return (lambda x: _sinc_f(x) * (0.5 + 0.5 * math.cos(math.pi * x / R)) if abs(x) < R else 0.0), R
    if name == 'kaiser':                    # Kaiser-windowed sinc
        R, beta = kw['R'], kw.get('beta', 4.0)
        i0b = _bessel_i0(beta)
        return (lambda x: _sinc_f(x) * _bessel_i0(beta * math.sqrt(max(0.0, 1 - (x / R) ** 2))) / i0b
                if abs(x) < R else 0.0), R
    if name == 'nearest':
        return (lambda x: 1.0 if -0.5 <= x < 0.5 else 0.0), 0.5
    raise ValueError(name)


def _round_to(vals, total):
    """Integers within 1 of vals with the given sum (largest remainder)."""
    base = [math.floor(v) for v in vals]
    rest = total - sum(base)
    order = sorted(range(len(vals)), key=lambda i: (-(vals[i] - base[i]), abs(i - (len(vals) - 1) / 2)))
    if rest >= 0:
        for i in order[:rest]:
            base[i] += 1
    else:
        for i in list(reversed(order))[:-rest]:
            base[i] -= 1
    return base


def design_taps(ntap, kname, stretch=1.0, **kw):
    """32 x ntap integer taps of kernel kname, scaled in x by stretch (>1: low-pass for a
    downscale by that ratio)."""
    K, _ = kernel(kname, **kw)
    rows = []
    for p in range(NPHASE // 2 + 1):
        d = p / NPHASE
        w = [K((j - (ntap // 2 - 1) - d) / stretch) for j in range(ntap)]
        s = sum(w)
        w = [v * ONE / s for v in w]
        if p == NPHASE // 2:                # symmetric centre phase: round one half to 128
            hl = _round_to(w[:ntap // 2], ONE // 2)
            q = hl + hl[::-1]
        else:
            q = _round_to(w, ONE)
        rows.append(q)
    for q in rows:                          # no tap above one (the vendor clamps the same way)
        while max(q) > ONE:
            i = q.index(max(q))
            e = q[i] - ONE
            q[i] = ONE
            k = max((i - 1, i + 1), key=lambda k: q[k] if 0 <= k < ntap else -1e9)
            q[k] += e
    taps = rows + [rows[NPHASE - p][::-1] for p in range(NPHASE // 2 + 1, NPHASE)]
    for q in taps:
        assert sum(q) == ONE and max(q) <= ONE and min(q) >= -ONE, q
    return taps


# Candidate kernels per bank (chosen with the 'sim' figures; see the report in the header).
# Ratio classes per axis, source/destination (vp_coef_class() in the header):
#   0: below 1.1 (1:1 and every upscale)  1: 1.1-1.375 (~1.25)  2: 1.375-1.75 (~1.5, 1080p -> 720p)
#   3: 1.75 and above (~2)
# Upscale: Catmull-Rom for the 4-tap banks (interpolating, sharper and less jagged than the
# vendor's Hann-windowed sinc over 4 taps), Lanczos-4 for the 8-tap luma horizontal bank.
# Downscale: the same kernels' low-pass versions, cutoff scaled by the ratio: Catmull-Rom
# stretched by the ratio for 4 taps, a Kaiser-windowed sinc (beta 4, cutoff 0.95 of the output
# Nyquist, window over the full 8 taps) for the luma horizontal bank.
# Chroma uses its own ratio (half the luma source size for 4:2:0), so a 1.5x luma downscale is a
# 1.33x chroma upscale and takes the class-0 chroma kernel (the vendor low-passes chroma with
# the luma ratio and blurs it).
CLASS_RATIOS = (1.0, 1.25, 1.5, 2.0)
_DOWN8 = ('kaiser', {'Rpx': 4.0, 'beta': 4.0, 'cut': 0.95})
CANDIDATE = {
    'y4': [('catrom', {}), ('catrom', {}), ('catrom', {}), ('catrom', {})],
    'c4': [('catrom', {}), ('catrom', {}), ('catrom', {}), ('catrom', {})],
    'y8': [('lanczos', {'a': 4}), _DOWN8, _DOWN8, _DOWN8],
}


def bank_taps(ntap, kname, ratio, kw):
    """Integer taps for a kernel spec at a source/destination ratio (> 1: downscale)."""
    kw = dict(kw)
    stretch = max(1.0, ratio) / kw.pop('cut', 1.0)
    if 'Rpx' in kw:                         # window radius given in source pixels
        kw['R'] = kw.pop('Rpx') / stretch
    return design_taps(ntap, kname, stretch=stretch, **kw)


def candidate_bank(kind, cls):
    """Integer taps of one bank: kind in y4/c4/y8, cls = ratio class."""
    kname, kw = CANDIDATE[kind][cls]
    return bank_taps(8 if kind == 'y8' else 4, kname, CLASS_RATIOS[cls], kw)


def ratio_class(src, dst):
    """Same thresholds as vp_coef_class() in the header."""
    if src * 10 < dst * 11:
        return 0
    if src * 8 < dst * 11:
        return 1
    if src * 4 < dst * 7:
        return 2
    return 3


def candidate_table(sw, sh, dw, dh, c_vdiv=2):
    """Full 1792-byte candidate table for one scale case (what vp_coef_scaler() writes, plus
    the identity tail of vplane_coef.h)."""
    return pack(candidate_bank('y4', ratio_class(sh, dh)), candidate_bank('c4', ratio_class(sh // c_vdiv, dh)),
                candidate_bank('y8', ratio_class(sw, dw)), candidate_bank('c4', ratio_class(sw // 2, dw))) + tail()


# ----------------------------------------------------------------------------------------
# Host simulator. Model: separable, horizontal pass then vertical pass, intermediate kept
# exact, output rounded and clipped to 8 bits; source positions from the same fixed-point
# accumulators as vp_show() (H: (sw << 16) / dw, V: (sh << 12) / dh, chroma V starting at
# -0.25 chroma rows for 4:2:0); pixels outside the picture repeat the edge pixel. The rounding
# between the passes and the edge rule of the real engine are not known (assumptions).

def _np():
    import numpy
    return numpy


def positions(src, dst, frac_bits, init=0, chroma_div=1):
    np = _np()
    inc = ((src // chroma_div) << frac_bits) // dst
    pos = init + inc * np.arange(dst, dtype=np.int64)
    return pos >> frac_bits, (pos >> (frac_bits - 5)) & 31


def scale_axis(img, taps, ipos, phase, axis):
    """Apply a 32 x n tap table along axis (0 = rows/vertical, 1 = columns/horizontal)."""
    np = _np()
    t = np.asarray(taps, dtype=np.float64) / ONE
    n = t.shape[1]
    a = np.moveaxis(np.asarray(img, dtype=np.float64), axis, 0)
    L = a.shape[0]
    out = np.zeros((len(ipos),) + a.shape[1:])
    for j in range(n):
        idx = np.clip(ipos + j - (n // 2 - 1), 0, L - 1)
        w = t[phase, j].reshape((-1,) + (1,) * (a.ndim - 1))
        out += w * a[idx]
    return np.moveaxis(out, 0, axis)


def scale_plane(img, yv, yh, dw, dh, chroma=False, chroma_v_div=2):
    """Scale one plane (luma, or a chroma plane of a 4:2:0/4:2:2 picture whose luma size is
    2*width x chroma_v_div*height) like the engine; returns float (unclipped)."""
    h, w = img.shape
    if chroma:
        sw, sh = w * 2, h * chroma_v_div
        ih, ph = positions(sw, dw, 16, 0, 2)
        iv, pv = positions(sh, dh, 12, -1024 if chroma_v_div == 2 else 0, chroma_v_div)
    else:
        ih, ph = positions(w, dw, 16)
        iv, pv = positions(h, dh, 12)
    return scale_axis(scale_axis(img, yh, ih, ph, 1), yv, iv, pv, 0)


def to8(x):
    np = _np()
    return np.clip(np.floor(x + 0.5), 0, 255).astype(np.uint8)


def table_banks(table):
    yv, cv, yh, ch = unpack(table)
    return {'yv': yv, 'cv': cv, 'yh': yh, 'ch': ch}


def response_1d(taps, src, dst, frac_bits, freqs, init=0, div=1):
    """Amplitude response, spurious (imaging/alias) level, for cosine inputs of the given
    frequencies (cycles per source pixel). Positions are exact fixed-point source positions."""
    np = _np()
    ipos, ph = positions(src, dst, frac_bits, init, div)
    inc = ((src // div) << frac_bits) // dst
    x = (init + inc * np.arange(dst, dtype=np.int64)) / float(1 << frac_bits)
    n_src = src // div
    keep = slice(dst // 8, dst - dst // 8)              # away from the edges
    resp, spur = [], []
    for f in freqs:
        amps, res = [], []
        for phi in (0.0, 0.37, 1.1, 2.3):
            s = np.cos(2 * np.pi * f * np.arange(n_src) + phi)
            y = scale_axis(s, taps, ipos, ph, 0)[keep]
            xx = x[keep]
            A = np.stack([np.cos(2 * np.pi * f * xx + phi), np.sin(2 * np.pi * f * xx + phi),
                          np.ones_like(xx)], 1)
            c, *_ = np.linalg.lstsq(A, y, rcond=None)
            amps.append(math.hypot(c[0], c[1]))
            res.append(np.sqrt(np.mean((y - A @ c) ** 2)) * math.sqrt(2))
        resp.append(float(np.mean(amps)))
        spur.append(float(np.mean(res)))
    return np.array(resp), np.array(spur)


def step_1d(taps, src, dst, frac_bits, init=0, div=1):
    """Overshoot / undershoot (fraction of the step) of hard edges at every source position
    of a short stretch, and the 10-90 % rise in output pixels (mean)."""
    np = _np()
    ipos, ph = positions(src, dst, frac_bits, init, div)
    n_src = src // div
    over = under = 0.0
    rises = []
    for e in range(n_src // 2, n_src // 2 + 8):
        s = np.where(np.arange(n_src) >= e, 1.0, 0.0)
        y = scale_axis(s, taps, ipos, ph, 0)
        over = max(over, float(y.max() - 1))
        under = max(under, float(-y.min()))
        i10 = np.argmax(y > 0.1)
        i90 = np.argmax(y > 0.9)
        rises.append(i90 - i10)
    return over, under, float(np.mean(rises))


def axis_metrics(taps, src, dst, frac_bits=16, init=0, div=1):
    """Figures of one axis: MTF at fractions of the limiting Nyquist, MTF50, spurious level in
    the passband, alias leakage in the stopband (downscale), step overshoot/undershoot.
    src is the luma size; div = 2 for a subsampled chroma axis."""
    np = _np()
    r = src / div / dst
    nyq = 0.5 / max(1.0, r)                              # limiting Nyquist, cycles per source px
    fp = np.linspace(0.01, 0.49, 49)                     # (exactly 0.5 cannot be fitted)
    resp, spur = response_1d(taps, src, dst, frac_bits, fp, init, div)
    pass_ = fp <= nyq * 1.0001
    mtf50 = None
    for f, a in zip(fp, resp):
        if a < 0.5:
            mtf50 = f / nyq
            break
    m = {
        'mtf@.25': float(np.interp(0.25 * nyq, fp, resp)),
        'mtf@.5': float(np.interp(0.5 * nyq, fp, resp)),
        'mtf@.75': float(np.interp(0.75 * nyq, fp, resp)),
        'mtf50': mtf50 if mtf50 is not None else 1.0,
        'spur': float(np.mean(spur[pass_])),             # imaging / phase error in the passband
        'alias': float(np.mean(np.hypot(resp, spur)[~pass_])) if (~pass_).any() else 0.0,
    }
    m['over'], m['under'], m['rise'] = step_1d(taps, src, dst, frac_bits, init, div)
    m['resp'], m['freqs'] = resp, fp
    return m


# ----------------------------------------------------------------------------------------
# Commands

VENDOR_CASES = {                            # emulator captures of the vendor driver (16 Nov)
    'mpcoef_1to1_or_upscale_bt709.bin': (1280, 720, 1280, 720),
    'mpcoef_1920x1080_to_1280x720.bin': (1920, 1080, 1280, 720),
    'mpcoef_960x540_to_1280x720.bin': (960, 540, 1280, 720),
    'mpcoef_720x576_to_1280x720.bin': (720, 576, 1280, 720),
    'mpcoef_640x360_to_1280x720.bin': (640, 360, 1280, 720),
    'mpcoef_320x240_to_1280x720.bin': (320, 240, 1280, 720),
}


def cmd_verify(args):
    ok = True
    for name, case in VENDOR_CASES.items():
        path = os.path.join(args.bins, name)
        if not os.path.exists(path):
            print('%-36s missing' % name)
            continue
        want = open(path, 'rb').read()
        got = vendor_table(*case)
        scaler = got[:0x500] == want[:0x500]
        full = got == want
        ok &= scaler
        diff = [i for i in range(TABLE_SIZE) if got[i] != want[i]]
        print('%-36s %4dx%-4d -> %dx%d  scaler part 0x000-0x4ff: %s  whole table: %s' % (
            name, *case, 'identical' if scaler else 'DIFFERENT',
            'identical' if full else '%d bytes differ in 0x%03x-0x%03x (SD-source colour matrices/deinterlacer)' % (
                len(diff), diff[0], diff[-1])))
    hdr = os.path.join(WS, 'luxmips', 'src', 'luxcast', 'vplane_coef.h')
    if os.path.exists(hdr):
        same = header_bytes(hdr) == vendor_table(1280, 720, 1280, 720)
        ok &= same
        print('luxcast/vplane_coef.h (1792 bytes) == generated 1:1 table: %s' % same)
    hdmi = os.path.join(WS, 'luxmips', 'src', 'luxhdmi', 'hdmi_1080_filter.h')
    if os.path.exists(hdmi):
        same = header_bytes(hdmi) == vendor_table(1920, 1080, 1280, 720)[:0x500]
        ok &= same
        print('luxhdmi/hdmi_1080_filter.h (1280 bytes) == generated 1920x1080 scaler part: %s' % same)
    print('verify: %s' % ('OK' if ok else 'FAILED'))
    return 0 if ok else 1


def cmd_vendor(args):
    t = vendor_table(args.sw, args.sh, args.dw, args.dh, args.cutoff)
    open(args.o, 'wb').write(t)
    print('%s: %d bytes' % (args.o, len(t)))
    return 0


def _c_rows(rows, indent):
    return ',\n'.join(indent + '{' + ', '.join('%4d' % v for v in r) + '}' for r in rows)


def header_text():
    y4 = [candidate_bank('y4', c) for c in range(4)]
    c4 = [candidate_bank('c4', c) for c in range(4)]
    y8 = [candidate_bank('y8', c) for c in range(4)]
    def kdesc(spec):
        k, kw = spec
        if k == 'catrom':
            return 'Catmull-Rom'
        if k == 'lanczos':
            return 'Lanczos-%d' % kw['a']
        if k == 'kaiser':
            return 'Kaiser sinc b%g c%g' % (kw['beta'], kw.get('cut', 1.0))
        return k
    desc = {kind: ' / '.join(kdesc(s) for s in CANDIDATE[kind]) for kind in ('y4', 'y8')}
    out = []
    w = out.append
    w('/* SPDX-License-Identifier: GPL-2.0-only */')
    w('/* Candidate scaler coefficients for the video plane: sharper upscaling, anti-aliased')
    w(' * downscaling. Generated by luxmips/tools/vplane_coefs.py ("header"); do not edit by hand.')
    w(' *')
    w(' * The engine reads 32 phases x 4 taps (luma V at +0x000, chroma V +0x100, chroma H +0x400) and')
    w(' * 32 x 8 taps (luma H, +0x200) of s16 coefficients, 256 = 1.0, from the table at register 0x1e4')
    w(' * (docs/linux/reverse/DE_VIDEO_PLANE.md 3.3). Every phase here sums to exactly 256 and is the')
    w(' * mirror image of phase 32 - p; phase 0 of the class-0 banks is the identity, so a 1:1 picture')
    w(' * passes through unchanged. Kernels per ratio class (1:1/up, ~1.25, ~1.5, ~2), stretched by the')
    w(' * ratio when downscaling (b = Kaiser beta, c = cutoff as a fraction of the output Nyquist):')
    w(' *   4 taps (luma V, chroma): %s' % desc['y4'])
    w(' *   8 taps (luma H):         %s' % desc['y8'])
    w(' * vp_coef_scaler() overwrites only the scaler part (0x000-0x4ff) of a table that already holds')
    w(' * the colour-matrix tail (vplane_coef.h); the coefficients are little-endian like the CPU. */')
    w('#ifndef LUX_VPLANE_COEF_SHARP_H')
    w('#define LUX_VPLANE_COEF_SHARP_H')
    w('#include <stdint.h>')
    w('#include <string.h>')
    w('')
    w('/* [ratio class][phase][tap] */')
    w('static const int16_t vp_coef_y4[4][32][4] = {')
    w(',\n'.join('\t{\n' + _c_rows(b, '\t\t') + '\n\t}' for b in y4))
    w('};')
    w('')
    if c4 == y4:
        w('#define vp_coef_c4 vp_coef_y4\t/* chroma uses the same 4-tap kernels */')
    else:
        w('static const int16_t vp_coef_c4[4][32][4] = {')
        w(',\n'.join('\t{\n' + _c_rows(b, '\t\t') + '\n\t}' for b in c4))
        w('};')
    w('')
    w('static const int16_t vp_coef_y8[4][32][8] = {')
    w(',\n'.join('\t{\n' + _c_rows(b, '\t\t') + '\n\t}' for b in y8))
    w('};')
    w('')
    w('/* Ratio class of one axis: 0 below 1.1 (1:1 and upscales), 1 up to 1.375, 2 up to 1.75, 3 above. */')
    w('static inline unsigned vp_coef_class(unsigned src, unsigned dst)')
    w('{')
    w('\tif (src * 10 < dst * 11)')
    w('\t\treturn 0;')
    w('\tif (src * 8 < dst * 11)')
    w('\t\treturn 1;')
    w('\tif (src * 4 < dst * 7)')
    w('\t\treturn 2;')
    w('\treturn 3;')
    w('}')
    w('')
    w('/* Write the scaler part (bytes 0x000-0x4ff) of the coefficient table for an sw x sh source')
    w(' * shown in a dw x dh window. c_vdiv = 2 for 4:2:0 (vp_show), 1 for 4:2:2 (luxhdmi): the chroma')
    w(' * banks follow the chroma plane\'s own ratio. Call it before vp_show() whenever the sizes change;')
    w(' * flush the cache afterwards if the table memory is mapped cached. */')
    w('static inline void vp_coef_scaler(void *table, unsigned sw, unsigned sh, unsigned dw, unsigned dh,')
    w('\t\t\t\t  unsigned c_vdiv)')
    w('{')
    w('\tuint8_t *t = (uint8_t *)table;')
    w('')
    w('\tmemcpy(t + 0x000, vp_coef_y4[vp_coef_class(sh, dh)], sizeof(vp_coef_y4[0]));')
    w('\tmemcpy(t + 0x100, vp_coef_c4[vp_coef_class(sh / c_vdiv, dh)], sizeof(vp_coef_c4[0]));')
    w('\tmemcpy(t + 0x200, vp_coef_y8[vp_coef_class(sw, dw)], sizeof(vp_coef_y8[0]));')
    w('\tmemcpy(t + 0x400, vp_coef_c4[vp_coef_class(sw / 2, dw)], sizeof(vp_coef_c4[0]));')
    w('}')
    w('#endif')
    return '\n'.join(out) + '\n'


def cmd_header(args):
    text = header_text()
    open(args.o, 'w').write(text)
    print('%s: %d bytes of text' % (args.o, len(text)))
    return 0


def cmd_banks(args):
    for kind in ('y4', 'c4', 'y8'):
        for cls in range(4):
            taps = candidate_bank(kind, cls)
            print('%s class %d (ratio %.2f) %s' % (kind, cls, CLASS_RATIOS[cls], CANDIDATE[kind][cls]))
            for p in range(NPHASE):
                print('  %2d %s' % (p, taps[p]))
    return 0


# --- sim: test pictures, metrics and side-by-side PNGs ------------------------------------

SIM_CASES = [                               # (name, source w, h) -> 1280x720; first three get PNGs
    ('up2_640x360', 640, 360),
    ('1to1_1280x720', 1280, 720),
    ('down1.5_1920x1080', 1920, 1080),
    ('up1.25_1024x576', 1024, 576),
    ('down1.25_1600x900', 1600, 900),
    ('down2_2560x1440', 2560, 1440),
]


def _font(size):
    from PIL import ImageFont
    for p in ('/usr/share/fonts/TTF/DejaVuSans.ttf', '/usr/share/fonts/dejavu/DejaVuSans.ttf',
              '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf'):
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def pic_zone(w, h):
    """Circular zone plate: local frequency 0.5 cycles/pixel at radius w/2 (grey beyond)."""
    np = _np()
    y, x = np.mgrid[0:h, 0:w].astype(np.float64)
    r2 = (x - w / 2 + 0.5) ** 2 + (y - h / 2 + 0.5) ** 2
    R = w / 2
    v = 0.5 + 0.5 * np.cos(np.pi * r2 / (2 * R))       # d(phase)/dr = pi r / R -> f = r / (2R)
    v[r2 > R * R] = 0.5
    g = (v * 219 + 16)
    return np.stack([g, g, g], -1)


def pic_text(w, h):
    """UI-like picture: text at several sizes, coloured text, 1-px lines, checkers, a card."""
    np = _np()
    from PIL import Image, ImageDraw
    s = h / 360.0
    im = Image.new('RGB', (w, h), (235, 235, 235))
    d = ImageDraw.Draw(im)
    y = int(6 * s)
    for size in (8, 10, 12, 16, 22):
        d.text((int(8 * s), y), 'Settings  Wireless display  1080p 60 Hz  %d px' % size,
               font=_font(max(6, int(size * s))), fill=(20, 20, 20))
        y += int((size + 6) * s)
    d.rectangle([int(8 * s), y, int(300 * s), y + int(60 * s)], fill=(30, 60, 140))
    d.text((int(16 * s), y + int(8 * s)), 'Red on blue', font=_font(int(16 * s)), fill=(230, 40, 40))
    d.text((int(16 * s), y + int(32 * s)), 'Yellow on blue', font=_font(int(14 * s)), fill=(250, 220, 40))
    x0, y0 = int(330 * s), int(8 * s)
    for i in range(0, int(120 * s), 2):                 # 1-px lines, vertical and horizontal
        d.line([x0 + i, y0, x0 + i, y0 + int(50 * s)], fill=(0, 0, 0))
        d.line([x0, y0 + int(60 * s) + i // 2 * 2, x0 + int(120 * s), y0 + int(60 * s) + i // 2 * 2], fill=(0, 0, 0))
    for k in range(12):                                 # thin diagonals
        d.line([x0 + int(140 * s) + k * 6, y0, x0 + int(140 * s) + k * 6 + int(80 * s), y0 + int(120 * s)],
               fill=(0, 0, 0))
    a = np.asarray(im, dtype=np.float64).copy()
    cy, cx = int(200 * s), int(330 * s)                 # 1-px checkerboard
    yy, xx = np.mgrid[0:int(60 * s), 0:int(120 * s)]
    a[cy:cy + yy.shape[0], cx:cx + xx.shape[1]] = np.where(((yy + xx) & 1)[..., None] == 1, 0.0, 255.0)
    return a


def pic_photo(w, h, seed=7):
    """Synthetic 'natural' picture: 1/f noise texture, smooth sky, soft and hard edged objects;
    built at 1920x1080 and reduced with a Lanczos resampler for smaller sources."""
    np = _np()
    from PIL import Image, ImageDraw, ImageFilter
    W_, H_ = 1920, 1080
    rng = np.random.default_rng(seed)
    fy = np.fft.fftfreq(H_)[:, None]
    fx = np.fft.rfftfreq(W_)[None, :]
    f = np.sqrt(fx * fx + fy * fy)
    f[0, 0] = 1
    chans = []
    for c in range(3):
        spec = (rng.normal(size=f.shape) + 1j * rng.normal(size=f.shape)) / f ** 1.1
        spec[0, 0] = 0
        n = np.fft.irfft2(spec, s=(H_, W_))
        chans.append(n / n.std())
    tex = np.stack(chans, -1)
    yy = np.linspace(0, 1, H_)[:, None, None]
    sky = np.broadcast_to(np.array([110, 160, 220]) * (1 - 0.4 * yy), tex.shape)
    base = np.where(yy < 0.45, sky, np.array([90, 120, 60]) + 28 * tex)
    im = Image.fromarray(np.clip(base, 0, 255).astype(np.uint8))
    d = ImageDraw.Draw(im)
    for k in range(40):                                  # hard-edged objects: branches, poles
        x = int(rng.uniform(0, W_))
        d.line([x, int(H_ * 0.3), x + int(rng.uniform(-200, 200)), H_], fill=tuple(int(v) for v in rng.uniform(20, 90, 3)),
               width=int(rng.uniform(1, 4)))
    d.ellipse([1200, 140, 1420, 360], fill=(250, 240, 200))
    d.rectangle([300, 500, 700, 900], fill=(180, 40, 30))
    d.rectangle([340, 540, 660, 860], outline=(250, 250, 250), width=3)
    for i in range(0, 300, 6):                           # fabric-like fine stripes
        d.line([800 + i, 600, 800 + i, 1000], fill=(200, 200, 210), width=2)
    im = im.filter(ImageFilter.GaussianBlur(0.6))        # a little optical blur
    if (w, h) != (W_, H_):
        im = im.resize((w, h), Image.LANCZOS)
    return np.asarray(im, dtype=np.float64)


def rgb_to_ycc(a):
    R, G, B = a[..., 0], a[..., 1], a[..., 2]
    Y = 0.2126 * R + 0.7152 * G + 0.0722 * B
    return Y, (B - Y) / 1.8556 + 128, (R - Y) / 1.5748 + 128


def ycc_to_rgb(Y, Cb, Cr):
    np = _np()
    R = Y + 1.5748 * (Cr - 128)
    B = Y + 1.8556 * (Cb - 128)
    G = (Y - 0.2126 * R - 0.0722 * B) / 0.7152
    return np.clip(np.stack([R, G, B], -1) + 0.5, 0, 255).astype(np.uint8)


def subsample420(c):
    """4:2:0 like an MPEG encoder: horizontally co-sited [1 2 1]/4, vertically between rows."""
    np = _np()
    p = np.pad(c, ((0, 0), (1, 1)), mode='edge')
    hc = (p[:, 0:-2:2] + 2 * p[:, 1:-1:2] + p[:, 2::2]) / 4
    if hc.shape[0] % 2:
        hc = np.vstack([hc, hc[-1:]])
    return (hc[0::2] + hc[1::2]) / 2


def render(rgb, table, dw=1280, dh=720):
    Y, Cb, Cr = rgb_to_ycc(rgb)
    b = table_banks(table)
    Yo = scale_plane(Y, b['yv'], b['yh'], dw, dh)
    Co = [scale_plane(subsample420(c), b['cv'], b['ch'], dw, dh, chroma=True) for c in (Cb, Cr)]
    return ycc_to_rgb(to8(Yo).astype(float), to8(Co[0]).astype(float), to8(Co[1]).astype(float)), Yo


def _label(img, text):
    from PIL import Image, ImageDraw
    bar = Image.new('RGB', (img.width, 22), (0, 0, 0))
    ImageDraw.Draw(bar).text((6, 3), text, font=_font(14), fill=(255, 255, 255))
    out = Image.new('RGB', (img.width, img.height + 22))
    out.paste(bar, (0, 0))
    out.paste(img, (0, 22))
    return out


CROPS = {                                   # output-pixel crop (x, y, w, h), shown 2x enlarged
    'zone': (860, 140, 400, 225),
    'text': (0, 110, 400, 225),
    'photo': (700, 330, 400, 225),
}


def cmd_sim(args):
    np = _np()
    from PIL import Image
    os.makedirs(args.out, exist_ok=True)
    lines = []
    say = lambda s='': (print(s), lines.append(s))
    curves = {}
    say('Host simulation of the video-plane scaler, vendor tables vs candidate (vplane_coef_sharp.h).')
    say('MTF at 0.25/0.5/0.75 of the limiting Nyquist (source Nyquist for upscales, output Nyquist for')
    say('downscales; 1.00 = no loss), spur = RMS imaging/phase error of passband sines (lower = fewer')
    say('jaggies), alias = mean response to frequencies above the output Nyquist (downscale), over/under =')
    say('worst step overshoot/undershoot in % of the step.')
    for name, sw, sh in SIM_CASES:
        vt, ct = vendor_table(sw, sh, 1280, 720), candidate_table(sw, sh, 1280, 720)
        vb, cb = table_banks(vt), table_banks(ct)
        say()
        say('== %s -> 1280x720 (classes: luma H %d, luma V %d, chroma H %d, chroma V %d)' % (
            name, ratio_class(sw, 1280), ratio_class(sh, 720), ratio_class(sw // 2, 1280), ratio_class(sh // 2, 720)))
        axes = [('luma H  (8 tap)', 'yh', sw, 1280, 16, 0, 1), ('luma V  (4 tap)', 'yv', sh, 720, 12, 0, 1),
                ('chroma H(4 tap)', 'ch', sw, 1280, 16, 0, 2), ('chroma V(4 tap)', 'cv', sh, 720, 12, -1024, 2)]
        for label, key, s, d, fb, init, div in axes:
            for who, banks in (('vendor', vb), ('new', cb)):
                m = axis_metrics(banks[key], s, d, fb, init, div)
                curves[(name, key, who)] = (m['freqs'], m['resp'], s / div / d)
                say('  %s %-6s MTF %.3f %.3f %.3f  spur %.3f  alias %.3f  over %4.1f%%  under %4.1f%%' % (
                    label, who, m['mtf@.25'], m['mtf@.5'], m['mtf@.75'], m['spur'], m['alias'],
                    100 * m['over'], 100 * m['under']))
    if not args.no_images:
        say()
        for name, sw, sh in SIM_CASES[:3]:
            vt, ct = vendor_table(sw, sh, 1280, 720), candidate_table(sw, sh, 1280, 720)
            for pic, make in (('zone', pic_zone), ('text', pic_text), ('photo', pic_photo)):
                src = make(sw, sh)
                vo, vy = render(src, vt)
                co, cy = render(src, ct)
                if name.startswith('1to1'):
                    Y = rgb_to_ycc(src)[0]
                    say('%s %s: luma out == luma in: vendor %s, new %s' % (
                        name, pic, bool(np.array_equal(to8(vy), to8(Y))), bool(np.array_equal(to8(cy), to8(Y)))))
                x, y, w, h = CROPS[pic]
                tiles = []
                for lab, o in (('vendor', vo), ('new (vplane_coef_sharp.h)', co)):
                    t = Image.fromarray(o[y:y + h, x:x + w]).resize((2 * w, 2 * h), Image.NEAREST)
                    tiles.append(_label(t, '%s  %s  %dx%d->1280x720  crop %d,%d 2x' % (lab, pic, sw, sh, x, y)))
                both = Image.new('RGB', (tiles[0].width * 2 + 8, tiles[0].height), (128, 128, 128))
                both.paste(tiles[0], (0, 0))
                both.paste(tiles[1], (tiles[0].width + 8, 0))
                p = os.path.join(args.out, '%s_%s.png' % (name, pic))
                both.save(p)
                Image.fromarray(vo).save(os.path.join(args.out, 'full_%s_%s_vendor.png' % (name, pic)))
                Image.fromarray(co).save(os.path.join(args.out, 'full_%s_%s_new.png' % (name, pic)))
                say('wrote %s' % p)
        try:
            import matplotlib
            matplotlib.use('Agg')
            import matplotlib.pyplot as plt
            fig, axs = plt.subplots(2, 3, figsize=(15, 8))
            for col, (name, sw, sh) in enumerate(SIM_CASES[:3]):
                for row, key in enumerate(('yh', 'yv')):
                    ax = axs[row][col]
                    for who, style in (('vendor', '--'), ('new', '-')):
                        f, r, ratio = curves[(name, key, who)]
                        ax.plot(f, r, style, label=who)
                    ax.axvline(0.5 / max(1.0, ratio), color='grey', lw=0.8)
                    ax.set_title('%s %s' % (name, 'luma H 8 tap' if key == 'yh' else 'luma V 4 tap'))
                    ax.set_xlabel('cycles per source pixel')
                    ax.set_ylim(0, 1.2)
                    ax.grid(alpha=0.3)
                    ax.legend()
            fig.tight_layout()
            p = os.path.join(args.out, 'frequency_response.png')
            fig.savefig(p, dpi=80)
            say('wrote %s' % p)
        except ImportError:
            pass
    open(os.path.join(args.out, 'metrics.txt'), 'w').write('\n'.join(lines) + '\n')
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('verify')
    p.add_argument('--bins', default=VENDOR_BINS, help='directory with the mpcoef_*.bin captures')
    p.set_defaults(fn=cmd_verify)
    p = sub.add_parser('vendor')
    for k in ('sw', 'sh', 'dw', 'dh'):
        p.add_argument(k, type=int)
    p.add_argument('--cutoff', type=lambda s: int(s, 0), default=0x10000, help='16.16 cutoff scale (vendor default 0x10000)')
    p.add_argument('-o', required=True)
    p.set_defaults(fn=cmd_vendor)
    p = sub.add_parser('banks')
    p.set_defaults(fn=cmd_banks)
    p = sub.add_parser('header')
    p.add_argument('-o', default=os.path.join(WS, 'luxmips', 'src', 'luxcast', 'vplane_coef_sharp.h'))
    p.set_defaults(fn=cmd_header)
    p = sub.add_parser('sim')
    p.add_argument('--out', default='vplane-sim')
    p.add_argument('--no-images', action='store_true')
    p.set_defaults(fn=cmd_sim)
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == '__main__':
    sys.exit(main())
