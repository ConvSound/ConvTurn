# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Source-side oscillator estimates and the fallback until a full turn is available."""

import numpy as np
from scipy.linalg import solve, solve_triangular
from scipy.signal import lfilter

from ._signal import SR, TAU, H, N, ramp

TOP = 18_000.0
ORDERS = np.arange(1, int(TOP / 55.0) + 5)


def _tracks_order(x, path, k):
    """Can one moving order account for the actual observed pressure?"""
    phase = (TAU * k / SR) * (np.cumsum(path) - path)
    basis = np.column_stack((np.cos(phase), np.sin(phase)))
    v = basis.T @ x
    return v @ np.linalg.solve(basis.T @ basis, v) > 0.995 * (x @ x + 1.0e-24)


def clean(x, hz, *, revision=None):
    """Isolate a coherent off-grid line through the same lag operator as the data.

    A single line is a deliberately restrictive nuisance model. Never remove the
    component from the dry waveform, only keep it out of the harmonic regression.
    """
    if len(x) < N:
        return x
    phase = np.r_[0.0, np.cumsum(hz[:-1]) / SR]
    t = np.arange(N)
    i = np.flatnonzero(phase >= 1.0)
    if len(i) < H:
        return x
    pos = np.interp(phase[i] - 1.0, phase, t)
    j = np.minimum(pos.astype(int), N - 2)
    beta = pos - j

    def diff(v):
        return v[i] - ((1.0 - beta) * v[j] + beta * v[j + 1])

    d = diff(x)
    power = d @ d
    if power < 1e-4 * (x @ x) + 1e-16:
        return x
    size = 4 * N
    mag = abs(np.fft.rfft(d * np.hanning(len(d)), size))
    idx = np.argmax(mag[1:]) + 1
    freq = idx * SR / size
    if freq < 65.0 or freq > 4000.0:
        return x
    if abs(freq / hz.mean() - round(freq / hz.mean())) < 0.12:
        return x
    t = (t - N // 2) * (TAU / SR)
    for step in range(4):
        tone = np.exp(1j * freq * t)
        b = diff(tone)
        mat = np.column_stack((b.real, -b.imag))
        amp = np.linalg.lstsq(mat, d, rcond=None)[0]
        e = d - mat @ amp
        if e @ e > (0.40 if step == 0 else 0.18) * power:
            return x
        a = complex(*amp)
        if step == 3:
            # A mixed-order history can label its own surviving tone as
            # off-grid. Only challenge an actual deletion, once, without
            # using any destination state or pitch instruction.
            if revision is not None:
                order = freq / hz[-H:].mean()
                k = round(order)
                if k > 0 and abs(order - k) < 0.12:
                    candidate = clean(x, revision)
                    if _tracks_order(candidate, revision, k):
                        return candidate
            return x - (a * tone).real
        slope = diff((a * 1j * t * tone).real)
        tweak = np.linalg.lstsq(np.column_stack((mat, slope)), e, rcond=None)[0][-1]
        freq += np.clip(tweak, -SR / size, SR / size)
    return x


def step_fit(e, waves):
    """Best single coefficient change at a sample in this completed hop.

    Suffix dot products evaluate every allowed change time in one scan.
    """

    def tail(v):
        return np.cumsum(v[::-1], axis=0)[::-1][: H - 47]

    a, b = waves.real, -waves.imag
    aa, ab, bb = tail(a * a), tail(a * b), tail(b * b)
    ax, bx = tail(a * e[:, None]), tail(b * e[:, None])
    det = aa * bb - ab * ab
    valid = det > 0.02 * (aa + bb) ** 2
    scale = 1.0 / np.maximum(det, 1.0e-6)
    re, im = (bb * ax - ab * bx) * scale, (aa * bx - ab * ax) * scale
    explained = np.where(valid, ax * re + bx * im, 0.0)
    j, k = np.unravel_index(explained.argmax(), explained.shape)
    if explained[j, k] < 0.92 * (e @ e):
        return None
    return j, k, complex(re[j, k], im[j, k])


def update(x, w, c, gain):
    """Equivalent to updating each a[k] += eps * gain[k] * conj(w[n,k])."""
    prior = (w @ c).real
    m = (w.real * gain) @ w.real.T + (w.imag * gain) @ w.imag.T
    eps = solve_triangular(m, x - prior, lower=True, unit_diagonal=True, check_finite=False)
    update = np.cumsum(eps[:, None] * w.conj(), axis=0) * gain
    return (c + update) * w, eps


class SourceBank:
    """Predict one block, assign its sample errors, keep state at the next boundary."""

    def __init__(self):
        self.a = np.zeros(len(ORDERS), complex)
        self.target = self.a.copy()
        self.freeze = np.zeros(len(ORDERS), int)
        self.trusted = 0.0
        self.last_event = None
        self.innovation = np.zeros(H)

    def reset(self):
        self.a.fill(0.0)
        self.target.fill(0.0)
        self.freeze.fill(0)
        self.trusted = 0.0

    def prime(self, history, usable, hz):
        # On acquisition fit only the already observed section of this voice.
        f = hz.mean()
        m = min(usable, max(H, round(1.6 * SR / f)))
        if m < H or m * f < SR:
            return
        k = ORDERS[: int(TOP / f)]
        delta = np.r_[np.full(m - H, hz[0]), hz]
        phase = np.r_[0.0, np.cumsum(delta[:-1])] * (TAU / SR)
        waves = np.exp(1j * np.outer(phase, k))
        design = np.column_stack((waves.real, -waves.imag))
        gram = design.T @ design
        gram.flat[:: len(gram) + 1] += 1e-7 * m
        coef = solve(gram, design.T @ history[-m:], assume_a="pos", check_finite=False)
        re, im = np.split(coef, 2)
        prior = waves[-H] * (re + 1j * im)
        self.a[: len(k)] = prior
        self.target[: len(k)] = prior

    def step(self, eps, mass, w, hz):
        # A single sudden coefficient change is plausible only after a clean turn.
        self.last_event = None
        turns = hz.mean() / SR
        if eps @ eps < 0.005 * mass and mass > 1.0e-10:
            self.trusted = min(3.0, self.trusted + H * turns)
            return None
        history = self.trusted
        self.trusted = 0.0
        if history < 1.0 or mass < 1.0e-10 or eps @ eps < 0.01 * mass + 1.0e-14:
            return None
        event = step_fit(eps, w[:, : int(4500.0 / hz.mean())])
        if event is not None:
            first, j, value = event
            if (H - first) * (j + 1) * turns >= 1.25:
                self.last_event = (int(first), int(j) + 1, float(abs(value)))
                return event
        return None

    def estimate(self, obs, hz):
        f = hz.mean()
        k = ORDERS[: int(TOP / f) + 3]
        n = len(k)
        cap = ramp((TOP - k * f) / (0.12 * TOP))
        gain = 0.95 * cap / cap.sum()
        phase = np.r_[0.0, np.cumsum(hz) * (TAU / SR)]
        w = np.exp(1j * np.outer(phase[:-1], k))
        c = self.a[:n] * cap
        inp = obs[-H:]
        prior = (w @ c).real
        event = self.step(inp - prior, inp @ inp + prior @ prior, w, hz)
        if event is not None:
            i, j, val = event
            inp = inp.copy()
            inp[i:] -= (val * w[i:, j]).real

        z, self.innovation = update(inp, w, c, gain)
        decay = np.exp(-1000.0 / (4.5 * SR))
        base = z * w.conj()
        slow = lfilter(
            [1.0 - decay], [1.0, -decay], base, axis=0, zi=(self.target[:n] * decay)[None, :]
        )[0]
        fallback = z + (slow * w - z) * ramp((k * f - 500.0) / 700.0)
        if event is not None:
            z[i:, j] += val * w[i:, j]
            fallback[i:, j] += val * w[i:, j]
        rotate = np.exp(1j * k * TAU * hz[-1] / SR)
        self.a.fill(0.0)
        self.target.fill(0.0)
        self.a[:n] = z[-1] * rotate
        self.target[:n] = fallback[-1] * rotate
        self.freeze = np.maximum(self.freeze - 1, 0)
        if self.last_event is not None:
            self.freeze[self.last_event[1] - 1] = N // H
        return k, z, fallback
