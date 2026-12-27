# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
import inspect
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

import numpy as np
from scipy.io import wavfile

import convturn
from convturn import auto_tune, pitch_shift
from convturn._stft import read_wav_file


SR = 48000


def tone():
    t = np.arange(SR // 4) / SR
    return 0.20 * np.sin(2*np.pi*220*t) + 0.075 * np.sin(2*np.pi*440*t)


class PublicAPITests(unittest.TestCase):
    def test_api_surface(self):
        self.assertEqual(set(convturn.__all__), {"pitch_shift", "auto_tune", "Stream"})
        self.assertEqual(list(inspect.signature(pitch_shift).parameters),
                         ["samples", "sample_rate", "semitones"])
        self.assertEqual(list(inspect.signature(auto_tune).parameters),
                         ["samples", "sample_rate", "key", "scale", "strength", "retune_ms", "mode"])

    def test_semitone_mapping(self):
        x = tone()
        original = x.copy()
        for steps in (-1.5, 1.0):
            y = pitch_shift(x[:, None], SR, steps)
            self.assertEqual(y.dtype, np.float32)
            self.assertEqual(y.shape, (len(x), 1))
            middle = y[2400:-2400, 0]
            spectrum = np.fft.rfft(middle * np.hanning(len(middle)), n=SR)
            self.assertAlmostEqual(np.argmax(abs(spectrum)), 220 * 2**(steps / 12), delta=2)
        np.testing.assert_array_equal(x, original)

    def test_empty_silence_and_dry(self):
        for x in (np.empty(0), np.zeros((1, 1)), np.zeros(317)):
            np.testing.assert_array_equal(pitch_shift(x, SR, 1), x)
            np.testing.assert_array_equal(auto_tune(x, SR), x)
        x = tone().astype(np.float32)
        np.testing.assert_array_equal(auto_tune(x, SR, strength=0), x)

    def test_reject_invalid_audio_and_controls(self):
        x = np.zeros(21)
        for func in (auto_tune, lambda a, r: pitch_shift(a, r, 1)):
            with self.assertRaises(TypeError):
                func(x.astype(np.int16), SR)
            for bad in (np.array([np.nan]), np.array([np.inf]), np.zeros((21, 2)), np.array(0.2)):
                with self.assertRaises(ValueError):
                    func(bad, SR)
            for rate in (8000, 48000.5, 192000):
                with self.assertRaises(ValueError):
                    func(x, rate)
        for shift in (-13, np.nan, np.inf):
            with self.assertRaises(ValueError):
                pitch_shift(x, SR, shift)
        for args in ({"key": "R"}, {"scale": "blues"}, {"strength": 2}, {"retune_ms": -1}):
            with self.assertRaises(ValueError):
                auto_tune(x, SR, **args)


class CommandTests(unittest.TestCase):
    def run_cli(self, *args, success=True):
        result = subprocess.run(
            [sys.executable, "-m", "convturn", *args], text=True, capture_output=True,
        )
        self.assertEqual(result.returncode, 0 if success else 2, result.stderr)
        self.assertNotIn("Traceback", result.stderr)
        return result

    def test_pcm_pitch_and_auto_match_array_api(self):
        with TemporaryDirectory() as directory:
            source = Path(directory) / "in.wav"
            pcm = np.rint(tone()[:4000] * 32768).astype(np.int16)
            wavfile.write(source, SR, pcm)
            x = pcm.astype(np.float32) / 32768
            for command, flags, expected in (
                ("pitch", ["--semitones", "1"], pitch_shift(x, SR, 1)),
                ("auto", ["--key", "Bb", "--scale", "minor"],
                 auto_tune(x, SR, key="Bb", scale="minor")),
            ):
                dest = source.with_name(command + ".wav")
                self.run_cli(command, source, dest, *flags)
                rate, rendered = wavfile.read(dest)
                self.assertEqual(rate, SR)
                self.assertEqual(rendered.dtype, np.int16)
                np.testing.assert_array_equal(rendered, np.rint(expected * 32768))

    def test_float_wav_rejected_even_with_bypass(self):
        with TemporaryDirectory() as directory:
            source = Path(directory) / "float.wav"
            dest = source.with_name("out.wav")
            for dtype in (np.float32, np.float64):
                wavfile.write(source, SR, np.array([0, 1e-6, -1e-6, .25, -.25], dtype))
                result = self.run_cli("auto", source, dest, "--strength", "0", success=False)
                self.assertIn("integer PCM", result.stderr)
                self.assertFalse(dest.exists())

    def test_no_overwrite_or_invalid_file_output(self):
        with TemporaryDirectory() as directory:
            source = Path(directory) / "stereo.wav"
            dest = source.with_name("new.wav")
            samples = np.zeros((100, 2), np.int16)
            wavfile.write(source, SR, samples)
            err = self.run_cli("auto", source, source, success=False).stderr
            self.assertIn("already exists", err)
            np.testing.assert_array_equal(wavfile.read(source)[1], samples)
            self.assertIn("mono", self.run_cli("auto", source, dest, success=False).stderr)
            self.assertFalse(dest.exists())


class WavTests(unittest.TestCase):
    @staticmethod
    def wav(width, payload, subtype=None):
        tag = 1 if subtype is None else 0xFFFE
        fmt = struct.pack("<HHIIHH", tag, 1, SR, SR * width, width, width * 8)
        if subtype is not None:
            fmt += struct.pack("<HHII", 22, width * 8, 4, subtype)
            fmt += bytes.fromhex("0000 1000 8000 00aa00389b71")
        body = b"WAVEJUNK" + struct.pack("<I", 3) + b"abc\0"
        body += b"fmt " + struct.pack("<I", len(fmt)) + fmt
        body += b"data" + struct.pack("<I", len(payload)) + payload
        return b"RIFF" + struct.pack("<I", len(body)) + body

    def test_classic_and_extensible_integer_pcm(self):
        with TemporaryDirectory() as directory:
            path = Path(directory) / "mono.wav"
            for width in (1, 2, 3, 4):
                half = 1 << (width * 8 - 2)
                payload = (bytes([64, 128, 192]) if width == 1 else
                           b"".join(i.to_bytes(width, "little", signed=True)
                                    for i in (-half, 0, half)))
                for subtype in (None, 1):
                    with self.subTest(width=width, subtype=subtype):
                        path.write_bytes(self.wav(width, payload, subtype))
                        x, rate, channels, size = read_wav_file(path)
                        self.assertEqual((rate, channels, size), (SR, 1, width))
                        np.testing.assert_array_equal(x[:, 0], [-.5, 0, .5])

    def test_extensible_float_and_damaged_headers(self):
        with TemporaryDirectory() as directory:
            path = Path(directory) / "bad.wav"
            valid = self.wav(4, bytes(8), 1)
            for raw in (self.wav(4, bytes(8), 3), valid[:10], valid[:-1], self.wav(3, bytes(5))):
                path.write_bytes(raw)
                with self.assertRaises(ValueError):
                    read_wav_file(path)


class DemoTests(unittest.TestCase):
    def test_existing_directory_is_rejected_before_rendering(self):
        script = Path(__file__).resolve().parents[1] / "examples" / "render.py"
        if not script.exists():
            self.skipTest("Demo script is only included in Git checkouts")
        with TemporaryDirectory() as directory:
            dest = Path(directory) / "male-plus1.wav"
            dest.write_bytes(b"existing")
            result = subprocess.run(
                [sys.executable, script, directory], capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertIn("already exists", result.stderr)
            self.assertEqual(dest.read_bytes(), b"existing")
