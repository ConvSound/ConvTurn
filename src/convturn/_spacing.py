# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Local harmonic spacing and confidence for translating a voiced spectrum."""

import numpy as np


def ramp(x):
    return np.sin(np.pi * .5 * np.clip(x, 0., 1.)) ** 2


def maxima(a, f, lower, upper):
    """Return the bin indices and log-parabola frequencies of local peaks."""
    k = np.flatnonzero(
        (f > lower) & (f < upper) & (a > np.roll(a, 1)) & (a >= np.roll(a, -1))
    )
    left, mid, right = np.log(np.maximum([a[k - 1], a[k], a[k + 1]], 1.e-14))
    return k, (k + .5 * (right - left) / np.maximum(2 * mid - left - right, 1.e-9)) * f[1]


def _overlap(lag):
    """Normalized autocorrelation of the analysis Hann at a fractional frame lag."""
    return ((1. - lag) * (2. + np.cos(2. * np.pi * lag)) / 3.
            + np.sin(2. * np.pi * lag) / (2. * np.pi))


def corr(a, f, h, mask):
    power = a[mask] ** 2
    value = np.dot(power, np.cos(2. * np.pi * f[mask] / h)) / max(1.e-15, power.sum())
    return value / _overlap(f[1] / h)


def _fit(a, f, seed, bins, peaks, end, floor, upper, require_first):
    """Refine the spacing around a seed, rejecting inconsistent peak orders twice."""
    use = (f > 50.) & (f < end)
    order = np.rint(peaks / seed)
    near = (
        (f[bins] < end) & (a[bins] > floor * a[use].max())
        & (order >= 1) & (abs(peaks / seed - order) < .28)
    )
    if len(np.unique(order[near])) < 3:
        return None
    h = np.median(peaks[near] / order[near])
    near &= abs(peaks / h - order) < .20
    ids = order[near]
    if len(np.unique(ids)) < 3 or not np.any(ids <= (1 if require_first else 2)):
        return None
    h = float(np.average(peaks[near] / ids, weights=a[bins[near]] * ids))
    confidence = ramp((corr(a, f, h, use) - .38) / .40) * ramp((upper - h) / 25.)
    return h, float(confidence)


def spacing(z, f, grid, *, require_first=False, upper=145.):
    """Refine a live pitch hint using the low partials."""
    if not grid or not 65. <= grid < upper:
        return None
    a = abs(z)
    bins, peaks = maxima(a, f, 50., 920.)
    return _fit(a, f, grid, bins, peaks, 920., .085, upper, require_first)


def low(z, f, grid):
    if not grid:
        return None
    a = abs(z)
    bins, peaks = maxima(a, f, 50., 920.)
    best = None
    for seed in (grid, *peaks[f[bins] < 240.]):
        if 65. <= seed < 145.:
            pick = _fit(a, f, seed, bins, peaks, 920., .085, 145., True)
            if pick and (not best or pick[1] > best[1]):
                best = pick
    return best


def high(z, f, grid):
    """Allow weaker peaks and a wider evidence band for larger spacings."""
    if not grid:
        return None
    a = abs(z)
    bins, peaks = maxima(a, f, 50., 2600.)
    best = None
    for seed in (grid, *peaks[f[bins] < 500.]):
        if 145. <= seed < 500.:
            end = min(2600., max(920., 6.5 * seed))
            pick = _fit(a, f, seed, bins, peaks, end, .016, 500., True)
            if pick and 145. <= pick[0] < 500. and (not best or pick[1] > best[1]):
                best = pick
    return best


def _period_rise(z, mask, h, old, sr):
    """Additional coherence explained by a changing period within the frame."""
    if h == old or abs(h / old - 1.) > .08:
        return 0.
    x = np.fft.irfft(z * mask)
    norm = x @ x
    if norm < 1.e-18:
        return 0.
    samples = np.arange(len(x), dtype=float) - len(x) // 2

    def pair(half):
        a = np.interp(samples - half, samples, x, left=0., right=0.)
        b = np.interp(samples + half, samples, x, left=0., right=0.)
        return a @ b

    fixed = pair(.5 * sr / h)
    variable = pair(.5 * sr / (h + (h - old) * samples / (len(x) // 4)))
    return max(0., float((variable - fixed) / (norm * _overlap(sr / (h * len(x))))))


def confidence(z, f, h, last, sr):
    """Trust period motion only after two consecutive compatible pitch estimates."""
    mask = (f >= 1200.) & (f <= 2450.)
    base = corr(abs(z), f, h, mask)
    rise = _period_rise(z, mask, h, last.clock[1], sr) if last and last.has_interval else 0.
    return float(ramp((base + rise - .38) / .40))
