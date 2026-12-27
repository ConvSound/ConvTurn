# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Estimate target pressure at each harmonic, including attacks and releases."""

import numpy as np
from scipy.signal import lfilter

from ._analysis import aliases
from ._bank import ORDERS, TOP
from ._coupled import _triangle, groups, release
from ._joint import project
from ._period import ANCHORS, MID, U, combine
from ._renewal import Renewal, _survivors
from ._signal import SR, TAU, H, N, ramp

_ATTACK = ramp(np.arange(H) / 48.0)
_SLEW = np.exp(-1.0 / 22.0)
_POLE, _ZERO = 0.94, 0.55


def _shelf(x, a, b, previous):
    """(1-aL)/(1-bL). Swapping poles and zeros uses the same internal state."""
    z, _ = lfilter([1.0], [1.0, -b], x, axis=0, zi=b * previous[None])
    y = x + (b - a) * np.concatenate((previous[None], z[:-1]), axis=0)
    return y, z[-1]


def _growth(x):
    if len(x) < 5 * H + len(MID) - 1:
        return 0.0
    z = np.convolve(x, MID, "valid")[-5 * H :]
    old, now = np.mean(z[: -2 * H] ** 2), np.mean(z[-2 * H :] ** 2)
    return ramp(((now + 1.0e-13) / (old + 1.0e-13) - 2.0) / 4.0)


def _fit(slow, fast, source, f):
    delta = (fast - slow).real.sum(1)
    error = (source - slow).real.sum(1)
    mid = ramp((f - 480.0) / 520.0) * ramp((3600.0 - f) / 600.0)
    power = 0.25 * ((abs(slow) ** 2 + abs(fast) ** 2) @ mid)
    width = min(H - 1, round(0.43 * SR / f[0]) | 1)
    stats = np.column_stack([delta * error, delta * delta, power])
    dot, norm, mass = _triangle(stats, width).T
    step = np.clip(dot / (norm + 1.0e-14), 0.0, 1.0)
    saved = step * (2.0 * dot - step * norm)
    return step * ramp((saved / (mass + 1.0e-14) - 0.018) / 0.14)


def _lag(x, period):
    """Search close to the measured spacing, with equal support at every lag."""
    lo = max(1, int(0.84 * period))
    hi = min(len(x) - 64, int(np.ceil(1.19 * period)))
    n = min(round(period), len(x) - hi)
    if n < 64 or hi - lo < 2:
        return period
    now = x[-n:]
    past = x[-n - hi : -lo]
    dot = np.correlate(past, now, "valid")[::-1]
    norm = np.correlate(past * past, np.ones(n), "valid")[::-1]
    score = dot / np.sqrt(norm * (now @ now) + 1.0e-22)
    j = score.argmax()
    delta = 0.0
    if 0 < j < len(score) - 1:
        a, b, c = score[j - 1 : j + 2]
        delta = 0.5 * (c - a) / max(2.0 * b - a - c, 1.0e-15)
    return lo + j + delta


def _match(past, now):
    return (past @ now) / np.sqrt((past * past).sum(axis=-1) * (now @ now) + 1.0e-24)


def _agreement(x, tilted, path, lag):
    """Compare at identical times; the last partial turn may not be observable."""
    span = min(round(lag), len(path) - 1)
    phase = np.r_[0.0, np.cumsum(path[:-1]) / SR]
    t = np.arange(len(x))
    here = t[-span:]
    here = here[(phase[-span:] >= 1.0) & (here >= lag)]
    if len(here) < max(64, 0.65 * span):
        return 0.0, 0.0, 0.0
    old = np.interp(phase[here] - 1.0, phase, t)
    local = here - lag
    a, b = _match(np.interp(np.stack([old, local]), t, x), x[here])
    bright = _match(np.interp(local, t, tilted), tilted[here])
    return a, b, bright


