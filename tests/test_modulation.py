# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Check the real modulation solver against the full complex normal equations."""

import unittest

import numpy as np

from convturn._engine import _joint as joint


class ModulationTests(unittest.TestCase):
    def test_folded_solution(self):
        rng = np.random.default_rng(401)
        model, _ = joint.dictionary()
        for amp in (0.0, 1e-9, 1.0):
            turns = rng.normal(size=(3, len(joint.D))) * amp
            obs = np.diff(np.fft.ifft(turns)[:, joint.M], axis=0).ravel()
            change = np.diff(turns, axis=0).ravel() * joint.WIN
            energy = abs(np.fft.ifft(change)[2 * joint.CENTERS]) ** 2
            power = 0.025 + energy / (energy.max() + 1e-16)
            cov = model.conj().T * np.outer(power, joint.MODULATION_WEIGHTS).reshape(-1, 1)
            expected = cov @ np.linalg.solve(model @ cov + 0.015 * np.eye(len(obs)), obs)
            actual = joint._recover(obs, power)
            np.testing.assert_allclose(actual, expected, rtol=1e-10, atol=1e-13)
            np.testing.assert_array_equal(actual, actual[::-1].conj())
