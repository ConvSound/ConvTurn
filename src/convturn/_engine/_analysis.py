# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Causal lattice search, waveform recurrence and source trajectory estimation."""

import numpy as np
from numpy.lib.stride_tricks import sliding_window_view
from scipy.signal import correlate, firwin

from ._signal import SR, TAU, H, N, interp


def span(raw):
    # Only reject long low-level runs (here ~1.3 ms). No full-file RMS.
    peak = np.max(abs(raw))
    if peak < 1.0e-10:
        return raw[:0]
    ends = np.flatnonzero(sliding_window_view(abs(raw), 64).max(axis=1) < 0.018 * peak)
    return raw[ends[-1] + 64 :] if len(ends) else raw


def candidates(x):
    """Peak lattice for spacing; a common submultiple is not necessarily a note."""
    if len(x) < 3 * H:
        return None
    size = 4 * N
    mag = abs(np.fft.rfft(x * np.hanning(len(x)), size))[: int(2200 * size / SR)]
    if mag.max() < 1e-5 * len(x):
        return None
    ix = (
        np.flatnonzero(
            (mag[1:-1] > mag[:-2]) & (mag[1:-1] >= mag[2:]) & (mag[1:-1] > 0.06 * mag.max())
        )
        + 1
    )
    ix = ix[ix * SR / size > 55.0]
    if len(ix) < 2:
        return None
    a, b, c = np.log(np.maximum([mag[ix - 1], mag[ix], mag[ix + 1]], 1e-15))
    freq = (ix + 0.5 * (c - a) / np.maximum(2 * b - a - c, 1e-9)) * SR / size
    power = mag[ix] ** 1.4
    hyp = freq[:, None] / np.arange(1, 10)
    hyp = hyp[(hyp >= 63.0) & (hyp <= 515.0)]
    if not len(hyp):
        return None
    k = np.maximum(np.rint(freq / hyp[:, None]), 1.0)
    distance = (freq - k * hyp[:, None]) / np.maximum(0.10 * hyp[:, None], 0.02 * freq)
    fit = np.exp(-0.5 * distance**2)
    score = (fit / (1.0 + 0.05 * k)) @ power
    j = score.argmax()
    near = (abs(distance[j]) < 1.8) & (k[j] <= 12)
    ids = k[j, near].astype(int)
    if len(np.unique(ids)) < 2 or score[j] < 0.38 * power.sum():
        return None
    h = np.average(freq[near] / ids, weights=fit[j, near] * power[near])
    return h, score[j] / power.sum(), np.gcd.reduce(ids)


def trajectory(x, seed, *, full=False):
    """Fit a quadratic in sample time by minimizing one-cycle waveform error.

    If p is one turn before n, integral_p^n f = SR in sample coordinates.
    dp/dc = integral_p^n basis / f(p). The corresponding amplitude Jacobian
    uses the local slope of the earlier cycle, not the raw spectral peak.
    """
    size = len(x) if full else H
    half = 96
    kernel = firwin(2 * half + 1, min(6.0 * seed, 1550.0), fs=SR)
    low = np.convolve(x, kernel, mode="valid")
    dx = np.gradient(low)
    u = (np.arange(len(x)) - (len(x) - 1) / 2) * (2.0 / N)
    basis = np.column_stack([np.ones(len(x)), u, u * u])
    integral = np.cumsum(basis, axis=0)[half:-half]
    at = np.arange(len(low), dtype=float)
    c = np.array([seed, 0.0, 0.0])
    for _ in range(6):
        phase = integral @ c
        i = np.flatnonzero(phase - phase[0] >= SR)
        if len(i) < max(128, 0.55 * SR / seed):
            return np.full(size, seed), 0.0
        p = np.interp(phase[i] - SR, phase, at)
        j = np.minimum(p.astype(int), len(low) - 2)
        a = p - j
        past = low[j] + a * (low[j + 1] - low[j])
        e = low[i] - past
        delta = integral[i] - integral[j] - a[:, None] * (integral[j + 1] - integral[j])
        jac = delta * ((dx[j] + a * (dx[j + 1] - dx[j])) / (phase[j + 1] - phase[j]))[:, None]
        energy = low[i] @ low[i] + past @ past
        quality = 1.0 - (e @ e) / max(energy, 1e-14)
        normal = jac.T @ jac
        # Favor the constant model when the observed span is shorter than two cycles.
        prior = np.array([1e-6, 0.002, 0.008]) * normal[0, 0]
        prior[1:] *= max(1.0, (2 * SR / seed / len(low)) ** 4)
        move = np.linalg.solve(
            normal + np.diag(prior + 1e-14), jac.T @ e - prior * (c - [seed, 0.0, 0.0])
        )
        c += np.clip(move, -0.07 * seed, 0.07 * seed)
        if np.max(abs(move)) < 1e-6:
            break
        if np.max(abs((basis @ c) / seed - 1.0)) > 0.22:
            return np.full(size, seed), 0.0
    return np.clip(basis[-size:] @ c, 55.0, 540.0), quality


