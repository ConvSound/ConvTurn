# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Pitch-synchronous high-band correction on completed mono hops."""

from collections import deque

import numpy as np
from scipy.signal import firwin, lfilter

from ._excitation import _footprint, _slope
from ._transport import HOP, N


_BANDS = ((3500., 8000.), (8000., 12000.))
_TAPS = 129
_GROUP_DELAY = (_TAPS - 1) // 2
_STEPS = N // HOP
_WINDOW = np.hanning(N + 1)[:-1]
_OVERLAP = _WINDOW @ _WINDOW / HOP
_FRACTION = (np.arange(HOP) + .5) / HOP
_OFFSETS = np.arange(-12, 13)


def _clocks(hz, ratios, sr):
    """Integrate each interval's IF and a linearly varying pitch ratio."""
    source = np.cumsum(np.repeat(hz, HOP)) / sr
    # Integrating deviations keeps the constant-ratio clock exactly scaled.
    base = ratios[0]
    change = ratios[:-1, None] - base + np.diff(ratios)[:, None] * _FRACTION
    target = base * source + np.cumsum(hz[:, None] * change) / sr
    return source, target


def _free_bins(x, sr, ratios):
    """Protect strong lines and the range swept by their destinations."""
    freq = np.fft.rfftfreq(N, 1. / sr)
    power = abs(np.fft.rfft(x * _WINDOW)) ** 2
    peaks = np.flatnonzero((power[1:-1] > power[:-2]) & (power[1:-1] >= power[2:])) + 1
    peaks = peaks[(freq[peaks] >= 3000.) & (freq[peaks] <= 17000.)]
    evidence = np.zeros_like(power)
    # Scale the threshold with the number of bins competing in each band.
    for lo, hi in ((3200., 8000.), (8000., 16500.)):
        band = (freq >= lo) & (freq < hi)
        here = peaks[freq[peaks] < 8000.] if hi == 8000. else peaks[freq[peaks] >= 8000.]
        relative = power[here] / max(power[band].mean(), 1.e-24)
        evidence[here] = _slope(relative, np.log(band.sum()), np.log(100. * band.sum()))

    low, high = ratios.min(), ratios.max()
    steps = int(np.ceil((high - low) * 17000 * N / sr / 2))
    protected = _footprint(evidence, 1.)
    for ratio in np.linspace(low, high, steps + 1):
        np.maximum(protected, _footprint(evidence, ratio), out=protected)
    return 1. - protected


