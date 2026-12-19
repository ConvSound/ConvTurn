# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Estimate amplitude changes within a frame for resolved low partials."""
from __future__ import annotations

from collections.abc import Container, Mapping
from functools import lru_cache
from typing import TYPE_CHECKING

import numpy as np

if TYPE_CHECKING:
    from ._hybrid import PartialCandidate


@lru_cache(maxsize=3)
def _coordinates(frame_size: int) -> tuple[np.ndarray, np.ndarray]:
    """Frame-start sample indices and window-centered time in quarter frames."""
    samples = np.arange(frame_size, dtype=float)
    time = (samples - frame_size // 2) / (frame_size / 4)
    samples.flags.writeable = time.flags.writeable = False
    return samples, time


def fit(
    frame_1d: np.ndarray,
    nodes: Mapping[int, PartialCandidate],
    voices: Container[int],
    sample_rate: int,
    window: np.ndarray,
) -> dict[int, tuple[float, float]]:
    """Return relative slope and center amplitude by track for a windowed frame.

    Fit nearby observations jointly so a stronger neighbor can explain its
    own energy. Only rendered partials separated by at least three bins
    receive an adjustment.
    """
    frame_size = len(window)
    guard = 3 * sample_rate / frame_size
    ids = [k for k, c in nodes.items() if c.f_src_hz < 1200 + guard]
    frequencies = np.array([nodes[k].f_src_hz for k in ids])
    eligible = [
        i for i, k in enumerate(ids)
        if k in voices and np.count_nonzero(abs(frequencies - frequencies[i]) < guard) == 1
    ]
    if not eligible:
        return {}

    samples, time = _coordinates(frame_size)
    phase = np.array([nodes[k].phase_src_est + nodes[k].omega_src * samples for k in ids])
    carriers = window * np.vstack((np.cos(phase), np.sin(phase)))
    design = np.vstack((carriers, carriers * time))
    gram = design @ design.T
    # The Gram eigenvalues are the squared singular values of the design.
    eigen = np.linalg.eigvalsh(gram)
    if eigen[0] <= eigen[-1] / 100**2:
        return {}

    # Fit quadrature terms to absorb phase errors, retaining only the
    # in-phase coefficients for amplitude in each candidate's phase frame.
    center, _, rate, _ = np.split(np.linalg.solve(gram, design @ frame_1d), 4)
    result = {}
    for i in eligible:
        if center[i] > 0:
            observed = nodes[ids[i]].amplitude
            result[ids[i]] = (rate[i] / max(center[i], observed), min(center[i], observed))
    return result


def shape(slope: float, f_src_hz: float, frame_size: int) -> np.ndarray:
    """Bound the relative amplitude ramp and fade it out between 1 and 1.2 kHz."""
    _, time = _coordinates(frame_size)
    return np.clip(slope * time, -1.0, 1.0) * min(1.0, (1200 - f_src_hz) / 200)
