# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
import unittest

import numpy as np

from convturn._hybrid import (
    render as shift,
    make_processor,
)
from convturn._stft import STFTConfig, process_samples


SR = 48000


def onset(length):
    t = np.arange(length)/SR
    return (.20*np.cos(2*np.pi*211*t+.3) + .09*np.cos(2*np.pi*1899*t+1.1)
            + .03*np.cos(2*np.pi*5212*t)).astype(np.float32)


class HybridFileStartTests(unittest.TestCase):
    def test_wola_completes_only_the_missing_overlap(self):
        x = onset(5063)
        for n, h, win, same in ((2048,512,"hann",263), (1024,300,"sqrt_hann",54),
                                (1024,256,"rect",0)):
            with self.subTest(n=n, hop=h, window=win):
                cfg = STFTConfig(n, h, h, win)
                a = process_samples(x, SR, cfg, make_processor(cfg, 100))
                b = shift(x, SR, 100, frame_size=n, analysis_hop=h, analysis_window_type=win)
                self.assertEqual(b.shape, a.shape)
                np.testing.assert_array_equal(b[same:], a[same:])
                self.assertLess(float(np.max(np.abs(b[:h]))), 1.)
                if win == "hann":
                    self.assertGreater(float(np.max(np.abs(a[:h]))), 1.)

    def test_short_silent_and_stereo_stems(self):
        for length in (0, 1, 127, 2048):
            z = np.zeros((length, 2), dtype=np.float32)
            np.testing.assert_array_equal(shift(z, SR, 100), z)
        x = np.column_stack((onset(4099), -.5*onset(4099)))
        for limiter in (False, True):
            d = shift(x, SR, -100, diagnostic_source_partition=True,
                      diagnostic_output_branches=True, limit_frame_peak=limiter)
            b = shift(x, SR, -100, limit_frame_peak=limiter)
            np.testing.assert_array_equal(b, d.output)
            np.testing.assert_allclose(d.harmonic_output+d.texture_output+d.remaining_output,
                                       b, atol=3e-7)
            np.testing.assert_allclose(d.harmonic_source+d.texture_source+d.remaining_source,
                                       x, atol=3e-7)
