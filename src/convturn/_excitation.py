# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Carry residual motion and upper-band excitation with a tracked voice."""

from math import remainder, tau

import numpy as np
from scipy.linalg import cho_factor, cho_solve, orth
from scipy.ndimage import maximum_filter1d

from ._transport import HOP, N

_TIME = np.arange(N, dtype=float) - N / 2
_BINS = np.arange(N // 2 + 1, dtype=float)
_WINDOW = np.hanning(N + 1)[:-1]


def observe(proc):
    """Return tracking grid, measured spacing, distinct order count and grid age."""
    grid = proc.prev_guided_f0_by_channel[0]
    if not grid or not proc.full_window:
        return 0., 0., 0, 0
    low = []
    for c in proc.observations:
        order = round(c.f_src_hz / grid)
        if (1 <= order <= 6 and abs(c.f_src_hz / grid - order) < .12
                and c.kernel_fit_score >= .65 and c.track_id in proc.rendered):
            low.append((order, c.f_src_hz / order))
    orders = {k for k, _ in low}
    valid = 1 in orders and len(orders) >= 3 and len(orders) == len(low)
    hz = np.median([f for _, f in low]) if valid else 0.
    return grid, hz, len(orders), proc.guided_f0_stable_frames_by_channel[0]


def _slope(x, start, end):
    return .5 - .5 * np.cos(np.pi * np.clip((x - start) / (end - start), 0., 1.))


def _footprint(support, ratio):
    """Expand line protection around the original or shifted peak positions."""
    ids = np.flatnonzero(support > 0.)
    centers = ids * ratio
    bins = np.rint(centers).astype(int)[:, None] + np.arange(-5, 6)
    weights = 1. - _slope(abs(bins - centers[:, None]), 3., 5.)
    mask = np.zeros_like(support)
    valid = (bins >= 0) & (bins < len(mask))
    np.maximum.at(mask, bins[valid], (weights * support[ids, None])[valid])
    return mask


def _line_support(spectrum, freq):
    power = abs(spectrum) ** 2
    peaks = np.flatnonzero((power[1:-1] > power[:-2]) & (power[1:-1] >= power[2:])) + 1
    peaks = peaks[(freq[peaks] >= 3000.) & (freq[peaks] <= 17000.)]
    edge = power[(freq >= 3200.) & (freq < 8000.)].mean()
    air = power[(freq >= 8000.) & (freq < 16500.)].mean()
    reference = np.where(freq[peaks] < 8000., edge, air)
    support = np.zeros_like(power)
    support[peaks] = _slope(power[peaks] / np.maximum(reference, 1.e-24), 2., 4.)
    return support


def _follow(history, center):
    """Read earlier peaks on the current pitch axis, allowing one bin of drift."""
    current = history[-1]
    if len(history) < 4:
        return current
    peaks = np.flatnonzero(current)
    at = np.rint(center[:-1, None] * peaks / center[-1]).astype(int)
    prior = maximum_filter1d(history[:-1], 3, axis=-1)
    valid = (at >= 0) & (at < prior.shape[1])
    found = np.take_along_axis(prior, at.clip(0, prior.shape[1] - 1), axis=1)
    out = np.zeros_like(current)
    out[peaks] = np.minimum(current[peaks], np.where(valid, found, 0.).min(axis=0))
    return out


def _coherence(spectra, interval, center, ids, sr):
    """Measure phase consistency after removing the pitch-synchronous advance."""
    at = np.rint(center[:, None] * ids / center[-1]).astype(int)
    z = np.take_along_axis(np.asarray(spectra), at.clip(0, N // 2), axis=1)
    # A half-frame time shift moves the DFT phase origin to the window centre.
    z *= 1 - 2 * (at % 2)
    orders = np.rint(ids * (sr / N) / center[-1])
    advances = np.cumsum(np.r_[0., interval[1:]]) * (tau * HOP / sr)
    phases = z * np.exp(-1j * advances[:, None] * orders) / np.maximum(abs(z), 1.e-20)
    return np.minimum(1., abs(phases.mean(axis=0)) ** 2)


class _Carriers:
    """Project changes away from observed windowed sinusoids."""

    def __init__(self, phase):
        self.basis = np.vstack((np.cos(phase), np.sin(phase))) * _WINDOW
        self.factor = None
        if not len(self.basis):
            return
        try:
            self.factor = cho_factor(self.basis @ self.basis.T, check_finite=False)
        except np.linalg.LinAlgError:
            pass
        # A source peak may coincide with a destination peak, especially at unity.
        if self.factor is None or min(abs(self.factor[0].diagonal())) < 1.e-5 * np.linalg.norm(_WINDOW):
            self.basis = orth(self.basis.T, rcond=1.e-7).T
            self.factor = None

    def outside(self, signal):
        projection = self.basis @ signal.T
        if self.factor is not None:
            projection = cho_solve(self.factor, projection, check_finite=False)
        return signal - projection.T @ self.basis


def _profile(signal, phase):
    power = signal ** 2
    weights = 1. - np.arange(1, 5) / 5.
    basis = np.exp(-1j * phase[:, None] * np.arange(1, 5))
    return (power @ basis) * weights / np.maximum(power.sum(-1, keepdims=True), 1.e-24)


def _modulate(source, output, phase, target, weight):
    """Transfer the within-cycle power profile at constant band energy."""
    basis = np.exp(1j * np.arange(1, 5)[:, None] * target)
    desired = 1. + 2. * (_profile(source, phase) @ basis).real
    current = 1. + 2. * (_profile(output, target) @ basis).real
    gain = np.sqrt(np.clip(desired / np.maximum(current, 1.e-9), .25, 4.))
    adjusted = output * gain
    energy = np.linalg.norm(output, axis=-1, keepdims=True)
    adjusted *= energy / np.maximum(np.linalg.norm(adjusted, axis=-1, keepdims=True), 1.e-24)
    return ((adjusted - output) * weight[:, None]).sum(axis=0, keepdims=True)


class _Pulse:
    """Track modulation at the fundamental against the two adjacent half orders."""

    def __init__(self):
        self.history = []
        self.last = None

    def reset(self):
        self.history.clear()
        self.last = None

    def evidence(self, hz, modulation):
        if self.last and abs(hz / self.last - 1.) > .06:
            self.history.clear()
        self.last = hz
        self.history = [modulation, *self.history[:3]]
        if len(self.history) < 4:
            return np.zeros(2)
        values = np.stack(self.history)
        coherent = np.minimum(abs(values[:, :, 1].mean(0)), abs(modulation[:, 1]))
        floor = np.sqrt(np.mean(abs(values[:, :, [0, 2]]) ** 2, axis=(0, 2)))
        return _slope(coherent - floor, 0., .5)


def _innovation(bands, signal, hz, freq, sr):
    """Suppress the modulation correction on highly repeatable waveforms."""
    delay = sr / hz
    start = int(np.ceil(delay))
    if start >= N // 2:
        return np.zeros(len(bands))
    past = np.fft.irfft(bands * np.exp(-2j * np.pi * freq / hz), n=N)
    # Cross-window the shared support of the current and fractional-delay signals.
    t = np.arange(start, N)
    a = signal[:, start:] * np.sin(np.pi * (t - delay) / N) ** 2
    b = past[:, start:] * np.sin(np.pi * t / N) ** 2
    den = np.linalg.norm(a, axis=1) * np.linalg.norm(b, axis=1)
    correlation = np.sum(a * b, axis=1) / np.maximum(den, 1.e-24)
    return _slope(1. - correlation, 0., .5)


def _windows(omega):
    distance = abs(omega[:, None] * (N / tau) - _BINS)
    mask = .5 + .5 * np.cos(np.pi * np.clip(distance - 1., 0., 1.))
    return mask / np.maximum(mask.sum(axis=0), 1.)


def _transport(parts, source, target, angles, gain):
    """Replace the narrow residual around each partial, following its centre phase."""
    src = np.fft.rfft(parts.remaining_source[:, 0]) * _windows(source)
    dst = np.fft.rfft(parts.remaining_output[:, 0]) * _windows(target)
    envelope = 2 * np.fft.ifft(src, n=N, axis=-1)
    turn = angles[:, None] + (target - source)[:, None] * _TIME
    moved = (envelope * np.exp(1j * turn)).real * gain[:, None]
    return (moved - np.fft.irfft(dst, n=N, axis=-1)).sum(0)


def _translate(spectrum, freq, hz, ratio, angle, sr):
    """Move contiguous high-frequency cells on the same harmonic phase clock."""
    lo, hi = np.searchsorted(freq, [2400., 18500.])
    position = freq[lo:hi] / hz
    k = np.arange(int(np.floor(position[0])), int(np.ceil(position[-1])) + 1)
    weights = 1. - _slope(abs(k[:, None] - position), .25, .75)
    nonempty = np.any(weights, axis=1)
    k, weights = k[nonempty], weights[nonempty]
    z = np.zeros((len(k), N), dtype=complex)
    z[:, lo:hi] = 2 * weights * spectrum[lo:hi]
    turns = angle + tau * (ratio - 1.) * hz * _TIME / sr
    packets = (np.fft.ifft(z) * np.exp(1j * k[:, None] * turns)).real
    return np.fft.rfft(packets.sum(0))


class Excitation:
    """Compute the additive excitation frame before the final oscillator update."""

    def __init__(self, sr, ratio=1.):
        self.sr = sr
        self.ratio = ratio
        self.time = _TIME / sr
        self.freq = np.fft.rfftfreq(N, 1. / sr)
        self.top = _slope(self.freq, 3200., 3800.) * (1. - _slope(self.freq, 15500., 16500.))
        air = self.top * _slope(self.freq, 7600., 8400.)
        self.bands = np.stack((self.top - air, air))
        self.high = _Pulse()
        self.pulse = _Pulse()
        self.gain = None
        self.clock = None
        self.history = []
        self.rates = []
        self.spectra = []
        self.ranges = []

    def read_peaks(self, encoded):
        """Read the original IF peaks before candidate filtering."""
        from ._hybrid import _candidate_prominence_db

        self.current_spectrum = encoded.magnitude * np.exp(1j * encoded.analysis_phase)
        mag = encoded.magnitude
        bins = np.flatnonzero((mag[1:-1] > mag[:-2]) & (mag[1:-1] >= mag[2:])) + 1
        est = encoded.inst_freq_hz[bins]
        ok = (est >= 3000.) & (est <= 17000.) & (abs(est * N / self.sr - bins) <= .75)
        self.peaks = np.array([f for k, f in zip(bins[ok], est[ok], strict=True)
                               if _candidate_prominence_db(mag, int(k), 8) >= 6.], dtype=float)

    def inspect(self, proc, parts, ctx):
        """Collect active residual packets after the pitch decision is available."""
        from ._hybrid import _band_limited_residual_mix_curve

        self.ratio = proc.pitch_ratio
        self.clock = None
        self.delta = np.zeros(N)
        if not proc.full_window:
            return
        if (proc.anchor is not None and proc.clock_event == "same"
                and proc.spacing and proc.spacing >= 4 * self.sr / N):
            self.clock = proc.spacing, proc.displacement
        rows = []
        for c in proc.observations:
            key = c.track_id
            track = proc.rendered.get(key)
            if (track is None or track.miss_count or key in proc.caps
                    or not 1200 <= c.f_src_hz < 2600 or c.amplitude <= 0.
                    or min(c.subtract_weight, c.render_availability) <= 0.):
                continue
            angle = remainder((track.phase_out - c.phase_src_est)
                              + (track.omega_out - c.omega_src) * (N / 2)
                              + proc.offsets.get(key, 0.), tau)
            rows.append((c.omega_src, track.omega_out, angle))
        if rows:
            if self.gain is None:
                self.gain = _band_limited_residual_mix_curve(self.sr, N, proc.residual_config)
            source, target, angles = np.array(rows).T
            gain = np.interp(target * N / tau, _BINS, self.gain)
            self.delta = _transport(parts, source, target, angles, gain)

    def _update_lines(self, spectrum, hz):
        if not hz:
            self.spectra.clear()
            self.history.clear()
            self.ranges.clear()
            self.rates.clear()
            return
        self.spectra = [*self.spectra[-3:], self.current_spectrum]
        self.history = [*self.history[-3:], _line_support(spectrum, self.freq)]
        previous = self.rates[-1][0] if self.rates else hz
        center = hz + .5 * (hz - previous)
        self.rates = [*self.rates[-3:], (hz, center)]
        if len(self.rates) == 4:
            self.ranges = [*self.ranges[-3:], np.ptp([r[1] for r in self.rates]) / center]

    def _protected(self):
        interval, center = np.asarray(self.rates).T
        seen = _follow(self.history, center)
        source = _footprint(self.history[-1], 1.)
        permission = np.zeros_like(seen)
        if self.ranges:
            ids = np.flatnonzero(seen)
            held = _slope(ids * max(self.ranges), 1., 2.).astype(seen.dtype)
            quality = _coherence(self.spectra, interval, center, ids, self.sr)
            permission[ids] = held * quality.astype(seen.dtype)
        return np.maximum(source, _footprint(seen * (1. - permission), self.ratio))

    def _carriers(self, hz, *frequencies):
        rates = np.array([hz, *frequencies]) / self.high.last
        freq = (rates[:, None] * self.peaks).ravel()
        return _Carriers(tau * freq[:, None] * self.time)

    def step(self, x, parts, obs):
        """Return the correction as one row for the synthesis overlap buffer."""
        hz = obs[1]
        stable = hz > 0. and obs[3] >= 3
        aligned = stable and self.clock and abs(self.clock[0] / hz - 1.) <= .06
        spectrum = np.fft.rfft(x) if stable else None
        self._update_lines(spectrum, hz if aligned else None)

        harmonic = parts.harmonic_output[:, 0]
        if stable:
            theta = tau * hz * self.time
            lo = np.exp(-1j * theta) @ x
            hi = np.exp(-2j * np.pi * hz * self.ratio * self.time) @ harmonic
            stable = min(abs(lo), abs(hi)) >= 1.e-6
        if not stable:
            self.high.reset()
            self.pulse.reset()
            return self.delta[None, :]

        y = harmonic + parts.residual_output[:, 0]
        phase = theta + np.angle(lo)
        bands = self.bands * spectrum
        signal = np.fft.irfft(bands, n=N)
        power = signal ** 2
        wave = np.exp(-1j * np.array([.5, 1., 1.5])[:, None] * phase)
        modulation = (power @ wave.T) / np.maximum(power.sum(1, keepdims=True), 1.e-24)
        weight = self.high.evidence(hz, modulation)
        change = np.zeros((1, N))
        if np.any(weight):
            weight *= _innovation(bands, signal, hz, self.freq, self.sr)
            if np.any(weight):
                shift = np.angle(hi * lo.conjugate())
                target = phase + shift + tau * hz * (self.ratio - 1.) * self.time
                src = self._carriers(hz).outside(signal)
                out = self._carriers(hz * self.ratio).outside(
                    np.fft.irfft(np.fft.rfft(y) * self.bands, n=N)
                )
                modulated = _modulate(src, out, phase, target, weight)
                delta = np.fft.irfft(self.top * np.fft.rfft(modulated), n=N)
                change = self._carriers(hz * self.ratio, hz).outside(delta)
        change += self.delta
        if not aligned:
            self.pulse.reset()
            return change

        weight = self.pulse.evidence(hz, modulation)
        if np.any(weight):
            rate, angle = self.clock
            moved = _translate(spectrum, self.freq, rate, self.ratio, angle, self.sr)
            old = np.fft.irfft(self.bands * np.fft.rfft(y + change[0]), n=N)
            new = np.fft.irfft(self.bands * moved, n=N)
            gain = np.linalg.norm(old, axis=-1) / np.maximum(np.linalg.norm(new, axis=-1), 1.e-20)
            delta = ((new * np.minimum(gain, 2.)[:, None] - old) * weight[:, None]).sum(0)
            change += np.fft.irfft((1. - self._protected()) * np.fft.rfft(delta), n=N)
        return change