def _focus(x, lag):
    # A single large pulse can determine the lag but not the whole phase arc.
    n = min(round(lag), len(x) - int(np.ceil(lag)))
    if n < 32:
        return 1.0
    t = np.arange(len(x))
    weight = abs(x[-n:] * np.interp(t[-n:] - lag, t, x))
    moment = weight @ np.exp(1j * (TAU / lag) * np.arange(n))
    return abs(moment) / (weight.sum() + 1.0e-18)


def _support(raw, bright):
    # Distances between unit-norm waveforms, before and after tilting.
    d = np.sqrt(max(0.0, 2.0 - 2.0 * raw))
    e = np.sqrt(max(0.0, 2.0 - 2.0 * bright))
    return ramp((0.75 - d) / 0.25) * ramp((0.85 - e) / 0.22)


class Pressure(Renewal):
    """Estimate in a tilted spectrum; hand both time scales back in real units."""

    loss_turns = 0.39

    def __init__(self):
        super().__init__()
        self.last = np.zeros(len(ORDERS), complex)
        self.end = None
        self.hold = 0
        self.need = 0.0
        self.groups = np.empty((0, 2))
        self.state = np.zeros((2, len(self.last)), complex)
        self.revision = None
        self.previous = None
        self.tail = 1.0
        self.samples_since = 0
        self.cycles_since = self.mix = self.rising = 0.0

    def remap(self, a, b):
        self.need = 0.0
        n = self.state.shape[1] // max(a, b)
        saved = self.state[:, a - 1 :: a][:, :n].copy()
        self.state.fill(0.0)
        self.state[:, b - 1 :: b][:, :n] = saved
        if self.revision is not None:
            self.revision *= a / b
        self.previous = None

    def prepare(self, old, hz, fit, length, voiced, returning):
        self.returning = returning
        self.restart = bool(
            len(old)
            and voiced
            and max(old[-1] / hz[0], hz[0] / old[-1]) > 1.2
            and aliases(old[-1], hz[0]) is None
        )
        if self.restart:
            # Reinterpret past samples in the new coordinate for this estimator
            # only. The source bank and note reader retain their actual history.
            self.expire()
            self.previous = None
            info = hz if fit is None else fit
            self.revision = np.r_[np.full(length - len(info), info[0]), info]
        elif not len(old):
            self.revision = None
        elif self.revision is not None:
            self.revision = np.r_[self.revision, hz][-N:]
            if np.array_equal(self.revision[:-H], old[H + len(old) - len(self.revision) :]):
                self.revision = None

    def _projection_coordinates(self, x, tilted, path, hz, live, changed):
        age = self.cycles_since if live else 0.0
        previous = self.need if live and not self.restart else 0.0
        self.need = 0.0
        if age >= 6.0 or len(path) <= H or changed or self.hold:
            return path, hz

        lag = _lag(x, SR / hz.mean())
        a, b, bright = _agreement(x, tilted, path, lag)
        self.need = ramp((0.92 - a) / 0.075)
        # History can request another check, never supply its answer.
        mix = max(self.need, previous) * ramp((6.0 - age) / 2.0)
        f = SR / lag
        if not mix or b <= a or not 55.0 <= f <= 540.0:
            return path, hz
        trust = ramp((b - 0.60) / 0.24) * ramp((b - a - 0.005) / 0.045)
        mix *= trust * _support(b, bright)
        if not mix:
            return path, hz
        mix *= 1.0 - ramp((_focus(x, lag) - 0.5) / 0.3)
        local = path + mix * (f - path)
        return local, local[-H:]

    def estimate(self, x, path, k, hz, live, fallback, changed):
        if self.revision is not None:
            path = self.revision
        # Detect survivors on the original signal before tilting or revising
        # the projection coordinates for a new onset.
        if self.birth is not None:
            self.mask = _survivors(x, path, k, hz.mean(), self.birth)
        live = live and not self.restart
        u, _ = _shelf(x, _POLE, _ZERO, x[0] / (1.0 - _ZERO))
        path, hz = self._projection_coordinates(x, u, path, hz, live, changed)
        old = self.state[:, : len(k)]
        if not live and self.returning < 1.0:
            fresh = fallback[0] / (np.exp(1j * (TAU / SR) * hz[0] * k) - _ZERO)
            old[:] = fresh + self.returning * (old - fresh)
        d, last = _shelf(fallback, _POLE, _ZERO, old[0])
        slow, fast = self._project_pressure(u, path, k, hz, live, d, changed)
        if self.end is None:
            old[:] = last
            self.current = fallback
            return fallback
        pair = np.stack([slow, fast], axis=1)
        pressure, old[:] = _shelf(pair, _ZERO, _POLE, old)
        self.state[:, len(k) :] = 0.0
        self.current = pressure[:, 1]
        return pressure[:, 0]

    def blend(self, slow, source, raw, hz, f, live):
        if not live:
            self.rising = _growth(raw)
            self.samples_since = self.cycles_since = self.mix = 0.0
        age = self.samples_since + np.arange(H)
        cycles = self.cycles_since + np.r_[0.0, np.cumsum(hz) / SR]
        evidence = np.full(H, self.rising)
        j = self.birth
        if j is not None:
            age[j:] = np.arange(H - j)
            cycles[j:] -= cycles[j]
            evidence[j:] = self.rising = 1.0
        self.samples_since = min(SR, age[-1] + 1)
        self.cycles_since = min(16.0, cycles[-1])
        window = ramp((6.0 - cycles[:-1]) / 2.0) * ramp((0.040 * SR - age) / (0.015 * SR))
        if window.any():
            window *= _fit(slow, self.current, source, f)
        mix = self.mix + _ATTACK * (window * evidence - self.mix)
        self.mix = mix[-1]
        return slow + (self.current - slow) * mix[:, None]

    def _project_pressure(self, x, path, k, hz, live, fallback, changed):
        """Return slow and immediate shapes from the same phase visits."""
        if changed:
            self.hold = N // H
        if self.hold:
            self.hold -= 1
            self.end = None
            return fallback, fallback

        c, phase = project(x, path, k)
        c *= ramp((TOP - np.outer(hz[ANCHORS], k)) / (0.12 * TOP))
        w = np.exp((1j * TAU) * phase[-H:, None] * k)
        start = c[0] if self.end is None or not live else self.end[: len(k)]
        pairs = np.vstack([start, c])
        base = ((1.0 - U) * pairs[:-1, None] + U * pairs[1:, None]).reshape(H, len(k))
        advance = np.exp(1j * TAU * (phase[-1] + hz[-1] / SR) * k)
        self.end = np.zeros_like(self.last)
        self.end[: len(k)] = c[-1] * advance
        decay = np.exp(-1.0 / (0.0045 * SR))
        prev = self.last[: len(k)] if live else start
        slow = lfilter([1.0 - decay], [1.0, -decay], base, axis=0, zi=(prev * decay)[None])[0]
        target = combine(base, slow, hz.mean(), k, self.since)
        self.last.fill(0.0)
        self.last[: len(k)] = target[-1] * advance
        ready = ramp((phase[-H:] - phase[0] - 1.0) / 0.2)[:, None]
        value = fallback + ready * (w * target - fallback)
        return value, fallback + ready * (w * base - fallback)

    def _release_goal(self, x, path, uncolored, weight):
        current = groups(uncolored)
        if self.previous is None:
            self.groups = current
        else:
            self.groups = np.vstack([self.groups, current])[-N:]
        goal = np.ones(H)
        if weight and self.previous is not None and path[: -2 * H].sum() >= SR:
            goal += weight * release(
                x, path, self.groups, self.previous, uncolored, self.theta, self.loss_turns
            )
        return goal

    def support(self, x, path, uncolored, weight):
        goal = self._release_goal(x, path, uncolored, weight)
        self.previous = uncolored
        keep = lfilter([1.0 - _SLEW], [1.0, -_SLEW], goal, zi=[_SLEW * self.tail])[0]
        self.tail = keep[-1]
        return keep
