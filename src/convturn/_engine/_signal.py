# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Timebase and input constraints shared by the 48 kHz renderer."""

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
from scipy.signal import firwin, lfilter, lfiltic

SR = 48_000
H = 256
N = 2048
TAU = 2.0 * np.pi
LP = firwin(65, 16_600.0, fs=SR, window=("kaiser", 6.5))


EXIT = 1.0 - np.sin(0.5 * np.pi * np.clip(np.arange(H) / 96.0, 0.0, 1.0)) ** 2


def control(values):
    """Check decimal endpoints at the precision used by the caller."""
    value = np.asarray(values)
    if value.shape not in ((), (H,)) or value.dtype.kind not in "fiu":
        raise ValueError(f"expected a scalar or {H} linear ratios")
    dtype = value.dtype if value.dtype.kind == "f" else float
    lo, hi = np.array([0.8, 1.2], dtype=dtype)
    if not np.all((value >= lo) & (value <= hi)):
        raise ValueError("expected linear ratios in [0.8, 1.2]")
    return np.clip(np.broadcast_to(value, (H,)).astype(float), 0.8, 1.2)


def ramp(t):
    return np.sin(0.5 * np.pi * np.clip(t, 0.0, 1.0)) ** 2


def interp(x, t):
    """Cubic interpolation entirely inside the history and the received block."""
    j = np.clip(t.astype(int), 1, len(x) - 3)
    u = t - j
    a, b, c, d = x[j - 1], x[j], x[j + 1], x[j + 2]
    return b + u * (
        (-2 * a - 3 * b + 6 * c - d) / 6
        + u * ((a - 2 * b + c) / 2 + u * (-a + 3 * b - 3 * c + d) / 6)
    )


def short_edge(history, kernel=LP):
    """Forecast FIR boundary conditions, never play the predicted extension."""
    half = len(kernel) // 2
    d = history[-512:]
    u = sliding_window_view(d, 33)
    normal = u.T @ u
    g = normal[:-1, :-1]
    g.flat[:: len(g) + 1] += 0.0002 * np.trace(g) / len(g) + 1.0e-15
    a = np.linalg.solve(g, normal[:-1, -1])
    den = np.r_[1.0, -a[::-1]]
    state = lfiltic([1.0], den, y=d[:-33:-1])
    extra = lfilter([1.0], den, np.zeros(half), zi=state)[0]
    peak = np.max(np.abs(d[-96:]))
    bad = np.flatnonzero(~np.isfinite(extra) | (abs(extra) > 1.6 * peak))
    if len(bad):
        i = bad[0]
        extra[i:] = extra[i - 1] if i else d[-1]
    data = history[-H - half :]
    data = np.pad(data, (H + half - len(data), 0), mode="reflect")
    return np.convolve(np.r_[data, extra], kernel, mode="valid")
