# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise harmonic tracking, the oscillator clock and Auto's dry/wet transitions."""
import unittest
from unittest.mock import patch

import numpy as np

from convturn import _auto, auto_tune, pitch_shift
from convturn._auto import NoteCorrection
from convturn._hybrid import cents_to_ratio, make_processor, render
from convturn._stft import FrameContext, STFTConfig, process_samples


SR, N, HOP = 48000, 2048, 512


def harmonic_frames(processor, x):
    stft = STFTConfig(N, HOP)
    for i, start in enumerate(range(0, len(x) - N + 1, HOP)):
        raw = x[start:start + N, None].astype(np.float32)
        ctx = FrameContext(stft, SR, 1, i, start, start, N, raw)
        frame = processor.process_frame_components(raw * stft.analysis_window_2d, ctx)
        yield frame.harmonic_output[:, 0]


class DynamicHybridTests(unittest.TestCase):
    def test_constant_control_matches_fixed_shift(self):
        stft = STFTConfig(N, HOP)
        t = np.arange(9 * HOP + 137) / SR
        x = sum(.12 / k * np.sin(2 * np.pi * 225 * k * t) for k in range(1, 10))
        fixed = make_processor(stft, cents=-75)
        controlled = make_processor(stft, cents=0)

        def step(frame, ctx):
            return controlled(frame, ctx, pitch_ratio=cents_to_ratio(-75))

        np.testing.assert_array_equal(
            process_samples(x, SR, stft, step), process_samples(x, SR, stft, fixed)
        )
        np.testing.assert_array_equal(
            render(x, SR, pitch_ratio=lambda t: cents_to_ratio(-75)), render(x, SR, -75)
        )

    def test_curve_uses_original_sample_times_and_checks_control(self):
        x = .1 * np.cos(2 * np.pi * 10 * np.arange(5 * HOP + 7) / N)
        times = []

        def ratio(t):
            times.append(round(t * SR))
            return 1 + t

        y = render(x, SR, pitch_ratio=ratio)
        self.assertEqual(set(times), {0, HOP, 2 * HOP, 3 * HOP, 4 * HOP, 5 * HOP, len(x) - 1})
        self.assertFalse(np.array_equal(y, render(x, SR, 0)))
        diagnostics = render(x, SR, pitch_ratio=ratio, diagnostic_output_branches=True)
        np.testing.assert_array_equal(diagnostics.output, y)
        for invalid in (0, -1, np.nan, np.inf):
            with self.assertRaises(ValueError):
                render(x, SR, pitch_ratio=invalid)
        with self.assertRaises(ValueError):
            render(x, SR, 100, pitch_ratio=1.1)
        auto = make_processor(STFTConfig(N, HOP), 0, pitch_control=lambda _: 0.)
        with self.assertRaises(ValueError):
            process_samples(x, SR, STFTConfig(N, HOP),
                            lambda f, ctx: auto(f, ctx, pitch_ratio=1.1))

    def test_preview_retunes_a_missed_partial_without_changing_the_track(self):
        # Bin 10 moves to 11. A lost observation should not freeze the
        # oscillator's pitch during the short, padded file-head preview.
        stft = STFTConfig(N, HOP)
        proc = make_processor(stft, 0)
        proc.preview = True
        proc.input_prefix = N - HOP
        n = np.arange(N)

        def observe(i, ratio):
            start = i * HOP
            raw = (.1 * np.cos(2 * np.pi * 10 * (n + start) / N)).astype(np.float32)[:, None]
            ctx = FrameContext(stft, SR, 1, i, start, start, N, raw)
            parts = proc.process_frame_components(raw * stft.analysis_window_2d, ctx,
                                                  pitch_ratio=ratio)
            return np.exp(-2j * np.pi * 10 * ratio * (n - N // 2) / N) @ parts.harmonic_output[:, 0]

        first = observe(0, 1.)
        with patch.object(proc, "_find_candidates", return_value=[]):
            second = observe(1, 1.1)
        track, = proc.tracks_by_channel[0]
        self.assertEqual(track.miss_count, 1)
        self.assertAlmostEqual(track.omega_out, track.omega_src)
        self.assertGreater(abs(second), 1.)
        advance = track.omega_src * HOP * 1.05
        self.assertLess(abs(np.angle(second * first.conjugate() * np.exp(-1j * advance))), .001)

    def test_glide_integrates_ratio_across_unity(self):
        # One rising partial. Demodulate the output around each window center
        # so a correction applied only to the rendered samples is included.
        stft = STFTConfig(N, HOP)
        processor = make_processor(stft, cents=0)
        ratios = 1 + .01 * np.r_[np.arange(-4, 5), np.arange(3, -5, -1)]
        t = np.arange(N + (len(ratios) - 1) * HOP) / SR
        x = (.125 * np.cos(2 * np.pi * (208 * t + 90 * t**2))).astype(np.float32)
        centered = np.arange(N) - N // 2
        previous = None
        for i, ratio in enumerate(ratios):
            start = i * HOP
            raw = x[start:start + N, None]
            ctx = FrameContext(stft, SR, 1, i, start, start, N, raw)
            parts = processor.process_frame_components(raw * stft.analysis_window_2d, ctx,
                                                       pitch_ratio=ratio)
            track, = processor.tracks_by_channel[0]
            carrier = np.exp(-1j * track.omega_out * centered)
            z = carrier @ parts.harmonic_output[:, 0]
            self.assertGreater(abs(z), 1.)
            if previous is not None:
                # The IF covers the last hop. The ratio varies linearly
                # between the two centers, so its average belongs here.
                advance = HOP * track.omega_src * (ratios[i - 1] + ratio) / 2
                error = np.angle(z * previous.conjugate() * np.exp(-1j * advance))
                self.assertLess(abs(error), .001)
            previous = z

    def test_rapid_note_changes_bound_phase_error_and_dropouts(self):
        # Two fast changes can replace the fundamental's track. Measure the
        # finished waveform against independently integrated sample phases.
        hops = np.arange(97)
        t = (np.arange(96 * HOP) + .5) / HOP
        f0 = np.interp(t, [0, 30, 32, 58, 60, 96], [195, 195, 265, 265, 220, 220])
        ratios = np.interp(hops, [0, 30, 31, 58, 60, 96], [1, 1, 1.07, 1.07, .95, .95])

        def phase(hz):
            return np.r_[0., np.cumsum(hz[:-1]) * 2 * np.pi / SR]

        source = phase(f0)
        target = phase(f0 * np.interp(t, hops, ratios))
        x = sum(.16 / k**.8 * np.cos(k * source + .23 * k**2) for k in range(1, 12))
        y = render(x, SR, pitch_ratio=lambda s: np.interp(s * SR / HOP, hops, ratios))
        demodulated = y[:, 0] * np.exp(-1j * target)
        w = np.hanning(N)
        z = np.array([2 * w @ demodulated[i - N//2:i + N//2] / w.sum()
                      for i in hops[7:-7] * HOP])
        # Keep weak pairs in the dropout count instead of treating them
        # as zero phase error. The reference has 2 weak pairs and 0.059 rad/hop.
        valid = np.minimum(abs(z[1:]), abs(z[:-1])) > .25 * .16
        self.assertLessEqual(np.count_nonzero(~valid), 2)
        errors = np.angle(z[1:] * z[:-1].conj())
        self.assertLess(np.mean(abs(errors[valid])), .065)

    def test_group_release_preserves_track_and_isolated_decay(self):
        # H9 falls to 20% either alone or together with three neighbours.
        # With eight bins per order, its Hann-windowed level is directly readable.
        phase = 2 * np.pi * 8 * np.arange(N + 9 * HOP) / N
        for group in (False, True):
            with self.subTest(group=group):
                tones = .02 * np.cos(np.arange(1, 12)[:, None] * phase)
                falling = slice(7, 11) if group else 8
                tones[falling, 9 * HOP:] *= .2
                proc = make_processor(STFTConfig(N, HOP), cents=0)
                ids = set()
                for y in harmonic_frames(proc, tones.sum(axis=0)):
                    track, = [v for v in proc.tracks_by_channel[0]
                              if abs(v.f_src_hz - 9 * 8 * SR / N) < 10]
                    ids.add(track.track_id)
                    self.assertEqual(track.miss_count, 0)
                self.assertEqual(len(ids), 1)
                self.assertGreater(track.amplitude_smooth, .02 * .4)
                level = abs(np.fft.rfft(y)[9 * 8]) * 4 / (N * .02)
                if group:
                    self.assertAlmostEqual(level, .2, delta=.03)
                else:
                    self.assertGreater(level, .4)

    def test_weak_sixth_order_requires_an_observed_peak(self):
        # H6 is weaker than the -20 dB peak threshold relative to H2.
        phase = 2 * np.pi * 146.5 * np.arange(N + 6 * HOP) / SR
        x = sum(a * np.cos(k * phase) for k, a in enumerate((.12, .2, .12, .06), 1))
        for amplitude in (0., .014):
            with self.subTest(amplitude=amplitude):
                proc = make_processor(STFTConfig(N, HOP), cents=100)
                y = list(harmonic_frames(proc, x + amplitude * np.cos(6 * phase)))[-1]
                carrier = np.exp(-1j * 6 * phase[:N] * proc.pitch_ratio)
                level = abs(carrier @ y) * 4 / N
                if amplitude:
                    self.assertGreater(level, amplitude / 3)
                else:
                    self.assertLess(level, .0001)

    def test_auto_preserves_level_across_short_target_loss(self):
        # At bin 10 the tone advances 2.5 cycles per hop. An extra 1/55
        # for 11 hops places the shifted carrier half a cycle from dry.
        x = (.12 * np.cos(2 * np.pi * 10 * np.arange(24 * HOP) / N)).astype(np.float32)
        centers = iter(range(-1, len(x) // HOP + 2))
        cents = 1200 * np.log2(1 + 1 / 55)

        def control(note, f0):
            i = next(centers)
            note.target = 58 if 5 <= i < 16 or i >= 18 else None
            note.cents = cents if note.target is not None else 0.
            return note.cents

        with patch.object(NoteCorrection, "update", control):
            y = _auto.auto_tune(x, SR)
        self.assertGreater(np.max(abs(y[12*HOP:15*HOP] - x[12*HOP:15*HOP])), .1)
        for i in (15, 17):
            span = slice(i * HOP, (i + 1) * HOP)
            ratio = np.linalg.norm(y[span]) / np.linalg.norm(x[span])
            self.assertAlmostEqual(ratio, 1., delta=.1)

    def test_public_geometry_and_bypass(self):
        for rate, hop in ((16000, 512), (64000, 768), (96000, 1024)):
            with self.subTest(rate=rate):
                t = np.arange(10 * hop + 37) / rate
                x = sum(.12 / k * np.sin(2 * np.pi * k * 226 * t) for k in range(1, 10))
                x = x.astype(np.float32)[:, None]
                x[6 * hop:] = 0.
                np.testing.assert_array_equal(auto_tune(x, rate, strength=0), x)
                for y in (auto_tune(x, rate, key="D", scale="minor", retune_ms=0),
                          pitch_shift(x, rate, .5)):
                    self.assertEqual(y.shape, x.shape)
                    self.assertEqual(y.dtype, np.float32)
                    self.assertTrue(np.isfinite(y).all())
                    self.assertGreater(np.max(abs(y)), .01)


if __name__ == "__main__":
    unittest.main()
