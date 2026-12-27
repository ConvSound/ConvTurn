# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Re-open a pressure group without resetting the carriers that survived it."""

from functools import lru_cache

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
from scipy.ndimage import map_coordinates
from scipy.signal import butter, lfilter, minimum_phase, sosfilt

from ._period import ENERGY, MID, D, confirmed
from ._signal import SR, H, ramp

_GAP = 104
_HANDOFF = 24
_GUARD = (len(MID) + len(ENERGY) - 2) // 2
_INDEX = np.arange(H)
_HOLD = 0.35
_END = 1.6
_DECAY = np.exp(-1.0 / 32.0)


def _delay(h):
    return round(np.average(np.arange(len(h)), weights=h * h))


@lru_cache(maxsize=1)
def _sensors():
    # Keep the original magnitude response but concentrate its energy earlier.
    ear = minimum_phase(np.convolve(MID, MID[::-1]), n_fft=65536)
    sos = butter(2, [1200.0, 3280.0], btype="bandpass", fs=SR, output="sos")
    impulse = sosfilt(sos, np.r_[1.0, np.zeros(H)])
    long = np.hanning(49)
    short = np.hanning(25)
    return (
        (ear, long / long.sum(), _delay(ear) + len(long) // 2),
        (sos, short / short.sum(), _delay(impulse) + len(short) // 2),
    )


def _edge(band, window, delay, period, floor, first=0):
    p = np.convolve(band * band, window, "valid")
    peak = sliding_window_view(p[:-_GAP], period)[-H:].max(axis=1)
    hits = np.flatnonzero(p[-H:] > np.maximum(10.0 * peak, floor))
    if not len(hits) or hits[0] < first:
        return None
    # Locate the leading edge of the first excursion.
    i = int(hits[0])
    j = len(p) - H + i
    back = np.flatnonzero(p[j - _GAP : j] < 0.1 * p[j])
    if len(back):
        i += int(back[-1]) + 1 - _GAP
    return max(0, i - delay - _HANDOFF)


def _birth(raw, period):
    old = confirmed(raw, period)
    if len(raw) < period + _GAP + H:
        return None
    (ear, win, lag), (sos, tail, delay) = _sensors()
    floor = 0.01 * np.mean(raw[-period:] ** 2) + 1.0e-12
    if len(raw) >= period + _GAP + H + len(ear) + len(win) - 2:
        j = _edge(np.convolve(raw, ear, "valid"), win, lag, period, floor)
        if j is not None:
            return j
    # The less selective detector only owns the unobserved end of the block.
    if old is not None or len(raw) < period + _GAP + 2 * H + len(tail):
        return old
    return _edge(sosfilt(sos, raw), tail, delay, period, floor, H - (lag - delay))


def _align(z, k, f):
    """Remove shared timing error before comparing repeated phase visits."""
    low = (k * f < 1050.0) & (k <= 6)
    h = k[low]
    pair = z[1:, low] * z[:-1, low].conj()
    weight = abs(pair)
    delta = np.sum(weight * h * np.angle(pair), axis=1) / (weight @ (h * h) + 1.0e-18)
    phase = np.cumsum(np.clip(delta, -0.12, 0.12))
    z[1:] *= np.exp(-1j * np.outer(phase, k))


def _survivors(x, path, k, f, j):
    """Changing level is allowed. Missing pressure or uncertain phase isn't."""
    eligible = (k * f > 1100.0) & (k * f < 3150.0)
    edge = len(path) - H + j
    if edge < _GUARD or not eligible.any():
        return np.zeros(len(k), bool)
    t = (np.cumsum(path) - path) / SR
    end = min(t[edge] - 0.15, t[edge - _GUARD])
    turns = min(3, int(end))
    if turns < 2:
        return np.zeros(len(k), bool)
    queries = end - D - np.arange(turns)[:, None]
    pos = np.interp(queries, t, np.arange(len(x)))
    y = map_coordinates(x, [pos], order=3, mode="nearest")
    z = np.fft.ifft(y, axis=1)[:, k] * 2.0
    _align(z, k, f)
    level = abs(z)
    supported = np.all(level**2 > max(0.0002 * np.mean(y * y), 1.0e-16), axis=0)
    coherent = abs(np.mean(z / np.maximum(level, 1.0e-15), axis=0)) ** 2 > 0.99
    return eligible & supported & coherent


class Renewal:
    """Track new partials until their rotation rejoins the sustained group."""

    def __init__(self):
        self.age = 3.0
        self.birth = None
        self.since = np.full(H, 3.0)
        self.elapsed = _HANDOFF
        self.mask = np.empty(0, bool)
        self.pressure = None
        self.expire()

    def expire(self):
        self.fresh = np.empty(0, int)
        self.origin = 0.0
        self.samples = 0
        self.turns = 0.0
        self.power = np.zeros(3)

    def observe(self, raw, hz, live, voiced):
        self.birth = None
        if not live:
            self.age = 3.0
            self.elapsed = _HANDOFF
        if voiced and live and self.age >= 2.5:
            self.birth = _birth(raw, round(SR / hz.mean()))
        t = np.r_[0.0, np.cumsum(hz) / SR]
        age = self.age + t
        if self.birth is not None:
            j = self.birth
            age[j:] = t[j:] - t[j]
            self.elapsed = -j
        self.age = min(3.0, age[-1])

        # The blend maps [.9,1.7] to the slow shape. Use the
        # immediate shape for two new turns, restoring the slow one over a third.
        n = self.elapsed + _INDEX
        self.since = 0.9 + 0.8 * (age[:-1] - 2.0)
        joining = (n >= 0) & (n < _HANDOFF)
        self.since[joining] = age[:-1][joining] + 1.7 * (1.0 - n[joining] / _HANDOFF)
        self.elapsed = min(_HANDOFF, self.elapsed + H)
        self.path = hz
        # The last wet samples are still rendered on loss of spacing. The
        # voice reset retires their origin after EXIT, never before it.
        if not live:
            self.expire()

    def _weights(self, launch, shared, turns):
        age = np.arange(len(launch)) + self.samples
        entering = ramp(age / _HANDOFF)
        t = ramp((turns - _HOLD) / (_END - _HOLD))
        early = entering * (1.0 - t)
        mix = shared + early * (launch - shared)

        # Measure the actual cross term as the paths meet. A time average
        # over this whole block would leak later control values into the onset.
        raw = abs(np.stack([launch, shared, mix])) ** 2
        power = lfilter(
            [1.0 - _DECAY], [1.0, -_DECAY], raw, axis=1, zi=_DECAY * self.power[:, None]
        )[0]
        self.power = power[:, -1].copy()
        a, b, observed = power
        desired = a + t * (b - a)
        ratio = np.sqrt((desired + 1.0e-14) / (observed + 1.0e-14))
        amount = entering * ramp((_END - turns) / 0.3)
        scale = 1.0 + amount * (np.clip(ratio, 0.5, 1.65) - 1.0)
        return scale * early, scale * (1.0 - early)

    def rotation(self, theta, k, f0, live):
        self.theta = theta
        w = np.exp(1j * np.outer(theta, k))
        self.w = w
        j = self.birth
        if j is not None:
            self.expire()
            self.fresh = np.flatnonzero((k * f0 > 1100.0) & (k * f0 < 3150.0) & ~self.mask)
            self.origin = theta[j]
        else:
            j = 0
        if not len(self.fresh):
            return w

        i = self.fresh[self.fresh < len(k)]
        angle = np.exp(-1j * k[i] * self.origin)
        z = self.pressure[j:, i] * w[j:, i]
        turns = self.turns + np.r_[0.0, np.cumsum(self.path[j:]) / SR]
        a, b = self._weights(z @ angle, z.sum(axis=1), turns[:-1])
        # Both terms use this very sample and the same displacement integral.
        w[j:, i] *= a[:, None] * angle + b[:, None]
        self.samples += H - j
        self.turns = turns[-1]
        if self.turns >= _END:
            self.expire()
        return w
