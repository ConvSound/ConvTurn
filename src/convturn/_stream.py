# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Bounded mono processing for the 2048/512 vocal model."""

from collections import deque
from dataclasses import dataclass

import numpy as np

from ._cycles import PairStream
from ._hybrid import _file_start_blend, make_processor
from ._seam import Mass, Seam
from ._stft import FrameContext, STFTConfig, process_samples
from ._transport import N, HOP, difference
from ._voice import Voice

_PAD = N - HOP
RATES = (44100, 48000)


def _ratios(value, shape):
    """Check endpoints in the control's own precision before promotion."""
    r = np.asarray(value)
    if r.dtype.kind not in "fiu" or (r.ndim and r.shape != shape):
        raise ValueError("Expected a scalar or one linear ratio per input sample")
    narrow = r.dtype.kind == "f" and r.dtype.itemsize < 8
    lo, hi = np.array([.8, 1.2], dtype=r.dtype) if narrow else (.8, 1.2)
    if not np.all((lo <= r) & (r <= hi)):
        raise ValueError("Expected linear ratios in [0.8, 1.2]")
    r = r.astype(float, copy=False)
    return np.clip(r, .8, 1.2) if narrow else r


class _Overlap:
    """Keep the original renderer and the spectral corrections at native precision."""

    def __init__(self, stft):
        self.stft = stft
        self.base = np.zeros(N, np.float32)
        self.mass = np.zeros(N, np.float32)
        self.change = np.zeros(N)
        self.weight = np.zeros(N)

    def push(self, selected, extra):
        self.base += selected * self.stft.synthesis_window
        self.mass += self.stft.ola_norm_window
        self.change += extra * self.stft.synthesis_window
        self.weight += self.stft.ola_norm_window
        y = self.base[:HOP].copy()
        w = self.mass[:HOP]
        np.divide(y, w, out=y, where=w > self.stft.ola_normalize_eps)
        delta, norm = self.change[:HOP].copy(), self.weight[:HOP].copy()
        for a in (self.base, self.mass, self.change, self.weight):
            a[:-HOP], a[-HOP:] = a[HOP:], 0.
        return y, delta, norm


@dataclass
class _Hop:
    start: int
    raw: np.ndarray
    base: np.ndarray
    delta: np.ndarray
    norm: np.ndarray
    observation: tuple


