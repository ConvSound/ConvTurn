# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Shared phase law and low-order modulation on the same observed phase grid."""

from functools import lru_cache

import numpy as np
from scipy.linalg import solve
from scipy.ndimage import map_coordinates

from ._closure import bridge
from ._period import ANCHORS, D
from ._signal import SR, TAU, H, ramp


def vote(x, prior, passes=2):
    """Return the corrected frequency law and robust inter-order spread in cents."""
    n = len(x)
    turns = prior.sum() / SR
    if turns < 3.7:
        return None
    k = np.arange(1, min(15, int(3100.0 / prior.mean())) + 1)
    u = np.linspace(-1.0, 1.0, n)
    freq = np.column_stack((np.ones(n), u, u * u - 1.0 / 3.0))
    moments = (np.cumsum(freq, axis=0) - freq) * (TAU / SR)
    law = prior.copy()
    for _ in range(passes):
        t = (np.cumsum(law) - law) / SR
        centers = np.linspace(1.0, t[-1] - 1.0, min(24, int(4.0 * t[-1])))
        phase = t[None, :] - centers[:, None]
        weights = (1.0 + np.cos(np.clip(phase, -1.0, 1.0) * np.pi)) * law
        weights /= weights.sum(axis=1, keepdims=True)
        # Demodulate in warped time; two turns of Hann reject other integers.
        v = (weights * x) @ np.exp(-1j * TAU * np.outer(t, k))
        level = abs(v)
        a = np.minimum(level[:-1], level[1:])
        keep = (a > 0.038 * level.max()) & (a > 0.25 * level.max(axis=0))
        good = keep.sum(axis=1) >= 4
        if good.sum() < 5:
            return None
        delta = np.angle(v[1:] * v[:-1].conj()) / k
        step = np.nanmedian(np.where(keep[good], delta[good], np.nan), axis=1)
        design = np.diff(weights @ moments, axis=0)[good]
        gram = design.T @ design
        gram += gram[0, 0] * np.diag([0.0001, 0.001, 0.003])
        change = freq @ np.linalg.solve(gram, design.T @ step)
        if np.max(abs(change) / law) > 0.065:
            return None
        law = law + change
        if np.max(abs(change)) < 1.0e-5:
            break
    if np.min(law) < 55.0 or np.max(law) > 540.0:
        return None
    scatter = np.where(keep[good], abs(delta[good] - step[:, None]), np.nan)
    scale = TAU * np.diff(centers)[good]
    spread = np.median(np.nanmedian(scatter, axis=1) / scale) * 1.4826 * 1200.0 / np.log(2.0)
    return law, float(spread)


def kernel(d):
    # Finite average exp(-i 2 pi d D); use the same quadrature at runtime.
    return np.sinc(d) / np.sinc(d / len(D)) * np.exp(-1j * np.pi * d * (1.0 - 1.0 / len(D)))


M = np.arange(-12, 13)
K = np.arange(1, 9)
CENTERS = np.arange(-16, 17)
MOD = np.linspace(-0.36, 0.36, 19)
BINS = K - CENTERS[0]
WIN = np.hanning(2 * len(D))


@lru_cache(maxsize=1)
def dictionary():
    # A complex tone at order nu produces these two turn differences.
    nu = (CENTERS[:, None] + MOD).reshape(-1, 1)
    shift = np.exp(-1j * TAU * nu)
    first = (shift - 1.0) * kernel(nu - M)
    model = np.column_stack((first, shift * first)).T
    captured = kernel(nu - K)
    return model, captured


def _distribution():
    # The sensor observes differences one cycle apart, not the sidebands
    # themselves. Preserve expected difference power, not raw coefficient power.
    energy = np.sin(np.pi * MOD) ** 2
    prior = (MOD**2 + 0.065**2) ** -1
    prior *= np.mean(energy) / (prior @ energy)
    prior.setflags(write=False)
    return prior


MODULATION_WEIGHTS = _distribution()


def read(x, phase):
    # One common set of observations for all queries in this completed block.
    end = phase[-1]
    pos = end - np.arange(3 * len(D)) / len(D)
    u = np.interp(pos, phase, np.arange(len(x)))
    turns = map_coordinates(x, [u], order=5, mode="mirror").reshape(3, -1)
    coef = np.fft.ifft(turns, axis=1)
    obs = np.diff(coef[:, M], axis=0).ravel()
    model, captured = dictionary()
    change = np.diff(turns, axis=0).ravel() * WIN
    energy = abs(np.fft.ifft(change)[2 * CENTERS]) ** 2
    power = 0.025 + energy / (energy.max() + 1.0e-16)
    variance = np.outer(power, MODULATION_WEIGHTS).ravel()
    cov = model.conj().T * variance[:, None]
    gram = model @ cov
    gram.flat[:: len(gram) + 1] += 0.015
    components = cov @ solve(gram, obs, assume_a="pos", check_finite=False)
    # Preserve measured central orders. Estimate only the off-center part;
    # replacing the entire Fourier integral would remove stationary carriers.
    carrier = coef[0, K] - components @ captured
    a = end - phase[ANCHORS - H]
    side = np.exp(-1j * TAU * np.outer(a, MOD)) @ components.reshape(len(CENTERS), -1)[BINS].T
    return 2.0 * np.exp(-1j * TAU * end * K) * (carrier + side), a


def project(x, path, k):
    """Restore observed low-order sidebands over a closed waveform estimate."""
    c, phase = bridge(x, path, k)
    span = phase[-1] - phase[0]
    if span <= 3.0:
        return c, phase
    y, a = read(x, phase)
    f = path[-H:].mean() * K
    available = ramp((span - 3.0) / 0.25) * ramp((2.7 - a) / 0.6)
    blend = available[:, None] * ramp((1180.0 - f) / 550.0)
    c[:, : len(K)] += blend * (y - c[:, : len(K)])
    return c, phase
