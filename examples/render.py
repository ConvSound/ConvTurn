# Copyright (C) 2026 Zeng Cheng
# SPDX-License-Identifier: GPL-3.0-only
"""Recreate the listening comparisons from the bundled PCM inputs."""

import argparse
from pathlib import Path

import numpy as np
from scipy.io import wavfile

from convturn import auto_tune, pitch_shift
from python.controls import c_major, pitch_curve


def save(path: Path, rate: int, samples: np.ndarray) -> None:
    pcm = np.rint(samples * 32768.0)
    if not np.isfinite(pcm).all() or pcm.min() < -32768 or pcm.max() > 32767:
        raise ValueError(f"Cannot encode {path.name} without clipping")
    with path.open("xb") as stream:
        wavfile.write(stream, rate, pcm.astype(np.int16))
    print(path, flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory for the rendered WAVs")
    args = parser.parse_args()
    try:
        args.output.mkdir(parents=True)
    except FileExistsError:
        parser.error(f"output already exists: {args.output}")
    source = Path(__file__).resolve().parent / "audio"
    for voice in ("male", "female"):
        rate, pcm = wavfile.read(source / f"{voice}.wav")
        x = pcm.astype(np.float32) / 32768.0
        shifted = pitch_shift(x, rate, semitones=1)
        save(args.output / f"{voice}-plus1.wav", rate, shifted)
        tuned = auto_tune(x, rate, mode="singing")
        save(args.output / f"{voice}-auto.wav", rate, tuned)
        if voice == "male":
            save(args.output / "male-curve.wav", rate, pitch_curve(x, rate))
        else:
            save(args.output / "female-major.wav", rate, c_major(x, rate))


if __name__ == "__main__":
    main()
