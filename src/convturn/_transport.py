# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Translate resolved harmonic groups with a common phase clock."""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass
from math import pi, remainder, sqrt

import numpy as np

from ._spacing import confidence, corr, high, low, maxima, ramp

N = 2048
HOP = N // 4
_SAMPLES = np.arange(N) - N // 2
_FRACTION = np.arange(HOP) / HOP


@dataclass
class Reference:
    """Common displacement and per-order phase offsets at a group handoff."""
    high: bool
    shared: bool
    clock: tuple[float, float, float]
    bias: dict
    has_interval: bool = False


@dataclass
class Packet:
    """Translated analytic partials retained until their last hop is emitted."""
    phase: float
    hz: float
    ratio: float
    order: np.ndarray
    level: np.ndarray
    analytic: np.ndarray
    weight: float


def advance(old, hz, ratio, sr):
    """Integrate the product of linear pitch and ratio paths between frame centers."""
    phase, h, r = old
    mean = (h * (2 * r + ratio - 3.) + hz * (r + 2 * ratio - 3.)) / 6.
    return remainder(phase + 2 * pi * HOP * mean / sr, 2 * pi)


def adjustment(r, j, u=_FRACTION):
    """Integral of the ratio curve minus the tangent at frame j, in samples."""
    if r[j] is None:
        return None
    # Extend the nearest live ratio across a break, never interpolate across it.
    v = list(r)
    for step in (-1, 1):
        stop = 4 if step > 0 else -1
        for i in range(j + step, stop, step):
            if v[i] is None:
                for k in range(i, stop, step):
                    v[k] = v[i - step]
                break
    a, b, c, d = v
    if a == b == c == d:
        return None
    offset = (.5 * (b - a), 0., .5 * (c - b), 1.5 * (d - c) + .5 * (c - b))[j]
    return HOP * (offset + u * (b - v[j] + u * .5 * (c - b)))


def difference(frames: Sequence[Packet | None], win: np.ndarray, sr: int) -> np.ndarray:
    """Correct the four overlapping packets for pitch-ratio motion in this hop."""
    result = np.zeros(HOP)
    for j, packet in enumerate(frames):
        if packet is None:
            continue
        ratios = [None] * 4
        ratios[j] = packet.ratio
        for step in (-1, 1):
            for i in range(j + step, 4 if step > 0 else -1, step):
                a, b = sorted((i, i - step))
                if frames[i] is None or abs(frames[b].hz / frames[a].hz - 1.) > .20:
                    break
                ratios[i] = frames[i].ratio
        delta = adjustment(ratios, j)
        if delta is None:
            continue
        phase = (2. * pi * packet.hz / sr) * delta
        band = packet.order * packet.hz
        weight = packet.weight * ramp((band - 800.) / 100.) * ramp((2600. - band) / 400.)
        sl = slice((3 - j) * HOP, (4 - j) * HOP)
        z = packet.analytic[:, sl] * np.expm1(1j * packet.order[:, None] * phase)
        result += win[sl] * ((packet.level * weight) @ z).real
    return result


def radial(d, t, m):
    """Blend complex spectra towards the interpolated magnitude, limiting gain to 2."""
    mix = (1. - m) * d + m * t
    level = (1. - m) * abs(d) + m * abs(t)
    return mix * np.divide(level, np.maximum(abs(mix), .5 * level),
                           out=np.ones_like(level), where=level > 0.)


def _masks(f, hz, limit):
    orders = np.arange(1, int(limit / hz) + 2)
    distance = abs(f[None, :] / hz - orders[:, None])
    return orders, ramp((.72 - distance) / .44)


