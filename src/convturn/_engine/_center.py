# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Optional note-center correction from the stream's existing note observations."""

import math
from functools import lru_cache

import numpy as np

from ._signal import SR, TAU, H

TICK = H / SR
WINDOW = round(0.36 / TICK)
SHORT = round(0.235 / TICK)
HOLD = round(0.10 / TICK)


@lru_cache(maxsize=WINDOW)
def _bases(n):
    # Do not explain less than roughly one cycle by a sinusoid and a tilt.
    hz = np.arange(3.5, 9.26, 0.25)
    hz = hz[hz * (n - 1) * TICK >= 0.94]
    u = np.linspace(-0.5, 0.5, n)
    phase = TAU * hz[:, None] * ((n - 1) * TICK * u)
    a = np.stack(
        [np.ones_like(phase), np.cos(phase), np.sin(phase), np.broadcast_to(u, phase.shape)],
        axis=-1,
    )
    return a, np.linalg.pinv(a)


def _cycle(x):
    """Return a supported vibrato's center, amplitude and fit error in cents."""
    if len(x) < 23 or np.ptp(x) > 240.0:
        return None
    z = x - x.mean()
    power = z @ z / len(x)
    if power < 7.0**2:
        return None
    a, inverse = _bases(len(x))
    coeff = inverse @ z
    mse = np.mean((np.einsum("fij,fj->fi", a, coeff) - z) ** 2, axis=1)
    j = np.argmin(mse)
    amp = np.linalg.norm(coeff[j, 1:3])
    if not 8.0 < amp < 106.0 or mse[j] > 0.18 * power or abs(coeff[j, 3]) > max(0.48 * amp, 13.0):
        return None
    return float(x.mean() + coeff[j, 0]), amp, np.sqrt(mse[j])


def _landed(x):
    """A brief flat crest within a known cycle is not a new note."""
    if np.std(x[-10:]) > 4.0 or np.ptp(x[-10:]) > 14.0:
        return False
    model = _cycle(x[:-10])
    if model is not None:
        center, amp, noise = model
        if abs(x[-10:].mean() - center) > 1.2 * amp + max(8.0, 3.0 * noise):
            return True
    if np.std(x[-16:]) > 4.0 or np.ptp(x[-16:]) > 15.0:
        return False
    return _cycle(x) is None or np.std(x[-16:]) < 3.0 or np.std(x[-21:]) < 4.0


class _CenterCorrection:
    def __init__(self, inner):
        self.inner = inner
        self.strength = inner.strength
        self.reset()

    def reset(self):
        self.inner.update(None)
        self.target = self.anchor = None
        self.cents = self.limit = 0.0
        self.history = []
        self.age = self.ttl = 0
        self.state = "empty"

    def _observe(self, x):
        if len(x) == 1:
            return "first", x[0], 0.18
        if len(x) >= 4 and abs(x[-3] - x[-4]) > 29.0 and np.ptp(x[-3:]) < 14.0:
            self.history = self.history[-3:]
            self.anchor = None
            return "jump", float(x[-3:].mean()), 1.0
        if len(x) >= 16 and np.ptp(x) > 35.0 and _landed(x):
            self.history = self.history[-10:]
            self.anchor = None
            return "landing", float(x[-10:].mean()), 1.0

        model = _cycle(x)
        if model is None and len(x) > SHORT:
            model = _cycle(x[-SHORT:])
        if model is not None:
            self.anchor, amp, _ = model
            self.limit = 1.2 * amp + 10.0
            self.ttl = HOLD
            return "cycle", self.anchor, 1.0
        if self.anchor is not None:
            if self.ttl and abs(x[-1] - self.anchor) < self.limit:
                self.ttl -= 1
                return "coast", None, 0.0
            self.anchor = None

        tail = x[-6:]
        if np.ptp(tail) < 19.0:
            trust = min(1.0, len(tail) / 4.0) / (1.0 + (np.ptp(tail) / 10.0) ** 4)
            if len(x) > 6 and abs(tail.mean() - x[-7]) < 24.0:
                trust /= 1.0 + (np.std(x[-15:]) / 12.0) ** 2
            return "steady", float(tail.mean()), trust
        if len(x) >= 12:
            group = x[-26:]
            if np.ptp(group) < 87.0 and abs(group[:4].mean() - group[-4:].mean()) < 31.0:
                return "group", float(group.mean()), 0.27
        return "moving", None, 0.0

    def update(self, hz):
        if hz is None:
            self.reset()
            return 0.0
        self.history.append(1200.0 * math.log2(hz / 440.0))
        self.history = self.history[-WINDOW:]
        self.state, center, trust = self._observe(np.asarray(self.history))
        if center is not None:
            self.age = 0
            value = self.inner.update(440.0 * math.exp2(center / 1200.0))
            self.target = self.inner.target
            self.cents += trust * (value - self.cents)
        else:
            # Target is the last accepted note, not a fresh observation.
            self.age = min(self.age + 1, HOLD + 1)
            if self.age > HOLD:
                self.cents *= 1.0 - min(0.055, self.inner.alpha)
        self.inner.cents = self.cents
        return self.cents


class GlideCorrection(_CenterCorrection):
    """Limit a reversal across one key; keep the original selector's own request."""

    def reset(self):
        super().reset()
        self.request = 0.0
        self.handoff = 0

    def update(self, hz):
        # Never feed the limited value back to the note selector or cycle fit.
        old, last = self.cents, self.target
        self.cents = self.request
        self.request = d = super().update(hz)
        if self.target is None:
            return d
        if self.state == "jump" or last != self.target:
            crossing = (
                last is not None
                and abs(last - self.target) == 1
                and self.state != "jump"
                and old * (self.target - last) < 0.0
            )
            self.handoff = HOLD if crossing else 0
        if self.handoff:
            # Four cents per tick at 14 ms. Allow faster settings to move faster.
            limit = self.strength * max(4.0, self.inner.alpha * 12.6)
            diff = d - old
            if abs(diff) > limit:
                self.cents = old + math.copysign(limit, diff)
            self.handoff = max(int(self.cents != d), self.handoff - 1)
        return self.cents
