# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
import unittest
from unittest.mock import patch

import numpy as np
from scipy.signal import periodogram

from convturn import _hybrid as hybrid
from convturn._auto import NoteCorrection, auto_tune
from convturn._hybrid import make_processor
from convturn._stft import FrameContext, STFTConfig


SR = 48000


def hz(midi):
    return 440 * 2 ** ((midi - 69) / 12)


def voiced_note(midi):
    t = np.arange(SR // 2) / SR
    return sum(0.15 / h * np.cos(2 * np.pi * h * hz(midi) * t) for h in range(1, 7))


def observe_tune(x):
    reads = []
    original = NoteCorrection.update

    def capture(control, f0):
        reads.append(f0)
        return original(control, f0)

    with patch.object(NoteCorrection, "update", capture):
        y = auto_tune(x, SR)
    return y, reads


def partial_cents(x, target):
    steady = x[round(.4*SR):round(.7*SR)]
    freqs, power = periodogram(steady, SR, window="hann", nfft=262144)
    band = np.flatnonzero((freqs > .94*target) & (freqs < 1.06*target))
    k = band[np.argmax(power[band])]
    left, peak, right = np.log(power[k-1:k+2])
    offset = .5 * (right-left) / (2*peak-left-right)
    return 1200*np.log2((k+offset)*freqs[1] / target)


def negative_note_inputs():
    t = np.arange(round(.32*SR)) / SR
    tone = .12*np.cos(2*np.pi*82.3*t)
    for seed in (7, 19, 31):
        noise = np.random.default_rng(seed).normal(0, .08, t.size)
        yield f"noise-{seed}", noise
        yield f"tone-noise-{seed}", tone + noise
    yield "inharmonic-pair", .15*np.cos(2*np.pi*82.3*t) + .08*np.cos(2*np.pi*194*t)


class AutoTuneTests(unittest.TestCase):
    def test_two_notes_correct_in_opposite_directions(self):
        gap = np.zeros(SR // 10)
        x = np.concatenate((voiced_note(57.32), gap, voiced_note(59.65)))
        y = auto_tune(x, SR)
        self.assertEqual(y.shape, x.shape)
        self.assertLess(np.max(np.abs(y)), 1)
        for start, target in ((0, 57), (SR // 2 + len(gap), 60)):
            steady = y[start + 14400:start + 21600]
            bins, power = periodogram(steady, SR, window="hann", nfft=262144)
            cents = 1200 * np.log2(bins[power.argmax()] / hz(target))
            self.assertLess(abs(cents), 4)

    def test_unvoiced_frames_and_zero_strength(self):
        noise = np.random.default_rng(4).normal(0, 0.02, (4096, 1)).astype('float32')
        np.testing.assert_allclose(auto_tune(noise, SR), noise, atol=1e-7)
        np.testing.assert_array_equal(auto_tune(np.zeros(2048), SR), np.zeros(2048))
        x = voiced_note(57.32).astype('float32')
        np.testing.assert_array_equal(auto_tune(x, SR, strength=0), x)

    def test_dense_note_read_and_actual_correction(self):
        target = hz(40)
        for first in (1, 2):
            with self.subTest(first_order=first):
                t = np.arange(round(.32*SR)) / SR
                x = sum(.15/h*np.cos(2*np.pi*82.3*h*t) for h in range(first, 7))
                _, reads = observe_tune(x)
                # 3 left-padded hops, then the 19 complete frames after warmup.
                steady = reads[11:30]
                self.assertEqual(len(steady), 19)
                for value in steady:
                    self.assertIsNotNone(value)
                    self.assertLess(abs(1200*np.log2(value / 82.3)), 10)
                t = np.arange(round(.8*SR)) / SR
                detuned = target * 2**(.3/12)
                x = sum(.15/h*np.cos(2*np.pi*detuned*h*t) for h in range(first, 7))
                y = auto_tune(x, SR)
                self.assertLess(abs(partial_cents(y, first*target)), 10)

    def test_dense_note_recheck_does_not_add_reads_on_negative_controls(self):
        for case, x in negative_note_inputs():
            with self.subTest(case=case):
                _, after = observe_tune(x)
                with patch.object(hybrid, "_adjacent_note_anchor", return_value=None):
                    _, before = observe_tune(x)
                self.assertEqual(before, after)

    def test_f0_from_observed_partials_including_missing_fundamental(self):
        stft = STFTConfig(frame_size=2048, analysis_hop=512)
        for f0, orders in ((448.21, (1, 2, 3, 4, 5, 6)),
                           (256.39, (2, 3, 4)), (798.62, (1, 2, 3)), (333.3, (1,))):
            with self.subTest(f0=f0, orders=orders):
                observed = []
                def control(value):
                    observed.append(value)
                    return 100 if len(observed) % 2 else -100

                proc = make_processor(
                    stft, cents=0, pitch_control=control, harmonic_f0_max_hz=1000,
                )
                t = np.arange(2048 + 7 * 512) / SR
                x = sum(0.15 / h * np.cos(2*np.pi*f0*h*t) for h in orders)
                with patch.object(hybrid, '_estimate_frame_f0_from_candidates',
                                  wraps=hybrid._estimate_frame_f0_from_candidates) as comb, \
                     patch.object(proc, '_advance_tracks_and_render',
                                  wraps=proc._advance_tracks_and_render) as render:
                    for i in range(8):
                        ctx = FrameContext(stft, SR, 1, i, i*512, i*512, 2048)
                        frame = x[i*512:i*512+2048] * stft.analysis_window
                        proc(frame[:, None], ctx)
                        ratio = 2 ** ((1 if i % 2 == 0 else -1) / 12)
                        self.assertAlmostEqual(proc.pitch_ratio, ratio)
                        candidates = render.call_args.kwargs["candidates"]
                        self.assertTrue(candidates)
                        for c in candidates:
                            self.assertAlmostEqual(c.f_out_hz, c.f_src_hz * ratio)
                    self.assertEqual(comb.call_count, 8)
                self.assertEqual(len(observed), 8)
                for value in observed[-4:]:
                    self.assertIsNotNone(value)
                    self.assertLess(abs(1200 * np.log2(value / f0)), 4)
                # Track history alone cannot sustain a note decision.
                proc(np.zeros((2048, 1)), FrameContext(stft, SR, 1, 8, 4096, 4096, 2048))
                self.assertIsNone(observed[-1])

    def test_scale_hysteresis_and_reset(self):
        control = NoteCorrection("D", "major", 0.5, 0, 0.01)
        # D major has F# and E. Their midpoint is F.
        self.assertAlmostEqual(control.update(hz(65.2)), 40)
        self.assertEqual(control.target, 66)
        control.update(hz(64.95))
        self.assertEqual(control.target, 66)
        control.update(hz(64.8))
        self.assertEqual(control.target, 64)
        self.assertEqual(control.update(None), 0)
        self.assertIsNone(control.target)
        minor = NoteCorrection("D", "minor", 1, 0, 0.01)
        self.assertAlmostEqual(minor.update(hz(65.2)), -20)

    def test_retune_time_and_input_limits(self):
        control = NoteCorrection("C", "chromatic", 1, 100, 0.01)
        for _ in range(10):
            control.update(hz(57.30))
        self.assertAlmostEqual(control.cents, -30 * (1 - np.exp(-1)))
        with self.assertRaisesRegex(ValueError, "mono"):
            auto_tune(np.zeros((2048, 2)), SR)
        with self.assertRaisesRegex(ValueError, "strength"):
            auto_tune(np.zeros(2048), SR, strength=1.1)

    def test_unity_tracks_residual_phase_before_next_shift(self):
        stft = STFTConfig(frame_size=2048, analysis_hop=512)
        processor = make_processor(stft, cents=0)
        signal = voiced_note(57.32)[:2048] * stft.analysis_window
        spectrum = np.fft.rfft(signal)
        out = processor._if_gather_weak_shift_spectrum(
            spectrum, spectrum, np.zeros_like(signal), SR, 0, 0, 1,
        )
        np.testing.assert_array_equal(out, spectrum)
        for vocoder in (processor.residual_core_vocoder, processor.residual_weak_vocoder,
                        processor.residual_risky_vocoder):
            np.testing.assert_allclose(vocoder.prev_phase[0], np.angle(spectrum), atol=2e-7)
            np.testing.assert_array_equal(vocoder.phase_acc[0], vocoder.prev_phase[0])


if __name__ == "__main__":
    unittest.main()