def _quadratic_gain(k, power, h, r):
    """Interpolate log levels locally with a centered slope, linearly beyond one order."""
    if r == 1.:
        return np.ones_like(power)
    level = np.log(np.maximum(k * np.sqrt(power), 1.e-12))
    target = np.clip(k * r, k[0], k[-1])
    step = target - k
    rise = np.roll(level, -1) - level
    fall = np.roll(level, 1) - level
    local = .5 * step * (rise - fall + step * (rise + fall))
    interior = (k > k[0]) & (k < k[-1]) & (abs(step) < 1.)
    change = np.where(interior, local, np.interp(target, k, level) - level)
    cap = 6. / (20. / np.log(10.))
    return np.exp(np.clip(change, -cap, cap) * ramp((k * h - 700.) / 300.))


class _Group:
    def __init__(self, sr):
        self.sr = sr
        self.f = np.fft.rfftfreq(N, 1. / sr)
        self.previous = None
        self.weight = 0.
        self.last = None
        self.current = None

    def _handoff(self, upper, orders):
        theta, h, r = self.previous
        last = self.last
        if (last is None or (last.high == upper and not last.shared)
                or abs(h / last.clock[1] - 1.) > .08):
            return None
        phase = advance(last.clock, h, r, self.sr)
        bias = {k: last.bias.get(k, 1. + 0j) for k in orders}
        self.current = Reference(upper, True, (phase, h, r), bias)
        return np.exp(1j * orders * (phase - theta)) * np.array([bias[k] for k in orders])

    def _cells(self, z, upper):
        """Translate the mid-band partials with a shared displacement per order."""
        theta, h, r = self.previous
        k, masks = _masks(self.f, h, 3200.)
        take = (k * h >= 600.) & (k * h <= 2850.)
        power = masks @ (abs(z) ** 2)
        if upper:
            gain = _quadratic_gain(k, power, h, r)[take]
        else:
            level = np.log(np.maximum(k * np.sqrt(power), 1.e-12))
            change = np.interp(k[take] * r, k, level) - level[take]
            cap = np.log(10.) * 6. / 20.
            gain = np.exp(np.clip(change, -cap, cap) * ramp((k[take] * h - 700.) / 300.))
        cells = 2. * np.fft.ifft(masks[take] * z, n=N)
        clock = theta + 2. * pi * h * (r - 1.) * _SAMPLES / self.sr
        return k[take], gain, cells * np.exp(1j * k[take, None] * clock)


def _blend(wet, translated, band, weight):
    if weight == 1.:
        return weight * np.fft.irfft(band * np.fft.rfft(translated - wet), n=N)
    v, t = np.fft.irfft(np.fft.rfft([wet, translated]) * band, n=N)
    # Solve for the new coefficient at the desired energy, holding the old one fixed.
    a, b = v @ v, t @ t
    old = (1. - weight) * v
    c = old @ t
    gap = weight * ((1. - weight) * a + b)
    root = sqrt(c * c + b * gap)
    beta = gap / max(root + c, 1.e-25) if c >= 0. else (root - c) / max(b, 1.e-25)
    return old + min(beta, 1.) * t - v


