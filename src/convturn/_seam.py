# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Keep phase and level continuous across Auto's dry and corrected frames."""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass

import numpy as np

from ._boundary import _align, _regions, _rotation
from ._spacing import corr, high, maxima, ramp, spacing
from ._transport import HOP, N, advance, live_bias, radial

_OVERLAP = N // HOP
_FADE = 0.5 - 0.5 * np.cos(np.pi * np.clip(np.arange(N - HOP) / HOP - 0.5, 0.0, 1.0))


def _shift(buffer):
    buffer[..., :-HOP] = buffer[..., HOP:]
    buffer[..., -HOP:] = 0.0


def _successors(nodes, live, previous):
    """Allow a unique replacement of a lost partial if its root survived."""
    for track, (root, order, peak) in previous.items():
        if track in nodes or root not in live:
            continue
        hz = nodes[root].f_src_hz
        if not hz:
            continue
        near = [key for key, c in nodes.items() if abs(c.f_src_hz / hz - order) < 0.15]
        if len(near) == 1 and abs(nodes[near[0]].peak_bin - peak) <= 1:
            yield near[0]


def _transfer(f, hz, angle):
    """Interpolate the phase shifts of the two adjacent harmonic orders."""
    x = f / hz
    first = np.floor(x)
    shift = np.zeros(len(f), complex)
    for k in (first, first + 1.0):
        weight = ramp((0.72 - abs(x - k)) / 0.44) * (k >= 1.0)
        phase = np.angle(np.exp(1j * k * angle))
        shift += weight * np.expm1(1j * phase)
    return shift


def _cells(f, hz):
    x = f / hz
    k = np.floor(x).astype(int)
    return k, ramp((0.72 - (x - k)) / 0.44)


def _power_by_order(power, f, hz):
    k, w = _cells(f, hz)
    return np.bincount(k, power * w, minlength=k.max() + 2) + np.bincount(
        k + 1, power * (1.0 - w)
    )


def _ownership(f, hz, old_hz, old, now):
    """Avoid pulling newly appearing harmonics into an outgoing group."""
    a = _power_by_order(old, f, old_hz)
    b = _power_by_order(now, f, hz)
    n = min(len(a), len(b))
    support = np.ones(len(b) + 1)
    support[:n] = np.minimum(1.0, 2.0 * np.sqrt(a[:n] / np.maximum(b[:n], 1e-24)))

    # A ridge already visible in the earlier frame may grow freely.
    peaks = np.flatnonzero((old[1:-1] > old[:-2]) & (old[1:-1] >= old[2:])) + 1
    order = f[peaks] / old_hz
    nearest = np.rint(order).astype(int)
    live = (nearest >= 1) & (nearest < len(support)) & (abs(order - nearest) <= 0.28)
    support[nearest[live]] = 1.0
    k, w = _cells(f, hz)
    return w * support[k] + (1.0 - w) * support[k + 1]


@dataclass
class _Hold:
    clock: tuple
    bias: dict
    weight: float
    age: int
    individual: bool = False


def _strong_peaks(z, f):
    a = abs(z)
    bins, hz = maxima(a, f, 50.0, 2600.0)
    keep = a[bins] >= 0.016 * np.max(a[(f > 50.0) & (f < 2600.0)])
    return bins[keep], hz[keep]


def _release(age):
    return float(ramp((2 * _OVERLAP - 1 - age) / _OVERLAP))


def _follow(old, z, f, grid, sr):
    """Follow a coherent group first, then retire individual ridges at fixed pitch."""
    if old is None or not grid or not _release(old.age + 1):
        return None
    age = old.age + 1
    scale = _release(age) / _release(old.age)
    prior = old.clock[1]
    pick = high(z, f, grid) if not old.individual else None
    if pick and pick[1] > 0.0 and abs(pick[0] / prior - 1.0) <= 0.08:
        hz, quality = pick
        rho = corr(abs(z), f, hz, (f >= 1200.0) & (f <= 2450.0))
        weight = min(old.weight, quality, float(ramp((rho - 0.38) / 0.4)))
        bias = live_bias(z, f, hz, old.bias)
        if weight > 0.0 and bias:
            clock = (advance(old.clock, hz, 1.0, sr), hz, 1.0)
            return _Hold(clock, bias, weight * scale, age)

    _, peaks = _strong_peaks(z, f)
    order = np.rint(peaks / prior).astype(int)
    near = abs(peaks - order * prior) < min(0.28 * prior, 2.0 * f[1])
    bias = {i: old.bias[i] for i in order[near] if i in old.bias}
    if not bias:
        return None
    clock = (advance(old.clock, prior, 1.0, sr), prior, 1.0)
    return _Hold(clock, bias, old.weight * scale, age, individual=True)


