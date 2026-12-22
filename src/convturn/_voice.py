# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Connect the mono oscillator bank, spectral groups and transient processing."""

from __future__ import annotations

from dataclasses import dataclass, replace
from math import remainder, tau

import numpy as np

from . import _amplitude
from ._excitation import Excitation, observe
from ._support import Support
from ._transport import HOP, N, Low, High

_SAMPLES = np.arange(N, dtype=float)


@dataclass
class _Link:
    root: int
    order: int
    offset: float


def _displacement(c, track, lean=0.):
    return remainder((track.phase_out - c.phase_src_est)
                     + (track.omega_out - c.omega_src) * (N / 2) + lean, tau)


class Voice:
    """Output-only adjustments. Analysis and Auto always see the original input."""

    def __init__(self, sr, control):
        self.sr = sr
        self.control = control
        self.layer = Excitation(sr)
        self.low = Low(sr)
        self.high = High(sr)
        self.support = Support(sr, self.low.f)
        self.reference = None
        self.anchor = None
        self.gap = 0
        self.bias = {}
        self.links = {}
        self.targets = {}

    def prepare(self, renderer, ctx, nodes, adjusted, origins, dr):
        """Re-anchor low carriers only on a supported return from a full dry gap."""
        self.pitch_ratio = renderer.pitch_ratio
        self.residual_config = renderer.residual_config
        self.residual_mix = renderer.residual_mix
        self.amplitude_gain = renderer.amplitude_gain
        self.tracks_by_channel = renderer.tracks_by_channel
        self.prev_guided_f0_by_channel = renderer.prev_guided_f0_by_channel
        self.guided_f0_stable_frames_by_channel = renderer.guided_f0_stable_frames_by_channel
        self.observations = renderer.observations
        self.full_window = ctx.valid_input_length == N
        self.dry = self.control is not None and self.control.target is None
        for group in (self.low, self.high):
            group.last, group.current = self.reference, None

        overlap = N // HOP
        restart = (not self.dry and self.gap == overlap and self.full_window
                   and self.low.prepare(self.layer.current_spectrum,
                                        self.prev_guided_f0_by_channel[0] or 0.))
        self.gap = min(self.gap + 1, overlap) if self.dry else 0
        if self.gap == overlap:
            self.bias.clear()
        if not (restart or self.bias):
            return
        live = {}
        for original in self.tracks_by_channel[0]:
            key = original.track_id
            tr = adjusted.get(key, original)
            if tr.f_src_hz >= 1200.:
                continue
            if restart and not tr.miss_count and 65. <= tr.f_src_hz < 1000. and key in nodes:
                c = nodes[key]
                origin = origins.get(key, tr.omega_out)
                if dr and key in origins:
                    origin = remainder(origin + dr * tr.omega_src, 2 * tau / HOP)
                src = c.phase_src_est + c.omega_src * (N / 2)
                lean = (tr.omega_out - origin) * (HOP / 2)
                old = tr.phase_out + tr.omega_out * (N / 2) + lean
                shift = (self.pitch_ratio - 1.) * c.omega_src * (HOP / 2)
                self.bias[key] = remainder(src + shift - old, tau)
            offset = self.bias.get(key, 0.)
            if offset:
                live[key] = offset
                taper = min(1., (1200. - tr.f_src_hz) / 200.)
                adjusted[key] = replace(tr, phase_out=tr.phase_out + taper * offset)
        self.bias = live

    def anchor_family(self, state, voices, adjusted, low, measured):
        """Use the first reliable fundamental to start the shared phase clock."""
        self.rendered = {tr.track_id: adjusted.get(tr.track_id, tr) for tr, _ in voices}
        self.gains = {tr.track_id: g for tr, g in voices if 65. <= tr.f_src_hz < 1200.}
        self.voices, self.measured = low, measured
        self.first, self.offsets = state.origins, state.offsets
        self.clock_event, self.spacing = state.clock_event, state.spacing
        if self.clock_event == "reset":
            self.anchor = None
        self.observation = observe(self)
        grid, hz, _, stable = self.observation
        self.displacement = state.displacement
        if not hz or stable < 1:
            return
        for c in self.observations:
            key = c.track_id
            if (abs(c.f_src_hz / grid - 1.) < .12 and c.kernel_fit_score >= .65
                    and key in low and 65. <= low[key][0].f_src_hz < 1000.):
                if self.anchor is None:
                    tr = low[key][0]
                    lean = (tr.omega_out - self.first[key]) * HOP / 2
                    self.anchor = key
                    state.displacement = self.displacement = _displacement(c, tr, lean)
                break
        else:
            return
        if grid < 4 * self.sr / N:
            return
        # Set a new partial's initial angle before the normal per-hop slew limit.
        orders = {}
        for c in self.observations:
            tr = self.rendered.get(c.track_id)
            if tr is None or not 1200. <= tr.f_src_hz < 2600.:
                continue
            k = round(c.f_src_hz / grid)
            if k > 0 and abs(c.f_src_hz / grid - k) <= .15:
                orders[k] = c if k not in orders else None
        for k, c in orders.items():
            if c is not None:
                tr = self.rendered[c.track_id]
                if tr.age == 1 and not tr.miss_count:
                    self.offsets[c.track_id] = remainder(k * self.displacement - _displacement(c, tr), tau)

    def members(self, early):
        """Return unique, resolved low orders with a measured fundamental."""
        grid = self.observation[0]
        if not self.full_window or not 4 * self.sr / N <= grid <= 220.:
            return {}
        cells, counts = {}, {}
        for c in self.observations:
            if c.track_id not in self.voices:
                continue
            k = round(c.f_src_hz / grid)
            if 1 <= k <= 5 and abs(c.f_src_hz / grid - k) < .15 and c.f_src_hz < 1000.:
                counts[k] = counts.get(k, 0) + 1
                if c.kernel_fit_score >= .65 or (early and k > 1 and self.rendered[c.track_id].age == 1):
                    cells[k] = c if k not in cells else None
        if not cells.get(1):
            return {}
        return {k: c for k, c in cells.items() if c is not None
                and (c.kernel_fit_score >= .65 or counts[k] == 1)}

    def _phase(self, tr):
        return tr.phase_out + (tr.omega_out - self.first[tr.track_id]) * HOP / 2

    def _relative(self, c):
        tr = self.rendered[c.track_id]
        return remainder(self._phase(tr) - c.phase_src_est + (tr.omega_out - c.omega_src) * N / 2, tau)

    def _link(self, ctx, parts):
        if self.dry:
            self.links.clear()
            return
        cells = self.members(True)
        previous, self.targets = self.targets, {}
        live = {t.track_id for t in self.tracks_by_channel[0] if 65. <= t.f_src_hz < 1200.}
        self.links = {k: v for k, v in self.links.items() if k in live}
        if len(cells) > 1:
            root = cells[1].track_id
            base = self._relative(cells[1])
            if root in self.links:
                base += self.links[root].offset
            for order, c in cells.items():
                if order == 1:
                    continue
                key = c.track_id
                label = key, root, order
                target = remainder(order * base - self._relative(c), tau)
                self.targets[label] = target
                old = self.links.get(key)
                offset = old.offset if old else 0.
                # Follow a continuously observed relative phase immediately.
                # Limit only the alignment of an existing oscillator to a new family.
                if old is not None and label in previous:
                    offset = remainder(offset + remainder(target - previous[label], tau), tau)
                if self.rendered[key].age == 1:
                    offset = target
                else:
                    step = max(-.12, min(.12, remainder(target - offset, tau)))
                    offset = remainder(offset + step, tau)
                self.links[key] = _Link(root, order, offset)
        w = np.asarray(ctx.stft.analysis_window, dtype=float)
        for key in sorted(self.links.keys() & self.gains.keys()):
            tr = self.rendered[key]
            level = tr.amplitude_smooth * tr.render_weight_smooth * self.gains[key]
            if key in self.measured:
                slope, center = self.measured[key]
                level += .5 * (center * (1. + _amplitude.shape(slope, tr.f_src_hz, N)) - level)
            taper = min(1., (1200. - tr.f_src_hz) / 200.)
            amp = w * self.amplitude_gain * tr.envelope_gain_smooth * taper * level
            phase = self._phase(tr) + tr.omega_out * _SAMPLES
            parts.harmonic_output[:, 0] += amp * (np.cos(phase + self.links[key].offset) - np.cos(phase))

    def process(self, frame, ctx, parts):
        self.layer.inspect(self, parts, ctx)
        self.extra = self.layer.step(frame[:, 0], parts, self.observation)[0]
        self._link(ctx, parts)
        grid = self.observation[0] if self.full_window and not self.dry else None
        z = self.layer.current_spectrum
        harmonic = parts.harmonic_output[:, 0]
        wet = harmonic + parts.residual_output[:, 0]
        self.low_delta = self.low.frame(z, wet + self.extra, grid, self.pitch_ratio, harmonic)
        self.extra = self.extra + self.low_delta
        self.low.was_dry = self.dry
        self.support.apply(self, frame[:, 0], ctx, parts)
        available = grid if self.low.weight <= 0. else None
        change = self.high.move(z, wet + self.extra, available, self.pitch_ratio)
        if available and self.high.weight > 0.:
            self.extra = self.extra + change
        prior = self.reference
        self.reference = self.low.current or self.high.current
        if self.reference is not None and prior is not None:
            self.reference.has_interval = abs(self.reference.clock[1] / prior.clock[1] - 1.) <= .08
        return wet.astype(np.float32)[:, None]