class Low(_Group):
    """Low fundamentals with explicit first-partial support from the oscillator."""

    def __init__(self, sr):
        super().__init__(sr)
        self.was_dry = False
        self.wet_count = 4
        self.coast = None
        self.pending = None
        self.packet = None
        self.restart = False

    def prepare(self, z: np.ndarray, grid: float) -> bool:
        """Share the exact first wet proposal with the decision to restart."""
        assert self.pending is None and self.previous is None and self.coast is None
        pick = low(z, self.f, grid)
        self.pending = z, grid, pick
        return pick is not None and pick[1] > .5

    def _initial(self, shifted, wet, harmonic, hz, ratio, omega):
        if self.coast is not None:
            old, _, age = self.coast
            if age <= 3 and abs(hz / old[1] - 1.) <= .08:
                return advance(old, hz, ratio, self.sr)
        self.restart = self.was_dry and self.weight > .5
        if self.restart:
            return remainder(.5 * HOP * omega, 2 * pi)
        if self.wet_count >= 4:
            first = shifted[0]
            projection = first @ harmonic
            if 2. * abs(projection) > .10 * max(np.vdot(first, first).real, 1.e-20):
                return -np.angle(projection)
        # Favor a group rotation that agrees with the existing rendered voice.
        values = np.fft.fft(np.r_[0., (shifted @ wet).conj()], 128).real
        return remainder(int(np.argmax(values)) * 2 * pi / 128, 2 * pi)

    def _lower_band(self, wet, translated):
        _, h, r = self.previous
        v = self.f / r
        lower = ramp((self.f - .32 * h) / (.42 * h)) * ramp((self.f / (h * r) - 1.2) / .6)
        upper = ramp((1200. - v) / 300.)
        band = lower * upper
        change = _blend(wet, translated, band, self.weight)
        w, d = np.fft.rfft([wet, change])
        mix = w + d
        # At a fresh start the whole shoulder needs protection from cancellation.
        if self.restart:
            keep = (1. - self.weight * band) * w
            active = ramp((self.f - 600.) / 100.) * (band > 0.)
        else:
            keep = (1. - self.weight * upper) * w
            active = ramp((v - 800.) / 100.) * (upper > 0.)
        size = abs(keep) + abs(mix - keep)
        rise = np.divide(size, np.maximum(abs(mix), .5 * size),
                         out=np.ones_like(size), where=size > 1.e-12) - 1.
        return change + np.fft.irfft(mix * (rise * active), n=N)

    def _mid_band(self, z, wet, change):
        theta, h, r = self.previous
        orders, level, analytic = self._cells(z, False)
        rotation = self._handoff(False, orders)
        if rotation is None:
            self.current = Reference(False, False, self.previous, {})
        else:
            theta = self.current.clock[0]
            analytic *= rotation[:, None]

        # Let stronger mid-band evidence carry a handoff without affecting the low band.
        weight = self.weight
        if h > 120. and weight < 1.:
            root = ramp((corr(abs(z), self.f, h, (self.f > 50.) & (self.f < 920.)) - .38) / .40)
            weight = max(weight, min(root, confidence(z, self.f, h, self.last, self.sr)))
        self.packet = Packet(theta, h, r, orders, level, analytic, weight)
        v = self.f / r
        w, d, t = np.fft.rfft([wet, change, (level @ analytic).real])
        moved = radial(w, t, weight * ramp((2600. - v) / 400.))
        return change + np.fft.irfft(ramp((v - 800.) / 100.) * (moved - w - d), n=N)

    def _support(self, wet, translated, harmonic):
        _, h, r = self.previous
        mask = ramp((self.f / h - .32) / .42) * ramp((1.8 - self.f / (h * r)) / .6)
        v, t, a = np.fft.irfft(np.fft.rfft([wet, translated, harmonic]) * mask)
        response = np.fft.irfft(np.fft.rfft(a) * mask)
        # Only add oscillator energy that agrees with the voice and fits the target.
        gap = t @ t - v @ v
        c, b = v @ response, response @ response
        scale = 0.
        if gap > 0. and c >= 0. and b >= 1.e-20:
            scale = min(1., gap / (sqrt(c * c + b * gap) + c))
        return self.weight * scale * a

    def frame(
        self, z: np.ndarray, wet: np.ndarray, grid: float | None,
        ratio: float, harmonic: np.ndarray,
    ) -> np.ndarray | float:
        """Return the additive correction and retain the mid-band packet for this hop."""
        self.packet = None
        self.wet_count = 1 if self.was_dry else min(4, self.wet_count + 1)
        if self.pending is None:
            pick = low(z, self.f, grid)
        else:
            saved, hint, pick = self.pending
            self.pending = None
            assert saved is z and hint == grid
        self.weight = pick[1] if pick else 0.
        if self.weight <= 0.:
            self.previous = None
            return 0.
        hz = pick[0]
        orders, masks = _masks(self.f, hz, 1300.)
        cells = 2. * np.fft.ifft(masks * z, n=N)
        omega = 2 * pi * hz * (ratio - 1.) / self.sr
        shifted = cells * np.exp(1j * orders[:, None] * omega * _SAMPLES)
        if self.previous is None or abs(hz / self.previous[1] - 1.) > .20:
            phase = self._initial(shifted, wet, harmonic, hz, ratio, omega)
        else:
            phase = advance(self.previous, hz, ratio, self.sr)
        self.previous = phase, hz, ratio
        translated = (np.exp(1j * orders * phase) @ shifted).real
        change = self._lower_band(wet, translated)
        change = self._mid_band(z, wet, change)
        return change + self._support(wet + change, translated, harmonic)


