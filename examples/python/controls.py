# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Two ways of shaping the pitch of an entire mono take."""

import numpy as np
from scipy.signal import resample_poly

from convturn import Stream, auto_tune


def pitch_curve(samples, rate):
    """Sweep through +2 and −2 semitones, preserving the mono input shape."""
    samples = np.asarray(samples)
    if samples.ndim not in (1, 2) or (samples.ndim == 2 and samples.shape[1] != 1):
        raise ValueError("expected a mono array of shape (n,) or (n, 1)")
    if not len(samples):
        return samples.astype(np.float32)
    stream = Stream()
    sr, hop = stream.sample_rate, stream.block_size
    x = resample_poly(samples.reshape(-1).astype(float), sr, rate)
    y = np.empty_like(x)
    for start in range(0, len(x), hop):
        block = x[start : start + hop]
        size = len(block)
        # Advance the curve by sample, including across block boundaries.
        phase = (start + np.arange(hop)) / max(1, len(x) - 1)
        semitones = 2.0 * np.sin(2.0 * np.pi * phase)
        ratio = np.exp2(semitones / 12.0)
        result = stream.process(np.pad(block, (0, hop - size)), ratio)
        y[start : start + size] = result[:size]
    output = resample_poly(y, rate, sr)[: len(samples)].astype(np.float32)
    return output.reshape(samples.shape)


def c_major(samples, rate):
    """Tune toward C major using a slower, partial correction."""
    return auto_tune(
        samples, rate, mode="singing", key="C", scale="major", strength=0.7, retune_ms=40.0
    )
