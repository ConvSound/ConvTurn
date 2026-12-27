# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""One-cycle phase grid and mid-band evidence for attacks and releases."""

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
from scipy.signal import firwin

from ._signal import SR, H, ramp

STEP = 16
ANCHORS = np.arange(STEP - 1, H, STEP)
U = np.arange(1, STEP + 1)[None, :, None] / STEP
D = np.arange(768) / 768.0
MID = firwin(161, (1200.0, 3280.0), fs=SR, pass_zero=False, window=("kaiser", 7.0))
ENERGY = np.hanning(65)
ENERGY /= ENERGY.sum()
KERNEL = firwin(145, (1050.0, 3430.0), fs=SR, pass_zero=False, window=("kaiser", 6.5))
POWER = np.hanning(129)
POWER /= POWER.sum()


def confirmed(raw, period):
    """Find a rise above the preceding cycle with a symmetric bandpass."""
    offset = 104
    half = (len(MID) + len(ENERGY) - 2) // 2
    if len(raw) < period + offset + H + 2 * half:
        return None
    z = np.convolve(raw, MID, mode="valid")
    p = np.convolve(z * z, ENERGY, mode="valid")
    hist = sliding_window_view(p[:-offset], period)[-H:].max(1)
    level = 0.003 * np.mean(raw[-period:] ** 2) + 1.0e-12
    hits = np.flatnonzero(p[-H:] > np.maximum(32.0 * hist, level))
    return max(0, int(hits[0]) - half) if len(hits) else None


def centered(x, taps):
    h = len(taps) // 2
    return np.convolve(np.pad(x, h, mode="reflect"), taps, mode="valid")


def loss_evidence(x, hz):
    """Return current mid-band energy and that at the same phase one turn ago."""
    band = centered(x, KERNEL)
    p = centered(band**2, POWER)
    t = np.r_[0.0, np.cumsum(hz[:-1]) / SR]
    prev = np.interp(t[-H:] - 1.0, t, p, left=0.0)
    return p[-H:], prev


def weights(u):
    # Project (1-u,u,0) radially in the plane with sum=1, centered on its centroid.
    scale = 1.0 / np.sqrt(1.0 - 3.0 * u * (1.0 - u))
    c = (1.0 - scale) / 3.0
    return scale * (1.0 - u) + c, scale * u + c, c


def combine(base, slow, f0, k, since):
    """Keep the slower phase shape in the middle while tracking current group power."""
    f = k * f0
    n = np.count_nonzero(f < 4600.0)
    width = max(f0 * 1.25, 260.0)
    g = np.exp(-0.5 * np.square((f[:n, None] - f[:n]) / width))
    now = abs(base[:, :n]) ** 2 @ g
    then = abs(slow[:, :n]) ** 2 @ g
    slow[:, :n] *= np.minimum(2.0, np.sqrt(now / (then + 1.0e-18)))
    w = ramp((f - 480.0) / 520.0) * ramp((3600.0 - f) / 600.0)
    settled = base + (slow - base) * w
    return base + (settled - base) * ramp((since[:, None] - 0.9) / 0.8)
