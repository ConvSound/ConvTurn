# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Measure the rendered signal, including orders missed by a dominant-peak test."""
import unittest
from unittest.mock import patch

import numpy as np

from convturn import _hybrid, auto_tune, pitch_shift
from convturn._gh import _cue_weight, _support


def harmonic_tone(rate, fundamental, duration=0.65, orders=range(1, 7)):
    t = np.arange(round(duration * rate)) / rate
    return sum(0.15 / h * np.cos(2 * np.pi * h * fundamental * t) for h in orders)


def peak_cents(samples, rate, reference):
    spectrum = abs(np.fft.rfft(samples * np.hanning(len(samples)), n=rate * 8))
    hz = (np.argmax(spectrum[1:]) + 1) / 8
    return 1200 * np.log2(hz / reference)


class RenderTests(unittest.TestCase):
    def test_dense_orders_move_in_both_directions(self):
        f0 = 82.41
        for rate, steps in ((48000, -1), (48000, 1), (88200, 1), (96000, 1)):
            with self.subTest(rate=rate, steps=steps):
                x = harmonic_tone(rate, f0)
                y = pitch_shift(x, rate, steps)
                self.assertEqual(y.shape, x.shape)
                middle = y[rate // 5:-rate // 20]
                self.assertAlmostEqual(peak_cents(middle, rate, f0), 100 * steps, delta=4)

                # Fit both grids jointly. Measuring only H1 misses H3/H4 remaining dry.
                orders = np.arange(1, 7)
                hz = f0 * np.r_[orders, orders * 2 ** (steps / 12)]
                phase = np.outer(np.arange(len(middle)), 2 * np.pi * hz / rate)
                basis = np.column_stack((np.cos(phase), np.sin(phase)))
                coeff = np.linalg.lstsq(basis, middle, rcond=None)[0]
                dry, shifted = np.hypot(*coeff.reshape(2, -1)).reshape(2, -1)
                for h in (3, 4):
                    self.assertGreater(shifted[h - 1], 0.15 / h * 0.1)
                    self.assertGreater(shifted[h - 1], 2 * dry[h - 1])

    def test_low_note_correction_at_high_sample_rates(self):
        f0 = 440 * 2 ** ((40.3 - 69) / 12)
        for rate in (48000, 88200, 96000):
            with self.subTest(rate=rate):
                x = harmonic_tone(rate, f0, 0.8)
                y = auto_tune(x, rate)
                self.assertEqual(y.shape, x.shape)
                cents = peak_cents(y[rate * 2 // 5:rate * 7 // 10], rate, f0)
                self.assertAlmostEqual(cents, -30, delta=4)

    def test_dense_recovery_needs_observations(self):
        f0 = 82.3
        rate = 48000
        signal = harmonic_tone(rate, f0, 0.32, [i for i in range(1, 21) if i != 9])
        noise = np.random.default_rng(31).normal(0, signal.std() / np.sqrt(1000), signal.size)
        recover = _hybrid._recover_low_f0_peaks
        observed = set()

        def collect(*args, **kwargs):
            found = recover(*args, **kwargs)
            observed.update(round(c.f_src_hz / f0) for c in found)
            return found

        with patch.object(_hybrid, "_recover_low_f0_peaks", collect):
            _hybrid.render(signal + noise, rate, cents=100)
            self.assertTrue(observed)
            self.assertNotIn(9, observed)
            observed.clear()
            _hybrid.render(noise, rate, cents=100)
            self.assertFalse(observed)


class PhaseTests(unittest.TestCase):
    def test_sustained_if_precision(self):
        rate, hop = 48000, 512
        decoder = _hybrid.InstantaneousFrequencyVocoder(2048, hop, hop)
        # Only three independent bins are needed to exercise 180 s of accumulation.
        hz = np.array([110, 9500, 11000], np.float32)
        decoder._ensure_state(1, len(hz))
        frame = _hybrid.IFEncodedSpectrum(np.ones_like(hz), hz, np.zeros_like(hz))
        expected = np.exp((2j * np.pi * hop / rate) * hz.astype(float))
        previous = decoder.decode(frame, rate, 0, 0)
        for index in range(1, 180 * rate // hop + 1):
            current = decoder.decode(frame, rate, 0, index)
            if index % 100 == 0 or index == 180 * rate // hop:
                np.testing.assert_allclose(current * previous.conj(), expected, atol=1e-7)
            previous = current

    def test_onset_does_not_double_a_steady_gh_patch(self):
        n = 128
        native = np.zeros(n // 2 + 1, complex)
        gradient = native.copy()
        gradient[8] = 1j
        for fraction in (0.0, 0.5, 1.0):
            base = fraction * gradient
            # The leading edge still overlaps a cue but the frame center does not.
            mixed = _support(base, native, native, gradient, 0, None, [0], n, 24)
            weight = _cue_weight(np.arange(n), 24)
            expected = np.fft.irfft(gradient) * (fraction + (1 - fraction) * weight)
            np.testing.assert_allclose(np.fft.irfft(mixed), expected, atol=1e-12)
