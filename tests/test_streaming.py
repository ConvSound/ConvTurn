# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Audio, control and file boundaries of the block renderer."""

from copy import deepcopy
import unittest

import numpy as np
from scipy.signal import resample_poly

from convturn import Stream, auto_tune, pitch_shift, _hybrid
from convturn._engine._envelope import _DB, _fluctuation, _shape, _support


H = Stream.block_size
SR = Stream.sample_rate


def voice():
    t = np.arange(26 * H) / SR
    k = np.arange(1, 55)
    f = 187.5 * k
    v = 10.0 ** (0.55 * np.exp(-0.5 * ((f - 5400.0) / 320.0) ** 2))
    phase = np.random.default_rng(656).uniform(-np.pi, np.pi, len(k))
    return (np.cos(2 * np.pi * np.outer(t, f) + phase) @ (0.09 * v / k)).reshape(-1, H)


def assert_same_render(a, b):
    # Independent runs can round complex projections differently even with
    # identical controls. Bound that noise and require identical clip samples.
    np.testing.assert_allclose(a, b, rtol=0.0, atol=16 * np.finfo(float).eps, equal_nan=False)
    np.testing.assert_array_equal(a.astype(np.float32), b.astype(np.float32))


class StreamTests(unittest.TestCase):
    def test_reset_preserves_settings(self):
        audio = voice()[:14]
        for mode in ("pitch", "speech", "singing"):
            options = {} if mode == "pitch" else dict(
                key="Bb", scale="minor", strength=0.6, retune_ms=32.0
            )
            stream = Stream(mode, **options)
            ratio = 1.08 if mode == "pitch" else None
            reference = np.concatenate([stream.process(x, ratio) for x in audio])
            stream.process(audio[0], ratio, bypass=True)
            stream.reset()
            replay = np.concatenate([stream.process(x, ratio) for x in audio])
            assert_same_render(reference, replay)

    def test_control_prefix(self):
        stream = Stream()
        blocks = voice()
        old = 2.0 ** (-1.0 / 12.0)
        for x in blocks[:-1]:
            stream.process(x, old)
        y = deepcopy(stream).process(blocks[-1], old)
        for j in (1, 2, 63, 129, 233, 255):
            r = np.full(H, old)
            r[j:] = np.linspace(1.2, 0.8, H - j)
            z = deepcopy(stream).process(blocks[-1], r)
            assert_same_render(y[:j], z[:j])
            self.assertGreater(abs(y[j:] - z[j:]).max(), 1.0e-9)

    def test_stream_and_clips(self):
        self.assertEqual((SR, H), (48000, 256))
        for rate in (44100, 48000):
            x = voice().ravel()[:-37].astype(np.float32)
            samples = (
                x if rate == SR else resample_poly(x.astype(float), SR, rate).astype(np.float32)
            )
            blocks = np.pad(samples, (0, -len(samples) % H)).reshape(-1, H)
            settings = dict(key="Bb", scale="minor", strength=0.75, retune_ms=10.0)
            for mode in ("pitch", "singing", "speech"):
                if mode == "pitch":
                    s = Stream()
                    actual = pitch_shift(x[:, None], rate, 1.0)
                    ratio = 2.0 ** (1.0 / 12.0)
                else:
                    s = Stream(mode, **settings)
                    actual = auto_tune(x[:, None], rate, mode=mode, **settings)
                    ratio = None
                y = np.concatenate([s.process(b, ratio) for b in blocks])[: len(samples)]
                if rate != SR:
                    y = resample_poly(y, rate, SR)[: len(x)]
                self.assertEqual(y.dtype, np.float64)
                np.testing.assert_array_equal(actual, y.astype(np.float32)[:, None])

    def test_bypass_keeps_state_and_input(self):
        data = voice()
        original = data.copy()
        for mode in ("pitch", "speech", "singing"):
            reference, stream = Stream(mode), Stream(mode)
            for index, x in enumerate(data):
                ratio = 1.07 if mode == "pitch" else None
                bypass = 6 <= index < 15
                expected = reference.process(x, ratio)
                actual = stream.process(x, ratio, bypass=bypass)
                if bypass:
                    np.testing.assert_array_equal(actual, x)
                else:
                    assert_same_render(actual, expected)
        np.testing.assert_array_equal(data, original)

    def test_unity_keeps_displacement(self):
        fresh, shifted = Stream(), Stream()
        data = voice()
        for x in data[:-1]:
            np.testing.assert_array_equal(fresh.process(x), x)
            shifted.process(x, 1.05)
        self.assertGreater(abs(shifted.process(data[-1], 1.0) - data[-1]).max(), 0.001)

    def test_invalid_input_does_not_advance(self):
        stream = Stream()
        blocks = voice()
        for x in blocks[:-1]:
            stream.process(x, 1.04)
        expected = deepcopy(stream).process(blocks[-1], 1.2)
        for ratio in (
            0.0,
            0.79,
            1.21,
            np.nan,
            np.inf,
            np.ones(7),
            np.nextafter(np.float32(1.2), np.float32(2.0)),
        ):
            with self.assertRaises(ValueError):
                stream.process(blocks[-1], ratio)
        for x in (np.zeros(H - 1), np.zeros((H, 1)), np.full(H, np.nan)):
            with self.assertRaises(ValueError):
                stream.process(x)
        with self.assertRaises(TypeError):
            stream.process(np.zeros(H, np.int16))
        with self.assertRaises(TypeError):
            stream.process(blocks[-1], bypass=1)
        assert_same_render(stream.process(blocks[-1], np.full(H, 1.2, dtype=np.float32)), expected)
        with self.assertRaises(ValueError):
            Stream("singing").process(blocks[-1], 1.0)
        with self.assertRaises(ValueError):
            Stream("pitch", scale="major")
        with self.assertRaises(ValueError):
            Stream("unknown")
        for name in ("strength", "retune_ms"):
            with self.assertRaises(TypeError):
                Stream("singing", **{name: np.array([1.0])})

    def test_tail_dry_and_legacy_ranges(self):
        signal = voice().astype(np.float32).ravel()
        for size in (0, 1, H - 1, 2048, 2049):
            x = signal[:size]
            for y in (pitch_shift(x, 44100, -1), auto_tune(x, 44100)):
                self.assertEqual(y.shape, x.shape)
                self.assertTrue(np.isfinite(y).all())
        np.testing.assert_array_equal(pitch_shift(signal, 44100, 0.0), signal)
        np.testing.assert_array_equal(auto_tune(signal, 44100, mode="singing", strength=0), signal)
        for sr, steps in ((32000, 1.0), (44100, 4.0), (48000, -5.0)):
            expected = _hybrid.render(signal, sr, steps * 100.0)[:, 0]
            np.testing.assert_array_equal(pitch_shift(signal, sr, steps), expected)
        with self.assertRaises(ValueError):
            auto_tune(signal, 32000, mode="singing")
        with self.assertRaises(ValueError):
            auto_tune(signal, SR, mode="pitch")

    def test_singing_and_speech_defaults(self):
        x = voice().ravel()
        singing = auto_tune(x, SR, mode="singing")
        np.testing.assert_array_equal(singing, auto_tune(x, SR, mode="singing", retune_ms=14))
        np.testing.assert_array_equal(
            auto_tune(x, SR), auto_tune(x, SR, mode="speech", retune_ms=80)
        )
        self.assertGreater(
            abs(singing - auto_tune(x, SR, mode="speech", retune_ms=14)).max(), 1.0e-5
        )


