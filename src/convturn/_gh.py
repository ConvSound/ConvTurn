# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Local gradient-heap (GH) phase reconstruction for the remaining residual.

The IF decoder remains the native endpoint. Each shifted band independently
integrates measured time and frequency edges; only the final handoff is gated.
"""
from collections import deque
import heapq

import numpy as np
from scipy.fft import irfft, rfft, rfftfreq
from scipy.signal import butter, sosfilt


TOL = 1e-6


def _smooth(x):
    x = np.clip(x, 0., 1.)
    return x*x*(3 - 2*x)


def _cue_weight(distance, half):
    u = np.clip((2*half - abs(distance))/half, 0., 1.)
    return .5 - .5*np.cos(np.pi*u)


class DeadlineClock:
    """Confirm local maxima only when the following score is available."""

    def __init__(self, sample_rate, cue_half):
        self.block = round(.002 * sample_rate)
        self.cue_half = cue_half
        self.sos = butter(4, [2500, 10000], fs=sample_rate, btype="bandpass", output="sos")
        self.zi = np.zeros((len(self.sos), 2))
        self.tail = np.empty(0)
        self.history = deque(maxlen=80)
        self.scores = deque([-np.inf, -np.inf], maxlen=2)
        self.pending = deque()
        self.last_accepted = None
        self.samples = self.blocks = 0

    def push(self, samples):
        if not len(samples):
            return []
        values, self.zi = sosfilt(self.sos, samples, zi=self.zi)
        self.samples += len(samples)
        values = np.concatenate((self.tail, values))
        complete = len(values)//self.block * self.block
        self.tail = values[complete:].copy()
        accepted = []
        for energy in np.mean(values[:complete].reshape(-1, self.block)**2, axis=1):
            self.blocks += 1
            self.history.append(energy)
            k = self.blocks - 5
            if k < 6:
                continue
            history = np.asarray(self.history)
            after = np.mean(history[-5:])
            score = -np.inf
            if after > 1e-6:
                before = np.mean(history[-11:-6])
                contrast = 10*np.log10((after + 1e-15)/(before + 1e-15))
                if contrast >= 8. and after > np.percentile(history[:-5], 60):
                    score = contrast
            left, center = self.scores
            self.scores.append(score)
            if center >= 8. and center > left and center >= score:
                cue = (k - 1)*self.block
                if self.last_accepted is None or cue - self.last_accepted >= 4*self.cue_half:
                    self.last_accepted = cue
                    self.pending.append(cue)
                    accepted.append(cue)
        return accepted

    def weight(self, center):
        while self.pending and self.pending[0] <= center - 2*self.cue_half:
            self.pending.popleft()
        if not self.pending:
            return 0.
        return float(_cue_weight(min(abs(cue - center) for cue in self.pending), self.cue_half))


def wrap(x):
    return (x + np.pi) % (2*np.pi) - np.pi


def mapped_edges(source, ratio, parity):
    # Remove the half-window phase ramp and interpolate adjacent-bin phase differences.
    z = np.asarray(source, dtype=np.complex128) * parity
    mag = abs(z)
    edge = wrap(np.diff(np.angle(z)))
    valid = np.minimum(mag[:-1], mag[1:]) > TOL*max(float(mag.max()), 1e-300)
    bins = np.arange(len(edge))
    where = (bins + .5)/ratio - .5
    unit = np.exp(1j*edge)
    mixed = (np.interp(where, bins, unit.real, left=0., right=0.)
             + 1j*np.interp(where, bins, unit.imag, left=0., right=0.))
    eps = 64*np.finfo(float).eps
    allowed = np.interp(where, bins, valid.astype(float), left=0., right=0.) >= 1 - eps
    return np.angle(mixed), allowed & (abs(mixed) > eps)


def integrate(previous, old_mag, mag, time_edge, freq_edge, connected, native, band):
    phase = np.asarray(native, dtype=float).copy()
    threshold = TOL*max(float(np.max(old_mag)), float(np.max(mag)), 1e-300)
    pending = (mag > threshold) & (band > 0)
    # Heap order breaks equal-magnitude ties by frame, then by bin.
    queue = [(-float(old_mag[k]), 0, int(k)) for k in np.flatnonzero((old_mag > threshold) & pending)]
    heapq.heapify(queue)
    remaining = int(np.sum(pending))

    def assign(k, value):
        nonlocal remaining
        phase[k] = value
        pending[k] = False
        remaining -= 1
        heapq.heappush(queue, (-float(mag[k]), 1, k))

    while remaining:
        if not queue:
            k = int(np.argmax(np.where(pending, mag, -np.inf)))
            assign(k, native[k])
        _, frame, k = heapq.heappop(queue)
        if frame == 0:
            if pending[k]:
                assign(k, previous[k] + time_edge[k])
            continue
        if k+1 < len(mag) and pending[k+1] and connected[k]:
            assign(k+1, phase[k] + freq_edge[k])
        if k and pending[k-1] and connected[k-1]:
            assign(k-1, phase[k] - freq_edge[k-1])
    return wrap(phase)


class RelativeArc:
    """Unwrap the GH-to-native phase offset while both endpoints remain supported."""

    def __init__(self):
        self.phase = self.shared = None

    def step(self, a, b, alpha, crossfade):
        if alpha == 0.:
            self.phase = self.shared = None
            return a
        scale = max(float(np.max(abs(a))), float(np.max(abs(b))), 1e-300)
        shared = np.minimum(abs(a), abs(b)) > TOL*scale
        principal = wrap(np.angle(b) - np.angle(a))
        turns = np.zeros(len(a), np.int64)
        if self.phase is not None:
            continued = self.shared & shared
            phase = self.phase[continued] + wrap(principal[continued] - self.phase[continued])
            turns[continued] = np.rint((phase - principal[continued])/(2*np.pi)).astype(np.int64)
        self.phase = principal + 2*np.pi*turns
        self.shared = shared
        if alpha == 1.:
            return b
        mixed = crossfade(a, b, np.full(a.shape, alpha))
        chosen = turns != 0
        mixed[chosen] *= np.exp((2j*np.pi*alpha)*turns[chosen])
        return mixed


class _SteadyCarriers:
    """Check stationary pairs only when two non-overlapping frames are available."""

    def __init__(self, stft, sample_rate):
        self.n = stft.frame_size
        self.sr = sample_rate
        self.window = np.asarray(stft.analysis_window, float)
        self.fft_size = 8*self.n
        self.fit_hz = rfftfreq(self.fft_size, 1/sample_rate)
        self.bins = np.arange(self.n//2 + 1, dtype=float)
        self.hz = rfftfreq(self.n, 1/sample_rate)
        self.train = (np.arange(self.n) - self.n)/sample_rate
        self.valid = np.arange(self.n)/sample_rate

    def _basis(self, frequencies, times):
        angle = (2*np.pi*times[:, None]) * np.asarray(frequencies)[None, :]
        columns = np.stack((np.cos(angle), np.sin(angle)), axis=-1)
        return self.window[:, None] * columns.reshape(self.n, 2*len(frequencies))

    def _nominate(self, x, low, high):
        limits = (self.fit_hz >= low) & (self.fit_hz <= high)
        limits[[0, -1]] = False
        model = np.zeros_like(x)
        scale = max(float(np.max(abs(rfft(x, n=self.fft_size)))), 1e-300)
        frequencies, coeff = [], None
        for _ in range(4):
            mag = abs(rfft(x - model, n=self.fft_size))
            ids = np.flatnonzero(limits[1:-1] & (mag[1:-1] > mag[:-2]) & (mag[1:-1] >= mag[2:])) + 1
            if not len(ids):
                break
            k = ids[np.argmax(mag[ids])]
            if mag[k] <= 64*np.finfo(float).eps*scale:
                break
            a, b, c = np.log(np.maximum(mag[k-1:k+2], 1e-300))
            den = a - 2*b + c
            f = (k + (.5*(a - c)/den if den < 0. else 0.))*self.sr/self.fft_size
            frequencies.append(float(f))
            limits &= abs(self.fit_hz - f) >= 2*self.sr/self.n
            matrix = self._basis(frequencies, self.train)
            coeff = np.linalg.lstsq(matrix, x, rcond=None)[0]
            model = matrix @ coeff
        return np.asarray(frequencies), coeff

    def mask(self, previous, current, ratio, eligible):
        """Validate at least two carriers in disjoint windows on one time axis."""
        mask = np.zeros(len(self.bins))
        usable = np.flatnonzero(eligible)
        if not len(usable):
            return mask
        x, y = (irfft(s, n=self.n) for s in (previous, current))
        fs, older = self._nominate(x, self.hz[usable[0]]/ratio, self.hz[usable[-1]]/ratio)
        if len(fs) < 2:
            return mask
        newer = np.linalg.lstsq(self._basis(fs, self.valid), y, rcond=None)[0]
        a, b = (c[::2] - 1j*c[1::2] for c in (older, newer))
        steady = (abs(a) >= .01*np.max(abs(a))) & (abs(b) >= .01*np.max(abs(b))) & (abs(b) > 0.)
        error = abs(b - a)**2 / np.maximum(abs(b)**2, 1e-300)
        kept = 0
        for frequency in fs[steady & (error <= .01)]:
            distance = abs(self.bins - float(frequency)*ratio*self.n/self.sr)
            affected = distance < 3.
            if not np.any(affected) or not np.all(eligible[affected]):
                continue
            mask = np.maximum(mask, 1. - _smooth(distance - 2.))
            kept += 1
        return mask if kept >= 2 else np.zeros_like(mask)


def linear_patch(base, a, b, rise, mask):
    use = mask > rise
    if not np.any(use):
        return base
    y = base.copy()
    end = use & (mask == 1.)
    center = use & ~end
    y[end] = b[end]
    y[center] = a[center] + mask[center]*(b[center] - a[center])
    return y


def _support(base, rise, native, gradient, start, cue, published, n, cue_half):
    positions = start + np.arange(n)
    if cue is not None:
        if np.array_equal(rise, native):
            return base
        delta = np.fft.irfft(rise - native, n=n)
        return base + np.fft.rfft((_cue_weight(positions - cue, cue_half) - 1.) * delta)
    if not published or np.array_equal(gradient, base):
        return base
    # A closed center may overlap an onset. Steady carriers in base already
    # include some or all of the GH correction; only blend the remaining delta.
    distances = positions[None, :] - np.asarray(published)[:, None]
    weight = _cue_weight(distances, cue_half).max(axis=0)
    if not np.any(weight):
        return base
    return base + np.fft.rfft(weight * np.fft.irfft(gradient - base, n=n))


class ResidualGH:
    """One mono session. Clock positions exclude any leading WOLA preview padding."""

    def __init__(self, stft, sample_rate):
        self.n = stft.frame_size
        self.hop = stft.synthesis_hop
        self.sr = sample_rate
        self.half = round(512*sample_rate/48000)
        self.clock = DeadlineClock(sample_rate, self.half)
        self.published = deque()
        self.arc = RelativeArc()
        self.steady = _SteadyCarriers(stft, sample_rate)
        self.history = deque(maxlen=self.n//self.hop if self.n % self.hop == 0 else 0)
        self.phases = {}
        self.parity = 1. - 2*(np.arange(self.n//2 + 1) % 2)
        hz = self.steady.hz
        self.band = _smooth((hz - 2000)/1000) * _smooth((12000 - hz)/500)

    def observe(self, start, samples):
        """Consume only new, real input. Overlapping frames must not advance time twice."""
        self.start = start
        unread = self.clock.samples - start
        if unread < 0:
            raise ValueError("Missing input between GH analysis frames")
        self.published.extend(self.clock.push(samples[unread:]))
        center = start + self.n//2
        self.alpha = self.clock.weight(center) if 0 <= center < self.clock.samples else 0.
        while self.published and self.published[0] <= start - 2*self.half:
            self.published.popleft()

    def reset_shift(self):
        # An Auto gap is dry. Do not carry stale rotations or fits across it.
        self.phases.clear()
        self.arc = RelativeArc()
        self.history.clear()

    def gradient(self, branch, source, native, frequency, ratio):
        spectrum = np.asarray(native, dtype=np.complex128)
        phase, mag = np.angle(spectrum*self.parity), abs(spectrum)
        if branch not in self.phases:
            self.phases[branch] = phase, mag
            return native
        previous, old_mag = self.phases[branch]
        edge, connected = mapped_edges(source, ratio, self.parity)
        advance = frequency.astype(float) * (2*np.pi/self.sr) * self.hop
        current = integrate(previous, old_mag, mag, advance, edge, connected, phase, self.band)
        delta = self.band * wrap(current - phase)
        self.phases[branch] = wrap(phase + delta), mag
        return spectrum * np.exp(1j * delta)

    def mix(self, native, gradient, source, crossfade, risky_ratio, risky_weight):
        rise = self.arc.step(native, gradient, self.alpha, crossfade)
        base = rise
        if (risky_weight is not None and self.history and len(self.history) == self.history.maxlen
                and self.alpha != 1. and np.any(source)):
            eligible = (risky_weight == 1.) & (self.band == 1.)
            mask = self.steady.mask(self.history[0], source, risky_ratio, eligible)
            base = linear_patch(rise, native, gradient, self.alpha, mask)
        self.history.append(source.copy())
        cue = None
        if self.alpha > 0.:
            center = self.start + self.n//2
            cue = min(self.clock.pending, key=lambda t: (abs(t-center), t))
        return _support(base, rise, native, gradient, self.start, cue,
                        self.published, self.n, self.half)