def quick(x):
    """Only propose after observing a turn plus at least 1/3 turn of overlap."""
    n = len(x)
    if n < 160 or x @ x < 1e-9:
        return None
    a, b = round(SR / 785.0), min(int(SR / 63.0), int(n * 0.75), n - 64)
    if b <= a:
        return None
    x = x - x.mean()
    c = correlate(x, x, mode="full", method="fft")[n - 1 : n + b + 1]
    j = np.arange(len(c))
    energy = np.r_[0.0, np.cumsum(x * x)]
    mass = energy[n - j] + energy[n] - energy[j]
    similarity = 2 * c / np.maximum(mass, 1e-12)
    peaks = (
        np.flatnonzero((similarity[1:-1] >= similarity[:-2]) & (similarity[1:-1] > similarity[2:]))
        + 1
    )
    peaks = peaks[peaks >= a]
    if not len(peaks):
        return None
    best = np.max(similarity[peaks])
    if best < 0.84:
        return None
    lag = float(peaks[similarity[peaks] >= max(0.84, best - 0.045)][0])
    u = np.arange(int(lag) + 3, n)
    for _ in range(3):
        # Local fractional refinement in the actual samples, not a parabola
        # through the entire, strongly frequency-dependent lag response.
        p = u - lag
        dx = interp(x, p + 0.5) - interp(x, p - 0.5)
        e = x[u] - interp(x, p)
        lag -= np.clip(e @ dx / max(dx @ dx, 1.0e-12), -0.7, 0.7)
    ref = interp(x, u - lag)
    e = x[u] - ref
    q = 1.0 - e @ e / max(x[u] @ x[u] + ref @ ref, 1e-12)
    if q < 0.84:
        return None
    return np.full(H, SR / lag), float(q), 1


def confirm(x, hz):
    phase = np.r_[0.0, np.cumsum(hz[:-1]) / SR]
    n = np.flatnonzero(phase >= 1.0)
    if len(n) < 64:
        return 0.0
    t = np.interp(phase[n] - 1.0, phase, np.arange(len(x)))
    previous = interp(x, t)
    y = x[n]
    return 2.0 * (previous @ y) / max(y @ y + previous @ previous, 1e-14)


def lone(x):
    """Accept a lone resolved carrier, not a single peak as proof of periodicity."""
    if len(x) < 192 or np.max(abs(x)) < 1.0e-6:
        return None
    nfft = N * 4
    spec = abs(np.fft.rfft(x * np.hanning(len(x)), nfft))
    j = int(spec.argmax())
    f = j * SR / nfft
    if f < 60 or f > 1005 or len(x) * f / SR < 1.3:
        return None
    t = (np.arange(len(x)) - 0.5 * len(x)) * (TAU / SR)
    power = x @ x
    for _ in range(3):
        w = np.exp(1j * f * t)
        m = np.column_stack((w.real, -w.imag))
        c = np.linalg.lstsq(m, x, rcond=None)[0]
        delta = x - m @ c
        q = 1.0 - delta @ delta / power
        if q < 0.80:
            return None
        slope = (1j * t * w * complex(*c)).real
        f += np.linalg.lstsq(np.column_stack((m, slope)), delta, rcond=None)[0][-1]
    if 63.0 <= f <= 1000.0 and q >= 0.955:
        return np.full(H, f), q, 1
    return None


def aliases(old, new):
    """Only transfer exact integer order correspondences under a grid change."""
    ratio = new / old
    if abs(ratio - 1.0) < 0.15:
        return None
    pairs = ((1, 2), (2, 1), (1, 3), (3, 1), (1, 4), (4, 1), (2, 3), (3, 2))
    a, b = min(pairs, key=lambda ab: abs(ab[0] / ab[1] / ratio - 1.0))
    if abs((a / b) / ratio - 1.0) > 0.04:
        return None
    return a, b


def detect(x, live):
    """Return (current grid, quality, order gcd) or None, the full fit and repeat score."""
    if len(x) < 1280:
        early = quick(x)
        if early is not None:
            hz, repeat, _ = early
            turns = len(x) * hz[0] / SR
            if repeat >= (0.98 if turns < 2.0 else 0.93):
                if not has_low_support(x):
                    return None, None, repeat
                return early, None, repeat

    proposal = candidates(x)
    repeat = 0.0
    if proposal is not None:
        seed, quality, gcd = proposal
        full, periodic = trajectory(x, seed, full=True)
        if periodic >= 0.3:
            repeat = confirm(x, full)
            if repeat >= (0.32 if live else 0.55):
                if len(x) < 1280 and not has_low_support(x):
                    return None, full, repeat
                return (full[-H:], min(quality, periodic), gcd), full, repeat

    obs = lone(x)
    return obs, None, obs[1] if obs is not None else repeat


def has_low_support(x):
    # Isolated high tones can repeat at a submultiple without a low partial.
    mag = abs(np.fft.rfft(x * np.hanning(len(x))))
    return np.max(mag[: max(1, int(2200 * len(x) / SR))]) >= 0.04 * mag.max()


def finer_grid(old, law):
    """Look for an integer relation on overlapping source samples."""
    if law is None or len(law) < 4 * H or len(old) < 3 * H:
        return None
    first = law[-H]
    if first < 1.15 * old[-1]:
        return None
    n = min(len(old), len(law) - H)
    scale = np.median(law[-n - H : -H] / old[-n:])
    pair = aliases(1.0, scale)
    if pair is None or pair[1] != 1:
        return None
    multiple = pair[0]
    if abs(first / old[-1] / multiple - 1.0) >= 0.15:
        return None
    if law[-H:].min() < 55.0 * multiple:
        return None
    return multiple


def prefer_fine(x, law, multiple):
    """Compare this block with its preceding visits under both hypotheses."""
    t = np.r_[0.0, np.cumsum(law[:-1]) / SR]
    if t[-H] < multiple:
        return False
    positions = t[-H:] - np.array([[1.0], [float(multiple)]])
    past = interp(x, np.interp(positions, t, np.arange(len(t))))
    now = x[-H:]
    coarse, fine = 2.0 * (past @ now) / (np.sum(past**2, axis=1) + now @ now + 1.0e-16)
    return coarse < 0.70 and fine > 0.55 and fine > coarse + 0.15