class EnvelopeTests(unittest.TestCase):
    def test_isolated_line_and_current_frame_coherence(self):
        k = np.arange(1, 70)
        p = np.zeros(len(k))
        p[29] = 1.0
        band, strength = _support(p, k, 187.5)
        self.assertEqual((band * strength)[29], 0.0)
        phase = np.arange(H) * (2 * np.pi) * 187.5 / SR
        carrier = np.exp(1j * np.outer(phase, k))

        def amount(z):
            p = np.mean(abs(z) ** 2, axis=0)
            band, _ = _support(p, k, 187.5)
            return _fluctuation(z, k, phase, p, band)

        self.assertEqual(amount(carrier), 0.0)
        self.assertEqual(amount(carrier * (1.0 + 0.7 * np.cos(phase[:, None]))), 1.0)

    def test_known_formant_and_bound(self):
        k = np.arange(1, 70)
        f = 187.5
        r = np.exp2(np.array([-1.0, 0.0, 1.0]) / 12.0)

        def shape(freq):
            return 10.0 * np.exp(-0.5 * ((freq - 5300.0) / 350.0) ** 2)

        p = 10.0 ** (shape(k * f) / 10.0) / k**2
        band, _ = _support(p, k, f)
        delta = _shape(p, p, k, f, r, band) / _DB
        actual = shape(k * f * r[:, None]) - shape(k * f)
        self.assertLessEqual(abs(delta).max(), 12.0 + 1.0e-9)
        np.testing.assert_allclose(delta[1], 0.0, atol=1.0e-12)
        self.assertLess(abs(delta - actual).mean(), 0.5 * abs(actual).mean())
