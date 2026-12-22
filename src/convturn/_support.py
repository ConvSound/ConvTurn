# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Restore locally supported energy on existing shifted carriers."""

from collections import deque
from math import sqrt

import numpy as np

from ._hybrid import _band_limited_residual_mix_curve
from ._spacing import ramp
from ._transport import HOP, N

_WINDOW = np.hanning(HOP + 1)
_KERNEL = np.fft.rfft(_WINDOW / _WINDOW.sum(), n=2 * N)


def _cycle(ctx, hz):
    """One period of input power, with a fractional sample at the left edge."""
    period = ctx.sample_rate / hz
    power = np.square(ctx.input_samples[:, 0], dtype=float)
    ref = np.average(power, weights=np.square(ctx.stft.analysis_window, dtype=float))
    sums = np.r_[0., np.cumsum(power)]
    end = np.maximum(np.arange(1, len(power) + 1), int(np.ceil(period)))
    left = end - period
    i = np.floor(left).astype(int)
    local = (sums[end] - sums[i] - (left - i) * power[i]) / period
    return np.sqrt(np.clip(local / max(ref, 1.e-20), 0., 1.))


def _restore(wet, harmonic, target, mask):
    """Add only along a present carrier, up to the energy of the source region."""
    v, carrier = np.fft.irfft(np.fft.rfft([wet, harmonic]) * mask)
    response = np.fft.irfft(np.fft.rfft(carrier) * mask)
    gap = target @ target - v @ v
    c, b = v @ response, response @ response
    if gap <= 0. or c < 0. or b < 1.e-20:
        return 0., carrier
    return min(1., gap / (sqrt(c * c + b * gap) + c)), carrier


def _pair(voice, step):
    nodes = [c for c in voice.observations if c.kernel_fit_score >= .65]
    roots = [c for c in nodes if 4 * step <= c.f_src_hz <= 220.]
    if len(roots) != 1:
        return None
    first = roots[0].f_src_hz
    estimates = []
    for k in (2, 3):
        matched = [c for c in nodes if c.track_id in voice.voices and abs(c.f_src_hz / first - k) < .15]
        if len(matched) != 1:
            return None
        estimates.append(matched[0].f_src_hz / k)
    return sum(estimates) / 2.


def _region(order):
    return ramp((order - 1.35) / .4) * ramp((3.65 - order) / .4)


def _energy(y):
    smooth = np.fft.irfft(_KERNEL * np.fft.rfft(y * y, n=2 * N), n=2 * N)
    return np.maximum(smooth[..., HOP // 2:HOP // 2 + N], 0.)


class Support:
    def __init__(self, sr, f):
        self.f = f
        self.low = (f >= 85.) & (f < 1200.)
        self.high = (f >= 3500.) & (f < 12000.)
        self.lags = slice(round(.002 * sr), round(.014 * sr) + 1)

        def rise(hz):
            return .5 - .5 * np.cos(np.pi * np.clip((f - hz) / 800. + .5, 0., 1.))

        self.mask = (rise(3500.) - rise(8000.)) + (rise(8000.) - rise(12000.))
        self.history = deque(maxlen=2)
        self.curve = None

    def _friction(self, parts, power, total, previous):
        # Require diffuse, predominantly high-frequency energy that the
        # sinusoidal and texture branches did not already account for.
        if total < 1.e-16:
            return 0.
        db = 10. * np.log10(total / max(power[self.low].sum(), 1.e-20))
        if db <= 6.:
            return 0.
        corr = np.fft.irfft(power * self.high)
        rho = np.max(corr[self.lags]) / corr[0]
        prominence = power[self.high].max() / total
        tied = np.fft.rfft([parts.harmonic_source[:, 0], parts.texture_source[:, 0]])
        share = 10. * np.log10(max(np.sum(abs(tied[:, self.high]) ** 2) / total, 1.e-20))
        amount = float(ramp((db - 6.) / 12.) * ramp((.60 - rho) / .30)
                       * ramp((.25 - prominence) / .13) * ramp((-8. - share) / 12.))
        if not amount:
            return 0.
        limit = 1.
        if previous is not None:
            change = abs(np.log2(max(total, 1.e-18) / max(previous, 1.e-18)))
            limit = ramp((change - 2.) / 2.)
        wet = np.fft.rfft(parts.remaining_output[:, 0])
        free = wet / np.maximum(self.curve, .01)
        if not limit:
            return amount * np.fft.irfft(self.mask * (free - wet))

        # On fast rises and falls, cap the local addition by the measured
        # source energy. The added waveform still comes from shifted audio.
        source = np.fft.rfft(parts.remaining_source[:, 0])
        raw, base, full = np.fft.irfft(self.mask * np.stack((source, wet, free)))
        needed, current, unit = _energy(np.stack((raw, base, full)))
        eps = 1.e-6 * np.sum(current) / N + 1.e-22
        gain = np.sqrt((needed + eps) / (current + eps))
        ceiling = np.sqrt((unit + eps) / (current + eps))
        weight = np.clip((gain - 1.) / np.maximum(ceiling - 1., 1.e-4), 0., 1.)
        return amount * ((1. - limit * (1. - weight)) * (full - base))

    def apply(self, voice, frame, ctx, parts):
        if voice.dry or not voice.full_window:
            self.history.clear()
            return
        if self.curve is None:
            self.curve = voice.residual_mix * _band_limited_residual_mix_curve(
                ctx.sample_rate, N, voice.residual_config)
        z = np.fft.rfft(frame)
        harmonic = parts.harmonic_output[:, 0]
        wet = harmonic + parts.residual_output[:, 0]
        weight = 1. - voice.low.weight
        cells = voice.members(False)
        if cells and weight > 0.:
            h = cells[1].f_src_hz
            src = ramp((.65 - abs(self.f - h) / h) / .40)
            dst = ramp((.65 - abs(self.f / voice.pitch_ratio - h) / h) / .40)
            target = np.fft.irfft(z * src)
            step, carrier = _restore(wet + voice.extra, harmonic, target, dst)
            voice.extra = voice.extra + weight * step * carrier * _cycle(ctx, h)

        power = abs(z) ** 2
        total = power[self.high].sum()
        bass = np.sum(abs(z[self.low]) ** 2)
        old_high, old_low = self.history[0] if len(self.history) == 2 else (None, None)
        self.history.append((total, bass))
        voice.extra = voice.extra + self._friction(parts, power, total, old_high)
        if old_low is None or bass <= 4. * max(old_low, 1.e-18):
            return
        h = _pair(voice, ctx.sample_rate / N)
        if h is None:
            return
        # Share a single gain across H2 and H3 during an attack.
        alpha = ramp((np.log2(bass / max(old_low, 1.e-18)) - 2.) / 2.) * weight
        order = self.f / h
        target = np.fft.irfft(z * _region(order))
        dst = _region(order / voice.pitch_ratio)
        step, carrier = _restore(wet + voice.extra, harmonic, target, dst)
        voice.extra = voice.extra + alpha * step * carrier * _cycle(ctx, h)