class _CycleDifference:
    """Compare adjacent cycles at equal phase, using a fractional delay."""

    def __init__(self, turns):
        indices = np.flatnonzero(turns >= turns[len(_OFFSETS) // 2] + 1.)
        pos = np.interp(turns[indices] - 1., turns, np.arange(N))
        taps = np.rint(pos).astype(int)[:, None] + _OFFSETS
        if len(taps) and (taps.min() < 0 or taps.max() >= N):
            raise ValueError("Cycle interpolation extends beyond the frame")
        d = pos[:, None] - taps
        weights = np.sinc(d) * np.sinc(d / (_OFFSETS[-1] + 1))
        self.indices = indices
        self.taps = taps
        self.weights = weights / weights.sum(axis=-1, keepdims=True)
        self.overlap = _WINDOW[indices] * np.interp(pos, np.arange(N), _WINDOW)
        self.angle = 2 * np.pi * turns

    def measure(self, raw, filtered):
        z = np.exp(-1j * self.angle) @ (_WINDOW * raw)
        if abs(z) < 1.e-6:
            return None
        phase = self.angle[self.indices] + np.angle(z)
        past = np.einsum("...ij,ij->...i", filtered[..., self.taps], self.weights)
        diff = (filtered[..., self.indices] - past) / np.sqrt(2.)
        power = diff ** 2 * self.overlap
        orders = np.array([1., 2., 3., 4., .5, 1.5])
        basis = np.exp(-1j * orders[:, None] * phase)
        profile = power @ basis.T / np.maximum(power.sum(-1, keepdims=True), 1.e-24)
        excess = abs(profile[:, 0]) - np.sqrt((abs(profile[:, -2:]) ** 2).mean(axis=1))
        confidence = _slope(excess, 0., .5)
        return diff, power, phase, profile[:, :4], confidence

    def write(self, change):
        """Apply the transpose of the difference operator to the correction."""
        result = np.zeros((len(change), N))
        result[:, self.indices] = change
        for x, y in zip(change, result, strict=True):
            y -= np.bincount(self.taps.ravel(), weights=(self.weights * x[:, None]).ravel(),
                             minlength=N)
        return result / np.sqrt(2.)


def _gain(source, target, power, phase):
    """Match smoothed power profiles while retaining the target's band energy."""
    order = np.arange(1, 5)
    basis = 2. * (1. - order[:, None] / 5) * np.exp(1j * order[:, None] * phase)
    # The Fejer-smoothed profiles have unit mean. Add a 0.15 noise floor.
    desired = 1.15 + (source @ basis).real
    current = 1.15 + (target @ basis).real
    gain = np.clip(np.sqrt(desired / current), .5, 2.)
    energy = power.sum(-1)
    scaled = (gain ** 2 * power).sum(-1)
    normal = np.sqrt((energy + 1.e-24) / (scaled + 1.e-24))
    return gain * normal[:, None] - 1.


def _correction(raw, filtered, rows, sr):
    if not all(wet for _, _, wet in rows):
        return None
    observations = np.array([row[0] for row in rows])
    hz = observations[:, 1]
    if np.any(hz <= 0.) or np.any(observations[:, 3] < 3) or np.max(abs(np.diff(np.log(hz)))) > .06:
        return None
    ratios = np.array([row[1] for row in rows])
    source, target = _clocks(hz[1:], ratios, sr)
    src = _CycleDifference(source).measure(raw[0], filtered[0])
    if src is None or not np.any(src[-1]):
        return None
    dest = _CycleDifference(target)
    dst = dest.measure(raw[1], filtered[1])
    if dst is None:
        return None
    diff, power, phase, profile, _ = dst
    change = _gain(src[-2], profile, power, phase) * diff * src[-1][:, None]
    weight = np.sqrt(dest.overlap / _OVERLAP)
    increment = np.zeros((2, N))
    increment[:, dest.indices] = change * weight
    guarded = np.fft.irfft(_free_bins(raw[0], sr, ratios) * np.fft.rfft(increment), n=N)
    return dest.write(guarded[:, dest.indices] * weight)


def _advance(buffer, block):
    buffer[..., :-HOP] = buffer[..., HOP:]
    buffer[..., -HOP:] = block


class PairStream:
    """Two forward FIR stages, with both group delays inside the hop buffer."""

    delay = N + HOP

    def __init__(self, sr):
        self.sr = sr
        self.kernel = [firwin(_TAPS, band, fs=sr, pass_zero=False) for band in _BANDS]
        self.pre = np.zeros((2, 2, _TAPS - 1))
        self.post = np.zeros((2, _TAPS - 1))
        self.raw = np.zeros((2, N + 2 * HOP))
        self.band = np.zeros((2, 2, N + 2 * HOP))
        self.rows = deque(maxlen=1 + _STEPS + _STEPS // 2)
        self.pending = np.zeros((2, N))
        self.previous = np.zeros((2, HOP))
        self.active = 0

    def push(self, start, block, row, eligible):
        """Accept dry and rendered hops and return the hop at start - delay."""
        _advance(self.raw, block)
        for i, kernel in enumerate(self.kernel):
            band, self.pre[i] = lfilter(kernel, [1.], block, zi=self.pre[i])
            _advance(self.band[:, i], band)
        self.rows.append(row)
        delay = _GROUP_DELAY
        if start >= 2 * N and eligible:
            # Analyse [start - N, start). Observations refer to window centres.
            rows = list(self.rows)[:_STEPS + 1]
            change = _correction(self.raw[:, HOP:HOP + N],
                                 self.band[..., HOP + delay:HOP + delay + N], rows, self.sr)
            if change is not None:
                self.active += 1
                self.pending += change

        y = self.raw[1, :HOP].copy()
        for i, kernel in enumerate(self.kernel):
            step, self.post[i] = lfilter(kernel, [1.], self.pending[i, :HOP], zi=self.post[i])
            y[:HOP - delay] += self.previous[i, delay:]
            y[HOP - delay:] += step[:delay]
            self.previous[i] = step
        self.pending[:, :-HOP] = self.pending[:, HOP:]
        self.pending[:, -HOP:] = 0.
        return y
