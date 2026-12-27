# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Harmonic grid selection and oscillator continuity on slow pitch changes."""
import unittest
from unittest.mock import patch

import numpy as np

from convturn import _hybrid as hybrid, auto_tune, pitch_shift
from convturn._stft import STFTConfig


RATE = 44100


def partial(hz, order, amplitude=0.2):
    source_bin = hz * 2048 / RATE
    shifted = hz * 2 ** (1 / 12)
    return hybrid.PartialCandidate(
        peak_bin=round(source_bin), b_src=source_bin, f_src_hz=hz, f_out_hz=shifted,
        omega_src=2*np.pi*hz/RATE, omega_out=2*np.pi*shifted/RATE,
        amplitude=amplitude, phase_src_est=0.0, confidence=1.0, prominence_db=30.0,
        kernel_fit_score=1.0, harmonic_error_cents=0.0, harmonic_grid_score=1.0,
        harmonic_index=order, proposal_kind="observed", family_support=1.0,
        track_support=1.0, structure_weight=1.0, contrast_weight=1.0,
        contrast_gain=1.0, render_weight=1.0, subtract_weight=1.0,
        harmonic_weight=1.0, envelope_gain=1.0, render_availability=1.0,
    )


class HarmonicTrackingTests(unittest.TestCase):
    def test_grid_tie_and_evidence_for_a_lower_fundamental(self):
        # Both 261 and 87 Hz explain the three peaks. A strong peak at 87
        # should change the decision, while a faint one should not.
        gate = hybrid.PeakKernelHarmonicGateConfig()
        for level in (1.0, 0.01):
            for extra, expected in ((0.0, 261), (0.04, 261), (0.2, 87)):
                with self.subTest(level=level, extra=extra):
                    peaks = [partial(261*h, h, level*a)
                             for h, a in enumerate((0.3, 0.7, 0.2), 1)]
                    if extra:
                        peaks.append(partial(87, 1, level*extra))
                    f0, _ = hybrid._estimate_frame_f0_from_candidates(peaks, gate)
                    self.assertEqual(f0, expected)

    def test_fixed_shift_can_select_a_high_sung_fundamental(self):
        t = np.arange(2048 + 8*512) / RATE
        x = sum(0.2/h * np.cos(2*np.pi*523*h*t) for h in (1, 2, 3))
        grids = []
        estimate = hybrid._estimate_frame_f0_from_candidates

        def observe(candidates, gate):
            f0, confidence = estimate(candidates, gate)
            if f0 is not None:
                grids.append(f0)
            return f0, confidence

        with patch.object(hybrid, "_estimate_frame_f0_from_candidates", observe):
            hybrid.render(x, RATE, cents=100)
        self.assertTrue(grids)
        self.assertAlmostEqual(np.median(grids), 523, delta=2)

    def test_order_change_requires_a_close_frequency_match(self):
        proc = hybrid.make_processor(STFTConfig(2048, 512), cents=100)
        track = proc._create_track(partial(520, 2))
        # Both rejected peaks are within the normal 80-cent tracking gate.
        for hz, order, expected in ((521, 6, True), (532, 6, False),
                                    (536, 3, False), (536, 4, True)):
            with self.subTest(hz=hz, order=order):
                matches, _, _ = hybrid._match_candidates_to_tracks(
                    [partial(hz, order)], [track], proc.tracking,
                )
                self.assertEqual(matches, [(0, 0)] if expected else [])

    def test_linear_glide_phase_at_window_centers(self):
        stft = STFTConfig(2048, 512)
        proc = hybrid.make_processor(stft, cents=100, track_birth_fade_frames=1)
        proc._ensure_track_state(1)
        n = np.arange(stft.frame_size, dtype=float)
        window = stft.analysis_window.astype(float)
        center = stft.frame_size // 2
        first = partial(520, 2)
        for i in range(6):
            peak = partial(520 + 3*i, 2)
            frame = proc._advance_tracks_and_render([peak], 0, n, window, RATE)
            # A linear glide integrates exactly at its mean frequency.
            elapsed = i * stft.synthesis_hop
            phase = first.omega_out*center + (first.omega_out + peak.omega_out)*elapsed/2
            self.assertAlmostEqual(frame[center], peak.amplitude*np.cos(phase), places=9)

    def test_constant_level_glide_avoids_dropouts(self):
        t = np.arange(round(0.42 * RATE)) / RATE
        phase = 2 * np.pi * (260*t + 12*t**2)
        x = 0.15*np.cos(phase) + 0.21*np.cos(2*phase) + 0.08*np.cos(3*phase)
        for mode, y in (("pitch", pitch_shift(x, RATE, 1)), ("auto", auto_tune(x, RATE))):
            with self.subTest(mode=mode):
                # Ignore startup and boundary padding. Compare overlapping 23 ms windows.
                frames = np.lib.stride_tricks.sliding_window_view(y, 1024)[::256][12:-6]
                rms = np.sqrt(np.mean(frames**2, axis=1))
                self.assertGreater(rms.min(), 0.1)
                self.assertLess(20*np.log10(rms.max() / rms.min()), 2.0)
