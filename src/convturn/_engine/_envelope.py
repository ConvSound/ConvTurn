# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Target-only upper-band color for the block-causal pressure renderer."""

import numpy as np
from scipy.ndimage import gaussian_filter1d, maximum_filter1d, uniform_filter1d
from scipy.signal import lfilter

from ._bank import ORDERS
from ._signal import SR, TAU, H, ramp
from ._transfer import gains

_DB = np.log(10.0) / 20.0
_LIMIT = 12.0 * _DB


def _smooth(x, width):
    return gaussian_filter1d(x, width, axis=-1, mode="nearest")


def _support(p, k, f):
    """A weak group can inform its neighbors before it can be amplified itself."""
    band = ramp((k * f - 3150.0) / 400.0) * ramp((11000.0 - k * f) / 1000.0)
    neighbor = np.maximum(np.r_[0.0, p[:-1]], np.r_[p[1:], 0.0])
    adjacent = ramp((neighbor / np.maximum(p, 1.0e-16) - 0.002) / 0.025)
    width = max(1.0, 350.0 / f)
    power = _smooth(p, width) * (np.sqrt(2.0 * np.pi) * width)
    db = 10.0 * np.log10((power + 1.0e-25) / (p.sum() + 1.0e-18))
    return band * adjacent * ramp((db + 60.0) / 18.0), ramp((db + 52.0) / 10.0)


def _borrow(profile, freq, previous, amount, f):
    if not amount or previous is None:
        return profile
    old = np.interp(freq, *previous, right=0.0)
    agreement = ramp((np.sqrt(profile * old).sum() - 0.60) / 0.25)
    width = max(1.0, 350.0 / f)
    difference = 10.0 * np.log10(
        (_smooth(profile, width) + 1.0e-18) / (_smooth(old, width) + 1.0e-18)
    )
    trust = amount * agreement * ramp((12.0 - abs(difference)) / 8.0)
    return profile + 0.75 * trust * (old - profile)


def _shape(observed, p, k, f, ratios, band, *, balance=1.0):
    """Fit an envelope on the source grid. Each row uses a single ratio."""
    amplitude = k * np.sqrt(observed)
    width = max(0.8, 165.0 / f)

    def envelope(x):
        return np.log(_smooth(x, width) + 1.0e-15)

    before = envelope(amplitude)
    wanted = np.interp(ratios[:, None] * k, k, before)
    level = np.log(np.maximum(amplitude, 0.05 * np.exp(before)) + 1.0e-15)
    curvature = np.diff(level, n=2, prepend=level[0], append=level[-1])
    roughness = np.sqrt(_smooth(curvature**2, max(2.0, 550.0 / f)))
    broad = ramp((roughness / _DB - 4.0) / 8.0)
    mass = band * p
    request = np.zeros_like(wanted)
    error = wanted - before
    for i in range(3):
        # Smooth the correction, not the individual carrier amplitudes.
        step = _smooth(error, 0.85)
        request += step + broad * (_smooth(error, 1.65) - step)
        gain = band * np.clip(request, -_LIMIT, _LIMIT)
        power = np.sum(mass * np.exp(2.0 * gain), axis=1, keepdims=True)
        offset = 0.5 * np.log((mass.sum() + 1.0e-20) / (power + 1.0e-20))
        gain = band * np.clip(request + balance * offset, -_LIMIT, _LIMIT)
        if i < 2:
            error = wanted - envelope(amplitude * np.exp(gain))
    return gain


def _fluctuation(dest, k, phase, p, band):
    """Fraction not explained by a constant complex coefficient on each order."""
    carrier = np.exp(1j * np.outer(phase, k))
    mean = np.mean(dest * carrier.conj(), axis=0)
    variance = np.mean(abs(dest - carrier * mean) ** 2, axis=0)
    fraction = (variance @ band) / (p @ band + 1.0e-20)
    return ramp((fraction - 0.003) / 0.045)


def _preserve(dest, phase, p, band, log_gain):
    """One regularized step on the complex first angular moment of band energy."""
    mass = band * p
    total = mass.sum() + 1.0e-20
    scale = np.sqrt(band / total)
    pair = dest[:, 1:] * dest[:, :-1].conj() * np.exp(-1j * phase[:, None])
    c = np.mean(pair, axis=0) * scale[1:] * scale[:-1]
    gain = np.exp(log_gain)
    after = (mass / total) * gain**2
    norm = after.sum(1, keepdims=True) + 1.0e-17
    fraction = after / norm
    new = gain[:, 1:] * gain[:, :-1] * c / norm
    moment = new.sum(1, keepdims=True)
    error = c.sum() - moment[:, 0]

    # Each log gain affects its two pairs and the common power denominator.
    derivative = -2.0 * fraction * moment
    derivative[:, 1:] += new
    derivative[:, :-1] += new
    jac = np.stack([derivative.real, derivative.imag], axis=1)
    rhs = np.stack([error.real, error.imag], axis=1)
    cost = band**2 / (fraction + 0.15 / len(p))
    weighted = jac * cost[:, None, :]
    gram = np.einsum("bij,bkj->bik", weighted, jac) + 0.04 * np.eye(2)
    coeff = np.linalg.solve(gram, rhs[..., None])[:, :, 0]
    step = np.einsum("bi,bij->bj", coeff, weighted)
    limit = band * _LIMIT
    revised = np.clip(log_gain + np.clip(step, -4.0 * _DB, 4.0 * _DB), -limit, limit)
    power = np.sum(mass * np.exp(2.0 * revised), axis=1, keepdims=True)
    offset = 0.5 * np.log(total / (power + 1.0e-20))
    return np.clip(revised + band * offset, -limit, limit)