class Stream:
    """One mono stream. External linear ratios are sampled at frame centers.

    Supply a scalar per block or one ratio per input sample. Auto owns the
    ratio when a note controller is supplied. Finish once to drain the tail.
    """

    latency = N + 2 * HOP + PairStream.delay

    def __init__(self, sr, control=None):
        if sr not in RATES:
            raise ValueError("The grouped vocal renderer requires 44100 or 48000 Hz")
        self.sr = sr
        self.control = control
        self.stft = STFTConfig(N, HOP)
        self.renderer = make_processor(self.stft, 0., harmonic_f0_max_hz=1000.,
                                       pitch_control=control.update if control is not None else None,
                                       enable_harmonic_texture=True)
        self.voice = self.renderer.vocal = Voice(sr, control)
        self.mix = _Overlap(self.stft)
        self.post = PairStream(sr)
        self.start = 0
        if control is not None:
            self.start = -_PAD
            self.renderer.input_prefix = _PAD
            self.seam = Seam()
            self.seam.wola = self.mix
            self.mass = Mass(sr, self.stft.synthesis_window, self.voice)
        self.packets = deque([None] * 3, maxlen=4)
        self.index = self.received = 0
        self.filled = -self.start
        self.audio = np.zeros(N, np.float32)
        self.ratios = np.ones(N)
        self.queued = deque()
        self.finished = False

    def _preview(self, y):
        # Complete only the ill-conditioned file head with a separate set of
        # tracks. Auto already starts with three hops of zero padding.
        n = self.filled
        blend = _file_start_blend(self.stft, n)
        if not blend.size:
            return
        proc = make_processor(self.stft, 0., harmonic_f0_max_hz=1000., enable_harmonic_texture=True)
        proc.preview = True
        proc.input_prefix = _PAD

        def step(frame, ctx):
            start = ctx.analysis_offset - _PAD
            if start >= len(blend):
                return np.zeros_like(frame)
            ratio = self.ratios[min(n - 1, max(0, start + N // 2))]
            return proc(frame, ctx, pitch_ratio=ratio)

        padded = np.pad(self.audio[:n], (_PAD, 0))
        z = process_samples(padded, self.sr, self.stft, step)
        y[:len(blend)] = (1 - blend) * y[:len(blend)] + blend * z[_PAD:_PAD + len(blend), 0]

    def _frame(self):
        v = self.voice
        offset = self.index * HOP
        ctx = FrameContext(self.stft, self.sr, 1, self.index, offset, offset,
                           self.filled, self.audio[:self.filled, None])
        frame = self.audio[:, None] * self.stft.analysis_window_2d
        node = self.ratios[min(N // 2, self.filled - 1)] if self.control is None else None
        parts = self.renderer.process_frame_components(frame, ctx, pitch_ratio=node)
        wet = v.process(frame, ctx, parts)
        if self.control is None:
            chosen = wet[:, 0]
        else:
            chosen, patch = self.seam.select(v, frame, ctx, wet, v.dry)
            self.mass.observe(chosen if v.dry else chosen + v.extra, not v.dry,
                              not v.dry and v.low.weight > 0., patch)
            if patch is not None:
                chosen = chosen.copy()
                win = self.stft.synthesis_window[:len(patch)]
                chosen[:len(patch)] += np.divide(patch, win, out=np.zeros_like(patch), where=win > 0)
        y, delta, norm = self.mix.push(chosen, 0. if v.dry else v.extra)
        if not self.start and self.control is None:
            self._preview(y)
        if self.control is not None:
            delta += self.mass.emit(norm).sum(axis=0)
        self.packets.append(v.low.packet)
        delta += difference(self.packets, self.stft.synthesis_window, self.sr)
        return _Hop(self.start, self.audio[:HOP].copy(), y, delta, norm,
                    (v.observation, v.pitch_ratio, not v.dry))

    def _post(self, start, block, observation, eligible, out):
        result = self.post.push(start, block, observation, eligible)
        pos = start - self.post.delay
        if pos >= 0:
            out.append(result[:self.received - pos])

    def _release(self, out):
        hop = self.queued.popleft()
        t = hop.start + np.arange(HOP)
        distance = np.minimum(t, self.received - 1 - t)
        taper = np.sin(.5 * np.pi * np.clip((distance - N) / HOP, 0., 1.)) ** 2
        y = hop.base + hop.delta * (taper / np.maximum(hop.norm, 1.e-6))
        self._post(hop.start, np.stack((hop.raw, y)), hop.observation,
                   hop.start + N <= self.received, out)

    def _consume(self, out):
        hop = self._frame()
        if self.start >= 0:
            self.queued.append(hop)
            # Two hops are enough to know the tail taper, even if input ends now.
            if len(self.queued) > 2:
                self._release(out)
        self.start += HOP
        self.index += 1
        self.filled = max(0, self.filled - HOP)
        for a in (self.audio, self.ratios):
            a[:-HOP], a[-HOP:] = a[HOP:], 0.

    def push(self, samples, ratio=None):
        if self.finished:
            raise RuntimeError("Stream already finished")
        x = np.asarray(samples, dtype=np.float32)
        if x.ndim != 1 or not np.isfinite(x).all():
            raise ValueError("Expected a finite mono block")
        if self.control is not None:
            if ratio is not None:
                raise ValueError("Auto already owns the ratio")
            if self.control.strength == 0.:
                return x.copy()
        else:
            ratio = _ratios(ratio, x.shape)
        pos, out = 0, []
        while pos < len(x):
            n = min(len(x) - pos, N - self.filled)
            sl = slice(self.filled, self.filled + n)
            self.audio[sl] = x[pos:pos + n]
            if self.control is None:
                self.ratios[sl] = ratio[pos:pos + n] if ratio.ndim else ratio
            pos += n
            self.filled += n
            self.received += n
            if self.filled == N:
                self._consume(out)
        return np.concatenate(out) if out else np.empty(0)

    def finish(self):
        if self.finished:
            raise RuntimeError("Stream already finished")
        self.finished = True
        if not self.received:
            return np.empty(0)
        out = []
        while self.start < self.received:
            self._consume(out)
        while self.queued:
            self._release(out)
        for start in range(self.start, self.start + self.post.delay, HOP):
            self._post(start, np.zeros((2, HOP)), None, False, out)
        return np.concatenate(out)


def render(samples, sample_rate, *, pitch_ratio=None, control=None):
    """Render a mono vector at full precision before PCM or float32 conversion."""
    proc = Stream(sample_rate, control)
    if callable(pitch_ratio):
        # Every analysis center falls on a hop boundary. Only the final
        # partial window can also request the very last sample of a block.
        out = []
        for i in range(0, len(samples), HOP):
            block = samples[i:i + HOP]
            ratio = pitch_ratio(i / sample_rate)
            if i + len(block) == len(samples) and len(block) > 1:
                ratio = np.full(len(block), _ratios(ratio, ()), dtype=float)
                ratio[-1] = _ratios(pitch_ratio((len(samples) - 1) / sample_rate), ())
            out.append(proc.push(block, ratio))
        return np.concatenate([*out, proc.finish()])
    return np.concatenate((proc.push(samples, pitch_ratio), proc.finish()))
