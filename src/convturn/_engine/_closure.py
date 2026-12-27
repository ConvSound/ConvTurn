# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Estimate the last partial cycle for analysis using only received audio."""

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
from scipy.ndimage import map_coordinates
from scipy.signal import lfilter, lfiltic

from ._period import ANCHORS, D, weights
from ._signal import SR, TAU, H, ramp


def predict(x, n, order=24):
    a = sliding_window_view(x[-640:], order + 1)
    mat = a.T @ a
    gram = mat[:-1, :-1]
    gram.flat[:: order + 1] += 0.0002 * np.trace(gram) / order + 1.0e-14
    c = np.linalg.solve(gram, mat[:-1, -1])
    den = np.r_[1.0, -c[::-1]]
    state = lfiltic([1.0], den, y=x[: -order - 1 : -1])
    out = lfilter([1.0], den, np.zeros(n), zi=state)[0]
    cap = 1.5 * np.max(abs(x[-128:])) + 1.0e-12
    if not np.isfinite(out).all() or abs(out).max() > cap:
        return None
    return out


def continuation(x, hz, t, n):
    """Predict only the pressure change since the previous visit to this phase."""
    i = np.flatnonzero(t - 1.0 >= t[0])[-640:]
    if len(i) < 72:
        return predict(x, n)
    query = np.r_[t[i], t[-1] + hz[-1] * np.arange(1, n + 1) / SR] - 1.0
    u = np.interp(query, t, np.arange(len(t)))
    previous = map_coordinates(x, [u], order=5, mode="mirror")
    delta = x[i] - previous[: len(i)]
    extension = predict(delta, n)
    if extension is None:
        return None
    out = previous[-n:] + extension
    limit = 2.0 * max(np.max(abs(previous[-n:])), np.max(abs(x[-128:]))) + 1.0e-12
    return out if np.max(abs(out)) <= limit else None


def bridge(x, hz, k, width=0.12):
    """Complete the last 12% of the turn only where the next visit is missing."""
    phase = np.r_[0.0, np.cumsum(hz[:-1]) / SR]
    phase -= phase[-H]
    a = phase[ANCHORS - H, None]
    pos = a - D
    end = phase[-1]
    tail = pos + 1.0 - end
    join = ramp((D - 1.0 + width) / width)
    # Only extend far enough to close the phase join; earlier anchors stay intact.
    n = int(np.ceil(width * SR / hz[-1])) + 5
    extra = continuation(x, hz, phase, n)
    if extra is not None:
        wave = np.r_[x, extra]
        t = np.r_[phase, end + np.arange(1, n + 1) * hz[-1] / SR]
    else:
        wave, t = x, phase

    def sample(q):
        j = np.interp(q, t, np.arange(len(wave)))
        return map_coordinates(wave, [j], order=5, mode="mirror")

    now, more, old = sample(pos), sample(pos + 1.0), sample(pos - 1.0)
    if extra is None:
        more = np.where(tail > 0.0, now + x[-1] - sample([end - 1.0])[0], more)
    avail = ramp(-tail / 0.12)
    u = D * (avail + (1.0 - avail) * join)
    _, b, c = weights(u)
    full = ramp((pos - 1.0 - phase[0]) / 0.16)
    mix = now + (b * full + u * (1.0 - full)) * (more - now) + (c * full) * (old - now)
    return 2.0 * np.fft.ifft(mix, axis=1)[:, k] * np.exp((-1j * TAU) * a * k), phase
