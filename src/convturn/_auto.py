# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Monophonic note correction for the frame-based hybrid pitch shifter."""

from __future__ import annotations

import math

import numpy as np

from . import _stream
from ._boundary import Boundary
from ._hybrid import make_processor
from ._stft import FrameContext, STFTConfig, process_samples


SCALES = {
    "chromatic": tuple(range(12)),
    "major": (0, 2, 4, 5, 7, 9, 11),
    "minor": (0, 2, 3, 5, 7, 8, 10),
}
ROOTS = {
    "C": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3, "E": 4,
    "F": 5, "F#": 6, "Gb": 6, "G": 7, "G#": 8, "Ab": 8, "A": 9,
    "A#": 10, "Bb": 10, "B": 11,
}


class NoteCorrection:
    def __init__(self, key: str, scale: str, strength: float, retune_ms: float,
                 hop_seconds: float):
        if key not in ROOTS or scale not in SCALES:
            raise ValueError("Unknown key or scale")
        if not 0 <= strength <= 1:
            raise ValueError("strength must be in [0, 1]")
        if not math.isfinite(retune_ms) or retune_ms < 0:
            raise ValueError("retune_ms must be finite and nonnegative")
        self.notes = tuple(n for n in range(128) if (n - ROOTS[key]) % 12 in SCALES[scale])
        self.strength = strength
        self.alpha = -math.expm1(-1000 * hop_seconds / retune_ms) if retune_ms else 1.0
        self.target: int | None = None
        self.cents = 0.0

    def update(self, f0: float | None) -> float:
        if f0 is None:
            self.target = None
            self.cents = 0.0
            return 0.0
        midi = 69 + 12 * math.log2(f0 / 440)
        nearest = min(self.notes, key=lambda note: abs(midi - note))
        # Keep the previous note for 10 cents beyond the midpoint.
        if self.target is None or abs(midi - nearest) + 0.20 < abs(midi - self.target):
            self.target = nearest
        desired = 100 * (self.target - midi) * self.strength
        self.cents += self.alpha * (desired - self.cents)
        return self.cents


def auto_tune(samples: np.ndarray, sample_rate: int, *, key: str = "C",
              scale: str = "chromatic", strength: float = 1.0, retune_ms: float = 80.0,
              frame_size: int = 2048, analysis_hop: int = 512,
              analysis_window: str = "hann", synthesis_window: str | None = None,
              harmonic_texture: bool = True, texture_mix: float = 1.0,
              limit_frame_peak: bool = False, enable_gh: bool = True) -> np.ndarray:
    """Correct mono float audio. Return the original shape and sample count."""
    x = np.asarray(samples, dtype=np.float32)
    if x.ndim not in (1, 2) or (x.ndim == 2 and x.shape[1] != 1):
        raise ValueError("auto_tune requires a mono vocal")
    if sample_rate <= 0 or not 0 < analysis_hop <= frame_size // 2:
        raise ValueError("auto_tune requires sample_rate > 0 and hop <= half a frame")
    control = NoteCorrection(key, scale, strength, retune_ms, analysis_hop / sample_rate)
    if not x.size or strength == 0:
        return x.copy()
    if (sample_rate in _stream.RATES and (frame_size, analysis_hop) == (2048, 512)
            and analysis_window == "hann" and synthesis_window in (None, "hann")
            and harmonic_texture and texture_mix == 1.0 and not limit_frame_peak and enable_gh):
        y = _stream.render(x.reshape(-1), sample_rate, control=control)
        return y.astype(np.float32).reshape(x.shape)
    stft = STFTConfig(frame_size, analysis_hop, analysis_hop, analysis_window, synthesis_window)
    renderer = make_processor(
        stft, cents=0, enable_harmonic_texture=harmonic_texture,
        harmonic_texture_mix=texture_mix, limit_frame_peak=limit_frame_peak,
        pitch_control=control.update, harmonic_f0_max_hz=1000.0,
        enable_gh=enable_gh,
    )
    # Include preceding overlapping windows at the first real sample.
    pad = ((frame_size - 1) // analysis_hop) * analysis_hop
    renderer.input_prefix = pad
    boundary = Boundary(stft)
    padded = np.pad(x.reshape(-1), (pad, 0))

    def process(frame: np.ndarray, ctx: FrameContext) -> np.ndarray:
        wet = renderer(frame, ctx)
        # Even dry frames advance tracks and analysis phases for the next note.
        return boundary.select(renderer.observations, frame, ctx, wet, control.target is None)

    y = process_samples(padded, sample_rate, stft, process)
    return y[pad:].reshape(x.shape)
