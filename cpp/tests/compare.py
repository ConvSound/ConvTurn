# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Compare the public Python and C++ streaming interfaces on the same samples."""

import argparse
from pathlib import Path
import subprocess

import numpy as np
from scipy.io import wavfile
from scipy.signal import resample_poly

from convturn import Stream

H, SR = Stream.block_size, Stream.sample_rate
KEYS = ("C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B")
AUDIO = Path(__file__).resolve().parents[2] / "examples/audio"


def compare(executable, label, x, mode, *, key="C", scale="chromatic", strength=1.0, ms=None, ratio=1.0):
    x = np.pad(x, (0, -len(x) % H)).reshape(-1, H)
    ratios = np.broadcast_to(ratio, x.shape)
    bypass = np.zeros(len(x), dtype=bool)
    bypass[26:33] = True
    stream = Stream(mode, key=key, scale=scale, strength=strength, retune_ms=ms)
    expected = np.array(
        [stream.process(block, r if mode == "pitch" else None, bypass=b)
         for block, r, b in zip(x, ratios, bypass)]
    )
    rows = np.column_stack((x, ratios, bypass)).astype(np.float64)
    params = [
        ("pitch", "singing", "speech").index(mode),
        KEYS.index(key),
        ("chromatic", "major", "minor").index(scale),
        strength,
        -1 if ms is None else ms,
    ]
    output = subprocess.run(
        [executable, *map(str, params)], input=rows.tobytes(), stdout=subprocess.PIPE, check=True
    )
    actual = np.frombuffer(output.stdout, dtype=np.float64).reshape(x.shape)
    difference = np.abs(expected - actual)
    peak = difference.max()
    rms = np.sqrt(np.mean(difference**2))
    print(f"{label:20s}  {len(x):4d} blocks  peak {peak:.3g}  RMS {rms:.3g}", flush=True)
    if not (peak <= 1e-6 and rms <= 1e-8):
        pos = np.unravel_index(difference.argmax(), x.shape)
        raise AssertionError(f"{label} largest difference at block {pos[0]}, sample {pos[1]}")
    np.testing.assert_array_equal(actual[bypass], x[bypass])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="path to the ct_compare test program")
    parser.add_argument("--voices", action="store_true", help="also run the two bundled recordings")
    args = parser.parse_args()
    exe = args.executable.resolve()
    t = np.arange(150 * H) / SR
    frequency = 173 * np.exp2(0.042 * np.sin(2 * np.pi * 4.2 * t)) * (1 + 0.5 * (t > 0.42))
    phase = np.cumsum(frequency) * 2 * np.pi / SR
    x = 0.14 * np.cos(phase) + 0.07 * np.cos(3 * phase) + 0.02 * np.sin(5 * phase)
    x += 0.034 * np.sin(15 * phase) * (t > 0.3)
    x[41 * H - 17 : 46 * H] = 0.0
    compare(exe, "fixed interval", x, "pitch", ratio=2 ** (1 / 12))
    curve = np.linspace(0.8, 1.2, x.size).reshape(-1, H)
    compare(exe, "continuous ratio", x, "pitch", ratio=curve)
    compare(exe, "singing", x, "singing")
    compare(exe, "speech", x, "speech")
    compare(exe, "C major", x, "singing", scale="major", strength=0.7, ms=40)
    compare(exe, "Bb minor", x, "speech", key="Bb", scale="minor", strength=0.55, ms=0)
    if args.voices:
        for singer in ("male", "female"):
            rate, pcm = wavfile.read(AUDIO / f"{singer}.wav")
            voice = resample_poly(pcm.astype(float) / 32768, SR, rate).astype(np.float32).astype(float)
            compare(exe, singer + " singing", voice, "singing")
            compare(exe, singer + " C major", voice, "singing", scale="major", ms=40, strength=0.7)


if __name__ == "__main__":
    main()
