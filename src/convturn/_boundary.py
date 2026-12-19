# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Phase alignment at Auto's transitions between corrected and dry frames."""

from __future__ import annotations

from typing import TYPE_CHECKING

import numpy as np

from ._stft import FrameContext, STFTConfig

if TYPE_CHECKING:
    from ._hybrid import PartialCandidate


def _regions(nodes: dict[int, PartialCandidate], live: set[int], ctx: FrameContext) -> list[slice]:
    """Select isolated peaks on tracks that survived the dry transition."""
    size = ctx.stft.frame_size
    spacing = 3 * ctx.sample_rate / size
    frequencies = np.array([c.f_src_hz for c in nodes.values()])
    selected = set()
    for key in live:
        c = nodes[key]
        if (65 <= c.f_src_hz < 3500
                and np.count_nonzero(abs(frequencies - c.f_src_hz) < spacing) == 1):
            selected.add(c.peak_bin)

    # Keep each five-bin lobe on its side of the midpoint, including when
    # the neighbouring peak is ineligible. Exclude DC and Nyquist.
    peaks = sorted({c.peak_bin for c in nodes.values()})
    regions = []
    for i, p in enumerate(peaks):
        if p in selected:
            start = max(1, p - 2, (p + peaks[i - 1]) // 2 + 1 if i else 1)
            end = min(size // 2, p + 3)
            if i + 1 < len(peaks):
                end = min(end, (p + peaks[i + 1]) // 2 + 1)
            regions.append(slice(start, end))
    return regions


def _rotation(a: np.ndarray, b: np.ndarray, dry: np.ndarray) -> float:
    """Smallest rotation of b toward a that restores dry power, if feasible."""
    cross = np.vdot(b, a)
    needed = (np.vdot(dry, dry).real - np.vdot(a, a).real - np.vdot(b, b).real) / 2
    if needed <= cross.real or abs(cross) < 1e-18:
        return 0.0
    phase = np.angle(cross)
    remaining = np.arccos(np.clip(needed / abs(cross), -1.0, 1.0))
    return np.sign(phase) * max(0.0, abs(phase) - remaining)


def _align(samples: np.ndarray, raw: np.ndarray, regions: list[slice],
           overlap: np.ndarray, stft: STFTConfig) -> np.ndarray:
    # Estimate power only where the two sides overlap. Apply each rotation
    # to the original analysis frame so the synthesis window is applied once.
    out, dry, weight = overlap
    incoming = samples * stft.synthesis_window
    reference = dry + raw * stft.synthesis_window
    taper = weight * stft.ola_norm_window
    a, b, target = np.fft.rfft(taper * np.stack((out, incoming, reference)))
    spectrum = None
    for band in regions:
        angle = _rotation(a[band], b[band], target[band])
        if angle:
            if spectrum is None:
                spectrum = np.fft.rfft(samples.astype(float))
            spectrum[band] *= np.exp(1j * angle)
    if spectrum is None:
        return samples
    return np.fft.irfft(spectrum, n=len(samples)).astype(samples.dtype)


class Boundary:
    """Bridge both sides of a dry gap using only uncommitted overlap.

    The renderer keeps tracking during the gap. Corrections affect the
    outgoing audio only and leave the oscillator and note states unchanged.
    """

    def __init__(self, stft: STFTConfig):
        self._pending = np.zeros((3, stft.frame_size))
        self._live: set[int] = set()
        self._last: tuple[np.ndarray, np.ndarray, list[slice]] | None = None
        self._gap = 0
        hop = stft.synthesis_hop
        t = np.arange(stft.frame_size - hop) / hop
        self._ramp = 0.5 - 0.5 * np.cos(np.pi * np.clip(t - 0.5, 0.0, 1.0))

    def select(self, observations: list[PartialCandidate], frame: np.ndarray,
               ctx: FrameContext, wet: np.ndarray, dry: bool) -> np.ndarray:
        """Return one mono frame for the normal synthesis window and overlap-add."""
        stft = ctx.stft
        hop = stft.synthesis_hop
        raw = frame[:, 0]
        nodes = {c.track_id: c for c in observations if c.track_id is not None}
        if dry:
            self._live.intersection_update(nodes)
            self._gap += 1
            if self._gap * hop >= stft.frame_size:
                self._live.clear()
            bands = _regions(nodes, self._live, ctx) if self._live else []
            chosen = _align(raw, raw, bands, self._pending, stft) if bands else raw
            self._last = (raw.copy(), chosen.copy(), bands) if bands else None
        else:
            self._live = set(nodes)
            self._gap = 0
            chosen = wet[:, 0]

        # Maintain the forward predictor separately from the return correction.
        self._pending[0] += chosen * stft.synthesis_window
        self._pending[1] += raw * stft.synthesis_window
        self._pending[2] += stft.ola_norm_window
        self._pending[:, :-hop] = self._pending[:, hop:]
        self._pending[:, -hop:] = 0.0

        if not dry and self._last is not None:
            previous, aligned, bands = self._last
            self._last = None
            # Place the first wet frame in the last dry frame's coordinates.
            right = np.zeros_like(self._pending)
            window = stft.synthesis_window
            right[0, hop:] = (chosen * window)[:-hop]
            right[1, hop:] = (raw * window)[:-hop]
            right[2, hop:] = stft.ola_norm_window[:-hop]
            revised = _align(aligned, previous, bands, right, stft)
            # The first hop is already committed. Inject only the tapered
            # difference in the overlap through the new frame's synthesis window.
            delta = (revised - aligned)[hop:] * window[hop:] * self._ramp
            w = window[:-hop]
            chosen = chosen.copy()
            chosen[:-hop] += np.divide(delta, w, out=np.zeros_like(delta), where=w > 0)

        return chosen[:, None]