def _rotate_ridges(chosen, z, f, held):
    """Use one phase rotation per lobe, preserving relative phase within it."""
    d = np.fft.rfft(chosen)
    theta, hz, _ = held.clock
    k = np.array(list(held.bias))
    delta = np.array(list(held.bias.values())) * np.exp(1j * k * theta)
    distance = abs(f[None, :] - k[:, None] * hz)
    mask = ramp(2.0 - distance / f[1])
    amount = held.weight * ramp((f - 800.0) / 200.0) * ramp((2600.0 - f) / 400.0)
    cross = mask @ (z * d.conj())
    target = np.where(abs(cross) > 1e-13, cross * delta, 1.0 + 0j)
    direction = 1.0 + amount * ((target / abs(target) - 1.0) @ mask)
    direction /= np.maximum(abs(direction), 0.5)
    return chosen + np.fft.irfft(d * (direction - 1.0), n=N)


def _held_bins(z, f, held):
    hz = held.clock[1]
    bins, peaks = _strong_peaks(z, f)
    limit = min(0.28 * hz, 2 * f[1]) if held.individual else 0.28 * hz
    out = []
    for k in held.bias:
        near = bins[abs(peaks - k * hz) < limit]
        if len(near):
            out.append(int(near[np.argmax(abs(z[near]))]))
    return tuple(out)


def _observed(z, f, bins):
    """Only unambiguous continuations can claim a returning wet lobe."""
    _, hz = _strong_peaks(z, f)
    distance = abs(hz[:, None] / f[1] - np.array(bins)[None, :])
    valid = distance.min(axis=1) <= 2.0
    owner = distance.argmin(axis=1)[valid]
    return hz[valid][np.bincount(owner)[owner] == 1]


def _align_return(left, right, win, f, targets):
    """Turn the returning frame only where it cancels the queued numerator."""
    basis = np.exp(-2j * np.pi * np.outer(targets / f[1], np.arange(N) / N))
    a, b = (basis @ (win * np.stack([left, right * win])).T).T
    cross = a * b.conj()
    energy = abs(a) ** 2 + abs(b) ** 2
    strength = 2.0 * np.maximum(-cross.real, 0.0) / np.maximum(energy, 1e-18)
    shift = strength * (cross / np.maximum(abs(cross), 1e-18) - 1.0)
    if not shift.any():
        return 0.0
    cells = ramp(2.0 - abs(f[None, :] - targets[:, None]) / f[1])
    cells /= np.maximum(1.0, cells.sum(0))
    return np.fft.irfft(np.fft.rfft(right) * (shift @ cells), n=N)


def _patch(previous, aligned, bands, wet, raw, stft, *, incremental=False):
    """Calculate the return correction in the last dry frame's coordinates."""
    w = stft.synthesis_window
    right = np.zeros((3, N))
    right[0, HOP:] = (wet * w)[:-HOP]
    right[1, HOP:] = (raw * w)[:-HOP]
    right[2, HOP:] = stft.ola_norm_window[:-HOP]
    if incremental:
        # The held ridges already include a rotation. Compute only the change.
        taper = right[2] * stft.ola_norm_window
        a, b, ref = np.fft.rfft(taper * np.stack((right[0], aligned * w, right[1] + previous * w)))
        z = np.fft.rfft(aligned)
        inc = np.zeros_like(z)
        for band in bands:
            angle = _rotation(a[band], b[band], ref[band])
            inc[band] = z[band] * np.expm1(1j * angle)
        delta = np.fft.irfft(inc, n=N)
    else:
        delta = _align(aligned, previous, bands, right, stft) - aligned
    return delta[HOP:] * w[HOP:] * _FADE