def live_bias(z, f, h, bias):
    """Retain offsets only for orders still backed by a local peak after a gap."""
    a = abs(z)
    bins, hz = maxima(a, f, 50., 2600.)
    orders = np.rint(hz / h).astype(int)
    loud = a[bins] >= .016 * np.max(a[(f > 50.) & (f < 2600.)])
    supported = ((abs(hz / h - orders) < .28) & (orders * h > 800.)
                 & (orders * h < 2600.) & loud)
    return {k: bias[k] for k in orders[supported] if k in bias}


class High(_Group):
    """Translate the mid band when the lowest partials are more widely spaced."""

    def __init__(self, sr):
        super().__init__(sr)
        self.bias = {}
        self.after_dry = False

    def _rotation(self, z, orders, projection):
        rotation = self._handoff(True, orders)
        if rotation is not None:
            self.bias = dict(zip(orders, rotation))
            return rotation

        if self.after_dry:
            self.bias = live_bias(z, self.f, self.previous[1], self.bias)
        if self.restart:
            self.bias.clear()
        valid = abs(projection) > 1.e-13
        ref = np.divide(projection.conj(), abs(projection),
                        out=np.ones_like(projection), where=valid)
        prev = np.array([self.bias.get(k, v) for k, v in zip(orders, ref)], dtype=complex)
        # Keep each previous rotation within a quarter cycle of the wet projection.
        diff = prev * ref.conj()
        after = np.where(diff.real >= 0., prev, ref * np.where(diff.imag >= 0., 1j, -1j))
        self.bias = dict(zip(orders[valid], after[valid]))
        self.current = Reference(True, False, self.previous, dict(self.bias))
        return np.where(valid, after, 1. + 0j)

    def move(
        self, z: np.ndarray, wet: np.ndarray, grid: float | None, r: float,
    ) -> np.ndarray | float:
        """Return the additive mid-band correction for a high fundamental."""
        pick = high(z, self.f, grid)
        self.weight = 0.
        if pick:
            h, q = pick
            prior = self.last
            if prior and ((prior.high and not prior.shared) or abs(h / prior.clock[1] - 1.) > .08):
                prior = None
            self.weight = min(q, confidence(z, self.f, h, prior, self.sr))
        if self.weight <= 0.:
            self.previous = None
            self.bias.clear()
            self.after_dry = False
            return 0.

        self.restart = self.previous is None or abs(h / self.previous[1] - 1.) > .08
        if self.restart:
            theta = pi * h * (r - 1.) * HOP / self.sr
        else:
            theta = advance(self.previous, h, r, self.sr)
        self.previous = theta, h, r
        orders, gain, moved = self._cells(z, True)
        rotation = self._rotation(z, orders, moved @ wet)
        self.after_dry = False
        translated = ((gain * rotation) @ moved).real
        v = self.f / r
        mask = self.weight * ramp((v - 800.) / 200.) * ramp((2600. - v) / 400.)
        distance = abs(self.f - np.rint(self.f / (r * h)) * r * h)
        support = mask * ramp(2. - distance / self.f[1])
        w, t = np.fft.rfft([wet, translated])
        return np.fft.irfft(radial(w, t, support) - w, n=N)
