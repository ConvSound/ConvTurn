# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Target-only vocal envelope transfer, evaluated from the unshifted group."""

import numpy as np

from ._signal import SR, ramp

LIMIT = 6 * np.log(10.0) / 20.0


def band(k, f):
    return ramp((k * f - 700.0) / 300.0) * ramp((2950.0 - k * f) / 180.0)


def prior(p, r, k, f):
    """Local log-envelope interpolation, linear beyond one order."""
    v = np.log(k * np.sqrt(np.maximum(p, 1.0e-20)))
    x = k * r[:, None]
    d = np.clip(x, 1, k[-1]) - k
    a, b = np.roll(v, 1) - v, np.roll(v, -1) - v
    delta = 0.5 * d * (b - a + d * (b + a))
    linear = np.interp(x, k, v) - v
    interior = (k > 1) & (k < k[-1])
    change = np.where(interior & (abs(d) < 1.0), delta, linear)
    return np.log(np.exp(band(k, f) * np.clip(change, -LIMIT, LIMIT)))


def match(power, k, ratio, width, prior, count=4):
    # Inner product of two translated Gaussians, common scaling cancels.
    def overlap(x):
        return np.exp(-np.square(x / (2.0 * width)))

    x = ratio[:, None] * k
    cross = overlap(x[:, :, None] - k)
    gram = overlap(x[:, :, None] - x[:, None, :])
    rhs = cross @ power
    q = power * np.exp(2.0 * prior)
    for _ in range(count):
        ref = (gram @ q[..., None])[..., 0]
        q = q * ((rhs + 1.0e-18) / (ref + 1.0e-18))
    return 0.5 * np.log((q + 1.0e-18) / (power + 1.0e-18))


def gains(dest, orders, hz, ratio, frozen, usable):
    f = hz.mean()
    k = orders[orders * f < 4200.0]
    p = np.mean(abs(dest[:, : len(k)]) ** 2, axis=0)
    r = ratio[:1] if np.all(ratio == ratio[0]) else ratio
    gain = match(p, k, r, 0.60, prior(p, r, k, f))
    g = band(k, f) * np.clip(gain, -LIMIT, LIMIT)
    adjacent = np.maximum(np.roll(p, 1), np.roll(p, -1))
    g *= ramp((adjacent / np.maximum(p, 1.0e-16) - 0.002) / 0.025)
    g[:, frozen[: len(k)] > 0] = 0.0
    return 1.0 + ramp((usable * f / SR - 2.75) / 1.25) * np.expm1(g)
