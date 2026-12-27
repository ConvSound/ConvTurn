# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Estimate the gain supported by the observed decay over one cycle."""

import numpy as np
from scipy.fft import fft, ifft, next_fast_len
from scipy.ndimage import uniform_filter1d

from ._signal import SR, H, ramp


def _triangle(x, width):
    x = uniform_filter1d(x, width, axis=0, mode="constant")
    return uniform_filter1d(x, width, axis=0, mode="constant")


def _angular_power(z, width, theta):
    """Evaluate the whole neighborhood at each sample's *own* angle.

    The autocorrelation along order gives Fourier coefficients in the angle.
    Average those, never a waveform rotated by future control values.
    """
    n = z.shape[1]
    size = next_fast_len(2 * n - 1)
    c = ifft(abs(fft(z, size, axis=1)) ** 2, axis=1)[:, :n]
    terms = _triangle(c, width)[-len(theta) :]
    w = np.exp(1j * np.outer(theta, np.arange(1, n)))
    return 0.5 * terms[:, 0].real + (terms[:, 1:] * w).real.sum(1)


def groups(z):
    return np.column_stack((np.linalg.norm(z[:, :4], axis=1), np.linalg.norm(z[:, 4:], axis=1)))


def _changes(before, now):
    # Remove shared amplitude modulation to isolate changes in spectral balance.
    floor = 1.0e-12 + 1.0e-4 * np.linalg.norm(before, axis=1)
    scale = (before * now).sum(1) / ((before**2).sum(1) + floor**2)
    drift = np.linalg.norm(now - before * scale[:, None], axis=1)
    drift /= np.linalg.norm(now, axis=1) + floor
    level = before + 0.045 * before.sum(1, keepdims=True) + 1.0e-14
    both = np.min((before - now) / level, axis=1)
    return ramp(drift / 0.12), ramp(both / 0.18)


def release(x, path, groups, previous, z, theta, cycles):
    phase = (np.cumsum(path) - path) / SR
    u = phase[-2 * H :] - 1.0
    old = np.interp(u, phase, x)
    width = min(H - 1, max(15, round(cycles * SR / path[-H:].mean())) | 1)
    now, past = _triangle(np.column_stack([x[-2 * H :], old]) ** 2, width)[-H:].T
    tiny = 1.0e-13 + 1.0e-6 * max(now.max(), past.max())
    ratio = (now + tiny) / (past + tiny)

    # Compare the same part of the cycle after scaling by the change
    # in total model energy. Do not extrapolate through a lattice reset.
    size = min(len(groups), len(path), len(x))
    t, g = phase[-size:], groups[-size:]
    if size <= H or phase[-H] - t[0] < 1.0:
        return np.zeros(H)
    loss = np.zeros(H)
    if size >= 2 * H and phase[-2 * H] - t[0] >= 1.0:
        mass = (g * g).sum(1)
        prior = np.interp(u, t, mass)
        floor = max(1.0e-14, 1.0e-6 * prior.max())
        expected = old * old * np.minimum(4.0, (mass[-2 * H :] + floor) / (prior + floor))
        power = _triangle(expected, width)[-H:]
        loss = ramp((0.9 - ratio) / 0.4) * np.maximum(
            0.0, 1.0 - np.sqrt((now + tiny) / (power + tiny))
        )

    # Check power at the rotation angle when the balance changes.
    before = np.stack([np.interp(u[-H:], t, v) for v in g.T], axis=1)
    change, both = _changes(before, g[-H:])
    if not np.any(ratio < 0.65):
        return -(1.0 - change) * loss
    n = min(previous.shape[1], z.shape[1])
    pair = np.vstack([previous[:, :n], z[:, :n]])
    projected = np.maximum(0.0, _angular_power(pair, width, theta))
    gain = np.minimum(1.0, np.sqrt((1.35 * now + tiny) / (projected + tiny)))
    angular = ramp((0.65 - ratio) / 0.47) * (gain - 1.0)
    base = -loss + change * (angular + loss)
    over = (now + tiny) / (projected + tiny)
    extra = (
        ramp((0.65 - ratio) / 0.26)
        * ramp((0.72 - over) / 0.37)
        * np.maximum(0.0, 1.0 - np.sqrt(over))
    )
    return base - both * ramp(loss / 0.16) * np.maximum(0.0, extra + base)
