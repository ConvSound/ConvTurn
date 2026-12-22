# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Regression checks for grouped harmonic processing and buffered output."""

import unittest

import numpy as np

from convturn import _hybrid, auto_tune, pitch_shift
from convturn._auto import NoteCorrection
from convturn._stream import Stream, render
from convturn._transport import HOP, N, _quadratic_gain


def phrase(sr):
    n = np.arange(29 * HOP + 37)
    hz = np.interp(n / HOP, [0, 5, 12, 19, 24], [116., 116., 183., 249., 251.])
    phase = 2 * np.pi * np.cumsum(hz) / sr
    x = sum(.12 / k * np.cos(k * phase + .2 * k**2) for k in range(1, 15))
    x[13 * HOP:17 * HOP] = 0.
    return x.astype(np.float32)


class GroupedRendererTests(unittest.TestCase):
    def test_quadratic_gain_and_linear_fallback(self):
        orders = np.arange(1, 15)
        # At order six the slope is 0.2 and curvature is -0.8.
        log_level = -.4 * (orders - 6.)**2 + .2 * (orders - 6.)
        power = (np.exp(log_level) / orders)**2
        for d in (-1.1, -1., -.5, 0., .25, 1., 1.1):
            ratio = 1. + d / 6.
            gains = _quadratic_gain(orders, power, 230., ratio)
            expected = -.4 * d**2 + .2 * d if abs(d) < 1 else np.interp(6. + d, orders, log_level)
            self.assertAlmostEqual(20 * np.log10(gains[5]),
                                   np.clip(20 * expected / np.log(10.), -6., 6.))
            self.assertLessEqual(np.max(abs(20. * np.log10(gains))), 6.000001)
            np.testing.assert_array_equal(gains[:3], np.ones(3))
        np.testing.assert_array_equal(_quadratic_gain(orders, power * 0., 230., 1.), np.ones(14))

    def test_public_modes_use_the_grouped_path(self):
        for sr in (44100, 48000):
            x = phrase(sr)
            fixed = pitch_shift(x, sr, 1.)
            stream = Stream(sr)
            ratio = 2.**(1. / 12.)
            blocks = [stream.push(x[i:i+451], ratio) for i in range(0, len(x), 451)]
            expected = np.concatenate([*blocks, stream.finish()])
            np.testing.assert_array_equal(fixed, expected.astype(np.float32))
            self.assertGreater(np.max(abs(fixed - _hybrid.render(x, sr, 100.)[:, 0])), .001)
            note = NoteCorrection("Bb", "minor", .75, 10., HOP / sr)
            tuned = auto_tune(x, sr, key="Bb", scale="minor", strength=.75, retune_ms=10.)
            np.testing.assert_array_equal(tuned, render(x, sr, control=note).astype(np.float32))

    def test_irregular_blocks_and_committed_prefix(self):
        sr = 48000
        x = phrase(sr)

        def ratio(t):
            return 1. + .08 * np.cos(31 * t)

        expected = render(x, sr, pitch_ratio=ratio)
        r = ratio(np.arange(len(x)) / sr)
        stream = Stream(sr)
        split = 18 * HOP + 17
        prefix = stream.push(x[:split], r[:split])
        self.assertEqual(stream.latency, 5632)
        self.assertGreaterEqual(len(prefix), split - stream.latency)
        np.testing.assert_array_equal(prefix, expected[:len(prefix)])
        suffix = stream.push(x[split:], r[split:])
        np.testing.assert_array_equal(np.concatenate((prefix, suffix, stream.finish())), expected)
        changed = x.copy()
        changed[split:] *= -1
        r[split:] = .95
        other = render(changed, sr, pitch_ratio=r)
        np.testing.assert_array_equal(other[:len(prefix)], prefix)
        self.assertGreater(np.max(abs(other[split:] - expected[split:])), .001)
        with self.assertRaises(RuntimeError):
            stream.finish()
        with self.assertRaises(RuntimeError):
            stream.push(x, 1.)

    def test_ratio_validation_and_auto_bypass(self):
        x = phrase(48000)
        s = Stream(48000)
        for invalid in (None, 0., .79, 1.21, np.nan, np.inf, np.ones(7),
                        np.nextafter(np.float32(1.2), np.float32(2.))):
            with self.assertRaises(ValueError):
                s.push(x, invalid)
        x = x[:N + 1]
        endpoint = render(x, 48000, pitch_ratio=1.2)
        np.testing.assert_array_equal(
            render(x, 48000, pitch_ratio=np.full(x.shape, 1.2, dtype=np.float32)), endpoint)
        np.testing.assert_array_equal(
            render(x, 48000, pitch_ratio=lambda _: np.float32(1.2)), endpoint)
        bypass = Stream(48000, NoteCorrection("C", "major", 0., 80., HOP / 48000))
        with self.assertRaises(ValueError):
            bypass.push(x, 1.)
        np.testing.assert_array_equal(bypass.push(x), x)
        self.assertEqual(len(bypass.finish()), 0)

    def test_tail_and_legacy_ranges(self):
        signal = phrase(44100)
        for size in (0, 1, HOP - 1, N, N + 1):
            x = signal[:size]
            for y in (pitch_shift(x, 44100, -1), auto_tune(x, 44100)):
                self.assertEqual(y.shape, x.shape)
                self.assertTrue(np.isfinite(y).all())
        for sr, steps in ((32000, 1.), (44100, 4.), (48000, -5.)):
            x = signal[:3*N]
            expected = _hybrid.render(x, sr, steps * 100.)[:, 0]
            np.testing.assert_array_equal(pitch_shift(x, sr, steps), expected)


if __name__ == "__main__":
    unittest.main()
