# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Note readback and a common displacement clock for every control source."""

import math

import numpy as np

from ._signal import SR, TAU, H


class Displacement:
    """Carry full cycles so dividing a lattice doesn't lose the phase branch."""

    # Every supported denominator divides 12. Bound the signed cycle count
    # without accumulating a large floating-point phase.
    modulus = 12**16

    def __init__(self):
        self.reset()

    def angle(self, hz, ratio):
        step = (TAU / SR) * hz * (ratio - 1.0)
        edges = self.theta + np.cumsum(step)
        angle = np.r_[self.theta, edges[:-1]]
        self.finish(edges[-1])
        return angle

    def reset(self):
        self.theta = 0.0
        self.turns = 0

    def finish(self, angle):
        count, self.theta = divmod(float(angle), TAU)
        half = self.modulus // 2
        self.turns = (self.turns + int(count) + half) % self.modulus - half

    def rebind(self, a, b):
        self.turns, part = divmod(self.turns * a, b)
        self.finish(self.theta * (a / b) + TAU * (part / b))


class NoteReader:
    """Use endpoint revision as uncertainty, not the speed of the singer's vibrato."""

    def __init__(self):
        self.last = self.position = None
        self.velocity = self.uncertain = 0.0

    def read(self, voiced, frequency, fit, gcd):
        if not voiced:
            self.__init__()
            return None
        now = frequency.mean() * gcd
        half = now
        revised = None
        if fit is not None:
            span = min(int(round(0.5 * SR / frequency.mean())), len(fit) - H)
            end = len(fit) - span
            half = fit[end - H : end].mean() * gcd
            if len(fit) >= 2 * H:
                revised = fit[-2 * H : -H].mean() * gcd
        x = 1200 * math.log2(now)
        y = 1200 * math.log2(half)
        if self.last is None or abs(self.last - x) > 150.0:
            self.position = x
            self.velocity = self.uncertain = 0.0
        else:
            error = abs(1200 * math.log2(revised) - self.last) if revised is not None else 0.0
            self.uncertain = max(0.8 * self.uncertain, error)
            q = np.clip((self.uncertain - 5.0) / 15.0, 0.0, 1.0)
            prediction = self.position + self.velocity
            mismatch = y - prediction
            conservative = prediction + 0.42 * mismatch
            self.position = (1.0 - q) * x + q * conservative
            self.velocity = 0.55 * self.velocity + 0.1 * mismatch
        self.last = x
        return 2.0 ** (self.position / 1200.0)
