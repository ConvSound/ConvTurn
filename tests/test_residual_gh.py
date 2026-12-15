# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Public default, branch isolation and per-frame pitch control on synthetic audio."""
from dataclasses import fields
import unittest

import numpy as np

from convturn._auto import auto_tune
from convturn._hybrid import (
    render as shift,
    make_processor,
)
from convturn._stft import STFTConfig, process_samples


SR = 48000


def burst():
    x = np.zeros(7531, dtype=np.float32)
    x[3100:4300] = np.random.default_rng(3).normal(0, .04, 1200)
    return x


class LocalGHTests(unittest.TestCase):
    def test_only_remaining_changes(self):
        x = burst()
        for cents in (100, -100):
            c = shift(x, SR, cents, diagnostic_output_branches=True)
            a = shift(x, SR, cents, diagnostic_output_branches=True, enable_gh=False)
            for field in fields(c):
                if field.name not in ("output", "remaining_output"):
                    np.testing.assert_array_equal(getattr(c, field.name), getattr(a, field.name))
            self.assertGreater(np.max(abs(c.remaining_output - a.remaining_output)), 1e-4)
            np.testing.assert_array_equal(shift(x, SR, cents), c.output)
            np.testing.assert_allclose(c.output, c.harmonic_output + c.texture_output +
                                       c.remaining_output, atol=2e-7)

    def test_fallback_and_unity(self):
        x = burst()
        for audio, rate, cents in ((x, SR, 0), (np.column_stack((x, -x)), SR, 100),
                                   (x, 16000, 100)):
            np.testing.assert_array_equal(shift(audio, rate, cents),
                                          shift(audio, rate, cents, enable_gh=False))

    def test_frame_clock_and_dynamic_ratio(self):
        x = burst()
        cfg = STFTConfig(2048, 512, 512)
        steps = [0., 75., -25., 0., 100., -100.]
        it = iter(steps)
        p = make_processor(cfg, 0, pitch_control=lambda _: next(it, 0.))
        observed = []

        def process(frame, ctx):
            result = p(frame, ctx)
            self.assertEqual(p.gh.clock.samples, min(ctx.analysis_offset + 2048, len(x)))
            observed.append(set(p.gh.phases))
            if p.pitch_ratio != 1.:
                for branch in ("core", "weak", "risky"):
                    self.assertEqual(p.gh.phases[branch][0].shape, (1025,))
            return result

        y = process_samples(x, SR, cfg, process)
        self.assertTrue(np.isfinite(y).all())
        self.assertEqual([bool(keys) for keys in observed[:len(steps)]],
                         [bool(s) for s in steps])

    def test_auto_uses_gh_on_a_voiced_attack(self):
        rate = 44100
        t = np.arange(rate//4) / rate
        x = sum(.14/h*np.cos(2*np.pi*h*225*t) for h in range(1, 6))
        x[4600:5400] += .35*burst()[3100:3900]
        y = auto_tune(x, rate)
        self.assertTrue(np.isfinite(y).all())
        self.assertEqual(x.shape, y.shape)
        self.assertGreater(np.max(abs(y - auto_tune(x, rate, enable_gh=False))), 1e-5)
