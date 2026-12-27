# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Shared phase law and low-order modulation on the same observed phase grid."""

from functools import lru_cache

import numpy as np
from scipy.linalg.lapack import dposv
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


# Differences between three consecutive turns give two sets of observations.
# Conjugate harmonics share a prior. In a centered phase basis the sum and
# difference split into even/odd subspaces with no cross-covariance.
_MID = len(CENTERS) // 2
_HALF = len(CENTERS) * len(MOD) // 2


@lru_cache(maxsize=1)
def _folded_tables():
    """Precompute the two real normal matrices per modulation center."""
    model, _ = dictionary()
    eye = np.eye(len(M))
    rotation = np.diag(np.exp(-1j * np.pi * (1.0 - 1.0 / len(D)) * M))
    pair = np.block([[rotation, rotation], [-1j * rotation, 1j * rotation]]) / np.sqrt(2.0)
    positive = eye[M > 0]
    negative = positive[:, ::-1]
    even = np.vstack([eye[M == 0], (positive + negative) / np.sqrt(2.0)])
    odd = (positive - negative) / np.sqrt(2.0)
    a, b = np.zeros_like(even), np.zeros_like(odd)
    basis = np.block([[even, a], [b, odd], [odd, b], [a, even]]) @ pair

    # Strip the common phase of each positive-frequency column. The zero
    # column vanishes in cycle differences, and negative partners are conjugate.
    nu = (CENTERS[:, None] + MOD).ravel()[_HALF + 1 :]
    phase = 1j * np.exp(1j * np.pi * (3.0 - 1.0 / len(D)) * nu)
    real_model = (basis @ model[:, _HALF + 1 :]) * phase
    if np.max(abs(real_model.imag)) > 1e-12 or not np.allclose(
        MODULATION_WEIGHTS, MODULATION_WEIGHTS[::-1], atol=1e-15, rtol=0.0
    ):
        raise ValueError("modulation dictionary does not support real folding")
    rows = real_model.real.reshape(2, len(M), -1)
    prior = np.tile(MODULATION_WEIGHTS, len(CENTERS))[_HALF + 1 :]
    bins = np.repeat(CENTERS, len(MOD))[_HALF + 1 :]
    lower = np.tril_indices(len(M))
    template = []
    for center in range(_MID + 1):
        group = bins == center
        part = rows[:, :, group]
        gram = (part * (2.0 * prior[group])) @ part.swapaxes(1, 2)
        template.append(gram[:, lower[0], lower[1]].ravel())
    cov = np.ascontiguousarray(rows.swapaxes(1, 2) * prior[:, None])
    return basis, np.array(template), lower, cov, phase


def _recover(obs, power):
    """Recover all sidebands from a real signal and its symmetric power."""
    basis, table, lower, cov, phase = _folded_tables()
    projected = basis @ obs
    paired = 0.5 * (power[_MID:] + power[_MID::-1])
    n = len(M)
    gram = np.empty((2, n, n))
    gram[:, lower[0], lower[1]] = (paired @ table).reshape(2, -1)
    diag = np.arange(n)
    gram[:, diag, diag] += 0.015

    def solve(g, y):
        # Only the lower triangle is initialized. Its transpose is Fortran
        # contiguous and can be factored in place using the upper triangle.
        _, x, info = dposv(g.T, y, lower=0, overwrite_a=True)
        if info:
            raise np.linalg.LinAlgError(f"modulation solve failed (info={info})")
        return x

    a = cov[0] @ solve(gram[0], projected[:n].real)
    b = cov[1] @ solve(gram[1], projected[n:].imag)
    positive = (a + 1j * b) * phase * np.repeat(paired, len(MOD))[-_HALF:]
    return np.concatenate((positive[::-1].conj(), [0j], positive))


def read(x, phase):
    # One common set of observations for all queries in this completed block.
    end = phase[-1]
    pos = end - np.arange(3 * len(D)) / len(D)
    u = np.interp(pos, phase, np.arange(len(x)))
    turns = map_coordinates(x, [u], order=5, mode="mirror").reshape(3, -1)
    coef = np.fft.ifft(turns, axis=1)
    obs = np.diff(coef[:, M], axis=0).ravel()
    _, captured = dictionary()
    change = np.diff(turns, axis=0).ravel() * WIN
    energy = abs(np.fft.ifft(change)[2 * CENTERS]) ** 2
    power = 0.025 + energy / (energy.max() + 1.0e-16)
    components = _recover(obs, power)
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
