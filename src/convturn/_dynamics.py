# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Output-side phase and amplitude control for tracked vocal partials."""

from __future__ import annotations

from dataclasses import replace
from math import pi, remainder, sqrt, tau
from statistics import median
from typing import TYPE_CHECKING

import numpy as np

from . import _amplitude
from ._stft import FrameContext

if TYPE_CHECKING:
    from ._hybrid import IFSpectralPeakKernelResidualHybridProcessor, PartialCandidate, PartialTrack


_LOW, _HIGH = 1200., 2600.
_MAX_ROTATION = pi / 6


def _family(nodes, grid, bin_hz):
    """Find consecutive, unambiguous orders that can anchor a common phase."""
    if not grid or grid < 4 * bin_hz:
        return {}
    orders = {}
    for obs in nodes.values():
        if not _LOW <= obs.f_src_hz < _HIGH or obs.kernel_fit_score < .80:
            continue
        k = round(obs.f_src_hz / grid)
        if k > 0 and abs(obs.f_src_hz / grid - k) <= .15:
            orders[k] = obs if k not in orders else None
    valid = {k for k, obs in orders.items() if obs is not None}
    runs = {i for k in valid if k - 1 in valid and k + 1 in valid
            for i in (k - 1, k, k + 1)}
    return {orders[k].track_id: (k, orders[k]) for k in runs}


def _falling_group(votes, grid, bin_hz):
    """Require three independent falling orders within four grid spacings."""
    if not grid or grid < 5 * bin_hz:
        return set()
    orders = {}
    for key, hz in votes.items():
        k = round(hz / grid)
        if k > 0 and abs(hz / grid - k) <= .2:
            orders[k] = key if k not in orders else None
    valid = sorted(k for k, key in orders.items() if key is not None)
    return {orders[k] for a, b, c in zip(valid, valid[1:], valid[2:])
            if c - a <= 4 for k in (a, b, c)}