class Envelope:
    """Follow midrange and upper-band gains on the target harmonics only."""

    decay = np.exp(-1.0 / 10.0)

    def __init__(self):
        self.gain_delta = np.zeros(len(ORDERS))
        self._profile = None
        self._upper_delta = np.zeros(len(ORDERS))
        self._last_control = 1.0

    def remap(self, mapped):
        # Observations stay in Hz. Only filter states change order.
        self.gain_delta = mapped(self.gain_delta)
        self._upper_delta = mapped(self._upper_delta)

    @staticmethod
    def _evidence(p, k, f):
        band, strength = _support(p, k, f)
        peak = maximum_filter1d(p, 13)
        coverage = ramp((p / (peak + 1.0e-6 * p.sum() + 1.0e-20) - 0.0001) / 0.0024)
        count = 11.0 * uniform_filter1d(coverage, 11, mode="constant")
        return band * ramp((count - 3.0) / 3.0), strength, coverage

    @staticmethod
    def _resolve(observed, p, k, f, ratios, band, coverage):
        indices = np.flatnonzero(coverage > 0.5)
        if len(indices) < 4:
            return np.zeros((len(ratios), len(k)))
        # Interpolate missing *observations*, never write them into the carrier.
        level = np.sqrt(observed) * k
        estimate = np.interp(k, k[indices], level[indices])
        envelope = (coverage * level + (1.0 - coverage) * estimate) / k
        mass = p * band
        count = mass.sum() ** 2 / (mass @ mass + 1.0e-30)
        return _shape(envelope**2, p, k, f, ratios, band, balance=ramp((count - 2.0) / 6.0))

    def _upper(self, k, hz, changing, stream):
        f = hz.mean()
        dest = stream.dest[:, : len(k)]
        p = np.mean(abs(dest) ** 2, axis=0)
        total = p.sum() + 1.0e-18
        profile = p / total
        previous = self._profile if stream.live and not stream.period.restart else None
        self._profile = (k * f, profile)
        band, strength, coverage = self._evidence(p, k, f)
        if not changing.any() or not np.any(band * strength):
            return np.zeros((H, len(k)))
        phase = np.r_[0.0, np.cumsum(hz[:-1])] * TAU / SR
        amount = _fluctuation(dest, k, phase, p, band)
        observed = _borrow(profile, k * f, previous, amount, f) * total
        r = stream.ratio
        ratios = r[:1] if np.all(r == r[0]) else r
        g = self._resolve(observed, p, k, f, ratios, band, coverage)
        if amount:
            g += amount * (_preserve(dest, phase, p, band, g) - g)
        g[:, stream.bank.freeze[: len(k)] > 0] = 0.0
        delta = ramp((len(stream.active) * f / SR - 2.75) / 1.25) * np.expm1(g * strength)
        v = np.broadcast_to(delta, (H, len(k))).copy()
        v[~changing] = 0.0
        return v

    def _blend(self, k, v, stream):
        def follow(a):
            return lfilter(
                [1.0 - a], [1.0, -a], v, axis=0, zi=a * self._upper_delta[None, : len(k)]
            )[0]

        # New measurements need a seam; large control moves need a faster response.
        prior = self._last_control if stream.live else stream.ratio[0]
        self._last_control = stream.ratio[-1]
        travel = np.maximum.accumulate(abs(stream.ratio - prior))
        slow = follow(self.decay)
        amount = ramp(2.0 * np.outer(travel, k))
        return slow + amount * (follow(np.exp(-1.0)) - slow)

    def _mid(self, hz, changing, stream):
        if not stream.live:
            self.gain_delta.fill(0.0)
        k = stream.orders
        width = np.count_nonzero(k * hz.mean() < 4200.0)
        if stream.frequency[0] and changing.any():
            g = gains(stream.dest, k, hz, stream.ratio, stream.bank.freeze, len(stream.active))
            v = np.broadcast_to(g - 1.0, (H, width))
        else:
            v = np.zeros((H, width))
        a = self.decay
        y = lfilter([1.0 - a], [1.0, -a], v, axis=0, zi=a * self.gain_delta[None, :width])[0]
        stream.dest[:, :width] *= 1.0 + y
        self.gain_delta[:width] = y[-1]
        self.gain_delta[width:] = 0.0

    def apply(self, hz, changing, stream):
        k = stream.orders[stream.orders * hz.mean() < 13800.0]
        n = len(k)
        if not stream.live:
            self._upper_delta.fill(0.0)
        if stream.frequency[0]:
            v = self._upper(k, hz, changing, stream)
        else:
            self._profile = None
            v = np.zeros((H, n))
        # Measure both bands before changing target power.
        self._mid(hz, changing, stream)
        if stream.link is not None:
            order, phase = stream.link
            if order <= len(stream.orders):
                stream.dest[:, order - 1] *= phase
        y = self._blend(k, v, stream)
        stream.dest[:, :n] *= 1.0 + y
        self._upper_delta[:n] = y[-1]
        self._upper_delta[n:] = 0.0