class Seam:
    """Follow surviving partials across a dry gap without delaying output."""

    def __init__(self):
        self.wola = None
        self._pending = np.zeros((3, N))
        self._live = set()
        self._links = {}
        self._gap = 0
        self._past = deque(maxlen=N // (2 * HOP))
        self._reference = None
        self._held = None
        self._bins = ()
        self._last = None

    def _carry_low(self, proc, raw, chosen, dry, sr):
        low = proc.low
        old, low.coast = low.coast, None
        if not dry:
            self._reference = None
            if low.previous is not None:
                low.coast = (low.previous, low.weight, 0)
            return chosen
        if old is None or old[2] + 1 >= _OVERLAP or not proc.full_window:
            return chosen
        previous, weight, age = old
        f = low.f
        live = spacing(proc.layer.current_spectrum, f, previous[1], require_first=True)
        if not live or live[1] <= 0.0 or abs(live[0] / previous[1] - 1.0) > 0.08:
            return chosen
        hz, quality = live
        weight = min(quality, weight)
        angle = advance(previous, hz, 1.0, sr)
        low.coast = ((angle, hz, 1.0), weight, age + 1)
        if age == 0:
            self._reference = self._past[0] if len(self._past) == self._past.maxlen else None

        # The earlier half-window supplies evidence for extending the passband.
        z, d = np.fft.rfft([raw, chosen])
        target = z * (1.0 + _transfer(f, hz, angle))
        mix = weight * ramp((f / hz - 1.2) / 0.6)
        if self._reference is None:
            mix *= ramp((1200.0 - f) / 300.0)
        else:
            power, prior = self._reference
            n = len(power)
            mix *= ramp((2600.0 - f) / 400.0)
            mix[:n] *= _ownership(f[:n], hz, prior or hz, power, abs(z[:n]) ** 2)
        return np.fft.irfft(radial(d, target, mix), n=N)

    def _carry_high(self, proc, chosen, dry, sr):
        old, self._held = self._held, None
        if not proc.full_window or proc.low.weight > 0.0 or proc.low.coast is not None:
            return chosen
        group = proc.high
        z, f = proc.layer.current_spectrum, group.f
        if not dry:
            if group.previous is not None:
                bias = live_bias(z, f, group.previous[1], group.bias)
                if bias:
                    self._held = _Hold(group.previous, bias, group.weight, 0)
            return chosen

        held = _follow(old, z, f, proc.observation[0], sr)
        if held is None:
            return chosen
        self._held = held
        if not held.individual:
            group.previous = held.clock
            group.bias = held.bias.copy()
            group.after_dry = True
        return _rotate_ridges(chosen, z, f, held)

    def _rejoin(self, proc, raw, chosen, stft):
        patch = None
        if self._last is not None:
            previous, aligned, bands, held, subset = self._last
            patch = _patch(previous, aligned, bands, chosen, raw, stft)
            if proc.full_window and subset:
                # Replace just the part of the patch due to held ridges.
                old = _patch(previous, aligned, subset, chosen, raw, stft)
                new = _patch(previous, held, subset, chosen + proc.extra, raw, stft,
                             incremental=True)
                patch = patch - old + new

        if self._bins and proc.full_window and proc.high.weight <= 0.0:
            f = proc.high.f
            hz = _observed(proc.layer.current_spectrum, f, self._bins)
            if len(hz):
                left = self.wola.base.astype(float) + self.wola.change
                if patch is not None:
                    left[:len(patch)] += patch
                proc.extra = proc.extra + _align_return(
                    left, chosen + proc.extra, stft.synthesis_window, f, hz * proc.pitch_ratio
                )
        self._last = None
        self._bins = ()
        return patch

    def select(self, proc, frame, ctx, wet, dry):
        """Return a mono frame and a windowed patch for the uncommitted overlap."""
        stft = ctx.stft
        raw = frame[:, 0]
        nodes = {c.track_id: c for c in proc.observations if c.track_id is not None}
        if dry:
            self._gap += 1
            self._live.intersection_update(nodes)
            if self._gap >= _OVERLAP:
                self._live.clear()
            live = self._live.union(_successors(nodes, self._live, self._links))
            self._links = {}
            bands = _regions(nodes, live, ctx) if live else []
            aligned = _align(raw, raw, bands, self._pending, stft) if bands else raw
        else:
            self._gap = 0
            self._live = set(nodes)
            self._links = {
                c.track_id: (link.root, link.order, c.peak_bin)
                for c in proc.observations if (link := proc.links.get(c.track_id))
            }
            aligned = wet[:, 0]

        # Keep the predictor independent of subsequent group rotations.
        self._pending[0] += aligned * stft.synthesis_window
        self._pending[1] += raw * stft.synthesis_window
        self._pending[2] += stft.ola_norm_window
        _shift(self._pending)

        chosen = self._carry_low(proc, raw, aligned, dry, ctx.sample_rate)
        n = np.searchsorted(proc.low.f, 3000.0, side="right")
        power = abs(proc.layer.current_spectrum[:n]) ** 2
        self._past.append((power, proc.low.previous[1] if proc.low.previous else None))
        chosen = self._carry_high(proc, chosen, dry, ctx.sample_rate)
        if not dry:
            return chosen, self._rejoin(proc, raw, chosen, stft)

        self._bins = ()
        self._last = None
        if self._held is not None:
            self._bins = _held_bins(proc.layer.current_spectrum, proc.high.f, self._held)
        if live:
            near = {i for i in live if any(abs(nodes[i].peak_bin - k) <= 2 for k in self._bins)}
            subset = _regions(nodes, near, ctx) if near else []
            held = chosen.copy() if subset else None
            self._last = (raw.copy(), aligned.copy(), bands, held, subset)
        return chosen, None


def _conflict(x, y):
    """Phase disagreement weighted by the balance of the overlapping energies."""
    a, b = x @ x, y @ y
    if a + b < 1e-20:
        return 0.0
    return max(0.0, 2.0 * (np.sqrt(a * b) - x @ y) / (a + b))


def _turn(dry, wet, group):
    """Recover at most the negative cross term introduced by the group."""
    cross = np.vdot(dry, wet)
    if cross.real >= 0.0 or abs(cross) < 1e-18:
        return 0.0
    removed = -np.vdot(dry, group).real
    if removed <= 0.0:
        return 0.0
    goal = min(0.0, cross.real + removed)
    theta = np.angle(cross)
    return np.sign(theta) * max(0.0, abs(theta) - np.arccos(np.clip(goal / abs(cross), -1.0, 0.0)))


@dataclass
class _Part:
    wet: bool
    low: np.ndarray
    signal: np.ndarray
    group: np.ndarray | None
    turn: np.ndarray


class Mass:
    """Compensate cancellation between dry and corrected synthesis windows."""

    def __init__(self, sr, window, proc):
        self._proc = proc
        f = np.fft.rfftfreq(N, 1.0 / sr)
        self._low_mask = ramp((f - 30.0) / 35.0) * ramp((1000.0 - f) / 300.0)
        self._exit_mask = ramp((f - 600.0) / 100.0) * ramp((1100.0 - f) / 100.0)
        self._win = window.astype(float)
        self._mass = self._win ** 2
        self._low = np.zeros((2, N))
        self._loss = np.zeros(N)
        self._parts = []

    def _exit_band(self, spectrum):
        return 2.0 * np.fft.ifft(self._exit_mask * spectrum, n=N) * self._win

    def observe(self, frame, wet, active, patch=None):
        spectrum = np.fft.rfft(frame, n=N)
        low = np.fft.irfft(spectrum * self._low_mask) * self._win
        self._low[int(wet)] += low
        if patch is not None:
            # The return correction is already windowed and belongs to the dry side.
            self._low[0] += np.fft.irfft(np.fft.rfft(patch, n=N) * self._low_mask)
        group = self._exit_band(np.fft.rfft(self._proc.low_delta)) if active else None
        part = _Part(wet, low, self._exit_band(spectrum), group, np.zeros(N))
        for lag, prev in enumerate(reversed(self._parts), 1):
            if prev.wet == wet or (group is None and prev.group is None):
                continue
            n = lag * HOP
            u, v = self._mass[n:], self._mass[:-n]
            conflict = _conflict(prev.low[n:] * v, low[:-n] * u)
            self._loss[:-n] += 2.0 * conflict * u * v

            # At the exit, distribute the rotation between both windows.
            if not wet and prev.group is not None:
                turn = -_turn(part.signal[:-n] * u, prev.signal[n:] * v, prev.group[n:] * v)
                prev.turn[n:] += turn * v
                part.turn[:-n] -= turn * u
        self._parts.append(part)

    def emit(self, norm):
        """Return separate dry and wet corrections for the current output hop."""
        fraction = self._loss[:HOP] / np.maximum(norm ** 2, 1e-12)
        gain = np.maximum(1.0 - fraction, 0.5) ** (-0.5)
        delta = (gain - 1.0) * self._low[:, :HOP]
        _shift(self._low)
        _shift(self._loss)
        weight = np.maximum(norm, 1e-6)
        for lag, part in enumerate(reversed(self._parts)):
            sl = slice(lag * HOP, (lag + 1) * HOP)
            turn = part.turn[sl]
            if np.any(turn):
                change = np.expm1(1j * turn / weight) * part.signal[sl]
                delta[int(part.wet)] += change.real
        if len(self._parts) == _OVERLAP:
            self._parts.pop(0)
        return delta