class PartialDynamics:
    """Per-channel carrier state. Never feed output corrections back into tracking."""

    def __init__(self):
        self.previous_ratio: float | None = None
        self.moving = False
        self.origins: dict[int, float] = {}
        self.misses: dict[int, tuple[float, float]] = {}
        self.spacing: float | None = None
        self.displacement = 0.
        self.orders: dict[int, int] = {}
        self.offsets: dict[int, float] = {}
        self.caps: dict[int, float] = {}

    def _advance_family(self, group, grid, interval, hop, rate):
        """Accumulate only the extra displacement due to shifting."""
        hz = median(c.f_src_hz / k for k, c in group.values()) if group else grid
        orders = {key: k for key, (k, _) in group.items()}
        continuous = False
        self.clock_event = "reset"
        if hz and self.spacing:
            scale = hz / self.spacing
            continuous = abs(scale - 1) < .08
            if continuous:
                self.clock_event = "same"
            if not continuous and self.moving:
                # Keep k * displacement invariant when the same tracks support
                # an octave re-indexing. A lone track is insufficient evidence.
                for factor in (.5, 2.):
                    if abs(scale / factor - 1) >= .08:
                        continue
                    shared = orders.keys() & self.orders.keys()
                    if len(shared) >= 2 and all(orders[i] * factor == self.orders[i] for i in shared):
                        self.displacement *= factor
                        continuous = True
                        self.clock_event = "octave"
        if continuous:
            step = tau * (interval - 1) * hz * hop / rate
            self.displacement = remainder(self.displacement + step, tau)
        else:
            self.displacement = 0.
        self.spacing, self.orders = hz, orders

    def _rotate(self, track, group, size):
        key = track.track_id
        offset = self.offsets.get(key, 0.)
        if key in group:
            order, obs = group[key]
            source = obs.phase_src_est + obs.omega_src * (size / 2)
            output = track.phase_out + track.omega_out * (size / 2)
            error = remainder(source + order * self.displacement - output - offset, tau)
            offset = remainder(offset + max(-_MAX_ROTATION, min(_MAX_ROTATION, error)), tau)
            self.offsets[key] = offset
        elif not _LOW <= track.f_src_hz < _HIGH:
            offset -= max(-_MAX_ROTATION, min(_MAX_ROTATION, offset))
            if offset:
                self.offsets[key] = offset
            else:
                self.offsets.pop(key, None)
        return offset

    def _retune_misses(self, tracks, ratio, dr, hop, size):
        """Keep the output clock running even during a silent identity hold."""
        adjusted = {}
        current = {}
        for track in tracks:
            key = track.track_id
            phase, prior = self.misses.get(key, (0., 0.))
            if not prior and not phase and not (track.miss_count and dr):
                continue
            diff = track.omega_src * ratio - track.omega_out if track.miss_count else 0.
            phase = remainder(phase + (prior + diff) * hop / 2, tau)
            if diff or phase:
                current[key] = phase, diff
                adjusted[key] = replace(
                    track, omega_out=track.omega_out + diff, f_out_hz=track.f_src_hz * ratio,
                    phase_out=track.phase_out + phase - diff * size / 2,
                )
        self.misses = current
        return adjusted

    def _release(self, middle, nodes, magnitude, grid, full, window, bin_hz, decay):
        # A wide main lobe can look weak in its central bin. Use its local
        # energy as a second estimate before limiting a tracked amplitude.
        norm = 2 / sqrt(len(window) * float(np.sum(window ** 2)))
        votes, levels = {}, {}
        for track, gain in middle:
            if not _LOW <= track.f_src_hz < _HIGH:
                continue
            key = track.track_id
            level = track.amplitude_smooth * track.render_weight_smooth * gain
            if key in nodes:
                obs = nodes[key]
                k = obs.peak_bin
                bins = magnitude[k - 2:k + 3]
                limit = max(obs.amplitude, sqrt(float(bins @ bins)) * norm)
                if full and track.age >= 3 and level > sqrt(2) * limit:
                    votes[key] = track.f_src_hz
            elif key in self.caps:
                limit = self.caps[key] * decay ** 2
            else:
                continue
            if level > limit:
                levels[key] = track, gain, level, limit
        group = _falling_group(votes, grid, bin_hz)
        # Losing a neighbour must not release a ceiling prematurely.
        self.caps = {k: v[3] for k, v in levels.items() if k in group or k in self.caps}
        for key, limit in self.caps.items():
            track, gain, level, _ = levels[key]
            yield track, gain * (1 - limit / level)

    def apply(
        self, renderer: IFSpectralPeakKernelResidualHybridProcessor, ch: int, ctx: FrameContext,
        frame: np.ndarray, samples: np.ndarray, window64: np.ndarray, magnitude: np.ndarray,
        candidates: list[PartialCandidate], voices: list[tuple[PartialTrack, float]],
        output: np.ndarray,
    ) -> None:
        """Update a harmonic frame after the residual has used its original carriers."""
        rate = ctx.sample_rate
        size, hop = ctx.stft.frame_size, ctx.stft.analysis_hop
        window = ctx.stft.analysis_window
        full = ctx.valid_input_length == size
        bin_hz = rate / size
        ratio = renderer.pitch_ratio
        dr = 0. if self.previous_ratio is None else ratio - self.previous_ratio
        self.previous_ratio = ratio
        self.moving |= dr != 0.
        tracks = renderer.tracks_by_channel[ch]
        adjusted = self._retune_misses(tracks, ratio, dr, hop, size)

        def tone(track, gain, phase, win):
            return renderer._oscillator(track, samples, win, rate / 2, gain, phase)

        def retuned_delta(original, track, gain):
            return (tone(track, gain, track.phase_out, window64)
                    - tone(original, gain, original.phase_out, window64))

        # The padded preview has no reliable envelope or harmonic grid yet.
        # A moving control still advances held carriers across missed peaks.
        if renderer.preview:
            if adjusted:
                delta = np.zeros(size)
                for original, gain in voices:
                    track = adjusted.get(original.track_id)
                    if track is not None:
                        delta += retuned_delta(original, track, gain)
                output += delta
            return

        nodes = {c.track_id: c for c in candidates if c.track_id is not None}
        grid = renderer.prev_guided_f0_by_channel[ch]
        stable = renderer.guided_f0_stable_frames_by_channel[ch] >= 3
        group = _family(nodes, grid, bin_hz) if full and stable else {}
        self._advance_family(group, grid, ratio - dr / 2, hop, rate)
        self.offsets = {t.track_id: self.offsets[t.track_id] for t in tracks if t.track_id in self.offsets}

        vocal = renderer.vocal
        if vocal is not None:
            vocal.prepare(renderer, ctx, nodes, adjusted, self.origins, dr)

        origins, low, middle = {}, {}, []
        delta = np.zeros(size)
        for original, gain in voices:
            key = original.track_id
            track = adjusted.get(key, original)
            hz = track.f_src_hz
            if _LOW <= hz < _HIGH or key in self.offsets:
                middle.append((track, gain))
            if 65 <= hz < _LOW:
                # IF describes the interval ending at this centre. With linear
                # ratio nodes, integrate mean(r) * IF instead of r[right] * IF.
                anchor = self.origins.get(key, track.omega_out)
                if dr and key in self.origins:
                    anchor = remainder(anchor + dr * track.omega_src, 2 * tau / hop)
                origins[key] = anchor
                if anchor != track.omega_out:
                    phase = track.phase_out + (track.omega_out - anchor) * hop / 2
                    delta += min(1., (_LOW - hz) / 200) * (
                        tone(track, gain, phase, window64)
                        - tone(track, gain, track.phase_out, window64)
                    )
                level = track.amplitude_smooth * track.render_weight_smooth * gain
                if not track.miss_count and level > 0 and 0 < track.f_out_hz < rate / 2:
                    low[key] = track, level
            if track is not original:
                delta += retuned_delta(original, track, gain)
        self.origins = origins
        output += delta

        measured = {}
        if full and low:
            measured = _amplitude.fit(frame, nodes, low, rate, window)
            for key, (slope, center) in measured.items():
                track, level = low[key]
                phase = track.phase_out + (track.omega_out - origins[key]) * hop / 2
                scale = renderer.amplitude_gain * track.envelope_gain_smooth
                scale *= min(1., (_LOW - track.f_src_hz) / 200)
                fitted = center * (1 + _amplitude.shape(slope, track.f_src_hz, size))
                output += window * (.5 * scale * (fitted - level)) * np.cos(
                    phase + track.omega_out * samples
                )

        if vocal is not None:
            vocal.anchor_family(self, voices, adjusted, low, measured)

        for track, gain in middle:
            offset = self._rotate(track, group, size)
            if offset and track.f_src_hz > 1000:
                share = min(1., (track.f_src_hz - 1000) / 200)
                output += tone(track, gain * share, track.phase_out + offset, window)
                output -= tone(track, gain * share, track.phase_out, window)
        for track, gain in self._release(middle, nodes, magnitude, grid, full, window,
                                         bin_hz, renderer.tracking.death_decay):
            phase = track.phase_out + self.offsets.get(track.track_id, 0.)
            output -= tone(track, gain, phase, window)
        if vocal is not None:
            vocal.caps = self.caps
