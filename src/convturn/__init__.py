# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""ConvTurn: offline pitch shifting and scale correction for solo vocals."""

from math import ceil
from numbers import Integral, Real

import numpy as np

from . import _auto, _hybrid, _stream

__all__ = ["pitch_shift", "auto_tune"]
__version__ = "0.3.0"


def _analysis_geometry(sample_rate: int) -> tuple[int, int]:
    # Four overlaps, with at most the 48 kHz reference spacing (23.4375 Hz/bin).
    # Keep the original 2048-point analysis for lower rates.
    hop = 256 * max(2, ceil(int(sample_rate) / 24000))
    return 4 * hop, hop


def _mono(samples: np.ndarray, sample_rate: int) -> np.ndarray:
    if not isinstance(sample_rate, Integral) or not 16000 <= sample_rate <= 96000:
        raise ValueError("sample_rate must be an integer from 16000 to 96000 Hz")
    x = np.asarray(samples)
    if x.ndim not in (1, 2) or (x.ndim == 2 and x.shape[1] != 1):
        raise ValueError("expected a mono array of shape (n,) or (n, 1)")
    if not np.issubdtype(x.dtype, np.floating):
        raise TypeError("expected floating-point audio; normalize integer PCM first")
    x = x.astype(np.float32, copy=False)
    if not np.isfinite(x).all():
        raise ValueError("samples must be finite")
    return x


def pitch_shift(samples: np.ndarray, sample_rate: int, semitones: float) -> np.ndarray:
    """Shift a mono float signal by -12 to +12 semitones, preserving length.

    Positive shifts raise the pitch. Zero runs the resynthesis path.
    Returns float32 audio with the original shape, without peak normalization.
    """
    x = _mono(samples, sample_rate)
    if not isinstance(semitones, Real) or not -12 <= semitones <= 12:
        raise ValueError("semitones must be between -12 and 12")
    if not x.size:
        return x.copy()
    ratio = _hybrid.cents_to_ratio(100.0 * float(semitones))
    if sample_rate in _stream.RATES and .8 <= ratio <= 1.2:
        y = _stream.render(x.reshape(-1), int(sample_rate), pitch_ratio=ratio)
        return y.astype(np.float32).reshape(x.shape)
    size, hop = _analysis_geometry(sample_rate)
    return _hybrid.render(
        x, int(sample_rate), 100.0 * float(semitones), frame_size=size, analysis_hop=hop
    ).reshape(x.shape)


def auto_tune(
    samples: np.ndarray,
    sample_rate: int,
    *,
    key: str = "C",
    scale: str = "chromatic",
    strength: float = 1.0,
    retune_ms: float = 80.0,
) -> np.ndarray:
    """Correct a mono float signal toward a chromatic, major or natural minor scale.

    Use note names such as C, F# or Bb. Strength ranges from 0 (dry) to 1
    (full correction); retune_ms sets the smoothing time constant in ms.
    Returns float32 audio with the original shape and sample count.
    """
    x = _mono(samples, sample_rate)
    size, hop = _analysis_geometry(sample_rate)
    return _auto.auto_tune(
        x, int(sample_rate), key=key, scale=scale, strength=strength, retune_ms=retune_ms,
        frame_size=size, analysis_hop=hop,
    )
